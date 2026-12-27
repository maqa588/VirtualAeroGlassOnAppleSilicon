// SPDX-License-Identifier: MIT
// Local application-directory d3d9.dll for Windows XP SP3 x86.
// Translates D3D9 fixed-function & SM1/2/3 shaders via extracted WDDM-free
// Triton core (triton9/) and submits Neptune v2 D3D11 commands via xpnpt.sys.

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <initguid.h>
#include <d3d9.h>
#include <d3d9types.h>
#include <d3d9caps.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>

#include "triton9/tritonDDI9.h"
#include "triton9/tritonDxbc.h"
#include "xpnpt_d3d11.h"

static void set_identity(D3DMATRIX *m)
{
    memset(m, 0, sizeof(*m));
    m->m[0][0] = m->m[1][1] = m->m[2][2] = m->m[3][3] = 1.0f;
}

static ULONG decl_type_to_dxgi(BYTE t)
{
    switch (t) {
    case D3DDECLTYPE_FLOAT1:    return NPT11_DXGI_R32_FLOAT;
    case D3DDECLTYPE_FLOAT2:    return NPT11_DXGI_R32G32_FLOAT;
    case D3DDECLTYPE_FLOAT3:    return NPT11_DXGI_R32G32B32_FLOAT;
    case D3DDECLTYPE_FLOAT4:    return NPT11_DXGI_R32G32B32A32_FLOAT;
    case D3DDECLTYPE_D3DCOLOR:  return NPT11_DXGI_B8G8R8A8_UNORM;
    default:                    return NPT11_DXGI_R32G32B32A32_FLOAT;
    }
}

static UINT ff_input_reg(const D3DVERTEXELEMENT9 *e)
{
    switch (e->Usage) {
    case D3DDECLUSAGE_POSITION:
    case D3DDECLUSAGE_POSITIONT: return 0u;
    case D3DDECLUSAGE_NORMAL:    return 1u;
    case D3DDECLUSAGE_COLOR:     return (e->UsageIndex == 0) ? 2u : 3u;
    case D3DDECLUSAGE_TEXCOORD:  return 4u + (e->UsageIndex & 7u);
    default:                     return 0xFFFFFFFFu;
    }
}

static ULONG map_d3d9_blend(DWORD b)
{
    switch (b) {
    case D3DBLEND_ZERO:         return 1;
    case D3DBLEND_ONE:          return 2;
    case D3DBLEND_SRCCOLOR:     return 3;
    case D3DBLEND_INVSRCCOLOR:  return 4;
    case D3DBLEND_SRCALPHA:     return 5;
    case D3DBLEND_INVSRCALPHA:  return 6;
    case D3DBLEND_DESTALPHA:    return 7;
    case D3DBLEND_INVDESTALPHA: return 8;
    case D3DBLEND_DESTCOLOR:    return 9;
    case D3DBLEND_INVDESTCOLOR: return 10;
    case D3DBLEND_SRCALPHASAT:  return 11;
    default:                    return 2;
    }
}

static ULONG prim_vert_count(D3DPRIMITIVETYPE pt, UINT prims)
{
    switch (pt) {
    case D3DPT_POINTLIST:     return prims;
    case D3DPT_LINELIST:      return prims * 2;
    case D3DPT_LINESTRIP:     return prims + 1;
    case D3DPT_TRIANGLELIST:  return prims * 3;
    case D3DPT_TRIANGLESTRIP: return prims + 2;
    case D3DPT_TRIANGLEFAN:   return prims + 2;
    default:                  return 0;
    }
}

static ULONG map_topology(D3DPRIMITIVETYPE pt)
{
    switch (pt) {
    case D3DPT_POINTLIST:     return 1;
    case D3DPT_LINELIST:      return 2;
    case D3DPT_LINESTRIP:     return 3;
    case D3DPT_TRIANGLELIST:  return 4;
    case D3DPT_TRIANGLESTRIP: return 5;
    default:                  return 4;
    }
}

class XpD3D9Device;

/* ---- IDirect3DVertexDeclaration9 ---- */
class XpVDecl : public IDirect3DVertexDeclaration9 {
public:
    LONG refs;
    XpD3D9Device *dev;
    D3DVERTEXELEMENT9 elems[32];
    UINT count;
    BOOL hasPosT;
    UINT64 hash;

    XpVDecl(XpD3D9Device *d, const D3DVERTEXELEMENT9 *pElems);
    STDMETHOD(QueryInterface)(REFIID riid, void **ppv) {
        if (!ppv) return E_POINTER;
        if (riid == IID_IUnknown || riid == IID_IDirect3DVertexDeclaration9) {
            *ppv = this; AddRef(); return S_OK;
        }
        *ppv = NULL; return E_NOINTERFACE;
    }
    STDMETHOD_(ULONG, AddRef)() { return (ULONG)InterlockedIncrement(&refs); }
    STDMETHOD_(ULONG, Release)() {
        LONG r = InterlockedDecrement(&refs);
        if (!r) delete this;
        return (ULONG)r;
    }
    STDMETHOD(GetDevice)(IDirect3DDevice9 **ppDev);
    STDMETHOD(GetDeclaration)(D3DVERTEXELEMENT9 *pElem, UINT *pNum) {
        if (pNum) *pNum = count;
        if (pElem) memcpy(pElem, elems, count * sizeof(D3DVERTEXELEMENT9));
        return D3D_OK;
    }
};

/* ---- IDirect3DVertexShader9 ---- */
struct VsCacheEntry {
    TR9_VS_KEY key;
    ULONGLONG id;
    UINT64 sigHash;
    void *dxbc;
    SIZE_T cbDxbc;
};

class XpVS : public IDirect3DVertexShader9 {
public:
    LONG refs;
    XpD3D9Device *dev;
    TRITON_SHADER9 sh;
    VsCacheEntry cache[8];
    UINT nCache;

    XpVS(XpD3D9Device *d, const DWORD *pFn);
    ~XpVS();
    STDMETHOD(QueryInterface)(REFIID riid, void **ppv) {
        if (!ppv) return E_POINTER;
        if (riid == IID_IUnknown || riid == IID_IDirect3DVertexShader9) {
            *ppv = this; AddRef(); return S_OK;
        }
        *ppv = NULL; return E_NOINTERFACE;
    }
    STDMETHOD_(ULONG, AddRef)() { return (ULONG)InterlockedIncrement(&refs); }
    STDMETHOD_(ULONG, Release)() {
        LONG r = InterlockedDecrement(&refs);
        if (!r) delete this;
        return (ULONG)r;
    }
    STDMETHOD(GetDevice)(IDirect3DDevice9 **ppDev);
    STDMETHOD(GetFunction)(void *pData, UINT *pSize) {
        UINT sz = sh.cTokens * 4;
        if (pSize) *pSize = sz;
        if (pData && sh.pTokens) memcpy(pData, sh.pTokens, sz);
        return D3D_OK;
    }
};

/* ---- IDirect3DPixelShader9 ---- */
struct PsCacheEntry {
    TR9_PS_KEY key;
    ULONGLONG id;
};

class XpPS : public IDirect3DPixelShader9 {
public:
    LONG refs;
    XpD3D9Device *dev;
    TRITON_SHADER9 sh;
    PsCacheEntry cache[8];
    UINT nCache;

    XpPS(XpD3D9Device *d, const DWORD *pFn);
    ~XpPS();
    STDMETHOD(QueryInterface)(REFIID riid, void **ppv) {
        if (!ppv) return E_POINTER;
        if (riid == IID_IUnknown || riid == IID_IDirect3DPixelShader9) {
            *ppv = this; AddRef(); return S_OK;
        }
        *ppv = NULL; return E_NOINTERFACE;
    }
    STDMETHOD_(ULONG, AddRef)() { return (ULONG)InterlockedIncrement(&refs); }
    STDMETHOD_(ULONG, Release)() {
        LONG r = InterlockedDecrement(&refs);
        if (!r) delete this;
        return (ULONG)r;
    }
    STDMETHOD(GetDevice)(IDirect3DDevice9 **ppDev);
    STDMETHOD(GetFunction)(void *pData, UINT *pSize) {
        UINT sz = sh.cTokens * 4;
        if (pSize) *pSize = sz;
        if (pData && sh.pTokens) memcpy(pData, sh.pTokens, sz);
        return D3D_OK;
    }
};

/* ---- IDirect3DVertexBuffer9 ---- */
class XpVB : public IDirect3DVertexBuffer9 {
public:
    LONG refs;
    XpD3D9Device *dev;
    UINT length;
    DWORD usage, fvf;
    D3DPOOL pool;
    BYTE *shadow;
    ULONGLONG id;
    BOOL dirty;

    XpVB(XpD3D9Device *d, UINT len, DWORD u, DWORD f, D3DPOOL p);
    ~XpVB();
    STDMETHOD(QueryInterface)(REFIID riid, void **ppv) {
        if (!ppv) return E_POINTER;
        if (riid == IID_IUnknown || riid == IID_IDirect3DResource9 || riid == IID_IDirect3DVertexBuffer9) {
            *ppv = this; AddRef(); return S_OK;
        }
        *ppv = NULL; return E_NOINTERFACE;
    }
    STDMETHOD_(ULONG, AddRef)() { return (ULONG)InterlockedIncrement(&refs); }
    STDMETHOD_(ULONG, Release)() {
        LONG r = InterlockedDecrement(&refs);
        if (!r) delete this;
        return (ULONG)r;
    }
    STDMETHOD(GetDevice)(IDirect3DDevice9 **ppDev);
    STDMETHOD(SetPrivateData)(REFGUID, const void *, DWORD, DWORD) { return D3D_OK; }
    STDMETHOD(GetPrivateData)(REFGUID, void *, DWORD *) { return D3DERR_NOTFOUND; }
    STDMETHOD(FreePrivateData)(REFGUID) { return D3D_OK; }
    STDMETHOD_(DWORD, SetPriority)(DWORD) { return 0; }
    STDMETHOD_(DWORD, GetPriority)() { return 0; }
    STDMETHOD_(void, PreLoad)() {}
    STDMETHOD_(D3DRESOURCETYPE, GetType)() { return D3DRTYPE_VERTEXBUFFER; }
    STDMETHOD(Lock)(UINT offset, UINT size, void **ppbData, DWORD) {
        if (!ppbData || !shadow) return D3DERR_INVALIDCALL;
        if (offset >= length) return D3DERR_INVALIDCALL;
        *ppbData = shadow + offset;
        (void)size;
        return D3D_OK;
    }
    STDMETHOD(Unlock)() { dirty = TRUE; return D3D_OK; }
    STDMETHOD(GetDesc)(D3DVERTEXBUFFER_DESC *pDesc) {
        if (!pDesc) return D3DERR_INVALIDCALL;
        pDesc->Format = D3DFMT_VERTEXDATA;
        pDesc->Type = D3DRTYPE_VERTEXBUFFER;
        pDesc->Usage = usage;
        pDesc->Pool = pool;
        pDesc->Size = length;
        pDesc->FVF = fvf;
        return D3D_OK;
    }
};

