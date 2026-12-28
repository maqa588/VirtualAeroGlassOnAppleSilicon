/* SPDX-License-Identifier: MIT */
/* Native XPDM DirectDraw HAL + AGP nonlocal heap + D3D DP2 HAL for vagdisp.dll.
 * Strict C89, zero CRT, win32k.sys kernel mode. */
#include <windows.h>
#include <winddi.h>
#include <ddrawi.h>
#include <initguid.h>
#include <ddrawint.h>
#include <d3dnthal.h>
#include <ntddvdeo.h>


typedef struct {
    HANDLE miniport; HDEV device; VIDEO_MODE_INFORMATION mode;
    HPALETTE palette; HSURF surface; VIDEO_MEMORY_INFORMATION memory;
    BOOL hardwarePointer;
} VAG_PDEV_DD;

typedef struct {
    DWORD dwReserved;
    DWORD dwMagic;
    DWORD dwType;
    DWORD dwExpectedSize;
} VAG_GDI2;

#ifndef D3DGDI2_MAGIC
#define D3DGDI2_MAGIC 0xFFFFFFFFUL
#endif
#ifndef D3DGDI2_TYPE_GETD3DCAPS8
#define D3DGDI2_TYPE_GETD3DCAPS8 0x00000001UL
#endif
#ifndef D3DGDI2_TYPE_GETD3DCAPS9
#define D3DGDI2_TYPE_GETD3DCAPS9 0x00000010UL
#endif
#ifndef D3DGDI2_TYPE_GETDDIVERSION
#define D3DGDI2_TYPE_GETDDIVERSION 0x00000017UL
#endif

#define VAG_AGP_HEAP_SIZE (64UL * 1024UL * 1024UL)
#define VAG_MAX_D3D_CTX 16

static BOOL g_ctxUsed[VAG_MAX_D3D_CTX];
static PVOID g_parseUnknown = NULL;
static ULONG g_localFree = 64UL * 1024UL * 1024UL;
static ULONG g_localTotal = 64UL * 1024UL * 1024UL;
static ULONG g_agpTotal = VAG_AGP_HEAP_SIZE;

static BOOL GuidEq(const GUID *a, const GUID *b)
{
    const ULONG *x = (const ULONG *)a;
    const ULONG *y = (const ULONG *)b;
    return x[0] == y[0] && x[1] == y[1] && x[2] == y[2] && x[3] == y[3];
}

static VOID ZeroBytes(PVOID buf, SIZE_T len)
{
    volatile UCHAR *p = (volatile UCHAR *)buf;
    while (len--) *p++ = 0;
}

static VOID CopyBytesDD(PVOID dst, const VOID *src, SIZE_T len)
{
    volatile UCHAR *d = (volatile UCHAR *)dst;
    const UCHAR *s = (const UCHAR *)src;
    while (len--) *d++ = *s++;
}

/* ---- DirectDraw Core Callbacks ---- */

static DWORD APIENTRY VagDD_CanCreateSurface(PDD_CANCREATESURFACEDATA d)
{
    if (!d) return DDHAL_DRIVER_NOTHANDLED;
    d->ddRVal = DD_OK;
    return DDHAL_DRIVER_HANDLED;
}

static DWORD APIENTRY VagDD_CreateSurface(PDD_CREATESURFACEDATA d)
{
    if (!d) return DDHAL_DRIVER_NOTHANDLED;
    d->ddRVal = DD_OK;
    return DDHAL_DRIVER_HANDLED;
}

static DWORD APIENTRY VagDD_DestroySurface(PDD_DESTROYSURFACEDATA d)
{
    if (!d) return DDHAL_DRIVER_NOTHANDLED;
    d->ddRVal = DD_OK;
    return DDHAL_DRIVER_HANDLED;
}

static DWORD APIENTRY VagDD_Lock(PDD_LOCKDATA d)
{
    if (!d || !d->lpDDSurface || !d->lpDDSurface->lpGbl) return DDHAL_DRIVER_NOTHANDLED;
    d->lpSurfData = (LPVOID)d->lpDDSurface->lpGbl->fpVidMem;
    d->ddRVal = DD_OK;
    return DDHAL_DRIVER_HANDLED;
}

static DWORD APIENTRY VagDD_Unlock(PDD_UNLOCKDATA d)
{
    if (!d) return DDHAL_DRIVER_NOTHANDLED;
    d->ddRVal = DD_OK;
    return DDHAL_DRIVER_HANDLED;
}

