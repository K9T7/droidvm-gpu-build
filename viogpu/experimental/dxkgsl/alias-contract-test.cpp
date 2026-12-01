/* SPDX-License-Identifier: MIT */
#include <array>
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <memory>
#include <mutex>
#include <new>
#include <vector>

static unsigned allocated = 0, released = 0, errors = 0, list_errors = 0, checks = 0;
static std::map<uint32_t, std::vector<unsigned char>> cpu_memory;
static std::vector<void *> released_runtime;

#ifdef _WIN32
#include "adapter.cpp"
#else
// build-alias-checks.py extracts the actual callback/ownership source and
// supplies explicit platform types and mock allocation callbacks for Linux.
#include "host-alias-adapter.inc"
#endif

using namespace droidvm::adreno;

namespace {
void check(bool value, const char *name)
{
   ++checks;
   if (!value) {
      std::fprintf(stderr, "FAIL check=%u name=%s\n", checks, name);
      std::exit(1);
   }
}
void APIENTRY report(D3D10DDI_HRTDEVICE, HRESULT) { ++errors; }
void APIENTRY report_list(D3D12DDI_HRTCOMMANDLIST, HRESULT) { ++list_errors; }

#ifdef _WIN32
HRESULT APIENTRY mock_allocate(HANDLE, D3DDDICB_ALLOCATE *request)
{
   if (request->NumAllocations != 1) return E_INVALIDARG;
   auto &info = request->pAllocationInfo[0];
   const auto &data = *static_cast<const VIOGPU_WDDM_ALLOCATION_INFO *>(info.pPrivateDriverData);
   info.hAllocation = ++allocated;
   request->hKMResource = allocated + 100;
   cpu_memory[info.hAllocation].resize(static_cast<size_t>(data.Size));
   return S_OK;
}
HRESULT APIENTRY mock_deallocate(HANDLE, const D3DDDICB_DEALLOCATE *request)
{
   if (request->NumAllocations != 1 || !cpu_memory.erase(request->HandleList[0])) return E_INVALIDARG;
   ++released;
   released_runtime.push_back(request->hResource);
   return S_OK;
}
HRESULT APIENTRY mock_resident(HANDLE, D3DDDI_MAKERESIDENT *) { return S_OK; }
HRESULT APIENTRY mock_evict(HANDLE, D3DDDICB_EVICT *) { return S_OK; }
#endif

template<typename T> struct Slot {
   alignas(T) unsigned char data[sizeof(T)];
   Slot() { std::memset(data, 0xa5, sizeof(data)); }
   void poison() { std::memset(data, 0xa5, sizeof(data)); }
};

D3D12DDIARG_CREATERESOURCE_0003 buffer_desc(uint64_t bytes)
{
   D3D12DDIARG_CREATERESOURCE_0003 desc{};
   desc.ResourceType = D3D12DDI_RT_BUFFER;
   desc.Width = bytes;
   desc.Height = desc.DepthOrArraySize = desc.MipLevels = desc.SampleDesc.Count = 1;
   desc.Layout = D3D12DDI_TL_ROW_MAJOR;
   return desc;
}
}

