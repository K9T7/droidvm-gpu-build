/* SPDX-License-Identifier: MIT */
#pragma once

#include <stddef.h>
#include <stdbool.h>
#include <stdint.h>

struct fd_dev_info;
struct ir3_shader_variant;

struct GraphicsShaderState {
   uint32_t position_or_color;
   uint32_t color_aliases;
   uint32_t vertex_id;
   uint32_t instruction_groups;
   uint32_t full_registers;
   uint32_t half_registers;
   uint32_t constlen;
   uint32_t branchstack;
   uint32_t preamble;
   uint32_t merged_registers;
   uint32_t double_wave;
};

struct GraphicsRasterState {
   uint32_t front_clockwise;
   uint32_t cull_front;
   uint32_t cull_back;
   uint32_t depth_clip;
   uint32_t write_mask;
};

struct GraphicsDrawIndex {
   uint64_t address;
   uint32_t stride;
   uint32_t first;
   uint32_t entries;
};

#ifdef __cplusplus
extern "C" {
#endif

/* A8xx direct compute for the first shader probe: no descriptors, dynamically
 * bound GPU address, no scratch or shared memory, and a coherent output. */
size_t encode_compute_probe(uint32_t *output, size_t capacity,
                            const struct fd_dev_info *device, const struct ir3_shader_variant *shader,
                            uint64_t shader_address, uint64_t completion_address,
                            const uint32_t groups[3]);
size_t encode_color_clear(uint32_t *output, size_t capacity, uint32_t gpu_id,
                          uint64_t chip_id, uint32_t gmem_bytes, uint64_t address,
                          uint32_t pitch, bool bgra, const uint32_t rect[4], const uint32_t color[4]);
size_t encode_triangle(uint32_t *output, size_t capacity, uint32_t gpu_id, uint64_t chip_id,
                       uint32_t gmem_bytes, uint64_t target, uint32_t pitch, bool bgra,
                       const uint32_t rect[4], const float viewport[6], const struct GraphicsRasterState *raster,
                       uint64_t vertex_code, const struct GraphicsShaderState *vertex,
                       uint64_t pixel_code, const struct GraphicsShaderState *pixel,
                       uint64_t completion, const struct GraphicsDrawIndex *index);

size_t compile_compute_probe(uint32_t gpu_id, uint64_t chip_id, uint64_t output_address,
                             uint64_t shader_address, uint64_t completion_address,
                             uint32_t *stream, size_t stream_capacity,
                             void *binary, size_t binary_capacity, size_t *binary_size);
/* Optional b0 input: root words specialize constants, or a real GPU CBV
 * supplies bounded reads. Zero fields preserve the original u0-only compiler. */
struct ComputeRootData {
   uint64_t address;
   uint32_t bytes;
   uint32_t constant_count;
   uint32_t constants[16];
};
size_t compile_compute_kernel_with_root_data(const uint32_t *spirv, size_t spirv_words,
                              uint32_t gpu_id, uint64_t chip_id, uint64_t output_address, uint32_t output_bytes,
                              const struct ComputeRootData *root_data,
                              uint64_t shader_address, uint64_t completion_address,
                              const uint32_t groups[3], uint32_t *stream, size_t stream_capacity, void *binary,
                              size_t binary_capacity, size_t *binary_size);

size_t compile_compute_kernel(const uint32_t *spirv, size_t spirv_words, uint32_t gpu_id, uint64_t chip_id,
                              uint64_t output_address, uint32_t output_bytes,
                              uint64_t shader_address, uint64_t completion_address,
                              const uint32_t groups[3], uint32_t *stream, size_t stream_capacity, void *binary,
                              size_t binary_capacity, size_t *binary_size);

size_t compile_graphics_stage(const uint32_t *spirv, size_t spirv_words, uint32_t gpu_id, uint64_t chip_id,
                             int vertex, struct GraphicsShaderState *state,
                             void *binary, size_t binary_capacity);

#ifdef __cplusplus
}
#endif