static DWORD APIENTRY VagDD_Blt(PDD_BLTDATA d)
{
    PDD_SURFACE_GLOBAL dstGbl, srcGbl;
    LONG dstX, dstY, dstW, dstH, row;
    ULONG bpp;
    UCHAR *dstBase;

    if (!d || !d->lpDDDestSurface || !d->lpDDDestSurface->lpGbl) return DDHAL_DRIVER_NOTHANDLED;
    dstGbl = d->lpDDDestSurface->lpGbl;
    bpp = dstGbl->ddpfSurface.dwRGBBitCount ? dstGbl->ddpfSurface.dwRGBBitCount : 32;
    if (bpp != 16 && bpp != 32) {
        d->ddRVal = DDERR_UNSUPPORTED;
        return DDHAL_DRIVER_HANDLED;
    }
    dstX = d->rDest.left;
    dstY = d->rDest.top;
    dstW = d->rDest.right - d->rDest.left;
    dstH = d->rDest.bottom - d->rDest.top;
    if (dstW <= 0 || dstH <= 0 || dstX < 0 || dstY < 0 ||
        (ULONG)(dstX + dstW) > dstGbl->wWidth ||
        (ULONG)(dstY + dstH) > dstGbl->wHeight) {
        d->ddRVal = DD_OK;
        return DDHAL_DRIVER_HANDLED;
    }
    dstBase = (UCHAR *)dstGbl->fpVidMem;
    if (!dstBase) {
        d->ddRVal = DD_OK;
        return DDHAL_DRIVER_HANDLED;
    }
    if (d->dwFlags & DDBLT_COLORFILL) {
        DWORD fill = d->bltFX.dwFillColor;
        LONG x;
        for (row = 0; row < dstH; ++row) {
            UCHAR *p = dstBase + (dstY + row) * dstGbl->lPitch + dstX * (LONG)(bpp / 8);
            if (bpp == 32) {
                ULONG *p32 = (ULONG *)p;
                for (x = 0; x < dstW; ++x) p32[x] = fill;
            } else {
                USHORT *p16 = (USHORT *)p;
                for (x = 0; x < dstW; ++x) p16[x] = (USHORT)fill;
            }
        }
        d->ddRVal = DD_OK;
        return DDHAL_DRIVER_HANDLED;
    }
    if (d->lpDDSrcSurface && d->lpDDSrcSurface->lpGbl && d->lpDDSrcSurface->lpGbl->fpVidMem) {
        LONG srcW = d->rSrc.right - d->rSrc.left;
        LONG srcH = d->rSrc.bottom - d->rSrc.top;
        srcGbl = d->lpDDSrcSurface->lpGbl;
        if (srcW == dstW && srcH == dstH && !(d->dwFlags & (DDBLT_KEYSRC | DDBLT_KEYDEST))) {
            ULONG copyBytes = (ULONG)dstW * (bpp / 8);
            for (row = 0; row < dstH; ++row) {
                volatile UCHAR *out = dstBase + (dstY + row) * dstGbl->lPitch + dstX * (LONG)(bpp / 8);
                const UCHAR *in = (const UCHAR *)srcGbl->fpVidMem +
                                  (d->rSrc.top + row) * srcGbl->lPitch + d->rSrc.left * (LONG)(bpp / 8);
                ULONG i;
                for (i = 0; i < copyBytes; ++i) out[i] = in[i];
            }
            d->ddRVal = DD_OK;
            return DDHAL_DRIVER_HANDLED;
        }
    }
    return DDHAL_DRIVER_NOTHANDLED;
}

static DWORD APIENTRY VagDD_Flip(PDD_FLIPDATA d)
{
    if (!d) return DDHAL_DRIVER_NOTHANDLED;
    d->ddRVal = DD_OK;
    return DDHAL_DRIVER_HANDLED;
}

static DWORD APIENTRY VagDD_GetBltStatus(PDD_GETBLTSTATUSDATA d)
{
    if (!d) return DDHAL_DRIVER_NOTHANDLED;
    d->ddRVal = DD_OK;
    return DDHAL_DRIVER_HANDLED;
}

static DWORD APIENTRY VagDD_GetFlipStatus(PDD_GETFLIPSTATUSDATA d)
{
    if (!d) return DDHAL_DRIVER_NOTHANDLED;
    d->ddRVal = DD_OK;
    return DDHAL_DRIVER_HANDLED;
}

static DWORD APIENTRY VagDD_MapMemory(PDD_MAPMEMORYDATA d)
{
    if (!d) return DDHAL_DRIVER_NOTHANDLED;
    d->ddRVal = DD_OK;
    return DDHAL_DRIVER_HANDLED;
}

static DWORD APIENTRY VagDD_WaitForVerticalBlank(PDD_WAITFORVERTICALBLANKDATA d)
{
    if (!d) return DDHAL_DRIVER_NOTHANDLED;
    d->bIsInVB = TRUE;
    d->ddRVal = DD_OK;
    return DDHAL_DRIVER_HANDLED;
}

static DWORD APIENTRY VagDD_GetScanLine(PDD_GETSCANLINEDATA d)
{
    if (!d) return DDHAL_DRIVER_NOTHANDLED;
    d->dwScanLine = 0;
    d->ddRVal = DD_OK;
    return DDHAL_DRIVER_HANDLED;
}

static DWORD APIENTRY VagDD_GetAvailDriverMemory(PDD_GETAVAILDRIVERMEMORYDATA d)
{
    if (!d) return DDHAL_DRIVER_NOTHANDLED;
    if (d->DDSCaps.dwCaps & DDSCAPS_NONLOCALVIDMEM) {
        d->dwTotal = g_agpTotal;
        d->dwFree = g_agpTotal;
    } else {
        d->dwTotal = g_localTotal;
        d->dwFree = g_localFree;
    }
    d->ddRVal = DD_OK;
    return DDHAL_DRIVER_HANDLED;
}

static DWORD APIENTRY VagDD_FreeDriverMemory(PDD_FREEDRIVERMEMORYDATA d)
{
    if (!d) return DDHAL_DRIVER_NOTHANDLED;
    d->ddRVal = DDERR_OUTOFMEMORY;
    return DDHAL_DRIVER_HANDLED;
}

static DWORD APIENTRY VagDD_SetExclusiveMode(PDD_SETEXCLUSIVEMODEDATA d)
{
    if (!d) return DDHAL_DRIVER_NOTHANDLED;
    d->ddRVal = DD_OK;
    return DDHAL_DRIVER_HANDLED;
}

