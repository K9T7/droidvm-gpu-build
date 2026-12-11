// SPDX-License-Identifier: MIT
// Isolated architecture-specific functional probes. No machine changes.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <psapi.h>
#define VK_NO_PROTOTYPES
#include <vulkan/vulkan.h>
#define CL_TARGET_OPENCL_VERSION 120
#include <CL/cl.h>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cwchar>
#include <vector>
#include <string>
#include <stdexcept>
#if defined(_M_X64)
static const char* arch="x64";
static const wchar_t* suffix=L"x64";
#elif defined(_M_IX86)
static const char* arch="x86";
static const wchar_t* suffix=L"x86";
#elif defined(_M_ARM64)
static const char* arch="arm64";
static const wchar_t* suffix=L"arm64";
#else
#error Expected ARM64, x64 or x86
#endif
static void check(bool v,const char* s) {
    if(!v) throw std::runtime_error(s);
}
static std::wstring file(const std::wstring& root,const std::wstring& name) {return root+L"\\"+name;}
static std::wstring dll(const wchar_t* stem) {return std::wstring(stem)+L"_"+suffix+L".dll";}
static HMODULE load(const std::wstring& root,const std::wstring& name) {
    auto path=file(root,name);
    HMODULE m=LoadLibraryExW(path.c_str(),nullptr,LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR|LOAD_LIBRARY_SEARCH_SYSTEM32);
    if(!m) {std::printf("LOAD_ERROR=%lu\n",GetLastError());throw std::runtime_error("LoadLibrary");}
    return m;
}
static void verifyModule(const std::wstring& root,const std::wstring& name) {
    HMODULE m=GetModuleHandleW(name.c_str());
    std::vector<wchar_t> p(32768);
    check(m && GetModuleFileNameW(m,p.data(),DWORD(p.size())),"missing module");
    std::vector<wchar_t> normalized(32768);
    check(GetFullPathNameW(p.data(),DWORD(normalized.size()),normalized.data(),nullptr) && !_wcsicmp(normalized.data(),file(root,name).c_str()),"unexpected module identity");
    std::printf("MODULE=%ls\n",p.data());
}
template<class T> static T sym(HMODULE m,const char* s) {
    auto p=GetProcAddress(m,s); if(!p) throw std::runtime_error(s);
    return reinterpret_cast<T>(p);
}
static void vkcheck(VkResult r,const char* s) {
    std::printf("VK %s=%d\n",s,int(r));check(r==VK_SUCCESS,s);
}
#define VKC(call) vkcheck((call),#call)
static HMODULE systemLoader(const wchar_t* name) {
    auto m=LoadLibraryExW(name,nullptr,LOAD_LIBRARY_SEARCH_SYSTEM32);
    if(!m){std::printf("SYSTEM_LOAD_ERROR=%lu\n",GetLastError());throw std::runtime_error("Windows public loader unavailable for this architecture");}
    std::vector<wchar_t> path(32768),expected(32768),mapped(32768),finalPath(32768);
    DWORD n=GetModuleFileNameW(m,path.data(),DWORD(path.size()));
    check(n && n<path.size(),"loader module path");
    UINT k=0;
    if(!wcscmp(suffix,L"x86")) {
        using WowDir2=UINT (WINAPI*)(LPWSTR,UINT,USHORT);
        auto f=reinterpret_cast<WowDir2>(GetProcAddress(GetModuleHandleW(L"kernel32.dll"),"GetSystemWow64Directory2W"));
        if(f) k=f(expected.data(),UINT(expected.size()),IMAGE_FILE_MACHINE_I386);
        if(!k) k=GetSystemWow64DirectoryW(expected.data(),UINT(expected.size()));
    } else k=GetSystemDirectoryW(expected.data(),UINT(expected.size()));
    check(k && k<expected.size(),"loader system directory");
    const auto wanted=file(expected.data(),name);
    std::printf("SYSTEM_LOADER_REPORTED=%ls\nSYSTEM_LOADER_EXPECTED=%ls\n",path.data(),wanted.c_str());
    // Compare the actual image mapping (NT path) against the opened system file.
    // GetModuleFileName may report a logical System32 path for a WOW64 image.
    n=K32GetMappedFileNameW(GetCurrentProcess(),reinterpret_cast<void*>(m),mapped.data(),DWORD(mapped.size()));
    check(n && n<mapped.size(),"mapped loader path");
    std::printf("SYSTEM_LOADER_MAPPED=%ls\n",mapped.data());
    HANDLE h=CreateFileW(wanted.c_str(),FILE_READ_ATTRIBUTES,FILE_SHARE_READ|FILE_SHARE_WRITE|FILE_SHARE_DELETE,nullptr,OPEN_EXISTING,FILE_ATTRIBUTE_NORMAL,nullptr);
    if(h==INVALID_HANDLE_VALUE){std::printf("EXPECTED_OPEN_ERROR=%lu\n",GetLastError());throw std::runtime_error("cannot open expected system loader");}
    n=GetFinalPathNameByHandleW(h,finalPath.data(),DWORD(finalPath.size()),FILE_NAME_NORMALIZED|VOLUME_NAME_NT);
    CloseHandle(h);
    check(n && n<finalPath.size(),"expected loader final path");
    std::printf("SYSTEM_LOADER_EXPECTED_NT=%ls\n",finalPath.data());
    check(!_wcsicmp(mapped.data(),finalPath.data()),"mapped image is not the expected Windows system loader");
    auto image=reinterpret_cast<const unsigned char*>(m);
    auto dos=reinterpret_cast<const IMAGE_DOS_HEADER*>(image);
    check(dos->e_magic==IMAGE_DOS_SIGNATURE && dos->e_lfanew>0,"loader DOS header");
    auto pe=reinterpret_cast<const IMAGE_NT_HEADERS*>(image+dos->e_lfanew);
    check(pe->Signature==IMAGE_NT_SIGNATURE,"loader PE signature");
    std::printf("SYSTEM_LOADER_MACHINE=0x%x\nSYSTEM_LOADER_IDENTITY_PASS\n",pe->FileHeader.Machine);
    if(!wcscmp(suffix,L"x86")) check(pe->FileHeader.Machine==IMAGE_FILE_MACHINE_I386,"loader not I386");
    return m;
}
static void vulkan(const std::wstring& root) {
    auto m=systemLoader(L"vulkan-1.dll");
    auto g=sym<PFN_vkGetInstanceProcAddr>(m,"vkGetInstanceProcAddr");
    auto ci=reinterpret_cast<PFN_vkCreateInstance>(g(nullptr,"vkCreateInstance"));check(ci!=nullptr,"vkCreateInstance");
    VkApplicationInfo app{VK_STRUCTURE_TYPE_APPLICATION_INFO};app.pApplicationName="R14 isolated";app.apiVersion=VK_API_VERSION_1_1;
    VkInstanceCreateInfo ii{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};ii.pApplicationInfo=&app;
    VkInstance inst{};VKC(ci(&ii,nullptr,&inst));
#define I(name) auto name=reinterpret_cast<PFN_##name>(g(inst,#name));check(name!=nullptr,#name)
    I(vkEnumeratePhysicalDevices);I(vkGetPhysicalDeviceProperties);I(vkGetPhysicalDeviceQueueFamilyProperties);
    I(vkGetPhysicalDeviceMemoryProperties);I(vkCreateDevice);I(vkGetDeviceProcAddr);I(vkDestroyInstance);
    uint32_t count=0;VKC(vkEnumeratePhysicalDevices(inst,&count,nullptr));check(count>0 && count<128,"GPU count");
    std::vector<VkPhysicalDevice> gpu(count);VKC(vkEnumeratePhysicalDevices(inst,&count,gpu.data()));
    VkPhysicalDevice pd{};
    for(auto p:gpu) {VkPhysicalDeviceProperties props{};vkGetPhysicalDeviceProperties(p,&props);
        std::printf("GPU=%s vendor=0x%x api=%u.%u.%u\n",props.deviceName,props.vendorID,VK_API_VERSION_MAJOR(props.apiVersion),VK_API_VERSION_MINOR(props.apiVersion),VK_API_VERSION_PATCH(props.apiVersion));
        if(props.vendorID==0x5143 && std::strstr(props.deviceName,"830")) pd=p;}
    check(pd!=nullptr,"Adreno 830 not found");
    verifyModule(root,dll(L"viogpu_gl_vk"));
    uint32_t nq=0;vkGetPhysicalDeviceQueueFamilyProperties(pd,&nq,nullptr);check(nq>0 && nq<256,"queue count");
    std::vector<VkQueueFamilyProperties> qprops(nq);vkGetPhysicalDeviceQueueFamilyProperties(pd,&nq,qprops.data());
    uint32_t family=UINT32_MAX;for(uint32_t i=0;i<nq;i++)if(qprops[i].queueCount&&(qprops[i].queueFlags&VK_QUEUE_COMPUTE_BIT)){family=i;break;}
    check(family!=UINT32_MAX,"compute queue");
    float priority=1;VkDeviceQueueCreateInfo qi{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};qi.queueFamilyIndex=family;qi.queueCount=1;qi.pQueuePriorities=&priority;
    VkDeviceCreateInfo di{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};di.queueCreateInfoCount=1;di.pQueueCreateInfos=&qi;
    VkDevice dev{};VKC(vkCreateDevice(pd,&di,nullptr,&dev));
#define D(name) auto name=reinterpret_cast<PFN_##name>(vkGetDeviceProcAddr(dev,#name));check(name!=nullptr,#name)
    D(vkGetDeviceQueue);D(vkCreateBuffer);D(vkGetBufferMemoryRequirements);D(vkAllocateMemory);D(vkBindBufferMemory);
    D(vkMapMemory);D(vkUnmapMemory);D(vkCreateCommandPool);D(vkAllocateCommandBuffers);D(vkBeginCommandBuffer);
    D(vkCmdFillBuffer);D(vkCmdPipelineBarrier);D(vkEndCommandBuffer);D(vkCreateFence);D(vkQueueSubmit);D(vkWaitForFences);
    D(vkDestroyFence);D(vkDestroyCommandPool);D(vkDestroyBuffer);D(vkFreeMemory);D(vkDestroyDevice);
    VkQueue q{};vkGetDeviceQueue(dev,family,0,&q);
    VkBufferCreateInfo bi{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};bi.size=1024;bi.usage=VK_BUFFER_USAGE_TRANSFER_DST_BIT;bi.sharingMode=VK_SHARING_MODE_EXCLUSIVE;
    VkBuffer buf{};VKC(vkCreateBuffer(dev,&bi,nullptr,&buf));
    VkMemoryRequirements req{};vkGetBufferMemoryRequirements(dev,buf,&req);
    VkPhysicalDeviceMemoryProperties mp{};vkGetPhysicalDeviceMemoryProperties(pd,&mp);
    uint32_t mt=UINT32_MAX;for(uint32_t i=0;i<mp.memoryTypeCount;i++)if((req.memoryTypeBits&(1u<<i))&&(mp.memoryTypes[i].propertyFlags&(VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT|VK_MEMORY_PROPERTY_HOST_COHERENT_BIT))==(VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT|VK_MEMORY_PROPERTY_HOST_COHERENT_BIT)){mt=i;break;}
    check(mt!=UINT32_MAX,"coherent host-visible buffer memory");
    VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};ai.allocationSize=req.size;ai.memoryTypeIndex=mt;
    VkDeviceMemory mem{};VKC(vkAllocateMemory(dev,&ai,nullptr,&mem));VKC(vkBindBufferMemory(dev,buf,mem,0));
    void* map{};VKC(vkMapMemory(dev,mem,0,1024,0,&map));std::memset(map,0,1024);vkUnmapMemory(dev,mem);
    VkCommandPoolCreateInfo pi{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};pi.queueFamilyIndex=family;
    VkCommandPool pool{};VKC(vkCreateCommandPool(dev,&pi,nullptr,&pool));
    VkCommandBufferAllocateInfo ca{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};ca.commandPool=pool;ca.level=VK_COMMAND_BUFFER_LEVEL_PRIMARY;ca.commandBufferCount=1;
    VkCommandBuffer cmd{};VKC(vkAllocateCommandBuffers(dev,&ca,&cmd));
    VkCommandBufferBeginInfo cb{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};cb.flags=VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    VKC(vkBeginCommandBuffer(cmd,&cb));vkCmdFillBuffer(cmd,buf,0,1024,0x830abcd1);
    VkMemoryBarrier mb{VK_STRUCTURE_TYPE_MEMORY_BARRIER};mb.srcAccessMask=VK_ACCESS_TRANSFER_WRITE_BIT;mb.dstAccessMask=VK_ACCESS_HOST_READ_BIT;
    vkCmdPipelineBarrier(cmd,VK_PIPELINE_STAGE_TRANSFER_BIT,VK_PIPELINE_STAGE_HOST_BIT,0,1,&mb,0,nullptr,0,nullptr);
    VKC(vkEndCommandBuffer(cmd));
    VkFenceCreateInfo fi{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};VkFence fence{};VKC(vkCreateFence(dev,&fi,nullptr,&fence));
    VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO};si.commandBufferCount=1;si.pCommandBuffers=&cmd;
    VKC(vkQueueSubmit(q,1,&si,fence));VKC(vkWaitForFences(dev,1,&fence,VK_TRUE,30000000000ULL));
    VKC(vkMapMemory(dev,mem,0,1024,0,&map));
    auto data=static_cast<uint32_t*>(map);for(int i=0;i<256;i++)check(data[i]==0x830abcd1,"Vulkan readback mismatch");
    vkUnmapMemory(dev,mem);vkDestroyFence(dev,fence,nullptr);vkDestroyCommandPool(dev,pool,nullptr);vkDestroyBuffer(dev,buf,nullptr);vkFreeMemory(dev,mem,nullptr);vkDestroyDevice(dev,nullptr);vkDestroyInstance(inst,nullptr);
    std::printf("VULKAN_QUEUE_FILL_PASS 256/256 architecture=%s\n",arch);
}
static void clcheck(cl_int r,const char* s) {std::printf("CL %s=%d\n",s,int(r));check(r==CL_SUCCESS,s);}
#define CLC(call) clcheck((call),#call)
static void opencl(const std::wstring& root) {
    auto m=systemLoader(L"OpenCL.dll");
#define C(name) auto name=sym<decltype(&::name)>(m,#name)
    C(clGetPlatformIDs);C(clGetDeviceIDs);C(clGetDeviceInfo);C(clCreateContext);C(clCreateCommandQueue);C(clCreateBuffer);
    C(clCreateProgramWithSource);C(clBuildProgram);C(clGetProgramBuildInfo);C(clCreateKernel);C(clSetKernelArg);
    C(clEnqueueNDRangeKernel);C(clEnqueueReadBuffer);C(clFinish);C(clReleaseKernel);C(clReleaseProgram);C(clReleaseMemObject);C(clReleaseCommandQueue);C(clReleaseContext);
    cl_uint n=0;CLC(clGetPlatformIDs(0,nullptr,&n));check(n>0&&n<64,"CL platform count");
    std::vector<cl_platform_id> platforms(n);CLC(clGetPlatformIDs(n,platforms.data(),nullptr));
    cl_device_id chosen{};
    for(auto p:platforms){cl_uint nd=0;if(clGetDeviceIDs(p,CL_DEVICE_TYPE_GPU,0,nullptr,&nd)!=CL_SUCCESS||!nd||nd>64)continue;
        std::vector<cl_device_id> devices(nd);CLC(clGetDeviceIDs(p,CL_DEVICE_TYPE_GPU,nd,devices.data(),nullptr));
        for(auto d:devices){char name[256]={},vendor[256]={};CLC(clGetDeviceInfo(d,CL_DEVICE_NAME,sizeof(name),name,nullptr));CLC(clGetDeviceInfo(d,CL_DEVICE_VENDOR,sizeof(vendor),vendor,nullptr));
            std::printf("GPU=%s VENDOR=%s\n",name,vendor);if(std::strstr(name,"Adreno")&&std::strstr(name,"830")&&std::strstr(vendor,"Qualcomm"))chosen=d;}}
    check(chosen!=nullptr,"OpenCL Adreno 830 GPU missing");
    verifyModule(root,dll(L"viogpucl"));verifyModule(root,dll(L"viogpucl_vk"));verifyModule(root,dll(L"viogpu_gl_vk"));
    cl_int err=0;auto ctx=clCreateContext(nullptr,1,&chosen,nullptr,nullptr,&err);CLC(err);check(ctx!=nullptr,"CL context");
    auto queue=clCreateCommandQueue(ctx,chosen,0,&err);CLC(err);check(queue!=nullptr,"CL queue");
    cl_uint data[256];for(unsigned i=0;i<256;i++)data[i]=i*3;
    auto buf=clCreateBuffer(ctx,CL_MEM_READ_WRITE|CL_MEM_COPY_HOST_PTR,sizeof(data),data,&err);CLC(err);check(buf!=nullptr,"CL buffer");
    const char* code="__kernel void add(__global uint* p) { p[get_global_id(0)] += 7; }";
    auto prog=clCreateProgramWithSource(ctx,1,&code,nullptr,&err);CLC(err);check(prog!=nullptr,"CL program");
    err=clBuildProgram(prog,1,&chosen,nullptr,nullptr,nullptr);
    if(err){size_t len=0;clGetProgramBuildInfo(prog,chosen,CL_PROGRAM_BUILD_LOG,0,nullptr,&len);if(len&&len<1024*1024){std::vector<char> log(len+1);clGetProgramBuildInfo(prog,chosen,CL_PROGRAM_BUILD_LOG,len,log.data(),nullptr);std::printf("BUILD_LOG=%s\n",log.data());}}
    CLC(err);auto kernel=clCreateKernel(prog,"add",&err);CLC(err);check(kernel!=nullptr,"CL kernel");
    CLC(clSetKernelArg(kernel,0,sizeof(buf),&buf));size_t global=256;CLC(clEnqueueNDRangeKernel(queue,kernel,1,nullptr,&global,nullptr,0,nullptr,nullptr));
    CLC(clFinish(queue));CLC(clEnqueueReadBuffer(queue,buf,CL_TRUE,0,sizeof(data),data,0,nullptr,nullptr));
    for(unsigned i=0;i<256;i++)check(data[i]==i*3+7,"CL readback mismatch");
    CLC(clReleaseKernel(kernel));CLC(clReleaseProgram(prog));CLC(clReleaseMemObject(buf));CLC(clReleaseCommandQueue(queue));CLC(clReleaseContext(ctx));
    std::printf("OPENCL_GPU_COMPUTE_PASS 256/256 architecture=%s\n",arch);
}
int wmain(int argc,wchar_t** argv) {
    setvbuf(stdout,nullptr,_IONBF,0);setvbuf(stderr,nullptr,_IONBF,0);
    SetErrorMode(SEM_FAILCRITICALERRORS|SEM_NOGPFAULTERRORBOX);
    USHORT proc=0,native=0;check(IsWow64Process2(GetCurrentProcess(),&proc,&native)!=FALSE,"IsWow64Process2");
    std::printf("ARCH=%s POINTER_BITS=%zu PROCESS_MACHINE=0x%x NATIVE_MACHINE=0x%x\n",arch,sizeof(void*)*8,proc,native);
    if(argc==2&&!wcscmp(argv[1],L"--selftest"))return 0;
    if(argc==2&&!wcscmp(argv[1],L"--loader-selftest")){try{systemLoader(L"kernel32.dll");return 0;}catch(const std::exception& e){std::printf("FAIL %s\n",e.what());return 1;}}
    try {
        check(argc==3,"usage: --vulkan|--opencl <absolute payload path>");
        check(native==IMAGE_FILE_MACHINE_ARM64,"expected Windows ARM64 guest");
        // Windows ARM64 can report UNKNOWN for x64 processes, which use the
        // 64-bit system view. The build PE machine is checked independently.
        // Validate the running executable's PE header, not only WOW64 state.
        auto image=reinterpret_cast<const unsigned char*>(GetModuleHandleW(nullptr));
        auto dos=reinterpret_cast<const IMAGE_DOS_HEADER*>(image);
        check(dos && dos->e_magic==IMAGE_DOS_SIGNATURE && dos->e_lfanew>0,"process PE DOS");
        auto pe=reinterpret_cast<const IMAGE_NT_HEADERS*>(image+dos->e_lfanew);
        const USHORT expected=!wcscmp(suffix,L"x64")?IMAGE_FILE_MACHINE_AMD64:(!wcscmp(suffix,L"x86")?IMAGE_FILE_MACHINE_I386:IMAGE_FILE_MACHINE_ARM64);
        check(pe->Signature==IMAGE_NT_SIGNATURE && pe->FileHeader.Machine==expected,"process PE machine");
        check(proc==expected || ((expected==IMAGE_FILE_MACHINE_AMD64 || expected==IMAGE_FILE_MACHINE_ARM64) && proc==IMAGE_FILE_MACHINE_UNKNOWN),"wrong emulated architecture");
        std::printf("IMAGE_MACHINE=0x%x ARCH_CHECK_PASS\n",pe->FileHeader.Machine);
        std::vector<wchar_t> path(32768);check(GetFullPathNameW(argv[2],DWORD(path.size()),path.data(),nullptr)!=0,"payload path");
        if(!wcscmp(argv[1],L"--vulkan"))vulkan(path.data());else if(!wcscmp(argv[1],L"--opencl"))opencl(path.data());else check(false,"unknown test");
        return 0;
    } catch(const std::exception& e){std::printf("FAIL %s\n",e.what());return 1;}
}
