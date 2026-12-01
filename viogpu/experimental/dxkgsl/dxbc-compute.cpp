/* SPDX-License-Identifier: MIT */
#include "dxbc-compute.h"

#include "dxbc/dxbc_container.h"
#include "dxbc/dxbc_converter.h"
#include "ir/ir_builder.h"
#include "ir/ir_legalize.h"
#include "spirv/spirv_builder.h"
#include "spirv/spirv_mapping.h"

bool translate_compute_tokens(const uint32_t *tokens, uint32_t count, std::vector<uint32_t> &spirv)
{
   if (!tokens || count < 2 || count > 16384 || tokens[1] != count ||
       (tokens[0] != 0x00050050 && tokens[0] != 0x00050051))
      return false;

   // A compute shader needs no vertex-style input or output signature.
   // The WDK supplies the token stream, so restore the DXBC chunk framing.
   std::vector<uint32_t> container{
      0x43425844, 0, 0, 0, 0, 1, (21 + count) * 4, 3,
      44, 60, 76,
      0x4e475349, 8, 0, 8, // ISGN
      0x4e47534f, 8, 0, 8, // OSGN
      0x58454853, count * 4, // SHEX
   };
   container.insert(container.end(), tokens, tokens + count);
   return translate_dxbc(container.data(), container.size(), spirv);
}

bool translate_dxbc(const uint32_t *container, size_t words, std::vector<uint32_t> &spirv)
{
   using namespace dxbc_spv;
   dxbc::Container parsed(container, words * sizeof(uint32_t));
   if (!parsed)
      return false;

   const dxbc::Converter::Options convert_options{};
   dxbc::Converter converter(std::move(parsed), convert_options);
   ir::Builder ir;
   if (!converter.convertShader(ir))
      return false;

   ir::CompileOptions options{};
   options.cseOptions.relocateDescriptorLoad = true;
   options.descriptorIndexing.optimizeDescriptorIndexing = true;
   ir::legalizeIr(ir, options);

   spirv::BasicResourceMapping mapping{};
   spirv::SpirvBuilder::Options output{};
   output.supportedRoundModesF16 = output.supportedRoundModesF32 =
      output.supportedRoundModesF64 = ir::RoundMode::eNearestEven | ir::RoundMode::eZero;
   output.supportedDenormModesF16 = output.supportedDenormModesF32 =
      output.supportedDenormModesF64 = ir::DenormMode::eFlush | ir::DenormMode::ePreserve;
   spirv::SpirvBuilder builder(ir, mapping, output);
   builder.buildSpirvBinary();
   size_t bytes = 0;
   builder.getSpirvBinary(bytes, nullptr);
   if (!bytes || bytes % sizeof(uint32_t))
      return false;
   std::vector<uint32_t> compiled(bytes / sizeof(uint32_t));
   builder.getSpirvBinary(bytes, compiled.data());
   spirv.swap(compiled);
   return true;
}