static DWORD APIENTRY VagDD_FlipToGDISurface(PDD_FLIPTOGDISURFACEDATA d)
{
    if (!d) return DDHAL_DRIVER_NOTHANDLED;
    d->ddRVal = DD_OK;
    return DDHAL_DRIVER_HANDLED;
}

static DWORD APIENTRY VagDD_CreateSurfaceEx(PDD_CREATESURFACEEXDATA d)
{
    if (!d) return DDHAL_DRIVER_NOTHANDLED;
    d->ddRVal = DD_OK;
    return DDHAL_DRIVER_HANDLED;
}

static DWORD APIENTRY VagDD_DestroyDDLocal(PDD_DESTROYDDLOCALDATA d)
{
    if (!d) return DDHAL_DRIVER_NOTHANDLED;
    d->ddRVal = DD_OK;
    return DDHAL_DRIVER_HANDLED;
}

static DWORD APIENTRY VagDD_GetDriverState(PDD_GETDRIVERSTATEDATA d)
{
    if (!d) return DDHAL_DRIVER_NOTHANDLED;
    d->ddRVal = DD_OK;
    return DDHAL_DRIVER_HANDLED;
}

/* ---- Direct3D HAL / DP2 Callbacks ---- */

static DWORD APIENTRY VagD3D_ContextCreate(LPD3DNTHAL_CONTEXTCREATEDATA d)
{
    ULONG i;
    if (!d) return DDHAL_DRIVER_NOTHANDLED;
    for (i = 0; i < VAG_MAX_D3D_CTX; ++i) {
        if (!g_ctxUsed[i]) {
            g_ctxUsed[i] = TRUE;
            d->dwhContext = (ULONG_PTR)(i + 1);
            d->ddrval = DD_OK;
            return DDHAL_DRIVER_HANDLED;
        }
    }
    d->ddrval = DDERR_OUTOFMEMORY;
    return DDHAL_DRIVER_HANDLED;
}

static DWORD APIENTRY VagD3D_ContextDestroy(LPD3DNTHAL_CONTEXTDESTROYDATA d)
{
    if (!d) return DDHAL_DRIVER_NOTHANDLED;
    if (d->dwhContext >= 1 && d->dwhContext <= VAG_MAX_D3D_CTX) {
        g_ctxUsed[d->dwhContext - 1] = FALSE;
    }
    d->ddrval = DD_OK;
    return DDHAL_DRIVER_HANDLED;
}

static DWORD APIENTRY VagD3D_ValidateTextureStageState(LPD3DNTHAL_VALIDATETEXTURESTAGESTATEDATA d)
{
    if (!d) return DDHAL_DRIVER_NOTHANDLED;
    d->dwNumPasses = 1;
    d->ddrval = DD_OK;
    return DDHAL_DRIVER_HANDLED;
}

static DWORD APIENTRY VagD3D_DrawPrimitives2(LPD3DNTHAL_DRAWPRIMITIVES2DATA d)
{
    if (!d) return DDHAL_DRIVER_NOTHANDLED;
    d->dwErrorOffset = 0;
    d->ddrval = DD_OK;
    return DDHAL_DRIVER_HANDLED;
}

static D3DNTHAL_CALLBACKS g_d3dCallbacks = {
    sizeof(D3DNTHAL_CALLBACKS),
    VagD3D_ContextCreate,
    VagD3D_ContextDestroy
};

static D3DNTHAL_GLOBALDRIVERDATA g_d3dGlobal;