int main()
{
#ifdef _WIN32
   D3DDDI_DEVICECALLBACKS kernel{};
   kernel.pfnAllocateCb = mock_allocate;
   kernel.pfnDeallocateCb = mock_deallocate;
   kernel.pfnMakeResidentCb = mock_resident;
   kernel.pfnEvictCb = mock_evict;
   D3D12DDI_CORELAYER_DEVICECALLBACKS_0003 user{};
   user.pfnSetErrorCb = report;
   user.pfnSetCommandListErrorCb = report_list;
   Device device({}, kernel, user, {}), foreign({}, kernel, user, {});
   device.domain.native.ContextId = 1;
   device.domain.native.VaStart = UINT64_C(0x100000000);
   device.domain.native.VaSize = UINT64_C(0x10000000);
   device.paging.hPagingQueue = device.paging.hSyncObject = 1;
#else
   Device device{}, foreign{};
   device.report_error = foreign.report_error = report;
   device.report_list_error = foreign.report_list_error = report_list;
#endif
   const D3D12DDI_HDEVICE owner{&device}, other{&foreign};
   Slot<Heap> source_heap, target_heap;
   Slot<Resource> source, target, child, grandchild, target_child, prefix, refusal;
   const D3D12DDI_HHEAP sh{source_heap.data}, th{target_heap.data};
   const D3D12DDI_HRESOURCE sr{source.data}, tr{target.data}, cr{child.data}, gr{grandchild.data},
      tc{target_child.data}, pr{prefix.data}, refused{refusal.data};
   D3D12DDIARG_CREATEHEAP_0001 heap{};
   heap.ByteSize = UINT64_MAX;
   heap.Flags = D3D12DDI_HEAP_FLAG_BUFFERS;
   heap.MemoryPool = D3D12DDI_MEMORY_POOL_L0;
   heap.CPUPageProperty = D3D12DDI_CPU_PAGE_PROPERTY_WRITE_BACK;
   auto source_desc = buffer_desc(3 * heap_alignment + 128);
   auto target_desc = buffer_desc(4 * heap_alignment);
   const auto source_runtime = reinterpret_cast<HANDLE>(uintptr_t(0x1001));
   const auto target_runtime = reinterpret_cast<HANDLE>(uintptr_t(0x1002));
   check(create_heap(owner, &heap, sh, {source_runtime}, &source_desc, nullptr, sr) == S_OK, "committed source");
   check(create_heap(owner, &heap, th, {target_runtime}, &target_desc, nullptr, tr) == S_OK, "committed target");
   const auto source_va = resource_address(owner, sr), target_va = resource_address(owner, tr);
   check(source_va && target_va && allocated == 2, "two real backing allocations");
   const auto source_handle = resource_allocation_handle(owner, {source.data});
   const auto target_handle = resource_allocation_handle(owner, {target.data});
   auto desc = buffer_desc(heap_alignment + 64);
   desc.ReuseBufferGPUVA.BaseAddress.UMD = {sr, heap_alignment};
   const auto sizes = heap_size(owner, nullptr, &desc);
#ifdef DROIDVM_EXPERIMENTAL_COMPUTE
   (void)other; (void)gr; (void)tc; (void)pr; (void)refused;
   check(source_handle && target_handle, "graphics committed backing queries unchanged");
   check(!sizes.Heap && !sizes.Resource, "graphics profile alias private size refused");
   check(create_heap(owner, nullptr, {}, {}, &desc, nullptr, cr) == DXGI_ERROR_UNSUPPORTED,
         "graphics profile preserves unresolved GPUVA range refusal");
   destroy_heap(owner, sh, sr); destroy_heap(owner, th, tr);
#else
   check(!sizes.Heap && sizes.Resource == sizeof(Resource), "resource-only private storage");
   check(create_heap(owner, nullptr, {}, {reinterpret_cast<HANDLE>(uintptr_t(0x2001))}, &desc, nullptr, cr) == S_OK,
         "resource-only child without allocation or runtime association");
   check(allocated == 2 && resource_address(owner, cr) == source_va + heap_alignment &&
         resource_allocation_handle(owner, {child.data}) == source_handle, "child backing identity and VA");
   auto nested = buffer_desc(64);
   nested.ReuseBufferGPUVA.BaseAddress.UMD = {cr, heap_alignment};
   check(create_heap(owner, nullptr, {}, {}, &nested, nullptr, gr) == S_OK &&
         resource_address(owner, gr) == source_va + 2 * heap_alignment, "nested offset composition");
   auto prefix_desc = buffer_desc(16);
   prefix_desc.ReuseBufferGPUVA.BaseAddress.UMD = {sr, 0};
   check(create_heap(owner, nullptr, {}, {}, &prefix_desc, nullptr, pr) == S_OK &&
         resource_address(owner, pr) == source_va, "overlapping zero-offset logical alias");
   D3D12DDI_RESOURCE_ALLOCATION_INFO requirement{};
   allocation_info(owner, &nested, static_cast<D3D12DDI_RESOURCE_OPTIMIZATION_FLAGS>(0), 0, 1, &requirement);
   check(requirement.ResourceDataSize == heap_alignment && requirement.ResourceDataAlignment == heap_alignment,
         "resource-only allocation requirement is independently rounded");
   auto destination = desc;
   destination.ReuseBufferGPUVA.BaseAddress.UMD.hResource = tr;
   check(create_heap(owner, nullptr, {}, {}, &destination, nullptr, tc) == S_OK && allocated == 2,
         "independent destination alias shares its backing");
   const auto reject = [&](D3D12DDIARG_CREATERESOURCE_0003 invalid, const char *name,
                           D3D12DDI_HDEVICE handle = D3D12DDI_HDEVICE{}) {
      if (!handle.pDrvPrivate) handle = owner;
      check(FAILED(create_heap(handle, nullptr, {}, {}, &invalid, nullptr, refused)), name);
      for (auto byte : refusal.data) check(byte == 0xa5, "invalid request preserves caller storage");
      check(allocated == 2 && !released, "invalid request has no allocation or release side effects");
   };
   auto invalid = desc;
   invalid.ReuseBufferGPUVA.BaseAddress.UMD.Offset = 4; reject(invalid, "unaligned capture");
   invalid = desc; invalid.Width = 0; reject(invalid, "zero extent");
   invalid = desc; invalid.ReuseBufferGPUVA.BaseAddress.UMD.Offset = UINT64_MAX; reject(invalid, "overflowing offset");
   invalid = desc; invalid.ReuseBufferGPUVA.BaseAddress.UMD.Offset = 3 * heap_alignment;
   invalid.Width = 256; reject(invalid, "parent logical extent excludes heap padding");
   invalid = desc; invalid.ReuseBufferGPUVA.BaseAddress.UMD.hResource = {reinterpret_cast<void *>(uintptr_t(1))};
   reject(invalid, "untrusted parent pointer compared without dereference");
   reject(desc, "foreign device parent", other);
   invalid = desc; invalid.Flags = D3D12DDI_RESOURCE_FLAG_0022_UNORDERED_ACCESS;
   reject(invalid, "UAV alias excluded");
   check(FAILED(create_heap(owner, nullptr, {}, {}, &desc, nullptr, sr)), "duplicate parent slot rejected");
   check(FAILED(create_heap(owner, nullptr, {}, {}, &desc, nullptr,
      {source.data + 1})), "overlapping runtime private slots rejected");
   check(FAILED(create_heap(owner, nullptr, {}, {}, &desc, nullptr,
      {reinterpret_cast<unsigned char *>(&device) + 1})), "device storage cannot become an alias slot");
   check(FAILED(create_heap(owner, nullptr, {}, {}, &desc, nullptr,
      {reinterpret_cast<void *>(UINTPTR_MAX - 3)})), "overflowing runtime private slot rejected");
   check(FAILED(create_heap(owner, nullptr, sh, {}, &desc, nullptr, refused)), "capture must not publish a new heap");
   D3D12DDI_CLEAR_VALUES clear{};
   check(FAILED(create_heap(owner, nullptr, {}, {}, &desc, &clear, refused)), "buffer optimized clear rejected");
   auto *source_resource = static_cast<Resource *>(sr.pDrvPrivate);
   source_resource->heap->allocation->uav_bytes = source_desc.Width;
   reject(desc, "UAV backing excluded even for plain alias");
   source_resource->heap->allocation->uav_bytes = 0;
   auto &backing = *source_resource->heap->allocation;
   const auto original_address = backing.address, original_bytes = backing.bytes;
   backing.address = UINT64_MAX - heap_alignment;
   reject(desc, "backing GPUVA overflow rejected");
   backing.address = original_address;
   backing.bytes = source_desc.Width - 1;
   reject(desc, "inconsistent logical parent and backing rejected");
   backing.bytes = original_bytes;
   ResidencyBatch batch;
   const D3D12DDI_HANDLE_AND_TYPE objects[] = {{source.data, D3D12DDI_HT_0012_RESOURCE},
      {child.data, D3D12DDI_HT_0012_RESOURCE}, {grandchild.data, D3D12DDI_HT_0012_RESOURCE}};
   check(batch.collect(device, 3, objects, true) == S_OK && batch.allocations.size() == 1 &&
         batch.handles.size() == 1 && batch.handles[0] == source_handle, "alias residency deduplicates real handle");
   destroy_heap(owner, sh, sr);
   check(!released && !resource_address(owner, sr), "parent first destruction removes only parent slots");
   source_heap.poison(); source.poison();
   check(resource_address(owner, pr) == source_va, "zero-offset alias survives parent destruction");
   destroy_heap(owner, {}, pr); prefix.poison();
   check(!released, "overlapping aliases retain the same backing");
   check(resource_address(owner, gr) == source_va + 2 * heap_alignment, "child outlives poisoned parent private storage");
   D3D12DDI_RESOURCE_ALLOCATION_INFO info{}; D3DKMT_HANDLE handle = 0;
   existing_resource_allocation_info(owner, gr, &info, &handle);
   check(info.ResourceDataSize == heap_alignment && handle == source_handle, "child allocation query after parent release");
   D3D12DDI_SUBRESOURCE_INFO sub{};
   resource_subresource_info(owner, gr, 0, &sub);
   check(!sub.Offset && sub.RowStride == 64 && sub.DepthStride == 64, "subresource metadata stays resource-relative");
   auto &input = cpu_memory[source_handle]; auto &output = cpu_memory[target_handle];
   for (size_t i = 0; i < input.size(); ++i) input[i] = static_cast<unsigned char>((i * 29 + 7) ^ (i >> 9));
   std::fill(output.begin(), output.end(), 0x6d);
   RuntimeList list{}; list.device = &device; list.runtime = {reinterpret_cast<HANDLE>(uintptr_t(0x3001))};
   list.flags = D3D12DDI_COMMAND_QUEUE_FLAG_COPY;
   const D3D12DDIARG_BUFFER_PLACEMENT from{{{gr, 12}}}, to{{{tc, 16}}};
   runtime_record_copy({&list}, to, from, 32);
   check(list.status == S_OK && list.copies.size() == 1, "alias copy recorded through actual DDI");
   const auto &packet = list.copies[0].commands;
   const uint64_t from_address = packet[2] | (uint64_t(packet[3]) << 32);
   const uint64_t to_address = packet[4] | (uint64_t(packet[5]) << 32);
   check(from_address == source_va + 2 * heap_alignment + 12 &&
         to_address == target_va + heap_alignment + 16 && packet[1] * 4 == 32, "packet carries composed resource VA and offset");
   std::memcpy(output.data() + (to_address - target_va), input.data() + (from_address - source_va), 32);
   for (size_t i = 0; i < output.size(); ++i)
      check(output[i] == (i >= heap_alignment + 16 && i < heap_alignment + 48 ?
         input[2 * heap_alignment + 12 + i - (heap_alignment + 16)] : 0x6d), "independent full byte/guard oracle");
   const auto before_copies = list.copies.size();
   const D3D12DDIARG_BUFFER_PLACEMENT beyond{{{gr, 40}}};
   runtime_record_copy({&list}, to, beyond, 32);
   check(FAILED(list.status) && list.copies.size() == before_copies && list_errors == 1,
         "copy cannot escape child logical extent");
   destroy_heap(owner, {}, cr); child.poison();
   check(!released && resource_address(owner, gr) == source_va + 2 * heap_alignment,
         "grandchild outlives immediate parent");
   destroy_heap(owner, {}, gr); grandchild.poison();
   check(released == 1 && released_runtime[0] == source_runtime && !cpu_memory.count(source_handle),
         "last alias releases original runtime association exactly once");
   destroy_heap(owner, {}, tc);
   check(released == 1, "child first release retains committed destination");
   destroy_heap(owner, th, tr);
#endif
   check(released == 2 && cpu_memory.empty() && device.allocations.empty() &&
         !device.resources && !device.heaps, "balanced allocation, backing, heap and resource cleanup");
   check(!errors, "no unexpected device errors");
   std::printf("PASS R0_BUFFER_ALIAS checks=%u allocations=%u releases=%u device_access=0 gpu_execution=0\n",
      checks, allocated, released);
}
