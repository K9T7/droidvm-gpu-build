from pathlib import Path
import sys
p=Path(sys.argv[1])
s=p.read_text()
start=s.index("#if defined(__i386__)",s.index("static HMODULE load_icd("))
end=s.index("#endif",start)+len("#endif")
assert 'wcscpy(wow_name + stem, L"_x86.dll")' in s[start:end]
s=s[:start]+r'''#if defined(__i386__) || defined(__x86_64__)
    /* Bind to the already validated R15.3 architecture-specific Vulkan
     * loader and Turnip payloads, never a system-path replacement. */
#if defined(__i386__)
    if (!wcscmp(icd_name, L"droidvm_vulkan.dll"))
        icd_name = L"viogpu_gl_loader_x86.dll";
    else if (!wcscmp(icd_name, L"vulkan_freedreno.dll"))
        icd_name = L"viogpu_gl_vk_x86.dll";
    else return NULL;
#else
    if (!wcscmp(icd_name, L"droidvm_vulkan.dll"))
        icd_name = L"viogpu_gl_loader_x64.dll";
    else if (!wcscmp(icd_name, L"vulkan_freedreno.dll"))
        icd_name = L"viogpu_gl_vk_x64.dll";
    else return NULL;
#endif
#endif'''+s[end:]
p.write_text(s)
print("R16.1 explicit private Vulkan payload aliases; native path unchanged")