static VOID InitD3DGlobalData(VOID)
{
    ZeroBytes(&g_d3dGlobal, sizeof(g_d3dGlobal));
    g_d3dGlobal.dwSize = sizeof(g_d3dGlobal);
    g_d3dGlobal.hwCaps.dwSize = sizeof(D3DNTHALDEVICEDESC_V1);
    g_d3dGlobal.hwCaps.dwFlags = D3DDD_COLORMODEL | D3DDD_DEVCAPS |
                                 D3DDD_TRANSFORMCAPS | D3DDD_LIGHTINGCAPS |
                                 D3DDD_BCLIPPING | D3DDD_LINECAPS |
                                 D3DDD_TRICAPS | D3DDD_DEVICERENDERBITDEPTH |
                                 D3DDD_DEVICEZBUFFERBITDEPTH | D3DDD_MAXVERTEXCOUNT;
    g_d3dGlobal.hwCaps.dcmColorModel = D3DCOLOR_RGB;
    g_d3dGlobal.hwCaps.dwDevCaps = D3DDEVCAPS_EXECUTESYSTEMMEMORY |
                                   D3DDEVCAPS_EXECUTEVIDEOMEMORY |
                                   D3DDEVCAPS_TLVERTEXSYSTEMMEMORY |
                                   D3DDEVCAPS_TLVERTEXVIDEOMEMORY |
                                   D3DDEVCAPS_TEXTURESYSTEMMEMORY |
                                   D3DDEVCAPS_TEXTUREVIDEOMEMORY |
                                   D3DDEVCAPS_DRAWPRIMTLVERTEX |
                                   D3DDEVCAPS_HWRASTERIZATION |
                                   D3DDEVCAPS_HWTRANSFORMANDLIGHT |
                                   DDCAPS2_NONLOCALVIDMEM |
                               DDCAPS2_NONLOCALVIDMEMCAPS;
    g_d3dGlobal.hwCaps.dwDeviceRenderBitDepth = DDBD_16 | DDBD_32;
    g_d3dGlobal.hwCaps.dwDeviceZBufferBitDepth = DDBD_16 | DDBD_24 | DDBD_32;
    g_d3dGlobal.hwCaps.dwMaxVertexCount = 65536;
    g_d3dGlobal.hwCaps.dpcTriCaps.dwSize = sizeof(D3DPRIMCAPS);
    g_d3dGlobal.hwCaps.dpcTriCaps.dwMiscCaps = D3DPMISCCAPS_CULLNONE |
                                               D3DPMISCCAPS_CULLCW |
                                               D3DPMISCCAPS_CULLCCW;
    g_d3dGlobal.hwCaps.dpcTriCaps.dwRasterCaps = D3DPRASTERCAPS_DITHER |
                                                 D3DPRASTERCAPS_ZTEST |
                                                 D3DPRASTERCAPS_FOGVERTEX |
                                                 D3DPRASTERCAPS_FOGTABLE;
    g_d3dGlobal.hwCaps.dpcTriCaps.dwZCmpCaps = D3DPCMPCAPS_ALWAYS |
                                               D3DPCMPCAPS_LESS |
                                               D3DPCMPCAPS_LESSEQUAL |
                                               D3DPCMPCAPS_EQUAL |
                                               D3DPCMPCAPS_GREATER |
                                               D3DPCMPCAPS_GREATEREQUAL |
                                               D3DPCMPCAPS_NOTEQUAL;
    g_d3dGlobal.hwCaps.dpcTriCaps.dwSrcBlendCaps = D3DPBLENDCAPS_ONE |
                                                   D3DPBLENDCAPS_ZERO |
                                                   D3DPBLENDCAPS_SRCALPHA |
                                                   D3DPBLENDCAPS_INVSRCALPHA;
    g_d3dGlobal.hwCaps.dpcTriCaps.dwDestBlendCaps = D3DPBLENDCAPS_ONE |
                                                    D3DPBLENDCAPS_ZERO |
                                                    D3DPBLENDCAPS_SRCALPHA |
                                                    D3DPBLENDCAPS_INVSRCALPHA;
    g_d3dGlobal.hwCaps.dpcTriCaps.dwTextureCaps = D3DPTEXTURECAPS_PERSPECTIVE |
                                                  D3DPTEXTURECAPS_ALPHA |
                                                  D3DPTEXTURECAPS_TRANSPARENCY;
    g_d3dGlobal.hwCaps.dpcTriCaps.dwTextureFilterCaps = D3DPTFILTERCAPS_NEAREST |
                                                        D3DPTFILTERCAPS_LINEAR |
                                                        D3DPTFILTERCAPS_MIPNEAREST |
                                                        D3DPTFILTERCAPS_MIPLINEAR;
    g_d3dGlobal.hwCaps.dpcTriCaps.dwTextureAddressCaps = D3DPTADDRESSCAPS_WRAP |
                                                         D3DPTADDRESSCAPS_MIRROR |
                                                         D3DPTADDRESSCAPS_CLAMP;
    g_d3dGlobal.hwCaps.dpcLineCaps = g_d3dGlobal.hwCaps.dpcTriCaps;
    g_d3dGlobal.dwNumVertices = 65536;
    g_d3dGlobal.dwNumClipVertices = 0;
    g_d3dGlobal.dwNumTextureFormats = 0;
    g_d3dGlobal.lpTextureFormats = NULL;
}

