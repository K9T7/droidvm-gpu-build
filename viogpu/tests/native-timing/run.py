#!/usr/bin/env python3
"""Actual production recorder, QueueBuffer and ring functions; OS boundaries only mocked."""
from pathlib import Path
import argparse, hashlib, json, subprocess
p=argparse.ArgumentParser();p.add_argument('--out',type=Path,required=True);a=p.parse_args()
b=Path(__file__).resolve().parents[3];here=Path(__file__).resolve().parent
out=a.out.resolve();out.mkdir(parents=True,exist_ok=False)
results=[]
def sha(p):return hashlib.sha256(p.read_bytes()).hexdigest()
def span(s,start,end):
 k=s.index(start);return s[k:s.index(end,k)]
def block(s,name):
 k=s.index(name); first=s.index('{',k); depth=1;at=first+1
 while depth:
  if s[at]=='{':depth+=1
  if s[at]=='}':depth-=1
  at+=1
 return s[k:at]
def build_run(name,source,language='c++',expect=0):
 src=out/(name+('.cpp' if language=='c++' else '.c'));src.write_text(source)
 binary=out/name
 cmd=['clang++' if language=='c++' else 'clang','-std=c++17' if language=='c++' else '-std=c11','-Wall','-Wextra','-Werror','-Wno-multichar','-pthread','-fsanitize=address,undefined','-g','-I'+str(b/'viogpu/common'),'-I'+str(here),str(src),'-o',str(binary)]
 comp=subprocess.run(cmd,text=True,capture_output=True);(out/(name+'.build.stdout')).write_text(comp.stdout);(out/(name+'.build.stderr')).write_text(comp.stderr)
 if comp.returncode: raise RuntimeError(f'{name} compile {comp.returncode}: {comp.stderr[:2000]}')
 run=subprocess.run([str(binary)],text=True,capture_output=True,timeout=30);(out/(name+'.stdout')).write_text(run.stdout);(out/(name+'.stderr')).write_text(run.stderr)
 ok=run.returncode==0 if expect==0 else run.returncode!=0
 results.append(dict(name=name,command=cmd,source_sha256=sha(src),binary_sha256=sha(binary),exit=run.returncode,expected='pass' if expect==0 else 'reject',passed=ok))
 (out/'partial-results.json').write_text(json.dumps(results,indent=2)+'\n')
 if not ok:raise RuntimeError(f'{name} wrong runtime exit {run.returncode}: {run.stdout} {run.stderr}')
# Entire actual standalone production header included, not a copied state machine.
fixture=(here/'native_timing_test.cpp').read_text()
build_run('recorder',fixture)
header=(b/'viogpu/common/native_timing.h').read_text()
for name,old,new in [('disabled-clock','if (!Ops::enabled()) return;','if (!Ops::enabled()) { Ops::clock(nullptr); return; }'),('event-cap','event > 32768','event > 32769'),('initial-zero','s.Start == 0 ||','false ||')]:
 # Invalid-clock mutation deliberately permits initial zero by substituting1,
 # demonstrating that the permanent termination assertion uses production code.
 mutant=header.replace(old,new,1)
 if name=='initial-zero':mutant=header.replace('s.Start = now = Ops::clock(&s.Frequency);','s.Start = now = Ops::clock(&s.Frequency); if (s.Start == 0) s.Start = now = 1;',1)
 assert mutant!=header
 (out/(name+'.h')).write_text(mutant)
 build_run('reject-'+name,fixture.replace('#include "../../common/native_timing.h"','#include "'+str(out/(name+'.h'))+'"'),expect=1)
