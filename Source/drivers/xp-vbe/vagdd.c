/* SPDX-License-Identifier: MIT */
/* Native XPDM DirectDraw HAL + AGP nonlocal heap + D3D DP2 skeleton for vagdisp.dll.
 * Strict C89, zero CRT, win32k.sys kernel mode. */
#include <windows.h>
#include <winddi.h>
#include <ddrawi.h>
#include <ddrawint.h>
#include <d3dnthal.h>
#include <ntddvdeo.h>

typedef struct {
    HANDLE miniport;
    HDEV device;
    VIDEO_MODE_INFORMATION mode;
    HPALETTE palette;
    HSURF surface;
    VIDEO_MEMORY_INFORMATION memory;
    BOOL hardwarePointer;
} VAG_PDEV_DD;

#define VAG_AGP_HEAP_SIZE (64UL * 1024UL * 1024UL)

static DWORD VagDD_CanCreateSurface(PDD_CANCREATESURFACEDATA d)
{
    if (!d) return DDHAL_DRIVER_NOTHANDLED;
    d->ddRVal = DD_OK;
    return DDHAL_DRIVER_HANDLED;
}

static DWORD VagDD_CreateSurface(PDD_CREATESURFACEDATA d)
{
    if (!d) return DDHAL_DRIVER_NOTHANDLED;
    d->ddRVal = DD_OK;
    return DDHAL_DRIVER_HANDLED;
}

static DWORD VagDD_DestroySurface(PDD_DESTROYSURFACEDATA d)
{
    if (!d) return DDHAL_DRIVER_NOTHANDLED;
    d->ddRVal = DD_OK;
    return DDHAL_DRIVER_HANDLED;
}

static DWORD VagDD_Lock(PDD_LOCKDATA d)
{
    if (!d || !d->lpDDSurface || !d->lpDDSurface->lpGbl) return DDHAL_DRIVER_NOTHANDLED;
    d->lpSurfData = (LPVOID)d->lpDDSurface->lpGbl->fpVidMem;
    d->ddRVal = DD_OK;
    return DDHAL_DRIVER_HANDLED;
}

static DWORD VagDD_Unlock(PDD_UNLOCKDATA d)
{
    if (!d) return DDHAL_DRIVER_NOTHANDLED;
    d->ddRVal = DD_OK;
    return DDHAL_DRIVER_HANDLED;
}

