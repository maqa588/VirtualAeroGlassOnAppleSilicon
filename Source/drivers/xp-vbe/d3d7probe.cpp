
#define WIN32_LEAN_AND_MEAN
#define DIRECTDRAW_VERSION 0x0700
#define DIRECT3D_VERSION 0x0700
#define INITGUID
#include <windows.h>
#include <ddraw.h>
#include <d3d.h>
#include <stdio.h>
#include <string.h>
typedef HRESULT (WINAPI *PFN_DDCreateEx)(GUID *,LPVOID*,REFIID,IUnknown*);
static HRESULT makeTex(IDirectDraw7 *dd, IDirectDrawSurface7 **tex, bool light)
{
    DDSURFACEDESC2 sd={};sd.dwSize=sizeof(sd);
    sd.dwFlags=DDSD_CAPS|DDSD_WIDTH|DDSD_HEIGHT|DDSD_PIXELFORMAT;
    sd.dwWidth=4;sd.dwHeight=4;sd.ddsCaps.dwCaps=DDSCAPS_TEXTURE|DDSCAPS_VIDEOMEMORY;
    sd.ddpfPixelFormat.dwSize=sizeof(DDPIXELFORMAT);sd.ddpfPixelFormat.dwFlags=DDPF_RGB|DDPF_ALPHAPIXELS;
    sd.ddpfPixelFormat.dwRGBBitCount=32;sd.ddpfPixelFormat.dwRBitMask=0xff0000;
    sd.ddpfPixelFormat.dwGBitMask=0xff00;sd.ddpfPixelFormat.dwBBitMask=0xff;
    sd.ddpfPixelFormat.dwRGBAlphaBitMask=0xff000000u;
    HRESULT hr=dd->CreateSurface(&sd,tex,NULL);
    DDSURFACEDESC2 lock={};lock.dwSize=sizeof(lock);
    if(SUCCEEDED(hr))hr=(*tex)->Lock(NULL,&lock,DDLOCK_WAIT,NULL);
    if(SUCCEEDED(hr)){
       for(int y=0;y<4;++y)for(int x=0;x<4;++x)
           ((DWORD*)((BYTE*)lock.lpSurface+y*lock.lPitch))[x]=light?(x<2?0xffff00ffu:0xff808080u):0xff4080c0u;
       hr=(*tex)->Unlock(NULL);
    }
    return hr;
}
static LRESULT CALLBACK wndproc(HWND h,UINT m,WPARAM w,LPARAM l){return DefWindowProc(h,m,w,l);}
int main(){
    HMODULE dll=LoadLibraryA("ddraw.dll");if(!dll)return 1;
    char path[MAX_PATH]={};GetModuleFileNameA(dll,path,MAX_PATH);printf("Loaded %s\n",path);
    PFN_DDCreateEx fn=(PFN_DDCreateEx)GetProcAddress(dll,"DirectDrawCreateEx");if(!fn)return 2;
    WNDCLASSA wc={};wc.lpfnWndProc=wndproc;wc.hInstance=GetModuleHandleA(NULL);wc.lpszClassName="VagDD7Tc";
    RegisterClassA(&wc);HWND wnd=CreateWindowA(wc.lpszClassName,"D3D7 UV test",WS_POPUP,0,0,320,240,NULL,NULL,wc.hInstance,NULL);
    IDirectDraw7 *dd=NULL;IDirectDrawSurface7 *rt=NULL,*t[2]={};IDirect3D7 *d3d=NULL;IDirect3DDevice7 *dev=NULL;
    HRESULT hr=fn(NULL,(void**)&dd,IID_IDirectDraw7,NULL);
    printf("DDCreate %08lx\n",hr);
    if(SUCCEEDED(hr))hr=dd->SetCooperativeLevel(wnd,DDSCL_NORMAL);
    if(SUCCEEDED(hr))hr=dd->QueryInterface(IID_IDirect3D7,(void**)&d3d);
    printf("D3D7 query %08lx\n",hr);
    DDSURFACEDESC2 sd={};sd.dwSize=sizeof(sd);sd.dwFlags=DDSD_CAPS|DDSD_WIDTH|DDSD_HEIGHT;
    sd.dwWidth=320;sd.dwHeight=240;sd.ddsCaps.dwCaps=DDSCAPS_OFFSCREENPLAIN|DDSCAPS_3DDEVICE|DDSCAPS_VIDEOMEMORY;
    if(SUCCEEDED(hr))hr=dd->CreateSurface(&sd,&rt,NULL);
    if(SUCCEEDED(hr))hr=d3d->CreateDevice(IID_IDirect3DTnLHalDevice,rt,&dev);
    printf("D3D7 TnL device %08lx\n",hr);
    if(FAILED(hr))return 3;
    D3DDEVICEDESC7 caps={};hr=dev->GetCaps(&caps);
    printf("D3D7 caps hr=%08lx FVF=%08lx ops=%08lx stages=%u textures=%u\n",hr,caps.dwFVFCaps,caps.dwTextureOpCaps,caps.wMaxTextureBlendStages,caps.wMaxSimultaneousTextures);
    D3DMATRIX ident={};ident._11=ident._22=ident._33=ident._44=1;
    if(SUCCEEDED(hr))hr=dev->SetTransform(D3DTRANSFORMSTATE_WORLD,&ident);
    if(SUCCEEDED(hr))hr=dev->SetTransform(D3DTRANSFORMSTATE_VIEW,&ident);
    if(SUCCEEDED(hr))hr=dev->SetTransform(D3DTRANSFORMSTATE_PROJECTION,&ident);
    D3DVIEWPORT7 vp={};vp.dwWidth=320;vp.dwHeight=240;vp.dvMaxZ=1;
    if(SUCCEEDED(hr))hr=dev->SetViewport(&vp);
    if(SUCCEEDED(hr))hr=makeTex(dd,&t[0],false);
    if(SUCCEEDED(hr))hr=makeTex(dd,&t[1],true);
    printf("D3D7 tex/create %08lx\n",hr);
    if(SUCCEEDED(hr))hr=dev->SetRenderState(D3DRENDERSTATE_ZENABLE,FALSE);
    if(SUCCEEDED(hr))hr=dev->SetRenderState(D3DRENDERSTATE_CULLMODE,D3DCULL_NONE);
    if(SUCCEEDED(hr))hr=dev->SetRenderState(D3DRENDERSTATE_LIGHTING,FALSE);
    if(SUCCEEDED(hr))hr=dev->SetTextureStageState(0,D3DTSS_COLOROP,D3DTOP_SELECTARG1);
    if(SUCCEEDED(hr))hr=dev->SetTextureStageState(0,D3DTSS_COLORARG1,D3DTA_TEXTURE);
    if(SUCCEEDED(hr))hr=dev->SetTextureStageState(0,D3DTSS_ALPHAOP,D3DTOP_DISABLE);
    if(SUCCEEDED(hr))hr=dev->SetTextureStageState(1,D3DTSS_COLOROP,D3DTOP_DISABLE);
    if(SUCCEEDED(hr))hr=dev->SetTextureStageState(0,D3DTSS_MINFILTER,D3DTFN_POINT);
    if(SUCCEEDED(hr))hr=dev->SetTextureStageState(0,D3DTSS_MAGFILTER,D3DTFG_POINT);
    struct V{float x,y,z,nx,ny,nz,u0,v0,u1,v1;};
    V q[4]={{-1,1,.5f,0,0,1,.25f,.25f,.75f,.25f},
            {1,1,.5f,0,0,1,.25f,.25f,.75f,.25f},
            {-1,-1,.5f,0,0,1,.25f,.25f,.75f,.25f},
            {1,-1,.5f,0,0,1,.25f,.25f,.75f,.25f}};
    bool all=SUCCEEDED(hr);
    DWORD fvf=D3DFVF_XYZ|D3DFVF_NORMAL|D3DFVF_TEX2;
    for(DWORD n=0;n<2&&SUCCEEDED(hr);++n){
        if(SUCCEEDED(hr))hr=dev->Clear(0,NULL,D3DCLEAR_TARGET,0xff000000u,1,0);
        if(SUCCEEDED(hr))hr=dev->BeginScene();
        if(SUCCEEDED(hr)){
            hr=dev->SetRenderState(D3DRENDERSTATE_ALPHABLENDENABLE,FALSE);
            if(SUCCEEDED(hr))hr=dev->SetTextureStageState(0,D3DTSS_TEXCOORDINDEX,0);
            if(SUCCEEDED(hr))hr=dev->SetTexture(0,t[0]);
            if(SUCCEEDED(hr))hr=dev->DrawPrimitive(D3DPT_TRIANGLESTRIP,fvf,q,4,0);
            HRESULT stateHr=dev->SetTextureStageState(0,D3DTSS_TEXCOORDINDEX,n);
            DWORD value=0xdeadbeef;HRESULT getHr=dev->GetTextureStageState(0,D3DTSS_TEXCOORDINDEX,&value);
            printf("D3D7 TCI=%lu SetHRESULT=%08lx GetHRESULT=%08lx value=%lu\n",n,stateHr,getHr,value);
            if(FAILED(stateHr))hr=stateHr;
            if(SUCCEEDED(hr))hr=dev->SetRenderState(D3DRENDERSTATE_ALPHABLENDENABLE,TRUE);
            if(SUCCEEDED(hr))hr=dev->SetRenderState(D3DRENDERSTATE_SRCBLEND,D3DBLEND_DESTCOLOR);
            if(SUCCEEDED(hr))hr=dev->SetRenderState(D3DRENDERSTATE_DESTBLEND,D3DBLEND_ZERO);
            if(SUCCEEDED(hr))hr=dev->SetTexture(0,t[1]);
            if(SUCCEEDED(hr))hr=dev->DrawPrimitive(D3DPT_TRIANGLESTRIP,fvf,q,4,0);
            HRESULT e=dev->EndScene();if(SUCCEEDED(hr))hr=e;
        }
        DDSURFACEDESC2 l={};l.dwSize=sizeof(l);int r=-1,g=-1,b=-1;
        if(SUCCEEDED(hr))hr=rt->Lock(NULL,&l,DDLOCK_READONLY|DDLOCK_WAIT,NULL);
        if(SUCCEEDED(hr)){
            BYTE *v=(BYTE*)l.lpSurface+120*l.lPitch+160*4;
            b=v[0];g=v[1];r=v[2];rt->Unlock(NULL);
        }
        int er=n?32:64,eg=n?64:0,eb=n?96:192;
        bool ok=SUCCEEDED(hr)&&r>=er-1&&r<=er+1&&g>=eg-1&&g<=eg+1&&b>=eb-1&&b<=eb+1;
        printf("D3D7 TCI %lu got=(%d,%d,%d) expected=(%d,%d,%d) hr=%08lx %s\n",n,r,g,b,er,eg,eb,hr,ok?"PASS":"FAIL");all=all&&ok;
    }
    dev->SetTexture(0,NULL);
    if(dev)dev->Release();for(int i=0;i<2;++i)if(t[i])t[i]->Release();
    if(rt)rt->Release();if(d3d)d3d->Release();if(dd)dd->Release();
    printf("D3D7 lightmap %s\n",all?"PASS":"FAIL");return all?0:4;
}