# Exact changed queue function bodies, existing SG construction/diagnostics and
# predecessor regression fixture. Mocks implement OS/virtqueue boundaries.
q=(b/'viogpu/common/viogpu_queue.cpp').read_text();h=(b/'viogpu/common/viogpu_queue.h').read_text();w=(b/'viogpu/common/viogpu.h').read_text()
defs=span(w,'#pragma pack(1)\ntypedef struct virtio_gpu_rect','/* VIRTIO_GPU_RESP_OK_DISPLAY_INFO */')
defs+=span(h,'typedef struct virtio_gpu_vbuffer','// #pragma pack()')
defs+=span(h,'enum VIOGPU_SYNCHRONOUS_STATE','enum VIOGPU_HOST_CONTEXT_RESULT')
defs+=span(h,'#define VIOGPU_CONTROL_INLINE_SG_CAPACITY','class VioGpuBuf')
prod=span(q,'static UINT BuildSGElements','static void NotifyEventCompleteCB')
prod+=span(q,'static ULONG VioGpuSynchronousGeneration','static VIOGPU_SYNCHRONOUS_STATE VioGpuSynchronousState')
prod+=span(q,'int CtrlQueue::QueueSynchronousBuffer','BOOLEAN CtrlQueue::SubmitSynchronousLocked')
prod+=span(q,'static void VioGpuDecodeSynchronousTimeoutCommand','void CtrlQueue::RecordFirstSynchronousTimeout')
prod+=span(q,'static const int VIOGPU_QUEUE_ERROR','void VioGpuQueue::ReleaseBuffer')
f=(here/'queue_test.cpp.in').read_text().replace('// INSERT_DEFINITIONS','#define VIOGPU_NATIVE_TIMING_TEST\n#include "native_timing.h"\n'+defs)
f=f.replace('using ULONG = uint32_t;','using ULONG_PTR = uintptr_t;\nusing ULONG = uint32_t;')
api='''
static bool timingEnabled=false;
static LONG64 g_VioGpuNativeTimingPacket=0;
static std::vector<unsigned> stages;
static std::vector<VioGpuNativeTimingId> identities;
static bool VioGpuNativeTimingEnabled() { return timingEnabled; }
static void VioGpuNativeTimingEmit(unsigned stage,const VioGpuNativeTimingId &id) { stages.push_back(stage);identities.push_back(id); }
static LONG64 InterlockedIncrement64(volatile LONG64 *p) { return __atomic_add_fetch(p,1,__ATOMIC_SEQ_CST); }
'''
f=f.replace('struct CtrlQueue\n{',api+'\nstruct CtrlQueue\n{\n    volatile LONG64 m_SynchronousEpochState=(LONG64(7)<<32)|1;\n    void SnapshotTimingHead(VioGpuNativeTimingId *id) { check(lockDepth==1,"head snapshot locked");id->Descriptor=5;id->DescriptorId=2;id->Wrap=0x10001;id->Queue=0; }')
f=f.replace('    void Kick() { ++kicks; }','    void Kick() { if(timingEnabled) check(!stages.empty() && stages.back()==VioGpuTimingKickBegin,"kick intent before real kick"); ++kicks; }')
f=f.replace('// INSERT_PRODUCTION',prod)
extra='''
static void timingCases()
{
    GPU_NATIVE_AHB_OPERATION command={};command.hdr.type=VIRTIO_GPU_CMD_PRESENT_NATIVE_AHB;command.resource_id=17;
    GPU_CTRL_HDR response={};response.type=VIRTIO_GPU_RESP_OK_NATIVE_AHB_OPERATION;
    GPU_VBUFFER buffer={};buffer.buf=reinterpret_cast<char *>(&command);buffer.size=sizeof(command);buffer.resp_buf=reinterpret_cast<char *>(&response);buffer.resp_size=sizeof(response);
    CtrlQueue q;
    check(q.QueueBuffer(&buffer)==0 && stages.empty() && g_VioGpuNativeTimingPacket==0,"disabled queue emits no timing or packet atomic");
    timingEnabled=true;
    check(q.QueueBuffer(&buffer)==0,"enabled queue unchanged success");
    check(stages==std::vector<unsigned>{VioGpuTimingQueueAttempt,VioGpuTimingPublish,VioGpuTimingKickBegin,VioGpuTimingKickEnd},"actual publish kick order");
    check(identities[0].Packet==1 && identities[0].Resource==17 && identities[0].Descriptor==5 && identities[0].DescriptorId==2 && identities[0].Wrap==0x10001,"actual decoded packet and descriptor retained");
    q.nextCompletion=&buffer;UINT bytes=0;q.DequeueBuffer(&bytes);
    check(stages.back()==VioGpuTimingResponse && identities.back().Packet==1 && identities.back().Status==response.type,"actual response joins published packet");
    stages.clear();identities.clear();q.result=-ENOSPC;
    check(q.QueueBuffer(&buffer)<0 && stages==std::vector<unsigned>{VioGpuTimingQueueAttempt},"failed add has only attempt and no publication or kick markers");
    timingEnabled=false;stages.clear();identities.clear();
}
'''
f=f.replace('int main()\n{',extra+'\nint main()\n{\n    timingCases();')
build_run('queue',f)
mut=f.replace('VioGpuNativeTimingEmit(VioGpuTimingPublish, traceId);','(void)traceId;',1);assert mut!=f
build_run('reject-missing-publication',mut,expect=1)
# Actual ring layouts/getters/AddBuf functions, not reimplementations.
split=(b/'VirtIO/VirtIORing.c').read_text();packed=(b/'VirtIO/VirtIORing-Packed.c').read_text();vh=(b/'VirtIO/VirtIO.h').read_text()
ringprod=span(vh,'typedef int (*proc_virtqueue_add_buf)','static inline int virtqueue_add_buf')
for name in ['vring_desc','vring_avail','vring_used_elem','vring_used','vring','virtqueue_split']:
 ringprod+=block(split,'struct '+name+' {')+';\n'