/* ---- IDirect3DIndexBuffer9 ---- */
class XpIB : public IDirect3DIndexBuffer9 {
public:
    LONG refs;
    XpD3D9Device *dev;
    UINT length;
    DWORD usage;
    D3DFORMAT fmt;
    D3DPOOL pool;
    BYTE *shadow;
    ULONGLONG id;
    BOOL dirty;

    XpIB(XpD3D9Device *d, UINT len, DWORD u, D3DFORMAT f, D3DPOOL p);
    ~XpIB();
    STDMETHOD(QueryInterface)(REFIID riid, void **ppv) {
        if (!ppv) return E_POINTER;
        if (riid == IID_IUnknown || riid == IID_IDirect3DResource9 || riid == IID_IDirect3DIndexBuffer9) {
            *ppv = this; AddRef(); return S_OK;
        }
        *ppv = NULL; return E_NOINTERFACE;
    }
    STDMETHOD_(ULONG, AddRef)() { return (ULONG)InterlockedIncrement(&refs); }
    STDMETHOD_(ULONG, Release)() {
        LONG r = InterlockedDecrement(&refs);
        if (!r) delete this;
        return (ULONG)r;
    }
    STDMETHOD(GetDevice)(IDirect3DDevice9 **ppDev);
    STDMETHOD(SetPrivateData)(REFGUID, const void *, DWORD, DWORD) { return D3D_OK; }
    STDMETHOD(GetPrivateData)(REFGUID, void *, DWORD *) { return D3DERR_NOTFOUND; }
    STDMETHOD(FreePrivateData)(REFGUID) { return D3D_OK; }
    STDMETHOD_(DWORD, SetPriority)(DWORD) { return 0; }
    STDMETHOD_(DWORD, GetPriority)() { return 0; }
    STDMETHOD_(void, PreLoad)() {}
    STDMETHOD_(D3DRESOURCETYPE, GetType)() { return D3DRTYPE_INDEXBUFFER; }
    STDMETHOD(Lock)(UINT offset, UINT size, void **ppbData, DWORD) {
        if (!ppbData || !shadow || offset >= length) return D3DERR_INVALIDCALL;
        *ppbData = shadow + offset;
        (void)size;
        return D3D_OK;
    }
    STDMETHOD(Unlock)() { dirty = TRUE; return D3D_OK; }
    STDMETHOD(GetDesc)(D3DINDEXBUFFER_DESC *pDesc) {
        if (!pDesc) return D3DERR_INVALIDCALL;
        pDesc->Format = fmt;
        pDesc->Type = D3DRTYPE_INDEXBUFFER;
        pDesc->Usage = usage;
        pDesc->Pool = pool;
        pDesc->Size = length;
        return D3D_OK;
    }
};

/* ---- IDirect3DSurface9 (backbuffer readback wrapper) ---- */
class XpBackbufSurface : public IDirect3DSurface9 {
public:
    LONG refs;
    XpD3D9Device *dev;
    XpBackbufSurface(XpD3D9Device *d) : refs(1), dev(d) {}
    STDMETHOD(QueryInterface)(REFIID riid, void **ppv) {
        if (!ppv) return E_POINTER;
        if (riid == IID_IUnknown || riid == IID_IDirect3DResource9 || riid == IID_IDirect3DSurface9) {
            *ppv = this; AddRef(); return S_OK;
        }
        *ppv = NULL; return E_NOINTERFACE;
    }
    STDMETHOD_(ULONG, AddRef)() { return (ULONG)InterlockedIncrement(&refs); }
    STDMETHOD_(ULONG, Release)() {
        LONG r = InterlockedDecrement(&refs);
        if (!r) delete this;
        return (ULONG)r;
    }
    STDMETHOD(GetDevice)(IDirect3DDevice9 **ppDev);
    STDMETHOD(SetPrivateData)(REFGUID, const void *, DWORD, DWORD) { return D3D_OK; }
    STDMETHOD(GetPrivateData)(REFGUID, void *, DWORD *) { return D3DERR_NOTFOUND; }
    STDMETHOD(FreePrivateData)(REFGUID) { return D3D_OK; }
    STDMETHOD_(DWORD, SetPriority)(DWORD) { return 0; }
    STDMETHOD_(DWORD, GetPriority)() { return 0; }
    STDMETHOD_(void, PreLoad)() {}
    STDMETHOD_(D3DRESOURCETYPE, GetType)() { return D3DRTYPE_SURFACE; }
    STDMETHOD(GetContainer)(REFIID, void **) { return E_NOINTERFACE; }
    STDMETHOD(GetDesc)(D3DSURFACE_DESC *pDesc);
    STDMETHOD(LockRect)(D3DLOCKED_RECT *pLR, const RECT *, DWORD);
    STDMETHOD(UnlockRect)() { return D3D_OK; }
    STDMETHOD(GetDC)(HDC *) { return E_NOTIMPL; }
    STDMETHOD(ReleaseDC)(HDC) { return E_NOTIMPL; }
};

struct FfVsCacheEntry { TR9_FF_VS_KEY key; ULONGLONG id; UINT64 sigHash; void *dxbc; SIZE_T cbDxbc; };
struct FfPsCacheEntry { TR9_FF_PS_KEY key; ULONGLONG id; };
struct IlCacheEntry   { UINT64 vdeclHash; UINT64 sigHash; ULONGLONG id; };
struct StateCacheEntry{ UINT64 hash; ULONGLONG id; };

/* ---- IDirect3DDevice9 ---- */
class XpD3D9Device : public IDirect3DDevice9 {
public:
    LONG refs;
    NPT11_CLIENT npt;
    BOOL ok;
    HWND hwnd;
    UINT width, height;
    BOOL hasDepth;
    ULONGLONG rtTex, stgTex, rtv, dsTex, dsv;
    ULONGLONG upVB, upIB;
    ULONGLONG cbFFVS, cbVSFloat, cbVSMisc, cbPSFloat, cbPSMisc, cbIntBool;
    BYTE *lastFrame;

    TRITON_DEVICE9 ffState;
    FLOAT vsConstF[TR9_MAX_VS_CONST_F * 4];
    FLOAT psConstF[TR9_MAX_PS_CONST_F * 4];

    XpVDecl *curDecl;
    XpVS *curVS;
    XpPS *curPS;
    XpVB *curVB;
    UINT curVBOffset, curVBStride;
    XpIB *curIB;

    FfVsCacheEntry ffVsCache[16]; UINT nFfVs;
    FfPsCacheEntry ffPsCache[16]; UINT nFfPs;
    IlCacheEntry   ilCache[32];   UINT nIl;
    StateCacheEntry rsCache[16];  UINT nRs;
    StateCacheEntry dsCache[16];  UINT nDs;
    StateCacheEntry bsCache[16];  UINT nBs;

    XpD3D9Device(HWND h, const D3DPRESENT_PARAMETERS *pp);
    ~XpD3D9Device();

    void InitDefaults();
    BOOL ReadbackBackbuffer();
    ULONGLONG GetRsState();
    ULONGLONG GetDsState();
    ULONGLONG GetBlendState();
    ULONGLONG GetInputLayout(const void *sigDxbc, SIZE_T cbSig, UINT64 sigHash, const TRITON_SHADER9 *progVS);
    BOOL PrepareDraw();

    STDMETHOD(QueryInterface)(REFIID riid, void **ppv) {
        if (!ppv) return E_POINTER;
        if (riid == IID_IUnknown || riid == IID_IDirect3DDevice9) {
            *ppv = this; AddRef(); return S_OK;
        }
        *ppv = NULL; return E_NOINTERFACE;
    }
    STDMETHOD_(ULONG, AddRef)() { return (ULONG)InterlockedIncrement(&refs); }
    STDMETHOD_(ULONG, Release)() {
        LONG r = InterlockedDecrement(&refs);
        if (!r) delete this;
        return (ULONG)r;
    }

