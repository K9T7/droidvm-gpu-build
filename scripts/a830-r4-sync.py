from pathlib import Path
import sys, re
r=Path(sys.argv[1]); d=r/'src/freedreno/vulkan'
p=d/'tu_knl_drm_virtio.cc'; h=d/'tu_queue.h'; q=d/'tu_queue.cc'
s=p.read_text(); hs=h.read_text(); qs=q.read_text()
if 'A830-R4-SYNC host queue wait failed' in s:
    assert 'a830_r4_completed_fence' in hs and 'queue->a830_r4_completed_fence = 0;' in qs
    assert 'TU_WIN_BO_CACHE_MB", 0)' in s
    print('R4: patch already applied')
    sys.exit(0)
def once(t,a,b):
    if t.count(a)!=1: raise SystemExit('R4: anchor missing/ambiguous: '+a[:130])
    return t.replace(a,b,1)
hs=once(hs,'   int fence;           /* timestamp/fence of the last queue submission */','''   int fence;           /* timestamp/fence of the last queue submission */
#ifdef _WIN32
   uint32_t a830_r4_completed_fence;
#endif''')
qs=once(qs,'   queue->fence = -1;','''   queue->fence = -1;
#ifdef _WIN32
   queue->a830_r4_completed_fence = 0;
#endif''')
# Use queue-local completion instead of the shared GPU word on Windows.
a='''   if (!fence_before(dev->global_bo_map->userspace_fence, fence)) {
#ifdef _WIN32
      return vk_device_check_status(&dev->vk);
#else
      return VK_SUCCESS;
#endif
   }'''
b='''#ifdef _WIN32
   if (fence <= 0)
      return VK_SUCCESS;
   for (unsigned family = 0; family < TU_MAX_QUEUE_FAMILIES; family++) {
      for (int i = 0; i < dev->queue_count[family]; i++) {
         struct tu_queue *q = &dev->queues[family][i];
         if (q->msm_queue_id == queue_id &&
             !fence_before(p_atomic_read(&q->a830_r4_completed_fence), fence))
            return VK_SUCCESS;
      }
   }
#else
   if (!fence_before(dev->global_bo_map->userspace_fence, fence))
      return VK_SUCCESS;
#endif'''
s=once(s,a,b)
s=once(s,'''   if (!p_atomic_read(&sync->owner) || !dev->global_bo_map)
      return false;
   if (fence_before(dev->global_bo_map->userspace_fence, sync->submit_seqno))
      return false;''','''   struct tu_queue *owner = p_atomic_read(&sync->owner);
   if (!owner)
      return false;
   if (fence_before(p_atomic_read(&owner->a830_r4_completed_fence),
                    sync->submit_seqno))
      return false;''')
s=once(s,'DEBUG_GET_ONCE_NUM_OPTION(tu_win_bo_cache_mb, "TU_WIN_BO_CACHE_MB", 256)', 'DEBUG_GET_ONCE_NUM_OPTION(tu_win_bo_cache_mb, "TU_WIN_BO_CACHE_MB", 0)')
# Disable empty-submit optimization on Windows: always send a real fence.
s=once(s,'''   static int no_skip = -1;
   if (no_skip < 0)
      no_skip = debug_get_bool_option("TU_NO_EMPTY_SUBMIT", false);
   return no_skip;''','''#ifdef _WIN32
   return true;
#else
   static int no_skip = -1;
   if (no_skip < 0)
      no_skip = debug_get_bool_option("TU_NO_EMPTY_SUBMIT", false);
   return no_skip;
#endif''')
# queue_submit() already holds device->submit_mutex (tu_queue.cc). Wait for
# host queue completion before returning: the shared command ring cannot be
# overwritten by the next serialized submit until the current one retires.
# Wait outside bo_mutex, after successful execbuf, before publishing signals.
# Match the semantic location, not the whitespace or adjacent #ifdef.
# Scope to the real virtio_queue_submit, after execbuf and bo_mutex unlock.
start=s.index('virtio_queue_submit(struct tu_queue *queue, void *_submit,')
end=s.index('\nstatic const struct tu_knl virtio_knl_funcs', start)
body=s[start:end]
execs=list(re.finditer(r'\bret\s*=\s*vdrm_execbuf\s*\(\s*vdev->vdrm\s*,\s*&params\s*\)\s*;',body))
if len(execs)!=1:
    raise SystemExit('R4: expected one execbuf in virtio_queue_submit')
base=execs[0].end()
# Error path may have formatting changes from the existing Mesa patches.
pat=r'mtx_unlock\s*\(\s*&queue->device->bo_mutex\s*\)\s*;\s*if\s*\(\s*ret\s*\)\s*\{[^{}]*?goto\s+fail_submit\s*;\s*\}'
matches=list(re.finditer(pat,body[base:]))
if len(matches)!=1:
    print(body[base:base+2000],file=sys.stderr)
    raise SystemExit('R4: cannot uniquely identify execbuf error path')
pos=base+matches[0].end()
# The Windows signal loop must still follow this insertion point.
if not re.search(r's->submit_seqno\s*=\s*fence\s*;',body[pos:]):
    raise SystemExit('R4: Windows signal publication not found after submit')
insert='''
#ifdef _WIN32
   result = tu_wait_fence(queue->device, queue->msm_queue_id, fence,
                          3000000000ull);
   if (result != VK_SUCCESS) {
      result = vk_device_set_lost(&queue->device->vk,
                                  "A830-R4-SYNC host queue wait failed");
      goto fail_submit;
   }
   result = vk_device_check_status(&queue->device->vk);
   if (result != VK_SUCCESS)
      goto fail_submit;
   p_atomic_set(&queue->a830_r4_completed_fence, fence);
#endif
'''
s=s[:start]+body[:pos]+insert+body[pos:]+s[end:]
# Ensure the upstream serialization assumption is still true.
assert 'pthread_mutex_lock(&device->submit_mutex)' in qs
assert 'tu_queue_submit(queue, submit, vk_submit->waits' in qs
assert 'pthread_mutex_unlock(&device->submit_mutex)' in qs
for f,t in ((p,s),(h,hs),(q,qs)): f.write_text(t)
print('A830-R4-SYNC: queue-local completion, synchronous host wait, no BO reuse default')
