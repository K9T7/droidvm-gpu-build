#include <cassert>
#include <cstdint>
#include <cstring>
#include <vector>
#include <mutex>
#include <thread>
#include <atomic>
#define VIOGPU_WIRE_U8 uint8_t
#define VIOGPU_WIRE_I8 int8_t
#define VIOGPU_WIRE_U32 uint32_t
#define VIOGPU_WIRE_I32 int32_t
#define VIOGPU_WIRE_U64 uint64_t
#include "../../common/viogpu_3d_wire.h"
#define VIOGPU_NATIVE_TIMING_TEST
#include "../../common/native_timing.h"

struct Ops
{
    static bool on;
    static unsigned long long now, hz;
    static std::atomic<unsigned> clocks, atomics;
    static std::vector<VioGpuNativeTimingRecord> records;
    static std::mutex mutex;
    static bool enabled() { return on; }
    static int load(volatile int *p) { ++atomics; return __atomic_load_n(p, __ATOMIC_SEQ_CST); }
    static int cas(volatile int *p, int next, int old) { ++atomics; __atomic_compare_exchange_n(p,&old,next,false,__ATOMIC_SEQ_CST,__ATOMIC_SEQ_CST); return old; }
    static int increment(volatile int *p) { ++atomics; return __atomic_add_fetch(p,1,__ATOMIC_SEQ_CST); }
    static unsigned long long clock(unsigned long long *frequency) { ++clocks; if(frequency) *frequency=hz; return now; }
    static unsigned irql() { return 7; }
    static void write(const VioGpuNativeTimingRecord &r) { std::lock_guard<std::mutex> l(mutex); records.push_back(r); }
    static void reset() { on=true; now=100; hz=1000; clocks=atomics=0; records.clear(); }
};
bool Ops::on; unsigned long long Ops::now,Ops::hz;
std::atomic<unsigned> Ops::clocks,Ops::atomics;
std::vector<VioGpuNativeTimingRecord> Ops::records; std::mutex Ops::mutex;

