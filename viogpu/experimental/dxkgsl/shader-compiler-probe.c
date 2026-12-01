/* SPDX-License-Identifier: MIT */
#include "adreno-compute-packet.h"
#include "compiler/glsl_types.h"
#include "compiler/spirv/nir_spirv.h"
#include "freedreno/common/freedreno_dev_info.h"
#include "freedreno/ir3/ir3_compiler.h"
#include "freedreno/ir3/ir3_nir.h"
#include "freedreno/ir3/ir3_shader.h"
#include "freedreno/isa/ir3-isa.h"
#include "nir.h"
#include "nir_builder.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "shader-probe-spirv.h"

#ifdef DROIDVM_COMPUTE_RUNTIME
static bool lower_zero_base_vertex(nir_builder *b, nir_intrinsic_instr *instr, void *unused)
{
   (void)unused;
   if (instr->intrinsic != nir_intrinsic_load_base_vertex &&
       instr->intrinsic != nir_intrinsic_load_first_vertex)
      return false;
   b->cursor = nir_before_instr(&instr->instr);
   nir_def_replace(&instr->def, nir_imm_int(b, 0));
   return true;
}

size_t compile_graphics_stage(const uint32_t *spirv, size_t words, uint32_t gpu_id, uint64_t chip_id,
                             int vertex, struct GraphicsShaderState *state, void *binary, size_t capacity)
{
   const struct fd_dev_id gpu = {.gpu_id = gpu_id, .chip_id = chip_id};
   if (!fd_dev_is_supported(&gpu))
      return 0;
   const struct fd_dev_info info = fd_dev_info(&gpu);
   const struct ir3_compiler_options options = {0};
   struct ir3_compiler *compiler = ir3_compiler_create(NULL, &gpu, &info, &options);
   if (!compiler)
      return 0;
   const mesa_shader_stage stage = vertex ? MESA_SHADER_VERTEX : MESA_SHADER_FRAGMENT;
   const struct spirv_to_nir_options input_options = {0};
   glsl_type_singleton_init_or_ref();
   nir_shader *nir = spirv_to_nir(spirv, words, NULL, stage, "main", &input_options,
                                 ir3_get_compiler_options(compiler));
   size_t bytes = 0;
   if (nir) {
      NIR_PASS(_, nir, nir_lower_global_vars_to_local);
      NIR_PASS(_, nir, nir_lower_system_values);
      // The first graphics pipeline admits non-indexed draws starting at vertex zero.
      if (vertex)
         nir_shader_intrinsics_pass(nir, lower_zero_base_vertex, nir_metadata_control_flow, NULL);
      // DXBC writes each output component through a temporary register.
      // Resolve those register reads before IR3 handles fragment output loads
      // as framebuffer fetches.
      NIR_PASS(_, nir, nir_lower_io_vars_to_temporaries, nir_shader_get_entrypoint(nir), nir_var_shader_out);
      NIR_PASS(_, nir, nir_split_var_copies);
      NIR_PASS(_, nir, nir_lower_var_copies);
      NIR_PASS(_, nir, nir_lower_global_vars_to_local);
      NIR_PASS(_, nir, nir_lower_vars_to_ssa);
      NIR_PASS(_, nir, nir_opt_copy_prop);
      NIR_PASS(_, nir, nir_opt_dce);
      nir_shader_gather_info(nir, nir_shader_get_entrypoint(nir));
      const uint64_t expected_output = BITFIELD64_BIT(vertex ? VARYING_SLOT_POS : FRAG_RESULT_DATA0);
      BITSET_DECLARE(expected_system_values, SYSTEM_VALUE_MAX) = {0};
      if (vertex)
         BITSET_SET(expected_system_values, SYSTEM_VALUE_VERTEX_ID);
      const bool supported = !nir->info.inputs_read && !nir->info.outputs_read &&
         nir->info.outputs_written == expected_output &&
         !memcmp(nir->info.system_values_read, expected_system_values, sizeof(expected_system_values)) &&
         !nir->info.num_ubos && !nir->info.num_ssbos && !nir->info.num_images &&
         !nir->info.num_textures;
      if (supported) {
         nir_assign_io_var_locations(nir, nir_var_shader_in);
         nir_assign_io_var_locations(nir, nir_var_shader_out);
         ir3_nir_lower_io(nir);
         const struct ir3_shader_options shader_options = {0};
         struct ir3_shader *shader = ir3_shader_from_nir(compiler, nir, &shader_options);
         const struct ir3_shader_key key = {0};
         const struct ir3_shader_variant *v = ir3_shader_get_variant(shader, &key, false, false, NULL, NULL);
         if (v && v->bin && v->info.size && v->info.size <= capacity && !v->pvtmem_size &&
             !v->num_uavs && !v->num_samp && !v->constant_data_size) {
            const int slot = vertex ? VARYING_SLOT_POS : FRAG_RESULT_DATA0;
            const int output = ir3_find_output(v, slot);
            const uint32_t aliases = !vertex && output >= 0 ? v->outputs[output].aliased_components : 0;
            *state = (struct GraphicsShaderState){
               .position_or_color = ir3_find_output_regid(v, slot),
               .color_aliases = aliases,
               .vertex_id = ir3_find_sysval_regid(v, SYSTEM_VALUE_VERTEX_ID),
               .instruction_groups = v->instrlen,
               .full_registers = v->info.max_reg + 1,
               .half_registers = v->info.max_half_reg + 1,
               .constlen = v->constlen,
               .branchstack = ir3_shader_branchstack_hw(v),
               .preamble = v->early_preamble,
               .merged_registers = v->mergedregs,
               .double_wave = v->info.double_threadsize,
            };
            bytes = v->info.size;
            memcpy(binary, v->bin, bytes);
            printf("IR3 %s machine_bytes=%zu output=%u alias_mask=%u vertex_id=%u instructions=%u full=%u half=%u "
                   "constlen=%u outputs=%u\n",
                   vertex ? "VS" : "PS", bytes, state->position_or_color, aliases, state->vertex_id,
                   state->instruction_groups, state->full_registers, state->half_registers, state->constlen,
                   v->outputs_count);
            const struct isa_decode_options decode = {
               .gpu_id = compiler->gen * 100,
               .show_errors = true,
            };
            ir3_isa_disasm(v->bin, v->info.sizedwords * sizeof(uint32_t), stdout, &decode);
            if (state->position_or_color == INVALID_REG && aliases != 0xf)
               bytes = 0;
         }
         ir3_shader_destroy(shader);
      } else {
         fprintf(stderr, "Unsupported graphics I/O stage=%s inputs=%llx outputs=%llx output_reads=%llx\n",
                 vertex ? "VS" : "PS", (unsigned long long)nir->info.inputs_read,
                 (unsigned long long)nir->info.outputs_written, (unsigned long long)nir->info.outputs_read);
         ralloc_free(nir);
      }
   }
   glsl_type_singleton_decref();
   ir3_compiler_destroy(compiler);
   return bytes;
}
#endif

