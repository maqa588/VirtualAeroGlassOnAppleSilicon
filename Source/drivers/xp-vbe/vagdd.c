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
#include "vagkernelnpt.h"
#include "vagnptring.h"

#ifndef VAG_METAL_CLEAR
#define VAG_METAL_CLEAR 1
#endif
#ifndef VAG_METAL_DRAW
#define VAG_METAL_DRAW 1
#endif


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

/* d3dnthal.h supplies the NT callbacks; these are the XP GetDriverInfo2 wire values. */
#define VAG_GDI2_MAGIC 0xFFFFFFFFUL
#define VAG_DX9_DDI_VERSION 4
#define VAG_D3DCAPS8_SIZE 0xd4
#define VAG_D3DCAPS9_SIZE 0x130
#define VAG_D3DPRASTERCAPS_SCISSORTEST 0x01000000UL
#define VAG_D3DDEVCAPS2_STREAMOFFSET 0x00000001UL

/* D3D9 render state IDs mapped onto the Metal pipeline state cache. */
#define VAG_D3DRS_FILLMODE           8
#define VAG_D3DRS_ALPHATESTENABLE    15
#define VAG_D3DRS_SRCBLEND           19
#define VAG_D3DRS_DESTBLEND          20
#define VAG_D3DRS_CULLMODE           22
#define VAG_D3DRS_ALPHAREF           24
#define VAG_D3DRS_ALPHAFUNC          25
#define VAG_D3DRS_ALPHABLENDENABLE   27
#define VAG_D3DRS_COLORWRITEENABLE   168
#define VAG_D3DRS_BLENDOP            171
#define VAG_D3DRS_SCISSORTESTENABLE  174

/* D3D9 texture stage state IDs (d3dhal.h D3DTSS_TEXTUREMAP = 0). */
#define VAG_TSS_TEXTUREMAP           0
#define VAG_TSS_COLOROP              1
#define VAG_TSS_COLORARG1            2
#define VAG_TSS_COLORARG2            3
#define VAG_TSS_ALPHAOP              4
#define VAG_TSS_ALPHAARG1            5
#define VAG_TSS_ALPHAARG2            6
#define VAG_TSS_ADDRESSU             13
#define VAG_TSS_ADDRESSV             14
#define VAG_TSS_BORDERCOLOR          15
#define VAG_TSS_MAGFILTER            16
#define VAG_TSS_MINFILTER            17
#define VAG_TSS_MIPFILTER            18
#define VAG_TSS_MAXANISOTROPY        21

#define VAG_D3DTOP_SELECTARG1        2
#define VAG_D3DTOP_SELECTARG2        3
#define VAG_D3DTA_TEXTURE            2

/* D3D9 FVF bits used to locate COLOR and TEXCOORD0 in TLVERTEX streams. */
#define VAG_FVF_POSITION_MASK        0x000EUL
#define VAG_FVF_XYZ                  0x0002UL
#define VAG_FVF_XYZRHW               0x0004UL
#define VAG_FVF_DIFFUSE              0x0040UL
#define VAG_FVF_SPECULAR             0x0080UL
#define VAG_FVF_TEXCOUNT_MASK        0x0F00UL
#define VAG_FVF_TEXCOUNT_SHIFT       8UL

#ifndef DDLOCK_READONLY
#define DDLOCK_READONLY 0x00000010UL
#endif

enum {
    VAG_GDI2_GETD3DCAPS8 = 0x01,
    VAG_GDI2_GETFORMATCOUNT = 0x02,
    VAG_GDI2_GETFORMAT = 0x03,
    VAG_GDI2_DXVERSION = 0x04,
    VAG_GDI2_GETD3DCAPS9 = 0x10,
    VAG_GDI2_GETEXTENDEDMODECOUNT = 0x11,
    VAG_GDI2_GETADAPTERGROUP = 0x13,
    VAG_GDI2_GETD3DQUERYCOUNT = 0x21,
    VAG_GDI2_GETDDIVERSION = 0x23
};

#ifndef D3DHAL3_CB32_DRAWPRIMITIVES2
#define D3DHAL3_CB32_VALIDATETEXTURESTAGESTATE 0x00000004UL
#define D3DHAL3_CB32_DRAWPRIMITIVES2 0x00000008UL
#endif

#define VAG_AGP_HEAP_SIZE (64UL * 1024UL * 1024UL)

/* Direct3D format IDs used by the GetDriverInfo2 format list. */
static const DWORD g_d3dFormats[] = { 22, 21, 23, 75 }; /* X8R8G8B8, A8R8G8B8, R5G6B5, D24S8 */

static PVOID g_parseUnknown = NULL;
static ULONG g_localFree = 64UL * 1024UL * 1024UL;
static ULONG g_localTotal = 64UL * 1024UL * 1024UL;
static ULONG g_agpTotal = VAG_AGP_HEAP_SIZE;


/* ---- Surface handle table (keyed by lpDDLcl + dwSurfaceHandle) ---- */
#define VAG_MAX_SURFACES 256
#define VAG_MAX_D3D_CTX  16

typedef struct {
    BOOL active;
    PDD_DIRECTDRAW_LOCAL ddlcl;
    DWORD handle;
    DD_SURFACE_LOCAL *lcl;
    DD_SURFACE_GLOBAL *gbl;
    ULONG width;
    ULONG height;
    LONG pitch;
    ULONG bpp;
    DWORD ddsCaps;
    FLATPTR fpVidMem;
    ULONG neptuneResId;
    ULONG gen;          /* unique generation id for Metal texture cache */
    ULONG version;      /* bumped whenever CPU-visible content changes */
} VAG_SURF_ENTRY;

typedef struct {
    BOOL active;
    PDD_DIRECTDRAW_LOCAL ddlcl;
    DWORD rtHandle;
    DWORD dsHandle;
    ULONG vpX, vpY, vpW, vpH;
    DWORD rs[256];
    DWORD tss[8][32];
    DWORD vbHandle;
    DWORD vbOffset;
    DWORD vbStride;
    DWORD ibHandle;
    DWORD ibStride;     /* index size in bytes: 2 or 4 */
    DWORD fvf;
    RECT scissor;
    BOOL scissorValid;
    ULONG neptuneCtxId;
    HANDLE miniport;
    VAG_NPT_RING nptRing;
} VAG_D3D_CTX;

static BOOL VagNptCall(HANDLE miniport, VAG_NPT_REQ *req)
{
    DWORD returned = 0;
    if (!miniport || !req) return FALSE;
    return EngDeviceIoControl(miniport, VAG_NPT_VIDEO_IOCTL,
                              req, sizeof(*req),
                              req, sizeof(*req),
                              &returned) == 0;
}

static VAG_SURF_ENTRY g_surfaces[VAG_MAX_SURFACES];
static VAG_D3D_CTX g_contexts[VAG_MAX_D3D_CTX];
static HANDLE g_ddMiniport;
static ULONG g_nextSurfGen = 1;

static VAG_SURF_ENTRY *FindSurface(PDD_DIRECTDRAW_LOCAL ddlcl, DWORD handle)
{
    ULONG i;
    if (!handle) return NULL;
    for (i = 0; i < VAG_MAX_SURFACES; ++i) {
        if (g_surfaces[i].active &&
            g_surfaces[i].ddlcl == ddlcl &&
            g_surfaces[i].handle == handle) {
            return &g_surfaces[i];
        }
    }
    return NULL;
}

static VAG_SURF_ENTRY *FindSurfaceByGbl(DD_SURFACE_GLOBAL *gbl)
{
    ULONG i;
    if (!gbl) return NULL;
    for (i = 0; i < VAG_MAX_SURFACES; ++i) {
        if (g_surfaces[i].active && g_surfaces[i].gbl == gbl) {
            return &g_surfaces[i];
        }
    }
    return NULL;
}

static VAG_SURF_ENTRY *AllocSurface(PDD_DIRECTDRAW_LOCAL ddlcl, DWORD handle)
{
    ULONG i;
    VAG_SURF_ENTRY *s = FindSurface(ddlcl, handle);
    if (s) return s;
    for (i = 0; i < VAG_MAX_SURFACES; ++i) {
        if (!g_surfaces[i].active) {
            s = &g_surfaces[i];
            s->active = TRUE;
            s->ddlcl = ddlcl;
            s->handle = handle;
            s->neptuneResId = 0;
            s->gen = g_nextSurfGen++;
            if (!s->gen) s->gen = g_nextSurfGen++;
            s->version = 1;
            return s;
        }
    }
    return NULL;
}

static VOID ZeroBytes(PVOID buf, SIZE_T len);
static BOOL VagMetalSyncToPtr(VAG_D3D_CTX *ctx, PUCHAR base, LONG pitch);

static VAG_D3D_CTX *VagFindCtxForRt(DWORD handle, ULONG fpVidMem)
{
    ULONG i;
    if (!fpVidMem) return NULL;
    for (i = 0; i < VAG_MAX_D3D_CTX; ++i) {
        VAG_D3D_CTX *c = &g_contexts[i];
        if (c->active && c->nptRing.open &&
            c->nptRing.rtFpVidMem == fpVidMem &&
            (!handle || c->nptRing.rtHandle == handle)) {
            return c;
        }
    }
    return NULL;
}

static BOOL VagMetalSyncToPtr(VAG_D3D_CTX *ctx, PUCHAR base, LONG pitch)
{
    VAG_NPT_RING *r;
    if (!ctx) return TRUE;
    r = &ctx->nptRing;
    if (!r->open || !r->rtValid || !r->rtDirty) return TRUE;
    if (!base || !r->rtBpp || pitch < (LONG)(r->rtW * r->rtBpp)) return FALSE;
    if (!VagNptCmdReadback(r, base, pitch)) {
        VagNptRingClose(r);
        return FALSE;
    }
    r->rtDirty = FALSE;
    return TRUE;
}

static VOID VagMetalShutdown(VAG_D3D_CTX *ctx)
{
    if (!ctx) return;
    if (ctx->nptRing.open && ctx->nptRing.rtValid && ctx->nptRing.rtDirty &&
        ctx->nptRing.rtHandle) {
        VAG_SURF_ENTRY *rt = FindSurface(ctx->ddlcl, ctx->nptRing.rtHandle);
        if (rt && rt->fpVidMem >= 0x10000UL) {
            (VOID)VagMetalSyncToPtr(ctx, (PUCHAR)rt->fpVidMem, rt->pitch);
        }
    }
    if (ctx->nptRing.open || ctx->nptRing.ringResId || ctx->nptRing.readResId) {
        VagNptRingClose(&ctx->nptRing);
    }
    if (ctx->neptuneCtxId && ctx->miniport) {
        VAG_NPT_REQ req;
        ZeroBytes(&req, sizeof(req));
        req.op = VAG_NPT_OP_CTX_DESTROY;
        req.ctxId = ctx->neptuneCtxId;
        (VOID)VagNptCall(ctx->miniport, &req);
    }
    ctx->neptuneCtxId = 0;
    ctx->miniport = NULL;
}

#pragma optimize("", off)
static VOID FreeSurfacesForLocal(PDD_DIRECTDRAW_LOCAL ddlcl)
{
    ULONG i;
    /* Shut down contexts first so dirty GPU targets can still be read back
     * through the surface table before its entries are cleared. */
    for (i = 0; i < VAG_MAX_D3D_CTX; ++i) {
        VAG_D3D_CTX *c = &g_contexts[i];
        if (c->active && c->ddlcl == ddlcl) {
            VagMetalShutdown(c);
            c->active = FALSE;
        }
    }
    for (i = 0; i < VAG_MAX_SURFACES; ++i) {
        VAG_SURF_ENTRY *s = &g_surfaces[i];
        if (s->active && s->ddlcl == ddlcl) {
            s->active = FALSE;
            s->lcl = NULL;
            s->gbl = NULL;
            s->neptuneResId = 0;
        }
    }
}
#pragma optimize("", on)

