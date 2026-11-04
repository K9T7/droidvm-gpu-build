#ifndef VIOGPU_WDDM_ABI_H
#define VIOGPU_WDDM_ABI_H

/*
 * Experimental pre-v1 snapshot. Version 1 must not be published until the
 * guest-backed allocation, submit, and retirement contracts are complete.
 */
#define VIOGPU_WDDM_ABI_MAGIC                0x504D5644U
#define VIOGPU_WDDM_ABI_VERSION              0U

#define VIOGPU_WDDM_CAPABILITIES_NONE        0ULL

#define VIOGPU_WDDM_ALLOCATION_PRIMARY       0x00000001U
#define VIOGPU_WDDM_ALLOCATION_CPU_VISIBLE   0x00000002U
#define VIOGPU_WDDM_ALLOCATION_NATIVE        0x00000004U
#define VIOGPU_WDDM_ALLOCATION_GPU_READ_ONLY 0x00000008U

#define VIOGPU_WDDM_CONTEXT_FLAGS_NONE       0U
#define VIOGPU_WDDM_CONTEXT_SHARED_DOMAIN    0x00000001U
#define VIOGPU_WDDM_ESCAPE_FLAGS_NONE        0U
/* IMPORT_NATIVE: when the calling context already owns the share, map nothing
 * and answer with the owner's existing address instead of refusing. A context
 * cannot import its own export, and a process does open a resource it created
 * itself. */
#define VIOGPU_WDDM_ESCAPE_FLAGS_ALIAS_OWNER 0x00000001U
#define VIOGPU_WDDM_RESOURCE_SHARE_NATIVE_SURFACE 0x00000001U
#define VIOGPU_WDDM_RENDER_FLAGS_NONE        0U
#define VIOGPU_WDDM_RENDER_IMPORTED_REFERENCES 0x00000001U
#define VIOGPU_WDDM_IMPORTED_REFERENCES_VERSION 2U
#define VIOGPU_WDDM_IMPORTED_REFERENCE_LIMIT 256U

#define VIOGPU_WDDM_REFERENCE_READ           0x00000001U
#define VIOGPU_WDDM_REFERENCE_WRITE          0x00000002U

typedef unsigned int VIOGPU_WDDM_UINT32;
typedef unsigned long long VIOGPU_WDDM_UINT64;

typedef enum VIOGPU_WDDM_FORMAT
{
    VIOGPU_WDDM_FORMAT_NONE = 0,
    VIOGPU_WDDM_FORMAT_B8G8R8A8_UNORM = 1,
    VIOGPU_WDDM_FORMAT_B8G8R8X8_UNORM = 2,
    VIOGPU_WDDM_FORMAT_R8G8B8A8_UNORM = 3,
    VIOGPU_WDDM_FORMAT_R10G10B10A2_UNORM = 4,
    VIOGPU_WDDM_FORMAT_B10G10R10A2_UNORM = 5,
} VIOGPU_WDDM_FORMAT;

typedef enum VIOGPU_WDDM_RENDER_OPCODE
{
    VIOGPU_WDDM_RENDER_NATIVE_SUBMIT = 1,
    VIOGPU_WDDM_RENDER_ALLOCATION_COPY = 2,
} VIOGPU_WDDM_RENDER_OPCODE;

typedef enum VIOGPU_WDDM_ESCAPE_OPCODE
{
    VIOGPU_WDDM_ESCAPE_GET_CONTEXT_INFO = 1,
    VIOGPU_WDDM_ESCAPE_GET_COMPLETED_FENCE = 2,
    VIOGPU_WDDM_ESCAPE_PRESENT_BLIT = 3,
    VIOGPU_WDDM_ESCAPE_GET_GPU_TIMESTAMP = 4,
    VIOGPU_WDDM_ESCAPE_EXPORT_NATIVE = 5,
    VIOGPU_WDDM_ESCAPE_IMPORT_NATIVE = 6,
    VIOGPU_WDDM_ESCAPE_RELEASE_NATIVE = 7,
    VIOGPU_WDDM_ESCAPE_ALLOCATE_NATIVE_SURFACE = 8,
    VIOGPU_WDDM_ESCAPE_FREE_NATIVE_SURFACE = 9,
    VIOGPU_WDDM_ESCAPE_QUERY_NATIVE_SURFACE_RESOURCE = 10,
    VIOGPU_WDDM_ESCAPE_PUBLISH_NATIVE = 11,
    /* Opcodes 12-14 belong to the scanout geometry extension. */
    VIOGPU_WDDM_ESCAPE_QUERY_NATIVE_SURFACE_CAPABILITIES = 15,
} VIOGPU_WDDM_ESCAPE_OPCODE;

