/* SPDX-License-Identifier: MIT */
#pragma once

namespace droidvm::adreno {

// Pure bounds calculation shared by the WDK callback and the sanitizer fixture.
// No address reservation, allocation or runtime association is created here.
inline HRESULT buffer_alias_span(const Resource &parent, uint64_t relative, uint64_t bytes,
                                 uint64_t &absolute)
{
   absolute = 0;
   if (!parent.storage || parent.storage.get() != parent.heap || !parent.heap ||
       !parent.heap->allocation || parent.pitch || !bytes || relative % heap_alignment ||
       parent.offset % heap_alignment || bytes > (UINT32_MAX & ~(heap_alignment - 1)))
      return E_INVALIDARG;
   const auto &allocation = *parent.heap->allocation;
   if (!allocation.handle || !allocation.address || allocation.uav_bytes ||
       allocation.address > UINT64_MAX - allocation.bytes ||
       parent.offset > allocation.bytes || parent.bytes > allocation.bytes - parent.offset ||
       relative > parent.bytes || bytes > parent.bytes - relative ||
       relative > allocation.bytes - parent.offset)
      return E_INVALIDARG;
   const uint64_t offset = parent.offset + relative;
   const uint64_t rounded = (bytes + heap_alignment - 1) & ~(heap_alignment - 1);
   if (rounded > allocation.bytes - offset)
      return E_INVALIDARG;
   absolute = offset;
   return S_OK;
}

inline bool alias_resource_slot_free(Device &device, const void *pointer)
{
   const auto start = reinterpret_cast<uintptr_t>(pointer);
   if (!start || start % alignof(Resource) || start > UINTPTR_MAX - sizeof(Resource))
      return false;
   const auto overlaps = [start](const void *other, size_t size) {
      const auto base = reinterpret_cast<uintptr_t>(other);
      return base && base <= UINTPTR_MAX - size && start < base + size && base < start + sizeof(Resource);
   };
   if (overlaps(&device, sizeof(Device)))
      return false;
   for (auto *heap = device.heaps; heap; heap = heap->next)
      if (overlaps(heap, sizeof(Heap)))
         return false;
   for (auto *resource = device.resources; resource; resource = resource->next)
      if (overlaps(resource, sizeof(Resource)))
         return false;
   return true;
}

} // namespace droidvm::adreno