/* ---- DP2 command opcodes (d3dhal.h wire values) ---- */
#define VAG_DP2OP_POINTS                    1
#define VAG_DP2OP_INDEXEDLINELIST           2
#define VAG_DP2OP_INDEXEDTRIANGLELIST       3
#define VAG_DP2OP_RENDERSTATE               8
#define VAG_DP2OP_LINELIST                 15
#define VAG_DP2OP_LINESTRIP                16
#define VAG_DP2OP_INDEXEDLINESTRIP         17
#define VAG_DP2OP_TRIANGLELIST             18
#define VAG_DP2OP_TRIANGLESTRIP            19
#define VAG_DP2OP_INDEXEDTRIANGLESTRIP     20
#define VAG_DP2OP_TRIANGLEFAN              21
#define VAG_DP2OP_INDEXEDTRIANGLEFAN       22
#define VAG_DP2OP_TRIANGLEFAN_IMM          23
#define VAG_DP2OP_LINELIST_IMM             24
#define VAG_DP2OP_TEXTURESTAGESTATE        25
#define VAG_DP2OP_INDEXEDTRIANGLELIST2     26
#define VAG_DP2OP_INDEXEDLINELIST2         27
#define VAG_DP2OP_VIEWPORTINFO             28
#define VAG_DP2OP_WINFO                    29
#define VAG_DP2OP_SETPALETTE               30
#define VAG_DP2OP_UPDATEPALETTE            31
#define VAG_DP2OP_ZRANGE                   32
#define VAG_DP2OP_SETMATERIAL              33
#define VAG_DP2OP_SETLIGHT                 34
#define VAG_DP2OP_CREATELIGHT              35
#define VAG_DP2OP_SETTRANSFORM             36
#define VAG_DP2OP_EXT                      37
#define VAG_DP2OP_TEXBLT                   38
#define VAG_DP2OP_STATESET                 39
#define VAG_DP2OP_SETPRIORITY              40
#define VAG_DP2OP_SETRENDERTARGET          41
#define VAG_DP2OP_CLEAR                    42
#define VAG_DP2OP_SETTEXLOD                43
#define VAG_DP2OP_SETCLIPPLANE             44
#define VAG_DP2OP_CREATEVERTEXSHADER       45
#define VAG_DP2OP_DELETEVERTEXSHADER       46
#define VAG_DP2OP_SETVERTEXSHADER          47
#define VAG_DP2OP_SETVERTEXSHADERCONST     48
#define VAG_DP2OP_SETSTREAMSOURCE          49
#define VAG_DP2OP_SETSTREAMSOURCEUM        50
#define VAG_DP2OP_SETINDICES               51
#define VAG_DP2OP_DRAWPRIMITIVE            52
#define VAG_DP2OP_DRAWINDEXEDPRIMITIVE     53
#define VAG_DP2OP_CREATEPIXELSHADER        54
#define VAG_DP2OP_DELETEPIXELSHADER        55
#define VAG_DP2OP_SETPIXELSHADER           56
#define VAG_DP2OP_SETPIXELSHADERCONST      57
#define VAG_DP2OP_CLIPPEDTRIANGLEFAN       58
#define VAG_DP2OP_DRAWPRIMITIVE2           59
#define VAG_DP2OP_DRAWINDEXEDPRIMITIVE2    60
#define VAG_DP2OP_DRAWRECTPATCH            61
#define VAG_DP2OP_DRAWTRIPATCH             62
#define VAG_DP2OP_VOLUMEBLT                63
#define VAG_DP2OP_BUFFERBLT                64
#define VAG_DP2OP_MULTIPLYTRANSFORM        65
#define VAG_DP2OP_ADDDIRTYRECT             66
#define VAG_DP2OP_ADDDIRTYBOX              67
#define VAG_DP2OP_CREATEVERTEXSHADERDECL   71
#define VAG_DP2OP_DELETEVERTEXSHADERDECL   72
#define VAG_DP2OP_SETVERTEXSHADERDECL      73
#define VAG_DP2OP_CREATEVERTEXSHADERFUNC   74
#define VAG_DP2OP_DELETEVERTEXSHADERFUNC   75
#define VAG_DP2OP_SETVERTEXSHADERFUNC      76
#define VAG_DP2OP_SETVERTEXSHADERCONSTI    77
#define VAG_DP2OP_SETSCISSORRECT           79
#define VAG_DP2OP_SETSTREAMSOURCE2         80
#define VAG_DP2OP_BLT                      81
#define VAG_DP2OP_COLORFILL                82
#define VAG_DP2OP_SETVERTEXSHADERCONSTB    83
#define VAG_DP2OP_CREATEQUERY              84
#define VAG_DP2OP_SETRENDERTARGET2         85
#define VAG_DP2OP_SETDEPTHSTENCIL          86
#define VAG_DP2OP_RESPONSE                 87
#define VAG_DP2OP_RESPONSECONTINUE         88
#define VAG_DP2OP_ISSUEQUERY               89
#define VAG_DP2OP_SETPIXELSHADERCONSTI     90
#define VAG_DP2OP_SETPIXELSHADERCONSTB     91
#define VAG_DP2OP_SETSAMPLEMASK            92
#define VAG_DP2OP_STRECHRECT               93
#define VAG_DP2OP_COMPOSERECTS             94
#define VAG_DP2OP_SETRENDERTARGET2_END     95

typedef struct {
    BYTE bCommand;
    BYTE bReserved;
    WORD wStateCount;
} VAG_DP2CMD;

typedef struct {
    DWORD dwRenderState;
    DWORD dwState;
} VAG_DP2RENDERSTATE;

typedef struct {
    WORD wStage;
    WORD TSState;
    DWORD dwValue;
} VAG_DP2TSS;

typedef struct {
    DWORD dwX;
    DWORD dwY;
    DWORD dwWidth;
    DWORD dwHeight;
} VAG_DP2VIEWPORT;

typedef struct {
    DWORD dwFlags;
    DWORD dwColor;
    DWORD dvFillDepth;
    DWORD dwFillStencil;
    RECT Rects[1];
} VAG_DP2CLEAR;

static VOID ClearSurfaceColor(VAG_SURF_ENTRY *rt, DWORD color, const RECT *rects, ULONG count)
{
    ULONG r, y, x;
    UCHAR *base;
    RECT full;
    if (!rt || rt->fpVidMem < 0x10000UL || (rt->bpp != 32 && rt->bpp != 16)) return;
    if (count == 0 || !rects) {
        full.left = 0;
        full.top = 0;
        full.right = (LONG)rt->width;
        full.bottom = (LONG)rt->height;
        rects = &full;
        count = 1;
    }
    base = (UCHAR *)rt->fpVidMem;
    for (r = 0; r < count; ++r) {
        LONG x0 = rects[r].left;
        LONG y0 = rects[r].top;
        LONG x1 = rects[r].right;
        LONG y1 = rects[r].bottom;
        if (x0 < 0) x0 = 0;
        if (y0 < 0) y0 = 0;
        if (x1 > (LONG)rt->width) x1 = (LONG)rt->width;
        if (y1 > (LONG)rt->height) y1 = (LONG)rt->height;
        for (y = (ULONG)y0; y < (ULONG)y1; ++y) {
            UCHAR *row = base + y * rt->pitch;
            if (rt->bpp == 32) {
                ULONG *p32 = (ULONG *)row;
                for (x = (ULONG)x0; x < (ULONG)x1; ++x) p32[x] = color;
            } else {
                USHORT *p16 = (USHORT *)row;
                USHORT c16 = (USHORT)(((color >> 8) & 0xF800) |
                                      ((color >> 5) & 0x07E0) |
                                      ((color >> 3) & 0x001F));
                for (x = (ULONG)x0; x < (ULONG)x1; ++x) p16[x] = c16;
            }
        }
    }
}


typedef struct {
    ULONG posBytes;
    ULONG colorOff;
    ULONG uvOff;
    BOOL hasColor;
    BOOL hasUv;
} VAG_VTX_LAYOUT;

typedef struct {
    const UCHAR *vb;       /* base vertex stream */
    ULONG stride;
    ULONG primType;
    ULONG primCount;
    const UCHAR *ib;       /* NULL when non-indexed */
    ULONG ibStride;        /* 2 or 4 */
    LONG baseBytes;        /* byte offset added to indexed vertex address */
} VAG_DRAW_CALL;

static VOID VagGetVtxLayout(DWORD fvf, ULONG stride, VAG_VTX_LAYOUT *lay)
{
    ULONG off = 0;
    ULONG posMask = fvf & VAG_FVF_POSITION_MASK;
    ULONG texCount = (fvf & VAG_FVF_TEXCOUNT_MASK) >> VAG_FVF_TEXCOUNT_SHIFT;
    ZeroBytes(lay, sizeof(*lay));
    if (posMask == VAG_FVF_XYZ) off = 12UL;
    else off = 16UL; /* XYZRHW / TLVERTEX default */
    lay->posBytes = off;
    if (fvf & VAG_FVF_DIFFUSE) {
        lay->hasColor = TRUE;
        lay->colorOff = off;
        off += 4UL;
    }
    if (fvf & VAG_FVF_SPECULAR) off += 4UL;
    if (texCount) {
        lay->hasUv = TRUE;
        lay->uvOff = off;
        off += 8UL;
    }
    if (!fvf) {
        lay->posBytes = 16UL;
        lay->hasColor = TRUE;
        lay->colorOff = 16UL;
        if (stride >= 28UL) {
            lay->hasUv = TRUE;
            lay->uvOff = 20UL;
        } else if (stride >= 24UL) {
            lay->hasColor = FALSE;
            lay->hasUv = TRUE;
            lay->uvOff = 16UL;
        }
    }
    if (stride && lay->hasColor && lay->colorOff + 4UL > stride) lay->hasColor = FALSE;
    if (stride && lay->hasUv && lay->uvOff + 8UL > stride) lay->hasUv = FALSE;
}

static BOOL VagPrimIndices(ULONG primType, ULONG t, ULONG *i0, ULONG *i1, ULONG *i2)
{
    if (primType == 4UL) { /* D3DPT_TRIANGLELIST */
        *i0 = t * 3UL;
        *i1 = *i0 + 1UL;
        *i2 = *i0 + 2UL;
        return TRUE;
    }
    if (primType == 5UL) { /* D3DPT_TRIANGLESTRIP */
        if (t & 1UL) {
            *i0 = t + 1UL;
            *i1 = t;
            *i2 = t + 2UL;
        } else {
            *i0 = t;
            *i1 = t + 1UL;
            *i2 = t + 2UL;
        }
        return TRUE;
    }
    if (primType == 6UL) { /* D3DPT_TRIANGLEFAN */
        *i0 = 0UL;
        *i1 = t + 1UL;
        *i2 = t + 2UL;
        return TRUE;
    }
    return FALSE;
}

static ULONG VagReadIndex(const UCHAR *ib, ULONG ibStride, ULONG index)
{
    if (ibStride == 2UL) {
        return (ULONG)(*(const USHORT *)(ib + index * 2UL));
    }
    return *(const ULONG *)(ib + index * 4UL);
}

static BOOL VagFetchTriVertices(const VAG_DRAW_CALL *dc, ULONG t,
                                const UCHAR **p0, const UCHAR **p1, const UCHAR **p2)
{
    ULONG i0, i1, i2;
    if (!VagPrimIndices(dc->primType, t, &i0, &i1, &i2)) return FALSE;
    if (dc->ib) {
        i0 = VagReadIndex(dc->ib, dc->ibStride, i0);
        i1 = VagReadIndex(dc->ib, dc->ibStride, i1);
        i2 = VagReadIndex(dc->ib, dc->ibStride, i2);
    }
    *p0 = dc->vb + (LONG)(i0 * dc->stride) + dc->baseBytes;
    *p1 = dc->vb + (LONG)(i1 * dc->stride) + dc->baseBytes;
    *p2 = dc->vb + (LONG)(i2 * dc->stride) + dc->baseBytes;
    return TRUE;
}

static BOOL VagAlphaPass(DWORD func, ULONG ref, ULONG alpha)
{
    switch (func) {
    case 1UL: return FALSE;          /* NEVER */
    case 2UL: return alpha < ref;    /* LESS */
    case 3UL: return alpha == ref;   /* EQUAL */
    case 4UL: return alpha <= ref;   /* LESSEQUAL */
    case 5UL: return alpha > ref;    /* GREATER */
    case 6UL: return alpha >= ref;   /* GREATEREQUAL */
    case 7UL: return alpha != ref;   /* NOTEQUAL */
    default:  return TRUE;           /* ALWAYS */
    }
}

static LONG FloatBitsToInt(DWORD bits)
{
    LONG sign = (bits & 0x80000000UL) ? -1 : 1;
    LONG exp = (LONG)((bits >> 23) & 0xFFUL) - 127;
    ULONG mant = (bits & 0x007FFFFFUL) | 0x00800000UL;
    LONG val;
    if (exp < 0) return 0;
    if (exp > 22) val = (LONG)(mant << (exp > 30 ? 30 - 23 : exp - 23));
    else val = (LONG)(mant >> (23 - exp));
    return sign * val;
}

static VOID RasterTriEx(VAG_SURF_ENTRY *rt, const VAG_VTX_LAYOUT *lay,
                        const UCHAR *p0, const UCHAR *p1, const UCHAR *p2,
                        DWORD atEnable, DWORD atFunc, DWORD atRef)
{
    LONG x0, y0, x1, y1, x2, y2;
    LONG minX, minY, maxX, maxY, x, y, area;
    ULONG color;
    UCHAR *base;
    if (!rt || rt->fpVidMem < 0x10000UL || (rt->bpp != 32 && rt->bpp != 16)) return;
    color = lay->hasColor ? *(const ULONG *)(p0 + lay->colorOff) : 0xFFFFFFFFUL;
    if (atEnable && !VagAlphaPass(atFunc, atRef & 0xFFUL, (color >> 24) & 0xFFUL))
        return;
    x0 = FloatBitsToInt(*(const DWORD *)(p0 + 0));
    y0 = FloatBitsToInt(*(const DWORD *)(p0 + 4));
    x1 = FloatBitsToInt(*(const DWORD *)(p1 + 0));
    y1 = FloatBitsToInt(*(const DWORD *)(p1 + 4));
    x2 = FloatBitsToInt(*(const DWORD *)(p2 + 0));
    y2 = FloatBitsToInt(*(const DWORD *)(p2 + 4));
    area = (x1 - x0) * (y2 - y0) - (x2 - x0) * (y1 - y0);
    if (!area) return;
    minX = x0; if (x1 < minX) minX = x1; if (x2 < minX) minX = x2;
    minY = y0; if (y1 < minY) minY = y1; if (y2 < minY) minY = y2;
    maxX = x0; if (x1 > maxX) maxX = x1; if (x2 > maxX) maxX = x2;
    maxY = y0; if (y1 > maxY) maxY = y1; if (y2 > maxY) maxY = y2;
    if (minX < 0) minX = 0;
    if (minY < 0) minY = 0;
    if (maxX >= (LONG)rt->width) maxX = (LONG)rt->width - 1;
    if (maxY >= (LONG)rt->height) maxY = (LONG)rt->height - 1;
    base = (UCHAR *)rt->fpVidMem;
    for (y = minY; y <= maxY; ++y) {
        ULONG *row32 = (ULONG *)(base + y * rt->pitch);
        USHORT *row16 = (USHORT *)(base + y * rt->pitch);
        USHORT c16 = (USHORT)(((color >> 8) & 0xF800UL) |
                              ((color >> 5) & 0x07E0UL) |
                              ((color >> 3) & 0x001FUL));
        for (x = minX; x <= maxX; ++x) {
            LONG w0 = (x1 - x) * (y2 - y) - (x2 - x) * (y1 - y);
            LONG w1 = (x2 - x) * (y0 - y) - (x0 - x) * (y2 - y);
            LONG w2 = (x0 - x) * (y1 - y) - (x1 - x) * (y0 - y);
            BOOL in = (area > 0) ? (w0 >= 0 && w1 >= 0 && w2 >= 0)
                                 : (w0 <= 0 && w1 <= 0 && w2 <= 0);
            if (in) {
                if (rt->bpp == 32) row32[x] = color;
                else row16[x] = c16;
            }
        }
    }
}