#ifdef DROIDVM_DXBC_FIXTURE
struct fixture_binding {
   uint64_t output_address;
   uint32_t output_bytes;
   const struct ComputeRootData *root_data;
   unsigned stores;
   unsigned loads;
   bool unsupported;
};

static bool lower_fixture_descriptor(nir_builder *builder, nir_instr *instr, void *data)
{
   if (instr->type != nir_instr_type_intrinsic)
      return false;
   nir_intrinsic_instr *resource = nir_instr_as_intrinsic(instr);
   struct fixture_binding *binding = data;
   builder->cursor = nir_before_instr(instr);
   nir_def *replacement;
   switch (resource->intrinsic) {
   case nir_intrinsic_vulkan_resource_index:
      if (nir_intrinsic_desc_set(resource) || nir_intrinsic_binding(resource) > 1 ||
          (nir_intrinsic_binding(resource) == 1 && (!binding->root_data ||
             (!binding->root_data->address && !binding->root_data->constant_count))) ||
          !nir_src_is_const(resource->src[0]) || nir_src_as_uint(resource->src[0]) ||
          resource->def.num_components != 2 || resource->def.bit_size != 32) {
         binding->unsupported = true;
         return false;
      }
      replacement = nir_vec2(builder, nir_imm_int(builder, nir_intrinsic_binding(resource)), nir_imm_int(builder, 0));
      break;
   case nir_intrinsic_load_vulkan_descriptor:
      replacement = resource->src[0].ssa;
      break;
   default:
      return false;
   }
   nir_def_replace(&resource->def, replacement);
   return true;
}