    STDMETHOD(TestCooperativeLevel)() { return D3D_OK; }
    STDMETHOD_(UINT, GetAvailableTextureMem)() { return 64u * 1024u * 1024u; }
    STDMETHOD(EvictManagedResources)() { return D3D_OK; }
    STDMETHOD(GetDirect3D)(IDirect3D9 **) { return E_NOTIMPL; }
    STDMETHOD(GetDeviceCaps)(D3DCAPS9 *pCaps);
    STDMETHOD(GetDisplayMode)(UINT, D3DDISPLAYMODE *pMode) {
        if (!pMode) return D3DERR_INVALIDCALL;
        pMode->Width = width; pMode->Height = height; pMode->RefreshRate = 60; pMode->Format = D3DFMT_X8R8G8B8;
        return D3D_OK;
    }
    STDMETHOD(GetCreationParameters)(D3DDEVICE_CREATION_PARAMETERS *p) {
        if (!p) return D3DERR_INVALIDCALL;
        memset(p, 0, sizeof(*p)); p->DeviceType = D3DDEVTYPE_HAL; p->hFocusWindow = hwnd;
        return D3D_OK;
    }
    STDMETHOD(SetCursorProperties)(UINT, UINT, IDirect3DSurface9 *) { return D3D_OK; }
    STDMETHOD_(void, SetCursorPosition)(int, int, DWORD) {}
    STDMETHOD_(BOOL, ShowCursor)(BOOL) { return TRUE; }
    STDMETHOD(CreateAdditionalSwapChain)(D3DPRESENT_PARAMETERS *, IDirect3DSwapChain9 **) { return E_NOTIMPL; }
    STDMETHOD(GetSwapChain)(UINT, IDirect3DSwapChain9 **) { return E_NOTIMPL; }
    STDMETHOD_(UINT, GetNumberOfSwapChains)() { return 1; }
    STDMETHOD(Reset)(D3DPRESENT_PARAMETERS *) { return D3D_OK; }
    STDMETHOD(Present)(const RECT *, const RECT *, HWND hDest, const RGNDATA *);
    STDMETHOD(GetBackBuffer)(UINT, UINT, D3DBACKBUFFER_TYPE, IDirect3DSurface9 **ppBB) {
        if (!ppBB) return D3DERR_INVALIDCALL;
        *ppBB = new XpBackbufSurface(this);
        return D3D_OK;
    }
    STDMETHOD(GetRasterStatus)(UINT, D3DRASTER_STATUS *p) {
        if (p) { p->InVBlank = TRUE; p->ScanLine = 0; } return D3D_OK;
    }
    STDMETHOD(SetDialogBoxMode)(BOOL) { return D3D_OK; }
    STDMETHOD_(void, SetGammaRamp)(UINT, DWORD, const D3DGAMMARAMP *) {}
    STDMETHOD_(void, GetGammaRamp)(UINT, D3DGAMMARAMP *) {}
    STDMETHOD(CreateTexture)(UINT, UINT, UINT, DWORD, D3DFORMAT, D3DPOOL, IDirect3DTexture9 **, HANDLE *) { return E_NOTIMPL; }
    STDMETHOD(CreateVolumeTexture)(UINT, UINT, UINT, UINT, DWORD, D3DFORMAT, D3DPOOL, IDirect3DVolumeTexture9 **, HANDLE *) { return E_NOTIMPL; }
    STDMETHOD(CreateCubeTexture)(UINT, UINT, DWORD, D3DFORMAT, D3DPOOL, IDirect3DCubeTexture9 **, HANDLE *) { return E_NOTIMPL; }
    STDMETHOD(CreateVertexBuffer)(UINT len, DWORD u, DWORD fvf, D3DPOOL p, IDirect3DVertexBuffer9 **ppVB, HANDLE *) {
        if (!ppVB) return D3DERR_INVALIDCALL;
        XpVB *vb = new XpVB(this, len, u, fvf, p);
        if (!vb->id || !vb->shadow) { delete vb; return E_OUTOFMEMORY; }
        *ppVB = vb; return D3D_OK;
    }
    STDMETHOD(CreateIndexBuffer)(UINT len, DWORD u, D3DFORMAT fmt, D3DPOOL p, IDirect3DIndexBuffer9 **ppIB, HANDLE *) {
        if (!ppIB) return D3DERR_INVALIDCALL;
        XpIB *ib = new XpIB(this, len, u, fmt, p);
        if (!ib->id || !ib->shadow) { delete ib; return E_OUTOFMEMORY; }
        *ppIB = ib; return D3D_OK;
    }
    STDMETHOD(CreateRenderTarget)(UINT, UINT, D3DFORMAT, D3DMULTISAMPLE_TYPE, DWORD, BOOL, IDirect3DSurface9 **, HANDLE *) { return E_NOTIMPL; }
    STDMETHOD(CreateDepthStencilSurface)(UINT, UINT, D3DFORMAT, D3DMULTISAMPLE_TYPE, DWORD, BOOL, IDirect3DSurface9 **, HANDLE *) { return E_NOTIMPL; }
    STDMETHOD(UpdateSurface)(IDirect3DSurface9 *, const RECT *, IDirect3DSurface9 *, const POINT *) { return E_NOTIMPL; }
    STDMETHOD(UpdateTexture)(IDirect3DBaseTexture9 *, IDirect3DBaseTexture9 *) { return E_NOTIMPL; }
    STDMETHOD(GetRenderTargetData)(IDirect3DSurface9 *, IDirect3DSurface9 *) { return E_NOTIMPL; }
    STDMETHOD(GetFrontBufferData)(UINT, IDirect3DSurface9 *) { return E_NOTIMPL; }
    STDMETHOD(StretchRect)(IDirect3DSurface9 *, const RECT *, IDirect3DSurface9 *, const RECT *, D3DTEXTUREFILTERTYPE) { return E_NOTIMPL; }
    STDMETHOD(ColorFill)(IDirect3DSurface9 *, const RECT *, D3DCOLOR) { return E_NOTIMPL; }
    STDMETHOD(CreateOffscreenPlainSurface)(UINT, UINT, D3DFORMAT, D3DPOOL, IDirect3DSurface9 **, HANDLE *) { return E_NOTIMPL; }
    STDMETHOD(SetRenderTarget)(DWORD, IDirect3DSurface9 *) { return D3D_OK; }
    STDMETHOD(GetRenderTarget)(DWORD idx, IDirect3DSurface9 **ppRT) {
        if (idx != 0 || !ppRT) return D3DERR_INVALIDCALL;
        *ppRT = new XpBackbufSurface(this); return D3D_OK;
    }
    STDMETHOD(SetDepthStencilSurface)(IDirect3DSurface9 *) { return D3D_OK; }
    STDMETHOD(GetDepthStencilSurface)(IDirect3DSurface9 **) { return D3DERR_NOTFOUND; }
    STDMETHOD(BeginScene)() { return D3D_OK; }
    STDMETHOD(EndScene)() { return D3D_OK; }
    STDMETHOD(Clear)(DWORD, const D3DRECT *, DWORD Flags, D3DCOLOR Color, float Z, DWORD Stencil);
    STDMETHOD(SetTransform)(D3DTRANSFORMSTATETYPE State, const D3DMATRIX *pM) {
        if (!pM || (UINT)State >= TR9_MAX_TRANSFORMS) return D3DERR_INVALIDCALL;
        ffState.transforms[(UINT)State] = *pM;
        return D3D_OK;
    }
    STDMETHOD(GetTransform)(D3DTRANSFORMSTATETYPE State, D3DMATRIX *pM) {
        if (!pM || (UINT)State >= TR9_MAX_TRANSFORMS) return D3DERR_INVALIDCALL;
        *pM = ffState.transforms[(UINT)State];
        return D3D_OK;
    }
    STDMETHOD(MultiplyTransform)(D3DTRANSFORMSTATETYPE, const D3DMATRIX *) { return D3D_OK; }
    STDMETHOD(SetViewport)(const D3DVIEWPORT9 *pVP) {
        if (!pVP) return D3DERR_INVALIDCALL;
        ffState.viewport = *pVP;
        return D3D_OK;
    }
    STDMETHOD(GetViewport)(D3DVIEWPORT9 *pVP) {
        if (!pVP) return D3DERR_INVALIDCALL;
        *pVP = ffState.viewport;
        return D3D_OK;
    }
    STDMETHOD(SetMaterial)(const D3DMATERIAL9 *pM) {
        if (pM) ffState.material = *pM; return D3D_OK;
    }
    STDMETHOD(GetMaterial)(D3DMATERIAL9 *pM) {
        if (pM) *pM = ffState.material; return D3D_OK;
    }
    STDMETHOD(SetLight)(DWORD idx, const D3DLIGHT9 *pL) {
        if (idx >= TR9_MAX_LIGHTS || !pL) return D3DERR_INVALIDCALL;
        ffState.lights[idx].data = *pL; ffState.lights[idx].defined = TRUE; return D3D_OK;
    }
    STDMETHOD(GetLight)(DWORD idx, D3DLIGHT9 *pL) {
        if (idx >= TR9_MAX_LIGHTS || !pL) return D3DERR_INVALIDCALL;
        *pL = ffState.lights[idx].data; return D3D_OK;
    }
    STDMETHOD(LightEnable)(DWORD idx, BOOL Enable) {
        if (idx >= TR9_MAX_LIGHTS) return D3DERR_INVALIDCALL;
        ffState.lights[idx].enabled = Enable ? TRUE : FALSE; return D3D_OK;
    }
    STDMETHOD(GetLightEnable)(DWORD idx, BOOL *pEn) {
        if (idx >= TR9_MAX_LIGHTS || !pEn) return D3DERR_INVALIDCALL;
        *pEn = ffState.lights[idx].enabled; return D3D_OK;
    }
    STDMETHOD(SetClipPlane)(DWORD idx, const float *pP) {
        if (idx >= TR9_MAX_CLIP_PLANES || !pP) return D3DERR_INVALIDCALL;
        memcpy(ffState.clipPlanes[idx], pP, 16); return D3D_OK;
    }
    STDMETHOD(GetClipPlane)(DWORD idx, float *pP) {
        if (idx >= TR9_MAX_CLIP_PLANES || !pP) return D3DERR_INVALIDCALL;
        memcpy(pP, ffState.clipPlanes[idx], 16); return D3D_OK;
    }
    STDMETHOD(SetRenderState)(D3DRENDERSTATETYPE s, DWORD v) {
        if ((UINT)s < TR9_MAX_RS) ffState.rs[(UINT)s] = v;
        return D3D_OK;
    }
    STDMETHOD(GetRenderState)(D3DRENDERSTATETYPE s, DWORD *pv) {
        if (!pv || (UINT)s >= TR9_MAX_RS) return D3DERR_INVALIDCALL;
        *pv = ffState.rs[(UINT)s]; return D3D_OK;
    }
    STDMETHOD(CreateStateBlock)(D3DSTATEBLOCKTYPE, IDirect3DStateBlock9 **) { return E_NOTIMPL; }
    STDMETHOD(BeginStateBlock)() { return E_NOTIMPL; }
    STDMETHOD(EndStateBlock)(IDirect3DStateBlock9 **) { return E_NOTIMPL; }
    STDMETHOD(SetClipStatus)(const D3DCLIPSTATUS9 *) { return D3D_OK; }
    STDMETHOD(GetClipStatus)(D3DCLIPSTATUS9 *) { return D3D_OK; }
    STDMETHOD(GetTexture)(DWORD, IDirect3DBaseTexture9 **) { return D3D_OK; }
    STDMETHOD(SetTexture)(DWORD, IDirect3DBaseTexture9 *) { return D3D_OK; }
    STDMETHOD(GetTextureStageState)(DWORD, D3DTEXTURESTAGESTATETYPE, DWORD *pv) { if (pv) *pv = 0; return D3D_OK; }
    STDMETHOD(SetTextureStageState)(DWORD, D3DTEXTURESTAGESTATETYPE, DWORD) { return D3D_OK; }
    STDMETHOD(GetSamplerState)(DWORD, D3DSAMPLERSTATETYPE, DWORD *pv) { if (pv) *pv = 0; return D3D_OK; }
    STDMETHOD(SetSamplerState)(DWORD, D3DSAMPLERSTATETYPE, DWORD) { return D3D_OK; }
    STDMETHOD(ValidateDevice)(DWORD *pPasses) { if (pPasses) *pPasses = 1; return D3D_OK; }
    STDMETHOD(SetPaletteEntries)(UINT, const PALETTEENTRY *) { return D3D_OK; }
    STDMETHOD(GetPaletteEntries)(UINT, PALETTEENTRY *) { return D3D_OK; }
    STDMETHOD(SetCurrentTexturePalette)(UINT) { return D3D_OK; }
    STDMETHOD(GetCurrentTexturePalette)(UINT *p) { if (p) *p = 0; return D3D_OK; }
    STDMETHOD(SetScissorRect)(const RECT *) { return D3D_OK; }
    STDMETHOD(GetScissorRect)(RECT *) { return D3D_OK; }
    STDMETHOD(SetSoftwareVertexProcessing)(BOOL) { return D3D_OK; }
    STDMETHOD_(BOOL, GetSoftwareVertexProcessing)() { return FALSE; }
    STDMETHOD(SetNPatchMode)(float) { return D3D_OK; }
    STDMETHOD_(float, GetNPatchMode)() { return 0.0f; }
    STDMETHOD(DrawPrimitive)(D3DPRIMITIVETYPE pt, UINT startV, UINT primCount);
    STDMETHOD(DrawIndexedPrimitive)(D3DPRIMITIVETYPE pt, INT baseV, UINT minV, UINT numV, UINT startI, UINT primCount);
    STDMETHOD(DrawPrimitiveUP)(D3DPRIMITIVETYPE pt, UINT primCount, const void *pVerts, UINT stride);
    STDMETHOD(DrawIndexedPrimitiveUP)(D3DPRIMITIVETYPE pt, UINT minV, UINT numV, UINT primCount,
                                      const void *pIdx, D3DFORMAT idxFmt, const void *pVerts, UINT stride);
    STDMETHOD(ProcessVertices)(UINT, UINT, UINT, IDirect3DVertexBuffer9 *, IDirect3DVertexDeclaration9 *, DWORD) { return E_NOTIMPL; }
    STDMETHOD(CreateVertexDeclaration)(const D3DVERTEXELEMENT9 *pElems, IDirect3DVertexDeclaration9 **ppDecl) {
        if (!ppDecl || !pElems) return D3DERR_INVALIDCALL;
        *ppDecl = new XpVDecl(this, pElems); return D3D_OK;
    }
    STDMETHOD(SetVertexDeclaration)(IDirect3DVertexDeclaration9 *pDecl) {
        if (curDecl) curDecl->Release();
        curDecl = (XpVDecl *)pDecl;
        if (curDecl) curDecl->AddRef();
        return D3D_OK;
    }
    STDMETHOD(GetVertexDeclaration)(IDirect3DVertexDeclaration9 **ppDecl) {
        if (!ppDecl) return D3DERR_INVALIDCALL;
        *ppDecl = curDecl; if (curDecl) curDecl->AddRef(); return D3D_OK;
    }
    STDMETHOD(SetFVF)(DWORD fvf);
    STDMETHOD(GetFVF)(DWORD *pFvf) { if (pFvf) *pFvf = 0; return D3D_OK; }
    STDMETHOD(CreateVertexShader)(const DWORD *pFn, IDirect3DVertexShader9 **ppVS) {
        if (!ppVS || !pFn) return D3DERR_INVALIDCALL;
        XpVS *vs = new XpVS(this, pFn);
        if (!vs->sh.pTokens) { delete vs; return D3DERR_INVALIDCALL; }
        *ppVS = vs; return D3D_OK;
    }
    STDMETHOD(SetVertexShader)(IDirect3DVertexShader9 *pVS) {
        if (curVS) curVS->Release();
        curVS = (XpVS *)pVS;
        if (curVS) curVS->AddRef();
        return D3D_OK;
    }
    STDMETHOD(GetVertexShader)(IDirect3DVertexShader9 **ppVS) {
        if (!ppVS) return D3DERR_INVALIDCALL;
        *ppVS = curVS; if (curVS) curVS->AddRef(); return D3D_OK;
    }
    STDMETHOD(SetVertexShaderConstantF)(UINT start, const float *pData, UINT vec4Count) {
        if (!pData || start + vec4Count > TR9_MAX_VS_CONST_F) return D3DERR_INVALIDCALL;
        memcpy(&vsConstF[start * 4], pData, vec4Count * 16);
        return D3D_OK;
    }
    STDMETHOD(GetVertexShaderConstantF)(UINT start, float *pData, UINT vec4Count) {
        if (!pData || start + vec4Count > TR9_MAX_VS_CONST_F) return D3DERR_INVALIDCALL;
        memcpy(pData, &vsConstF[start * 4], vec4Count * 16);
        return D3D_OK;
    }
    STDMETHOD(SetVertexShaderConstantI)(UINT, const int *, UINT) { return D3D_OK; }
    STDMETHOD(GetVertexShaderConstantI)(UINT, int *, UINT) { return D3D_OK; }
    STDMETHOD(SetVertexShaderConstantB)(UINT, const BOOL *, UINT) { return D3D_OK; }
    STDMETHOD(GetVertexShaderConstantB)(UINT, BOOL *, UINT) { return D3D_OK; }
    STDMETHOD(SetStreamSource)(UINT slot, IDirect3DVertexBuffer9 *pVB, UINT off, UINT stride) {
        if (slot != 0) return D3D_OK;
        if (curVB) curVB->Release();
        curVB = (XpVB *)pVB;
        if (curVB) curVB->AddRef();
        curVBOffset = off; curVBStride = stride;
        return D3D_OK;
    }
    STDMETHOD(GetStreamSource)(UINT slot, IDirect3DVertexBuffer9 **ppVB, UINT *pOff, UINT *pStride) {
        if (slot != 0 || !ppVB) return D3DERR_INVALIDCALL;
        *ppVB = curVB; if (curVB) curVB->AddRef();
        if (pOff) *pOff = curVBOffset;
        if (pStride) *pStride = curVBStride;
        return D3D_OK;
    }
    STDMETHOD(SetStreamSourceFreq)(UINT, UINT) { return D3D_OK; }
    STDMETHOD(GetStreamSourceFreq)(UINT, UINT *p) { if (p) *p = 1; return D3D_OK; }
    STDMETHOD(SetIndices)(IDirect3DIndexBuffer9 *pIB) {
        if (curIB) curIB->Release();
        curIB = (XpIB *)pIB;
        if (curIB) curIB->AddRef();
        return D3D_OK;
    }
    STDMETHOD(GetIndices)(IDirect3DIndexBuffer9 **ppIB) {
        if (!ppIB) return D3DERR_INVALIDCALL;
        *ppIB = curIB; if (curIB) curIB->AddRef(); return D3D_OK;
    }
    STDMETHOD(CreatePixelShader)(const DWORD *pFn, IDirect3DPixelShader9 **ppPS) {
        if (!ppPS || !pFn) return D3DERR_INVALIDCALL;
        XpPS *ps = new XpPS(this, pFn);
        if (!ps->sh.pTokens) { delete ps; return D3DERR_INVALIDCALL; }
        *ppPS = ps; return D3D_OK;
    }
    STDMETHOD(SetPixelShader)(IDirect3DPixelShader9 *pPS) {
        if (curPS) curPS->Release();
        curPS = (XpPS *)pPS;
        if (curPS) curPS->AddRef();
        return D3D_OK;
    }
    STDMETHOD(GetPixelShader)(IDirect3DPixelShader9 **ppPS) {
        if (!ppPS) return D3DERR_INVALIDCALL;
        *ppPS = curPS; if (curPS) curPS->AddRef(); return D3D_OK;
    }
    STDMETHOD(SetPixelShaderConstantF)(UINT start, const float *pData, UINT vec4Count) {
        if (!pData || start + vec4Count > TR9_MAX_PS_CONST_F) return D3DERR_INVALIDCALL;
        memcpy(&psConstF[start * 4], pData, vec4Count * 16);
        return D3D_OK;
    }
    STDMETHOD(GetPixelShaderConstantF)(UINT start, float *pData, UINT vec4Count) {
        if (!pData || start + vec4Count > TR9_MAX_PS_CONST_F) return D3DERR_INVALIDCALL;
        memcpy(pData, &psConstF[start * 4], vec4Count * 16);
        return D3D_OK;
    }
    STDMETHOD(SetPixelShaderConstantI)(UINT, const int *, UINT) { return D3D_OK; }
    STDMETHOD(GetPixelShaderConstantI)(UINT, int *, UINT) { return D3D_OK; }
    STDMETHOD(SetPixelShaderConstantB)(UINT, const BOOL *, UINT) { return D3D_OK; }
    STDMETHOD(GetPixelShaderConstantB)(UINT, BOOL *, UINT) { return D3D_OK; }
    STDMETHOD(DrawRectPatch)(UINT, const float *, const D3DRECTPATCH_INFO *) { return E_NOTIMPL; }
    STDMETHOD(DrawTriPatch)(UINT, const float *, const D3DTRIPATCH_INFO *) { return E_NOTIMPL; }
    STDMETHOD(DeletePatch)(UINT) { return D3D_OK; }
    STDMETHOD(CreateQuery)(D3DQUERYTYPE, IDirect3DQuery9 **) { return E_NOTIMPL; }
};

