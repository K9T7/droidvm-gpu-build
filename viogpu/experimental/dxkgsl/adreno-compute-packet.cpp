/*
 * Register sequences adapted from Mesa computerator.
 * Copyright © 2020 Google, Inc.
 * SPDX-License-Identifier: MIT
 */
#include "adreno-compute-packet.h"

#include "freedreno/common/fd6_hw.h"
#include "freedreno/common/fd6_gmem_cache.h"
#include "freedreno/common/freedreno_dev_info.h"
#include "freedreno/common/freedreno_pm4.h"
#include "freedreno/ir3/ir3_shader.h"

#include <algorithm>
#include <array>
#include <initializer_list>

/* Aggregate returned by the generated register packers. */
struct fd_reg_pair {
   uint32_t reg;
   uint64_t value;
   struct fd_bo *bo;
   bool is_address;
   uint32_t bo_offset;
   uint32_t bo_shift;
   uint32_t bo_low;
};

#define __bo_type struct fd_bo *
#include "a6xx-pack.xml.h"
#include "adreno-pm4-pack.xml.h"

namespace {

class CommandStream {
public:
   bool append(uint32_t word)
   {
      if (words == data.size())
         return false;
      data[words++] = word;
      return true;
   }

   bool packet(uint8_t opcode, std::initializer_list<uint32_t> arguments)
   {
      if (!append(pm4_pkt7_hdr(opcode, arguments.size())))
         return false;
      for (uint32_t word : arguments)
         if (!append(word))
            return false;
      return true;
   }

   bool registers(uint8_t opcode, std::initializer_list<fd_reg_pair> registers)
   {
      const size_t position = words;
      if (!append(0))
         return false;
      if (opcode == CP_NON_CONTEXT_REG_BUNCH && (!append(1) || !append(0)))
         return false;
      for (const auto &entry : registers) {
         if (!entry.reg)
            continue;
         if (entry.bo || !append(entry.reg) || !append(static_cast<uint32_t>(entry.value)))
            return false;
         if (entry.is_address &&
             (!append(entry.reg + 1) || !append(static_cast<uint32_t>(entry.value >> 32))))
            return false;
      }
      data[position] = pm4_pkt7_hdr(opcode, words - position - 1);
      return true;
   }

   bool write(uint32_t reg, std::initializer_list<uint32_t> values)
   {
      if (!append(pm4_pkt4_hdr(reg, values.size())))
         return false;
      for (uint32_t value : values)
         if (!append(value))
            return false;
      return true;
   }

   std::array<uint32_t, 512> data{};
   size_t words = 0;
};

}