static DWORD APIENTRY VagDD_GetDriverInfo(PDD_GETDRIVERINFODATA d)
{
    if (!d) return DDHAL_DRIVER_NOTHANDLED;
    d->ddRVal = DDERR_CURRENTLYNOTAVAIL;

    if (GuidEq(&d->guidInfo, &GUID_NonLocalVidMemCaps)) {
        PDD_NONLOCALVIDMEMCAPS caps = (PDD_NONLOCALVIDMEMCAPS)d->lpvData;
        ULONG copyLen = d->dwExpectedSize < sizeof(*caps) ? d->dwExpectedSize : sizeof(*caps);
        if (caps && copyLen >= sizeof(DWORD)) {
            ZeroBytes(caps, copyLen);
            if (copyLen >= sizeof(*caps)) {
                caps->dwSize = sizeof(*caps);
                caps->dwNLVBCaps = DDCAPS_BLT | DDCAPS_BLTCOLORFILL | DDCAPS_CANBLTSYSMEM |
                                   DDCAPS_COLORKEY | DDCAPS_BLTSTRETCH;
                caps->dwNLVBCaps2 = DDCAPS2_NONLOCALVIDMEM;
                caps->dwNLVBCKeyCaps = DDCKEYCAPS_SRCBLT;
                caps->dwNLVBFXCaps = DDFXCAPS_BLTSTRETCHX | DDFXCAPS_BLTSTRETCHY;
            }
            d->dwActualSize = copyLen;
            d->ddRVal = DD_OK;
            return DDHAL_DRIVER_HANDLED;
        }
        return DDHAL_DRIVER_NOTHANDLED;
    }
    if (GuidEq(&d->guidInfo, &GUID_D3DCallbacks3)) {
        D3DNTHAL_CALLBACKS3 *cb3 = (D3DNTHAL_CALLBACKS3 *)d->lpvData;
        if (cb3 && d->dwExpectedSize >= sizeof(*cb3)) {
            ZeroBytes(cb3, sizeof(*cb3));
            cb3->dwSize = sizeof(*cb3);
            cb3->ValidateTextureStageState = VagD3D_ValidateTextureStageState;
            cb3->DrawPrimitives2 = VagD3D_DrawPrimitives2;
            d->dwActualSize = sizeof(*cb3);
            d->ddRVal = DD_OK;
            return DDHAL_DRIVER_HANDLED;
        }
        return DDHAL_DRIVER_NOTHANDLED;
    }
    if (GuidEq(&d->guidInfo, &GUID_D3DExtendedCaps)) {
        D3DNTHAL_D3DEXTENDEDCAPS *ec = (D3DNTHAL_D3DEXTENDEDCAPS *)d->lpvData;
        if (ec && d->dwExpectedSize >= sizeof(*ec)) {
            ZeroBytes(ec, sizeof(*ec));
            ec->dwSize = sizeof(*ec);
            ec->dwMaxTextureWidth = 4096;
            ec->dwMaxTextureHeight = 4096;
            ec->dwMaxTextureRepeat = 8192;
            ec->dwMaxTextureAspectRatio = 4096;
            ec->dwMaxAnisotropy = 16;
            ec->wMaxTextureBlendStages = 8;
            ec->wMaxSimultaneousTextures = 8;
            ec->dwMaxActiveLights = 8;
            d->dwActualSize = sizeof(*ec);
            d->ddRVal = DD_OK;
            return DDHAL_DRIVER_HANDLED;
        }
        return DDHAL_DRIVER_NOTHANDLED;
    }
    if (GuidEq(&d->guidInfo, &GUID_D3DParseUnknownCommandCallback)) {
        g_parseUnknown = d->lpvData;
        d->ddRVal = DD_OK;
        return DDHAL_DRIVER_HANDLED;
    }
    if (GuidEq(&d->guidInfo, &GUID_ZPixelFormats)) {
        if (d->lpvData && d->dwExpectedSize >= sizeof(DWORD) + 2 * sizeof(DDPIXELFORMAT)) {
            DWORD *cnt = (DWORD *)d->lpvData;
            DDPIXELFORMAT *pf = (DDPIXELFORMAT *)((UCHAR *)d->lpvData + sizeof(DWORD));
            *cnt = 2;
            ZeroBytes(pf, 2 * sizeof(DDPIXELFORMAT));
            pf[0].dwSize = sizeof(DDPIXELFORMAT);
            pf[0].dwFlags = DDPF_ZBUFFER;
            pf[0].dwZBufferBitDepth = 16;
            pf[0].dwZBitMask = 0x0000FFFF;
            pf[1].dwSize = sizeof(DDPIXELFORMAT);
            pf[1].dwFlags = DDPF_ZBUFFER | DDPF_STENCILBUFFER;
            pf[1].dwZBufferBitDepth = 32;
            pf[1].dwStencilBitDepth = 8;
            pf[1].dwZBitMask = 0x00FFFFFF;
            pf[1].dwStencilBitMask = 0xFF000000;
            d->dwActualSize = sizeof(DWORD) + 2 * sizeof(DDPIXELFORMAT);
            d->ddRVal = DD_OK;
            return DDHAL_DRIVER_HANDLED;
        }
        return DDHAL_DRIVER_NOTHANDLED;
    }
    if (d->guidInfo.Data1 == 0xf828169cUL && d->lpvData && d->dwExpectedSize >= 16) {
        VAG_GDI2 *g2 = (VAG_GDI2 *)d->lpvData;
        if (g2->dwMagic == D3DGDI2_MAGIC) {
            DWORD sz = g2->dwExpectedSize;
            DWORD *out = (DWORD *)d->lpvData;
            if (g2->dwType == 0x04 /* GETDDIVERSION */ && sz >= 0x18) {
                /* DD_GETDDIVERSIONDATA: gdi2(16), dwDDIVersion, dwHALVersion */
                out[4] = 4; /* DX9_DDI_VERSION */
                out[5] = 0;
                d->dwActualSize = 0x18;
                d->ddRVal = DD_OK;
                return DDHAL_DRIVER_HANDLED;
            }
            if (g2->dwType == 0x10 /* GETD3DCAPS9 */ && sz >= 0x130) {
                ZeroBytes(d->lpvData, 0x130);
                out[0]  = 1;          /* DeviceType = D3DDEVTYPE_HAL */
                out[1]  = 0;          /* AdapterOrdinal */
                out[2]  = 0x00020000; /* Caps: READ_SCANLINE */
                out[3]  = 0x60000000; /* Caps2: FULLSCREENGAMMA | DYNAMICTEXTURES */
                out[4]  = 0x000003A0; /* Caps3 */
                out[5]  = 0x80000001; /* PresentationIntervals: IMMEDIATE | ONE */
                out[6]  = 0x00000001; /* CursorCaps: COLOR */
                out[7]  = 0x0007BBEF; /* DevCaps: HWRAST | HWTNL | TEXVIDMEM | TEXNONLOCAL | ... */
                out[8]  = 0x00000FF2; /* PrimitiveMiscCaps */
                out[9]  = 0x001771BF; /* RasterCaps */
                out[10] = 0x000000FF; /* ZCmpCaps */
                out[11] = 0x00001FFF; /* SrcBlendCaps */
                out[12] = 0x00001FFF; /* DestBlendCaps */
                out[13] = 0x000000FF; /* AlphaCmpCaps */
                out[14] = 0x00084208; /* ShadeCaps */
                out[15] = 0x000008C5; /* TextureCaps */
                out[16] = 0x07030700; /* TextureFilterCaps */
                out[17] = 0x07030700; /* CubeTextureFilterCaps */
                out[18] = 0x07030700; /* VolumeTextureFilterCaps */
                out[19] = 0x0000003F; /* TextureAddressCaps */
                out[20] = 0x0000003F; /* VolumeTextureAddressCaps */
                out[21] = 0x0000001F; /* LineCaps */
                out[22] = 4096;       /* MaxTextureWidth */
                out[23] = 4096;       /* MaxTextureHeight */
                out[24] = 256;        /* MaxVolumeExtent */
                out[25] = 8192;       /* MaxTextureRepeat */
                out[26] = 4096;       /* MaxTextureAspectRatio */
                out[27] = 16;         /* MaxAnisotropy */
                out[28] = 0x4F7FFFFF; /* MaxVertexW (1e10f) */
                out[34] = 0x000000FF; /* StencilCaps */
                out[35] = 0x00100008; /* FVFCaps */
                out[36] = 0x00FFFFFF; /* TextureOpCaps */
                out[37] = 8;          /* MaxTextureBlendStages */
                out[38] = 8;          /* MaxSimultaneousTextures */
                out[39] = 0x000001FF; /* VertexProcessingCaps */
                out[40] = 8;          /* MaxActiveLights */
                out[41] = 4;          /* MaxUserClipPlanes */
                out[42] = 4;          /* MaxVertexBlendMatrices */
                out[43] = 8;          /* MaxVertexBlendMatrixIndex */
                out[44] = 0x42800000; /* MaxPointSize (64.0f) */
                out[45] = 0x000FFFFF; /* MaxPrimitiveCount */
                out[46] = 0x000FFFFF; /* MaxVertexIndex */
                out[47] = 16;         /* MaxStreams */
                out[48] = 256;        /* MaxStreamStride */
                out[49] = 0xFFFE0300; /* VertexShaderVersion 3.0 */
                out[50] = 256;        /* MaxVertexShaderConst */
                out[51] = 0xFFFF0300; /* PixelShaderVersion 3.0 */
                out[52] = 0x477FE000; /* PixelShader1xMaxValue (65504.0f) */
                out[53] = 0x00000001; /* DevCaps2 */
                out[56] = 0;          /* MasterAdapterOrdinal */
                out[57] = 0;          /* AdapterOrdinalInGroup */
                out[58] = 1;          /* NumberOfAdaptersInGroup */
                out[60] = 4;          /* NumSimultaneousRTs */
                d->dwActualSize = 0x130;
                d->ddRVal = DD_OK;
                return DDHAL_DRIVER_HANDLED;
            }
            if (g2->dwType == 0x01 /* GETD3DCAPS8 */ && sz >= 0xd4) {
                ZeroBytes(d->lpvData, 0xd4);
                out[0] = 1;           /* D3DDEVTYPE_HAL */
                out[2] = 0x00020000;
                out[3] = 0x20000000;
                out[5] = 0x80000001;
                out[7] = 0x0007FFFF;  /* DevCaps */
                out[22] = 4096;
                out[23] = 4096;
                out[38] = 8;
                out[39] = 8;
                out[46] = 0x000FFFFF;
                out[47] = 0x000FFFFF;
                out[48] = 16;
                out[49] = 256;
                out[50] = 0xFFFE0101; /* VS 1.1 */
                out[51] = 96;
                out[52] = 0xFFFF0104; /* PS 1.4 */
                d->dwActualSize = 0xd4;
                d->ddRVal = DD_OK;
                return DDHAL_DRIVER_HANDLED;
            }
            if (g2->dwType == 0x02 /* GETFORMATCOUNT */ && sz >= 0x18) {
                out[4] = 4; /* X8R8G8B8, A8R8G8B8, R5G6B5, D24S8 */
                out[5] = 0;
                d->dwActualSize = 0x18;
                d->ddRVal = DD_OK;
                return DDHAL_DRIVER_HANDLED;
            }
            if (g2->dwType == 0x03 /* GETFORMAT */ && sz >= 0x18) {
                DWORD idx = out[4];
                DDPIXELFORMAT *pf = (DDPIXELFORMAT *)(out + 5);
                if (sz >= 0x14 + sizeof(DDPIXELFORMAT)) {
                    ZeroBytes(pf, sizeof(DDPIXELFORMAT));
                    pf->dwSize = sizeof(DDPIXELFORMAT);
                    if (idx == 0) {
                        /* D3DFMT_X8R8G8B8 */
                        pf->dwFlags = 0x00000040 | 0x00800000; /* DDPF_RGB | DDPF_D3DFORMAT */
                        pf->dwFourCC = 22;
                        pf->dwRGBBitCount = 32;
                        pf->dwRBitMask = 0x00FF0000;
                        pf->dwGBitMask = 0x0000FF00;
                        pf->dwBBitMask = 0x000000FF;
                    } else if (idx == 1) {
                        /* D3DFMT_A8R8G8B8 */
                        pf->dwFlags = 0x00000041 | 0x00800000;
                        pf->dwFourCC = 21;
                        pf->dwRGBBitCount = 32;
                        pf->dwRBitMask = 0x00FF0000;
                        pf->dwGBitMask = 0x0000FF00;
                        pf->dwBBitMask = 0x000000FF;
                        pf->dwRGBAlphaBitMask = 0xFF000000;
                    } else if (idx == 2) {
                        /* D3DFMT_R5G6B5 */
                        pf->dwFlags = 0x00000040 | 0x00800000;
                        pf->dwFourCC = 23;
                        pf->dwRGBBitCount = 16;
                        pf->dwRBitMask = 0xF800;
                        pf->dwGBitMask = 0x07E0;
                        pf->dwBBitMask = 0x001F;
                    } else {
                        /* D3DFMT_D24S8 */
                        pf->dwFlags = 0x00004400 | 0x00800000; /* DDPF_ZBUFFER | DDPF_STENCILBUFFER */
                        pf->dwFourCC = 75;
                        pf->dwZBufferBitDepth = 32;
                        pf->dwStencilBitDepth = 8;
                        pf->dwZBitMask = 0x00FFFFFF;
                        pf->dwStencilBitMask = 0xFF000000;
                    }
                    d->dwActualSize = 0x14 + sizeof(DDPIXELFORMAT);
                    d->ddRVal = DD_OK;
                    return DDHAL_DRIVER_HANDLED;
                }
                return DDHAL_DRIVER_NOTHANDLED;
            }
            if (g2->dwType == 0x11 /* GETD3DQUERYCOUNT */ && sz >= 0x18) {
                out[4] = 0; /* dwNumQueries */
                d->dwActualSize = 0x18;
                d->ddRVal = DD_OK;
                return DDHAL_DRIVER_HANDLED;
            }
            if (g2->dwType == 0x13 /* GETADAPTERGROUP */ && sz >= 0x1c) {
                out[4] = 1; /* ulUniqueAdapterGroupId */
                out[5] = 0; /* ulMasterAdapterOrdinal */
                out[6] = 0; /* ulAdapterOrdinalInGroup */
                d->dwActualSize = 0x1c;
                d->ddRVal = DD_OK;
                return DDHAL_DRIVER_HANDLED;
            }
        }
        return DDHAL_DRIVER_NOTHANDLED;
    }
    if (GuidEq(&d->guidInfo, &GUID_UpdateNonLocalHeap)) {
        d->ddRVal = DD_OK;
        return DDHAL_DRIVER_HANDLED;
    }
    if (GuidEq(&d->guidInfo, &GUID_MiscellaneousCallbacks)) {
        PDD_MISCELLANEOUSCALLBACKS mc = (PDD_MISCELLANEOUSCALLBACKS)d->lpvData;
        if (mc && d->dwExpectedSize >= sizeof(*mc)) {
            ZeroBytes(mc, sizeof(*mc));
            mc->dwSize = sizeof(*mc);
            mc->dwFlags = DDHAL_MISCCB32_GETAVAILDRIVERMEMORY;
            mc->GetAvailDriverMemory = VagDD_GetAvailDriverMemory;
            d->dwActualSize = sizeof(*mc);
            d->ddRVal = DD_OK;
            return DDHAL_DRIVER_HANDLED;
        }
        return DDHAL_DRIVER_NOTHANDLED;
    }
    return DDHAL_DRIVER_NOTHANDLED;
}