static bool lower_fixture_cbv(nir_builder *builder, nir_instr *instr, void *data)
{
   if (instr->type != nir_instr_type_intrinsic)
      return false;
   nir_intrinsic_instr *load = nir_instr_as_intrinsic(instr);
   if (load->intrinsic != nir_intrinsic_load_ubo)
      return false;
   struct fixture_binding *binding = data;
   const struct ComputeRootData *root = binding->root_data;
   const unsigned count = load->def.num_components;
   if (!root || !nir_src_is_const(load->src[0]) || nir_src_as_uint(load->src[0]) != 1 ||
       !nir_src_is_const(load->src[1]) || load->def.bit_size != 32 || !count || count > 4) {
      binding->unsupported = true;
      return false;
   }
   const uint32_t offset = nir_src_as_uint(load->src[1]);
   const uint32_t bytes = root->constant_count ? root->constant_count * 4 : root->bytes;
   if (offset % 4 || offset > bytes || count * 4 > bytes - offset) {
      binding->unsupported = true;
      return false;
   }
   builder->cursor = nir_before_instr(instr);
   nir_def *replacement;
   if (root->constant_count) {
      nir_def *values[4];
      for (unsigned i = 0; i < count; ++i)
         values[i] = nir_imm_int(builder, root->constants[offset / 4 + i]);
      replacement = nir_vec(builder, values, count);
   } else {
      replacement = nir_load_global_offset(builder, count, 32,
         nir_imm_int64(builder, root->address), nir_imm_int(builder, offset),
         .access = ACCESS_NON_WRITEABLE, .align_mul = 4, .align_offset = 0);
   }
   nir_def_replace(&load->def, replacement);
   ++binding->loads;
   return true;
}

static bool lower_fixture_uav(nir_builder *builder, nir_instr *instr, void *data)
{
   struct fixture_binding *binding = data;
   if (instr->type != nir_instr_type_intrinsic) {
      if (instr->type == nir_instr_type_tex || instr->type == nir_instr_type_call)
         binding->unsupported = true;
      return false;
   }
   nir_intrinsic_instr *store = nir_instr_as_intrinsic(instr);
   if (store->intrinsic != nir_intrinsic_store_ssbo) {
      switch (store->intrinsic) {
      case nir_intrinsic_load_workgroup_id:
      case nir_intrinsic_load_local_invocation_id:
         break;
      case nir_intrinsic_load_global_offset:
         if (binding->root_data && binding->root_data->address && binding->loads &&
             nir_src_is_const(store->src[0]) &&
             nir_src_as_uint(store->src[0]) == binding->root_data->address &&
             nir_src_is_const(store->src[1]) && !nir_intrinsic_offset_shift(store) &&
             store->def.bit_size == 32 && store->def.num_components <= 4 &&
             nir_src_as_uint(store->src[1]) <= binding->root_data->bytes &&
             store->def.num_components * 4 <= binding->root_data->bytes - nir_src_as_uint(store->src[1]))
            break;
         binding->unsupported = true;
         break;
      default:
         binding->unsupported = true;
      }
      return false;
   }
   const unsigned shift = nir_intrinsic_offset_shift(store);
   if (!nir_src_is_const(store->src[1]) || nir_src_as_uint(store->src[1]) != 0 ||
       store->src[0].ssa->num_components != 1 || store->src[0].ssa->bit_size != 32 ||
       store->src[2].ssa->bit_size != 32 || nir_intrinsic_write_mask(store) != 1 || shift > 2) {
      binding->unsupported = true;
      return false;
   }

   /* Bounds-check the offset before converting its units so overflow can
    * never redirect a write to the start of the resource. */
   builder->cursor = nir_before_instr(instr);
   nir_def *offset = store->src[2].ssa;
   nir_def *byte_offset = nir_ishl_imm(builder, offset, shift);
   const uint32_t limit = (binding->output_bytes - sizeof(uint32_t)) >> shift;
   nir_def *valid = nir_uge(builder, nir_imm_int(builder, limit), offset);
   if (shift < 2)
      valid = nir_iand(builder, valid, nir_ieq_imm(builder, nir_iand_imm(builder, byte_offset, 3), 0));
   nir_if *in_range = nir_push_if(builder, valid);
   nir_store_global_offset(builder, store->src[0].ssa, nir_imm_int64(builder, binding->output_address),
      byte_offset, .write_mask = nir_intrinsic_write_mask(store),
      .access = nir_intrinsic_access(store), .align_mul = nir_intrinsic_align_mul(store),
      .align_offset = nir_intrinsic_align_offset(store));
   nir_pop_if(builder, in_range);
   nir_instr_remove(instr);
   ++binding->stores;
   return true;
}
#endif