size_t encode_compute_probe(uint32_t *output, size_t capacity,
   const struct fd_dev_info *device, const struct ir3_shader_variant *shader,
   uint64_t shader_address, uint64_t completion_address, const uint32_t groups[3])
{
   if (!output || !device || device->chip != A8XX || !shader || !groups ||
       !shader_address || (shader_address & 127) || !completion_address || (completion_address & 7) ||
       shader->type != MESA_SHADER_COMPUTE || !shader->instrlen ||
       shader->instrlen > device->props.instr_cache_size || shader->pvtmem_size ||
       shader->shared_size || shader->constlen > 128 ||
       (shader->imm_state.count && !device->props.load_shader_consts_via_preamble) ||
       shader->constant_data_size ||
       shader->num_uavs || shader->num_samp)
      return 0;

   const auto &local = shader->local_size;
   for (unsigned i = 0; i < 3; ++i)
      if (!local[i] || local[i] > 1024 || !groups[i] || groups[i] > UINT32_MAX / local[i])
         return 0;

   CommandStream stream;
   const size_t restore = stream.words;
   if (!stream.append(0) || !stream.append(1) || !stream.append(0))
      return 0;
   const auto counter = A6XX_SP_PERFCTR_SHADER_MASK(.cs = true);
   if (!stream.append(counter.reg) || !stream.append(static_cast<uint32_t>(counter.value)))
      return 0;
   /* These non-context registers come from the matched Mesa chip table.
    * The kernel configures and protects SP_NC_MODE_CNTL_2 on A8xx. */
   for (const auto &entry : device->magic_raw) {
      if (!entry.reg)
         break;
      if (!stream.append(entry.reg) || !stream.append(entry.value))
         return 0;
   }
   stream.data[restore] = pm4_pkt7_hdr(CP_NON_CONTEXT_REG_BUNCH, stream.words - restore - 1);

   const auto wave = !device->props.supports_double_threadsize || shader->info.double_threadsize
      ? THREAD128 : THREAD64;
   const unsigned tile_height = local[1] % 8 == 0 ? 3 : local[1] % 4 == 0 ? 5 : local[1] % 2 == 0 ? 9 : 17;
   const auto local_id = ir3_find_sysval_regid(shader, SYSTEM_VALUE_LOCAL_INVOCATION_ID);
   const auto group_id = ir3_find_sysval_regid(shader, SYSTEM_VALUE_WORKGROUP_ID);
   const uint32_t unused_id = regid(63, 0);
   if (!stream.registers(CP_CONTEXT_REG_BUNCH, {
      A6XX_SP_MODE_CNTL(.constant_demotion_enable = true, .isammode = ISAMMODE_GL),
      SP_UPDATE_CNTL(A8XX, .cs_state = true),
      SP_CS_CONST_CONFIG(A8XX, .constlen = (shader->constlen + 3u) & ~3u, .enabled = true),
      A6XX_SP_CS_CONFIG(.enabled = true),
      A6XX_SP_CS_CNTL_0(.halfregfootprint = uint32_t(shader->info.max_half_reg + 1),
         .fullregfootprint = uint32_t(shader->info.max_reg + 1), .branchstack = ir3_shader_branchstack_hw(shader),
         .threadsize = wave, .earlypreamble = shader->early_preamble, .mergedregs = shader->mergedregs),
      A6XX_SP_CS_INSTR_SIZE(shader->instrlen),
      A6XX_SP_CS_PROGRAM_COUNTER_OFFSET(0),
      A6XX_SP_CS_BASE(.qword = shader_address),
      A6XX_SP_CS_CNTL_1(.shared_size = 1, .constantrammode = CONSTLEN_128),
      SP_CS_VGS_CNTL(A8XX, 0),
      SP_PS_WAVE_CNTL(A8XX, .threadsize = THREAD64),
      SP_REG_PROG_ID_0(A8XX, .dword = 0xfcfcfcfc),
      SP_REG_PROG_ID_1(A8XX, .dword = 0xfcfcfcfc),
      SP_REG_PROG_ID_2(A8XX, .dword = 0xfcfcfcfc),
      SP_REG_PROG_ID_3(A8XX, .dword = 0x0000fc00),
      SP_CS_WGE_CNTL(A8XX, .linearlocalidregid = unused_id, .threadsize = wave,
         .workgrouprastorderzfirsten = true, .wgtilewidth = 4, .wgtileheight = tile_height),
      A6XX_SP_CS_WIE_CNTL_0(.wgidconstid = group_id, .wgsizeconstid = unused_id,
         .wgoffsetconstid = unused_id, .localidregid = local_id),
      SP_CS_WIE_CNTL_1(A8XX, .linearlocalidregid = unused_id, .threadsize = wave,
         .workitemrastorder = WORKITEMRASTORDER_LINEAR),
      SP_CS_HYSTERESIS(A8XX, 0),
   }))
      return 0;

   if (!stream.packet(CP_SET_MARKER, {A8XX_CP_SET_MARKER_0_MODE(RM6_COMPUTE)}) ||
       !stream.registers(CP_CONTEXT_REG_BUNCH, {
          SP_CS_NDRANGE_0(A8XX, .kerneldim = 3, .localsizex = uint32_t(local[0] - 1),
             .localsizey = uint32_t(local[1] - 1), .localsizez = uint32_t(local[2] - 1)),
          SP_CS_NDRANGE_1(A8XX, .globalsize_x = groups[0] * local[0]),
          SP_CS_NDRANGE_2(A8XX, 0),
          SP_CS_NDRANGE_3(A8XX, .globalsize_y = groups[1] * local[1]),
          SP_CS_NDRANGE_4(A8XX, 0),
          SP_CS_NDRANGE_5(A8XX, .globalsize_z = groups[2] * local[2]),
          SP_CS_NDRANGE_6(A8XX, 0),
          SP_CS_NDRANGE_7(A8XX, .localsizex = uint32_t(local[0] - 1), .localsizey = uint32_t(local[1] - 1),
             .localsizez = uint32_t(local[2] - 1)),
          SP_CS_KERNEL_GROUP_X(A8XX, 1),
          SP_CS_KERNEL_GROUP_Y(A8XX, 1),
          SP_CS_KERNEL_GROUP_Z(A8XX, 1),
       }) ||
       !stream.packet(CP_EXEC_CS, {0, groups[0], groups[1], groups[2]}) ||
       !stream.packet(CP_WAIT_FOR_IDLE, {}) ||
       !stream.packet(CP_EVENT_WRITE, {CP_EVENT_WRITE7_0_EVENT(RB_DONE_TS) |
           CP_EVENT_WRITE7_0_WRITE_SRC(EV_WRITE_USER_32B) | CP_EVENT_WRITE7_0_WRITE_ENABLED,
           uint32_t(completion_address), uint32_t(completion_address >> 32), 1}) ||
       !stream.packet(CP_WAIT_REG_MEM, {CP_WAIT_REG_MEM_0_FUNCTION(WRITE_EQ) | CP_WAIT_REG_MEM_0_POLL(POLL_MEMORY),
           uint32_t(completion_address), uint32_t(completion_address >> 32), 1, UINT32_MAX, 16}) ||
       !stream.packet(CP_EVENT_WRITE, {CP_EVENT_WRITE7_0_EVENT(CACHE_FLUSH7) |
           CP_EVENT_WRITE7_0_WRITE_SRC(EV_WRITE_USER_32B)}) ||
       !stream.packet(CP_WAIT_FOR_IDLE, {}) || stream.words > capacity)
      return 0;
   std::copy_n(stream.data.begin(), stream.words, output);
   return stream.words;
}