ringprod+='#define splitvq(vq) ((struct virtqueue_split *)vq)\n'
for name in ['static void virtqueue_peek_next_head_split','static inline u16 get_unused_desc','static int\nvirtqueue_add_buf_split']:
 ringprod+=block(split,name)+'\n'
for name in ['vring_packed_desc_event','vring_packed_desc','vring_desc_state_packed','virtqueue_packed']:
 ringprod+=block(packed,'struct '+name+' {')+';\n'
ringprod+='#define packedvq(vq) ((struct virtqueue_packed *)vq)\n'
for name in ['static void virtqueue_peek_next_head_packed','static int\nvirtqueue_add_buf_packed']:
 ringprod+=block(packed,name)+'\n'
rf=(here/'ring_test.c').read_text().replace('// PRODUCTION',ringprod)
build_run('rings',rf,language='c')
mut=rf.replace('*head = vq->packed.next_avail_idx;','*head = vq->free_head;',1);assert mut!=rf
build_run('reject-packed-head-is-bufferid',mut,language='c',expect=1)
# Actual scheduler callback trace location must follow real normalization and
# suppression, and use the epoch carried by this synchronized notification.
v=(b/'viogpu/viogpudo/viogpudo.cpp').read_text()
fp=block(v,'struct VIOGPU_NATIVE_SCHEDULER_NOTIFICATION')+';\n'+block(v,'static BOOLEAN VioGpuNotifyNativeSchedulerAtDirql')
ff=(here/'fence_test.cpp.in').read_text().replace('// PRODUCTION',fp)
build_run('fence',ff)
mut=ff.replace('notification->Data.DmaCompleted.SubmissionFenceId;','12;',1);assert mut!=ff
build_run('reject-fence-request-watermark',mut,expect=1)
# Capture exact inputs as evidence, including changed queue body extraction.
inputs={str(p.relative_to(b)):sha(p) for p in b.rglob('*') if p.is_file()}
(out/'result.json').write_text(json.dumps(dict(passed=all(r['passed'] for r in results),scope='Host production-helper and production-source boundary fixtures only; not WDK compile/runtime/hardware',results=results,inputs=inputs),indent=2)+'\n')
print(json.dumps(dict(passed=True,cases=len(results),result=str(out/'result.json'))))