/* ---- Out-of-line method implementations ---- */
XpVDecl::XpVDecl(XpD3D9Device *d, const D3DVERTEXELEMENT9 *pElems) : refs(1), dev(d), count(0), hasPosT(FALSE) {
    while (count < 31 && pElems[count].Stream != 0xFF) {
        elems[count] = pElems[count];
        if (elems[count].Usage == D3DDECLUSAGE_POSITIONT) hasPosT = TRUE;
        ++count;
    }
    hash = tr9_fnv1a(elems, count * sizeof(D3DVERTEXELEMENT9));
}
STDMETHODIMP XpVDecl::GetDevice(IDirect3DDevice9 **ppDev) { *ppDev = dev; dev->AddRef(); return D3D_OK; }

XpVS::XpVS(XpD3D9Device *d, const DWORD *pFn) : refs(1), dev(d), nCache(0) {
    memset(&sh, 0, sizeof(sh));
    memset(cache, 0, sizeof(cache));
    tr9_shader_parse(&sh, (const UINT *)pFn, 0);
}
XpVS::~XpVS() {
    for (UINT i = 0; i < nCache; ++i) {
        if (cache[i].id) npt11_release(&dev->npt, cache[i].id);
        if (cache[i].dxbc) HeapFree(GetProcessHeap(), 0, cache[i].dxbc);
    }
    tr9_shader_free(&sh);
}
STDMETHODIMP XpVS::GetDevice(IDirect3DDevice9 **ppDev) { *ppDev = dev; dev->AddRef(); return D3D_OK; }

XpPS::XpPS(XpD3D9Device *d, const DWORD *pFn) : refs(1), dev(d), nCache(0) {
    memset(&sh, 0, sizeof(sh));
    memset(cache, 0, sizeof(cache));
    tr9_shader_parse(&sh, (const UINT *)pFn, 0);
}
XpPS::~XpPS() {
    for (UINT i = 0; i < nCache; ++i) {
        if (cache[i].id) npt11_release(&dev->npt, cache[i].id);
    }
    tr9_shader_free(&sh);
}
STDMETHODIMP XpPS::GetDevice(IDirect3DDevice9 **ppDev) { *ppDev = dev; dev->AddRef(); return D3D_OK; }

XpVB::XpVB(XpD3D9Device *d, UINT len, DWORD u, DWORD f, D3DPOOL p)
    : refs(1), dev(d), length(len), usage(u), fvf(f), pool(p), shadow(NULL), id(0), dirty(FALSE) {
    shadow = (BYTE *)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, len ? len : 16);
    if (!shadow) return;
    npt11_create_buffer(&dev->npt, (len + 15u) & ~15u, NPT11_USAGE_DEFAULT, NPT11_BIND_VERTEX_BUFFER, 0, &id);
}
XpVB::~XpVB() {
    if (id) npt11_release(&dev->npt, id);
    if (shadow) HeapFree(GetProcessHeap(), 0, shadow);
}
STDMETHODIMP XpVB::GetDevice(IDirect3DDevice9 **ppDev) { *ppDev = dev; dev->AddRef(); return D3D_OK; }