#pragma pack(push, 4)

typedef struct VIOGPU_WDDM_ABI_HEADER
{
    VIOGPU_WDDM_UINT32 Magic;
    VIOGPU_WDDM_UINT32 Version;
    VIOGPU_WDDM_UINT32 Size;
    VIOGPU_WDDM_UINT32 Reserved;
} VIOGPU_WDDM_ABI_HEADER;

typedef struct VIOGPU_WDDM_ADAPTER_INFO
{
    VIOGPU_WDDM_ABI_HEADER Header;
    VIOGPU_WDDM_UINT64 Capabilities;
    VIOGPU_WDDM_UINT64 ResetGeneration;
    VIOGPU_WDDM_UINT32 MsmMajorVersion;
    VIOGPU_WDDM_UINT32 MsmMinorVersion;
    VIOGPU_WDDM_UINT32 MsmPatchVersion;
    VIOGPU_WDDM_UINT32 GpuId;
    VIOGPU_WDDM_UINT64 ChipId;
    VIOGPU_WDDM_UINT32 GmemSize;
    VIOGPU_WDDM_UINT32 PriorityCount;
    VIOGPU_WDDM_UINT64 GmemBase;
    VIOGPU_WDDM_UINT32 HighestBankBit;
    VIOGPU_WDDM_UINT32 HasCachedCoherentMemory;
    VIOGPU_WDDM_UINT64 UbwcSwizzle;
    VIOGPU_WDDM_UINT64 MacrotileMode;
    VIOGPU_WDDM_UINT64 UcheTrapBase;
    VIOGPU_WDDM_UINT32 HasRayTracing;
    VIOGPU_WDDM_UINT32 MaxFrequency;
    VIOGPU_WDDM_UINT64 Reserved[2];
} VIOGPU_WDDM_ADAPTER_INFO;

typedef struct VIOGPU_WDDM_ALLOCATION_INFO
{
    VIOGPU_WDDM_ABI_HEADER Header;
    VIOGPU_WDDM_UINT64 Size;
    VIOGPU_WDDM_UINT64 Alignment;
    VIOGPU_WDDM_UINT64 RequestedIova;
    VIOGPU_WDDM_UINT64 ExpectedResetGeneration;
    VIOGPU_WDDM_UINT32 Flags;
    VIOGPU_WDDM_UINT32 Format;
    VIOGPU_WDDM_UINT32 Width;
    VIOGPU_WDDM_UINT32 Height;
    VIOGPU_WDDM_UINT32 Pitch;
    VIOGPU_WDDM_UINT32 RefreshRateNumerator;
    VIOGPU_WDDM_UINT32 RefreshRateDenominator;
    /* Exact revision 0 binds each native allocation to one context. */
    VIOGPU_WDDM_UINT32 ContextId;
} VIOGPU_WDDM_ALLOCATION_INFO;

typedef struct VIOGPU_WDDM_CONTEXT_CREATE
{
    VIOGPU_WDDM_ABI_HEADER Header;
    VIOGPU_WDDM_UINT64 ExpectedResetGeneration;
    VIOGPU_WDDM_UINT32 Flags;
    VIOGPU_WDDM_UINT32 Reserved;
} VIOGPU_WDDM_CONTEXT_CREATE;

/* Optional exact-size extension. The OS scheduling context is new, while its
 * allocations and Host submit queue belong to the named same-device domain.
 * No UMD pointer or OS context handle is accepted as domain identity. */
typedef struct VIOGPU_WDDM_CONTEXT_CREATE_SHARED
{
    VIOGPU_WDDM_CONTEXT_CREATE Base;
    VIOGPU_WDDM_UINT32 AllocationContextId;
    VIOGPU_WDDM_UINT32 Reserved;
} VIOGPU_WDDM_CONTEXT_CREATE_SHARED;