int main()
{
    VioGpuNativeTimingId id={};
    id.Packet=0xffffffffffffffffULL; id.Resource=0xffffffffU; id.Fence=123; id.Descriptor=0;
    Ops::reset(); Ops::on=false;
    VioGpuNativeTimingState s={}; VioGpuNativeTimingCapture<Ops> capture(s);
    for(int i=0;i<100;++i) capture.emit(VioGpuTimingPresent,id);
    assert(Ops::clocks==0 && Ops::atomics==0 && Ops::records.empty() && s.Phase==0);
    Ops::on=true; capture.emit(VioGpuTimingPublish,id);
    assert(s.Phase==2 && Ops::records.size()==1 && Ops::clocks==1);
    auto r=Ops::records.back(); assert(r.Qpc==100 && r.StartQpc==100 && r.Frequency==1000 && r.Irql==7);
    assert(r.Id.Packet==id.Packet && r.Id.Descriptor==0 && r.Id.Resource==id.Resource);
    // Disable/re-enable is not a rearm and incurs no clock/atomic while off.
    auto before=Ops::atomics.load(); auto clocks=Ops::clocks.load();
    Ops::on=false; capture.emit(VioGpuTimingKickBegin,id); assert(Ops::atomics==before && Ops::clocks==clocks);
    Ops::on=true; Ops::now=10099; capture.emit(VioGpuTimingResponse,id); assert(s.Phase==2);
    Ops::now=10100; capture.emit(VioGpuTimingResponse,id);
    assert(s.Phase==3 && Ops::records.back().Stage==255 && Ops::records.back().Id.Status==1);
    clocks=Ops::clocks; capture.emit(VioGpuTimingPresent,id); assert(Ops::clocks==clocks);
    // Initial zero, armed zero, regression and missing frequency end permanently.
    for(int reason=0;reason<4;++reason) {
        Ops::reset(); VioGpuNativeTimingState q={}; VioGpuNativeTimingCapture<Ops> c(q);
        if(reason==0) Ops::now=0;
        if(reason==1) Ops::hz=0;
        c.emit(1,id);
        if(reason>=2) { Ops::now=reason==2?0:99; c.emit(1,id); }
        assert(q.Phase==3 && Ops::records.back().Id.Status==3);
        auto n=Ops::records.size(); Ops::now=200; c.emit(1,id); assert(Ops::records.size()==n);
    }
    Ops::reset(); VioGpuNativeTimingState bounded={}; VioGpuNativeTimingCapture<Ops> limit(bounded);
    for(int i=0;i<32770;++i) limit.emit(1,id);
    assert(Ops::records.size()==32769 && bounded.Phase==3 && Ops::records.back().Id.Status==2);
    // Real concurrent reservation path: unique bounded IDs, exactly one terminal.
    Ops::reset(); VioGpuNativeTimingState concurrent={}; VioGpuNativeTimingCapture<Ops> race(concurrent);
    race.emit(1,id); // initialize before producers; separate arming contention below
    std::vector<std::thread> threads;
    for(int i=0;i<8;++i) threads.emplace_back([&] { for(int j=0;j<5000;++j) race.emit(1,id); });
    for(auto &t:threads) t.join();
    assert(Ops::records.size()==32769 && concurrent.Phase==3);
    std::vector<bool> seen(32770); for(auto &v:Ops::records) { assert(v.Event>0 && v.Event<=32769 && !seen[v.Event]); seen[v.Event]=true; }
    // Arming contention skips explicitly; does not read unpublished calibration.
    Ops::reset(); VioGpuNativeTimingState arming={}; arming.Phase=1;
    VioGpuNativeTimingCapture<Ops>(arming).emit(1,id);
    assert(arming.ArmingSkips==1 && Ops::clocks==0 && Ops::records.empty());
    // Actual production decoder consumes real native and geometry wire structs.
    VIOGPU_PRESENT_SCANOUT_GEOMETRY geom={}; geom.Header.Type=VIRTIO_GPU_CMD_PRESENT_SCANOUT_GEOMETRY;
    geom.Header.FenceId=0xffffffffffffffffULL; geom.Header.ContextId=42; geom.Header.RingIndex=7;
    geom.ResourceId=8; geom.Sequence=901; geom.HostResetGeneration=57;
    VioGpuNativeTimingId decoded={};
    assert(VioGpuTimingDecode(&geom,sizeof(geom),&decoded));
    assert(decoded.Resource==8 && decoded.GuestSequence==901 && decoded.Generation==57 && decoded.Fence==geom.Header.FenceId && decoded.Ring==7 && decoded.Context==42);
    decoded={}; assert(VioGpuTimingDecode(&geom,sizeof(geom)-1,&decoded)); assert(decoded.Resource==0 && decoded.GuestSequence==0);
    geom.Header.Type=VIRTIO_GPU_CMD_PRESENT_NATIVE_AHB; decoded={};
    assert(VioGpuTimingDecode(&geom,40,&decoded) && decoded.Resource==8 && decoded.GuestSequence==901);
    geom.Header.Type=VIRTIO_GPU_CMD_SUBMIT_3D; decoded={};
    assert(VioGpuTimingDecode(&geom,sizeof(geom),&decoded) && decoded.Resource==0);
    assert(!VioGpuTimingDecode(&geom,23,&decoded) && !VioGpuTimingDecode(nullptr,48,&decoded));
    VIOGPU_NATIVE_BLT_COMMAND blt={}; blt.Header.Type=VIOGPU_NATIVE_BLT_COPY_COMMAND;
    blt.Destination.ResourceId=83; blt.Source.ResourceId=19; blt.Cookie=1234; blt.HostResetGeneration=22;
    decoded={}; assert(VioGpuTimingDecode(&blt,sizeof(blt),&decoded));
    assert(decoded.Resource==83 && decoded.GuestSequence==1234 && decoded.Generation==22);
    unsigned char flush[48]={}; flush[0]=4; flush[1]=1; flush[40]=55;
    decoded={}; assert(VioGpuTimingDecode(flush,48,&decoded) && decoded.Resource==55);
}