BOOL APIENTRY VagGetDirectDrawInfo(DHPDEV dhpdev, DD_HALINFO *pHalInfo,
                                   DWORD *pdwNumHeaps, VIDEOMEMORY *pvmList,
                                   DWORD *pdwNumFourCCCodes, DWORD *pdwFourCC)
{
    VAG_PDEV_DD *pdev = (VAG_PDEV_DD *)dhpdev;
    ULONG primaryBytes, fbLen, numHeaps = 0;

    UNREFERENCED_PARAMETER(pdwFourCC);
    if (!pdev || !pHalInfo || !pdwNumHeaps || !pdwNumFourCCCodes) return FALSE;
    if (!pdev->memory.FrameBufferBase) return FALSE;

    InitD3DGlobalData();
    ZeroBytes(pHalInfo, sizeof(*pHalInfo));
    pHalInfo->dwSize = sizeof(*pHalInfo);
    pHalInfo->dwFlags = DDHALINFO_ISPRIMARYDISPLAY |
                        DDHALINFO_GETDRIVERINFOSET |
                        DDHALINFO_GETDRIVERINFO2;

    primaryBytes = (ULONG)pdev->mode.ScreenStride * pdev->mode.VisScreenHeight;
    fbLen = pdev->memory.FrameBufferLength;
    g_localTotal = (fbLen > primaryBytes ? (fbLen - primaryBytes) : 0);
    g_localFree = g_localTotal;

    pHalInfo->vmiData.fpPrimary = 0;
    pHalInfo->vmiData.pvPrimary = pdev->memory.FrameBufferBase;
    pHalInfo->vmiData.dwDisplayWidth = pdev->mode.VisScreenWidth;
    pHalInfo->vmiData.dwDisplayHeight = pdev->mode.VisScreenHeight;
    pHalInfo->vmiData.lDisplayPitch = pdev->mode.ScreenStride;
    pHalInfo->vmiData.dwOffscreenAlign = 16;
    pHalInfo->vmiData.dwOverlayAlign = 16;
    pHalInfo->vmiData.dwTextureAlign = 16;
    pHalInfo->vmiData.dwZBufferAlign = 16;
    pHalInfo->vmiData.dwAlphaAlign = 16;
    pHalInfo->vmiData.ddpfDisplay.dwSize = sizeof(DDPIXELFORMAT);
    pHalInfo->vmiData.ddpfDisplay.dwFlags = DDPF_RGB;
    pHalInfo->vmiData.ddpfDisplay.dwRGBBitCount = pdev->mode.BitsPerPlane;
    pHalInfo->vmiData.ddpfDisplay.dwRBitMask = pdev->mode.RedMask;
    pHalInfo->vmiData.ddpfDisplay.dwGBitMask = pdev->mode.GreenMask;
    pHalInfo->vmiData.ddpfDisplay.dwBBitMask = pdev->mode.BlueMask;

    pHalInfo->ddCaps.dwSize = sizeof(DDCORECAPS);
    pHalInfo->ddCaps.dwCaps = DDCAPS_BLT | DDCAPS_BLTCOLORFILL | DDCAPS_BLTSTRETCH |
                              DDCAPS_CANBLTSYSMEM | DDCAPS_COLORKEY | DDCAPS_READSCANLINE |
                              DDCAPS_3D;
    pHalInfo->ddCaps.dwCaps2 = DDCAPS2_CANRENDERWINDOWED |
                               DDCAPS2_NONLOCALVIDMEM |
                               DDCAPS2_NONLOCALVIDMEMCAPS;
    pHalInfo->ddCaps.dwCKeyCaps = DDCKEYCAPS_SRCBLT | DDCKEYCAPS_DESTBLT;
    pHalInfo->ddCaps.dwFXCaps = DDFXCAPS_BLTSTRETCHX | DDFXCAPS_BLTSTRETCHY;
    pHalInfo->ddCaps.ddsCaps.dwCaps = DDSCAPS_BACKBUFFER | DDSCAPS_FLIP |
                                      DDSCAPS_OFFSCREENPLAIN | DDSCAPS_PRIMARYSURFACE |
                                      DDSCAPS_TEXTURE | DDSCAPS_VIDEOMEMORY |
                                      DDSCAPS_LOCALVIDMEM | DDSCAPS_NONLOCALVIDMEM |
                                      DDSCAPS_3DDEVICE | DDSCAPS_ZBUFFER;
    pHalInfo->ddCaps.dwVidMemTotal = g_localTotal;
    pHalInfo->ddCaps.dwVidMemFree = g_localFree;
    pHalInfo->lpD3DGlobalDriverData = &g_d3dGlobal;
    pHalInfo->lpD3DHALCallbacks = &g_d3dCallbacks;
    pHalInfo->GetDriverInfo = VagDD_GetDriverInfo;

    numHeaps = (fbLen > primaryBytes + 4096UL) ? 2 : 1;

    *pdwNumFourCCCodes = 0;
    *pdwNumHeaps = numHeaps;

    if (pvmList) {
        ULONG idx = 0;
        if (fbLen > primaryBytes + 4096UL) {
            pvmList[idx].dwFlags = VIDMEM_ISLINEAR;
            pvmList[idx].fpStart = (FLATPTR)primaryBytes;
            pvmList[idx].fpEnd = (FLATPTR)(fbLen - 1);
            pvmList[idx].ddsCaps.dwCaps = 0;
            pvmList[idx].ddsCapsAlt.dwCaps = 0;
            idx++;
        }

    }
    return TRUE;
}