typedef struct VIOGPU_WDDM_CONTEXT_INFO
{
    VIOGPU_WDDM_ABI_HEADER Header;
    VIOGPU_WDDM_UINT32 Opcode;
    VIOGPU_WDDM_UINT32 Flags;
    VIOGPU_WDDM_UINT64 ExpectedResetGeneration;
    VIOGPU_WDDM_UINT64 VaStart;
    VIOGPU_WDDM_UINT64 VaSize;
    VIOGPU_WDDM_UINT64 ResetGeneration;
    VIOGPU_WDDM_UINT32 ContextId;
    VIOGPU_WDDM_UINT32 SubmitQueueId;
} VIOGPU_WDDM_CONTEXT_INFO;

/* Context-scoped completion snapshot. CompletedFence is the UMD submit
 * sequence endpoint, not the opaque VidSch fence id. */
typedef struct VIOGPU_WDDM_FENCE_INFO
{
    VIOGPU_WDDM_ABI_HEADER Header;
    VIOGPU_WDDM_UINT32 Opcode;
    VIOGPU_WDDM_UINT32 Flags;
    VIOGPU_WDDM_UINT64 ExpectedResetGeneration;
    VIOGPU_WDDM_UINT64 CompletedFence;
    VIOGPU_WDDM_UINT64 ResetGeneration;
    VIOGPU_WDDM_UINT32 ContextId;
    VIOGPU_WDDM_UINT32 Reserved;
} VIOGPU_WDDM_FENCE_INFO;

/* Additive owner publication of a native share; old KMDs reject this distinct
 * size (40 bytes), and the owner then waits on the CPU as before. Adapter
 * scoped: it names no context. The KMD snapshots the owner's writes to the
 * shared allocation rendered so far; an importer submission is admitted only
 * once those have retired, so the owner need not wait for them itself. */
typedef struct VIOGPU_WDDM_NATIVE_PUBLISH
{
    VIOGPU_WDDM_ABI_HEADER Header;
    VIOGPU_WDDM_UINT32 Opcode;
    VIOGPU_WDDM_UINT32 Flags;
    VIOGPU_WDDM_UINT64 ShareKey;
    VIOGPU_WDDM_UINT64 Reserved;
} VIOGPU_WDDM_NATIVE_PUBLISH;

/* Additive adapter-only discovery. Keep VIOGPU_WDDM_ADAPTER_INFO and its
 * capability mask unchanged for older Vulkan ICDs. All payload fields are
 * zero in a request; a reply reports the actual current reset generation. */
#define VIOGPU_WDDM_NATIVE_SURFACE_CAP_BLT 0x00000001u
typedef struct VIOGPU_WDDM_NATIVE_SURFACE_CAPABILITIES
{
    VIOGPU_WDDM_ABI_HEADER Header;
    VIOGPU_WDDM_UINT32 Opcode;
    VIOGPU_WDDM_UINT32 Flags;
    VIOGPU_WDDM_UINT64 ResetGeneration;
    VIOGPU_WDDM_UINT32 Capabilities;
    VIOGPU_WDDM_UINT32 Reserved;
} VIOGPU_WDDM_NATIVE_SURFACE_CAPABILITIES;

/* Additive context escape. Existing ABI v0 buffers and adapter capability bits
 * stay unchanged. A successful real read is the support probe; old KMDs reject
 * this distinct size. GPU ticks share the CP timestamp-query epoch and period.
 * Zero, unsupported hosts and stale reset epochs must not return success. */
typedef struct VIOGPU_WDDM_TIMESTAMP_INFO
{
    VIOGPU_WDDM_ABI_HEADER Header;
    VIOGPU_WDDM_UINT32 Opcode;
    VIOGPU_WDDM_UINT32 Flags;
    VIOGPU_WDDM_UINT64 ExpectedResetGeneration;
    VIOGPU_WDDM_UINT64 GpuTimestamp;
    VIOGPU_WDDM_UINT64 ResetGeneration;
    VIOGPU_WDDM_UINT32 ContextId;
    VIOGPU_WDDM_UINT32 TimestampValidBits;
    VIOGPU_WDDM_UINT64 TimestampFrequency;
    VIOGPU_WDDM_UINT64 Reserved[2];
} VIOGPU_WDDM_TIMESTAMP_INFO;