size_t encode_color_clear(uint32_t *output, size_t capacity, uint32_t gpu_id,
                          uint64_t chip_id, uint32_t gmem_bytes, uint64_t address,
                          uint32_t pitch, bool bgra, const uint32_t rect[4], const uint32_t color[4])
{
   const struct fd_dev_id id{gpu_id, chip_id};
   const struct fd_dev_info info = fd_dev_info(&id);
   if (info.chip != A8XX || !info.num_ccu || !address || (address & 63) ||
       !pitch || (pitch & 255) || pitch > 65536 ||
       rect[0] >= rect[2] || rect[1] >= rect[3] || rect[2] > pitch / 4 || rect[3] > 16384)
      return 0;
   const auto &props = info.props;
   const uint64_t cache_bytes = uint64_t(info.num_ccu) *
      (props.sysmem_per_ccu_depth_cache_size + props.sysmem_per_ccu_color_cache_size +
       props.sysmem_vpc_attr_buf_size + props.sysmem_vpc_pos_buf_size + props.sysmem_vpc_bv_pos_buf_size);
   if (cache_bytes > gmem_bytes)
      return 0;
   fd6_gmem_config gmem{}, sysmem{};
   fd6_calc_gmem_cache_offsets(&info, gmem_bytes, &gmem, &sysmem);

   auto value = [](const fd_reg_pair &reg) { return static_cast<uint32_t>(reg.value); };
   CommandStream stream;
   auto event = [&](vgt_event_type id) {
      return stream.packet(CP_EVENT_WRITE, {CP_EVENT_WRITE7_0_EVENT(id) |
         CP_EVENT_WRITE7_0_WRITE_SRC(EV_WRITE_USER_32B)});
   };
   auto idle = [&] { return stream.packet(CP_WAIT_FOR_IDLE, {}); };
   const auto ccu = RB_CCU_CACHE_CNTL(A8XX,
      .depth_cache_size = static_cast<a6xx_ccu_cache_size>(sysmem.depth_cache_fraction),
      .depth_offset = sysmem.depth_ccu_offset,
      .color_cache_size = static_cast<a6xx_ccu_cache_size>(sysmem.color_cache_fraction),
      .color_offset = sysmem.color_ccu_offset);
   const auto gras = GRAS_A2D_BLT_CNTL(A8XX,
      .solid_color = true, .color_format = FMT6_8_8_8_8_UNORM, .mask = 0xf, .ifmt = R2D_UNORM8);
   const auto tpl = TPL1_A2D_BLT_CNTL(A8XX, .type = A6XX_TEX_2D);
   const auto sp = SP_A2D_OUTPUT_INFO(A8XX,
      .ifmt_type = OUTPUT_IFMT_2D_FLOAT, .color_format = FMT6_8_8_8_8_UNORM, .mask = 0xf);
   const auto top_left = GRAS_A2D_DEST_TL(A8XX, .x = rect[0], .y = rect[1]);
   const auto bottom_right = GRAS_A2D_DEST_BR(A8XX, .x = rect[2] - 1, .y = rect[3] - 1);
   const bool eco = info.magic.RB_DBG_ECO_CNTL_blit != info.magic.RB_DBG_ECO_CNTL;
   if (!event(CCU_CLEAN_COLOR) || !event(CCU_INVALIDATE_COLOR) ||
       !event(CCU_RESOLVE_CLEAN) || !idle() || !stream.write(ccu.reg, {value(ccu)}) ||
       !stream.write(REG_A6XX_RB_A2D_PIXEL_CNTL, {0}) ||
       !stream.write(REG_A6XX_RB_A2D_BLT_CNTL, {value(A6XX_RB_A2D_BLT_CNTL(
          .solid_color = true, .color_format = FMT6_8_8_8_8_UNORM, .mask = 0xf, .ifmt = R2D_UNORM8))}) ||
       !stream.write(gras.reg, {value(gras)}) || !stream.write(tpl.reg, {value(tpl)}) ||
       !stream.write(sp.reg, {value(sp)}) ||
       !stream.write(REG_A6XX_RB_A2D_CLEAR_COLOR_DW0, {color[0], color[1], color[2], color[3]}) ||
       !stream.write(top_left.reg, {value(top_left), value(bottom_right)}) ||
       !stream.write(REG_A6XX_RB_A2D_DEST_BUFFER_INFO, {
          value(A6XX_RB_A2D_DEST_BUFFER_INFO(.color_format = FMT6_8_8_8_8_UNORM,
                                            .color_swap = bgra ? WXYZ : WZYX)),
          uint32_t(address), uint32_t(address >> 32), value(A6XX_RB_A2D_DEST_BUFFER_PITCH(pitch))}) ||
       !stream.write(REG_A6XX_RB_A2D_DEST_FLAG_BUFFER_BASE, {0, 0, 0}) ||
       (eco && (!idle() || !stream.write(REG_A6XX_RB_DBG_ECO_CNTL, {info.magic.RB_DBG_ECO_CNTL_blit}))) ||
       (props.blit_wfi_quirk && !idle()) || !stream.packet(CP_BLIT, {CP_BLIT_0_OP(BLIT_OP_SCALE)}) ||
       (eco && (!idle() || !stream.write(REG_A6XX_RB_DBG_ECO_CNTL, {info.magic.RB_DBG_ECO_CNTL}))) ||
       !event(CCU_CLEAN_COLOR) || !event(CACHE_FLUSH7) || !event(CACHE_INVALIDATE7) || !idle() ||
       stream.words > capacity)
      return 0;
   std::copy_n(stream.data.begin(), stream.words, output);
   return stream.words;
}

