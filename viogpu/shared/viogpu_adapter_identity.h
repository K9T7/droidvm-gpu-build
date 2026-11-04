#pragma once

#include "viogpu_wddm_abi.h"

#pragma pack(push, 4)
/* Optional trailer for the native D3D runtime callback.  The v0 prefix and
 * its Header.Size remain 128; only callers with a full 160-byte output
 * buffer receive this independently versioned identity. */
#define VIOGPU_WDDM_ADAPTER_IDENTITY_MAGIC   0x44494C56U
#define VIOGPU_WDDM_ADAPTER_IDENTITY_VERSION 1U
#define VIOGPU_WDDM_ADAPTER_IDENTITY_VALID   1U
typedef struct VIOGPU_WDDM_ADAPTER_IDENTITY
{
    VIOGPU_WDDM_UINT32 Magic;
    VIOGPU_WDDM_UINT32 Version;
    VIOGPU_WDDM_UINT32 Size;
    VIOGPU_WDDM_UINT32 Flags;
    VIOGPU_WDDM_UINT32 AdapterLuidLowPart;
    VIOGPU_WDDM_UINT32 AdapterLuidHighPart;
    VIOGPU_WDDM_UINT32 NodeMask;
    VIOGPU_WDDM_UINT32 Reserved;
} VIOGPU_WDDM_ADAPTER_IDENTITY;

typedef struct VIOGPU_WDDM_ADAPTER_INFO_WITH_IDENTITY
{
    VIOGPU_WDDM_ADAPTER_INFO AdapterInfo;
    VIOGPU_WDDM_ADAPTER_IDENTITY Identity;
} VIOGPU_WDDM_ADAPTER_INFO_WITH_IDENTITY;

/* Independent extension: keep the v0 capabilities and first 160 bytes intact.
 * A complete trailer is returned only for a buffer of at least 192 bytes. */
#define VIOGPU_WDDM_QUEUE_DOMAIN_MAGIC       0x43445156U /* VQDC */
#define VIOGPU_WDDM_QUEUE_DOMAIN_VERSION     1U
/* Scheduler contexts may share this device's owned native allocations. This
 * does not admit native-share/AHB imports or imported-reference submissions
 * on a child scheduler context. */
#define VIOGPU_WDDM_QUEUE_DOMAIN_OWNED_ALLOCATIONS 0x00000001U
typedef struct VIOGPU_WDDM_QUEUE_DOMAIN_CAPABILITIES
{
    VIOGPU_WDDM_UINT32 Magic;
    VIOGPU_WDDM_UINT32 Version;
    VIOGPU_WDDM_UINT32 Size;
    VIOGPU_WDDM_UINT32 Flags;
    VIOGPU_WDDM_UINT32 OwnerCreateSize;
    VIOGPU_WDDM_UINT32 SharedCreateSize;
    VIOGPU_WDDM_UINT32 ContextInfoSize;
    VIOGPU_WDDM_UINT32 Reserved;
} VIOGPU_WDDM_QUEUE_DOMAIN_CAPABILITIES;

typedef struct VIOGPU_WDDM_ADAPTER_INFO_WITH_QUEUE_DOMAINS
{
    VIOGPU_WDDM_ADAPTER_INFO AdapterInfo;
    VIOGPU_WDDM_ADAPTER_IDENTITY Identity;
    VIOGPU_WDDM_QUEUE_DOMAIN_CAPABILITIES QueueDomains;
} VIOGPU_WDDM_ADAPTER_INFO_WITH_QUEUE_DOMAINS;
#pragma pack(pop)
