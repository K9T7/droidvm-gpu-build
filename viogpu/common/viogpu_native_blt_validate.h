#pragma once
#include "viogpu_native_blt_wire.h"

struct VIOGPU_NATIVE_BLT_TRANSFER_BYTES {
    unsigned long long Copied, Uploaded, Readback;
};
inline bool VioGpuNativeBltPlainHeader(const VIOGPU_NATIVE_BLT_HEADER &h, unsigned int type)
{
    return h.Type == type && h.Flags == 0 && h.FenceId == 0 && h.ContextId == 0 &&
           h.RingIndex == 0 && h.Padding[0] == 0 && h.Padding[1] == 0 && h.Padding[2] == 0;
}
inline bool VioGpuNativeBltEndpointValid(const VIOGPU_NATIVE_BLT_ENDPOINT &e)
{
    return e.ResourceId != 0 && e.Incarnation != 0 && e.Reserved == 0 &&
           e.Width != 0 && e.Width <= 8192 && e.Height != 0 && e.Height <= 8192 &&
           (e.Fourcc == 0x34324241U || e.Fourcc == 0x34325241U ||
            (e.Fourcc == 0x34325258U && e.BufferId == 0)) &&
           (e.Stride & 3U) == 0 && e.Stride >= e.Width * 4U &&
           e.Size >= static_cast<unsigned long long>(e.Height - 1U) * e.Stride + e.Width * 4U &&
           e.Size <= (e.BufferId ? 256ULL : 64ULL) * 1024 * 1024;
}
inline bool VioGpuNativeBltValidateCommand(const VIOGPU_NATIVE_BLT_COMMAND *c,
                                          const VIOGPU_NATIVE_BLT_REGION *regions,
                                          VIOGPU_NATIVE_BLT_TRANSFER_BYTES *bytes)
{
    if (bytes == nullptr) return false;
    *bytes = {};
    if (c == nullptr || !VioGpuNativeBltPlainHeader(c->Header, VIOGPU_NATIVE_BLT_COPY_COMMAND) ||
        c->Cookie == 0 || c->HostResetGeneration == 0 || !VioGpuNativeBltEndpointValid(c->Destination))
        return false;
    const bool copy = c->Flags == VIOGPU_NATIVE_BLT_COPY_ONLY || c->Flags == VIOGPU_NATIVE_BLT_PUBLISH;
    const bool publish = c->Flags == VIOGPU_NATIVE_BLT_PUBLISH || c->Flags == VIOGPU_NATIVE_BLT_PUBLISH_ONLY;
    if (!copy && !publish && c->Flags != VIOGPU_NATIVE_BLT_REFRESH_ONLY) return false;
    if (copy)
    {
        if (!VioGpuNativeBltEndpointValid(c->Source) || c->Source.ResourceId == c->Destination.ResourceId ||
            (!c->Source.BufferId && !c->Destination.BufferId) ||
            (c->Source.BufferId && c->Source.BufferId == c->Destination.BufferId) ||
            c->RegionCount == 0 || c->RegionCount > VIOGPU_NATIVE_BLT_MAX_REGIONS || regions == nullptr)
            return false;
        for (unsigned int i = 0; i < c->RegionCount; ++i)
        {
            const auto &r = regions[i];
            if (!r.Width || !r.Height || r.SourceX >= c->Source.Width || r.SourceY >= c->Source.Height ||
                r.DestinationX >= c->Destination.Width || r.DestinationY >= c->Destination.Height ||
                r.Width > c->Source.Width - r.SourceX || r.Height > c->Source.Height - r.SourceY ||
                r.Width > c->Destination.Width - r.DestinationX ||
                r.Height > c->Destination.Height - r.DestinationY)
                return false;
            bytes->Copied += static_cast<unsigned long long>(r.Width) * r.Height * 4;
        }
        if ((!c->Source.BufferId || !c->Destination.BufferId) && bytes->Copied > 64ULL * 1024 * 1024)
            return false;
        if (!c->Source.BufferId) bytes->Uploaded = bytes->Copied;
        if (!c->Destination.BufferId)
        {
            bytes->Readback = bytes->Copied;
            bytes->Uploaded = static_cast<unsigned long long>(c->Destination.Width) * c->Destination.Height * 4;
        }
    }
    else
    {
        if (c->RegionCount != 0 || regions != nullptr) return false;
        const auto *sourceBytes = reinterpret_cast<const unsigned char *>(&c->Source);
        for (unsigned int i = 0; i < sizeof(c->Source); ++i)
            if (sourceBytes[i] != 0) return false;
    }
    if (publish && !c->Destination.BufferId)
        bytes->Uploaded += static_cast<unsigned long long>(c->Destination.Width) * c->Destination.Height * 4;
    return true;
}