static DWORD VagDD_Blt(PDD_BLTDATA d)
{
    PDD_SURFACE_GLOBAL dstGbl, srcGbl;
    LONG dstX, dstY, dstW, dstH;
    LONG row;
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

static DWORD VagDD_Flip(PDD_FLIPDATA d)
{
    if (!d) return DDHAL_DRIVER_NOTHANDLED;
    d->ddRVal = DD_OK;
    return DDHAL_DRIVER_HANDLED;
}

static DWORD VagDD_GetBltStatus(PDD_GETBLTSTATUSDATA d)
{
    if (!d) return DDHAL_DRIVER_NOTHANDLED;
    d->ddRVal = DD_OK;
    return DDHAL_DRIVER_HANDLED;
}

static DWORD VagDD_GetFlipStatus(PDD_GETFLIPSTATUSDATA d)
{
    if (!d) return DDHAL_DRIVER_NOTHANDLED;
    d->ddRVal = DD_OK;
    return DDHAL_DRIVER_HANDLED;
}

static DWORD VagDD_MapMemory(PDD_MAPMEMORYDATA d)
{
    if (!d) return DDHAL_DRIVER_NOTHANDLED;
    d->ddRVal = DD_OK;
    return DDHAL_DRIVER_HANDLED;
}

static DWORD VagDD_WaitForVerticalBlank(PDD_WAITFORVERTICALBLANKDATA d)
{
    if (!d) return DDHAL_DRIVER_NOTHANDLED;
    d->bIsInVB = TRUE;
    d->ddRVal = DD_OK;
    return DDHAL_DRIVER_HANDLED;
}

static DWORD VagDD_GetScanLine(PDD_GETSCANLINEDATA d)
{
    if (!d) return DDHAL_DRIVER_NOTHANDLED;
    d->dwScanLine = 0;
    d->ddRVal = DD_OK;
    return DDHAL_DRIVER_HANDLED;
}

static DWORD VagDD_GetDriverInfo(PDD_GETDRIVERINFODATA d)
{
    static const GUID guidNonLocal = {
        0x636b2890, 0x2084, 0x11d0, { 0x9b, 0x06, 0x00, 0xa0, 0xc9, 0x03, 0xa3, 0xb8 }
    };
    static const GUID guidMisc2 = {
        0x4a69b442, 0x28be, 0x11d1, { 0x8e, 0x67, 0x00, 0xa0, 0xc9, 0x06, 0x29, 0xa8 }
    };
    static const GUID guidHeapAlign = {
        0x42e02f16, 0x7b41, 0x11d0, { 0x8b, 0xff, 0x00, 0xa0, 0xc9, 0x06, 0x29, 0xa8 }
    };
    const BYTE *g;
    const BYTE *t;
    ULONG i;

    if (!d) return DDHAL_DRIVER_NOTHANDLED;
    d->ddRVal = DDERR_CURRENTLYNOTAVAIL;

    /* Match GUID_NonLocalVidMemCaps */
    g = (const BYTE *)&d->guidInfo;
    t = (const BYTE *)&guidNonLocal;
    for (i = 0; i < sizeof(GUID) && g[i] == t[i]; ++i) {}
    if (i == sizeof(GUID)) {
        PDD_NONLOCALVIDMEMCAPS caps = (PDD_NONLOCALVIDMEMCAPS)d->lpvData;
        ULONG copyLen = d->dwExpectedSize < sizeof(*caps) ? d->dwExpectedSize : sizeof(*caps);
        if (caps && copyLen >= sizeof(DWORD)) {
            volatile UCHAR *p = (volatile UCHAR *)caps;
            ULONG j;
            for (j = 0; j < copyLen; ++j) p[j] = 0;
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
        }
        return DDHAL_DRIVER_HANDLED;
    }

    /* Match GUID_GetHeapAlignment */
    t = (const BYTE *)&guidHeapAlign;
    for (i = 0; i < sizeof(GUID) && g[i] == t[i]; ++i) {}
    if (i == sizeof(GUID)) {
        PDD_GETHEAPALIGNMENTDATA ha = (PDD_GETHEAPALIGNMENTDATA)d->lpvData;
        if (ha && d->dwExpectedSize >= sizeof(*ha)) {
            ha->Alignment.dwSize = sizeof(ha->Alignment);
            ha->Alignment.ddsCaps.dwCaps = DDSCAPS_OFFSCREENPLAIN | DDSCAPS_TEXTURE |
                                           DDSCAPS_ZBUFFER | DDSCAPS_ALPHA | DDSCAPS_FLIP;
            ha->Alignment.Offscreen.Linear.dwStartAlignment = 64;
            ha->Alignment.Offscreen.Linear.dwPitchAlignment = 64;
            ha->Alignment.Texture.Linear.dwStartAlignment = 64;
            ha->Alignment.Texture.Linear.dwPitchAlignment = 64;
            ha->Alignment.ZBuffer.Linear.dwStartAlignment = 64;
            ha->Alignment.ZBuffer.Linear.dwPitchAlignment = 64;
            ha->Alignment.AlphaBuffer.Linear.dwStartAlignment = 64;
            ha->Alignment.AlphaBuffer.Linear.dwPitchAlignment = 64;
            ha->Alignment.FlipTarget.Linear.dwStartAlignment = 64;
            ha->Alignment.FlipTarget.Linear.dwPitchAlignment = 64;
            d->dwActualSize = sizeof(*ha);
            d->ddRVal = DD_OK;
        }
        return DDHAL_DRIVER_HANDLED;
    }

    /* Match GUID_Miscellaneous2Callbacks */
    t = (const BYTE *)&guidMisc2;
    for (i = 0; i < sizeof(GUID) && g[i] == t[i]; ++i) {}
    if (i == sizeof(GUID)) {
        d->ddRVal = DDERR_CURRENTLYNOTAVAIL;
        return DDHAL_DRIVER_HANDLED;
    }

    return DDHAL_DRIVER_NOTHANDLED;
}

BOOL APIENTRY VagGetDirectDrawInfo(DHPDEV dhpdev, DD_HALINFO *pHalInfo,
                                   DWORD *pdwNumHeaps, VIDEOMEMORY *pvmList,
                                   DWORD *pdwNumFourCCCodes, DWORD *pdwFourCC)
{
    VAG_PDEV_DD *pdev = (VAG_PDEV_DD *)dhpdev;
    volatile UCHAR *p;
    ULONG i;
    ULONG primaryBytes;
    ULONG fbLen;

    UNREFERENCED_PARAMETER(pdwFourCC);
    if (!pdev || !pHalInfo || !pdwNumHeaps || !pdwNumFourCCCodes) return FALSE;

    p = (volatile UCHAR *)pHalInfo;
    for (i = 0; i < sizeof(*pHalInfo); ++i) p[i] = 0;
    pHalInfo->dwSize = sizeof(*pHalInfo);
    pHalInfo->dwFlags = DDHALINFO_GETDRIVERINFOSET | DDHALINFO_ISPRIMARYDISPLAY;

    primaryBytes = (ULONG)pdev->mode.ScreenStride * pdev->mode.VisScreenHeight;
    fbLen = pdev->memory.FrameBufferLength;

    pHalInfo->vmiData.fpPrimary = 0;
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
                              DDCAPS_CANBLTSYSMEM | DDCAPS_COLORKEY | DDCAPS_READSCANLINE;
    pHalInfo->ddCaps.dwCaps2 = DDCAPS2_CANRENDERWINDOWED | DDCAPS2_WIDESURFACES |
                               DDCAPS2_CERTIFIED;
    pHalInfo->ddCaps.dwCKeyCaps = DDCKEYCAPS_SRCBLT | DDCKEYCAPS_DESTBLT;
    pHalInfo->ddCaps.dwFXCaps = DDFXCAPS_BLTSTRETCHX | DDFXCAPS_BLTSTRETCHY;
    pHalInfo->ddCaps.ddsCaps.dwCaps = DDSCAPS_BACKBUFFER | DDSCAPS_FLIP |
                                      DDSCAPS_OFFSCREENPLAIN | DDSCAPS_PRIMARYSURFACE |
                                      DDSCAPS_TEXTURE | DDSCAPS_VIDEOMEMORY |
                                      DDSCAPS_LOCALVIDMEM;
    pHalInfo->ddCaps.dwVidMemTotal = (fbLen > primaryBytes ? (fbLen - primaryBytes) : 0);
    pHalInfo->ddCaps.dwVidMemFree = pHalInfo->ddCaps.dwVidMemTotal;
    pHalInfo->GetDriverInfo = VagDD_GetDriverInfo;

    *pdwNumFourCCCodes = 0;
    *pdwNumHeaps = (fbLen > primaryBytes + 4096UL) ? 1 : 0;

    if (pvmList && fbLen > primaryBytes + 4096UL) {
        pvmList[0].dwFlags = VIDMEM_ISLINEAR;
        pvmList[0].fpStart = (FLATPTR)primaryBytes;
        pvmList[0].fpEnd = (FLATPTR)(fbLen - 1);
        pvmList[0].ddsCaps.dwCaps = 0;
        pvmList[0].ddsCapsAlt.dwCaps = 0;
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
