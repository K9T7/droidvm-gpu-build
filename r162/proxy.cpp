// Thin ARM64X dispatch adapter; no rendering or DDI translation.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <wchar.h>
#include <stdlib.h>
#ifndef D3D12_PROXY
#define ENTRY OpenAdapter10_2
#define ENTRY_NAME "OpenAdapter10_2"
#define NATIVE_NAME L"dx11um_virtio.dll"
#define X64_NAME L"dx11um_virtio_x64.dll"
#else
#define ENTRY OpenAdapter12
#define ENTRY_NAME "OpenAdapter12"
#define NATIVE_NAME L"dx12um_virtio.dll"
#define X64_NAME L"dx12um_virtio_x64.dll"
#endif
#if defined(_M_ARM64EC)
#define PAYLOAD X64_NAME
#elif defined(_M_ARM64)
#define PAYLOAD NATIVE_NAME
#else
#error Unsupported proxy target
#endif
// The two pinned UMD entry points both take a single pointer to the
// runtime's architecture-specific OPENADAPTER structure. The proxy
// forwards it unchanged, using the corresponding machine ABI.
using Entry = HRESULT (WINAPI *)(void*);
static INIT_ONCE once = INIT_ONCE_STATIC_INIT;
static Entry entry = nullptr;
static constexpr DWORD path_capacity = 32768;
struct Paths { wchar_t expected[path_capacity]; wchar_t actual[path_capacity]; };
static BOOL CALLBACK init(PINIT_ONCE, PVOID, PVOID*) {
    auto* p=static_cast<Paths*>(HeapAlloc(GetProcessHeap(),HEAP_ZERO_MEMORY,sizeof(Paths)));
    if(!p)return FALSE;
    HMODULE self=nullptr, mod=nullptr;
    BOOL ok=FALSE;
    do {
        if(!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS|GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,reinterpret_cast<LPCWSTR>(&once),&self))break;
        DWORD n=GetModuleFileNameW(self,p->expected,path_capacity);
        if(!n||n>=path_capacity)break;
        auto* slash=wcsrchr(p->expected,L'\\');if(!slash)break;
        slash[1]=0;if(wcscat_s(p->expected,path_capacity,PAYLOAD))break;
        HMODULE existing=GetModuleHandleW(PAYLOAD);
        if(existing){
            n=GetModuleFileNameW(existing,p->actual,path_capacity);
            if(!n||n>=path_capacity||_wcsicmp(p->expected,p->actual))break;
        }
        mod=LoadLibraryExW(p->expected,nullptr,LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR|LOAD_LIBRARY_SEARCH_SYSTEM32);
        if(!mod)break;
        n=GetModuleFileNameW(mod,p->actual,path_capacity);
        if(!n||n>=path_capacity||_wcsicmp(p->expected,p->actual))break;
        entry=reinterpret_cast<Entry>(GetProcAddress(mod,ENTRY_NAME));
        if(!entry)break;
        ok=TRUE;
    }while(false);
    if(!ok&&mod)FreeLibrary(mod);
    HeapFree(GetProcessHeap(),0,p);
    // Retain the UMD for the lifetime of its returned callback tables.
    return ok;
}
extern "C" HRESULT WINAPI ENTRY(void* args) {
    if(!args)return E_INVALIDARG;
    if(!InitOnceExecuteOnce(&once,init,nullptr,nullptr))return HRESULT_FROM_WIN32(ERROR_MOD_NOT_FOUND);
    return entry(args);
}
