#pragma once
#include <stddef.h>
#include "viogpu_native_blt_wire.h"
#include "viogpu_scanout_geometry_wire.h"

static_assert(sizeof(int) == 4 && sizeof(unsigned long long) == 8, "Timing scalar widths");
/* Private diagnostic ABI only; no host wire or public DDI changes. */
enum VioGpuNativeTimingStage : unsigned int
{
    VioGpuTimingPresent = 1, VioGpuTimingPresentSelected,
    VioGpuTimingFlip, VioGpuTimingFlipSelected, VioGpuTimingFlipPickup,
    VioGpuTimingBind, VioGpuTimingPublish, VioGpuTimingKickBegin,
    VioGpuTimingKickEnd, VioGpuTimingResponse, VioGpuTimingNativeResponse,
    VioGpuTimingPresentConsumed, VioGpuTimingReleaseConsumed,
    VioGpuTimingRefreshConsumed, VioGpuTimingFence, VioGpuTimingQueueAttempt, VioGpuTimingLimit = 255
};
struct VioGpuNativeTimingId
{
    unsigned long long Packet, Buffer, Allocation, Adapter, Generation;
    unsigned long long GuestSequence, HostOperation, Fence;
    unsigned int Command, Resource, Context, Ring, Flags;
    unsigned int Descriptor, DescriptorId, Wrap, Queue, Status;
};
struct VioGpuNativeTimingRecord
{
    VioGpuNativeTimingId Id;
    unsigned long long Qpc, Frequency, StartQpc;
    unsigned int Event, Stage, Irql, ArmingSkips;
};
struct alignas(8) VioGpuNativeTimingState
{
    volatile int Phase, Count, ArmingSkips; // 0 new, 1 initializing, 2 live, 3 ended
    unsigned long long Start, Frequency;
};

/* Ops supplies only the real OS boundaries. Tests instantiate this exact
 * implementation. All state is static nonpaged storage; no locks/allocations.
 * Reservations may finish concurrently after a terminal event is written.
 * Event IDs identify reservation order, not ETW write order or QPC order. */
template<class Ops> class VioGpuNativeTimingCapture
{
    VioGpuNativeTimingState &s;
    void stop(unsigned long long now, unsigned int reason)
    {
        if (Ops::cas(&s.Phase, 3, 2) != 2) return;
        VioGpuNativeTimingRecord r = {};
        r.Qpc = now; r.Frequency = s.Frequency; r.StartQpc = s.Start;
        r.Stage = VioGpuTimingLimit; r.Id.Status = reason;
        r.Event = 32769; r.Irql = Ops::irql();
        r.ArmingSkips = static_cast<unsigned int>(Ops::load(&s.ArmingSkips));
        Ops::write(r);
    }
  public:
    explicit VioGpuNativeTimingCapture(VioGpuNativeTimingState &state) : s(state) {}
    void emit(unsigned int stage, const VioGpuNativeTimingId &id)
    {
        if (!Ops::enabled()) return; // Before QPC, atomics and ETW.
        int phase = Ops::load(&s.Phase);
        if (phase == 3) return;
        unsigned long long now = 0;
        if (phase == 0 && Ops::cas(&s.Phase, 1, 0) == 0)
        {
            s.Start = now = Ops::clock(&s.Frequency);
            Ops::cas(&s.Phase, 2, 1); // release immutable calibration fields
        }
        else if (Ops::load(&s.Phase) != 2)
        {
            Ops::increment(&s.ArmingSkips);
            return;
        }
        if (now == 0 && s.Start != 0) now = Ops::clock(nullptr);
        if (now == 0 || s.Start == 0 || s.Frequency == 0 || now < s.Start)
        { stop(now, 3); return; }
        if ((now - s.Start) / s.Frequency >= 10)
        { stop(now, 1); return; }
        int event = Ops::increment(&s.Count);
        if (event > 32768) { stop(now, 2); return; }
        VioGpuNativeTimingRecord r = {};
        r.Id = id; r.Qpc = now; r.Frequency = s.Frequency; r.StartQpc = s.Start;
        r.Event = static_cast<unsigned int>(event); r.Stage = stage; r.Irql = Ops::irql();
        r.ArmingSkips = static_cast<unsigned int>(Ops::load(&s.ArmingSkips));
        Ops::write(r);
    }
};

/* Read only complete fixed commands; no unknown payload becomes an identity.
 * Byte loads avoid misaligned accesses in packed GPU command layouts. */
inline unsigned int VioGpuTimingU32(const unsigned char *p)
{
    return static_cast<unsigned int>(p[0]) | (static_cast<unsigned int>(p[1]) << 8) |
           (static_cast<unsigned int>(p[2]) << 16) | (static_cast<unsigned int>(p[3]) << 24);
}
inline unsigned long long VioGpuTimingU64(const unsigned char *p)
{
    return VioGpuTimingU32(p) | (static_cast<unsigned long long>(VioGpuTimingU32(p + 4)) << 32);
}
inline bool VioGpuTimingDecode(const void *bytes, unsigned int size, VioGpuNativeTimingId *id)
{
    if (bytes == nullptr || id == nullptr || size < 24) return false;
    const auto p = static_cast<const unsigned char *>(bytes);
    id->Command = VioGpuTimingU32(p); id->Flags = VioGpuTimingU32(p + 4);
    id->Fence = VioGpuTimingU64(p + 8); id->Context = VioGpuTimingU32(p + 16); id->Ring = p[20];
    if (id->Command == VIRTIO_GPU_CMD_RESOURCE_FLUSH && size >= 48)
        id->Resource = VioGpuTimingU32(p + 40);
    else if ((id->Command == VIRTIO_GPU_CMD_PRESENT_NATIVE_AHB ||
              id->Command == VIRTIO_GPU_CMD_REFRESH_NATIVE_AHB ||
              id->Command == VIRTIO_GPU_CMD_WAIT_NATIVE_AHB_RELEASE) && size >= 40)
    {
        id->Resource = VioGpuTimingU32(p + 24); id->GuestSequence = VioGpuTimingU64(p + 32);
    }
    else if ((id->Command == VIRTIO_GPU_CMD_PRESENT_SCANOUT_GEOMETRY ||
              id->Command == VIRTIO_GPU_CMD_REFRESH_SCANOUT_GEOMETRY) && size >= sizeof(VIOGPU_PRESENT_SCANOUT_GEOMETRY))
    {
        id->Resource = VioGpuTimingU32(p + 24); id->GuestSequence = VioGpuTimingU64(p + 32);
        id->Generation = VioGpuTimingU64(p + 40);
    }
    else if (id->Command == VIOGPU_NATIVE_BLT_COPY_COMMAND && size >= sizeof(VIOGPU_NATIVE_BLT_COMMAND))
    {
        id->Resource = VioGpuTimingU32(p + offsetof(VIOGPU_NATIVE_BLT_COMMAND, Destination));
        id->GuestSequence = VioGpuTimingU64(p + offsetof(VIOGPU_NATIVE_BLT_COMMAND, Cookie));
        id->Generation = VioGpuTimingU64(p + offsetof(VIOGPU_NATIVE_BLT_COMMAND, HostResetGeneration));
    }
    return true;
}

#if !defined(VIOGPU_NATIVE_TIMING_TEST)
__declspec(code_seg(".text")) bool VioGpuNativeTimingEnabled();
__declspec(code_seg(".text")) void VioGpuNativeTimingEmit(unsigned int stage, const VioGpuNativeTimingId &id);
#endif
