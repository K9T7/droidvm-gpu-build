/* SPDX-License-Identifier: MIT */
#include "adreno-compute-packet.h"
#include "dxbc-compute.h"
#include "root-data-shader-tokens.h"
#include "shader-probe-dxbc-tokens.h"
#include <cstdio>
#include <cstring>
#include <vector>

int main()
{
   unsigned checks = 0, failed = 0;
   const auto check = [&](bool value, const char *name) {
      ++checks;
      if (!value) { ++failed; std::printf("FAIL %s\n", name); }
   };
   uint32_t commands[256]{};
   unsigned char binary[4096]{};
   size_t bytes = 0;
   const uint32_t groups[]{1, 1, 1};
   std::vector<uint32_t> legacy, cbv;
   check(translate_compute_tokens(probe_tokens, probe_tokens[1], legacy), "legacy token translation");
   check(translate_compute_tokens(root_data_tokens, root_data_tokens[1], cbv), "b0 u0 token translation");
   const auto compile = [&](const std::vector<uint32_t> &spirv, const ComputeRootData *root) {
      return compile_compute_kernel_with_root_data(spirv.data(), spirv.size(), 6850, UINT64_C(0x44050000),
         UINT64_C(0x100000000), 256, root, UINT64_C(0x300000000), UINT64_C(0x300001000),
         groups, commands, 256, binary, sizeof(binary), &bytes);
   };
   check(compile(legacy, nullptr) && bytes, "legacy native u0 code generation");
   check(!compile(cbv, nullptr), "CBV shader needs explicit b0 input");
   ComputeRootData constants{};
   constants.constant_count = 4;
   constants.constants[0] = 7; constants.constants[1] = 0x1234abcdu;
   check(compile(cbv, &constants) && bytes, "root constants native specialization");
   std::vector<unsigned char> first(binary, binary + bytes);
   constants.constants[1] ^= 0x55aa55aa;
   check(compile(cbv, &constants) && bytes &&
         (first.size() != bytes || std::memcmp(first.data(), binary, bytes)), "different root words change native code");
   ComputeRootData buffer{};
   buffer.address = UINT64_C(0x200000000); buffer.bytes = 256;
   check(compile(cbv, &buffer) && bytes, "bounded real GPU CBV native loads");
   buffer.bytes = 4;
   check(!compile(cbv, &buffer), "shader CBV read cannot cross descriptor bound");
   buffer.bytes = 256; ++buffer.address;
   check(!compile(cbv, &buffer), "CBV base alignment guard");
   std::vector<uint32_t> b1_tokens(std::begin(root_data_tokens), std::end(root_data_tokens)), b1;
   unsigned renamed = 0;
   for (size_t i = 2; i + 1 < b1_tokens.size(); ++i)
      if ((b1_tokens[i] & 0xfffff000u) == 0x00208000u) {
         b1_tokens[i + 1] = 1; // Rename the declaration and both b0 operands.
         ++renamed;
      }
   buffer.address &= ~UINT64_C(255);
   check(renamed == 3 && translate_compute_tokens(b1_tokens.data(), b1_tokens[1], b1) && !compile(b1, &buffer),
         "unimplemented b1 shader stays outside admission");
   std::printf("Root data native compiler checks=%u failures=%u\n", checks, failed);
   return failed ? 1 : 0;
}
