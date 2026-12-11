#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <dxgi1_4.h>
#include <d3d9.h>
#include <d3d10_1.h>
#include <d3d11.h>
#include <d3d12.h>
#include <d3dcompiler.h>
#include <wrl/client.h>
#include <cstdio>
#include <cstring>
#include <stdexcept>
#include <string>
using Microsoft::WRL::ComPtr;
#if defined(_M_ARM64)
constexpr const char* arch="arm64";
#elif defined(_M_X64)
constexpr const char* arch="x64";
#elif defined(_M_IX86)
constexpr const char* arch="x86";
#else
#error unexpected architecture
#endif
struct Failure { HRESULT hr; const char* where; };
void ck(HRESULT h,const char* s){std::printf("%s hr=0x%08lx\n",s,(unsigned long)h);if(FAILED(h))throw Failure{h,s};}
void need(bool b,const char* s){if(!b)throw std::runtime_error(s);}
struct Unavailable { const char* where; HRESULT hr; };
void createCheck(HRESULT h,const char* s){if(h==DXGI_ERROR_UNSUPPORTED||h==E_NOINTERFACE||h==D3DERR_NOTAVAILABLE||h==HRESULT_FROM_WIN32(ERROR_MOD_NOT_FOUND)||h==HRESULT_FROM_WIN32(ERROR_PROC_NOT_FOUND))throw Unavailable{s,h};ck(h,s);}
template<class T> T sym(const wchar_t* dll,const char* name){
    HMODULE h=LoadLibraryExW(dll,nullptr,LOAD_LIBRARY_SEARCH_SYSTEM32);
    if(!h)throw Unavailable{name,HRESULT_FROM_WIN32(GetLastError())};
    auto p=GetProcAddress(h,name);
    if(!p)throw Unavailable{name,HRESULT_FROM_WIN32(GetLastError())};
    return reinterpret_cast<T>(p);
}
bool luidEqual(LUID a,LUID b){return a.LowPart==b.LowPart&&a.HighPart==b.HighPart;}
bool pixel(const unsigned char* p,unsigned char r,unsigned char g,unsigned char b,unsigned char a){return p[0]==r&&p[1]==g&&p[2]==b&&p[3]==a;}
void verifyPixels(const void* data,size_t pitch,unsigned char r,unsigned char g,unsigned char b,unsigned char a){
    need(data&&pitch>=64*4,"invalid readback mapping");
    const unsigned char* p=static_cast<const unsigned char*>(data);
    for(unsigned y=0;y<64;y++)for(unsigned x=0;x<64;x++){
        auto q=p+y*pitch+x*4;
        if(!pixel(q,r,g,b,a)){std::printf("PIXEL_FAIL x=%u y=%u bytes=%u,%u,%u,%u\n",x,y,q[0],q[1],q[2],q[3]);throw std::runtime_error("pixel mismatch");}
    }
    std::printf("PIXELS_PASS 4096/4096 bytes=%u,%u,%u,%u\n",r,g,b,a);
}
struct Adapter{ComPtr<IDXGIAdapter1> ptr; DXGI_ADAPTER_DESC1 desc{};};
Adapter selectAdapter(bool warp=false){
    ComPtr<IDXGIFactory4> f;ck(CreateDXGIFactory1(IID_PPV_ARGS(&f)),"CreateDXGIFactory1");
    Adapter out;
    if(warp){ck(f->EnumWarpAdapter(IID_PPV_ARGS(&out.ptr)),"EnumWarpAdapter");ck(out.ptr->GetDesc1(&out.desc),"GetDesc1");}
    else{
        unsigned matches=0;
        for(UINT i=0;;i++){ComPtr<IDXGIAdapter1> a;HRESULT h=f->EnumAdapters1(i,&a);if(h==DXGI_ERROR_NOT_FOUND)break;ck(h,"EnumAdapters1");DXGI_ADAPTER_DESC1 d{};ck(a->GetDesc1(&d),"GetDesc1");std::printf("ADAPTER index=%u vendor=%04x device=%04x flags=%x luid=%08lx:%08lx\n",i,d.VendorId,d.DeviceId,d.Flags,(unsigned long)d.AdapterLuid.HighPart,(unsigned long)d.AdapterLuid.LowPart);
        if(d.VendorId==0x1af4&&d.DeviceId==0x1050&&!(d.Flags&DXGI_ADAPTER_FLAG_SOFTWARE)){out.ptr=a;out.desc=d;matches++;}}
        need(matches==1,"expected exactly one hardware VirtIO 1af4:1050 adapter; no fallback");
    }
    std::printf("SELECTED vendor=%04x device=%04x flags=%x luid=%08lx:%08lx warp=%d\n",out.desc.VendorId,out.desc.DeviceId,out.desc.Flags,(unsigned long)out.desc.AdapterLuid.HighPart,(unsigned long)out.desc.AdapterLuid.LowPart,warp);
    return out;
}
template<class T> void verifyAdapter(T* dev,const Adapter& a){
    ComPtr<IDXGIDevice> d;ck(dev->QueryInterface(IID_PPV_ARGS(&d)),"Query IDXGIDevice");ComPtr<IDXGIAdapter> actual;ck(d->GetAdapter(&actual),"GetAdapter");DXGI_ADAPTER_DESC desc{};ck(actual->GetDesc(&desc),"GetDesc");
    need(luidEqual(desc.AdapterLuid,a.desc.AdapterLuid)&&desc.VendorId==a.desc.VendorId&&desc.DeviceId==a.desc.DeviceId,"device adapter identity mismatch");
    std::puts("ADAPTER_IDENTITY_PASS");
}
void d3d9(){
    auto fn=sym<decltype(&Direct3DCreate9)>(L"d3d9.dll","Direct3DCreate9");
    ComPtr<IDirect3D9> d;d.Attach(fn(D3D_SDK_VERSION));need(bool(d),"Direct3DCreate9 returned null");
    UINT chosen=0,count=0;for(UINT i=0;i<d->GetAdapterCount();i++){D3DADAPTER_IDENTIFIER9 id{};ck(d->GetAdapterIdentifier(i,0,&id),"GetAdapterIdentifier");std::printf("D3D9_ADAPTER index=%u vendor=%04lx device=%04lx name=%s\n",i,(unsigned long)id.VendorId,(unsigned long)id.DeviceId,id.Description);if(id.VendorId==0x1af4&&id.DeviceId==0x1050){chosen=i;count++;}}
    if(count!=1)throw Unavailable{"D3D9 HAL VirtIO adapter unavailable",D3DERR_NOTAVAILABLE};
    HWND w=CreateWindowExW(0,L"STATIC",L"DroidVM D3D9 probe",WS_OVERLAPPEDWINDOW,0,0,96,96,nullptr,nullptr,GetModuleHandleW(nullptr),nullptr);need(w!=nullptr,"window creation");
    struct Window{HWND h;~Window(){DestroyWindow(h);}} window{w};
    D3DPRESENT_PARAMETERS pp{};pp.Windowed=TRUE;pp.SwapEffect=D3DSWAPEFFECT_DISCARD;pp.hDeviceWindow=w;pp.BackBufferWidth=64;pp.BackBufferHeight=64;pp.BackBufferFormat=D3DFMT_UNKNOWN;pp.PresentationInterval=D3DPRESENT_INTERVAL_IMMEDIATE;
    ComPtr<IDirect3DDevice9> dev;createCheck(d->CreateDevice(chosen,D3DDEVTYPE_HAL,w,D3DCREATE_HARDWARE_VERTEXPROCESSING,&pp,&dev),"D3D9 CreateDevice HAL");
    D3DDEVICE_CREATION_PARAMETERS cp{};ck(dev->GetCreationParameters(&cp),"GetCreationParameters");need(cp.AdapterOrdinal==chosen&&cp.DeviceType==D3DDEVTYPE_HAL,"D3D9 adapter mismatch");std::puts("ADAPTER_IDENTITY_PASS");
    ComPtr<IDirect3DSurface9> rt,read;ck(dev->CreateRenderTarget(64,64,D3DFMT_A8R8G8B8,D3DMULTISAMPLE_NONE,0,FALSE,&rt,nullptr),"CreateRenderTarget");ck(dev->ColorFill(rt.Get(),nullptr,D3DCOLOR_ARGB(255,255,0,0)),"ColorFill");ck(dev->CreateOffscreenPlainSurface(64,64,D3DFMT_A8R8G8B8,D3DPOOL_SYSTEMMEM,&read,nullptr),"CreateOffscreenPlainSurface");ck(dev->GetRenderTargetData(rt.Get(),read.Get()),"GetRenderTargetData");D3DLOCKED_RECT lock{};ck(read->LockRect(&lock,nullptr,D3DLOCK_READONLY),"LockRect");try{verifyPixels(lock.pBits,lock.Pitch,0,0,255,255);}catch(...){read->UnlockRect();throw;}ck(read->UnlockRect(),"UnlockRect");
}
void d3d10(){
    auto a=selectAdapter();auto fn=sym<decltype(&D3D10CreateDevice1)>(L"d3d10_1.dll","D3D10CreateDevice1");ComPtr<ID3D10Device1> dev;
    HRESULT h=DXGI_ERROR_UNSUPPORTED;
    for(auto level:{D3D10_FEATURE_LEVEL_10_1,D3D10_FEATURE_LEVEL_10_0,D3D10_FEATURE_LEVEL_9_3}){h=fn(a.ptr.Get(),D3D10_DRIVER_TYPE_HARDWARE,nullptr,0,level,D3D10_1_SDK_VERSION,&dev);std::printf("D3D10_CREATE level=0x%x hr=0x%08lx\n",level,(unsigned long)h);if(SUCCEEDED(h))break;}
    createCheck(h,"D3D10CreateDevice1");verifyAdapter(dev.Get(),a);std::printf("D3D10_FEATURE_LEVEL=0x%x\n",dev->GetFeatureLevel());
    D3D10_TEXTURE2D_DESC desc{};desc.Width=desc.Height=64;desc.MipLevels=desc.ArraySize=1;desc.Format=DXGI_FORMAT_R8G8B8A8_UNORM;desc.SampleDesc.Count=1;desc.Usage=D3D10_USAGE_DEFAULT;desc.BindFlags=D3D10_BIND_RENDER_TARGET;
    ComPtr<ID3D10Texture2D> rt,read;ComPtr<ID3D10RenderTargetView> view;ck(dev->CreateTexture2D(&desc,nullptr,&rt),"CreateTexture2D");ck(dev->CreateRenderTargetView(rt.Get(),nullptr,&view),"CreateRenderTargetView");float red[]={1,0,0,1};dev->ClearRenderTargetView(view.Get(),red);
    desc.Usage=D3D10_USAGE_STAGING;desc.BindFlags=0;desc.CPUAccessFlags=D3D10_CPU_ACCESS_READ;ck(dev->CreateTexture2D(&desc,nullptr,&read),"Create staging");dev->CopyResource(read.Get(),rt.Get());D3D10_MAPPED_TEXTURE2D map{};ck(read->Map(0,D3D10_MAP_READ,0,&map),"Map readback");try{verifyPixels(map.pData,map.RowPitch,255,0,0,255);}catch(...){read->Unmap(0);throw;}read->Unmap(0);ck(dev->GetDeviceRemovedReason(),"GetDeviceRemovedReason");
}
ComPtr<ID3DBlob> compile(const char* code,const char* target){
    auto fn=sym<decltype(&D3DCompile)>(L"d3dcompiler_47.dll","D3DCompile");ComPtr<ID3DBlob> blob,err;auto h=fn(code,strlen(code),nullptr,nullptr,nullptr,"main",target,D3DCOMPILE_OPTIMIZATION_LEVEL3,0,&blob,&err);if(err)std::printf("HLSL %.*s\n",(int)err->GetBufferSize(),(const char*)err->GetBufferPointer());ck(h,target);return blob;
}
void d3d11(bool warp=false){
    auto a=selectAdapter(warp);auto fn=sym<decltype(&D3D11CreateDevice)>(L"d3d11.dll","D3D11CreateDevice");
    D3D_FEATURE_LEVEL levels[]={D3D_FEATURE_LEVEL_11_1,D3D_FEATURE_LEVEL_11_0,D3D_FEATURE_LEVEL_10_1,D3D_FEATURE_LEVEL_10_0};D3D_FEATURE_LEVEL fl{};
    ComPtr<ID3D11Device> dev;ComPtr<ID3D11DeviceContext> ctx;
    createCheck(fn(a.ptr.Get(),D3D_DRIVER_TYPE_UNKNOWN,nullptr,0,levels,4,D3D11_SDK_VERSION,&dev,&fl,&ctx),"D3D11CreateDevice");verifyAdapter(dev.Get(),a);std::printf("D3D11_FEATURE_LEVEL=0x%x\n",fl);
    D3D11_TEXTURE2D_DESC desc{};desc.Width=desc.Height=64;desc.MipLevels=desc.ArraySize=1;desc.Format=DXGI_FORMAT_R8G8B8A8_UNORM;desc.SampleDesc.Count=1;desc.Usage=D3D11_USAGE_DEFAULT;desc.BindFlags=D3D11_BIND_RENDER_TARGET;
    ComPtr<ID3D11Texture2D> rt,read;ComPtr<ID3D11RenderTargetView> view;ck(dev->CreateTexture2D(&desc,nullptr,&rt),"CreateTexture2D");ck(dev->CreateRenderTargetView(rt.Get(),nullptr,&view),"CreateRenderTargetView");
    desc.Usage=D3D11_USAGE_STAGING;desc.BindFlags=0;desc.CPUAccessFlags=D3D11_CPU_ACCESS_READ;ck(dev->CreateTexture2D(&desc,nullptr,&read),"Create staging");
    auto readback=[&](unsigned char r,unsigned char g,unsigned char b){ctx->CopyResource(read.Get(),rt.Get());D3D11_MAPPED_SUBRESOURCE m{};ck(ctx->Map(read.Get(),0,D3D11_MAP_READ,0,&m),"Map readback");try{verifyPixels(m.pData,m.RowPitch,r,g,b,255);}catch(...){ctx->Unmap(read.Get(),0);throw;}ctx->Unmap(read.Get(),0);ck(dev->GetDeviceRemovedReason(),"GetDeviceRemovedReason");};
    float red[]={1,0,0,1};ctx->ClearRenderTargetView(view.Get(),red);readback(255,0,0);std::puts("D3D11_CLEAR_PASS");
    auto vsb=compile("float4 main(uint id:SV_VertexID):SV_Position {float2 p=float2((id<<1)&2,id&2);return float4(p*float2(2,-2)+float2(-1,1),0,1);}","vs_4_0");
    auto psb=compile("float4 main():SV_Target {return float4(0,1,0,1);}","ps_4_0");
    ComPtr<ID3D11VertexShader> vs;ComPtr<ID3D11PixelShader> ps;ck(dev->CreateVertexShader(vsb->GetBufferPointer(),vsb->GetBufferSize(),nullptr,&vs),"CreateVertexShader");ck(dev->CreatePixelShader(psb->GetBufferPointer(),psb->GetBufferSize(),nullptr,&ps),"CreatePixelShader");
    D3D11_RASTERIZER_DESC raster{};raster.FillMode=D3D11_FILL_SOLID;raster.CullMode=D3D11_CULL_NONE;raster.DepthClipEnable=TRUE;ComPtr<ID3D11RasterizerState> rs;ck(dev->CreateRasterizerState(&raster,&rs),"CreateRasterizerState");ctx->RSSetState(rs.Get());
    D3D11_VIEWPORT vp{0,0,64,64,0,1};ctx->RSSetViewports(1,&vp);auto ptr=view.Get();ctx->OMSetRenderTargets(1,&ptr,nullptr);ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);ctx->VSSetShader(vs.Get(),nullptr,0);ctx->PSSetShader(ps.Get(),nullptr,0);ctx->Draw(3,0);ctx->OMSetRenderTargets(0,nullptr,nullptr);readback(0,255,0);std::puts("D3D11_DRAW_PASS");
}
D3D12_HEAP_PROPERTIES heap(D3D12_HEAP_TYPE t){D3D12_HEAP_PROPERTIES h{};h.Type=t;h.CreationNodeMask=h.VisibleNodeMask=1;return h;}
void d3d12(){
    auto a=selectAdapter();auto fn=sym<decltype(&D3D12CreateDevice)>(L"d3d12.dll","D3D12CreateDevice");
    for(auto fl:{D3D_FEATURE_LEVEL_11_0,D3D_FEATURE_LEVEL_11_1,D3D_FEATURE_LEVEL_12_0,D3D_FEATURE_LEVEL_12_1,D3D_FEATURE_LEVEL_12_2}){auto h=fn(a.ptr.Get(),fl,__uuidof(ID3D12Device),nullptr);std::printf("D3D12_CAP level=0x%x hr=0x%08lx supported=%d\n",fl,(unsigned long)h,SUCCEEDED(h));}
    ComPtr<ID3D12Device> dev;createCheck(fn(a.ptr.Get(),D3D_FEATURE_LEVEL_11_0,IID_PPV_ARGS(&dev)),"D3D12CreateDevice FL11_0");need(luidEqual(dev->GetAdapterLuid(),a.desc.AdapterLuid),"D3D12 adapter LUID mismatch");std::puts("ADAPTER_IDENTITY_PASS");
    D3D12_COMMAND_QUEUE_DESC qd{};qd.Type=D3D12_COMMAND_LIST_TYPE_DIRECT;ComPtr<ID3D12CommandQueue> queue;ck(dev->CreateCommandQueue(&qd,IID_PPV_ARGS(&queue)),"CreateCommandQueue");
    ComPtr<ID3D12CommandAllocator> alloc;ck(dev->CreateCommandAllocator(qd.Type,IID_PPV_ARGS(&alloc)),"CreateCommandAllocator");ComPtr<ID3D12GraphicsCommandList> list;ck(dev->CreateCommandList(0,qd.Type,alloc.Get(),nullptr,IID_PPV_ARGS(&list)),"CreateCommandList");
    D3D12_RESOURCE_DESC td{};td.Dimension=D3D12_RESOURCE_DIMENSION_TEXTURE2D;td.Width=td.Height=64;td.DepthOrArraySize=td.MipLevels=1;td.Format=DXGI_FORMAT_R8G8B8A8_UNORM;td.SampleDesc.Count=1;td.Layout=D3D12_TEXTURE_LAYOUT_UNKNOWN;td.Flags=D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
    auto def=heap(D3D12_HEAP_TYPE_DEFAULT);D3D12_CLEAR_VALUE cv{};cv.Format=td.Format;cv.Color[0]=cv.Color[3]=1;ComPtr<ID3D12Resource> rt;ck(dev->CreateCommittedResource(&def,D3D12_HEAP_FLAG_NONE,&td,D3D12_RESOURCE_STATE_RENDER_TARGET,&cv,IID_PPV_ARGS(&rt)),"Create render target");
    D3D12_DESCRIPTOR_HEAP_DESC hd{};hd.Type=D3D12_DESCRIPTOR_HEAP_TYPE_RTV;hd.NumDescriptors=1;ComPtr<ID3D12DescriptorHeap> dh;ck(dev->CreateDescriptorHeap(&hd,IID_PPV_ARGS(&dh)),"Create RTV heap");auto handle=dh->GetCPUDescriptorHandleForHeapStart();dev->CreateRenderTargetView(rt.Get(),nullptr,handle);
    D3D12_PLACED_SUBRESOURCE_FOOTPRINT fp{};UINT rows=0;UINT64 rowSize=0,total=0;dev->GetCopyableFootprints(&td,0,1,0,&fp,&rows,&rowSize,&total);need(rows==64&&rowSize==256&&total>=16384&&total<1048576,"unexpected copy footprint");
    D3D12_RESOURCE_DESC bd{};bd.Dimension=D3D12_RESOURCE_DIMENSION_BUFFER;bd.Width=total;bd.Height=1;bd.DepthOrArraySize=bd.MipLevels=1;bd.SampleDesc.Count=1;bd.Layout=D3D12_TEXTURE_LAYOUT_ROW_MAJOR;auto rh=heap(D3D12_HEAP_TYPE_READBACK);ComPtr<ID3D12Resource> read;ck(dev->CreateCommittedResource(&rh,D3D12_HEAP_FLAG_NONE,&bd,D3D12_RESOURCE_STATE_COPY_DEST,nullptr,IID_PPV_ARGS(&read)),"Create readback");
    list->ClearRenderTargetView(handle,cv.Color,0,nullptr);
    D3D12_RESOURCE_BARRIER bar{};bar.Type=D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;bar.Transition.pResource=rt.Get();bar.Transition.Subresource=D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;bar.Transition.StateBefore=D3D12_RESOURCE_STATE_RENDER_TARGET;bar.Transition.StateAfter=D3D12_RESOURCE_STATE_COPY_SOURCE;list->ResourceBarrier(1,&bar);
    D3D12_TEXTURE_COPY_LOCATION dst{},src{};dst.pResource=read.Get();dst.Type=D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;dst.PlacedFootprint=fp;src.pResource=rt.Get();src.Type=D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;list->CopyTextureRegion(&dst,0,0,0,&src,nullptr);ck(list->Close(),"Close command list");ID3D12CommandList* commands[]={list.Get()};queue->ExecuteCommandLists(1,commands);
    ComPtr<ID3D12Fence> fence;ck(dev->CreateFence(0,D3D12_FENCE_FLAG_NONE,IID_PPV_ARGS(&fence)),"CreateFence");ck(queue->Signal(fence.Get(),1),"Queue Signal");HANDLE e=CreateEventW(nullptr,FALSE,FALSE,nullptr);need(e!=nullptr,"CreateEvent");struct Event{HANDLE h;~Event(){CloseHandle(h);}} ev{e};ck(fence->SetEventOnCompletion(1,e),"SetEventOnCompletion");need(WaitForSingleObject(e,30000)==WAIT_OBJECT_0,"GPU fence timeout");ck(dev->GetDeviceRemovedReason(),"GetDeviceRemovedReason");need(fence->GetCompletedValue()==1,"fence incomplete/device removed");
    D3D12_RANGE range{0,(SIZE_T)total};void* data=nullptr;ck(read->Map(0,&range,&data),"Map readback");D3D12_RANGE written{0,0};try{verifyPixels(static_cast<unsigned char*>(data)+fp.Offset,fp.Footprint.RowPitch,255,0,0,255);}catch(...){read->Unmap(0,&written);throw;}read->Unmap(0,&written);std::puts("D3D12_CLEAR_COPY_FENCE_PASS");
}
int main(int argc,char** argv){
    setvbuf(stdout,nullptr,_IONBF,0);std::printf("ARCH=%s POINTER_BITS=%zu\n",arch,sizeof(void*)*8);
    if(argc!=2)return 64;std::string mode=argv[1];
    try{
        if(mode=="--selftest"){unsigned char p[]={255,0,0,255};need(pixel(p,255,0,0,255)&&!pixel(p,0,255,0,255),"pixel checker");std::puts("SELFTEST_PASS");return 0;}
        if(mode=="--warp-ci"){d3d11(true);std::puts("WARP_CONTROL_PASS");return 0;}
        if(mode=="d3d9")d3d9();else if(mode=="d3d10")d3d10();else if(mode=="d3d11")d3d11();else if(mode=="d3d12")d3d12();else return 64;
        std::printf("HARDWARE_PASS %s architecture=%s\n",mode.c_str(),arch);return 0;
    }catch(const Unavailable& e){std::printf("UNAVAILABLE %s hr=0x%08lx\n",e.where,(unsigned long)e.hr);return 2;}
    catch(const Failure& e){std::printf("FAIL %s hr=0x%08lx\n",e.where,(unsigned long)e.hr);return 1;}
    catch(const std::exception& e){std::printf("FAIL %s\n",e.what());return 1;}
}
