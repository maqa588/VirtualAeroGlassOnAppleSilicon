/* SPDX-License-Identifier: MIT
 * Zero-CRT, zero-float kernel-mode Neptune v2 ring client & D3D11 encoder
 * for vagdisp.dll (win32k.sys). Strict C89, WDK 7.1 compatible.
 */
#ifndef VAG_NPT_RING_H
#define VAG_NPT_RING_H

#define VAG_NPT_RING_BLOB_SIZE   2162688UL /* 0x210000 */
#define VAG_NPT_RING_HEAD_OFF    0UL
#define VAG_NPT_RING_TAIL_OFF    64UL
#define VAG_NPT_RING_STATUS_OFF  128UL
#define VAG_NPT_RING_EXTRA_OFF   192UL
#define VAG_NPT_RING_EXTRA_SIZE  4UL
#define VAG_NPT_RING_WA_OFF      196UL
#define VAG_NPT_RING_BUF_OFF     256UL
#define VAG_NPT_RING_BUF_SIZE    2097152UL /* 0x200000 */
#define VAG_NPT_RING_BUF_MASK    (VAG_NPT_RING_BUF_SIZE - 1UL)
#define VAG_NPT_RING_REPLY_OFF   2097408UL /* 0x200100 */
#define VAG_NPT_RING_REPLY_SIZE  32768UL
#define VAG_NPT_RING_ID          1UL
#define VAG_NPT_MAX_BLOB_BYTES   (16UL * 1024UL * 1024UL)

#define VAG_NPT_RING_STATUS_IDLE_BIT  1UL
#define VAG_NPT_RING_STATUS_FATAL_BIT 2UL
#define VAG_NPT_WA_FLAGS_PRESENT      0x80000000UL

#define VAG_NPT_CMD_FLAG_REPLY        1UL
#define VAG_NPT_MAP_ACCESS_READ       1UL

#define VAG_NPT_CMD_SET_REPLY_STREAM  0x00000000UL
#define VAG_NPT_CMD_RING_CREATE       0x00010000UL
#define VAG_NPT_CMD_RING_DESTROY      0x00010001UL
#define VAG_NPT_CMD_RING_NOTIFY       0x00010002UL
#define VAG_NPT_CMD_COM_RELEASE       0x00020000UL
#define VAG_NPT_CMD_RESOURCE_UPDATE   0x00030000UL
#define VAG_NPT_CMD_RESOURCE_MAP      0x00030001UL
#define VAG_NPT_CMD_RESOURCE_UNMAP    0x00030002UL
#define VAG_NPT_CMD_D3D11_CREATE_DEV  0x02000000UL

#define VAG_NPT_IFACE_D3D11_DEV       87UL
#define VAG_NPT_IFACE_D3D11_CTX       76UL
#define VAG_NPT_COM(iface, method)    (0xFF000000UL | ((ULONG)(iface) << 8) | (ULONG)(method))

#define VAG_DXGI_FORMAT_B8G8R8A8_UNORM 87UL
#define VAG_DXGI_FORMAT_B5G6R5_UNORM   85UL
#define VAG_DXGI_FORMAT_R32G32B32A32_FLOAT 2UL
#define VAG_DXGI_FORMAT_R32G32B32_FLOAT    6UL
#define VAG_DXGI_FORMAT_R32G32_FLOAT       16UL
#define VAG_D3D11_USAGE_DEFAULT        0UL
#define VAG_D3D11_USAGE_STAGING        3UL
#define VAG_D3D11_BIND_VERTEX_BUFFER   1UL
#define VAG_D3D11_BIND_CONSTANT_BUFFER 4UL
#define VAG_D3D11_BIND_SHADER_RESOURCE 8UL
#define VAG_D3D11_BIND_RENDER_TARGET   0x20UL
#define VAG_D3D11_CPU_ACCESS_READ      0x20000UL
#define VAG_D3D11_FILL_SOLID           3UL
#define VAG_D3D11_CULL_NONE            1UL
#define VAG_D3D11_PRIMITIVE_TRIANGLELIST 4UL
#define VAG_D3D_DRIVER_TYPE_HARDWARE   1UL
#define VAG_D3D_FEATURE_LEVEL_11_0     0xb000UL
#define VAG_D3D_FEATURE_LEVEL_10_1     0xa100UL
#define VAG_D3D11_SDK_VERSION          7UL

#ifndef VAG_NPT_SUBMIT_RING_DEFINED
#define VAG_NPT_SUBMIT_RING_DEFINED
#define VAG_NPT_RING_CTL_MAX 128UL
typedef struct _VAG_NPT_SUBMIT_RING {
    ULONG op;      /* VAG_NPT_OP_SUBMIT_3D */
    ULONG ctxId;
    ULONG bytes;
    ULONG pad;
    UCHAR data[VAG_NPT_RING_CTL_MAX];
} VAG_NPT_SUBMIT_RING;
#endif