static VOID VagRasterPrimitivesEx(VAG_D3D_CTX *ctx, VAG_SURF_ENTRY *rt,
                                  const VAG_DRAW_CALL *dc, const VAG_VTX_LAYOUT *lay)
{
    ULONG t;
    DWORD *rs = ctx->rs;
    for (t = 0; t < dc->primCount; ++t) {
        const UCHAR *p0, *p1, *p2;
        if (!VagFetchTriVertices(dc, t, &p0, &p1, &p2)) return;
        RasterTriEx(rt, lay, p0, p1, p2,
                    rs[VAG_D3DRS_ALPHATESTENABLE],
                    rs[VAG_D3DRS_ALPHAFUNC],
                    rs[VAG_D3DRS_ALPHAREF]);
    }
}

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
    ULONG i;
    if (!d) return DDHAL_DRIVER_NOTHANDLED;
    for (i = 0; i < d->dwSCnt; ++i) {
        DD_SURFACE_LOCAL *lcl = d->lplpSList ? d->lplpSList[i] : NULL;
        DD_SURFACE_GLOBAL *gbl = lcl ? lcl->lpGbl : NULL;
        if (!lcl || !gbl) continue;
        if (lcl->ddsCaps.dwCaps & DDSCAPS_PRIMARYSURFACE) continue;
        if (gbl->fpVidMem == 0 && gbl->wWidth > 0 && gbl->wHeight > 0) {
            /* Keep user-mem allocation for LockRect visibility; guard kernel writes against sentinel 0x4 */
            ULONG bpp = gbl->ddpfSurface.dwRGBBitCount ? gbl->ddpfSurface.dwRGBBitCount : 32;
            LONG pitch = gbl->lPitch > 0 ? gbl->lPitch : (LONG)(gbl->wWidth * ((bpp + 7) / 8));
            ULONG size = (ULONG)pitch * gbl->wHeight;
            {
                PVOID mem = EngAllocUserMem(size, 'DgaV');
                if (mem) {
                    ZeroBytes(mem, size);
                    gbl->lPitch = pitch;
                    gbl->dwUserMemSize = size;
                    gbl->fpVidMem = (FLATPTR)mem;
                    gbl->dwReserved1 = (ULONG_PTR)mem; /* mark EngAllocUserMem-owned */
                    if (d->lpDDSurfaceDesc) d->lpDDSurfaceDesc->lPitch = pitch;
                }
            }
        }
    }
    d->ddRVal = DD_OK;
    return DDHAL_DRIVER_HANDLED;
}

static DWORD APIENTRY VagDD_DestroySurface(PDD_DESTROYSURFACEDATA d)
{
    ULONG i;
    if (!d) return DDHAL_DRIVER_NOTHANDLED;
    if (d->lpDDSurface) {
        DD_SURFACE_GLOBAL *gbl = d->lpDDSurface->lpGbl;
        DWORD handle = d->lpDDSurface->lpSurfMore
            ? d->lpDDSurface->lpSurfMore->dwSurfaceHandle : 0;
        if (gbl && gbl->fpVidMem >= 0x10000UL) {
            VAG_D3D_CTX *ctx = VagFindCtxForRt(handle, (ULONG)gbl->fpVidMem);
            if (ctx) {
                if (ctx->nptRing.rtValid && ctx->nptRing.rtDirty) {
                    (VOID)VagMetalSyncToPtr(ctx, (PUCHAR)gbl->fpVidMem, gbl->lPitch);
                }
                ctx->nptRing.rtValid = FALSE;
                ctx->nptRing.rtDirty = FALSE;
                ctx->nptRing.rtHandle = 0;
                ctx->nptRing.rtFpVidMem = 0;
            }
        }
        for (i = 0; i < VAG_MAX_SURFACES; ++i) {
            if (g_surfaces[i].active &&
                (g_surfaces[i].lcl == d->lpDDSurface || (gbl && g_surfaces[i].gbl == gbl))) {
                g_surfaces[i].active = FALSE;
                g_surfaces[i].lcl = NULL;
                g_surfaces[i].gbl = NULL;
                g_surfaces[i].fpVidMem = 0;
                g_surfaces[i].neptuneResId = 0;
            }
        }
        if (gbl && gbl->dwReserved1) {
            EngFreeUserMem((PVOID)gbl->dwReserved1);
            gbl->dwReserved1 = 0;
            gbl->fpVidMem = 0;
        }
    }
    d->ddRVal = DD_OK;
    return DDHAL_DRIVER_HANDLED;
}

static DWORD APIENTRY VagDD_Lock(PDD_LOCKDATA d)
{
    DD_SURFACE_GLOBAL *gbl;
    if (!d || !d->lpDDSurface || !d->lpDDSurface->lpGbl) return DDHAL_DRIVER_NOTHANDLED;
    gbl = d->lpDDSurface->lpGbl;
    if (gbl->fpVidMem >= 0x10000UL) {
        DWORD handle = d->lpDDSurface->lpSurfMore
            ? d->lpDDSurface->lpSurfMore->dwSurfaceHandle : 0;
        VAG_D3D_CTX *ctx = VagFindCtxForRt(handle, (ULONG)gbl->fpVidMem);
        if (ctx) {
            if (ctx->nptRing.rtValid && ctx->nptRing.rtDirty) {
                (VOID)VagMetalSyncToPtr(ctx, (PUCHAR)gbl->fpVidMem, gbl->lPitch);
            }
            if (!(d->dwFlags & DDLOCK_READONLY)) {
                /* App may write fpVidMem; next GPU op must re-upload it. */
                ctx->nptRing.rtValid = FALSE;
                ctx->nptRing.rtDirty = FALSE;
            }
        }
        if (!(d->dwFlags & DDLOCK_READONLY)) {
            VAG_SURF_ENTRY *se = FindSurfaceByGbl(gbl);
            if (se) se->version++;
        }
    }
    d->lpSurfData = (LPVOID)gbl->fpVidMem;
    d->ddRVal = DD_OK;
    return DDHAL_DRIVER_HANDLED;
}