XpIB::XpIB(XpD3D9Device *d, UINT len, DWORD u, D3DFORMAT f, D3DPOOL p)
    : refs(1), dev(d), length(len), usage(u), fmt(f), pool(p), shadow(NULL), id(0), dirty(FALSE) {
    shadow = (BYTE *)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, len ? len : 16);
    if (!shadow) return;
    npt11_create_buffer(&dev->npt, (len + 15u) & ~15u, NPT11_USAGE_DEFAULT, NPT11_BIND_INDEX_BUFFER, 0, &id);
}
XpIB::~XpIB() {
    if (id) npt11_release(&dev->npt, id);
    if (shadow) HeapFree(GetProcessHeap(), 0, shadow);
}
STDMETHODIMP XpIB::GetDevice(IDirect3DDevice9 **ppDev) { *ppDev = dev; dev->AddRef(); return D3D_OK; }

STDMETHODIMP XpBackbufSurface::GetDevice(IDirect3DDevice9 **ppDev) { *ppDev = dev; dev->AddRef(); return D3D_OK; }
STDMETHODIMP XpBackbufSurface::GetDesc(D3DSURFACE_DESC *pDesc) {
    if (!pDesc) return D3DERR_INVALIDCALL;
    memset(pDesc, 0, sizeof(*pDesc));
    pDesc->Format = D3DFMT_A8R8G8B8;
    pDesc->Type = D3DRTYPE_SURFACE;
    pDesc->Usage = D3DUSAGE_RENDERTARGET;
    pDesc->Pool = D3DPOOL_DEFAULT;
    pDesc->Width = dev->width;
    pDesc->Height = dev->height;
    return D3D_OK;
}
STDMETHODIMP XpBackbufSurface::LockRect(D3DLOCKED_RECT *pLR, const RECT *, DWORD) {
    if (!pLR) return D3DERR_INVALIDCALL;
    if (!dev->ReadbackBackbuffer()) return D3DERR_DEVICELOST;
    pLR->Pitch = (INT)(dev->width * 4);
    pLR->pBits = dev->lastFrame;
    return D3D_OK;
}

XpD3D9Device::XpD3D9Device(HWND h, const D3DPRESENT_PARAMETERS *pp)
    : refs(1), ok(FALSE), hwnd(h), width(384), height(384), hasDepth(FALSE),
      rtTex(0), stgTex(0), rtv(0), dsTex(0), dsv(0), upVB(0), upIB(0),
      cbFFVS(0), cbVSFloat(0), cbVSMisc(0), cbPSFloat(0), cbPSMisc(0), cbIntBool(0),
      lastFrame(NULL), curDecl(NULL), curVS(NULL), curPS(NULL),
      curVB(NULL), curVBOffset(0), curVBStride(0), curIB(NULL),
      nFfVs(0), nFfPs(0), nIl(0), nRs(0), nDs(0), nBs(0)
{
    memset(&npt, 0, sizeof(npt));
    memset(&ffState, 0, sizeof(ffState));
    memset(vsConstF, 0, sizeof(vsConstF));
    memset(psConstF, 0, sizeof(psConstF));
    memset(ffVsCache, 0, sizeof(ffVsCache));
    memset(ffPsCache, 0, sizeof(ffPsCache));
    memset(ilCache, 0, sizeof(ilCache));
    memset(rsCache, 0, sizeof(rsCache));
    memset(dsCache, 0, sizeof(dsCache));
    memset(bsCache, 0, sizeof(bsCache));

    if (pp) {
        if (pp->BackBufferWidth) width = pp->BackBufferWidth;
        if (pp->BackBufferHeight) height = pp->BackBufferHeight;
        if (pp->hDeviceWindow) hwnd = pp->hDeviceWindow;
        hasDepth = pp->EnableAutoDepthStencil ? TRUE : FALSE;
    }
    if (hwnd && (!pp || !pp->BackBufferWidth)) {
        RECT rc;
        if (GetClientRect(hwnd, &rc) && rc.right > 0 && rc.bottom > 0) {
            width = (UINT)rc.right; height = (UINT)rc.bottom;
        }
    }
    lastFrame = (BYTE *)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, width * height * 4);
    if (!lastFrame) return;

    if (!npt11_open(&npt, "xpd3d9")) return;
    ULONG fl = 0;
    if (!npt11_create_device(&npt, &fl)) return;

    if (!npt11_create_tex2d(&npt, width, height, NPT11_DXGI_B8G8R8A8_UNORM,
                            NPT11_USAGE_DEFAULT, NPT11_BIND_RENDER_TARGET, 0, &rtTex)) return;
    if (!npt11_create_tex2d(&npt, width, height, NPT11_DXGI_B8G8R8A8_UNORM,
                            NPT11_USAGE_STAGING, 0, NPT11_CPU_ACCESS_READ, &stgTex)) return;
    if (!npt11_create_rtv(&npt, rtTex, &rtv)) return;

    if (hasDepth) {
        if (!npt11_create_tex2d(&npt, width, height, NPT11_DXGI_D24_UNORM_S8_UINT,
                                NPT11_USAGE_DEFAULT, NPT11_BIND_DEPTH_STENCIL, 0, &dsTex)) return;
        if (!npt11_create_dsv(&npt, dsTex, &dsv)) return;
    }

    if (!npt11_create_buffer(&npt, 65536, NPT11_USAGE_DEFAULT, NPT11_BIND_VERTEX_BUFFER, 0, &upVB)) return;
    if (!npt11_create_buffer(&npt, 32768, NPT11_USAGE_DEFAULT, NPT11_BIND_INDEX_BUFFER, 0, &upIB)) return;
    if (!npt11_create_buffer(&npt, 128 * 16, NPT11_USAGE_DEFAULT, NPT11_BIND_CONSTANT_BUFFER, 0, &cbFFVS)) return;
    if (!npt11_create_buffer(&npt, 256 * 16, NPT11_USAGE_DEFAULT, NPT11_BIND_CONSTANT_BUFFER, 0, &cbVSFloat)) return;
    if (!npt11_create_buffer(&npt, 8 * 16,   NPT11_USAGE_DEFAULT, NPT11_BIND_CONSTANT_BUFFER, 0, &cbVSMisc)) return;
    if (!npt11_create_buffer(&npt, 224 * 16, NPT11_USAGE_DEFAULT, NPT11_BIND_CONSTANT_BUFFER, 0, &cbPSFloat)) return;
    if (!npt11_create_buffer(&npt, 12 * 16,  NPT11_USAGE_DEFAULT, NPT11_BIND_CONSTANT_BUFFER, 0, &cbPSMisc)) return;
    if (!npt11_create_buffer(&npt, 20 * 16,  NPT11_USAGE_DEFAULT, NPT11_BIND_CONSTANT_BUFFER, 0, &cbIntBool)) return;

    InitDefaults();
    ok = TRUE;
}

XpD3D9Device::~XpD3D9Device() {
    if (curDecl) curDecl->Release();
    if (curVS) curVS->Release();
    if (curPS) curPS->Release();
    if (curVB) curVB->Release();
    if (curIB) curIB->Release();
    for (UINT i = 0; i < nFfVs; ++i) {
        if (ffVsCache[i].id) npt11_release(&npt, ffVsCache[i].id);
        if (ffVsCache[i].dxbc) HeapFree(GetProcessHeap(), 0, ffVsCache[i].dxbc);
    }
    for (UINT i = 0; i < nFfPs; ++i) npt11_release(&npt, ffPsCache[i].id);
    for (UINT i = 0; i < nIl; ++i)   npt11_release(&npt, ilCache[i].id);
    for (UINT i = 0; i < nRs; ++i)   npt11_release(&npt, rsCache[i].id);
    for (UINT i = 0; i < nDs; ++i)   npt11_release(&npt, dsCache[i].id);
    for (UINT i = 0; i < nBs; ++i)   npt11_release(&npt, bsCache[i].id);
    if (cbIntBool) npt11_release(&npt, cbIntBool);
    if (cbPSMisc)  npt11_release(&npt, cbPSMisc);
    if (cbPSFloat) npt11_release(&npt, cbPSFloat);
    if (cbVSMisc)  npt11_release(&npt, cbVSMisc);
    if (cbVSFloat) npt11_release(&npt, cbVSFloat);
    if (cbFFVS)    npt11_release(&npt, cbFFVS);
    if (upIB)      npt11_release(&npt, upIB);
    if (upVB)      npt11_release(&npt, upVB);
    if (dsv)       npt11_release(&npt, dsv);
    if (dsTex)     npt11_release(&npt, dsTex);
    if (rtv)       npt11_release(&npt, rtv);
    if (stgTex)    npt11_release(&npt, stgTex);
    if (rtTex)     npt11_release(&npt, rtTex);
    if (npt.dev_id) npt11_release(&npt, npt.ctx_obj_id);
    if (npt.dev_id) npt11_release(&npt, npt.dev_id);
    npt11_close(&npt);
    if (lastFrame) HeapFree(GetProcessHeap(), 0, lastFrame);
}

void XpD3D9Device::InitDefaults() {
    set_identity(&ffState.transforms[D3DTS_WORLD]);
    set_identity(&ffState.transforms[D3DTS_VIEW]);
    set_identity(&ffState.transforms[D3DTS_PROJECTION]);
    ffState.viewport.X = 0; ffState.viewport.Y = 0;
    ffState.viewport.Width = width; ffState.viewport.Height = height;
    ffState.viewport.MinZ = 0.0f; ffState.viewport.MaxZ = 1.0f;
    ffState.rs[D3DRS_FILLMODE] = D3DFILL_SOLID;
    ffState.rs[D3DRS_CULLMODE] = D3DCULL_CCW;
    ffState.rs[D3DRS_ZENABLE] = hasDepth ? D3DZB_TRUE : D3DZB_FALSE;
    ffState.rs[D3DRS_ZWRITEENABLE] = TRUE;
    ffState.rs[D3DRS_ZFUNC] = D3DCMP_LESSEQUAL;
    ffState.rs[D3DRS_LIGHTING] = TRUE;
    ffState.rs[D3DRS_COLORVERTEX] = TRUE;
    ffState.rs[D3DRS_DIFFUSEMATERIALSOURCE] = D3DMCS_COLOR1;
    ffState.rs[D3DRS_SPECULARMATERIALSOURCE] = D3DMCS_COLOR2;
    ffState.rs[D3DRS_AMBIENTMATERIALSOURCE] = D3DMCS_MATERIAL;
    ffState.rs[D3DRS_EMISSIVEMATERIALSOURCE] = D3DMCS_MATERIAL;
    ffState.rs[D3DRS_ALPHAFUNC] = D3DCMP_ALWAYS;
    ffState.rs[D3DRS_SRCBLEND] = D3DBLEND_ONE;
    ffState.rs[D3DRS_DESTBLEND] = D3DBLEND_ZERO;
    ffState.rs[D3DRS_COLORWRITEENABLE] = 0xFu;
}