/* Additive cross-context sharing of native allocations; old KMDs reject this
 * distinct size. All three opcodes are issued on a native context.
 *   EXPORT_NATIVE  Iova names a native allocation of the calling context. The
 *                  KMD returns an unguessable nonzero ShareKey below 2^32
 *                  (stable per allocation) and the allocation's backing Size.
 *   IMPORT_NATIVE  Maps the allocation behind ShareKey into the calling
 *                  context at Iova; Size must equal the exported Size. The host
 *                  shares the pages, no copy is made.
 *   RELEASE_NATIVE Undoes the IMPORT_NATIVE of ShareKey at Iova.
 * A key dies with its allocation, which also revokes every import of it. */
typedef struct VIOGPU_WDDM_NATIVE_SHARE
{
    VIOGPU_WDDM_ABI_HEADER Header;
    VIOGPU_WDDM_UINT32 Opcode;
    VIOGPU_WDDM_UINT32 Flags;
    VIOGPU_WDDM_UINT64 ExpectedResetGeneration;
    VIOGPU_WDDM_UINT64 ShareKey;
    VIOGPU_WDDM_UINT64 Iova;
    VIOGPU_WDDM_UINT64 Size;
    VIOGPU_WDDM_UINT32 ContextId;
    VIOGPU_WDDM_UINT32 Reserved;
    VIOGPU_WDDM_UINT64 Reserved2[3];
} VIOGPU_WDDM_NATIVE_SHARE;

/* Optional resource-level private data of a zero-copy shared D3D resource.
 * Its pixels live in the creator's exported native allocation (ShareKey, see
 * VIOGPU_WDDM_NATIVE_SHARE); every opener imports that allocation instead of
 * copying through the resource's own allocation. Stride is the row pitch of
 * the linear layout both sides use. */
typedef struct VIOGPU_WDDM_RESOURCE_SHARE
{
    VIOGPU_WDDM_ABI_HEADER Header;
    VIOGPU_WDDM_UINT64 ShareKey;
    VIOGPU_WDDM_UINT32 Stride;
    VIOGPU_WDDM_UINT32 Flags;
    VIOGPU_WDDM_UINT64 Reserved[2];
} VIOGPU_WDDM_RESOURCE_SHARE;

/* Adapter-only host allocation. IMPORT_NATIVE subsequently selects the GPU
 * context. FREE drops the creator lease; import and WDDM/display leases keep
 * the same backing alive until their confirmed retirement. */
typedef struct VIOGPU_WDDM_NATIVE_SURFACE
{
    VIOGPU_WDDM_ABI_HEADER Header;
    VIOGPU_WDDM_UINT32 Opcode;
    VIOGPU_WDDM_UINT32 Flags;
    VIOGPU_WDDM_UINT64 ExpectedResetGeneration;
    VIOGPU_WDDM_UINT64 ShareKey;
    VIOGPU_WDDM_UINT64 Size;
    VIOGPU_WDDM_UINT64 ResetGeneration;
    VIOGPU_WDDM_UINT64 Modifier;
    VIOGPU_WDDM_UINT64 PlaneOffset;
    VIOGPU_WDDM_UINT32 ResourceId;
    VIOGPU_WDDM_UINT32 ContextId;
    VIOGPU_WDDM_UINT32 Width;
    VIOGPU_WDDM_UINT32 Height;
    VIOGPU_WDDM_UINT32 Fourcc;
    VIOGPU_WDDM_UINT32 Stride;
    VIOGPU_WDDM_UINT32 PlaneCount;
    VIOGPU_WDDM_UINT32 LayoutFlags;
    VIOGPU_WDDM_UINT64 Reserved[3];
} VIOGPU_WDDM_NATIVE_SURFACE;

/* Resolve a creator's real runtime allocation to its verified parent resource.
 * Handles are process-local D3DKMT handles, never driver-private pointers.
 * ResourceHandle and Reserved must be zero on input. */
typedef struct VIOGPU_WDDM_NATIVE_SURFACE_RESOURCE
{
    VIOGPU_WDDM_ABI_HEADER Header;
    VIOGPU_WDDM_UINT32 Opcode;
    VIOGPU_WDDM_UINT32 Flags;
    VIOGPU_WDDM_UINT32 AllocationHandle;
    VIOGPU_WDDM_UINT32 ResourceHandle;
    VIOGPU_WDDM_UINT64 ShareKey;
    VIOGPU_WDDM_UINT64 Size;
    VIOGPU_WDDM_UINT64 ResetGeneration;
    VIOGPU_WDDM_UINT64 Reserved;
} VIOGPU_WDDM_NATIVE_SURFACE_RESOURCE;