static int compile_shader(const struct fd_dev_id gpu, uint64_t output_address, uint32_t output_bytes,
                          const struct ComputeRootData *root_data, const uint32_t *spirv, size_t spirv_words,
                          uint64_t shader_address, uint64_t completion_address,
                          const uint32_t groups[3], uint32_t *stream, size_t stream_capacity,
                          void *binary, size_t binary_capacity, size_t *binary_size)
{
#ifdef DROIDVM_DXBC_FIXTURE
   struct fixture_binding binding = {.output_address = output_address, .output_bytes = output_bytes, .root_data = root_data};
#else
   (void)root_data;
   (void)output_address;
   (void)output_bytes;
   (void)shader_address;
   (void)completion_address;
   (void)groups;
   (void)stream;
   (void)stream_capacity;
   (void)binary;
   (void)binary_capacity;
   (void)binary_size;
#endif
   if (!fd_dev_is_supported(&gpu))
      return -1;
   const struct fd_dev_info info = fd_dev_info(&gpu);
   const struct ir3_compiler_options compiler_options = {0};
   struct ir3_compiler *compiler = ir3_compiler_create(NULL, &gpu, &info, &compiler_options);
   if (!compiler)
      return -1;

   glsl_type_singleton_init_or_ref();
   const struct spirv_to_nir_options input_options = {
      .ubo_addr_format = nir_address_format_32bit_index_offset,
      .ssbo_addr_format = nir_address_format_32bit_index_offset,
      .phys_ssbo_addr_format = nir_address_format_64bit_global,
      .global_addr_format = nir_address_format_64bit_global,
   };
   nir_shader *nir = spirv_to_nir(spirv, spirv_words, NULL,
                                 MESA_SHADER_COMPUTE, "main", &input_options,
                                 ir3_get_compiler_options(compiler));
   int compiled = -1;
   if (nir) {
      puts("SPIR-V translated");
      NIR_PASS(_, nir, nir_lower_global_vars_to_local);
      NIR_PASS(_, nir, nir_lower_system_values);
      const nir_lower_compute_system_values_options compute_options = {
         .lower_local_invocation_index = true,
      };
      NIR_PASS(_, nir, nir_lower_compute_system_values, &compute_options);
      NIR_PASS(_, nir, nir_convert_address_format, nir_var_mem_global,
               nir_address_format_64bit_global, nir_address_format_64bit_global_32bit_offset);
      NIR_PASS(_, nir, nir_lower_explicit_io, nir_var_mem_global,
               nir_address_format_64bit_global_32bit_offset);
#ifdef DROIDVM_DXBC_FIXTURE
      NIR_PASS(_, nir, nir_lower_explicit_io, nir_var_mem_ssbo, nir_address_format_32bit_index_offset);
      NIR_PASS(_, nir, nir_lower_explicit_io, nir_var_mem_ubo, nir_address_format_32bit_index_offset);
      nir_shader_instructions_pass(nir, lower_fixture_descriptor, nir_metadata_control_flow, &binding);
      NIR_PASS(_, nir, nir_opt_copy_prop);
      NIR_PASS(_, nir, nir_opt_constant_folding);
      NIR_PASS(_, nir, nir_opt_dce);
      nir_shader_instructions_pass(nir, lower_fixture_cbv, nir_metadata_none, &binding);
      NIR_PASS(_, nir, nir_opt_copy_prop);
      NIR_PASS(_, nir, nir_opt_constant_folding);
      NIR_PASS(_, nir, nir_opt_dce);
      nir_shader_instructions_pass(nir, lower_fixture_uav, nir_metadata_none, &binding);
      if (binding.unsupported || binding.stores != 1) {
         fprintf(stderr, "Expected one store to DXBC fixture UAV 0, lowered=%u\n", binding.stores);
         nir_print_shader(nir, stderr);
         ralloc_free(nir);
         glsl_type_singleton_decref();
         ir3_compiler_destroy(compiler);
         return -1;
      }
      nir->info.num_ssbos = 0;
      nir->info.num_ubos = 0;
      printf("DXBC UAV lowered address=0x%llx\n", (unsigned long long)binding.output_address);
#endif
      nir_shader_gather_info(nir, nir_shader_get_entrypoint(nir));
      puts("NIR lowered");

      const struct ir3_shader_options options = {0};
      struct ir3_shader *shader = ir3_shader_from_nir(compiler, nir, &options);
      const struct ir3_shader_key key = {0};
      struct ir3_shader_variant *variant = ir3_shader_get_variant(shader, &key, false, false, NULL, NULL);
      if (variant && variant->bin && variant->info.size) {
         printf("IR3 compute chip=%llx machine_bytes=%u instruction_groups=%u\n",
                (unsigned long long)gpu.chip_id, variant->info.size, variant->instrlen);
         printf("CS local_size=%ux%ux%u local_id=%u group_id=%u full=%d half=%d constlen=%u shared_bytes=%u\n",
                variant->local_size[0], variant->local_size[1], variant->local_size[2],
                ir3_find_sysval_regid(variant, SYSTEM_VALUE_LOCAL_INVOCATION_ID),
                ir3_find_sysval_regid(variant, SYSTEM_VALUE_WORKGROUP_ID),
                variant->info.max_reg + 1, variant->info.max_half_reg + 1, variant->constlen, variant->shared_size);
         const struct isa_decode_options decode = {
            .gpu_id = compiler->gen * 100,
            .show_errors = true,
         };
         ir3_isa_disasm(variant->bin, variant->info.sizedwords * sizeof(uint32_t), stdout, &decode);
         compiled = 0;
#ifdef DROIDVM_DXBC_FIXTURE
         if (binary_size && binary && variant->info.size <= binary_capacity) {
            const size_t count = encode_compute_probe(stream, stream_capacity, &info, variant,
                                                      shader_address, completion_address, groups);
            if (count) {
               memcpy(binary, variant->bin, variant->info.size);
               *binary_size = variant->info.size;
            }
            compiled = count ? (int)count : -1;
         }
#endif
      }
      ir3_shader_destroy(shader);
   }
   glsl_type_singleton_decref();
   ir3_compiler_destroy(compiler);
   return compiled;
}

