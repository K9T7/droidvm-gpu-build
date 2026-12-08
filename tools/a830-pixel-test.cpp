// Standalone D3D11/D2D diagnostic. No driver or registry changes.
#include <windows.h>
#include <d3d11.h>
#include <d3dcompiler.h>
#include <dxgi.h>
#include <d2d1.h>
#include <cstdio>
#include <cstdint>
#include <cstdlib>
#include <cstring>
template<class T> struct Ptr {
 T* p=nullptr; ~Ptr(){if(p)p->Release();}
 T** out(){if(p){p->Release();p=nullptr;}return &p;}
 T* operator->()const{return p;}
 operator T*()const{return p;}
 Ptr()=default; Ptr(const Ptr&)=delete; Ptr& operator=(const Ptr&)=delete;
};
static constexpr UINT N=128;
struct Pixel { unsigned char b,g,r,a; };
static bool check(const char* name,HRESULT h){
 if(FAILED(h)){printf("%s HRESULT=0x%08lx\n",name,(unsigned long)h);return false;}return true;
}
static bool idle(ID3D11Device* d,ID3D11DeviceContext* c){
 Ptr<ID3D11Query> q; D3D11_QUERY_DESC desc={D3D11_QUERY_EVENT,0};
 if(!check("CreateQuery",d->CreateQuery(&desc,q.out())))return false;
 c->End(q);c->Flush();
 ULONGLONG end=GetTickCount64()+15000;
 HRESULT h; do{h=c->GetData(q,nullptr,0,D3D11_ASYNC_GETDATA_DONOTFLUSH);
 if(h==S_OK)return true; if(FAILED(h))return check("GetData",h);Sleep(2);
 }while(GetTickCount64()<end);
 puts("GPU_QUERY_TIMEOUT");return false;
}
static bool device(D3D_DRIVER_TYPE kind,Ptr<ID3D11Device>& d,Ptr<ID3D11DeviceContext>& c){
 D3D_FEATURE_LEVEL fl;
 HRESULT h=D3D11CreateDevice(nullptr,kind,nullptr,D3D11_CREATE_DEVICE_BGRA_SUPPORT,nullptr,0,D3D11_SDK_VERSION,d.out(),&fl,c.out());
 if(!check("D3D11CreateDevice",h))return false;
 Ptr<IDXGIDevice> dx; Ptr<IDXGIAdapter> a;
 if(SUCCEEDED(d->QueryInterface(__uuidof(IDXGIDevice),(void**)dx.out()))&&SUCCEEDED(dx->GetAdapter(a.out()))){
 DXGI_ADAPTER_DESC ad={}; if(SUCCEEDED(a->GetDesc(&ad)))printf("adapter=%ls vendor=%04x device=%04x feature=%x\n",ad.Description,ad.VendorId,ad.DeviceId,fl);
 }
 return true;
}
static HRESULT texture(ID3D11Device* d,UINT shared,ID3D11Texture2D** out){
 D3D11_TEXTURE2D_DESC t={};t.Width=N;t.Height=N;t.MipLevels=1;t.ArraySize=1;
 t.Format=DXGI_FORMAT_B8G8R8A8_UNORM;t.SampleDesc.Count=1;t.Usage=D3D11_USAGE_DEFAULT;
 t.BindFlags=D3D11_BIND_RENDER_TARGET|D3D11_BIND_SHADER_RESOURCE;t.MiscFlags=shared;
 return d->CreateTexture2D(&t,nullptr,out);
}
static bool readback(const char* name,ID3D11Device* d,ID3D11DeviceContext* c,ID3D11Texture2D* t,const Pixel* expected,const UINT (*xy)[2],UINT count){
 D3D11_TEXTURE2D_DESC desc;t->GetDesc(&desc);desc.Usage=D3D11_USAGE_STAGING;desc.BindFlags=0;desc.MiscFlags=0;desc.CPUAccessFlags=D3D11_CPU_ACCESS_READ;
 Ptr<ID3D11Texture2D> staging;if(!check("staging",d->CreateTexture2D(&desc,nullptr,staging.out())))return false;
 c->CopyResource(staging,t);if(!idle(d,c))return false;
 D3D11_MAPPED_SUBRESOURCE m={};if(!check("Map",c->Map(staging,0,D3D11_MAP_READ,0,&m)))return false;
 bool ok=true;uint64_t hash=14695981039346656037ULL;
 for(UINT y=0;y<N;++y)for(UINT x=0;x<N*4;++x){hash^=((const unsigned char*)m.pData)[y*m.RowPitch+x];hash*=1099511628211ULL;}
 for(UINT i=0;i<count;++i){Pixel p;memcpy(&p,(const char*)m.pData+xy[i][1]*m.RowPitch+4*xy[i][0],4);
 const Pixel e=expected[i];bool match=abs(int(p.b)-e.b)<=2&&abs(int(p.g)-e.g)<=2&&abs(int(p.r)-e.r)<=2&&abs(int(p.a)-e.a)<=2;
 printf("%s (%u,%u) BGRA=%u,%u,%u,%u expected=%u,%u,%u,%u %s\n",name,xy[i][0],xy[i][1],p.b,p.g,p.r,p.a,e.b,e.g,e.r,e.a,match?"OK":"MISMATCH");ok&=match;}
 c->Unmap(staging,0);printf("%s %s hash=%016llx\n",name,ok?"PASS":"FAIL",(unsigned long long)hash);return ok;
}
static bool shader(const char* src,const char* profile,ID3DBlob** out){
 Ptr<ID3DBlob> errors;HRESULT h=D3DCompile(src,strlen(src),nullptr,nullptr,nullptr,"main",profile,0,0,out,errors.out());
 if(FAILED(h)&&errors.p)printf("compiler: %s\n",(const char*)errors->GetBufferPointer());
 return check(profile,h);
}
static void run(D3D_DRIVER_TYPE kind,const char* tag){
 printf("\n=== %s ===\n",tag);
 Ptr<ID3D11Device>d;Ptr<ID3D11DeviceContext>c;if(!device(kind,d,c))return;
 Ptr<ID3D11Texture2D>t;Ptr<ID3D11RenderTargetView>rt;
 if(!check("private texture",texture(d,0,t.out()))||!check("RTV",d->CreateRenderTargetView(t,nullptr,rt.out())))return;
 const FLOAT green[]={0,1,0,1},black[]={0,0,0,1};
 const UINT coords[][2]={{16,16},{64,64},{112,112}};
 const Pixel greens[]={{0,255,0,255},{0,255,0,255},{0,255,0,255}};
 c->ClearRenderTargetView(rt,green);readback("CLEAR",d,c,t,greens,coords,3);
 const char* vs="float4 main(float2 p:POSITION):SV_Position{return float4(p,0,1);}";
 const char* ps="float4 main():SV_Target{return float4(1,0,0,1);}";
 Ptr<ID3DBlob>vbc,pbc;Ptr<ID3D11VertexShader>v;Ptr<ID3D11PixelShader>p;Ptr<ID3D11InputLayout>il;Ptr<ID3D11Buffer>vb;
 if(shader(vs,"vs_4_0",vbc.out())&&shader(ps,"ps_4_0",pbc.out())&&
 check("VS",d->CreateVertexShader(vbc->GetBufferPointer(),vbc->GetBufferSize(),nullptr,v.out()))&&
 check("PS",d->CreatePixelShader(pbc->GetBufferPointer(),pbc->GetBufferSize(),nullptr,p.out()))){
 D3D11_INPUT_ELEMENT_DESC elem={"POSITION",0,DXGI_FORMAT_R32G32_FLOAT,0,0,D3D11_INPUT_PER_VERTEX_DATA,0};
 D3D11_BUFFER_DESC bd={};bd.ByteWidth=6*sizeof(float);bd.Usage=D3D11_USAGE_DYNAMIC;bd.BindFlags=D3D11_BIND_VERTEX_BUFFER;bd.CPUAccessFlags=D3D11_CPU_ACCESS_WRITE;
 if(check("InputLayout",d->CreateInputLayout(&elem,1,vbc->GetBufferPointer(),vbc->GetBufferSize(),il.out()))&&check("vertex buffer",d->CreateBuffer(&bd,nullptr,vb.out()))){
 D3D11_MAPPED_SUBRESOURCE m={};if(check("vertex Map",c->Map(vb,0,D3D11_MAP_WRITE_DISCARD,0,&m))){
 const float verts[]={-1,1,3,1,-1,-3};memcpy(m.pData,verts,sizeof(verts));c->Unmap(vb,0);
 Ptr<ID3D11RasterizerState> rs;D3D11_RASTERIZER_DESC rd={};rd.FillMode=D3D11_FILL_SOLID;rd.CullMode=D3D11_CULL_NONE;rd.DepthClipEnable=TRUE;
 if(check("rasterizer",d->CreateRasterizerState(&rd,rs.out()))){
 c->ClearRenderTargetView(rt,black);ID3D11RenderTargetView* r=rt;c->OMSetRenderTargets(1,&r,nullptr);c->RSSetState(rs);
 D3D11_VIEWPORT vp={0,0,float(N),float(N),0,1};c->RSSetViewports(1,&vp);
 UINT stride=8,offset=0;ID3D11Buffer* b=vb;c->IASetVertexBuffers(0,1,&b,&stride,&offset);
 c->IASetInputLayout(il);c->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);c->VSSetShader(v,nullptr,0);c->PSSetShader(p,nullptr,0);c->Draw(3,0);
 c->OMSetRenderTargets(0,nullptr,nullptr);
 const Pixel reds[]={{0,0,255,255},{0,0,255,255},{0,0,255,255}};
 readback("D3D11_DRAW",d,c,t,reds,coords,3);
 }}}}
 c->ClearState();if(!idle(d,c))return;
 Ptr<IDXGISurface>surface;Ptr<ID2D1Factory>factory;Ptr<ID2D1RenderTarget>target;Ptr<ID2D1SolidColorBrush>red,blue;
 if(check("surface",t->QueryInterface(__uuidof(IDXGISurface),(void**)surface.out()))&&
 check("D2D factory",D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED,__uuidof(ID2D1Factory),nullptr,(void**)factory.out()))){
 auto props=D2D1::RenderTargetProperties(D2D1_RENDER_TARGET_TYPE_DEFAULT,D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM,D2D1_ALPHA_MODE_PREMULTIPLIED),96,96);
 if(check("D2D target",factory->CreateDxgiSurfaceRenderTarget(surface,&props,target.out()))&&
 check("red brush",target->CreateSolidColorBrush(D2D1::ColorF(1,0,0,1),red.out()))&&
 check("blue brush",target->CreateSolidColorBrush(D2D1::ColorF(0,0,1,0.5f),blue.out()))){
 target->BeginDraw();target->SetAntialiasMode(D2D1_ANTIALIAS_MODE_ALIASED);target->Clear(D2D1::ColorF(0,0,0,1));
 target->FillRectangle(D2D1::RectF(0,0,96,96),red);target->FillRectangle(D2D1::RectF(32,32,96,96),blue);
 if(check("D2D EndDraw",target->EndDraw())){
 const Pixel expect[]={{0,0,255,255},{128,0,128,255},{0,0,0,255}};
 readback("D2D_BLEND",d,c,t,expect,coords,3);
 }}}
 if(kind==D3D_DRIVER_TYPE_HARDWARE){
 Ptr<ID3D11Texture2D>shared,opened;Ptr<ID3D11RenderTargetView>srt;Ptr<IDXGIResource>resource;Ptr<ID3D11Device>d2;Ptr<ID3D11DeviceContext>c2;HANDLE h=nullptr;
 if(check("shared texture",texture(d,D3D11_RESOURCE_MISC_SHARED,shared.out()))&&check("shared RTV",d->CreateRenderTargetView(shared,nullptr,srt.out()))&&check("shared QI",shared->QueryInterface(__uuidof(IDXGIResource),(void**)resource.out()))&&check("GetSharedHandle",resource->GetSharedHandle(&h))){
 c->ClearRenderTargetView(srt,green);if(idle(d,c)&&device(kind,d2,c2)&&check("OpenSharedResource",d2->OpenSharedResource(h,__uuidof(ID3D11Texture2D),(void**)opened.out()))){
 readback("SHARED_OPEN",d2,c2,opened,greens,coords,3);
 const FLOAT blueclear[]={0,0,1,1};Ptr<ID3D11RenderTargetView>r2;
 if(check("opened RTV",d2->CreateRenderTargetView(opened,nullptr,r2.out()))){
 c2->ClearRenderTargetView(r2,blueclear);if(idle(d2,c2)){
 const Pixel blues[]={{255,0,0,255},{255,0,0,255},{255,0,0,255}};
 readback("SHARED_RETURN",d,c,shared,blues,coords,3);
 }}}}}
 printf("=== %s DONE ===\n",tag);
}
int main(){setvbuf(stdout,nullptr,_IONBF,0);puts("A830 GPU diagnostic 1.0 ARM64 - no changes to drivers");run(D3D_DRIVER_TYPE_HARDWARE,"HARDWARE");run(D3D_DRIVER_TYPE_WARP,"WARP");puts("TEST_COMPLETE");return 0;}
