/* SPDX-License-Identifier: MIT */
#include "adapter.cpp"
#include <cstdio>
#include <type_traits>

using namespace droidvm::adreno;
static_assert(std::is_same_v<decltype(&create_heap), PFND3D12DDI_CREATEHEAPANDRESOURCE_0003>);
static_assert(std::is_same_v<decltype(&destroy_heap), PFND3D12DDI_DESTROYHEAPANDRESOURCE>);

namespace {
struct Fake {
   std::map<D3DKMT_HANDLE, std::vector<uint32_t>> memory;
   D3DKMT_HANDLE next = 1;
   unsigned allocated = 0, released = 0, associated = 0, errors = 0;
   bool fail_page_in = false, fail_release = false;
};
void CALLBACK error(D3D10DDI_HRTDEVICE handle, HRESULT) { ++static_cast<Fake *>(handle.handle)->errors; }
HRESULT CALLBACK allocate_memory(HANDLE handle, D3DDDICB_ALLOCATE *request)
{
   auto &fake = *static_cast<Fake *>(handle);
   if (request->NumAllocations != 1)
      return E_INVALIDARG;
   auto &allocation = request->pAllocationInfo[0];
   const auto *info = static_cast<const VIOGPU_WDDM_ALLOCATION_INFO *>(allocation.pPrivateDriverData);
   allocation.hAllocation = fake.next++;
   fake.memory.emplace(allocation.hAllocation, std::vector<uint32_t>(info->Size / 4));
   request->hKMResource = request->hResource ? allocation.hAllocation : 0;
   fake.associated += request->hResource != nullptr;
   ++fake.allocated;
   return S_OK;
}
HRESULT CALLBACK release_memory(HANDLE handle, const D3DDDICB_DEALLOCATE *request)
{
   auto &fake = *static_cast<Fake *>(handle);
   if (fake.fail_release)
      return E_ACCESSDENIED;
   if (request->NumAllocations != 1 || !request->HandleList || !fake.memory.erase(request->HandleList[0]))
      return E_INVALIDARG;
   ++fake.released;
   return S_OK;
}
HRESULT CALLBACK create_paging_queue(HANDLE, D3DDDICB_CREATEPAGINGQUEUE *request)
{
   request->hPagingQueue = 1;
   request->hSyncObject = 2;
   return S_OK;
}
HRESULT CALLBACK make_resident(HANDLE handle, D3DDDI_MAKERESIDENT *)
{
   return static_cast<Fake *>(handle)->fail_page_in ? E_OUTOFMEMORY : S_OK;
}
HRESULT CALLBACK evict_memory(HANDLE, D3DDDICB_EVICT *) { return S_OK; }
HRESULT CALLBACK map_memory(HANDLE handle, D3DDDICB_LOCK2 *request)
{
   auto &memory = static_cast<Fake *>(handle)->memory;
   const auto found = memory.find(request->hAllocation);
   if (found == memory.end())
      return E_INVALIDARG;
   request->pData = found->second.data();
   return S_OK;
}
HRESULT CALLBACK unmap_memory(HANDLE, const D3DDDICB_UNLOCK2 *) { return S_OK; }
}