#ifdef DROIDVM_DXBC_FIXTURE
size_t compile_compute_probe(uint32_t gpu_id, uint64_t chip_id, uint64_t output_address,
                             uint64_t shader_address, uint64_t completion_address,
                             uint32_t *stream, size_t stream_capacity,
                             void *binary, size_t binary_capacity, size_t *binary_size)
{
   const uint32_t groups[3] = {2, 3, 2};
   return compile_compute_kernel(shader_words, ARRAY_SIZE(shader_words), gpu_id, chip_id, output_address, 48,
                                 shader_address, completion_address, groups, stream, stream_capacity,
                                 binary, binary_capacity, binary_size);
}

size_t compile_compute_kernel_with_root_data(const uint32_t *spirv, size_t spirv_words, uint32_t gpu_id, uint64_t chip_id,
                              uint64_t output_address, uint32_t output_bytes,
                              const struct ComputeRootData *root_data,
                              uint64_t shader_address, uint64_t completion_address,
                              const uint32_t groups[3], uint32_t *stream, size_t stream_capacity, void *binary,
                              size_t binary_capacity, size_t *binary_size)
{
   if (!spirv || !spirv_words || !binary_size || !output_address || (output_address & 3) ||
       output_bytes < sizeof(uint32_t) || output_bytes > UINT64_MAX - output_address || !chip_id)
      return 0;
   if (root_data && (root_data->constant_count > 16 ||
       (root_data->constant_count && root_data->address) ||
       (root_data->address && ((root_data->address & 255) || !root_data->bytes ||
          root_data->bytes > 65536 || root_data->bytes > UINT64_MAX - root_data->address))))
      return 0;
   *binary_size = 0;
   const struct fd_dev_id gpu = {.gpu_id = gpu_id, .chip_id = chip_id};
   const int result = compile_shader(gpu, output_address, output_bytes, root_data, spirv, spirv_words,
                                     shader_address, completion_address, groups, stream, stream_capacity,
                                     binary, binary_capacity, binary_size);
   return result > 0 ? (size_t)result : 0;
}
size_t compile_compute_kernel(const uint32_t *spirv, size_t spirv_words, uint32_t gpu_id, uint64_t chip_id,
                              uint64_t output_address, uint32_t output_bytes,
                              uint64_t shader_address, uint64_t completion_address,
                              const uint32_t groups[3], uint32_t *stream, size_t stream_capacity, void *binary,
                              size_t binary_capacity, size_t *binary_size)
{
   return compile_compute_kernel_with_root_data(spirv, spirv_words, gpu_id, chip_id, output_address, output_bytes,
      NULL, shader_address, completion_address, groups, stream, stream_capacity, binary, binary_capacity, binary_size);
}