#define VAG_NPT_TEX_CACHE 4
typedef struct _VAG_NPT_TEX_ENTRY {
    ULONG     gen;
    ULONG     handle;
    ULONG     w;
    ULONG     h;
    ULONG     bppBytes;
    ULONG     version;
    ULONGLONG texId;
    ULONGLONG srvId;
} VAG_NPT_TEX_ENTRY;

typedef struct _VAG_NPT_RING {
    BOOL      open;
    BOOL      devReady;
    BOOL      dead;
    ULONG     ctxId;
    HANDLE    miniport;

    ULONG     ringResId;
    ULONG     ringSize;
    PUCHAR    ringKva;
    volatile ULONG *head;
    volatile ULONG *tail;
    volatile ULONG *status;
    PUCHAR    ringBuf;
    PUCHAR    replyBuf;
    ULONG     curTail;

    ULONG     readResId;
    ULONG     readSize;
    PUCHAR    readKva;

    ULONGLONG devId;
    ULONGLONG ctxObjId;
    ULONGLONG nextObjId;
    ULONG     featureLevel;
    ULONG     workaroundFlags;

    ULONG     rtHandle;
    ULONG     rtW;
    ULONG     rtH;
    ULONG     rtBpp;            /* bytes per pixel: 2 or 4 */
    ULONGLONG rtTexId;
    ULONGLONG rtvId;
    ULONGLONG stgTexId;

    /* Minimal triangle pipeline (fixed DXBC + dynamic VB) */
    BOOL      pipelineReady;
    BOOL      rtValid;          /* Metal RT texture is authoritative */
    BOOL      rtDirty;          /* fpVidMem stale; sync before CPU access */
    ULONG     rtFpVidMem;       /* backing surface pointer for sync lookup */
    ULONGLONG vbId;
    ULONGLONG vsId;
    ULONGLONG psId;
    ULONGLONG ilId;
    ULONGLONG rsId;

    /* Cached D3D11 state objects keyed by packed D3D9 state tuple */
    ULONG     blendNext;
    ULONG     blendCount;
    ULONGLONG blendId[8];
    ULONG     blendKey[8];
    ULONG     rsNext;
    ULONG     rsCount;
    ULONGLONG rsStateId[4];
    ULONG     rsKey[4];

    /* Textured / alpha-tested pixel shader pipeline */
    ULONGLONG psVarId[24];      /* [mode * 8 + alphaFunc] */
    ULONGLONG psCbId;
    ULONG     psCbRef;
    BOOL      psCbValid;
    VAG_NPT_TEX_ENTRY texCache[VAG_NPT_TEX_CACHE];
    ULONG     texNext;
    ULONGLONG lastSrvId;
    ULONGLONG lastSampId;
    ULONGLONG sampId[8];
    ULONG     sampKey[8];
    ULONG     sampNext;

    ULONG     metalClearOk;
    ULONG     metalFallback;
    ULONG     metalTriOk;
    ULONG     metalTriFallback;
    ULONG     ringWaitLoops;
} VAG_NPT_RING;

/* Zero-float IEEE-754 bit encoders */
ULONG VagByteToFloatBits(ULONG b);
ULONG VagUIntToFloatBits(ULONG v);

/* Low-level transport helpers (implemented in vagnptring.c) */
BOOL VagNptRingBlobCreate(HANDLE mp, ULONG ctxId, ULONG size, ULONG *outResId, PUCHAR *outKva);
BOOL VagNptRingBlobDestroy(HANDLE mp, ULONG resId);
BOOL VagNptRingSubmitCtl(HANDLE mp, ULONG ctxId, const UCHAR *data, ULONG len);

/* Ring lifecycle */
BOOL VagNptRingOpen(VAG_NPT_RING *r, HANDLE mp, ULONG ctxId, ULONG readBytes);
VOID VagNptRingClose(VAG_NPT_RING *r);
BOOL VagNptRingFlushWait(VAG_NPT_RING *r, ULONG maxLoops);

/* D3D11 backend commands over Neptune v2 ring */
VOID VagNptCmdRelease(VAG_NPT_RING *r, ULONGLONG objId);
BOOL VagNptCmdCreateDevice(VAG_NPT_RING *r, ULONG *outFl);
BOOL VagNptCmdCreateTex2d(VAG_NPT_RING *r, ULONG w, ULONG h, ULONG dxgiFmt,
                          ULONG usage, ULONG bindFlags, ULONG cpuAccess, ULONGLONG *outId);