int main()
{
   Fake fake;
   RuntimeContext context{};
   context.runtime_device = &fake;
   context.native.ContextId = 1; // Pre-opened fixture domain; no device API.
   context.native.VaStart = 0x100000;
   context.native.VaSize = 0x1000000;
   D3DDDI_DEVICECALLBACKS kernel{};
   kernel.pfnAllocateCb = allocate_memory;
   kernel.pfnDeallocateCb = release_memory;
   kernel.pfnCreatePagingQueueCb = create_paging_queue;
   kernel.pfnMakeResidentCb = make_resident;
   kernel.pfnEvictCb = evict_memory;
   kernel.pfnLock2Cb = map_memory;
   kernel.pfnUnlock2Cb = unmap_memory;
   D3D12DDI_CORELAYER_DEVICECALLBACKS_0003 user{};
   user.pfnSetErrorCb = error;
   Device device(context, kernel, user, {}), foreign(context, kernel, user, {});
   const D3D12DDI_HDEVICE handle{&device}, foreign_handle{&foreign};
   unsigned checks = 0, failures = 0;
   const auto check = [&](bool value, const char *name) {
      ++checks;
      if (!value) { ++failures; std::printf("FAIL %s\n", name); }
   };
   D3D12DDIARG_CREATEHEAP_0001 desc{};
   desc.ByteSize = heap_alignment;
   desc.Flags = D3D12DDI_HEAP_FLAG_BUFFERS;
   desc.CPUPageProperty = D3D12DDI_CPU_PAGE_PROPERTY_WRITE_BACK;
   alignas(Heap) unsigned char slot[sizeof(Heap)];
   const D3D12DDI_HHEAP heap{slot};
   const auto sizes = heap_size(handle, &desc, nullptr);
   check(sizes.Heap == sizeof(Heap) && !sizes.Resource, "independent heap sizes");
   check(create_heap(handle, &desc, heap, {}, nullptr, nullptr, {}) == S_OK &&
         fake.allocated == 1 && !fake.associated && !device.heaps->resource &&
         !device.heaps->allocation->associated && !device.heaps->allocation->runtime_resource,
         "individual allocation without runtime association");
   check(create_heap(handle, &desc, heap, {}, nullptr, nullptr, {}) == E_INVALIDARG && fake.allocated == 1,
         "duplicate heap rejected before allocation");
   void *map = nullptr, *nested = nullptr;
   const auto first_map = map_heap(handle, heap, &map), nested_map = map_heap(handle, heap, &nested);
   check(first_map == S_OK && nested_map == S_OK && map && nested == map && device.heaps->allocation->maps == 2,
         "nested independent heap map");
   if (map)
      static_cast<uint32_t *>(map)[7] = 0x91fe5a07;
   unmap_heap(handle, heap); unmap_heap(handle, heap);
   check(map_heap(foreign_handle, heap, &map) == E_INVALIDARG && !map, "foreign map rejected");
   ResidencyBatch foreign_batch;
   const D3D12DDI_HANDLE_AND_TYPE object{heap.pDrvPrivate, D3D12DDI_HT_HEAP};
   check(foreign_batch.collect(foreign, 1, &object, true) == E_INVALIDARG, "foreign residency rejected");
   const auto errors = fake.errors;
   destroy_heap(foreign_handle, heap, {});
   destroy_heap(handle, heap, {slot});
   check(fake.errors == errors + 2 && fake.memory.size() == 1 && device.heaps,
         "foreign and mismatched resource destroy leave owner intact");
   destroy_heap(handle, heap, {});
   check(!device.heaps && device.allocations.empty() && fake.memory.empty() && fake.released == 1,
         "independent destruction releases allocation");
   check(map_heap(handle, heap, &map) == E_INVALIDARG && !map, "destroyed map rejected");
   fake.fail_page_in = true;
   check(create_heap(handle, &desc, heap, {}, nullptr, nullptr, {}) == E_OUTOFMEMORY &&
         !device.heaps && device.allocations.empty() && fake.memory.empty() && fake.allocated == fake.released,
         "residency failure rolls allocation back");
   fake.fail_page_in = false;
   check(create_heap(handle, &desc, heap, {}, nullptr, nullptr, {}) == S_OK, "heap recreated after rollback");
   fake.fail_release = true;
   destroy_heap(handle, heap, {});
   check(!device.heaps && device.allocations.size() == 1 && fake.memory.size() == 1,
         "failed release retains device allocation for cleanup");
   fake.fail_release = false;
   check(free_allocation(device, device.allocations.begin()->second) == S_OK && device.allocations.empty(),
         "retained allocation can be cleaned up");

   D3D12DDIARG_CREATERESOURCE_0003 buffer{};
   buffer.ResourceType = D3D12DDI_RT_BUFFER;
   buffer.Width = 4096;
   buffer.Height = buffer.DepthOrArraySize = buffer.MipLevels = buffer.SampleDesc.Count = 1;
   buffer.Layout = D3D12DDI_TL_ROW_MAJOR;
   desc.ByteSize = UINT64_MAX;
   alignas(Resource) unsigned char resource_slot[sizeof(Resource)];
   const D3D12DDI_HRESOURCE resource{resource_slot};
   check(create_heap(handle, &desc, heap, {resource_slot}, &buffer, nullptr, resource) == S_OK &&
         fake.associated == 1 && device.heaps->resource == resource.pDrvPrivate,
         "committed resource association preserved");
   const auto committed_errors = fake.errors;
   destroy_heap(handle, heap, {});
   check(fake.errors == committed_errors + 1 && device.heaps && fake.memory.size() == 1,
         "committed resource identity required on destroy");
   destroy_heap(handle, heap, resource);
   check(!device.heaps && device.allocations.empty() && fake.memory.empty() && fake.allocated == fake.released,
         "committed and individual allocations balanced");
   std::printf("Independent heap WDK contract checks=%u failures=%u allocated=%u released=%u expected_errors=%u\n",
               checks, failures, fake.allocated, fake.released, fake.errors);
   return failures ? 1 : 0;
}