STDMETHODIMP XpD3D9Device::GetDeviceCaps(D3DCAPS9 *c) {
    if (!c) return D3DERR_INVALIDCALL;
    memset(c, 0, sizeof(*c));
    c->DeviceType = D3DDEVTYPE_HAL;
    c->DevCaps = D3DDEVCAPS_HWTRANSFORMANDLIGHT | D3DDEVCAPS_HWRASTERIZATION;
    c->PrimitiveMiscCaps = D3DPMISCCAPS_CULLNONE | D3DPMISCCAPS_CULLCW | D3DPMISCCAPS_CULLCCW;
    c->MaxTextureWidth = c->MaxTextureHeight = 4096;
    c->MaxPrimitiveCount = 0xFFFFFu;
    c->MaxVertexIndex = 0xFFFFFu;
    c->MaxSimultaneousTextures = 8;
    c->MaxActiveLights = 8;
    c->VertexShaderVersion = D3DVS_VERSION(3, 0);
    c->PixelShaderVersion = D3DPS_VERSION(3, 0);
    return D3D_OK;
}

STDMETHODIMP XpD3D9Device::SetFVF(DWORD fvf) {
    D3DVERTEXELEMENT9 elems[16];
    UINT n = 0;
    WORD off = 0;
    DWORD pos = fvf & D3DFVF_POSITION_MASK;
    if (pos == D3DFVF_XYZ) {
        elems[n].Stream = 0; elems[n].Offset = off; elems[n].Type = D3DDECLTYPE_FLOAT3;
        elems[n].Method = 0; elems[n].Usage = D3DDECLUSAGE_POSITION; elems[n].UsageIndex = 0;
        ++n; off += 12;
    } else if (pos == D3DFVF_XYZRHW) {
        elems[n].Stream = 0; elems[n].Offset = off; elems[n].Type = D3DDECLTYPE_FLOAT4;
        elems[n].Method = 0; elems[n].Usage = D3DDECLUSAGE_POSITIONT; elems[n].UsageIndex = 0;
        ++n; off += 16;
    }
    if (fvf & D3DFVF_NORMAL) {
        elems[n].Stream = 0; elems[n].Offset = off; elems[n].Type = D3DDECLTYPE_FLOAT3;
        elems[n].Method = 0; elems[n].Usage = D3DDECLUSAGE_NORMAL; elems[n].UsageIndex = 0;
        ++n; off += 12;
    }
    if (fvf & D3DFVF_DIFFUSE) {
        elems[n].Stream = 0; elems[n].Offset = off; elems[n].Type = D3DDECLTYPE_D3DCOLOR;
        elems[n].Method = 0; elems[n].Usage = D3DDECLUSAGE_COLOR; elems[n].UsageIndex = 0;
        ++n; off += 4;
    }
    if (fvf & D3DFVF_SPECULAR) {
        elems[n].Stream = 0; elems[n].Offset = off; elems[n].Type = D3DDECLTYPE_D3DCOLOR;
        elems[n].Method = 0; elems[n].Usage = D3DDECLUSAGE_COLOR; elems[n].UsageIndex = 1;
        ++n; off += 4;
    }
    UINT nTex = (fvf & D3DFVF_TEXCOUNT_MASK) >> D3DFVF_TEXCOUNT_SHIFT;
    for (UINT t = 0; t < nTex && n < 15; ++t) {
        elems[n].Stream = 0; elems[n].Offset = off; elems[n].Type = D3DDECLTYPE_FLOAT2;
        elems[n].Method = 0; elems[n].Usage = D3DDECLUSAGE_TEXCOORD; elems[n].UsageIndex = (BYTE)t;
        ++n; off += 8;
    }
    elems[n].Stream = 0xFF; elems[n].Offset = 0; elems[n].Type = D3DDECLTYPE_UNUSED;
    elems[n].Method = 0; elems[n].Usage = 0; elems[n].UsageIndex = 0;
    if (curDecl) curDecl->Release();
    curDecl = new XpVDecl(this, elems);
    return D3D_OK;
}

ULONGLONG XpD3D9Device::GetRsState() {
    ULONG fill = (ffState.rs[D3DRS_FILLMODE] == D3DFILL_WIREFRAME) ? NPT11_FILL_WIREFRAME : NPT11_FILL_SOLID;
    ULONG cull = NPT11_CULL_BACK;
    if (ffState.rs[D3DRS_CULLMODE] == D3DCULL_NONE) cull = NPT11_CULL_NONE;
    else if (ffState.rs[D3DRS_CULLMODE] == D3DCULL_CW) cull = NPT11_CULL_FRONT;
    UINT64 h = (UINT64)fill | ((UINT64)cull << 8);
    for (UINT i = 0; i < nRs; ++i) if (rsCache[i].hash == h) return rsCache[i].id;
    ULONGLONG id = 0;
    if (npt11_create_rs_state(&npt, fill, cull, 0, 1, 0, &id) && nRs < 16) {
        rsCache[nRs].hash = h; rsCache[nRs].id = id; ++nRs;
    }
    return id;
}

ULONGLONG XpD3D9Device::GetDsState() {
    NPT11_DS_DESC d;
    memset(&d, 0, sizeof(d));
    d.depth_enable = (hasDepth && ffState.rs[D3DRS_ZENABLE]) ? 1 : 0;
    d.depth_write_mask = ffState.rs[D3DRS_ZWRITEENABLE] ? 1 : 0;
    d.depth_func = (ffState.rs[D3DRS_ZFUNC] >= 1 && ffState.rs[D3DRS_ZFUNC] <= 8) ? ffState.rs[D3DRS_ZFUNC] : D3DCMP_LESSEQUAL;
    d.stencil_read_mask = 0xFF; d.stencil_write_mask = 0xFF;
    d.front_fail = d.front_depth_fail = d.front_pass = 1; d.front_func = 8;
    d.back_fail  = d.back_depth_fail  = d.back_pass  = 1; d.back_func  = 8;
    UINT64 h = tr9_fnv1a(&d, sizeof(d));
    for (UINT i = 0; i < nDs; ++i) if (dsCache[i].hash == h) return dsCache[i].id;
    ULONGLONG id = 0;
    if (npt11_create_ds_state(&npt, &d, &id) && nDs < 16) {
        dsCache[nDs].hash = h; dsCache[nDs].id = id; ++nDs;
    }
    return id;
}

ULONGLONG XpD3D9Device::GetBlendState() {
    NPT11_BLEND_DESC d;
    memset(&d, 0, sizeof(d));
    d.blend_enable = ffState.rs[D3DRS_ALPHABLENDENABLE] ? 1 : 0;
    d.src_blend = map_d3d9_blend(ffState.rs[D3DRS_SRCBLEND]);
    d.dest_blend = map_d3d9_blend(ffState.rs[D3DRS_DESTBLEND]);
    d.blend_op = 1;
    d.src_blend_alpha = d.src_blend;
    d.dest_blend_alpha = d.dest_blend;
    d.blend_op_alpha = 1;
    d.write_mask = ffState.rs[D3DRS_COLORWRITEENABLE] & 0xFu;
    UINT64 h = tr9_fnv1a(&d, sizeof(d));
    for (UINT i = 0; i < nBs; ++i) if (bsCache[i].hash == h) return bsCache[i].id;
    ULONGLONG id = 0;
    if (npt11_create_blend_state(&npt, &d, &id) && nBs < 16) {
        bsCache[nBs].hash = h; bsCache[nBs].id = id; ++nBs;
    }
    return id;
}

ULONGLONG XpD3D9Device::GetInputLayout(const void *sigDxbc, SIZE_T cbSig, UINT64 sigHash, const TRITON_SHADER9 *progVS) {
    if (!curDecl || curDecl->count == 0) return 0;
    for (UINT i = 0; i < nIl; ++i) {
        if (ilCache[i].vdeclHash == curDecl->hash && ilCache[i].sigHash == sigHash)
            return ilCache[i].id;
    }
    NPT11_INPUT_ELEM elems[32];
    const char *names[32];
    UINT semIdx[32], regs[32];
    UINT n = 0;
    UINT32 seen = 0;
    for (UINT i = 0; i < curDecl->count; ++i) {
        const D3DVERTEXELEMENT9 *e = &curDecl->elems[i];
        UINT reg = 0xFFFFFFFFu;
        if (progVS) {
            for (UINT r = 0; r < 16; ++r) {
                if ((progVS->inMask & (1u << r)) &&
                    progVS->inUsage[r] == e->Usage &&
                    progVS->inUsageIdx[r] == e->UsageIndex) {
                    reg = r; break;
                }
            }
        } else {
            reg = ff_input_reg(e);
        }
        if (reg >= 16u || (seen & (1u << reg))) continue;
        seen |= (1u << reg);
        elems[n].semantic_name = "ATTRIB";
        elems[n].semantic_index = reg * 4u;
        elems[n].dxgi_format = decl_type_to_dxgi(e->Type);
        elems[n].input_slot = e->Stream;
        elems[n].byte_offset = e->Offset;
        elems[n].slot_class = 0;
        elems[n].step_rate = 0;
        names[n] = "ATTRIB"; semIdx[n] = reg * 4u; regs[n] = reg;
        ++n;
    }
    if (!n) return 0;
    for (UINT i = 1; i < n; ++i) {
        NPT11_INPUT_ELEM te = elems[i]; const char *tn = names[i]; UINT ts = semIdx[i], tr = regs[i];
        UINT j = i;
        while (j > 0 && regs[j - 1] > tr) {
            elems[j] = elems[j - 1]; names[j] = names[j - 1]; semIdx[j] = semIdx[j - 1]; regs[j] = regs[j - 1]; --j;
        }
        elems[j] = te; names[j] = tn; semIdx[j] = ts; regs[j] = tr;
    }
    SIZE_T cbSynth = 0;
    void *pSynth = tritonBuildInputSigDxbc(names, semIdx, regs, n, &cbSynth);
    const void *pUseSig = pSynth ? pSynth : sigDxbc;
    ULONG cbUseSig = pSynth ? (ULONG)cbSynth : (ULONG)cbSig;
    ULONGLONG id = 0;
    BOOL okIl = npt11_create_input_layout(&npt, elems, n, pUseSig, cbUseSig, &id);
    if (pSynth) HeapFree(GetProcessHeap(), 0, pSynth);
    if (okIl && nIl < 32) {
        ilCache[nIl].vdeclHash = curDecl->hash; ilCache[nIl].sigHash = sigHash; ilCache[nIl].id = id; ++nIl;
    }
    return okIl ? id : 0;
}