typedef struct VIOGPU_WDDM_RENDER_COMMAND
{
    VIOGPU_WDDM_ABI_HEADER Header;
    VIOGPU_WDDM_UINT32 Opcode;
    VIOGPU_WDDM_UINT32 Flags;
    VIOGPU_WDDM_UINT64 ExpectedResetGeneration;
    VIOGPU_WDDM_UINT32 AllocationReferencesOffset;
    VIOGPU_WDDM_UINT32 AllocationReferenceCount;
    VIOGPU_WDDM_UINT32 CommandStreamOffset;
    VIOGPU_WDDM_UINT32 CommandStreamSize;
    VIOGPU_WDDM_UINT32 Reserved[4];
} VIOGPU_WDDM_RENDER_COMMAND;

/* Scheduled BGRA allocation copy. The runtime allocation list supplies source
 * at index 0 and destination at index 1; no user pointers or GPU addresses are
 * accepted. VidMm pages both allocations in before VidSch executes the copy. */
typedef struct VIOGPU_WDDM_ALLOCATION_COPY
{
    VIOGPU_WDDM_ABI_HEADER Header;
    VIOGPU_WDDM_UINT32 Opcode;
    VIOGPU_WDDM_UINT32 Flags;
    VIOGPU_WDDM_UINT32 Width;
    VIOGPU_WDDM_UINT32 Height;
    VIOGPU_WDDM_UINT32 Reserved[8];
} VIOGPU_WDDM_ALLOCATION_COPY;

/* Frame publication. The user-mode driver renders on the host, so the guest
 * pages behind its back buffer stay zero and nothing the display path copies
 * from them can be visible. This carries the finished frame itself: the
 * geometry here, the pixels immediately after this structure. It names no
 * resource -- the receiver publishes to the surface it already scans out. */
typedef struct VIOGPU_WDDM_PRESENT_BLIT
{
    VIOGPU_WDDM_ABI_HEADER Header;
    VIOGPU_WDDM_UINT32 Opcode;
    VIOGPU_WDDM_UINT32 Flags;
    VIOGPU_WDDM_UINT32 Width;
    VIOGPU_WDDM_UINT32 Height;
    VIOGPU_WDDM_UINT32 SourcePitch;
    VIOGPU_WDDM_UINT32 Format;
    VIOGPU_WDDM_UINT32 PayloadSize;
    VIOGPU_WDDM_UINT32 ReadbackUsec;
} VIOGPU_WDDM_PRESENT_BLIT;

typedef struct VIOGPU_WDDM_ALLOCATION_REFERENCE
{
    VIOGPU_WDDM_UINT32 AllocationIndex;
    VIOGPU_WDDM_UINT32 Flags;
    VIOGPU_WDDM_UINT64 AllocationOffset;
    VIOGPU_WDDM_UINT64 Length;
    VIOGPU_WDDM_UINT32 PatchOffset;
    VIOGPU_WDDM_UINT32 Reserved;
} VIOGPU_WDDM_ALLOCATION_REFERENCE;

/* RENDER_IMPORTED_REFERENCES preserves the 64-byte render header. Reserved
 * words name {table offset, count, extension version, zero}. This table follows
 * the owned references and precedes the command stream. It carries exact image
 * accesses, never all live imports. No runtime allocation handle is invented. */
typedef struct VIOGPU_WDDM_IMPORTED_REFERENCE
{
    VIOGPU_WDDM_UINT64 ShareKey;
    VIOGPU_WDDM_UINT64 Iova;
    VIOGPU_WDDM_UINT64 Size;
    VIOGPU_WDDM_UINT64 ResetGeneration;
    VIOGPU_WDDM_UINT32 Access;
    /* Version 2: HostSurface VidMm allocation-list index plus one; zero for
     * an imported context-owned BO. Retain the exact 40-byte record layout. */
    VIOGPU_WDDM_UINT32 Reserved;
} VIOGPU_WDDM_IMPORTED_REFERENCE;

#pragma pack(pop)

#endif