#endif

#ifndef DROIDVM_COMPUTE_RUNTIME
int main(int argc, char **argv)
{
   setvbuf(stdout, NULL, _IONBF, 0);
#ifdef DROIDVM_DXBC_FIXTURE
   uint64_t output_address = UINT64_C(0x100000000);
   if (argc == 2) {
      char *end = NULL;
      errno = 0;
      output_address = strtoull(argv[1], &end, 0);
      if (errno || end == argv[1] || *end || argv[1][0] == '-' || !output_address || (output_address & 3)) {
         fprintf(stderr, "Expected a nonzero dword-aligned UAV address\n");
         return 1;
      }
   } else if (argc != 1) {
      return 1;
   }
   uint32_t stream[256];
   uint8_t binary[4096];
   size_t binary_size;
   const size_t count = compile_compute_probe(6850, UINT64_C(0x44050000), output_address,
      UINT64_C(0x300000000), UINT64_C(0x300001000), stream, ARRAY_SIZE(stream),
      binary, sizeof(binary), &binary_size);
   printf("PM4 %zu dwords", count);
   for (size_t i = 0; i < count; ++i)
      printf(" %08x", stream[i]);
   putchar('\n');
   return count && binary_size ? 0 : 1;
#else
   (void)argc;
   (void)argv;
   const struct fd_dev_id gpu = {.gpu_id = 6850, .chip_id = UINT64_C(0x44050000)};
   return compile_shader(gpu, 0, 0, NULL, shader_words, ARRAY_SIZE(shader_words), 0, 0, NULL, NULL, 0,
                         NULL, 0, NULL) < 0 ? 1 : 0;
#endif
}
#endif