BOOL VagNptCmdCreateRtv(VAG_NPT_RING *r, ULONGLONG texId, ULONGLONG *outId);
BOOL VagNptCmdOmSetRt(VAG_NPT_RING *r, ULONGLONG rtvId, ULONGLONG dsvId);
BOOL VagNptCmdClearRtv(VAG_NPT_RING *r, ULONGLONG rtvId, const ULONG rgbaBits[4]);
BOOL VagNptCmdCopyResource(VAG_NPT_RING *r, ULONGLONG dstId, ULONGLONG srcId);
BOOL VagNptCmdFlush(VAG_NPT_RING *r);
BOOL VagNptCmdMapReadTex2d(VAG_NPT_RING *r, ULONGLONG stgTexId,
                          ULONG w, ULONG h, ULONG bppBytes,
                          PUCHAR dstBase, LONG dstPitch);
BOOL VagNptCmdReadback(VAG_NPT_RING *r, PUCHAR dstBase, LONG dstPitch);
BOOL VagNptCmdUpdateTex2d(VAG_NPT_RING *r, ULONGLONG texId, ULONG w, ULONG h,
                          ULONG bppBytes, const UCHAR *src, LONG pitch);
BOOL VagNptCmdCreateSrv(VAG_NPT_RING *r, ULONGLONG texId, ULONGLONG *outId);
BOOL VagNptCmdCreateSampler(VAG_NPT_RING *r, ULONG filter, ULONG addrU,
                            ULONG addrV, ULONG maxAniso, ULONG borderColor,
                            ULONGLONG *outId);
BOOL VagNptCmdPsSetSrv(VAG_NPT_RING *r, ULONG startSlot, ULONG count, ULONGLONG srvId);
BOOL VagNptCmdPsSetSampler(VAG_NPT_RING *r, ULONG startSlot, ULONG count,
                           ULONGLONG sampId);
BOOL VagNptCmdPsSetCb(VAG_NPT_RING *r, ULONG slot, ULONGLONG cbId);
BOOL VagNptCmdUpdateCb(VAG_NPT_RING *r, ULONGLONG cbId, const VOID *data, ULONG bytes);
BOOL VagNptCmdCreatePs(VAG_NPT_RING *r, const UCHAR *dxbc, ULONG len, ULONGLONG *outId);
BOOL VagNptCmdCreatePsVariant(VAG_NPT_RING *r, ULONG mode, ULONG func, ULONGLONG *outId);
BOOL VagNptCmdCreateCbBuffer(VAG_NPT_RING *r, ULONG bytes, ULONGLONG *outId);
BOOL VagNptCmdCreateBlendState(VAG_NPT_RING *r, ULONG enable, ULONG srcBlend,
                               ULONG destBlend, ULONG blendOp, ULONG writeMask,
                               ULONGLONG *outId);
BOOL VagNptCmdOmSetBlend(VAG_NPT_RING *r, ULONGLONG blendId, ULONG sampleMask);
BOOL VagNptCmdCreateRasterizerState(VAG_NPT_RING *r, ULONG fillMode, ULONG cullMode,
                                    ULONG scissorEnable, ULONGLONG *outId);
BOOL VagNptCmdRsSetScissor(VAG_NPT_RING *r, LONG left, LONG top,
                           LONG right, LONG bottom);

/* Minimal triangle pipeline */
BOOL VagNptCmdCreatePipeline(VAG_NPT_RING *r);
BOOL VagNptCmdUpdateBuffer(VAG_NPT_RING *r, ULONGLONG resId, ULONG dstOff,
                           const VOID *data, ULONG bytes);
BOOL VagNptCmdIaSetIl(VAG_NPT_RING *r, ULONGLONG ilId);
BOOL VagNptCmdIaSetVb(VAG_NPT_RING *r, ULONG slot, ULONGLONG vbId,
                      ULONG stride, ULONG offset);
BOOL VagNptCmdIaSetTopology(VAG_NPT_RING *r, ULONG topology);
BOOL VagNptCmdVsSetShader(VAG_NPT_RING *r, ULONGLONG vsId);
BOOL VagNptCmdPsSetShader(VAG_NPT_RING *r, ULONGLONG psId);
BOOL VagNptCmdRsSetState(VAG_NPT_RING *r, ULONGLONG rsId);
BOOL VagNptCmdRsSetViewport(VAG_NPT_RING *r, ULONG x, ULONG y, ULONG w, ULONG h);
BOOL VagNptCmdDraw(VAG_NPT_RING *r, ULONG vertexCount, ULONG startVertex);

#endif /* VAG_NPT_RING_H */