BOOL XpD3D9Device::PrepareDraw() {
    if (!ok || !curDecl) return FALSE;

    ULONGLONG vsId = 0, psId = 0, sigHash = 0;
    const void *sigDxbc = NULL;
    SIZE_T cbSig = 0;
    TRITON_SHADER9 *progVS = NULL;

    /* 1. Vertex shader (programmable via Triton shader translator, or FF) */
    if (curVS) {
        TR9_VS_KEY vk;
        memset(&vk, 0, sizeof(vk));
        vk.hasPosT = curDecl->hasPosT;
        vk.psInMask = curPS ? curPS->sh.psInLinkMask : 0;
        for (UINT i = 0; i < curVS->nCache; ++i) {
            if (memcmp(&curVS->cache[i].key, &vk, sizeof(vk)) == 0) {
                vsId = curVS->cache[i].id; sigDxbc = curVS->cache[i].dxbc;
                cbSig = curVS->cache[i].cbDxbc; sigHash = curVS->cache[i].sigHash;
                break;
            }
        }
        if (!vsId) {
            SIZE_T cb = 0;
            void *dxbc = tr9_compile_shader_dxbc_parsed(&curVS->sh, &vk, NULL, &cb, NULL);
            if (!dxbc || !npt11_create_vs(&npt, dxbc, (ULONG)cb, &vsId)) {
                if (dxbc) HeapFree(GetProcessHeap(), 0, dxbc);
                return FALSE;
            }
            sigDxbc = dxbc; cbSig = cb;
            sigHash = tr9_fnv1a(dxbc, cb < 512 ? cb : 512) ^ curVS->sh.hash;
            if (curVS->nCache < 8) {
                curVS->cache[curVS->nCache].key = vk;
                curVS->cache[curVS->nCache].id = vsId;
                curVS->cache[curVS->nCache].sigHash = sigHash;
                curVS->cache[curVS->nCache].dxbc = dxbc;
                curVS->cache[curVS->nCache].cbDxbc = cb;
                ++curVS->nCache;
            }
        }
        progVS = &curVS->sh;
        npt11_update_subresource(&npt, cbVSFloat, vsConstF, sizeof(vsConstF));
        FLOAT vsMisc[8 * 4];
        memset(vsMisc, 0, sizeof(vsMisc));
        vsMisc[0] = 1.0f / (ffState.viewport.Width ? (FLOAT)ffState.viewport.Width : 1.0f);
        vsMisc[1] = -1.0f / (ffState.viewport.Height ? (FLOAT)ffState.viewport.Height : 1.0f);
        npt11_update_subresource(&npt, cbVSMisc, vsMisc, sizeof(vsMisc));
        npt11_vs_set_cb(&npt, 0, cbVSFloat);
        npt11_vs_set_cb(&npt, 1, cbIntBool);
        npt11_vs_set_cb(&npt, 2, cbVSMisc);
    } else {
        TR9_FF_VS_KEY vk;
        memset(&vk, 0, sizeof(vk));
        vk.hasPosT = curDecl->hasPosT;
        for (UINT i = 0; i < curDecl->count; ++i) {
            if (curDecl->elems[i].Usage == D3DDECLUSAGE_NORMAL) vk.hasNormal = TRUE;
            else if (curDecl->elems[i].Usage == D3DDECLUSAGE_COLOR && curDecl->elems[i].UsageIndex == 0) vk.hasDiffuse = TRUE;
            else if (curDecl->elems[i].Usage == D3DDECLUSAGE_COLOR && curDecl->elems[i].UsageIndex == 1) vk.hasSpecular = TRUE;
        }
        vk.lighting = ffState.rs[D3DRS_LIGHTING] ? TRUE : FALSE;
        vk.colorVertex = ffState.rs[D3DRS_COLORVERTEX] ? TRUE : FALSE;
        vk.diffuseSrc = (UCHAR)ffState.rs[D3DRS_DIFFUSEMATERIALSOURCE];
        vk.specularSrc = (UCHAR)ffState.rs[D3DRS_SPECULARMATERIALSOURCE];
        vk.ambientSrc = (UCHAR)ffState.rs[D3DRS_AMBIENTMATERIALSOURCE];
        vk.emissiveSrc = (UCHAR)ffState.rs[D3DRS_EMISSIVEMATERIALSOURCE];
        for (UINT i = 0; i < nFfVs; ++i) {
            if (memcmp(&ffVsCache[i].key, &vk, sizeof(vk)) == 0) {
                vsId = ffVsCache[i].id; sigDxbc = ffVsCache[i].dxbc;
                cbSig = ffVsCache[i].cbDxbc; sigHash = ffVsCache[i].sigHash;
                break;
            }
        }
        if (!vsId) {
            SIZE_T cb = 0;
            void *dxbc = tr9_test_compile_ff_dxbc(FALSE, &vk, NULL, &cb);
            if (!dxbc || !npt11_create_vs(&npt, dxbc, (ULONG)cb, &vsId)) {
                if (dxbc) HeapFree(GetProcessHeap(), 0, dxbc);
                return FALSE;
            }
            sigDxbc = dxbc; cbSig = cb;
            sigHash = tr9_fnv1a(dxbc, cb < 512 ? cb : 512);
            if (nFfVs < 16) {
                ffVsCache[nFfVs].key = vk; ffVsCache[nFfVs].id = vsId;
                ffVsCache[nFfVs].sigHash = sigHash; ffVsCache[nFfVs].dxbc = dxbc;
                ffVsCache[nFfVs].cbDxbc = cb; ++nFfVs;
            }
        }
        FLOAT ffBuf[128 * 4];
        tr9_ff_fill_vs_constants(&ffState, &vk, ffBuf, 128);
        npt11_update_subresource(&npt, cbFFVS, ffBuf, sizeof(ffBuf));
        npt11_vs_set_cb(&npt, 0, cbFFVS);
    }

    /* 2. Pixel shader (programmable via Triton shader translator, or FF) */
    if (curPS) {
        TR9_PS_KEY pk;
        memset(&pk, 0, sizeof(pk));
        pk.alphaFunc = ffState.rs[D3DRS_ALPHATESTENABLE] ? (UCHAR)ffState.rs[D3DRS_ALPHAFUNC] : (UCHAR)D3DCMP_ALWAYS;
        pk.shadeMode = D3DSHADE_GOURAUD;
        pk.rtMask = 1;
        for (UINT i = 0; i < curPS->nCache; ++i) {
            if (memcmp(&curPS->cache[i].key, &pk, sizeof(pk)) == 0) {
                psId = curPS->cache[i].id; break;
            }
        }
        if (!psId) {
            SIZE_T cb = 0;
            void *dxbc = tr9_compile_shader_dxbc_parsed(&curPS->sh, NULL, &pk, &cb, NULL);
            if (!dxbc) return FALSE;
            BOOL okPs = npt11_create_ps(&npt, dxbc, (ULONG)cb, &psId);
            HeapFree(GetProcessHeap(), 0, dxbc);
            if (!okPs) return FALSE;
            if (curPS->nCache < 8) {
                curPS->cache[curPS->nCache].key = pk; curPS->cache[curPS->nCache].id = psId; ++curPS->nCache;
            }
        }
        npt11_update_subresource(&npt, cbPSFloat, psConstF, sizeof(psConstF));
        npt11_ps_set_cb(&npt, 0, cbPSFloat);
        npt11_ps_set_cb(&npt, 1, cbIntBool);
        npt11_ps_set_cb(&npt, 2, cbPSMisc);
    } else {
        TR9_FF_PS_KEY pk;
        memset(&pk, 0, sizeof(pk));
        pk.numStages = 0;
        pk.alphaFunc = D3DCMP_ALWAYS;
        pk.hasDiffuse = TRUE;
        for (UINT i = 0; i < nFfPs; ++i) {
            if (memcmp(&ffPsCache[i].key, &pk, sizeof(pk)) == 0) { psId = ffPsCache[i].id; break; }
        }
        if (!psId) {
            SIZE_T cb = 0;
            void *dxbc = tr9_test_compile_ff_dxbc(TRUE, NULL, &pk, &cb);
            if (!dxbc) return FALSE;
            BOOL okPs = npt11_create_ps(&npt, dxbc, (ULONG)cb, &psId);
            HeapFree(GetProcessHeap(), 0, dxbc);
            if (!okPs) return FALSE;
            if (nFfPs < 16) { ffPsCache[nFfPs].key = pk; ffPsCache[nFfPs].id = psId; ++nFfPs; }
        }
        npt11_ps_set_cb(&npt, 2, cbPSMisc);
    }

    ULONGLONG ilId = GetInputLayout(sigDxbc, cbSig, sigHash, progVS);
    if (!ilId) return FALSE;

    NPT11_VIEWPORT vp;
    vp.top_left_x = (float)ffState.viewport.X;
    vp.top_left_y = (float)ffState.viewport.Y;
    vp.width = (float)ffState.viewport.Width;
    vp.height = (float)ffState.viewport.Height;
    vp.min_depth = ffState.viewport.MinZ;
    vp.max_depth = ffState.viewport.MaxZ;

    npt11_om_set_rt(&npt, rtv, dsv);
    npt11_rs_set_state(&npt, GetRsState());
    npt11_om_set_ds(&npt, GetDsState(), ffState.rs[D3DRS_STENCILREF]);
    float bf[4] = { 1.0f, 1.0f, 1.0f, 1.0f };
    npt11_om_set_blend(&npt, GetBlendState(), bf, 0xFFFFFFFFUL);
    npt11_rs_set_viewport(&npt, &vp);
    npt11_ia_set_il(&npt, ilId);
    npt11_vs_set_shader(&npt, vsId);
    npt11_ps_set_shader(&npt, psId);
    return TRUE;
}

STDMETHODIMP XpD3D9Device::Clear(DWORD, const D3DRECT *, DWORD Flags, D3DCOLOR Color, float Z, DWORD Stencil) {
    if (!ok) return D3DERR_DEVICELOST;
    if (Flags & D3DCLEAR_TARGET) {
        float rgba[4];
        tr9_color_to_float4(Color, rgba);
        npt11_clear_rtv(&npt, rtv, rgba);
    }
    if (dsv && (Flags & (D3DCLEAR_ZBUFFER | D3DCLEAR_STENCIL))) {
        ULONG f = 0;
        if (Flags & D3DCLEAR_ZBUFFER) f |= NPT11_CLEAR_DEPTH;
        if (Flags & D3DCLEAR_STENCIL) f |= NPT11_CLEAR_STENCIL;
        npt11_clear_dsv(&npt, dsv, f, Z, Stencil);
    }
    return D3D_OK;
}

STDMETHODIMP XpD3D9Device::DrawPrimitive(D3DPRIMITIVETYPE pt, UINT startV, UINT primCount) {
    if (!curVB || !primCount) return D3DERR_INVALIDCALL;
    if (curVB->dirty) {
        npt11_update_subresource(&npt, curVB->id, curVB->shadow, curVB->length);
        curVB->dirty = FALSE;
    }
    if (!PrepareDraw()) return D3DERR_INVALIDCALL;
    npt11_ia_set_vb(&npt, 0, curVB->id, curVBStride, curVBOffset);
    npt11_ia_set_topology(&npt, map_topology(pt));
    npt11_draw(&npt, prim_vert_count(pt, primCount), startV);
    return D3D_OK;
}

