/* SPDX-License-Identifier: MIT */
bool clear_and_read(Runtime &runtime, D3D12DDI_HDEVICE device, const D3D12DDI_DEVICE_FUNCS_CORE_0003 &core,
                    const D3D12DDI_COMMAND_LIST_FUNCS_3D_0003 &commands,
                    const D3D12DDI_COMMAND_QUEUE_FUNCS_CORE_0001 &queue_funcs)
{
   constexpr UINT height = 7, buffer_size = 16384;
   const UINT width = runtime.packed_color ? 64 : 67;
   const UINT image_pitch = runtime.packed_color ? 256 : 512;
   const UINT read_pitch = runtime.packed_color && !runtime.padded_color_readback ? 256 : 768;
   constexpr UINT first = 512, second = 7168;
   constexpr uint32_t guard = 0xdeadbeef;
   constexpr D3D12DDI_RECT rectangle{3, 2, 35, 6};
   const float background[4] = {0.25f, 0.5f, 0.75f, 1.0f};
   const float foreground[4] = {1.0f, 0.0f, 0.125f, 0.5f};
   const uint32_t background_pixel = runtime.bgra ? 0xff4080bf : 0xffbf8040;
   const uint32_t changed_pixel = runtime.graphics_draw
      ? (runtime.bgra ? 0xff404080 : 0xff804040)
      : (runtime.bgra ? 0x80ff0020 : 0x802000ff);
   const auto in_changed_region = [&](UINT x, UINT y) {
      const bool scissored = x >= rectangle.left && x < rectangle.right && y >= rectangle.top && y < rectangle.bottom;
      // The indexed triangle includes samples on its left edge.
      const bool indexed_coverage = (2 * y + 1) * width + (2 * x + 1) * height >= 2 * width * height;
      return scissored && (!runtime.index_stride || indexed_coverage);
   };
   auto heap_desc = [](D3D12DDI_HEAP_FLAGS flags, D3D12DDI_CPU_PAGE_PROPERTY access) {
      D3D12DDIARG_CREATEHEAP_0001 desc{};
      desc.Flags = flags;
      desc.CPUPageProperty = access;
      desc.CreationNodeMask = desc.VisibleNodeMask = 1;
      return desc;
   };
   auto image_desc = heap_desc(D3D12DDI_HEAP_FLAG_RT_DS_TEXTURES, D3D12DDI_CPU_PAGE_PROPERTY_NOT_AVAILABLE);
   auto read_desc = heap_desc(D3D12DDI_HEAP_FLAG_BUFFERS, D3D12DDI_CPU_PAGE_PROPERTY_WRITE_BACK);
   D3D12DDIARG_CREATERESOURCE_0003 image{};
   image.ResourceType = D3D12DDI_RT_TEXTURE2D;
   image.Width = width;
   image.Height = height;
   image.DepthOrArraySize = image.MipLevels = image.SampleDesc.Count = 1;
   image.Format = runtime.bgra ? DXGI_FORMAT_B8G8R8A8_UNORM : DXGI_FORMAT_R8G8B8A8_UNORM;
   image.Flags = D3D12DDI_RESOURCE_FLAG_0003_RENDER_TARGET;
   image.InitialResourceState = D3D12DDI_RESOURCE_STATE_RENDER_TARGET;
   D3D12DDIARG_CREATERESOURCE_0003 buffer{};
   buffer.ResourceType = D3D12DDI_RT_BUFFER;
   buffer.Width = buffer_size;
   buffer.Height = buffer.DepthOrArraySize = buffer.MipLevels = buffer.SampleDesc.Count = 1;
   buffer.Layout = D3D12DDI_TL_ROW_MAJOR;
   D3D12DDI_RESOURCE_ALLOCATION_INFO info{};
   core.pfnCheckResourceAllocationInfo(device, &image, {}, 0, 1, &info);
   auto rt_sizes = core.pfnCalcPrivateHeapAndResourceSizes(device, &image_desc, &image);
   auto read_sizes = core.pfnCalcPrivateHeapAndResourceSizes(device, &read_desc, &buffer);
   Storage rt_heap = storage(rt_sizes.Heap), rt_resource = storage(rt_sizes.Resource);
   Storage read_heap = storage(read_sizes.Heap), read_resource = storage(read_sizes.Resource);
   D3D12DDI_HHEAP rt_h{rt_heap.data()}, read_h{read_heap.data()};
   D3D12DDI_HRESOURCE rt_res{rt_resource.data()}, read_res{read_resource.data()};
   const HRESULT rt_status = core.pfnCreateHeapAndResource(device, &image_desc, rt_h, {&rt_resource},
                                                            &image, nullptr, rt_res);
   const HRESULT read_status = core.pfnCreateHeapAndResource(device, &read_desc, read_h, {&read_resource},
                                                              &buffer, nullptr, read_res);
   D3D12DDI_SUBRESOURCE_INFO image_layout{}, buffer_layout{};
   if (SUCCEEDED(rt_status) && SUCCEEDED(read_status) && core.pfnCheckSubresourceInfo) {
      core.pfnCheckSubresourceInfo(device, rt_res, 0, &image_layout);
      core.pfnCheckSubresourceInfo(device, read_res, 0, &buffer_layout);
   }
   const bool layout_valid = image_layout.Offset == 0 && image_layout.RowStride == image_pitch &&
      image_layout.DepthStride == image_pitch * height && buffer_layout.Offset == 0 &&
      buffer_layout.RowStride == buffer_size && buffer_layout.DepthStride == buffer_size;
   std::printf("Linear subresource layout pass=%u\n", layout_valid);
   Storage index_heap = storage(read_sizes.Heap), index_resource = storage(read_sizes.Resource);
   const D3D12DDI_HHEAP index_h{index_heap.data()};
   const D3D12DDI_HRESOURCE index_res{index_resource.data()};
   HRESULT index_status = E_FAIL;
   uint64_t index_address = 0;
   constexpr unsigned index_offset = 256;
   if (runtime.index_stride) {
      auto desc = buffer;
      desc.Width = 512;
      index_status = core.pfnCreateHeapAndResource(device, &read_desc, index_h, {&index_resource},
                                                   &desc, nullptr, index_res);
      void *map = nullptr;
      if (SUCCEEDED(index_status) && SUCCEEDED(core.pfnMapHeap(device, index_h, &map)) && map) {
         auto *start = static_cast<unsigned char *>(map) + index_offset;
         if (runtime.index_stride == 2) {
            const uint16_t indices[] = {2, 0, 1, 3};
            std::memcpy(start, indices, sizeof(indices));
         } else {
            const uint32_t indices[] = {2, 0, 1, 3};
            std::memcpy(start, indices, sizeof(indices));
         }
         core.pfnUnmapHeap(device, index_h);
         index_address = core.pfnCheckResourceVirtualAddress(device, index_res) + index_offset;
      }
   }
   UINT format_support = 0;
   UINT levels = 0;
   core.pfnCheckFormatSupport(device, image.Format, &format_support);
   core.pfnCheckMultisampleQualityLevels(device, image.Format, 1, {}, &levels);
   const bool format_valid = format_support == D3D12DDI_FORMAT_SUPPORT_RENDERTARGET && levels == 1;
   const auto rt_handles = runtime.resources.find(&rt_resource);
   D3D12DDI_RESOURCE_ALLOCATION_INFO existing{};
   D3DKMT_HANDLE existing_handle = 0;
   if (SUCCEEDED(rt_status) && core.pfnCheckExistingResourceAllocationInfo)
      core.pfnCheckExistingResourceAllocationInfo(device, rt_res, &existing, &existing_handle);
   const bool handle_valid = rt_handles != runtime.resources.end() &&
      core.pfnCheckResourceAllocationHandle(device, {rt_res.pDrvPrivate}) == rt_handles->second.allocation &&
      existing_handle == rt_handles->second.allocation && existing.ResourceDataSize == info.ResourceDataSize &&
      existing.ResourceDataAlignment == info.ResourceDataAlignment && existing.Layout == info.Layout;
   D3D12DDIARG_CREATE_DESCRIPTOR_HEAP_0001 rtv_desc{
      D3D12DDI_DESCRIPTOR_HEAP_TYPE_RTV, 4, D3D12DDI_DESCRIPTOR_HEAP_FLAG_CPU_VISIBLE, 1};
   auto rtv_slot = storage(core.pfnCalcPrivateDescriptorHeapSize(device, &rtv_desc));
   D3D12DDI_HDESCRIPTORHEAP rtv{rtv_slot.data()};
   const HRESULT rtv_status = core.pfnCreateDescriptorHeap(device, &rtv_desc, rtv);
   auto copied_rtv_slot = storage(core.pfnCalcPrivateDescriptorHeapSize(device, &rtv_desc));
   const D3D12DDI_HDESCRIPTORHEAP copied_rtv{copied_rtv_slot.data()};
   const HRESULT copied_rtv_status = core.pfnCreateDescriptorHeap(device, &rtv_desc, copied_rtv);

   Queue physical{&runtime};
   D3D12DDIARG_CREATECOMMANDQUEUE_0001 queue{};
   queue.QueueFlags = D3D12DDI_COMMAND_QUEUE_FLAG_3D;
   queue.hRTCommandQueue = {&physical};
   auto queue_slot = storage(core.pfnCalcPrivateCommandQueueSize(device, &queue));
   queue.hDrvCommandQueue = {queue_slot.data()};
   const HRESULT queue_status = core.pfnCreateCommandQueue(device, &queue);
   D3D12DDIARG_CREATECOMMANDALLOCATOR allocator{};
   allocator.QueueFlags = queue.QueueFlags;
   auto allocator_slot = storage(core.pfnCalcPrivateCommandAllocatorSize(device, &allocator));
   allocator.hDrvCommandAllocator = {allocator_slot.data()};
   const HRESULT allocator_status = core.pfnCreateCommandAllocator(device, &allocator);
   D3D12DDIARG_CREATE_COMMAND_LIST_0001 list{};
   list.hDrvCommandAllocator = allocator.hDrvCommandAllocator;
   list.QueueFlags = queue.QueueFlags;
   list.hRTCommandList = {&runtime};
   auto list_slot = storage(core.pfnCalcPrivateCommandListSize(device, &list));
   list.hDrvCommandList = {list_slot.data()};
   const HRESULT list_status = SUCCEEDED(allocator_status) ? core.pfnCreateCommandList(device, &list) : E_FAIL;
   std::printf("Color queue context=%u queue=%u image=0x%08lx read=0x%08lx rtv=0x%08lx queue_status=0x%08lx "
               "list=0x%08lx allocation=%llu\n", physical.native.ContextId, physical.native.SubmitQueueId,
               static_cast<unsigned long>(rt_status), static_cast<unsigned long>(read_status),
               static_cast<unsigned long>(rtv_status), static_cast<unsigned long>(queue_status),
               static_cast<unsigned long>(list_status), static_cast<unsigned long long>(info.ResourceDataSize));

   bool source_pixels = false;
   auto image_map = [&](bool seed) {
      const auto it = runtime.resources.find(&rt_resource);
      if (it == runtime.resources.end())
         return false;
      D3DDDICB_LOCK2 request{it->second.allocation};
      const HRESULT locked = lock(&runtime, &request);
      if (FAILED(locked)) {
         std::printf("Color image lock seed=%u status=0x%08lx\n", seed, static_cast<unsigned long>(locked));
         return false;
      }
      auto *pixels = static_cast<uint32_t *>(request.pData);
      bool exact = pixels != nullptr;
      if (pixels && seed)
         std::fill_n(pixels, info.ResourceDataSize / 4, guard);
      if (pixels && !seed) {
         unsigned mismatches = 0;
         std::printf("Image direct first=0x%08x inner=0x%08x\n", pixels[0],
                     pixels[2 * (image_pitch / 4) + 3]);
         for (size_t i = 0; i < info.ResourceDataSize / 4; ++i) {
            const UINT x = i % (image_pitch / 4), y = i / (image_pitch / 4);
            if (x >= width || y >= height)
               exact = exact && pixels[i] == guard;
            else if (pixels[i] != (in_changed_region(x, y) ? changed_pixel : background_pixel))
               ++mismatches;
         }
         source_pixels = !mismatches;
         std::printf("Image direct mismatched_pixels=%u\n", mismatches);
      }
      const D3DDDICB_UNLOCK2 release{request.hAllocation};
      return SUCCEEDED(unlock(&runtime, &release)) && exact;
   };
   bool full = false, partial = false, padding = false, image_padding = false;
   if (SUCCEEDED(rt_status) && SUCCEEDED(read_status) && SUCCEEDED(rtv_status) &&
       SUCCEEDED(copied_rtv_status) && core.pfnCopyDescriptors && core.pfnCopyDescriptorsSimple &&
       SUCCEEDED(queue_status) && SUCCEEDED(list_status) && info.ResourceDataSize == 65536 &&
       info.ResourceDataAlignment == 65536 && format_valid && handle_valid && layout_valid &&
       (!runtime.index_stride || index_address > index_offset) && image_map(true)) {
      void *map = nullptr;
      if (SUCCEEDED(core.pfnMapHeap(device, read_h, &map)) && map) {
         std::fill_n(static_cast<uint32_t *>(map), buffer_size / 4, guard);
         core.pfnUnmapHeap(device, read_h);
         if (runtime.residency) {
            D3DDDICB_CREATEPAGINGQUEUE paging{};
            paging.Priority = D3DDDI_PAGINGQUEUE_PRIORITY_NORMAL;
            const auto created = create_paging(&runtime, &paging);
            const D3D12DDI_HANDLE_AND_TYPE objects[]{
               {rt_h.pDrvPrivate, D3D12DDI_HT_HEAP}, {rt_res.pDrvPrivate, D3D12DDI_HT_0012_RESOURCE},
               {read_h.pDrvPrivate, D3D12DDI_HT_HEAP},
            };
            const D3D12DDIARG_EVICT evict{3, objects, {}};
            const HRESULT evicted = SUCCEEDED(created) ? core.pfnEvict(device, &evict) : created;
            const HRESULT unmapped = SUCCEEDED(evicted) ? core.pfnMapHeap(device, read_h, &map) : evicted;
            if (SUCCEEDED(unmapped))
               core.pfnUnmapHeap(device, read_h);
            const D3D12DDI_HRTPAGINGQUEUE runtime_paging{&paging};
            uint64_t fence_value = 0;
            D3D12DDIARG_MAKERESIDENT_0001 request{1, &runtime_paging, 3, objects, {}, &fence_value, 0};
            const HRESULT paged = SUCCEEDED(evicted) ? core.pfnMakeResident(device, &request) : evicted;
            HRESULT wait = paged;
            if (paged == E_PENDING && request.WaitMask == 1 && fence_value) {
               D3DDDICB_WAITFORSYNCHRONIZATIONOBJECTFROMCPU completion{};
               completion.ObjectCount = 1;
               completion.ObjectHandleArray = &paging.hSyncObject;
               completion.FenceValueArray = &fence_value;
               wait = wait_paging(&runtime, &completion);
            }
            HRESULT destroyed = E_FAIL;
            if (paging.hPagingQueue) {
               const D3DDDI_DESTROYPAGINGQUEUE release{paging.hPagingQueue};
               destroyed = destroy_paging(&runtime, &release);
            }
            const bool restored = evicted == S_OK && unmapped == DXGI_ERROR_INVALID_CALL &&
                                  wait == S_OK && destroyed == S_OK;
            std::printf("Residency evict=0x%08lx map_while_evicted=0x%08lx make=0x%08lx wait=0x%08lx "
                        "destroy_paging=0x%08lx pass=%u\n", static_cast<unsigned long>(evicted),
                        static_cast<unsigned long>(unmapped), static_cast<unsigned long>(paged),
                        static_cast<unsigned long>(wait), static_cast<unsigned long>(destroyed), restored);
            if (!restored)
               ++runtime.errors;
         }
         const auto original = core.pfnGetCPUDescriptorHandleForHeapStart(device, rtv);
         const auto copied = core.pfnGetCPUDescriptorHandleForHeapStart(device, copied_rtv);
         const UINT stride = core.pfnGetDescriptorSizeInBytes(device, D3D12DDI_DESCRIPTOR_HEAP_TYPE_RTV);
         const D3D12DDI_CPU_DESCRIPTOR_HANDLE target{copied.ptr + 3 * stride};
         D3D12DDIARG_CREATE_RENDER_TARGET_VIEW_0002 view{};
         view.hDrvResource = rt_res;
         view.Format = image.Format;
         view.ResourceDimension = D3D12DDI_RD_TEXTURE2D;
         view.Tex2D.ArraySize = 1;
         core.pfnCreateRenderTargetView(device, &view, original);
         const D3D12DDI_CPU_DESCRIPTOR_HANDLE intermediate{copied.ptr + stride};
         core.pfnCopyDescriptorsSimple(device, 1, intermediate, original, D3D12DDI_DESCRIPTOR_HEAP_TYPE_RTV);
         const D3D12DDI_CPU_DESCRIPTOR_HANDLE from[]{original, intermediate};
         const D3D12DDI_CPU_DESCRIPTOR_HANDLE to[]{copied, target};
         core.pfnCopyDescriptors(device, 2, to, nullptr, 2, from, nullptr, D3D12DDI_DESCRIPTOR_HEAP_TYPE_RTV);
         // Invalidate both source descriptors after the copy. A copied view owns
         // its descriptor payload independently of its source descriptor slot.
         core.pfnCreateRenderTargetView(device, nullptr, original);
         core.pfnCreateRenderTargetView(device, nullptr, intermediate);
         std::printf("RTV copied simple=1 ranges=2 source_cleared=1 stride=%u errors=%u\n", stride, runtime.errors);
         const D3D12DDIARG_BUFFER_PLACEMENT source{{{rt_res, 0}}};
         const D3D12DDIARG_PLACED_RESOURCE src_layout{D3D12DDI_RL_SELECT_SUBRESOURCE, nullptr};
         const D3D12DDIARG_PHYSICAL_SUBRESOURCE_PITCHED_LAYOUT footprint{
            image.Format, width, height, 1, read_pitch, height * read_pitch};
         const D3D12DDIARG_PLACED_RESOURCE dst_layout{D3D12DDI_RL_PLACED_PHYSICAL_SUBRESOURCE_PITCHED, &footprint};
         const D3D12DDIARG_BUFFER_PLACEMENT after_full{{{read_res, first}}}, after_partial{{{read_res, second}}};
         const auto transition = [&](D3D12DDI_RESOURCE_STATES before, D3D12DDI_RESOURCE_STATES after) {
            D3D12DDIARG_RESOURCE_BARRIER_0003 barrier{};
            barrier.Type = D3D12DDI_RESOURCE_BARRIER_TYPE_TRANSITION;
            barrier.Transition = {rt_res, UINT32_MAX, before, after};
            commands.pfnResourceBarrier(list.hDrvCommandList, 1, &barrier);
         };
         commands.pfnClearRenderTargetView(list.hDrvCommandList, target, background, 0, nullptr);
         transition(D3D12DDI_RESOURCE_STATE_RENDER_TARGET, D3D12DDI_RESOURCE_STATE_COPY_SOURCE);
         commands.pfnCopyTextureRegion(list.hDrvCommandList, &after_full, dst_layout, 0, 0, 0, &source, src_layout, nullptr);
         transition(D3D12DDI_RESOURCE_STATE_COPY_SOURCE, D3D12DDI_RESOURCE_STATE_RENDER_TARGET);
         const auto finish = [&] {
            transition(D3D12DDI_RESOURCE_STATE_RENDER_TARGET, D3D12DDI_RESOURCE_STATE_COPY_SOURCE);
            commands.pfnCopyTextureRegion(list.hDrvCommandList, &after_partial, dst_layout, 0, 0, 0, &source, src_layout, nullptr);
            commands.pfnCloseCommandList(list.hDrvCommandList);
            if (!runtime.errors)
               queue_funcs.pfnExecuteCommandLists(queue.hDrvCommandQueue, 1, &list.hDrvCommandList);
            return !runtime.errors;
         };
         bool submitted;
         if (runtime.graphics_draw) {
            submitted = with_graphics_shaders(runtime, device, core, [&](auto root, auto vs, auto ps) {
               D3D12DDIARG_CREATE_PIPELINE_STATE_0001 desc{};
               desc.hVertexShader = vs;
               desc.hPixelShader = ps;
               desc.hRootSignature = root;
               desc.SampleMask = UINT32_MAX;
               desc.SampleDesc.Count = 1;
               desc.NumRenderTargets = 1;
               desc.RTVFormats[0] = image.Format;
               desc.PrimitiveTopologyType = D3D12DDI_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
               D3D12DDI_BLEND_DESC blend{};
               blend.RenderTarget[0].RenderTargetWriteMask = 0xe;
               D3D12DDI_RASTERIZER_DESC raster{};
               raster.FillMode = D3D12DDI_FILL_MODE_SOLID;
               raster.CullMode = D3D12DDI_CULL_MODE_NONE;
               raster.DepthClipEnable = TRUE;
               raster.ScissorEnable = TRUE;
               D3D12DDI_DEPTH_STENCIL_DESC depth{};
               D3D12DDIARG_CREATEELEMENTLAYOUT elements{};
               auto blend_slot = storage(core.pfnCalcPrivateBlendStateSize(device, &blend));
               auto raster_slot = storage(core.pfnCalcPrivateRasterizerStateSize(device, &raster));
               auto depth_slot = storage(core.pfnCalcPrivateDepthStencilStateSize(device, &depth));
               auto element_slot = storage(core.pfnCalcPrivateElementLayoutSize(device, &elements));
               desc.hBlendState = {blend_slot.data()};
               desc.hRasterizerState = {raster_slot.data()};
               desc.hDepthStencilState = {depth_slot.data()};
               desc.hElementLayout = {element_slot.data()};
               core.pfnCreateBlendState(device, &blend, desc.hBlendState);
               core.pfnCreateRasterizerState(device, &raster, desc.hRasterizerState);
               core.pfnCreateDepthStencilState(device, &depth, desc.hDepthStencilState);
               core.pfnCreateElementLayout(device, &elements, desc.hElementLayout);
               auto slot = storage(core.pfnCalcPrivatePipelineStateSize(device, &desc));
               desc.hDrvPipelineState = {slot.data()};
               const HRESULT status = core.pfnCreatePipelineState(device, &desc);
               core.pfnDestroyElementLayout(device, desc.hElementLayout);
               core.pfnDestroyDepthStencilState(device, desc.hDepthStencilState);
               core.pfnDestroyRasterizerState(device, desc.hRasterizerState);
               core.pfnDestroyBlendState(device, desc.hBlendState);
               if (FAILED(status)) {
                  std::printf("Color pipeline creation status=0x%08lx\n", static_cast<unsigned long>(status));
                  return false;
               }
               const D3D12DDI_VIEWPORT viewport{0, 0, width, height, 0, 1};
               const auto command = list.hDrvCommandList;
               commands.pfnSetPipelineState(command, desc.hDrvPipelineState);
               commands.pfnSetGraphicsRootSignature(command, root);
               commands.pfnOMSetRenderTargets(command, 1, &target, FALSE, nullptr);
               commands.pfnRsSetViewports(command, 1, &viewport);
               commands.pfnRsSetScissorRects(command, 1, &rectangle);
               commands.pfnIaSetTopology(command, D3D12DDI_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
               if (runtime.index_stride) {
                  const auto format = runtime.index_stride == 2 ? DXGI_FORMAT_R16_UINT : DXGI_FORMAT_R32_UINT;
                  const D3D12DDI_INDEX_BUFFER_VIEW index{index_address, 4 * runtime.index_stride, format};
                  commands.pfnIASetIndexBuffer(command, &index);
                  commands.pfnDrawIndexedInstanced(command, 3, 1, 1, 0, 0);
               } else {
                  commands.pfnDrawInstanced(command, 3, 1, 0, 0);
               }
               const bool success = finish();
               core.pfnDestroyPipelineState(device, desc.hDrvPipelineState);
               return success;
            });
         } else {
            commands.pfnClearRenderTargetView(list.hDrvCommandList, target, foreground, 1, &rectangle);
            submitted = finish();
         }
         if (submitted && SUCCEEDED(core.pfnMapHeap(device, read_h, &map)) && map) {
            full = partial = padding = true;
            unsigned covered = 0, expected_covered = 0, mismatched = 0;
            const auto *pixels = static_cast<const uint32_t *>(map);
            for (UINT i = 0; i < buffer_size; i += 4) {
               const UINT base = i >= second ? second : first;
               const UINT y = (i - base) / read_pitch, x = (i - base) % read_pitch / 4;
               const uint32_t actual = pixels[i / 4];
               if (i < base || x >= width || y >= height) {
                  padding = padding && actual == guard;
               } else if (base == first) {
                  full = full && actual == background_pixel;
               } else {
                  const bool inside = in_changed_region(x, y);
                  const uint32_t expected = inside ? changed_pixel : background_pixel;
                  covered += actual == changed_pixel;
                  expected_covered += inside;
                  if (actual != expected && ++mismatched <= 6)
                     std::printf("Pixel mismatch x=%u y=%u actual=0x%08x expected=0x%08x\n", x, y, actual, expected);
                  partial = partial && actual == expected;
               }
            }
            std::printf("Color coverage detected=%u expected=%u mismatched=%u index_stride=%u\n",
                        covered, expected_covered, mismatched, runtime.index_stride);
            std::printf("Read first=0x%08x second_out=0x%08x second_in=0x%08x\n", pixels[first / 4],
                        pixels[second / 4], pixels[(second + 2 * read_pitch + 3 * 4) / 4]);
            core.pfnUnmapHeap(device, read_h);
            image_padding = image_map(false);
         }
      }
   }
   const unsigned batches = runtime.graphics_draw ? 3 : 4;
   const bool pass = full && partial && padding && image_padding && source_pixels &&
                     physical.rendered == batches && physical.retired == batches;
   std::printf("Color metadata format=0x%x sample_levels=%u KMT_allocation=%u DXGI_format=%u\n",
               format_support, levels, handle_valid, static_cast<unsigned>(image.Format));
   std::printf("Color readback full=%u partial=%u read_padding=%u image_padding=%u renders=%u retired=%u pass=%u\n",
               full, partial, padding, image_padding, physical.rendered, physical.retired, pass);
   std::printf("Color indirect_bytes=%u width=%u image_pitch=%u read_pitch=%u\n",
               physical.last_indirect_bytes, width, image_pitch, read_pitch);
   if (SUCCEEDED(list_status))
      core.pfnDestroyCommandList(device, list.hDrvCommandList);
   if (SUCCEEDED(allocator_status))
      core.pfnDestroyCommandAllocator(device, allocator.hDrvCommandAllocator);
   if (SUCCEEDED(queue_status))
      core.pfnDestroyCommandQueue(device, queue.hDrvCommandQueue);
   if (SUCCEEDED(copied_rtv_status))
      core.pfnDestroyDescriptorHeap(device, copied_rtv);
   if (SUCCEEDED(rtv_status))
      core.pfnDestroyDescriptorHeap(device, rtv);
   if (SUCCEEDED(read_status))
      core.pfnDestroyHeapAndResource(device, read_h, read_res);
   if (SUCCEEDED(index_status))
      core.pfnDestroyHeapAndResource(device, index_h, index_res);
   if (SUCCEEDED(rt_status))
      core.pfnDestroyHeapAndResource(device, rt_h, rt_res);
   return pass;
}
