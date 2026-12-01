/* SPDX-License-Identifier: MIT */
#pragma once

#include <array>
#include <cstdint>

namespace droidvm::adreno {

struct BufferRange {
   uint64_t iova;
   uint64_t bytes;
   uint64_t offset;
};

using BufferCopyPacket = std::array<uint32_t, 7>;

constexpr uint32_t odd_parity(uint32_t value)
{
   value ^= value >> 16;
   value ^= value >> 8;
   value ^= value >> 4;
   return (0x9669u >> (value & 0xf)) & 1;
}

constexpr uint32_t type7(uint32_t opcode, uint32_t payload_dwords)
{
   return 0x70000000u | payload_dwords | (odd_parity(payload_dwords) << 15) |
          (opcode << 16) | (odd_parity(opcode) << 23);
}

constexpr bool encode_buffer_copy(BufferRange source, BufferRange destination,
                                  uint64_t bytes, BufferCopyPacket &packet)
{
   if (!bytes || bytes / 4 > UINT32_MAX ||
       ((source.iova | source.offset | destination.iova | destination.offset | bytes) & 3) ||
       !source.iova || !destination.iova ||
       source.bytes > UINT64_MAX - source.iova || destination.bytes > UINT64_MAX - destination.iova ||
       source.offset > source.bytes || bytes > source.bytes - source.offset ||
       destination.offset > destination.bytes || bytes > destination.bytes - destination.offset)
      return false;

   const uint64_t src = source.iova + source.offset;
   const uint64_t dst = destination.iova + destination.offset;
   if (src < dst + bytes && dst < src + bytes)
      return false;

   packet = {
      type7(0x75, 5), /* CP_MEMCPY */
      static_cast<uint32_t>(bytes / 4),
      static_cast<uint32_t>(src), static_cast<uint32_t>(src >> 32),
      static_cast<uint32_t>(dst), static_cast<uint32_t>(dst >> 32),
      type7(0x12, 0), /* CP_WAIT_MEM_WRITES */
   };
   return true;
}

static_assert(type7(0x75, 5) == 0x70758005u);
static_assert(type7(0x12, 0) == 0x70928000u);

}
