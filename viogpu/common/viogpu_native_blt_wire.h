#pragma once

/* Paired little-endian private transport, feature bit 12. QUERY is required
 * after creation or backing replacement. HostResetGeneration and the host's
 * non-reused Incarnation must match both endpoints before any GPU operation.
 * The ordinary endpoint is a linear SG view; BufferId is zero. A native view
 * must match the authentic AHB descriptor including BufferId and stride.
 * No guest pointer, FD or native handle crosses this wire.
 *
 * COPY_ONLY never changes scanout. PUBLISH requires an owned output and may
 * be refused before any destination write while that path is unavailable.
 * All 1..256 regions are validated before mutation. The response is emitted
 * only after GPU completion; an error after submission requires quarantine.
 */
#define VIOGPU_NATIVE_BLT_FEATURE 12U
#define VIOGPU_NATIVE_BLT_QUERY_COMMAND 0xd224U
#define VIOGPU_NATIVE_BLT_IDENTITY_RESPONSE 0xd225U
#define VIOGPU_NATIVE_BLT_COPY_COMMAND 0xd226U
#define VIOGPU_NATIVE_BLT_COPY_RESPONSE 0xd227U
#define VIOGPU_NATIVE_BLT_COPY_ONLY 1U
#define VIOGPU_NATIVE_BLT_PUBLISH 2U
#define VIOGPU_NATIVE_BLT_PUBLISH_ONLY 4U /* zero source and zero regions */
#define VIOGPU_NATIVE_BLT_REFRESH_ONLY 8U /* last published snapshot, no copy */
#define VIOGPU_NATIVE_BLT_MAX_REGIONS 256U

#pragma pack(push, 4)
struct VIOGPU_NATIVE_BLT_HEADER {
    unsigned int Type, Flags;
    unsigned long long FenceId;
    unsigned int ContextId;
    unsigned char RingIndex, Padding[3];
};
struct VIOGPU_NATIVE_BLT_ENDPOINT {
    unsigned int ResourceId, Width, Height, Stride, Fourcc, Reserved;
    unsigned long long Incarnation, Size, BufferId;
};
struct VIOGPU_NATIVE_BLT_REGION {
    unsigned int SourceX, SourceY, DestinationX, DestinationY, Width, Height;
};
struct VIOGPU_NATIVE_BLT_QUERY {
    VIOGPU_NATIVE_BLT_HEADER Header;
    unsigned int ResourceId, Reserved;
    unsigned long long Cookie;
};
struct VIOGPU_NATIVE_BLT_IDENTITY {
    VIOGPU_NATIVE_BLT_HEADER Header;
    unsigned int ResourceId, Kind; /* 1 ordinary SG, 2 native AHB */
    unsigned long long Cookie, Incarnation, HostResetGeneration, BufferId;
};
struct VIOGPU_NATIVE_BLT_COMMAND {
    VIOGPU_NATIVE_BLT_HEADER Header;
    unsigned long long Cookie, HostResetGeneration;
    unsigned int Flags, RegionCount;
    VIOGPU_NATIVE_BLT_ENDPOINT Source, Destination;
    /* Immediately followed by RegionCount VIOGPU_NATIVE_BLT_REGION values. */
};
struct VIOGPU_NATIVE_BLT_RESPONSE {
    VIOGPU_NATIVE_BLT_HEADER Header;
    unsigned long long Cookie, HostResetGeneration, SourceIncarnation, DestinationIncarnation;
    unsigned long long CopiedBytes, UploadedBytes, ReadbackBytes;
};
#pragma pack(pop)
static_assert(sizeof(VIOGPU_NATIVE_BLT_HEADER)==24,"Blt header wire size");
static_assert(sizeof(VIOGPU_NATIVE_BLT_ENDPOINT)==48,"Blt endpoint wire size");
static_assert(sizeof(VIOGPU_NATIVE_BLT_REGION)==24,"Blt region wire size");
static_assert(sizeof(VIOGPU_NATIVE_BLT_QUERY)==40,"Blt query wire size");
static_assert(sizeof(VIOGPU_NATIVE_BLT_IDENTITY)==64,"Blt identity wire size");
static_assert(sizeof(VIOGPU_NATIVE_BLT_COMMAND)==144,"Blt command wire size");
static_assert(sizeof(VIOGPU_NATIVE_BLT_RESPONSE)==80,"Blt response wire size");