static DWORD APIENTRY VagDD_Unlock(PDD_UNLOCKDATA d)
{
    if (!d) return DDHAL_DRIVER_NOTHANDLED;
    if (d->lpDDSurface && d->lpDDSurface->lpGbl) {
        VAG_SURF_ENTRY *se = FindSurfaceByGbl(d->lpDDSurface->lpGbl);
        if (se) se->version++;
    }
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
    /* CPU-side Blt: flush any deferred GPU content on source and dest. */
    if (dstGbl->fpVidMem >= 0x10000UL) {
        DWORD dh = d->lpDDDestSurface->lpSurfMore
            ? d->lpDDDestSurface->lpSurfMore->dwSurfaceHandle : 0;
        VAG_D3D_CTX *ctx = VagFindCtxForRt(dh, (ULONG)dstGbl->fpVidMem);
        if (ctx) {
            if (ctx->nptRing.rtValid && ctx->nptRing.rtDirty) {
                (VOID)VagMetalSyncToPtr(ctx, (PUCHAR)dstGbl->fpVidMem, dstGbl->lPitch);
            }
            ctx->nptRing.rtValid = FALSE;
            ctx->nptRing.rtDirty = FALSE;
        }
    }
    if (d->lpDDSrcSurface && d->lpDDSrcSurface->lpGbl &&
        d->lpDDSrcSurface->lpGbl->fpVidMem >= 0x10000UL) {
        DWORD sh = d->lpDDSrcSurface->lpSurfMore
            ? d->lpDDSrcSurface->lpSurfMore->dwSurfaceHandle : 0;
        VAG_D3D_CTX *ctx = VagFindCtxForRt(sh, (ULONG)d->lpDDSrcSurface->lpGbl->fpVidMem);
        if (ctx && ctx->nptRing.rtValid && ctx->nptRing.rtDirty) {
            (VOID)VagMetalSyncToPtr(ctx, (PUCHAR)d->lpDDSrcSurface->lpGbl->fpVidMem,
                                    d->lpDDSrcSurface->lpGbl->lPitch);
        }
    }
    {
        VAG_SURF_ENTRY *dse = FindSurfaceByGbl(dstGbl);
        if (dse) dse->version++;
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
    PDD_SURFACE_LOCAL lcl;
    PDD_SURFACE_GLOBAL gbl;
    DWORD handle;
    VAG_SURF_ENTRY *s;

    if (!d) return DDHAL_DRIVER_NOTHANDLED;
    lcl = d->lpDDSLcl;
    if (!lcl || !lcl->lpSurfMore) {
        d->ddRVal = DD_OK;
        return DDHAL_DRIVER_HANDLED;
    }
    handle = lcl->lpSurfMore->dwSurfaceHandle;
    if (!handle) {
        d->ddRVal = DD_OK;
        return DDHAL_DRIVER_HANDLED;
    }
    gbl = lcl->lpGbl;
    s = AllocSurface(d->lpDDLcl, handle);
    if (!s) {
        d->ddRVal = DDERR_OUTOFMEMORY;
        return DDHAL_DRIVER_HANDLED;
    }
    s->lcl = lcl;
    s->gbl = gbl;
    s->ddsCaps = lcl->ddsCaps.dwCaps;
    if (gbl) {
        s->width = gbl->wWidth;
        s->height = gbl->wHeight;
        s->pitch = gbl->lPitch;
        s->bpp = gbl->ddpfSurface.dwRGBBitCount ? gbl->ddpfSurface.dwRGBBitCount : 32;
        s->fpVidMem = (gbl->fpVidMem >= 0x10000UL) ? gbl->fpVidMem : 0;
    }
    s->version++;
    if (!s->version) s->version = 1;
    d->ddRVal = DD_OK;
    return DDHAL_DRIVER_HANDLED;
}

static DWORD APIENTRY VagDD_DestroyDDLocal(PDD_DESTROYDDLOCALDATA d)
{
    if (!d) return DDHAL_DRIVER_NOTHANDLED;
    FreeSurfacesForLocal(d->pDDLcl);
    d->ddRVal = DD_OK;
    return DDHAL_DRIVER_HANDLED;
}

/* ---- Direct3D HAL / DP2 Callbacks ---- */

static DWORD APIENTRY VagD3D_ContextCreate(LPD3DNTHAL_CONTEXTCREATEDATA d)
{
    ULONG i;
    VAG_D3D_CTX *ctx;
    if (!d) return DDHAL_DRIVER_NOTHANDLED;
    for (i = 0; i < VAG_MAX_D3D_CTX; ++i) {
        if (!g_contexts[i].active) {
            ctx = &g_contexts[i];
            ZeroBytes(ctx, sizeof(*ctx));
            ctx->active = TRUE;
            ctx->ddlcl = d->lpDDLcl;
            ctx->rs[VAG_D3DRS_FILLMODE] = 3;         /* SOLID */
            ctx->rs[VAG_D3DRS_SRCBLEND] = 5;         /* SRCALPHA */
            ctx->rs[VAG_D3DRS_DESTBLEND] = 6;        /* INVSRCALPHA */
            ctx->rs[VAG_D3DRS_CULLMODE] = 3;         /* CCW */
            ctx->rs[VAG_D3DRS_COLORWRITEENABLE] = 0xF;
            ctx->rs[VAG_D3DRS_BLENDOP] = 1;          /* ADD */
            ctx->scissorValid = FALSE;
            {
                HANDLE mp = (d->lpDDLcl && d->lpDDLcl->lpGbl && d->lpDDLcl->lpGbl->dhpdev)
                    ? ((VAG_PDEV_DD *)d->lpDDLcl->lpGbl->dhpdev)->miniport
                    : g_ddMiniport;
                if (mp) {
                    VAG_NPT_REQ req;
                    ZeroBytes(&req, sizeof(req));
                    req.op = VAG_NPT_OP_CTX_CREATE;
                    req.name[0] = 'v'; req.name[1] = 'a'; req.name[2] = 'g';
                    req.name[3] = 'd'; req.name[4] = 'd';
                    ctx->miniport = mp;
                    if (VagNptCall(mp, &req) && req.ctxId) {
                        ctx->neptuneCtxId = req.ctxId;
                    }
                }
            }
            if (d->lpDDSLcl && d->lpDDSLcl->lpSurfMore) {
                ctx->rtHandle = d->lpDDSLcl->lpSurfMore->dwSurfaceHandle;
            }
            if (d->lpDDSZLcl && d->lpDDSZLcl->lpSurfMore) {
                ctx->dsHandle = d->lpDDSZLcl->lpSurfMore->dwSurfaceHandle;
            }
            d->dwhContext = (ULONG_PTR)(i + 1);
            d->ddrval = DD_OK;
            return DDHAL_DRIVER_HANDLED;
        }
    }
    d->dwhContext = 0;
    d->ddrval = DDERR_OUTOFMEMORY;
    return DDHAL_DRIVER_HANDLED;
}

static DWORD APIENTRY VagD3D_ContextDestroy(LPD3DNTHAL_CONTEXTDESTROYDATA d)
{
    if (!d) return DDHAL_DRIVER_NOTHANDLED;
    if (d->dwhContext >= 1 && d->dwhContext <= VAG_MAX_D3D_CTX) {
        VAG_D3D_CTX *ctx = &g_contexts[d->dwhContext - 1];
        VagMetalShutdown(ctx);
        ctx->active = FALSE;
        d->ddrval = DD_OK;
    } else {
        d->ddrval = DDERR_INVALIDPARAMS;
    }
    return DDHAL_DRIVER_HANDLED;
}

#if VAG_METAL_CLEAR
static ULONG VagComputeReadBlobSize(ULONG w, ULONG h, ULONG bppBytes)
{
    ULONG pitch;
    ULONG raw;
    if (!w || !h || (bppBytes != 2UL && bppBytes != 4UL) ||
        w > 8192UL || h > 8192UL) return 0;
    pitch = (w * bppBytes + 255UL) & ~255UL;
    raw = pitch * h;
    if (raw < pitch || raw > VAG_NPT_MAX_BLOB_BYTES - 4095UL) return 0;
    return (raw + 4095UL) & ~4095UL;
}

static BOOL VagMetalEnsureDevice(VAG_D3D_CTX *ctx, ULONG w, ULONG h, ULONG bppBytes)
{
    VAG_NPT_RING *r = &ctx->nptRing;
    ULONG fl = 0;
    ULONG readBytes;

    if (r->dead || !ctx->neptuneCtxId || !ctx->miniport) return FALSE;
    if (r->devReady) return TRUE;

    readBytes = VagComputeReadBlobSize(w, h, bppBytes);
    if (!readBytes) return FALSE;

    if (!r->open) {
        if (!VagNptRingOpen(r, ctx->miniport, ctx->neptuneCtxId, readBytes)) {
            return FALSE;
        }
    }
    if (!VagNptCmdCreateDevice(r, &fl)) {
        VagNptRingClose(r);
        return FALSE;
    }
    return TRUE;
}

static BOOL VagMetalEnsureTarget(VAG_D3D_CTX *ctx, VAG_SURF_ENTRY *rt)
{
    VAG_NPT_RING *r = &ctx->nptRing;
    ULONG needed, bppBytes, dxgiFmt;
    if (!r->devReady || !rt || !rt->width || !rt->height) return FALSE;
    if (rt->bpp == 32UL) {
        bppBytes = 4UL;
        dxgiFmt = VAG_DXGI_FORMAT_B8G8R8A8_UNORM;
    } else if (rt->bpp == 16UL) {
        bppBytes = 2UL;
        dxgiFmt = VAG_DXGI_FORMAT_B5G6R5_UNORM;
    } else {
        return FALSE;
    }
    needed = VagComputeReadBlobSize(rt->width, rt->height, bppBytes);
    if (!needed || needed > r->readSize) return FALSE;

    if (r->rtHandle == rt->handle &&
        r->rtW == rt->width &&
        r->rtH == rt->height &&
        r->rtBpp == bppBytes &&
        r->rtFpVidMem == (ULONG)rt->fpVidMem &&
        r->rtTexId && r->rtvId && r->stgTexId) {
        return TRUE;
    }

    if (r->rtValid && r->rtDirty && r->rtHandle && r->rtFpVidMem) {
        VAG_SURF_ENTRY *oldRt = FindSurface(ctx->ddlcl, r->rtHandle);
        if (oldRt && oldRt->fpVidMem >= 0x10000UL &&
            (ULONG)oldRt->fpVidMem == r->rtFpVidMem) {
            (VOID)VagMetalSyncToPtr(ctx, (PUCHAR)oldRt->fpVidMem, oldRt->pitch);
        }
    }
    r->rtValid = FALSE;
    r->rtDirty = FALSE;
    if (r->rtvId)    { VagNptCmdRelease(r, r->rtvId);    r->rtvId = 0; }
    if (r->stgTexId) { VagNptCmdRelease(r, r->stgTexId); r->stgTexId = 0; }
    if (r->rtTexId)  { VagNptCmdRelease(r, r->rtTexId);  r->rtTexId = 0; }
    r->rtHandle = 0;
    r->rtFpVidMem = 0;

    if (!VagNptCmdCreateTex2d(r, rt->width, rt->height, dxgiFmt,
                              VAG_D3D11_USAGE_DEFAULT, VAG_D3D11_BIND_RENDER_TARGET,
                              0UL, &r->rtTexId)) {
        return FALSE;
    }
    if (!VagNptCmdCreateTex2d(r, rt->width, rt->height, dxgiFmt,
                              VAG_D3D11_USAGE_STAGING, 0UL,
                              VAG_D3D11_CPU_ACCESS_READ, &r->stgTexId)) {
        return FALSE;
    }
    if (!VagNptCmdCreateRtv(r, r->rtTexId, &r->rtvId)) {
        return FALSE;
    }
    r->rtHandle = rt->handle;
    r->rtW = rt->width;
    r->rtH = rt->height;
    r->rtBpp = bppBytes;
    r->rtFpVidMem = (ULONG)rt->fpVidMem;
    return TRUE;
}

static BOOL VagMetalUploadTarget(VAG_D3D_CTX *ctx, VAG_SURF_ENTRY *rt)
{
    VAG_NPT_RING *r = &ctx->nptRing;
    if (!r->open || !r->rtTexId || !rt || rt->fpVidMem < 0x10000UL || !r->rtBpp)
        return FALSE;
    if (!VagNptCmdUpdateTex2d(r, r->rtTexId, rt->width, rt->height, r->rtBpp,
                              (const UCHAR *)rt->fpVidMem, rt->pitch)) {
        return FALSE;
    }
    r->rtValid = TRUE;
    r->rtDirty = FALSE;
    return TRUE;
}

/* ---- Zero-float TLVERTEX (XYZRHW+DIFFUSE) -> clip-space VTX4 ---- */
typedef struct {
    ULONG x, y, z;
    ULONG u, v;
    ULONG r, g, b, a;
} VAG_VTX4;

static LONG VagFloatBitsToFixedQ16(ULONG bits)
{
    ULONG sign, exp, mant;
    LONG shift;
    ULONG fixed;

    exp = (bits >> 23) & 0xFFUL;
    if (exp == 0) return 0; /* zero / denormal */
    sign = bits & 0x80000000UL;
    mant = (bits & 0x007FFFFFUL) | 0x00800000UL;
    shift = (LONG)exp - 134; /* value * 2^16 = mant * 2^(exp-134) */
    if (shift > 7) {
        return sign ? (LONG)0x80000000UL : 0x7FFFFFFFL;
    }
    if (shift >= 0) {
        fixed = mant << shift;
    } else {
        if (-shift >= 32) fixed = 0;
        else fixed = mant >> (-shift);
    }
    return sign ? -(LONG)fixed : (LONG)fixed;
}

static ULONG VagFixedQ16ToFloatBits(LONG v)
{
    ULONG sign = 0;
    ULONG mag;
    ULONG k, exp, mant;

    if (v == 0) return 0;
    if (v < 0) {
        sign = 0x80000000UL;
        mag = (ULONG)(-(v + 1)) + 1UL;
    } else {
        mag = (ULONG)v;
    }
    k = 0;
    while ((mag >> (k + 1)) != 0) ++k;
    exp = k + 127UL - 16UL;
    if (k <= 23UL) mant = (mag << (23UL - k)) & 0x007FFFFFUL;
    else mant = (mag >> (k - 23UL)) & 0x007FFFFFUL;
    return sign | (exp << 23) | mant;
}

static ULONG VagClipXFromFixed(LONG xFixed, ULONG width)
{
    LONG ratio;
    if (!width) return 0;
    ratio = xFixed / (LONG)width;
    if (ratio > 131072L) ratio = 131072L;
    if (ratio < -131072L) ratio = -131072L;
    return VagFixedQ16ToFloatBits((ratio << 1) - 65536L);
}

static ULONG VagClipYFromFixed(LONG yFixed, ULONG height)
{
    LONG ratio;
    if (!height) return 0;
    ratio = yFixed / (LONG)height;
    if (ratio > 131072L) ratio = 131072L;
    if (ratio < -131072L) ratio = -131072L;
    return VagFixedQ16ToFloatBits(65536L - (ratio << 1));
}

static VOID VagMetalConvertVertex(VAG_VTX4 *out, const VAG_VTX_LAYOUT *lay,
                                  const UCHAR *in, ULONG w, ULONG h)
{
    DWORD xb = *(const DWORD *)(in + 0);
    DWORD yb = *(const DWORD *)(in + 4);
    DWORD zb = *(const DWORD *)(in + 8);
    DWORD color = lay->hasColor ? *(const DWORD *)(in + lay->colorOff) : 0xFFFFFFFFUL;
    LONG xf = VagFloatBitsToFixedQ16(xb);
    LONG yf = VagFloatBitsToFixedQ16(yb);
    ULONG z = zb;
    out->x = VagClipXFromFixed(xf, w);
    out->y = VagClipYFromFixed(yf, h);
    if (z & 0x80000000UL) z = 0UL;
    if (z > 0x3F800000UL) z = 0x3F800000UL;
    out->z = z;
    if (lay->hasUv) {
        out->u = *(const DWORD *)(in + lay->uvOff);
        out->v = *(const DWORD *)(in + lay->uvOff + 4);
    } else {
        out->u = 0UL;
        out->v = 0UL;
    }
#ifdef VAG_METAL_SMOKING_GUN_TRI_COLOR
    {
        DWORD tc = VAG_METAL_SMOKING_GUN_TRI_COLOR;
        out->r = VagByteToFloatBits((tc >> 16) & 0xFFUL);
        out->g = VagByteToFloatBits((tc >> 8)  & 0xFFUL);
        out->b = VagByteToFloatBits( tc        & 0xFFUL);
        out->a = VagByteToFloatBits((tc >> 24) & 0xFFUL);
    }
#else
    out->r = VagByteToFloatBits((color >> 16) & 0xFFUL);
    out->g = VagByteToFloatBits((color >> 8)  & 0xFFUL);
    out->b = VagByteToFloatBits( color        & 0xFFUL);
    out->a = VagByteToFloatBits((color >> 24) & 0xFFUL);
#endif
}

static VOID VagFillSolidQuad(VAG_VTX4 *v, LONG x0, LONG y0, LONG x1, LONG y1,
                             ULONG r, ULONG g, ULONG b, ULONG a,
                             ULONG w, ULONG h)
{
    ULONG cx0, cx1, cy0, cy1;
    ULONG i;
    cx0 = VagClipXFromFixed(x0 * 65536L, w);
    cx1 = VagClipXFromFixed(x1 * 65536L, w);
    cy0 = VagClipYFromFixed(y0 * 65536L, h);
    cy1 = VagClipYFromFixed(y1 * 65536L, h);
    v[0].x = cx0; v[0].y = cy0;
    v[1].x = cx1; v[1].y = cy0;
    v[2].x = cx0; v[2].y = cy1;
    v[3].x = cx1; v[3].y = cy0;
    v[4].x = cx1; v[4].y = cy1;
    v[5].x = cx0; v[5].y = cy1;
    for (i = 0; i < 6UL; ++i) {
        v[i].z = 0x3F000000UL; /* 0.5f */
        v[i].u = 0UL;
        v[i].v = 0UL;
        v[i].r = r;
        v[i].g = g;
        v[i].b = b;
        v[i].a = a;
    }
}

static ULONG VagMapBlendFactor(ULONG f)
{
    if (f >= 1UL && f <= 11UL) return f;
    if (f == 14UL || f == 15UL) return f;
    if (f == 12UL) return 6UL; /* BOTHINVSRCALPHA -> INV_SRC_ALPHA */
    if (f == 13UL) return 5UL; /* BOTHSRCALPHA -> SRC_ALPHA */
    return 0UL;
}

static BOOL VagMetalGetBlendId(VAG_D3D_CTX *ctx, ULONG enable, ULONG src,
                               ULONG dst, ULONG op, ULONG mask, ULONGLONG *outId)
{
    VAG_NPT_RING *r = &ctx->nptRing;
    ULONG key, i, slot;
    ULONGLONG id = 0;
    key = (enable ? 1UL : 0UL) | ((src & 0xFUL) << 1) | ((dst & 0xFUL) << 5) |
          ((op & 0x7UL) << 9) | ((mask & 0xFUL) << 12);
    for (i = 0; i < 8UL; ++i) {
        if (r->blendId[i] && r->blendKey[i] == key) {
            *outId = r->blendId[i];
            return TRUE;
        }
    }
    if (!VagNptCmdCreateBlendState(r, enable, src, dst, op, mask, &id)) return FALSE;
    slot = r->blendNext & 7UL;
    r->blendNext++;
    if (r->blendId[slot]) VagNptCmdRelease(r, r->blendId[slot]);
    r->blendId[slot] = id;
    r->blendKey[slot] = key;
    r->blendCount++;
    *outId = id;
    return TRUE;
}

static BOOL VagMetalGetRsId(VAG_D3D_CTX *ctx, ULONG fill, ULONG cull,
                            ULONG scissor, ULONGLONG *outId)
{
    VAG_NPT_RING *r = &ctx->nptRing;
    ULONG key, i, slot;
    ULONGLONG id = 0;
    key = (fill & 3UL) | ((cull & 3UL) << 2) | ((scissor ? 1UL : 0UL) << 4);
    for (i = 0; i < 4UL; ++i) {
        if (r->rsStateId[i] && r->rsKey[i] == key) {
            *outId = r->rsStateId[i];
            return TRUE;
        }
    }
    if (!VagNptCmdCreateRasterizerState(r, fill, cull, scissor, &id)) return FALSE;
    slot = r->rsNext & 3UL;
    r->rsNext++;
    if (r->rsStateId[slot]) VagNptCmdRelease(r, r->rsStateId[slot]);
    r->rsStateId[slot] = id;
    r->rsKey[slot] = key;
    r->rsCount++;
    *outId = id;
    return TRUE;
}

static BOOL VagMetalDrawStatesSupported(VAG_D3D_CTX *ctx)
{
    DWORD *rs = ctx->rs;
    if (rs[VAG_D3DRS_ALPHABLENDENABLE]) {
        if (!VagMapBlendFactor(rs[VAG_D3DRS_SRCBLEND])) return FALSE;
        if (!VagMapBlendFactor(rs[VAG_D3DRS_DESTBLEND])) return FALSE;
        if (rs[VAG_D3DRS_BLENDOP] < 1 || rs[VAG_D3DRS_BLENDOP] > 5) return FALSE;
    }
    return TRUE;
}

static BOOL VagMetalApplyDrawStates(VAG_D3D_CTX *ctx, VAG_SURF_ENTRY *rt)
{
    VAG_NPT_RING *r = &ctx->nptRing;
    DWORD *rs = ctx->rs;
    ULONG fill, cull, scissorOn, mask, src, dst, op, enable;
    ULONGLONG blendId = 0, rsId = 0;
    RECT sr;

    fill = (rs[VAG_D3DRS_FILLMODE] == 2UL) ? 2UL : 3UL; /* WIREFRAME / SOLID */
    /* D3D11 cull enum matches D3D9 with FrontCounterClockwise=FALSE. */
    cull = rs[VAG_D3DRS_CULLMODE];
    if (cull < 1UL || cull > 3UL) cull = 1UL;
    scissorOn = rs[VAG_D3DRS_SCISSORTESTENABLE] ? 1UL : 0UL;
    mask = rs[VAG_D3DRS_COLORWRITEENABLE] & 0xFUL;
    enable = rs[VAG_D3DRS_ALPHABLENDENABLE] ? 1UL : 0UL;
    if (enable) {
        src = VagMapBlendFactor(rs[VAG_D3DRS_SRCBLEND]);
        dst = VagMapBlendFactor(rs[VAG_D3DRS_DESTBLEND]);
        op = rs[VAG_D3DRS_BLENDOP];
        if (!src || !dst || op < 1UL || op > 5UL) return FALSE;
    } else {
        src = 5UL;
        dst = 6UL;
        op = 1UL;
    }

    if (!VagMetalGetBlendId(ctx, enable, src, dst, op, mask, &blendId)) return FALSE;
    if (!VagMetalGetRsId(ctx, fill, cull, scissorOn, &rsId)) return FALSE;
    if (!VagNptCmdOmSetBlend(r, blendId, 0xFFFFFFFFUL)) return FALSE;
    if (!VagNptCmdRsSetState(r, rsId)) return FALSE;
    if (scissorOn) {
        if (ctx->scissorValid) sr = ctx->scissor;
        else {
            sr.left = 0;
            sr.top = 0;
            sr.right = (LONG)rt->width;
            sr.bottom = (LONG)rt->height;
        }
        if (sr.left < 0) sr.left = 0;
        if (sr.top < 0) sr.top = 0;
        if (sr.right > (LONG)rt->width) sr.right = (LONG)rt->width;
        if (sr.bottom > (LONG)rt->height) sr.bottom = (LONG)rt->height;
        if (!VagNptCmdRsSetScissor(r, sr.left, sr.top, sr.right, sr.bottom)) return FALSE;
    }
    return TRUE;
}

static BOOL VagMetalApplyClearStates(VAG_D3D_CTX *ctx)
{
    VAG_NPT_RING *r = &ctx->nptRing;
    ULONGLONG blendId = 0, rsId = 0;
    if (!VagMetalGetBlendId(ctx, 0UL, 5UL, 6UL, 1UL, 0xFUL, &blendId)) return FALSE;
    if (!VagMetalGetRsId(ctx, 3UL, 1UL, 0UL, &rsId)) return FALSE;
    if (!VagNptCmdOmSetBlend(r, blendId, 0xFFFFFFFFUL)) return FALSE;
    if (!VagNptCmdRsSetState(r, rsId)) return FALSE;
    return TRUE;
}

static BOOL VagMetalEnsurePipeline(VAG_D3D_CTX *ctx);

static BOOL VagMetalClear(VAG_D3D_CTX *ctx, VAG_SURF_ENTRY *rt,
                          DWORD color, const RECT *rects, ULONG count)
{
    VAG_NPT_RING *r = &ctx->nptRing;
    ULONG rgba[4];
    DWORD useColor = color;
    BOOL full = FALSE;
    ULONG ri;

    if (!rt || (rt->bpp != 32 && rt->bpp != 16) || rt->fpVidMem < 0x10000UL ||
        !rt->width || !rt->height ||
        rt->pitch < (LONG)(rt->width * (rt->bpp / 8UL))) {
        return FALSE;
    }
    if (count == 0 || !rects) {
        full = TRUE;
    } else if (count == 1 && rects[0].left <= 0 && rects[0].top <= 0 &&
               rects[0].right >= (LONG)rt->width &&
               rects[0].bottom >= (LONG)rt->height) {
        full = TRUE;
    }

    if (!VagMetalEnsureDevice(ctx, rt->width, rt->height, rt->bpp / 8UL)) {
        ++r->metalFallback;
        return FALSE;
    }
    if (!VagMetalEnsureTarget(ctx, rt)) {
        VagNptRingClose(r);
        ++r->metalFallback;
        return FALSE;
    }

#ifdef VAG_METAL_SMOKING_GUN_COLOR
    useColor = VAG_METAL_SMOKING_GUN_COLOR;
#endif
    rgba[0] = VagByteToFloatBits((useColor >> 16) & 0xFFUL); /* R */
    rgba[1] = VagByteToFloatBits((useColor >> 8)  & 0xFFUL); /* G */
    rgba[2] = VagByteToFloatBits( useColor        & 0xFFUL); /* B */
    rgba[3] = VagByteToFloatBits((useColor >> 24) & 0xFFUL); /* A */

    if (full) {
        if (!VagNptCmdOmSetRt(r, r->rtvId, 0) ||
            !VagNptCmdClearRtv(r, r->rtvId, rgba)) {
            VagNptRingClose(r);
            ++r->metalFallback;
            return FALSE;
        }
        r->rtValid = TRUE;
        r->rtDirty = TRUE;
        ++r->metalClearOk;
        return TRUE;
    }

    /* Partial clear: keep target content, then draw solid quads over rects. */
    if (!r->rtValid) {
        if (!VagMetalUploadTarget(ctx, rt)) {
            VagNptRingClose(r);
            ++r->metalFallback;
            return FALSE;
        }
    }
    if (!VagMetalEnsurePipeline(ctx)) {
        ++r->metalFallback;
        return FALSE;
    }
    if (!VagMetalApplyClearStates(ctx) ||
        !VagNptCmdOmSetRt(r, r->rtvId, 0) ||
        !VagNptCmdRsSetViewport(r, 0UL, 0UL, rt->width, rt->height) ||
        !VagNptCmdIaSetIl(r, r->ilId) ||
        !VagNptCmdIaSetVb(r, 0UL, r->vbId, (ULONG)sizeof(VAG_VTX4), 0UL) ||
        !VagNptCmdIaSetTopology(r, VAG_D3D11_PRIMITIVE_TRIANGLELIST) ||
        !VagNptCmdVsSetShader(r, r->vsId) ||
        !VagNptCmdPsSetShader(r, r->psId)) {
        VagNptRingClose(r);
        ++r->metalFallback;
        return FALSE;
    }
    for (ri = 0; ri < count; ++ri) {
        RECT rc = rects[ri];
        VAG_VTX4 verts[6];
        if (rc.left < 0) rc.left = 0;
        if (rc.top < 0) rc.top = 0;
        if (rc.right > (LONG)rt->width) rc.right = (LONG)rt->width;
        if (rc.bottom > (LONG)rt->height) rc.bottom = (LONG)rt->height;
        if (rc.right <= rc.left || rc.bottom <= rc.top) continue;
        VagFillSolidQuad(verts, rc.left, rc.top, rc.right, rc.bottom,
                         rgba[0], rgba[1], rgba[2], rgba[3],
                         rt->width, rt->height);
        if (!VagNptCmdUpdateBuffer(r, r->vbId, 0UL, (const VOID *)verts,
                                   (ULONG)sizeof(verts)) ||
            !VagNptCmdDraw(r, 6UL, 0UL)) {
            VagNptRingClose(r);
            ++r->metalFallback;
            return FALSE;
        }
    }
    r->rtDirty = TRUE;
    ++r->metalClearOk;
    return TRUE;
}

static BOOL VagMetalEnsurePipeline(VAG_D3D_CTX *ctx)
{
    VAG_NPT_RING *r = &ctx->nptRing;
    if (!r->devReady) return FALSE;
    if (r->pipelineReady) return TRUE;
    if (!VagNptCmdCreatePipeline(r)) {
        VagNptRingClose(r);
        return FALSE;
    }
    return TRUE;
}

#define VAG_METAL_TRIS_PER_BATCH 8UL

static ULONG VagMetalSelectTexMode(VAG_D3D_CTX *ctx, BOOL hasTex)
{
    DWORD *t = ctx->tss[0];
    ULONG colorOp, arg1, arg2;
    if (!hasTex) return 0UL;
    colorOp = t[VAG_TSS_COLOROP];
    arg1 = t[VAG_TSS_COLORARG1];
    arg2 = t[VAG_TSS_COLORARG2];
    if (colorOp == VAG_D3DTOP_SELECTARG1 && arg1 == VAG_D3DTA_TEXTURE) return 2UL;
    if (colorOp == VAG_D3DTOP_SELECTARG2 && arg2 == VAG_D3DTA_TEXTURE) return 2UL;
    if (colorOp == VAG_D3DTOP_SELECTARG1 && arg1 != VAG_D3DTA_TEXTURE) return 0UL;
    if (colorOp == VAG_D3DTOP_SELECTARG2 && arg2 != VAG_D3DTA_TEXTURE) return 0UL;
    return 1UL;
}

static ULONG VagMetalAlphaFuncIndex(VAG_D3D_CTX *ctx)
{
    DWORD *rs = ctx->rs;
    ULONG f;
    if (!rs[VAG_D3DRS_ALPHATESTENABLE]) return 0UL;
    f = rs[VAG_D3DRS_ALPHAFUNC];
    if (f >= 1UL && f <= 7UL) return f;
    return 0UL;
}

static BOOL VagMetalGetSamplerId(VAG_D3D_CTX *ctx, ULONG stage, ULONGLONG *outId)
{
    VAG_NPT_RING *r = &ctx->nptRing;
    DWORD *t = ctx->tss[stage];
    ULONG minF, magF, mipF, aniso, filter, addrU, addrV, border, hash, key, i, slot;
    ULONGLONG id = 0;
    minF = t[VAG_TSS_MINFILTER];
    magF = t[VAG_TSS_MAGFILTER];
    mipF = t[VAG_TSS_MIPFILTER];
    aniso = t[VAG_TSS_MAXANISOTROPY];
    if (aniso < 1UL) aniso = 1UL;
    if (aniso > 16UL) aniso = 16UL;
    if (minF == 3UL || magF == 3UL || mipF == 3UL) {
        filter = 0x55UL; /* ANISOTROPIC */
    } else {
        filter = (minF == 2UL ? 0x10UL : 0UL) |
                 (magF == 2UL ? 0x04UL : 0UL) |
                 (mipF == 2UL ? 0x01UL : 0UL);
    }
    addrU = t[VAG_TSS_ADDRESSU];
    if (addrU < 1UL || addrU > 5UL) addrU = 3UL;
    addrV = t[VAG_TSS_ADDRESSV];
    if (addrV < 1UL || addrV > 5UL) addrV = 3UL;
    border = t[VAG_TSS_BORDERCOLOR];
    hash = (border ^ (border >> 8) ^ (border >> 16) ^ (border >> 24)) & 0x1FFFUL;
    key = filter | (addrU << 8) | (addrV << 11) | (aniso << 14) | (hash << 19);
    for (i = 0; i < 8UL; ++i) {
        if (r->sampId[i] && r->sampKey[i] == key) {
            *outId = r->sampId[i];
            return TRUE;
        }
    }
    if (!VagNptCmdCreateSampler(r, filter, addrU, addrV, aniso, border, &id)) {
        return FALSE;
    }
    slot = r->sampNext & 7UL;
    r->sampNext++;
    if (r->sampId[slot]) VagNptCmdRelease(r, r->sampId[slot]);
    r->sampId[slot] = id;
    r->sampKey[slot] = key;
    *outId = id;
    return TRUE;
}

static BOOL VagMetalEnsureTexture(VAG_D3D_CTX *ctx, VAG_SURF_ENTRY *tex,
                                  ULONGLONG *outSrvId)
{
    VAG_NPT_RING *r = &ctx->nptRing;
    ULONG bppBytes, dxgiFmt, i, slot;
    VAG_NPT_TEX_ENTRY *e = NULL;
    if (!r->devReady || !tex || !tex->width || !tex->height ||
        tex->fpVidMem < 0x10000UL) {
        return FALSE;
    }
    if (tex->bpp == 32UL) {
        bppBytes = 4UL;
        dxgiFmt = VAG_DXGI_FORMAT_B8G8R8A8_UNORM;
    } else if (tex->bpp == 16UL) {
        bppBytes = 2UL;
        dxgiFmt = VAG_DXGI_FORMAT_B5G6R5_UNORM;
    } else {
        return FALSE;
    }
    if (tex->pitch < (LONG)(tex->width * bppBytes)) return FALSE;
    for (i = 0; i < VAG_NPT_TEX_CACHE; ++i) {
        if (r->texCache[i].texId && r->texCache[i].gen == tex->gen) {
            e = &r->texCache[i];
            break;
        }
    }
    if (!e) {
        slot = r->texNext & (VAG_NPT_TEX_CACHE - 1UL);
        r->texNext++;
        e = &r->texCache[slot];
        if (e->srvId) { VagNptCmdRelease(r, e->srvId); e->srvId = 0; }
        if (e->texId) { VagNptCmdRelease(r, e->texId); e->texId = 0; }
        ZeroBytes(e, sizeof(*e));
        if (!VagNptCmdCreateTex2d(r, tex->width, tex->height, dxgiFmt,
                                  VAG_D3D11_USAGE_DEFAULT,
                                  VAG_D3D11_BIND_SHADER_RESOURCE, 0UL, &e->texId)) {
            return FALSE;
        }
        if (!VagNptCmdCreateSrv(r, e->texId, &e->srvId)) {
            VagNptCmdRelease(r, e->texId);
            e->texId = 0;
            return FALSE;
        }
        e->gen = tex->gen;
        e->handle = tex->handle;
        e->w = tex->width;
        e->h = tex->height;
        e->bppBytes = bppBytes;
        e->version = 0;
    }
    if (e->version != tex->version) {
        if (!VagNptCmdUpdateTex2d(r, e->texId, tex->width, tex->height, bppBytes,
                                  (const UCHAR *)tex->fpVidMem, tex->pitch)) {
            return FALSE;
        }
        e->version = tex->version;
    }
    *outSrvId = e->srvId;
    return TRUE;
}

static BOOL VagMetalEnsurePs(VAG_D3D_CTX *ctx, ULONG mode, ULONG func,
                             ULONGLONG *outId)
{
    VAG_NPT_RING *r = &ctx->nptRing;
    ULONG idx;
    if (mode > 2UL || func > 7UL) return FALSE;
    if (mode == 0UL && func == 0UL) {
        if (!r->psId) return FALSE;
        *outId = r->psId;
        return TRUE;
    }
    idx = mode * 8UL + func;
    if (!r->psVarId[idx]) {
        if (!VagNptCmdCreatePsVariant(r, mode, func, &r->psVarId[idx])) {
            return FALSE;
        }
    }
    *outId = r->psVarId[idx];
    return TRUE;
}

static BOOL VagMetalDraw(VAG_D3D_CTX *ctx, VAG_SURF_ENTRY *rt,
                         const VAG_DRAW_CALL *dc, const VAG_VTX_LAYOUT *lay)
{
    VAG_NPT_RING *r = &ctx->nptRing;
    ULONG done = 0;
    ULONG texHandle, mode, func, ref;
    BOOL hasTex, useTex;
    VAG_SURF_ENTRY *texSurf = NULL;
    ULONGLONG srvId = 0, sampId = 0, psId = 0;

    if (!rt || !dc || !dc->vb || !dc->primCount || !dc->stride || !lay ||
        (rt->bpp != 32 && rt->bpp != 16) || rt->fpVidMem < 0x10000UL ||
        !rt->width || !rt->height ||
        rt->pitch < (LONG)(rt->width * (rt->bpp / 8UL))) {
        return FALSE;
    }
    if (dc->primType != 4UL && dc->primType != 5UL && dc->primType != 6UL) {
        return FALSE;
    }
    if (dc->ib && dc->ibStride != 2UL && dc->ibStride != 4UL) {
        return FALSE;
    }
    if (!VagMetalDrawStatesSupported(ctx)) {
        return FALSE;
    }

    if (!VagMetalEnsureDevice(ctx, rt->width, rt->height, rt->bpp / 8UL)) {
        ++r->metalTriFallback;
        return FALSE;
    }
    if (!VagMetalEnsureTarget(ctx, rt)) {
        VagNptRingClose(r);
        ++r->metalTriFallback;
        return FALSE;
    }
    if (!r->rtValid) {
        if (!VagMetalUploadTarget(ctx, rt)) {
            VagNptRingClose(r);
            ++r->metalTriFallback;
            return FALSE;
        }
    }
    if (!VagMetalEnsurePipeline(ctx)) {
        ++r->metalTriFallback;
        return FALSE;
    }

    texHandle = ctx->tss[0][VAG_TSS_TEXTUREMAP];
    if (texHandle) {
        texSurf = FindSurface(ctx->ddlcl, texHandle);
        if (texSurf && texSurf->fpVidMem >= 0x10000UL &&
            texSurf->width && texSurf->height &&
            (texSurf->bpp == 16UL || texSurf->bpp == 32UL)) {
            hasTex = TRUE;
        } else {
            hasTex = FALSE;
        }
    } else {
        hasTex = FALSE;
    }
    mode = VagMetalSelectTexMode(ctx, hasTex);
    useTex = (mode != 0UL) && hasTex;
    func = VagMetalAlphaFuncIndex(ctx);

    if (useTex) {
        if (!VagMetalEnsureTexture(ctx, texSurf, &srvId) ||
            !VagMetalGetSamplerId(ctx, 0UL, &sampId)) {
            VagNptRingClose(r);
            ++r->metalTriFallback;
            return FALSE;
        }
    }
    if (!VagMetalEnsurePs(ctx, mode, func, &psId)) {
        VagNptRingClose(r);
        ++r->metalTriFallback;
        return FALSE;
    }
    if (func != 0UL) {
        ULONG cbData[4];
        ref = ctx->rs[VAG_D3DRS_ALPHAREF] & 0xFFUL;
        if (!r->psCbId) {
            if (!VagNptCmdCreateCbBuffer(r, 16UL, &r->psCbId)) {
                VagNptRingClose(r);
                ++r->metalTriFallback;
                return FALSE;
            }
            r->psCbValid = FALSE;
        }
        if (!r->psCbValid || r->psCbRef != ref) {
            cbData[0] = VagByteToFloatBits(ref);
            cbData[1] = 0UL;
            cbData[2] = 0UL;
            cbData[3] = 0UL;
            if (!VagNptCmdUpdateCb(r, r->psCbId, cbData, 16UL)) {
                VagNptRingClose(r);
                ++r->metalTriFallback;
                return FALSE;
            }
            r->psCbRef = ref;
            r->psCbValid = TRUE;
        }
    }

    if (!VagMetalApplyDrawStates(ctx, rt) ||
        !VagNptCmdOmSetRt(r, r->rtvId, 0) ||
        !VagNptCmdRsSetViewport(r, 0UL, 0UL, rt->width, rt->height) ||
        !VagNptCmdIaSetIl(r, r->ilId) ||
        !VagNptCmdIaSetVb(r, 0UL, r->vbId, (ULONG)sizeof(VAG_VTX4), 0UL) ||
        !VagNptCmdIaSetTopology(r, VAG_D3D11_PRIMITIVE_TRIANGLELIST) ||
        !VagNptCmdVsSetShader(r, r->vsId) ||
        !VagNptCmdPsSetShader(r, psId)) {
        VagNptRingClose(r);
        ++r->metalTriFallback;
        return FALSE;
    }
    if (useTex) {
        if (!VagNptCmdPsSetSrv(r, 0UL, 1UL, srvId) ||
            !VagNptCmdPsSetSampler(r, 0UL, 1UL, sampId)) {
            VagNptRingClose(r);
            ++r->metalTriFallback;
            return FALSE;
        }
        r->lastSrvId = srvId;
        r->lastSampId = sampId;
    } else if (r->lastSrvId) {
        if (!VagNptCmdPsSetSrv(r, 0UL, 1UL, 0)) {
            VagNptRingClose(r);
            ++r->metalTriFallback;
            return FALSE;
        }
        r->lastSrvId = 0;
    }
    if (func != 0UL) {
        if (!VagNptCmdPsSetCb(r, 0UL, r->psCbId)) {
            VagNptRingClose(r);
            ++r->metalTriFallback;
            return FALSE;
        }
    }

    while (done < dc->primCount) {
        ULONG batch = dc->primCount - done;
        ULONG i, vcount, bytes;
        VAG_VTX4 verts[VAG_METAL_TRIS_PER_BATCH * 3UL];

        if (batch > VAG_METAL_TRIS_PER_BATCH) batch = VAG_METAL_TRIS_PER_BATCH;
        vcount = batch * 3UL;
        for (i = 0; i < batch; ++i) {
            const UCHAR *p0, *p1, *p2;
            if (!VagFetchTriVertices(dc, done + i, &p0, &p1, &p2)) {
                VagNptRingClose(r);
                ++r->metalTriFallback;
                return FALSE;
            }
            VagMetalConvertVertex(&verts[i * 3UL + 0UL], lay, p0, rt->width, rt->height);
            VagMetalConvertVertex(&verts[i * 3UL + 1UL], lay, p1, rt->width, rt->height);
            VagMetalConvertVertex(&verts[i * 3UL + 2UL], lay, p2, rt->width, rt->height);
        }
        bytes = vcount * (ULONG)sizeof(VAG_VTX4);
        if (!VagNptCmdUpdateBuffer(r, r->vbId, 0UL, (const VOID *)verts, bytes) ||
            !VagNptCmdDraw(r, vcount, 0UL)) {
            VagNptRingClose(r);
            ++r->metalTriFallback;
            return FALSE;
        }
        done += batch;
    }
    r->rtDirty = TRUE;
    ++r->metalTriOk;
    return TRUE;
}
#endif

static VOID VagD3D_HandleClear(VAG_D3D_CTX *ctx, VAG_SURF_ENTRY *rt,
                               DWORD color, const RECT *rects, ULONG count)
{
    BOOL metalOk = FALSE;
#if VAG_METAL_CLEAR
    metalOk = VagMetalClear(ctx, rt, color, rects, count);
#endif
    if (!metalOk) {
        VAG_NPT_RING *r = &ctx->nptRing;
        if (r->open && r->rtValid && r->rtDirty && rt && rt->fpVidMem >= 0x10000UL) {
            (VOID)VagMetalSyncToPtr(ctx, (PUCHAR)rt->fpVidMem, rt->pitch);
        }
        r->rtValid = FALSE;
        r->rtDirty = FALSE;
        ClearSurfaceColor(rt, color, rects, count);
    }
}

static VOID VagD3D_HandleDraw(VAG_D3D_CTX *ctx, VAG_SURF_ENTRY *rt,
                              const VAG_DRAW_CALL *dc)
{
    VAG_VTX_LAYOUT lay;
    BOOL metalOk = FALSE;
    if (!ctx || !dc || !dc->vb || !dc->primCount || !dc->stride) return;
    VagGetVtxLayout(ctx->fvf, dc->stride, &lay);
#if VAG_METAL_CLEAR && VAG_METAL_DRAW
    metalOk = VagMetalDraw(ctx, rt, dc, &lay);
#endif
    if (!metalOk) {
        VAG_NPT_RING *r = &ctx->nptRing;
        if (r->open && r->rtValid && r->rtDirty && rt && rt->fpVidMem >= 0x10000UL) {
            (VOID)VagMetalSyncToPtr(ctx, (PUCHAR)rt->fpVidMem, rt->pitch);
        }
        r->rtValid = FALSE;
        r->rtDirty = FALSE;
        VagRasterPrimitivesEx(ctx, rt, dc, &lay);
    }
}

static DWORD APIENTRY VagD3D_ValidateTextureStageState(LPD3DNTHAL_VALIDATETEXTURESTAGESTATEDATA d)
{
    if (!d) return DDHAL_DRIVER_NOTHANDLED;
    d->dwNumPasses = 1;
    d->ddrval = DD_OK;
    return DDHAL_DRIVER_HANDLED;
}

static const UCHAR *VagDp2VbBase(VAG_D3D_CTX *ctx, LPD3DNTHAL_DRAWPRIMITIVES2DATA d)
{
    VAG_SURF_ENTRY *vbs = FindSurface(ctx->ddlcl, ctx->vbHandle);
    if (vbs && vbs->fpVidMem >= 0x10000UL) {
        return (const UCHAR *)vbs->fpVidMem + ctx->vbOffset;
    }
    if (d->lpDDVertex && d->lpDDVertex->lpGbl &&
        d->lpDDVertex->lpGbl->fpVidMem >= 0x10000UL) {
        return (const UCHAR *)d->lpDDVertex->lpGbl->fpVidMem + d->dwVertexOffset;
    }
    return NULL;
}

static DWORD APIENTRY VagD3D_DrawPrimitives2(LPD3DNTHAL_DRAWPRIMITIVES2DATA d)
{
    VAG_D3D_CTX *ctx;
    UCHAR *cmdBase;
    ULONG pos, end;

    if (!d) return DDHAL_DRIVER_NOTHANDLED;
    if (d->dwhContext < 1 || d->dwhContext > VAG_MAX_D3D_CTX ||
        !g_contexts[d->dwhContext - 1].active) {
        d->dwErrorOffset = 0;
        d->ddrval = DDERR_INVALIDPARAMS;
        return DDHAL_DRIVER_HANDLED;
    }
    ctx = &g_contexts[d->dwhContext - 1];
    ctx->fvf = d->dwVertexType;
    if (!d->lpDDCommands || !d->lpDDCommands->lpGbl || d->lpDDCommands->lpGbl->fpVidMem < 0x10000UL) {
        d->dwErrorOffset = 0;
        d->ddrval = DD_OK;
        return DDHAL_DRIVER_HANDLED;
    }
    cmdBase = (UCHAR *)d->lpDDCommands->lpGbl->fpVidMem;
    pos = d->dwCommandOffset;
    end = pos + d->dwCommandLength;

    while (pos + sizeof(VAG_DP2CMD) <= end) {
        VAG_DP2CMD *cmd = (VAG_DP2CMD *)(cmdBase + pos);
        ULONG cnt = cmd->wStateCount;
        ULONG advance = 0;
        pos += sizeof(VAG_DP2CMD);

        switch (cmd->bCommand) {
        case VAG_DP2OP_RENDERSTATE:
            {
                ULONG i;
                VAG_DP2RENDERSTATE *rs = (VAG_DP2RENDERSTATE *)(cmdBase + pos);
                advance = cnt * sizeof(VAG_DP2RENDERSTATE);
                if (pos + advance <= end) {
                    for (i = 0; i < cnt; ++i) {
                        if (rs[i].dwRenderState < 256) {
                            ctx->rs[rs[i].dwRenderState] = rs[i].dwState;
                        }
                    }
                }
            }
            break;
        case VAG_DP2OP_TEXTURESTAGESTATE:
            {
                ULONG i;
                VAG_DP2TSS *ts = (VAG_DP2TSS *)(cmdBase + pos);
                advance = cnt * sizeof(VAG_DP2TSS);
                if (pos + advance <= end) {
                    for (i = 0; i < cnt; ++i) {
                        if (ts[i].wStage < 8 && ts[i].TSState < 32) {
                            ctx->tss[ts[i].wStage][ts[i].TSState] = ts[i].dwValue;
                        }
                    }
                }
            }
            break;
        case VAG_DP2OP_VIEWPORTINFO:
            {
                VAG_DP2VIEWPORT *vp = (VAG_DP2VIEWPORT *)(cmdBase + pos);
                advance = cnt * sizeof(VAG_DP2VIEWPORT);
                if (cnt && pos + advance <= end) {
                    ctx->vpX = vp->dwX;
                    ctx->vpY = vp->dwY;
                    ctx->vpW = vp->dwWidth;
                    ctx->vpH = vp->dwHeight;
                }
            }
            break;
        case VAG_DP2OP_WINFO:
            advance = cnt * 8;
            break;
        case VAG_DP2OP_ZRANGE:
            advance = cnt * 8;
            break;
        case VAG_DP2OP_SETRENDERTARGET:
            {
                DWORD *h = (DWORD *)(cmdBase + pos);
                advance = cnt * 8;
                if (cnt && pos + advance <= end) {
                    ctx->rtHandle = h[0];
                    ctx->dsHandle = h[1];
                }
            }
            break;
        case VAG_DP2OP_SETRENDERTARGET2:
            {
                DWORD *h = (DWORD *)(cmdBase + pos);
                advance = cnt * 8;
                if (cnt && pos + advance <= end && h[0] == 0) {
                    ctx->rtHandle = h[1];
                }
            }
            break;
        case VAG_DP2OP_SETDEPTHSTENCIL:
            {
                DWORD *h = (DWORD *)(cmdBase + pos);
                advance = cnt * 4;
                if (cnt && pos + advance <= end) {
                    ctx->dsHandle = h[0];
                }
            }
            break;
        case VAG_DP2OP_CLEAR:
            {
                VAG_DP2CLEAR *cl = (VAG_DP2CLEAR *)(cmdBase + pos);
                advance = 16 + cnt * sizeof(RECT);
                if (pos + advance <= end && (cl->dwFlags & 1 /* D3DCLEAR_TARGET */)) {
                    VAG_SURF_ENTRY *rt = FindSurface(ctx->ddlcl, ctx->rtHandle);
                    VagD3D_HandleClear(ctx, rt, cl->dwColor, cl->Rects, cnt);
                }
            }
            break;
        case VAG_DP2OP_SETSTREAMSOURCE:
            {
                DWORD *ss = (DWORD *)(cmdBase + pos);
                advance = cnt * 12;
                if (cnt && pos + advance <= end && ss[0] == 0) {
                    ctx->vbHandle = ss[1];
                    ctx->vbStride = ss[2];
                }
            }
            break;
        case VAG_DP2OP_SETSTREAMSOURCE2:
            {
                DWORD *ss = (DWORD *)(cmdBase + pos);
                advance = cnt * 16;
                if (cnt && pos + advance <= end && ss[0] == 0) {
                    ctx->vbHandle = ss[1];
                    ctx->vbOffset = ss[2];
                    ctx->vbStride = ss[3];
                }
            }
            break;
        case VAG_DP2OP_SETSTREAMSOURCEUM:
            advance = cnt * 8;
            break;
        case VAG_DP2OP_SETINDICES:
            {
                DWORD *ib = (DWORD *)(cmdBase + pos);
                advance = cnt * 8;
                if (cnt && pos + advance <= end) {
                    ctx->ibHandle = ib[0];
                    ctx->ibStride = ib[1];
                }
            }
            break;
        case VAG_DP2OP_CREATEVERTEXSHADERDECL:
            if (pos + 8 <= end) {
                DWORD numEl = *(DWORD *)(cmdBase + pos + 4);
                advance = 8 + numEl * 8;
            }
            break;
        case VAG_DP2OP_CREATEVERTEXSHADERFUNC:
        case VAG_DP2OP_CREATEPIXELSHADER:
            if (pos + 8 <= end) {
                DWORD codeBytes = *(DWORD *)(cmdBase + pos + 4);
                advance = 8 + codeBytes;
            }
            break;
        case VAG_DP2OP_SETVERTEXSHADER:
        case VAG_DP2OP_SETVERTEXSHADERDECL:
        case VAG_DP2OP_SETVERTEXSHADERFUNC:
        case VAG_DP2OP_SETPIXELSHADER:
        case VAG_DP2OP_DELETEVERTEXSHADER:
        case VAG_DP2OP_DELETEVERTEXSHADERDECL:
        case VAG_DP2OP_DELETEVERTEXSHADERFUNC:
        case VAG_DP2OP_DELETEPIXELSHADER:
            advance = cnt * 4;
            break;
        case VAG_DP2OP_SETVERTEXSHADERCONST:
        case VAG_DP2OP_SETPIXELSHADERCONST:
        case VAG_DP2OP_SETVERTEXSHADERCONSTI:
        case VAG_DP2OP_SETPIXELSHADERCONSTI:
            if (pos + 8 <= end) {
                DWORD regCount = *(DWORD *)(cmdBase + pos + 4);
                advance = 8 + regCount * 16;
            }
            break;
        case VAG_DP2OP_SETVERTEXSHADERCONSTB:
        case VAG_DP2OP_SETPIXELSHADERCONSTB:
            if (pos + 8 <= end) {
                DWORD regCount = *(DWORD *)(cmdBase + pos + 4);
                advance = 8 + regCount * 4;
            }
            break;
        case VAG_DP2OP_SETSCISSORRECT:
            advance = cnt * sizeof(RECT);
            if (cnt && pos + sizeof(RECT) <= end) {
                RECT *sr = (RECT *)(cmdBase + pos);
                ctx->scissor = *sr;
                ctx->scissorValid = TRUE;
            }
            break;
        case VAG_DP2OP_DRAWPRIMITIVE:
            {
                ULONG i;
                for (i = 0; i < cnt && pos + (i + 1) * 12 <= end; ++i) {
                    DWORD *dp = (DWORD *)(cmdBase + pos + i * 12);
                    DWORD primType = dp[0];
                    DWORD vStart = dp[1];
                    DWORD primCount = dp[2];
                    if ((primType == 4 || primType == 5 || primType == 6) &&
                        ctx->vbStride) {
                        VAG_SURF_ENTRY *rt = FindSurface(ctx->ddlcl, ctx->rtHandle);
                        const UCHAR *vbbase = VagDp2VbBase(ctx, d);
                        if (rt && vbbase) {
                            VAG_DRAW_CALL dc;
                            dc.vb = vbbase + vStart * ctx->vbStride;
                            dc.stride = ctx->vbStride;
                            dc.primType = primType;
                            dc.primCount = primCount;
                            dc.ib = NULL;
                            dc.ibStride = 0UL;
                            dc.baseBytes = 0;
                            VagD3D_HandleDraw(ctx, rt, &dc);
                        }
                    }
                }
                advance = cnt * 12;
            }
            break;
        case VAG_DP2OP_DRAWPRIMITIVE2:
            {
                ULONG i;
                for (i = 0; i < cnt && pos + (i + 1) * 12 <= end; ++i) {
                    DWORD *dp = (DWORD *)(cmdBase + pos + i * 12);
                    DWORD primType = dp[0];
                    DWORD firstVtxOff = dp[1];
                    DWORD primCount = dp[2];
                    if ((primType == 4 || primType == 5 || primType == 6) &&
                        ctx->vbStride) {
                        VAG_SURF_ENTRY *rt = FindSurface(ctx->ddlcl, ctx->rtHandle);
                        const UCHAR *vbbase = VagDp2VbBase(ctx, d);
                        if (rt && vbbase) {
                            VAG_DRAW_CALL dc;
                            dc.vb = vbbase + firstVtxOff;
                            dc.stride = ctx->vbStride;
                            dc.primType = primType;
                            dc.primCount = primCount;
                            dc.ib = NULL;
                            dc.ibStride = 0UL;
                            dc.baseBytes = 0;
                            VagD3D_HandleDraw(ctx, rt, &dc);
                        }
                    }
                }
                advance = cnt * 12;
            }
            break;
        case VAG_DP2OP_CLIPPEDTRIANGLEFAN:
            {
                ULONG i;
                for (i = 0; i < cnt && pos + (i + 1) * 12 <= end; ++i) {
                    DWORD *dp = (DWORD *)(cmdBase + pos + i * 12);
                    DWORD firstVtxOff = dp[0];
                    DWORD primCount = dp[2];
                    if (primCount && ctx->vbStride) {
                        VAG_SURF_ENTRY *rt = FindSurface(ctx->ddlcl, ctx->rtHandle);
                        const UCHAR *vbbase = VagDp2VbBase(ctx, d);
                        if (rt && vbbase) {
                            VAG_DRAW_CALL dc;
                            dc.vb = vbbase + firstVtxOff;
                            dc.stride = ctx->vbStride;
                            dc.primType = 6UL; /* D3DPT_TRIANGLEFAN */
                            dc.primCount = primCount;
                            dc.ib = NULL;
                            dc.ibStride = 0UL;
                            dc.baseBytes = 0;
                            VagD3D_HandleDraw(ctx, rt, &dc);
                        }
                    }
                }
                advance = cnt * 12;
            }
            break;
        case VAG_DP2OP_DRAWINDEXEDPRIMITIVE:
        case VAG_DP2OP_DRAWINDEXEDPRIMITIVE2:
            {
                ULONG i;
                for (i = 0; i < cnt && pos + (i + 1) * 24 <= end; ++i) {
                    DWORD *dp = (DWORD *)(cmdBase + pos + i * 24);
                    DWORD primType = dp[0];
                    LONG base = (LONG)dp[1];
                    DWORD startIndex = dp[4];
                    DWORD primCount = dp[5];
                    if ((primType == 4 || primType == 5 || primType == 6) &&
                        primCount && ctx->vbStride &&
                        (ctx->ibStride == 2 || ctx->ibStride == 4)) {
                        VAG_SURF_ENTRY *rt = FindSurface(ctx->ddlcl, ctx->rtHandle);
                        VAG_SURF_ENTRY *ibs = FindSurface(ctx->ddlcl, ctx->ibHandle);
                        const UCHAR *vbbase = VagDp2VbBase(ctx, d);
                        if (rt && vbbase && ibs && ibs->fpVidMem >= 0x10000UL) {
                            VAG_DRAW_CALL dc;
                            LONG baseBytes;
                            ULONG startBytes;
                            if (cmd->bCommand == VAG_DP2OP_DRAWINDEXEDPRIMITIVE) {
                                baseBytes = base * (LONG)ctx->vbStride;
                                startBytes = startIndex * ctx->ibStride;
                            } else {
                                baseBytes = base;
                                startBytes = startIndex;
                            }
                            dc.vb = vbbase;
                            dc.stride = ctx->vbStride;
                            dc.primType = primType;
                            dc.primCount = primCount;
                            dc.ib = (const UCHAR *)ibs->fpVidMem + startBytes;
                            dc.ibStride = ctx->ibStride;
                            dc.baseBytes = baseBytes;
                            VagD3D_HandleDraw(ctx, rt, &dc);
                        }
                    }
                }
                advance = cnt * 24;
            }
            break;
        case VAG_DP2OP_SETMATERIAL:
            advance = cnt * 68;
            break;
        case VAG_DP2OP_SETLIGHT:
            advance = cnt * 8;
            break;
        case VAG_DP2OP_CREATELIGHT:
            advance = cnt * 4;
            break;
        case VAG_DP2OP_SETTRANSFORM:
        case VAG_DP2OP_MULTIPLYTRANSFORM:
            advance = cnt * 68;
            break;
        case VAG_DP2OP_SETCLIPPLANE:
            advance = cnt * 20;
            break;
        case VAG_DP2OP_STATESET:
            advance = cnt * 12;
            break;
        case VAG_DP2OP_SETPRIORITY:
        case VAG_DP2OP_SETTEXLOD:
            advance = cnt * 8;
            break;
        case VAG_DP2OP_TEXBLT:
            {
                ULONG i;
                for (i = 0; i < cnt && pos + (i + 1) * 36 <= end; ++i) {
                    DWORD *tb = (DWORD *)(cmdBase + pos + i * 36);
                    VAG_SURF_ENTRY *dst = FindSurface(ctx->ddlcl, tb[0]);
                    VAG_SURF_ENTRY *src = FindSurface(ctx->ddlcl, tb[1]);
                    if (dst && src && dst->fpVidMem >= 0x10000UL &&
                        src->fpVidMem >= 0x10000UL && dst->bpp == src->bpp &&
                        (dst->bpp == 32 || dst->bpp == 16) &&
                        dst->pitch > 0 && src->pitch > 0) {
                        LONG dstX = (LONG)tb[2];
                        LONG dstY = (LONG)tb[3];
                        LONG srcL = (LONG)tb[4];
                        LONG srcT = (LONG)tb[5];
                        LONG srcR = (LONG)tb[6];
                        LONG srcB = (LONG)tb[7];
                        LONG w = srcR - srcL;
                        LONG h = srcB - srcT;
                        LONG row;
                        ULONG bppBytes = dst->bpp / 8UL;
                        UCHAR *dstBase = (UCHAR *)dst->fpVidMem;
                        const UCHAR *srcBase = (const UCHAR *)src->fpVidMem;
                        for (row = 0; row < h; ++row) {
                            LONG dy = dstY + row;
                            LONG sy = srcT + row;
                            LONG sx0 = srcL;
                            LONG dx0 = dstX;
                            LONG copyPx = w;
                            if (dy < 0 || dy >= (LONG)dst->height ||
                                sy < 0 || sy >= (LONG)src->height) continue;
                            if (sx0 < 0) { dx0 -= sx0; copyPx += sx0; sx0 = 0; }
                            if (sx0 + copyPx > (LONG)src->width) copyPx = (LONG)src->width - sx0;
                            if (dx0 < 0) { sx0 -= dx0; copyPx += dx0; dx0 = 0; }
                            if (dx0 + copyPx > (LONG)dst->width) copyPx = (LONG)dst->width - dx0;
                            if (copyPx <= 0) continue;
                            CopyBytesDD(dstBase + dy * dst->pitch + dx0 * (LONG)bppBytes,
                                        srcBase + sy * src->pitch + sx0 * (LONG)bppBytes,
                                        (SIZE_T)copyPx * bppBytes);
                        }
                        dst->version++;
                    }
                }
                advance = cnt * 36;
            }
            break;
        case VAG_DP2OP_BLT:
            advance = cnt * 44;
            break;
        case VAG_DP2OP_COLORFILL:
            advance = cnt * 28;
            break;
        case VAG_DP2OP_ADDDIRTYRECT:
            advance = cnt * 20;
            break;
        case VAG_DP2OP_ADDDIRTYBOX:
            advance = cnt * 28;
            break;
        case VAG_DP2OP_CREATEQUERY:
        case VAG_DP2OP_ISSUEQUERY:
            advance = cnt * 8;
            break;
        default:
            d->dwErrorOffset = pos - sizeof(VAG_DP2CMD);
            d->ddrval = DD_OK;
            return DDHAL_DRIVER_HANDLED;
        }
        if (pos + advance > end) {
            break;
        }
        pos += advance;
    }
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
static DWORD APIENTRY VagDD_CanCreateD3DBuffer(PDD_CANCREATESURFACEDATA d)
{
    DWORD caps;
    if (!d || !d->lpDDSurfaceDesc) return DDHAL_DRIVER_NOTHANDLED;
    caps = d->lpDDSurfaceDesc->ddsCaps.dwCaps;
    d->ddRVal = (caps & DDSCAPS_EXECUTEBUFFER) && !(caps & DDSCAPS_VIDEOMEMORY)
        ? DD_OK : DDERR_UNSUPPORTED;
    return DDHAL_DRIVER_HANDLED;
}

static DWORD APIENTRY VagDD_CreateD3DBuffer(PDD_CREATESURFACEDATA d)
{
    DD_SURFACE_LOCAL *surface;
    DD_SURFACE_GLOBAL *buffer;
    DDSURFACEDESC *desc;
    DWORD size;
    if (!d || !d->lpDDSurfaceDesc || d->dwSCnt != 1 ||
        !d->lplpSList || !d->lplpSList[0] || !d->lplpSList[0]->lpGbl) {
        return DDHAL_DRIVER_NOTHANDLED;
    }
    surface = d->lplpSList[0];
    desc = d->lpDDSurfaceDesc;
    size = (desc->dwFlags & DDSD_LINEARSIZE) ? desc->dwLinearSize : desc->dwWidth;
    if (!(surface->ddsCaps.dwCaps & DDSCAPS_EXECUTEBUFFER) ||
        (surface->ddsCaps.dwCaps & DDSCAPS_VIDEOMEMORY) ||
        size == 0 || size > 0x7fffffffUL) {
        d->ddRVal = DDERR_UNSUPPORTED;
        return DDHAL_DRIVER_HANDLED;
    }
    buffer = surface->lpGbl;
    buffer->fpVidMem = DDHAL_PLEASEALLOC_USERMEM;
    buffer->dwUserMemSize = size;
    buffer->dwBlockSizeY = 1;
    buffer->lPitch = (LONG)size;
    desc->lPitch = (LONG)size;
    d->ddRVal = DD_OK;
    return DDHAL_DRIVER_HANDLED;
}

/* XP exposes the buffer table to the runtime when its callbacks are registered.
 * DirectDraw owns the user-memory allocations requested by CreateD3DBuffer. */
static DD_D3DBUFCALLBACKS g_d3dBufferCallbacks = {
    sizeof(DD_D3DBUFCALLBACKS),
    DDHAL_D3DBUFCB32_CANCREATED3DBUF | DDHAL_D3DBUFCB32_CREATED3DBUF,
    VagDD_CanCreateD3DBuffer,
    VagDD_CreateD3DBuffer
};

static DDSURFACEDESC g_texFormats[2];

static VOID InitTexFormats(VOID)
{
    ZeroBytes(g_texFormats, sizeof(g_texFormats));
    g_texFormats[0].dwSize = sizeof(DDSURFACEDESC);
    g_texFormats[0].dwFlags = DDSD_PIXELFORMAT | DDSD_CAPS;
    g_texFormats[0].ddsCaps.dwCaps = DDSCAPS_TEXTURE;
    g_texFormats[0].ddpfPixelFormat.dwSize = sizeof(DDPIXELFORMAT);
    g_texFormats[0].ddpfPixelFormat.dwFlags = DDPF_RGB | DDPF_ALPHAPIXELS;
    g_texFormats[0].ddpfPixelFormat.dwRGBBitCount = 32;
    g_texFormats[0].ddpfPixelFormat.dwRBitMask = 0x00FF0000;
    g_texFormats[0].ddpfPixelFormat.dwGBitMask = 0x0000FF00;
    g_texFormats[0].ddpfPixelFormat.dwBBitMask = 0x000000FF;
    g_texFormats[0].ddpfPixelFormat.dwRGBAlphaBitMask = 0xFF000000;

    g_texFormats[1].dwSize = sizeof(DDSURFACEDESC);
    g_texFormats[1].dwFlags = DDSD_PIXELFORMAT | DDSD_CAPS;
    g_texFormats[1].ddsCaps.dwCaps = DDSCAPS_TEXTURE;
    g_texFormats[1].ddpfPixelFormat.dwSize = sizeof(DDPIXELFORMAT);
    g_texFormats[1].ddpfPixelFormat.dwFlags = DDPF_RGB;
    g_texFormats[1].ddpfPixelFormat.dwRGBBitCount = 16;
    g_texFormats[1].ddpfPixelFormat.dwRBitMask = 0xF800;
    g_texFormats[1].ddpfPixelFormat.dwGBitMask = 0x07E0;
    g_texFormats[1].ddpfPixelFormat.dwBBitMask = 0x001F;
}

static VOID InitD3DGlobalData(VOID)
{
    InitTexFormats();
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
                                   D3DDEVCAPS_HWRASTERIZATION;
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
    g_d3dGlobal.dwNumTextureFormats = sizeof(g_texFormats) / sizeof(g_texFormats[0]);
    g_d3dGlobal.lpTextureFormats = g_texFormats;
}

static DWORD APIENTRY VagDD_GetDriverInfo(PDD_GETDRIVERINFODATA d)
{
    if (!d) return DDHAL_DRIVER_NOTHANDLED;
    d->dwActualSize = 0;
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
            cb3->dwFlags = D3DHAL3_CB32_VALIDATETEXTURESTAGESTATE |
                           D3DHAL3_CB32_DRAWPRIMITIVES2;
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
            /* XP consumes a DWORD count followed by DDPIXELFORMAT entries. */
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
    if (GuidEq(&d->guidInfo, &GUID_DDStereoMode) && d->lpvData &&
        d->dwExpectedSize >= sizeof(VAG_GDI2)) {
        VAG_GDI2 *g2 = (VAG_GDI2 *)d->lpvData;
        if (g2->dwMagic == VAG_GDI2_MAGIC) {
            DWORD sz = g2->dwExpectedSize;
            DWORD *out = (DWORD *)d->lpvData;
            /* The payload size is in GetDriverInfo2, not the outer request. */
            if (g2->dwType == VAG_GDI2_DXVERSION && sz >= 0x18) {
                d->dwActualSize = 0x18;
                d->ddRVal = DD_OK;
                return DDHAL_DRIVER_HANDLED;
            }
            if (g2->dwType == VAG_GDI2_GETDDIVERSION && sz >= 0x18) {
                /* Keep the input DX version in out[4]. */
                out[5] = VAG_DX9_DDI_VERSION;
                d->dwActualSize = 0x18;
                d->ddRVal = DD_OK;
                return DDHAL_DRIVER_HANDLED;
            }
            if ((g2->dwType == VAG_GDI2_GETD3DCAPS9 && sz >= VAG_D3DCAPS9_SIZE) ||
                (g2->dwType == VAG_GDI2_GETD3DCAPS8 && sz >= VAG_D3DCAPS8_SIZE)) {
                BOOL caps9 = (g2->dwType == VAG_GDI2_GETD3DCAPS9);
                DWORD capsSize = caps9 ? VAG_D3DCAPS9_SIZE : VAG_D3DCAPS8_SIZE;

                /* D3DCAPS8 is the common prefix of D3DCAPS9. */
                ZeroBytes(d->lpvData, capsSize);
                out[0]  = 1;          /* DeviceType = D3DDEVTYPE_HAL */
                out[1]  = 0;          /* AdapterOrdinal */
                out[2]  = 0x00020000; /* Caps: READ_SCANLINE */
                out[3]  = 0x20000000; /* Caps2: DYNAMICTEXTURES */
                out[5]  = 0x80000001; /* PresentationIntervals: IMMEDIATE | ONE */
                out[6]  = 0x00000001; /* CursorCaps: COLOR */
                out[7]  = g_d3dGlobal.hwCaps.dwDevCaps;
                out[8]  = 0x00000FF2; /* PrimitiveMiscCaps */
                out[9]  = 0x001771BF; /* RasterCaps */
                out[10] = 0x000000FF; /* ZCmpCaps */
                out[11] = 0x00001FFF; /* SrcBlendCaps */
                out[12] = 0x00001FFF; /* DestBlendCaps */
                out[13] = 0x000000FF; /* AlphaCmpCaps */
                out[14] = 0x00084208; /* ShadeCaps */
                out[15] = g_d3dGlobal.hwCaps.dpcTriCaps.dwTextureCaps;
                out[16] = 0x07030700; /* TextureFilterCaps */
                out[19] = 0x0000003F; /* TextureAddressCaps */
                out[21] = 0x0000001F; /* LineCaps */
                out[22] = 4096;       /* MaxTextureWidth */
                out[23] = 4096;       /* MaxTextureHeight */
                out[25] = 8192;       /* MaxTextureRepeat */
                out[26] = 4096;       /* MaxTextureAspectRatio */
                out[27] = 16;         /* MaxAnisotropy */
                out[28] = 0x4F7FFFFF; /* MaxVertexW */
                out[34] = 0x000000FF; /* StencilCaps */
                out[35] = 0x00100008; /* FVFCaps */
                out[36] = 0x00FFFFFF; /* TextureOpCaps */
                out[37] = 8;          /* MaxTextureBlendStages */
                out[38] = 8;          /* MaxSimultaneousTextures */
                out[44] = 0x42800000; /* MaxPointSize (64.0f) */
                out[45] = 0x000FFFFF; /* MaxPrimitiveCount */
                out[46] = 0x000FFFFF; /* MaxVertexIndex */
                out[47] = 16;         /* MaxStreams */
                out[48] = 256;        /* MaxStreamStride */
                if (caps9) {
                    /* Required by XP's DX9 DDI capability validation. */
                    out[9] |= VAG_D3DPRASTERCAPS_SCISSORTEST;
                    out[53] = VAG_D3DDEVCAPS2_STREAMOFFSET;
                    out[58] = 1;       /* NumberOfAdaptersInGroup */
                    out[60] = 1;       /* NumSimultaneousRTs */
                }
                d->dwActualSize = capsSize;
                d->ddRVal = DD_OK;
                return DDHAL_DRIVER_HANDLED;
            }
            if (g2->dwType == VAG_GDI2_GETFORMATCOUNT && sz >= 0x18) {
                out[4] = sizeof(g_d3dFormats) / sizeof(g_d3dFormats[0]);
                out[5] = 0;
                d->dwActualSize = 0x18;
                d->ddRVal = DD_OK;
                return DDHAL_DRIVER_HANDLED;
            }
            if (g2->dwType == VAG_GDI2_GETFORMAT && sz >= 0x14 + sizeof(DDPIXELFORMAT)) {
                DWORD idx = out[4];
                DDPIXELFORMAT *pf = (DDPIXELFORMAT *)(out + 5);
                if (idx >= sizeof(g_d3dFormats) / sizeof(g_d3dFormats[0])) {
                    d->ddRVal = DDERR_INVALIDPARAMS;
                    return DDHAL_DRIVER_HANDLED;
                }
                ZeroBytes(pf, sizeof(*pf));
                pf->dwSize = sizeof(*pf);
                pf->dwFlags = DDPF_D3DFORMAT;
                pf->dwFourCC = g_d3dFormats[idx];
                if (idx == 3) {
                    pf->dwOperations = D3DFORMAT_OP_ZSTENCIL;
                } else {
                    pf->dwOperations = D3DFORMAT_OP_TEXTURE |
                                       D3DFORMAT_OP_OFFSCREEN_RENDERTARGET |
                                       D3DFORMAT_OP_SAME_FORMAT_RENDERTARGET;
                    if (idx != 1) {
                        pf->dwOperations |= D3DFORMAT_OP_DISPLAYMODE |
                                            D3DFORMAT_OP_3DACCELERATION;
                    }
                }
                d->dwActualSize = 0x14 + sizeof(*pf);
                d->ddRVal = DD_OK;
                return DDHAL_DRIVER_HANDLED;
            }
            if (g2->dwType == VAG_GDI2_GETEXTENDEDMODECOUNT && sz >= 0x18) {
                out[4] = 0;
                d->dwActualSize = 0x18;
                d->ddRVal = DD_OK;
                return DDHAL_DRIVER_HANDLED;
            }
            if (g2->dwType == VAG_GDI2_GETD3DQUERYCOUNT && sz >= 0x14) {
                out[4] = 0;
                d->dwActualSize = 0x14;
                d->ddRVal = DD_OK;
                return DDHAL_DRIVER_HANDLED;
            }
            if (g2->dwType == VAG_GDI2_GETADAPTERGROUP && sz >= 0x1c) {
                out[4] = 1; /* ulUniqueAdapterGroupId */
                out[5] = 0; /* Reserved */
                out[6] = 0; /* Reserved */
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
    if (GuidEq(&d->guidInfo, &GUID_Miscellaneous2Callbacks)) {
        DD_MISCELLANEOUS2CALLBACKS *mc2 = (DD_MISCELLANEOUS2CALLBACKS *)d->lpvData;
        if (mc2 && d->dwExpectedSize >= sizeof(*mc2)) {
            ZeroBytes(mc2, sizeof(*mc2));
            mc2->dwSize = sizeof(*mc2);
            mc2->dwFlags = DDHAL_MISC2CB32_CREATESURFACEEX |
                           DDHAL_MISC2CB32_DESTROYDDLOCAL;
            mc2->CreateSurfaceEx = VagDD_CreateSurfaceEx;
            mc2->DestroyDDLocal = VagDD_DestroyDDLocal;
            d->dwActualSize = sizeof(*mc2);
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
    pHalInfo->lpD3DBufCallbacks = &g_d3dBufferCallbacks;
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
    if (dhpdev) g_ddMiniport = ((VAG_PDEV_DD *)dhpdev)->miniport;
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
    ULONG i;
    UNREFERENCED_PARAMETER(dhpdev);
    for (i = 0; i < VAG_MAX_D3D_CTX; ++i) {
        if (g_contexts[i].active || g_contexts[i].neptuneCtxId) {
            VagMetalShutdown(&g_contexts[i]);
            g_contexts[i].active = FALSE;
        }
    }
    g_ddMiniport = NULL;
}