STDMETHODIMP XpD3D9Device::DrawIndexedPrimitive(D3DPRIMITIVETYPE pt, INT baseV, UINT, UINT, UINT startI, UINT primCount) {
    if (!curVB || !curIB || !primCount) return D3DERR_INVALIDCALL;
    if (curVB->dirty) { npt11_update_subresource(&npt, curVB->id, curVB->shadow, curVB->length); curVB->dirty = FALSE; }
    if (curIB->dirty) { npt11_update_subresource(&npt, curIB->id, curIB->shadow, curIB->length); curIB->dirty = FALSE; }
    if (!PrepareDraw()) return D3DERR_INVALIDCALL;
    npt11_ia_set_vb(&npt, 0, curVB->id, curVBStride, curVBOffset);
    npt11_ia_set_ib(&npt, curIB->id, (curIB->fmt == D3DFMT_INDEX32) ? NPT11_DXGI_R32_UINT : NPT11_DXGI_R16_UINT, 0);
    npt11_ia_set_topology(&npt, map_topology(pt));
    npt11_draw_indexed(&npt, prim_vert_count(pt, primCount), startI, baseV);
    return D3D_OK;
}

STDMETHODIMP XpD3D9Device::DrawPrimitiveUP(D3DPRIMITIVETYPE pt, UINT primCount, const void *pVerts, UINT stride) {
    UINT vc = prim_vert_count(pt, primCount);
    ULONG bytes = vc * stride;
    if (!pVerts || !vc || !stride || bytes > 49152UL) return D3DERR_INVALIDCALL;
    if (!npt11_update_subresource(&npt, upVB, pVerts, bytes)) return D3DERR_INVALIDCALL;
    if (!PrepareDraw()) return D3DERR_INVALIDCALL;
    npt11_ia_set_vb(&npt, 0, upVB, stride, 0);
    npt11_ia_set_topology(&npt, map_topology(pt));
    npt11_draw(&npt, vc, 0);
    return D3D_OK;
}

STDMETHODIMP XpD3D9Device::DrawIndexedPrimitiveUP(D3DPRIMITIVETYPE pt, UINT, UINT numV, UINT primCount,
                                                  const void *pIdx, D3DFORMAT idxFmt, const void *pVerts, UINT stride) {
    UINT ic = prim_vert_count(pt, primCount);
    ULONG vbytes = numV * stride;
    ULONG ibytes = ic * ((idxFmt == D3DFMT_INDEX32) ? 4u : 2u);
    if (!pVerts || !pIdx || !ic || !vbytes || vbytes > 49152UL || ibytes > 32768UL) return D3DERR_INVALIDCALL;
    if (!npt11_update_subresource(&npt, upVB, pVerts, vbytes)) return D3DERR_INVALIDCALL;
    if (!npt11_update_subresource(&npt, upIB, pIdx, ibytes)) return D3DERR_INVALIDCALL;
    if (!PrepareDraw()) return D3DERR_INVALIDCALL;
    npt11_ia_set_vb(&npt, 0, upVB, stride, 0);
    npt11_ia_set_ib(&npt, upIB, (idxFmt == D3DFMT_INDEX32) ? NPT11_DXGI_R32_UINT : NPT11_DXGI_R16_UINT, 0);
    npt11_ia_set_topology(&npt, map_topology(pt));
    npt11_draw_indexed(&npt, ic, 0, 0);
    return D3D_OK;
}

BOOL XpD3D9Device::ReadbackBackbuffer() {
    if (!ok) return FALSE;
    npt11_copy_resource(&npt, stgTex, rtTex);
    npt11_flush(&npt);
    ULONG pitch = 0;
    return npt11_map_read_tex2d(&npt, stgTex, width, height, lastFrame, &pitch);
}

STDMETHODIMP XpD3D9Device::Present(const RECT *, const RECT *, HWND hDest, const RGNDATA *) {
    if (!ReadbackBackbuffer()) return D3DERR_DEVICELOST;
    HWND target = hDest ? hDest : hwnd;
    if (target && IsWindow(target)) {
        HDC hdc = GetDC(target);
        if (hdc) {
            RECT rc;
            GetClientRect(target, &rc);
            int dw = rc.right - rc.left, dh = rc.bottom - rc.top;
            if (dw <= 0) dw = (int)width;
            if (dh <= 0) dh = (int)height;
            BITMAPINFO bmi;
            memset(&bmi, 0, sizeof(bmi));
            bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
            bmi.bmiHeader.biWidth = (LONG)width;
            bmi.bmiHeader.biHeight = -(LONG)height;
            bmi.bmiHeader.biPlanes = 1;
            bmi.bmiHeader.biBitCount = 32;
            bmi.bmiHeader.biCompression = BI_RGB;
            StretchDIBits(hdc, 0, 0, dw, dh, 0, 0, (int)width, (int)height,
                          lastFrame, &bmi, DIB_RGB_COLORS, SRCCOPY);
            ReleaseDC(target, hdc);
        }
    }
    return D3D_OK;
}

/* ---- IDirect3D9 ---- */
class XpD3D9 : public IDirect3D9 {
public:
    LONG refs;
    XpD3D9() : refs(1) {}
    STDMETHOD(QueryInterface)(REFIID riid, void **ppv) {
        if (!ppv) return E_POINTER;
        if (riid == IID_IUnknown || riid == IID_IDirect3D9) {
            *ppv = this; AddRef(); return S_OK;
        }
        *ppv = NULL; return E_NOINTERFACE;
    }
    STDMETHOD_(ULONG, AddRef)() { return (ULONG)InterlockedIncrement(&refs); }
    STDMETHOD_(ULONG, Release)() {
        LONG r = InterlockedDecrement(&refs);
        if (!r) delete this;
        return (ULONG)r;
    }
    STDMETHOD(RegisterSoftwareDevice)(void *) { return D3D_OK; }
    STDMETHOD_(UINT, GetAdapterCount)() { return 1; }
    STDMETHOD(GetAdapterIdentifier)(UINT, DWORD, D3DADAPTER_IDENTIFIER9 *pId) {
        if (!pId) return D3DERR_INVALIDCALL;
        memset(pId, 0, sizeof(*pId));
        lstrcpynA(pId->Driver, "xpnpt.sys", sizeof(pId->Driver));
        lstrcpynA(pId->Description, "Virtual Aero Glass XP Neptune (DXMT/Metal)", sizeof(pId->Description));
        lstrcpynA(pId->DeviceName, "\\\\.\\DISPLAY1", sizeof(pId->DeviceName));
        pId->VendorId = 0x1AF4; pId->DeviceId = 0x1050;
        return D3D_OK;
    }
    STDMETHOD_(UINT, GetAdapterModeCount)(UINT, D3DFORMAT) { return 1; }
    STDMETHOD(EnumAdapterModes)(UINT, D3DFORMAT fmt, UINT idx, D3DDISPLAYMODE *pMode) {
        if (idx > 0 || !pMode) return D3DERR_INVALIDCALL;
        pMode->Width = (UINT)GetSystemMetrics(SM_CXSCREEN);
        pMode->Height = (UINT)GetSystemMetrics(SM_CYSCREEN);
        pMode->RefreshRate = 60;
        pMode->Format = fmt;
        return D3D_OK;
    }
    STDMETHOD(GetAdapterDisplayMode)(UINT, D3DDISPLAYMODE *pMode) {
        if (!pMode) return D3DERR_INVALIDCALL;
        pMode->Width = (UINT)GetSystemMetrics(SM_CXSCREEN);
        pMode->Height = (UINT)GetSystemMetrics(SM_CYSCREEN);
        pMode->RefreshRate = 60;
        pMode->Format = D3DFMT_X8R8G8B8;
        return D3D_OK;
    }
    STDMETHOD(CheckDeviceType)(UINT, D3DDEVTYPE, D3DFORMAT, D3DFORMAT, BOOL) { return D3D_OK; }
    STDMETHOD(CheckDeviceFormat)(UINT, D3DDEVTYPE, D3DFORMAT, DWORD, D3DRESOURCETYPE, D3DFORMAT) { return D3D_OK; }
    STDMETHOD(CheckDeviceMultiSampleType)(UINT, D3DDEVTYPE, D3DFORMAT, BOOL, D3DMULTISAMPLE_TYPE ms, DWORD *pQ) {
        if (pQ) *pQ = 1;
        return (ms == D3DMULTISAMPLE_NONE) ? D3D_OK : D3DERR_NOTAVAILABLE;
    }
    STDMETHOD(CheckDepthStencilMatch)(UINT, D3DDEVTYPE, D3DFORMAT, D3DFORMAT, D3DFORMAT) { return D3D_OK; }
    STDMETHOD(CheckDeviceFormatConversion)(UINT, D3DDEVTYPE, D3DFORMAT, D3DFORMAT) { return D3D_OK; }
    STDMETHOD(GetDeviceCaps)(UINT, D3DDEVTYPE, D3DCAPS9 *c) {
        if (!c) return D3DERR_INVALIDCALL;
        memset(c, 0, sizeof(*c));
        c->DeviceType = D3DDEVTYPE_HAL;
        c->DevCaps = D3DDEVCAPS_HWTRANSFORMANDLIGHT | D3DDEVCAPS_HWRASTERIZATION;
        c->PrimitiveMiscCaps = D3DPMISCCAPS_CULLNONE | D3DPMISCCAPS_CULLCW | D3DPMISCCAPS_CULLCCW;
        c->MaxTextureWidth = c->MaxTextureHeight = 4096;
        c->MaxPrimitiveCount = 0xFFFFFu;
        c->MaxVertexIndex = 0xFFFFFu;
        c->MaxSimultaneousTextures = 8;
        c->MaxActiveLights = 8;
        c->VertexShaderVersion = D3DVS_VERSION(3, 0);
        c->PixelShaderVersion = D3DPS_VERSION(3, 0);
        return D3D_OK;
    }
    STDMETHOD_(HMONITOR, GetAdapterMonitor)(UINT) { return MonitorFromWindow(GetDesktopWindow(), MONITOR_DEFAULTTOPRIMARY); }
    STDMETHOD(CreateDevice)(UINT, D3DDEVTYPE, HWND hFocus, DWORD, D3DPRESENT_PARAMETERS *pp, IDirect3DDevice9 **ppDev) {
        if (!ppDev) return D3DERR_INVALIDCALL;
        XpD3D9Device *dev = new XpD3D9Device(hFocus, pp);
        if (!dev->ok) { delete dev; return D3DERR_NOTAVAILABLE; }
        *ppDev = dev;
        return D3D_OK;
    }
};

extern "C" IDirect3D9 * WINAPI Direct3DCreate9(UINT)
{
    return new XpD3D9();
}