BOOL APIENTRY VagEnableDirectDraw(DHPDEV dhpdev,
                                  DD_CALLBACKS *pCallBacks,
                                  DD_SURFACECALLBACKS *pSurfaceCallBacks,
                                  DD_PALETTECALLBACKS *pPaletteCallBacks)
{
    UNREFERENCED_PARAMETER(dhpdev);
    if (pCallBacks) {
        pCallBacks->dwSize = sizeof(*pCallBacks);
        pCallBacks->dwFlags = DDHAL_CB32_CANCREATESURFACE |
                              DDHAL_CB32_CREATESURFACE |
                              DDHAL_CB32_MAPMEMORY |
                              DDHAL_CB32_WAITFORVERTICALBLANK |
                              DDHAL_CB32_GETSCANLINE;
        pCallBacks->CanCreateSurface = VagDD_CanCreateSurface;
        pCallBacks->CreateSurface = VagDD_CreateSurface;
        pCallBacks->MapMemory = VagDD_MapMemory;
        pCallBacks->WaitForVerticalBlank = VagDD_WaitForVerticalBlank;
        pCallBacks->GetScanLine = VagDD_GetScanLine;
    }
    if (pSurfaceCallBacks) {
        pSurfaceCallBacks->dwSize = sizeof(*pSurfaceCallBacks);
        pSurfaceCallBacks->dwFlags = DDHAL_SURFCB32_DESTROYSURFACE |
                                     DDHAL_SURFCB32_LOCK |
                                     DDHAL_SURFCB32_UNLOCK |
                                     DDHAL_SURFCB32_BLT |
                                     DDHAL_SURFCB32_FLIP |
                                     DDHAL_SURFCB32_GETBLTSTATUS |
                                     DDHAL_SURFCB32_GETFLIPSTATUS;
        pSurfaceCallBacks->DestroySurface = VagDD_DestroySurface;
        pSurfaceCallBacks->Lock = VagDD_Lock;
        pSurfaceCallBacks->Unlock = VagDD_Unlock;
        pSurfaceCallBacks->Blt = VagDD_Blt;
        pSurfaceCallBacks->Flip = VagDD_Flip;
        pSurfaceCallBacks->GetBltStatus = VagDD_GetBltStatus;
        pSurfaceCallBacks->GetFlipStatus = VagDD_GetFlipStatus;
    }
    if (pPaletteCallBacks) {
        pPaletteCallBacks->dwSize = sizeof(*pPaletteCallBacks);
        pPaletteCallBacks->dwFlags = 0;
    }
    return TRUE;
}

VOID APIENTRY VagDisableDirectDraw(DHPDEV dhpdev)
{
    UNREFERENCED_PARAMETER(dhpdev);
}