size_t encode_triangle(uint32_t *output, size_t capacity, uint32_t gpu_id, uint64_t chip_id,
                       uint32_t gmem_bytes, uint64_t target, uint32_t pitch, bool bgra,
                       const uint32_t rect[4], const float viewport[6], const GraphicsRasterState *raster,
                       uint64_t vertex_code, const GraphicsShaderState *vertex,
                       uint64_t pixel_code, const GraphicsShaderState *pixel, uint64_t completion,
                       const GraphicsDrawIndex *index)
{
   const struct fd_dev_id gpu{gpu_id, chip_id};
   const struct fd_dev_info info = fd_dev_info(&gpu);
   if (info.chip != A8XX || !info.num_ccu || !target || (target & 63) ||
       !pitch || (pitch & 255) || pitch > 65536 ||
       rect[0] >= rect[2] || rect[1] >= rect[3] || rect[2] > pitch / 4 || rect[3] > 16384 ||
       !vertex_code || (vertex_code & 127) || !pixel_code || (pixel_code & 127) || !completion || (completion & 7) ||
       !vertex->instruction_groups || !pixel->instruction_groups ||
       vertex->instruction_groups > info.props.instr_cache_size || pixel->instruction_groups > info.props.instr_cache_size)
      return 0;

   const auto &props = info.props;
   const uint64_t cache_bytes = uint64_t(info.num_ccu) *
      (props.sysmem_per_ccu_depth_cache_size + props.sysmem_per_ccu_color_cache_size +
       props.sysmem_vpc_attr_buf_size + props.sysmem_vpc_pos_buf_size + props.sysmem_vpc_bv_pos_buf_size);
   if (cache_bytes > gmem_bytes)
      return 0;
   fd6_gmem_config gmem{}, sysmem{};
   fd6_calc_gmem_cache_offsets(&info, gmem_bytes, &gmem, &sysmem);

   CommandStream stream;
   auto event = [&](vgt_event_type id) {
      return stream.packet(CP_EVENT_WRITE, {CP_EVENT_WRITE7_0_EVENT(id) |
         CP_EVENT_WRITE7_0_WRITE_SRC(EV_WRITE_USER_32B)});
   };
   auto idle = [&] { return stream.packet(CP_WAIT_FOR_IDLE, {}); };
   const auto reg = [&](const fd_reg_pair &entry) {
      if (!entry.reg)
         return true;
      return entry.is_address ?
         stream.write(entry.reg, {uint32_t(entry.value), uint32_t(entry.value >> 32)}) :
         stream.write(entry.reg, {uint32_t(entry.value)});
   };
   if (!idle() || !event(CCU_CLEAN_COLOR) || !event(CCU_INVALIDATE_COLOR) ||
       !event(CACHE_INVALIDATE7) || !idle() ||
       !stream.packet(CP_THREAD_CONTROL, {CP_THREAD_CONTROL_0_THREAD(CP_SET_THREAD_BR) |
                                          CP_THREAD_CONTROL_0_CONCURRENT_BIN_DISABLE}) ||
       !stream.packet(CP_SET_MARKER, {A8XX_CP_SET_MARKER_0_MODE(RM6_DIRECT_RENDER)}) ||
       !stream.packet(CP_SKIP_IB2_ENABLE_GLOBAL, {0}) ||
       !stream.packet(CP_SET_VISIBILITY_OVERRIDE, {1}) || !stream.packet(CP_SET_MODE, {0}) ||
       !reg(RB_CCU_CACHE_CNTL(A8XX,
          .depth_cache_size = static_cast<a6xx_ccu_cache_size>(sysmem.depth_cache_fraction),
          .depth_offset = sysmem.depth_ccu_offset,
          .color_cache_size = static_cast<a6xx_ccu_cache_size>(sysmem.color_cache_fraction),
          .color_offset = sysmem.color_ccu_offset)))
      return 0;

   const auto marker_pos = stream.words;
   if (!stream.append(0) || !stream.append(1) || !stream.append(0))
      return 0;
   for (const auto &entry : info.magic_raw) {
      if (!entry.reg)
         break;
      if (!stream.append(entry.reg) || !stream.append(entry.value))
         return 0;
   }
   stream.data[marker_pos] = pm4_pkt7_hdr(CP_NON_CONTEXT_REG_BUNCH, stream.words - marker_pos - 1);

   const auto wave = pixel->double_wave ? THREAD128 : THREAD64;
   constexpr uint32_t unused = 0xfc;
   if (!stream.registers(CP_CONTEXT_REG_BUNCH, {
      VPC_ATTR_BUF_GMEM_SIZE(A8XX, sysmem.vpc_attr_buf_size),
      VPC_ATTR_BUF_GMEM_BASE(A8XX, sysmem.vpc_attr_buf_offset),
      PC_ATTR_BUF_GMEM_SIZE(A8XX, sysmem.vpc_attr_buf_size),
      VPC_POS_BUF_GMEM_SIZE(A8XX, sysmem.vpc_pos_buf_size),
      VPC_POS_BUF_GMEM_BASE(A8XX, sysmem.vpc_pos_buf_offset),
      PC_POS_BUF_GMEM_SIZE(A8XX, sysmem.vpc_pos_buf_size),
      VPC_BV_POS_BUF_GMEM_BASE(A8XX, sysmem.vpc_bv_pos_buf_offset),
      VPC_BV_POS_BUF_GMEM_SIZE(A8XX, sysmem.vpc_bv_pos_buf_size),
      PC_BV_POS_BUF_GMEM_SIZE(A8XX, sysmem.vpc_bv_pos_buf_size),
   }))
      return 0;
   if (!stream.registers(CP_CONTEXT_REG_BUNCH, {
      A6XX_SP_MODE_CNTL(.constant_demotion_enable = true, .isammode = ISAMMODE_GL),
      SP_UPDATE_CNTL(A8XX, .vs_state = true, .hs_state = true, .ds_state = true, .gs_state = true,
                     .fs_state = true, .gfx_uav = true, .gfx_shared_const = true, .gfx_bindless = 0xff),
      SP_VS_CONST_CONFIG(A8XX, .constlen = vertex->constlen, .enabled = true),
      SP_HS_CONST_CONFIG(A8XX), SP_DS_CONST_CONFIG(A8XX), SP_GS_CONST_CONFIG(A8XX),
      SP_PS_CONST_CONFIG(A8XX, .constlen = pixel->constlen, .enabled = true),
      A6XX_SP_VS_CONFIG(.enabled = true), A6XX_SP_PS_CONFIG(.enabled = true),
      A6XX_SP_HS_CONFIG(), A6XX_SP_DS_CONFIG(), A6XX_SP_GS_CONFIG(),
      A6XX_SP_VS_CNTL_0(.halfregfootprint = vertex->half_registers, .fullregfootprint = vertex->full_registers,
                      .branchstack = vertex->branchstack, .earlypreamble = bool(vertex->preamble),
                      .mergedregs = bool(vertex->merged_registers)),
      A6XX_SP_VS_INSTR_SIZE(vertex->instruction_groups), A6XX_SP_VS_PROGRAM_COUNTER_OFFSET(0),
      A6XX_SP_VS_BASE(.qword = vertex_code), A6XX_SP_VS_PVT_MEM_PARAM(), A6XX_SP_VS_PVT_MEM_BASE(),
      A6XX_SP_VS_PVT_MEM_SIZE(), A6XX_SP_VS_PVT_MEM_STACK_OFFSET(), SP_VS_VGS_CNTL(A8XX, 0),
      A6XX_SP_PS_CNTL_0(.halfregfootprint = pixel->half_registers, .fullregfootprint = pixel->full_registers,
                      .branchstack = pixel->branchstack, .threadsize = wave, .inoutregoverlap = true,
                      .earlypreamble = bool(pixel->preamble), .mergedregs = bool(pixel->merged_registers)),
      A6XX_SP_PS_INSTR_SIZE(pixel->instruction_groups), A6XX_SP_PS_PROGRAM_COUNTER_OFFSET(0),
      A6XX_SP_PS_BASE(.qword = pixel_code), A6XX_SP_PS_PVT_MEM_PARAM(), A6XX_SP_PS_PVT_MEM_BASE(),
      A6XX_SP_PS_PVT_MEM_SIZE(), A6XX_SP_PS_PVT_MEM_STACK_OFFSET(), SP_PS_VGS_CNTL(A8XX, 0),
      RB_PS_CNTL(A8XX),
   }))
      return 0;

   for (const auto &entry : {
      A6XX_VFD_MODE_CNTL(.vertex = true, .instance = true), A6XX_RB_MODE_CNTL(.dword = 0x10),
      PC_VS_INPUT_CNTL(A8XX, .sideband_cnt = uint32_t(vertex->vertex_id != unused)),
      A6XX_VFD_CNTL_0(), A6XX_VFD_CNTL_1(.regid4vtx = vertex->vertex_id, .regid4inst = unused,
                                        .regid4primid = unused, .regid4viewid = unused),
      A6XX_VFD_CNTL_6(), A6XX_VFD_INDEX_OFFSET(), A6XX_VFD_INSTANCE_START_OFFSET(),
      A6XX_SP_VS_OUTPUT_REG(0, .a_regid = vertex->position_or_color, .a_compmask = 0xf),
      A6XX_SP_VS_VPC_DEST_REG(0), A6XX_SP_VS_OUTPUT_CNTL(.out = 1),
      VPC_VS_CNTL(A8XX, .stride_in_vpc = 4, .positionloc = 0, .psizeloc = 0xff),
      VPC_VS_CLIP_CULL_CNTL(A8XX, .clip_dist_03_loc = 0xff, .clip_dist_47_loc = 0xff),
      VPC_VS_SIV_CNTL(A8XX, .layerloc = 0xff, .viewloc = 0xff, .shadingrateloc = 0xff),
      PC_VS_CNTL(A8XX, .stride_in_vpc = 4), PC_PS_CNTL(A8XX), PC_CNTL(A8XX), VPC_PC_CNTL(A8XX),
      VPC_PS_CNTL(A8XX, .primidloc = 0xff, .viewidloc = 0xff),
      VPC_VARYING_LM_TRANSFER_CNTL_DISABLE(A8XX, 0, .dword = UINT32_MAX),
      VPC_VARYING_LM_TRANSFER_CNTL_DISABLE(A8XX, 1, .dword = UINT32_MAX),
      VPC_VARYING_LM_TRANSFER_CNTL_DISABLE(A8XX, 2, .dword = UINT32_MAX),
      VPC_VARYING_LM_TRANSFER_CNTL_DISABLE(A8XX, 3, .dword = UINT32_MAX),
      SP_REG_PROG_ID_0(A8XX, .dword = 0xfcfcfcfc),
      SP_REG_PROG_ID_1(A8XX, .dword = 0xfcfcfcfc),
      SP_REG_PROG_ID_2(A8XX, .dword = 0xfcfcfcfc),
      SP_REG_PROG_ID_3(A8XX, .dword = 0x0000fcfc),
      SP_LB_PARAM_LIMIT(A8XX, .primallocthreshold = props.prim_alloc_threshold),
      RB_LB_PARAM_LIMIT(A8XX, props.prim_alloc_threshold),
      SP_PS_CNTL_1(A8XX, .defer_wave_alloc_dis = true, .evict_buf_mode = 1),
      SP_PS_WAVE_CNTL(A8XX, .threadsize = wave),
      A6XX_SP_PS_INITIAL_TEX_LOAD_CNTL(.ij_write_disable = true, .constslotid = 0x1ff,
                                      .constslotid4coord = 0x1ff),
      A6XX_SP_PS_OUTPUT_CNTL(.depth_regid = unused, .sampmask_regid = unused, .stencilref_regid = unused),
      A6XX_SP_PS_OUTPUT_REG(0, .regid = pixel->position_or_color & 0xff,
                            .half_precision = bool(pixel->position_or_color & HALF_REG_ID)),
      A6XX_SP_PS_OUTPUT_MASK(.dword = 0xf), A6XX_RB_PS_OUTPUT_MASK(.dword = 0xf),
      SP_PS_OUTPUT_CONST_CNTL(A8XX, .enabled = bool(pixel->color_aliases)),
      SP_PS_OUTPUT_CONST_MASK(A8XX, .dword = pixel->color_aliases),
   })
      if (!reg(entry))
         return 0;

   for (const auto &entry : {
      RB_CNTL(A8XX, .render_mode = RENDERING_PASS, .buffers_location = BUFFERS_IN_SYSMEM),
      RB_BUFFER_CNTL(A8XX, .z_sysmem = true, .s_sysmem = true, .rt0_sysmem = true, .rt1_sysmem = true,
                     .rt2_sysmem = true, .rt3_sysmem = true, .rt4_sysmem = true, .rt5_sysmem = true,
                     .rt6_sysmem = true, .rt7_sysmem = true),
      RB_CLEAR_TARGET(A8XX, .clear_mode = CLEAR_MODE_SYSMEM),
      RB_RENDER_CNTL(A8XX), GRAS_SU_RENDER_CNTL(A8XX), SP_RENDER_CNTL(A8XX), GRAS_MODE_CNTL(A8XX, 2),
      GRAS_SC_BIN_CNTL(A8XX), GRAS_SC_CNTL(A8XX, .ccusinglecachelinesize = 2),
      GRAS_CL_CNTL(A8XX, .znear_clip_disable = !raster->depth_clip, .zfar_clip_disable = !raster->depth_clip,
                   .vp_clip_code_ignore = true, .zero_gb_scale_z = true, .z_clamp_enable = true),
      GRAS_SU_CNTL(A8XX, .cull_front = bool(raster->cull_front), .cull_back = bool(raster->cull_back),
                   .front_cw = bool(raster->front_clockwise)),
      GRAS_CL_INTERP_CNTL(A8XX), A6XX_RB_INTERP_CNTL(), A6XX_RB_PS_INPUT_CNTL(),
      VPC_RAST_CNTL(A8XX, POLYMODE6_TRIANGLES), PC_DGEN_RAST_CNTL(A8XX, POLYMODE6_TRIANGLES),
      GRAS_RAST_CNTL(A8XX, POLYMODE6_TRIANGLES), VPC_PS_RAST_CNTL(A8XX, POLYMODE6_TRIANGLES),
      GRAS_SU_STEREO_CNTL(A8XX), VPC_RAST_STREAM_CNTL(A8XX),
      GRAS_SC_WINDOW_SCISSOR_TL(A8XX, .x = rect[0], .y = rect[1]),
      GRAS_SC_WINDOW_SCISSOR_BR(A8XX, .x = rect[2] - 1, .y = rect[3] - 1),
      GRAS_SC_VIEWPORT_SCISSOR_TL(A8XX, 0, .x = rect[0], .y = rect[1]),
      GRAS_SC_VIEWPORT_SCISSOR_BR(A8XX, 0, .x = rect[2] - 1, .y = rect[3] - 1),
      GRAS_SC_SCREEN_SCISSOR_TL(A8XX, 0, .x = rect[0], .y = rect[1]),
      GRAS_SC_SCREEN_SCISSOR_BR(A8XX, 0, .x = rect[2] - 1, .y = rect[3] - 1),
      GRAS_CL_VIEWPORT_XOFFSET(A8XX, 0, viewport[0] + viewport[2] * 0.5f),
      GRAS_CL_VIEWPORT_XSCALE(A8XX, 0, viewport[2] * 0.5f),
      GRAS_CL_VIEWPORT_YOFFSET(A8XX, 0, viewport[1] + viewport[3] * 0.5f),
      GRAS_CL_VIEWPORT_YSCALE(A8XX, 0, -viewport[3] * 0.5f),
      GRAS_CL_VIEWPORT_ZOFFSET(A8XX, 0, viewport[4]),
      GRAS_CL_VIEWPORT_ZSCALE(A8XX, 0, viewport[5] - viewport[4]),
      GRAS_CL_VIEWPORT_ZCLAMP_MIN(A8XX, 0, viewport[4]),
      GRAS_CL_VIEWPORT_ZCLAMP_MAX(A8XX, 0, viewport[5]),
      A6XX_TPL1_RAS_MSAA_CNTL(MSAA_ONE), A6XX_TPL1_DEST_MSAA_CNTL(.msaa_disable = true),
      GRAS_SC_RAS_MSAA_CNTL(A8XX, MSAA_ONE), GRAS_SC_DEST_MSAA_CNTL(A8XX, .msaa_disable = true),
      A6XX_RB_RAS_MSAA_CNTL(MSAA_ONE), A6XX_RB_DEST_MSAA_CNTL(.msaa_disable = true),
      A6XX_RB_DEPTH_CNTL(), GRAS_SU_DEPTH_CNTL(A8XX), A6XX_RB_STENCIL_CNTL(), GRAS_SU_STENCIL_CNTL(A8XX),
      GRAS_LRZ_CNTL(A8XX, 0), A6XX_RB_LRZ_CNTL(0), GRAS_LRZ_CNTL2(A8XX, 0),
      A6XX_SP_PS_MRT_CNTL(.mrt = 1), A6XX_RB_PS_MRT_CNTL(.mrt = 1),
      A6XX_SP_PS_MRT_REG(0, .color_format = FMT6_8_8_8_8_UNORM),
      A6XX_RB_MRT_CONTROL(0, .component_enable = raster->write_mask),
      SP_MRT_BLEND_CNTL_REG(A8XX, 0, .component_write_mask = raster->write_mask),
      SP_BLEND_CNTL(A8XX), A6XX_RB_BLEND_CNTL(.sample_mask = 0xffff),
      A6XX_RB_SRGB_CNTL(0), A6XX_SP_SRGB_CNTL(0),
      RB_MRT_BUF_INFO(A8XX, 0, .color_format = FMT6_8_8_8_8_UNORM, .color_swap = bgra ? WXYZ : WZYX),
      A6XX_RB_MRT_PITCH(0, pitch), A6XX_RB_MRT_ARRAY_PITCH(0, 0),
      A6XX_RB_MRT_BASE(0, .qword = target), A6XX_RB_MRT_BASE_GMEM(0, 0),
      A6XX_RB_WINDOW_OFFSET(), A6XX_RB_RESOLVE_WINDOW_OFFSET(), SP_WINDOW_OFFSET(A8XX),
      A6XX_TPL1_WINDOW_OFFSET(), A6XX_RB_PS_OUTPUT_CNTL(), A6XX_RB_DITHER_CNTL(), SP_DITHER_CNTL(A8XX),
   })
      if (!reg(entry))
         return 0;

   const uint32_t done_low = uint32_t(completion);
   const uint32_t done_high = uint32_t(completion >> 32);
   const uint32_t triangle = CP_DRAW_INDX_OFFSET_0_PRIM_TYPE(DI_PT_TRILIST) |
                             CP_DRAW_INDX_OFFSET_0_VIS_CULL(IGNORE_VISIBILITY);
   if (!stream.packet(CP_MEM_WRITE, {done_low, done_high, 0}) ||
       !stream.packet(CP_WAIT_MEM_WRITES, {}))
      return 0;
   const bool drawn = index ? stream.packet(CP_DRAW_INDX_OFFSET,
      {triangle | CP_DRAW_INDX_OFFSET_0_SOURCE_SELECT(DI_SRC_SEL_DMA) |
         CP_DRAW_INDX_OFFSET_0_INDEX_SIZE(index->stride == 2 ? INDEX4_SIZE_16_BIT : INDEX4_SIZE_32_BIT),
       1, 3, index->first, uint32_t(index->address), uint32_t(index->address >> 32), index->entries})
      : stream.packet(CP_DRAW_INDX_OFFSET,
         {triangle | CP_DRAW_INDX_OFFSET_0_SOURCE_SELECT(DI_SRC_SEL_AUTO_INDEX), 1, 3});
   if (!drawn || !stream.packet(CP_EVENT_WRITE, {CP_EVENT_WRITE7_0_EVENT(RB_DONE_TS) |
          CP_EVENT_WRITE7_0_WRITE_SRC(EV_WRITE_USER_32B) | CP_EVENT_WRITE7_0_WRITE_ENABLED,
          done_low, done_high, 1}) ||
       !stream.packet(CP_WAIT_REG_MEM, {CP_WAIT_REG_MEM_0_FUNCTION(WRITE_EQ) | CP_WAIT_REG_MEM_0_POLL(POLL_MEMORY),
          done_low, done_high, 1, UINT32_MAX, 16}) ||
      !event(CCU_CLEAN_COLOR) || !event(CACHE_FLUSH7) || !event(CACHE_INVALIDATE7) || !idle() || stream.words > capacity)
      return 0;
   std::copy_n(stream.data.begin(), stream.words, output);
   return stream.words;
}
