/* SPDX-License-Identifier: MIT
 * Zero-CRT, zero-float kernel-mode Neptune v2 ring client & D3D11 encoder
 * for vagdisp.dll (win32k.sys). Strict C89, WDK 7.1 compatible.
 */
#include <windows.h>
#include <winddi.h>
#include <ntddvdeo.h>
#include "vagkernelnpt.h"
#include "vagnptring.h"
#include "vagshaders.h"


/* Wait loop limit (avoid hanging win32k if host dies; DXMT first init takes ~0.5s) */
#define VAG_RING_MAX_WAIT_LOOPS 150000000UL
#define VAG_RING_NOTIFY_EVERY   64UL

static VOID RingZero(PVOID dst, ULONG len)
{
    volatile UCHAR *p = (volatile UCHAR *)dst;
    if (((ULONG_PTR)dst & 3UL) == 0) {
        volatile ULONG *p32 = (volatile ULONG *)dst;
        while (len >= 4UL) {
            *p32++ = 0UL;
            len -= 4UL;
        }
        p = (volatile UCHAR *)p32;
    }
    while (len--) *p++ = 0;
}

static VOID RingCopy(PVOID dst, const VOID *src, ULONG len)
{
    volatile UCHAR *d = (volatile UCHAR *)dst;
    const UCHAR *s = (const UCHAR *)src;
    if ((((ULONG_PTR)dst | (ULONG_PTR)src) & 3UL) == 0) {
        volatile ULONG *d32 = (volatile ULONG *)dst;
        const ULONG *s32 = (const ULONG *)src;
        while (len >= 4UL) {
            *d32++ = *s32++;
            len -= 4UL;
        }
        d = (volatile UCHAR *)d32;
        s = (const UCHAR *)s32;
    }
    while (len--) *d++ = *s++;
}

static VOID RingCopyDwordsOrBytes(PUCHAR dst, const UCHAR *src, ULONG bytes)
{
    if ((((ULONG_PTR)dst | (ULONG_PTR)src | bytes) & 3UL) == 0) {
        ULONG n = bytes >> 2;
        ULONG *d = (ULONG *)dst;
        const ULONG *s = (const ULONG *)src;
        while (n--) *d++ = *s++;
    } else {
        RingCopy(dst, src, bytes);
    }
}

static VOID RingBarrier(VOID)
{
    __asm {
        lock or dword ptr [esp], 0
    }
}

static VOID RingYield(VOID)
{
    __asm {
        pause
    }
}

/* ---- Zero-float IEEE-754 bit encoders ---- */

ULONG VagByteToFloatBits(ULONG b)
{
    ULONG k, e, num, mant;
    if (b == 0) return 0x00000000UL;
    if (b >= 255UL) return 0x3F800000UL;
    k = 0;
    while ((b >> (k + 1)) != 0) ++k;
    e = k + 127UL - 8UL;
    num = (b << (8UL - k)) - 255UL;
    mant = ((num << 23) + 127UL) / 255UL;
    return (e << 23) | (mant & 0x007FFFFFUL);
}

ULONG VagUIntToFloatBits(ULONG v)
{
    ULONG k, e;
    if (v == 0) return 0;
    k = 0;
    while ((v >> (k + 1)) != 0) ++k;
    e = k + 127UL;
    if (k <= 23UL) return (e << 23) | ((v << (23UL - k)) & 0x007FFFFFUL);
    return (e << 23) | ((v >> (k - 23UL)) & 0x007FFFFFUL);
}

/* ---- Little-endian byte writer (fixed 256B stack buffer) ---- */

typedef struct _VAG_NPT_WRITER {
    UCHAR *buf;
    ULONG  cap;
    ULONG  pos;
    BOOL   oom;
} VAG_NPT_WRITER;

static VOID WBytes(VAG_NPT_WRITER *w, const VOID *src, ULONG len)
{
    if (w->oom) return;
    if (w->pos + len > w->cap) {
        w->oom = TRUE;
        return;
    }
    RingCopy(w->buf + w->pos, src, len);
    w->pos += len;
}

static VOID WU32(VAG_NPT_WRITER *w, ULONG v)
{
    UCHAR b[4];
    b[0] = (UCHAR)(v & 0xFFUL);
    b[1] = (UCHAR)((v >> 8) & 0xFFUL);
    b[2] = (UCHAR)((v >> 16) & 0xFFUL);
    b[3] = (UCHAR)((v >> 24) & 0xFFUL);
    WBytes(w, b, 4);
}

static VOID WU64(VAG_NPT_WRITER *w, ULONGLONG v)
{
    ULONG lo = (ULONG)(v & 0xFFFFFFFFUL);
    ULONG hi = (ULONG)((v >> 32) & 0xFFFFFFFFUL);
    WU32(w, lo);
    WU32(w, hi);
}

static VOID WPtr(VAG_NPT_WRITER *w, int nonNull)
{
    WU32(w, nonNull ? 1UL : 0UL);
    WU32(w, 0UL);
}

static VOID WCount(VAG_NPT_WRITER *w, ULONG n)
{
    WU32(w, n);
    WU32(w, 0UL);
}

static VOID WBlob(VAG_NPT_WRITER *w, const VOID *src, ULONG len)
{
    static const UCHAR zeros[4] = { 0, 0, 0, 0 };
    ULONG padded = (len + 3UL) & ~3UL;
    WBytes(w, src, len);
    if (padded > len) WBytes(w, zeros, padded - len);
}

static VOID WriteU32LE(UCHAR *p, ULONG v)
{
    p[0] = (UCHAR)(v & 0xFFUL);
    p[1] = (UCHAR)((v >> 8) & 0xFFUL);
    p[2] = (UCHAR)((v >> 16) & 0xFFUL);
    p[3] = (UCHAR)((v >> 24) & 0xFFUL);
}

static VOID WInit(VAG_NPT_WRITER *w, UCHAR *buf, ULONG cap,
                  ULONG cmdType, ULONG cmdFlags, ULONGLONG objectId)
{
    w->buf = buf;
    w->cap = cap;
    w->pos = 0;
    w->oom = (buf == NULL || cap < 24UL);
    if (w->oom) return;
    WU32(w, cmdType);
    WU32(w, cmdFlags);
    WU64(w, objectId);
    WU32(w, 0UL); /* cmd_size patched in WFinish */
    WU32(w, 0UL); /* reserved */
}

static VOID WFinish(VAG_NPT_WRITER *w)
{
    ULONG sz;
    if (w->oom || !w->buf || w->pos < 24UL) return;
    sz = w->pos;
    w->buf[16] = (UCHAR)(sz & 0xFFUL);
    w->buf[17] = (UCHAR)((sz >> 8) & 0xFFUL);
    w->buf[18] = (UCHAR)((sz >> 16) & 0xFFUL);
    w->buf[19] = (UCHAR)((sz >> 24) & 0xFFUL);
}

static ULONG ReadU32LE(const UCHAR *p)
{
    return ((ULONG)p[0]) |
           ((ULONG)p[1] << 8) |
           ((ULONG)p[2] << 16) |
           ((ULONG)p[3] << 24);
}

/* ---- Miniport IOCTL wrappers ---- */

BOOL VagNptRingBlobCreate(HANDLE mp, ULONG ctxId, ULONG size, ULONG *outResId, PUCHAR *outKva)
{
    VAG_NPT_REQ req;
    DWORD ret = 0;
    if (!mp || !ctxId || !size || !outResId || !outKva) return FALSE;
    RingZero(&req, sizeof(req));
    req.op = VAG_NPT_OP_KBLOB_CREATE;
    req.ctxId = ctxId;
    req.size = size;
    if (EngDeviceIoControl(mp, VAG_NPT_VIDEO_IOCTL,
                           &req, sizeof(req), &req, sizeof(req), &ret) != 0) {
        return FALSE;
    }
    if (!req.resId || !req.kvaLo || req.kvaHi != 0) return FALSE;
    *outResId = req.resId;
    *outKva = (PUCHAR)(ULONG_PTR)req.kvaLo;
    return TRUE;
}

BOOL VagNptRingBlobDestroy(HANDLE mp, ULONG resId)
{
    VAG_NPT_REQ req;
    DWORD ret = 0;
    if (!mp || !resId) return FALSE;
    RingZero(&req, sizeof(req));
    req.op = VAG_NPT_OP_KBLOB_DESTROY;
    req.resId = resId;
    return EngDeviceIoControl(mp, VAG_NPT_VIDEO_IOCTL,
                              &req, sizeof(req), &req, sizeof(req), &ret) == 0;
}

BOOL VagNptRingSubmitCtl(HANDLE mp, ULONG ctxId, const UCHAR *data, ULONG len)
{
    VAG_NPT_SUBMIT_RING req;
    DWORD ret = 0;
    ULONG total;
    if (!mp || !ctxId || !data || len < 4UL || len > VAG_NPT_RING_CTL_MAX || (len & 3UL) != 0)
        return FALSE;
    RingZero(&req, 16UL);
    req.op = VAG_NPT_OP_SUBMIT_3D;
    req.ctxId = ctxId;
    req.bytes = len;
    RingCopy(req.data, data, len);
    total = 16UL + len;
    return EngDeviceIoControl(mp, VAG_NPT_VIDEO_IOCTL,
                              &req, total, &req, total, &ret) == 0;
}

/* ---- Ring transport ---- */

static BOOL RingNotify(VAG_NPT_RING *r)
{
    UCHAR buf[32];
    VAG_NPT_WRITER w;
    WInit(&w, buf, sizeof(buf), VAG_NPT_CMD_RING_NOTIFY, 0, 0);
    WU64(&w, (ULONGLONG)VAG_NPT_RING_ID);
    WFinish(&w);
    if (w.oom) return FALSE;
    return VagNptRingSubmitCtl(r->miniport, r->ctxId, buf, w.pos);
}

static BOOL RingPublishAndWake(VAG_NPT_RING *r)
{
    RingBarrier();
    *r->tail = r->curTail;
    RingBarrier();
    if (*r->status & VAG_NPT_RING_STATUS_IDLE_BIT) {
        return RingNotify(r);
    }
    return TRUE;
}

static BOOL RingWaitSpace(VAG_NPT_RING *r, ULONG needed)
{
    ULONG spins = 0;
    if (!RingPublishAndWake(r)) return FALSE;
    for (;;) {
        ULONG head = *r->head;
        ULONG st = *r->status;
        if (r->curTail + needed - head <= VAG_NPT_RING_BUF_SIZE) return TRUE;
        if (st & VAG_NPT_RING_STATUS_FATAL_BIT) return FALSE;
        if (spins >= VAG_RING_MAX_WAIT_LOOPS) return FALSE;
        if (spins == VAG_RING_NOTIFY_EVERY ||
            (spins > VAG_RING_NOTIFY_EVERY && (spins & 0xFFFFUL) == 0 &&
             (st & VAG_NPT_RING_STATUS_IDLE_BIT))) {
            if (!RingNotify(r)) return FALSE;
        }
        RingYield();
        ++spins;
        ++r->ringWaitLoops;
    }
}

static BOOL RingReserve(VAG_NPT_RING *r, ULONG needed)
{
    if (needed > VAG_NPT_RING_BUF_SIZE) return FALSE;
    if (r->curTail + needed - *r->head <= VAG_NPT_RING_BUF_SIZE) return TRUE;
    if (*r->status & VAG_NPT_RING_STATUS_FATAL_BIT) return FALSE;
    return RingWaitSpace(r, needed);
}

static BOOL RingWrite(VAG_NPT_RING *r, const VOID *data, ULONG len)
{
    const UCHAR *src = (const UCHAR *)data;
    ULONG off, first;
    if (len > VAG_NPT_RING_BUF_SIZE) return FALSE;
    if (r->curTail + len - *r->head > VAG_NPT_RING_BUF_SIZE) {
        if (!RingReserve(r, len)) return FALSE;
    }
    off = r->curTail & VAG_NPT_RING_BUF_MASK;
    if (off + len <= VAG_NPT_RING_BUF_SIZE) {
        RingCopy(r->ringBuf + off, src, len);
    } else {
        first = VAG_NPT_RING_BUF_SIZE - off;
        RingCopy(r->ringBuf + off, src, first);
        RingCopy(r->ringBuf, src + first, len - first);
    }
    r->curTail += len;
    return TRUE;
}

BOOL VagNptRingFlushWait(VAG_NPT_RING *r, ULONG maxLoops)
{
    ULONG target;
    ULONG spins = 0;
    if (!r || !r->open) return FALSE;
    if (!maxLoops) maxLoops = VAG_RING_MAX_WAIT_LOOPS;
    target = r->curTail;
    if (!RingPublishAndWake(r)) return FALSE;
    for (;;) {
        ULONG head = *r->head;
        ULONG st = *r->status;
        if ((ULONG)(head - target) < 0x80000000UL) {
            RingBarrier();
            return TRUE;
        }
        if (st & VAG_NPT_RING_STATUS_FATAL_BIT) return FALSE;
        if (spins >= maxLoops) return FALSE;
        if ((st & VAG_NPT_RING_STATUS_IDLE_BIT) && (spins & 0x3FFFUL) == 0 && spins > 0) {
            if (!RingNotify(r)) return FALSE;
        }
        RingYield();
        ++spins;
        ++r->ringWaitLoops;
    }
}

static BOOL RingSync(VAG_NPT_RING *r, const UCHAR *cmd, ULONG cmdLen,
                     UCHAR *reply, ULONG replyLen)
{
    UCHAR setBuf[40];
    VAG_NPT_WRITER w;
    ULONG expectedType, repType, repRet;

    if (!r || !r->open) return FALSE;
    if (replyLen > VAG_NPT_RING_REPLY_SIZE || replyLen < 8UL) return FALSE;
    if (40UL + cmdLen > VAG_NPT_RING_BUF_SIZE) return FALSE;
    if (!RingReserve(r, 40UL + cmdLen)) return FALSE;

    RingZero(r->replyBuf, replyLen);
    RingBarrier();

    WInit(&w, setBuf, sizeof(setBuf), VAG_NPT_CMD_SET_REPLY_STREAM, 0, 0);
    WU32(&w, r->ringResId);
    WU32(&w, VAG_NPT_RING_REPLY_OFF);
    WU32(&w, replyLen);
    WU32(&w, 0UL);
    WFinish(&w);
    if (w.oom || w.pos != 40UL) return FALSE;

    if (!RingWrite(r, setBuf, 40UL)) return FALSE;
    if (!RingWrite(r, cmd, cmdLen)) return FALSE;
    if (!VagNptRingFlushWait(r, VAG_RING_MAX_WAIT_LOOPS)) return FALSE;

    RingCopy(reply, r->replyBuf, replyLen);
    expectedType = ReadU32LE(cmd);
    repType = ReadU32LE(reply);
    repRet = ReadU32LE(reply + 4);
    if (repType != expectedType) return FALSE;
    if ((LONG)repRet < 0) return FALSE;
    return TRUE;
}

static BOOL RingSyncHr(VAG_NPT_RING *r, VAG_NPT_WRITER *w)
{
    UCHAR rep[8];
    if (w->oom) return FALSE;
    WFinish(w);
    return RingSync(r, w->buf, w->pos, rep, sizeof(rep));
}

static BOOL RingAsync(VAG_NPT_RING *r, VAG_NPT_WRITER *w)
{
    if (!r || !r->open || w->oom) return FALSE;
    WFinish(w);
    if (!RingReserve(r, w->pos)) return FALSE;
    if (!RingWrite(r, w->buf, w->pos)) return FALSE;
    return TRUE;
}

static ULONGLONG AllocObjId(VAG_NPT_RING *r)
{
    ULONGLONG id = r->nextObjId;
    r->nextObjId = id + 1;
    return id;
}

/* ---- Ring lifecycle ---- */

BOOL VagNptRingOpen(VAG_NPT_RING *r, HANDLE mp, ULONG ctxId, ULONG readBytes)
{
    UCHAR crBuf[88];
    VAG_NPT_WRITER w;
    ULONG rawWa;

    if (!r || !mp || !ctxId || !readBytes || readBytes > VAG_NPT_MAX_BLOB_BYTES)
        return FALSE;

    r->miniport = mp;
    r->ctxId = ctxId;
    r->ringSize = VAG_NPT_RING_BLOB_SIZE;
    r->readSize = readBytes;

    if (!VagNptRingBlobCreate(mp, ctxId, VAG_NPT_RING_BLOB_SIZE,
                              &r->ringResId, &r->ringKva)) {
        VagNptRingClose(r);
        return FALSE;
    }
    if (!VagNptRingBlobCreate(mp, ctxId, readBytes,
                              &r->readResId, &r->readKva)) {
        VagNptRingClose(r);
        return FALSE;
    }

    r->head     = (volatile ULONG *)(r->ringKva + VAG_NPT_RING_HEAD_OFF);
    r->tail     = (volatile ULONG *)(r->ringKva + VAG_NPT_RING_TAIL_OFF);
    r->status   = (volatile ULONG *)(r->ringKva + VAG_NPT_RING_STATUS_OFF);
    r->ringBuf  = r->ringKva + VAG_NPT_RING_BUF_OFF;
    r->replyBuf = r->ringKva + VAG_NPT_RING_REPLY_OFF;
    r->curTail  = 0;

    *r->head = 0;
    *r->tail = 0;
    *r->status = 0;
    *(volatile ULONG *)(r->ringKva + VAG_NPT_RING_WA_OFF) = 0;
    RingBarrier();

    WInit(&w, crBuf, sizeof(crBuf), VAG_NPT_CMD_RING_CREATE, 0, 0);
    WU64(&w, (ULONGLONG)VAG_NPT_RING_ID);
    WU32(&w, r->ringResId);
    WU32(&w, VAG_NPT_RING_HEAD_OFF);
    WU32(&w, VAG_NPT_RING_TAIL_OFF);
    WU32(&w, VAG_NPT_RING_STATUS_OFF);
    WU32(&w, VAG_NPT_RING_BUF_OFF);
    WU32(&w, VAG_NPT_RING_BUF_SIZE);
    WU32(&w, VAG_NPT_RING_EXTRA_OFF);
    WU32(&w, VAG_NPT_RING_EXTRA_SIZE);
    WU64(&w, 50000000UL); /* idle_timeout */
    WU32(&w, 0UL);        /* monitor_report_period_us */
    WU32(&w, 0UL);        /* priority_valid */
    WU32(&w, 0UL);        /* priority */
    WU32(&w, VAG_NPT_RING_WA_OFF);
    WFinish(&w);
    if (w.oom || w.pos != 88UL ||
        !VagNptRingSubmitCtl(mp, ctxId, crBuf, w.pos)) {
        VagNptRingClose(r);
        return FALSE;
    }

    RingBarrier();
    rawWa = *(volatile ULONG *)(r->ringKva + VAG_NPT_RING_WA_OFF);
    r->workaroundFlags = (rawWa & VAG_NPT_WA_FLAGS_PRESENT)
        ? (rawWa & ~VAG_NPT_WA_FLAGS_PRESENT) : 0UL;

    r->open = TRUE;
    r->devId = 1;
    r->ctxObjId = 2;
    r->nextObjId = 3;
    return TRUE;
}

VOID VagNptRingClose(VAG_NPT_RING *r)
{
    if (!r) return;
    if (r->open && r->miniport && r->ctxId) {
        UCHAR drBuf[32];
        VAG_NPT_WRITER w;
        ULONG i;
        if (r->rtvId)    VagNptCmdRelease(r, r->rtvId);
        if (r->stgTexId) VagNptCmdRelease(r, r->stgTexId);
        if (r->rtTexId)  VagNptCmdRelease(r, r->rtTexId);
        if (r->vbId)     VagNptCmdRelease(r, r->vbId);
        if (r->vsId)     VagNptCmdRelease(r, r->vsId);
        if (r->psId)     VagNptCmdRelease(r, r->psId);
        if (r->ilId)     VagNptCmdRelease(r, r->ilId);
        if (r->rsId)     VagNptCmdRelease(r, r->rsId);
        for (i = 0; i < 8UL; ++i) {
            if (r->blendId[i]) VagNptCmdRelease(r, r->blendId[i]);
            r->blendId[i] = 0;
        }
        for (i = 0; i < 4UL; ++i) {
            if (r->rsStateId[i]) VagNptCmdRelease(r, r->rsStateId[i]);
            r->rsStateId[i] = 0;
        }
        for (i = 0; i < 24UL; ++i) {
            if (r->psVarId[i]) VagNptCmdRelease(r, r->psVarId[i]);
            r->psVarId[i] = 0;
        }
        if (r->psCbId) { VagNptCmdRelease(r, r->psCbId); r->psCbId = 0; }
        for (i = 0; i < VAG_NPT_TEX_CACHE; ++i) {
            if (r->texCache[i].srvId) VagNptCmdRelease(r, r->texCache[i].srvId);
            if (r->texCache[i].texId) VagNptCmdRelease(r, r->texCache[i].texId);
            r->texCache[i].srvId = 0;
            r->texCache[i].texId = 0;
        }
        for (i = 0; i < 8UL; ++i) {
            if (r->sampId[i]) VagNptCmdRelease(r, r->sampId[i]);
            r->sampId[i] = 0;
        }
        if (r->devReady) {
            VagNptCmdRelease(r, r->ctxObjId);
            VagNptCmdRelease(r, r->devId);
        }
        (VOID)VagNptRingFlushWait(r, 500000UL);

        WInit(&w, drBuf, sizeof(drBuf), VAG_NPT_CMD_RING_DESTROY, 0, 0);
        WU64(&w, (ULONGLONG)VAG_NPT_RING_ID);
        WFinish(&w);
        if (!w.oom) {
            (VOID)VagNptRingSubmitCtl(r->miniport, r->ctxId, drBuf, w.pos);
        }
    }
    if (r->readResId && r->miniport) {
        (VOID)VagNptRingBlobDestroy(r->miniport, r->readResId);
    }
    if (r->ringResId && r->miniport) {
        (VOID)VagNptRingBlobDestroy(r->miniport, r->ringResId);
    }
    r->open = FALSE;
    r->devReady = FALSE;
    r->ringResId = 0;
    r->ringSize = 0;
    r->ringKva = NULL;
    r->head = NULL;
    r->tail = NULL;
    r->status = NULL;
    r->ringBuf = NULL;
    r->replyBuf = NULL;
    r->curTail = 0;
    r->readResId = 0;
    r->readSize = 0;
    r->readKva = NULL;
    r->rtHandle = 0;
    r->rtW = 0;
    r->rtH = 0;
    r->rtBpp = 0;
    r->rtTexId = 0;
    r->rtvId = 0;
    r->stgTexId = 0;
    r->pipelineReady = FALSE;
    r->rtValid = FALSE;
    r->rtDirty = FALSE;
    r->rtFpVidMem = 0;
    r->vbId = 0;
    r->vsId = 0;
    r->psId = 0;
    r->ilId = 0;
    r->rsId = 0;
    r->blendNext = 0;
    r->blendCount = 0;
    r->rsNext = 0;
    r->rsCount = 0;
    r->psCbRef = 0;
    r->psCbValid = FALSE;
    r->texNext = 0;
    r->lastSrvId = 0;
    r->lastSampId = 0;
    r->sampNext = 0;
    RingZero(r->texCache, sizeof(r->texCache));
    RingZero(r->sampId, sizeof(r->sampId));
    RingZero(r->sampKey, sizeof(r->sampKey));
    RingZero(r->psVarId, sizeof(r->psVarId));
    r->dead = TRUE;
}

/* ---- D3D11 backend commands ---- */

VOID VagNptCmdRelease(VAG_NPT_RING *r, ULONGLONG objId)
{
    UCHAR buf[24];
    VAG_NPT_WRITER w;
    if (!r || !r->open || !objId) return;
    WInit(&w, buf, sizeof(buf), VAG_NPT_CMD_COM_RELEASE, 0, objId);
    WFinish(&w);
    if (!w.oom) (VOID)RingWrite(r, buf, w.pos);
}

BOOL VagNptCmdCreateDevice(VAG_NPT_RING *r, ULONG *outFl)
{
    UCHAR buf[128];
    UCHAR rep[20];
    VAG_NPT_WRITER w;
    ULONG fl, rawWa;

    WInit(&w, buf, sizeof(buf), VAG_NPT_CMD_D3D11_CREATE_DEV, VAG_NPT_CMD_FLAG_REPLY, 0);
    WU64(&w, 0);
    WU32(&w, VAG_D3D_DRIVER_TYPE_HARDWARE);
    WU64(&w, 0);
    WU32(&w, 0);
    WCount(&w, 2);
    WU32(&w, VAG_D3D_FEATURE_LEVEL_11_0);
    WU32(&w, VAG_D3D_FEATURE_LEVEL_10_1);
    WU32(&w, 2);
    WU32(&w, VAG_D3D11_SDK_VERSION);
    WU64(&w, r->devId);
    WU64(&w, r->ctxObjId);
    WFinish(&w);
    if (w.oom || !RingSync(r, w.buf, w.pos, rep, sizeof(rep))) return FALSE;
    fl = ReadU32LE(rep + 16);
    r->featureLevel = fl;
    RingBarrier();
    rawWa = *(volatile ULONG *)(r->ringKva + VAG_NPT_RING_WA_OFF);
    r->workaroundFlags = (rawWa & VAG_NPT_WA_FLAGS_PRESENT)
        ? (rawWa & ~VAG_NPT_WA_FLAGS_PRESENT) : 0UL;
    r->devReady = TRUE;
    if (outFl) *outFl = fl;
    return TRUE;
}

BOOL VagNptCmdCreateTex2d(VAG_NPT_RING *r, ULONG w_px, ULONG h_px, ULONG dxgiFmt,
                          ULONG usage, ULONG bindFlags, ULONG cpuAccess, ULONGLONG *outId)
{
    UCHAR buf[128];
    VAG_NPT_WRITER w;
    ULONGLONG id = AllocObjId(r);
    WInit(&w, buf, sizeof(buf), VAG_NPT_COM(VAG_NPT_IFACE_D3D11_DEV, 2),
          VAG_NPT_CMD_FLAG_REPLY, r->devId);
    WPtr(&w, 1);
    WU32(&w, w_px);
    WU32(&w, h_px);
    WU32(&w, 1UL);
    WU32(&w, 1UL);
    WU32(&w, dxgiFmt);
    WU32(&w, 1UL);
    WU32(&w, 0UL);
    WU32(&w, usage);
    WU32(&w, bindFlags);
    WU32(&w, cpuAccess);
    WU32(&w, 0UL);
    WCount(&w, 0UL);
    WU64(&w, id);
    if (!RingSyncHr(r, &w)) return FALSE;
    *outId = id;
    return TRUE;
}

BOOL VagNptCmdCreateRtv(VAG_NPT_RING *r, ULONGLONG texId, ULONGLONG *outId)
{
    UCHAR buf[96];
    VAG_NPT_WRITER w;
    ULONGLONG id = AllocObjId(r);
    WInit(&w, buf, sizeof(buf), VAG_NPT_COM(VAG_NPT_IFACE_D3D11_DEV, 6),
          VAG_NPT_CMD_FLAG_REPLY, r->devId);
    WU64(&w, texId);
    WPtr(&w, 0);
    WU64(&w, id);
    if (!RingSyncHr(r, &w)) return FALSE;
    *outId = id;
    return TRUE;
}

BOOL VagNptCmdOmSetRt(VAG_NPT_RING *r, ULONGLONG rtvId, ULONGLONG dsvId)
{
    UCHAR buf[96];
    VAG_NPT_WRITER w;
    WInit(&w, buf, sizeof(buf), VAG_NPT_COM(VAG_NPT_IFACE_D3D11_CTX, 26),
          0, r->ctxObjId);
    WU32(&w, 1UL);
    WCount(&w, 1UL);
    WU64(&w, rtvId);
    WU64(&w, dsvId);
    return RingAsync(r, &w);
}

BOOL VagNptCmdClearRtv(VAG_NPT_RING *r, ULONGLONG rtvId, const ULONG rgbaBits[4])
{
    UCHAR buf[96];
    VAG_NPT_WRITER w;
    WInit(&w, buf, sizeof(buf), VAG_NPT_COM(VAG_NPT_IFACE_D3D11_CTX, 43),
          0, r->ctxObjId);
    WU64(&w, rtvId);
    WCount(&w, 4UL);
    WU32(&w, rgbaBits[0]);
    WU32(&w, rgbaBits[1]);
    WU32(&w, rgbaBits[2]);
    WU32(&w, rgbaBits[3]);
    return RingAsync(r, &w);
}

BOOL VagNptCmdCopyResource(VAG_NPT_RING *r, ULONGLONG dstId, ULONGLONG srcId)
{
    UCHAR buf[64];
    VAG_NPT_WRITER w;
    WInit(&w, buf, sizeof(buf), VAG_NPT_COM(VAG_NPT_IFACE_D3D11_CTX, 40),
          0, r->ctxObjId);
    WU64(&w, dstId);
    WU64(&w, srcId);
    return RingAsync(r, &w);
}

BOOL VagNptCmdFlush(VAG_NPT_RING *r)
{
    UCHAR buf[32];
    VAG_NPT_WRITER w;
    WInit(&w, buf, sizeof(buf), VAG_NPT_COM(VAG_NPT_IFACE_D3D11_CTX, 104),
          0, r->ctxObjId);
    return RingAsync(r, &w);
}

BOOL VagNptCmdMapReadTex2d(VAG_NPT_RING *r, ULONGLONG stgTexId,
                          ULONG w_px, ULONG h_px, ULONG bppBytes,
                          PUCHAR dstBase, LONG dstPitch)
{
    UCHAR mapBuf[96];
    UCHAR mapRep[24];
    UCHAR unmapBuf[80];
    UCHAR unmapRep[8];
    VAG_NPT_WRITER w;
    ULONG rowPitch, mappedSize, rowBytes, y;

    WInit(&w, mapBuf, sizeof(mapBuf), VAG_NPT_CMD_RESOURCE_MAP,
          VAG_NPT_CMD_FLAG_REPLY, 0);
    WU64(&w, r->ctxObjId);
    WU64(&w, stgTexId);
    WU32(&w, 0UL);                     /* subresource */
    WU32(&w, VAG_NPT_MAP_ACCESS_READ); /* access_flags */
    WU32(&w, 0UL);                     /* api_map_flags */
    WU32(&w, r->readResId);            /* shmem_res_id */
    WU64(&w, 0);                       /* read_range_begin */
    WU64(&w, 0);                       /* read_range_end */
    WU64(&w, (ULONGLONG)r->readSize);  /* byte_size */
    WU32(&w, h_px);                    /* mip_rows */
    WU32(&w, 1UL);                     /* mip_depth */
    WU32(&w, 0UL);                     /* shmem_offset */
    WU32(&w, 0UL);                     /* pad */
    WFinish(&w);
    if (w.oom || w.pos != 96UL ||
        !RingSync(r, mapBuf, w.pos, mapRep, sizeof(mapRep))) {
        return FALSE;
    }

    rowPitch = ReadU32LE(mapRep + 8);
    mappedSize = ReadU32LE(mapRep + 16);
    rowBytes = w_px * bppBytes;
    if (rowPitch < rowBytes ||
        rowPitch > (r->readSize / h_px) ||
        mappedSize < rowPitch * h_px) {
        WInit(&w, unmapBuf, sizeof(unmapBuf), VAG_NPT_CMD_RESOURCE_UNMAP,
              VAG_NPT_CMD_FLAG_REPLY, 0);
        WU64(&w, r->ctxObjId);
        WU64(&w, stgTexId);
        WU32(&w, 0UL);
        WU32(&w, r->readResId);
        WU64(&w, 0);
        WU64(&w, 0);
        WU64(&w, 0);
        WU32(&w, 0UL);
        WU32(&w, 0UL);
        WFinish(&w);
        if (!w.oom && w.pos == 80UL) {
            (VOID)RingSync(r, unmapBuf, w.pos, unmapRep, sizeof(unmapRep));
        }
        return FALSE;
    }

    for (y = 0; y < h_px; ++y) {
        RingCopyDwordsOrBytes(dstBase + (LONG)y * dstPitch,
                              r->readKva + y * rowPitch,
                              rowBytes);
    }

    WInit(&w, unmapBuf, sizeof(unmapBuf), VAG_NPT_CMD_RESOURCE_UNMAP,
          VAG_NPT_CMD_FLAG_REPLY, 0);
    WU64(&w, r->ctxObjId);
    WU64(&w, stgTexId);
    WU32(&w, 0UL);
    WU32(&w, r->readResId);
    WU64(&w, 0);
    WU64(&w, 0);
    WU64(&w, 0);
    WU32(&w, 0UL);
    WU32(&w, 0UL);
    WFinish(&w);
    if (w.oom || w.pos != 80UL) return FALSE;
    return RingSync(r, unmapBuf, w.pos, unmapRep, sizeof(unmapRep));
}

/* ---- Minimal triangle pipeline ---- */

static BOOL VagNptCmdCreateBuffer(VAG_NPT_RING *r, ULONG byteWidth, ULONG usage,
                                  ULONG bindFlags, ULONG cpuAccess, ULONGLONG *outId)
{
    UCHAR buf[128];
    VAG_NPT_WRITER w;
    ULONGLONG id = AllocObjId(r);
    WInit(&w, buf, sizeof(buf), VAG_NPT_COM(VAG_NPT_IFACE_D3D11_DEV, 0),
          VAG_NPT_CMD_FLAG_REPLY, r->devId);
    WPtr(&w, 1);
    WU32(&w, byteWidth);
    WU32(&w, usage);
    WU32(&w, bindFlags);
    WU32(&w, cpuAccess);
    WU32(&w, 0UL);
    WU32(&w, 0UL);
    WPtr(&w, 0);
    WU64(&w, id);
    if (!RingSyncHr(r, &w)) return FALSE;
    *outId = id;
    return TRUE;
}

static BOOL VagNptCmdCreateShader(VAG_NPT_RING *r, ULONG method,
                                  const UCHAR *dxbc, ULONG len, ULONGLONG *outId)
{
    UCHAR buf[1024];
    VAG_NPT_WRITER w;
    ULONGLONG id = AllocObjId(r);
    WInit(&w, buf, sizeof(buf), VAG_NPT_COM(VAG_NPT_IFACE_D3D11_DEV, method),
          VAG_NPT_CMD_FLAG_REPLY, r->devId);
    WCount(&w, len);
    WBlob(&w, dxbc, len);
    WCount(&w, len);
    WU64(&w, 0);
    WU64(&w, id);
    if (!RingSyncHr(r, &w)) return FALSE;
    *outId = id;
    return TRUE;
}

static BOOL VagNptCmdCreateInputLayout(VAG_NPT_RING *r, ULONGLONG *outId)
{
    UCHAR buf[1024];
    VAG_NPT_WRITER w;
    ULONGLONG id = AllocObjId(r);
    static const char namePos[] = "POSITION";
    static const char nameUv[]  = "TEXCOORD";
    static const char nameCol[] = "COLOR";

    WInit(&w, buf, sizeof(buf), VAG_NPT_COM(VAG_NPT_IFACE_D3D11_DEV, 8),
          VAG_NPT_CMD_FLAG_REPLY, r->devId);
    WCount(&w, 3UL);

    WCount(&w, (ULONG)sizeof(namePos));
    WBlob(&w, namePos, (ULONG)sizeof(namePos));
    WU32(&w, 0UL);
    WU32(&w, VAG_DXGI_FORMAT_R32G32B32_FLOAT);
    WU32(&w, 0UL);
    WU32(&w, 0UL);
    WU32(&w, 0UL);
    WU32(&w, 0UL);

    WCount(&w, (ULONG)sizeof(nameUv));
    WBlob(&w, nameUv, (ULONG)sizeof(nameUv));
    WU32(&w, 0UL);
    WU32(&w, VAG_DXGI_FORMAT_R32G32_FLOAT);
    WU32(&w, 0UL);
    WU32(&w, 12UL);
    WU32(&w, 0UL);
    WU32(&w, 0UL);

    WCount(&w, (ULONG)sizeof(nameCol));
    WBlob(&w, nameCol, (ULONG)sizeof(nameCol));
    WU32(&w, 0UL);
    WU32(&w, VAG_DXGI_FORMAT_R32G32B32A32_FLOAT);
    WU32(&w, 0UL);
    WU32(&w, 20UL);
    WU32(&w, 0UL);
    WU32(&w, 0UL);

    WU32(&w, 3UL); /* NumElements */
    WCount(&w, (ULONG)sizeof(kVagVsPosUvCol));
    WBlob(&w, kVagVsPosUvCol, (ULONG)sizeof(kVagVsPosUvCol));
    WCount(&w, (ULONG)sizeof(kVagVsPosUvCol));
    WU64(&w, id);
    if (!RingSyncHr(r, &w)) return FALSE;
    *outId = id;
    return TRUE;
}

static BOOL VagNptCmdCreateRsState(VAG_NPT_RING *r, ULONGLONG *outId)
{
    UCHAR buf[128];
    VAG_NPT_WRITER w;
    ULONGLONG id = AllocObjId(r);
    WInit(&w, buf, sizeof(buf), VAG_NPT_COM(VAG_NPT_IFACE_D3D11_DEV, 19),
          VAG_NPT_CMD_FLAG_REPLY, r->devId);
    WPtr(&w, 1);
    WU32(&w, VAG_D3D11_FILL_SOLID);
    WU32(&w, VAG_D3D11_CULL_NONE);
    WU32(&w, 0UL); /* FrontCounterClockwise */
    WU32(&w, 0UL); /* DepthBias */
    WU32(&w, 0UL); /* DepthBiasClamp (0.0f bits) */
    WU32(&w, 0UL); /* SlopeScaledDepthBias (0.0f bits) */
    WU32(&w, 1UL); /* DepthClipEnable */
    WU32(&w, 0UL); /* ScissorEnable */
    WU32(&w, 0UL); /* MultisampleEnable */
    WU32(&w, 0UL); /* AntialiasedLineEnable */
    WU64(&w, id);
    if (!RingSyncHr(r, &w)) return FALSE;
    *outId = id;
    return TRUE;
}

BOOL VagNptCmdCreatePipeline(VAG_NPT_RING *r)
{
    if (!r || !r->open || !r->devReady) return FALSE;
    if (r->pipelineReady) return TRUE;
    if (!VagNptCmdCreateBuffer(r, 65536UL, VAG_D3D11_USAGE_DEFAULT,
                               VAG_D3D11_BIND_VERTEX_BUFFER, 0UL, &r->vbId)) {
        return FALSE;
    }
    if (!VagNptCmdCreateShader(r, 9UL, kVagVsPosUvCol,
                               (ULONG)sizeof(kVagVsPosUvCol), &r->vsId)) {
        return FALSE;
    }
    if (!VagNptCmdCreateShader(r, 12UL, kVagPsBlobs[0][0],
                               kVagPsSizes[0][0], &r->psId)) {
        return FALSE;
    }
    if (!VagNptCmdCreateInputLayout(r, &r->ilId)) return FALSE;
    if (!VagNptCmdCreateRsState(r, &r->rsId)) return FALSE;
    r->pipelineReady = TRUE;
    return TRUE;
}

BOOL VagNptCmdUpdateBuffer(VAG_NPT_RING *r, ULONGLONG resId, ULONG dstOff,
                           const VOID *data, ULONG bytes)
{
    static const UCHAR zeros[8] = { 0, 0, 0, 0, 0, 0, 0, 0 };
    const UCHAR *src = (const UCHAR *)data;
    ULONG off = 0;
    if (!r || !r->open || !resId || !data || !bytes) return FALSE;
    while (off < bytes) {
        UCHAR hdr[80];
        VAG_NPT_WRITER w;
        ULONG chunk = bytes - off;
        ULONG aligned;
        if (chunk > 32768UL) chunk = 32768UL;
        aligned = (chunk + 7UL) & ~7UL;
        if (!RingReserve(r, 80UL + aligned)) return FALSE;
        WInit(&w, hdr, sizeof(hdr), VAG_NPT_CMD_RESOURCE_UPDATE, 0, resId);
        WU32(&w, 0UL);                      /* subresource */
        WU32(&w, chunk);                    /* row_pitch */
        WU32(&w, 0UL);                      /* depth_pitch */
        WU32(&w, chunk);                    /* byte_size */
        WU32(&w, 1UL);                      /* has_box */
        WU32(&w, dstOff + off);             /* box_left */
        WU32(&w, 0UL);                      /* box_top */
        WU32(&w, 0UL);                      /* box_front */
        WU32(&w, dstOff + off + chunk);     /* box_right */
        WU32(&w, 1UL);                      /* box_bottom */
        WU32(&w, 1UL);                      /* box_back */
        WU32(&w, 0UL);                      /* copy_flags */
        WU64(&w, r->ctxObjId);              /* context_id */
        WFinish(&w);
        if (w.oom || w.pos != 80UL) return FALSE;
        WriteU32LE(hdr + 16, 80UL + aligned);
        if (!RingWrite(r, hdr, 80UL)) return FALSE;
        if (!RingWrite(r, src + off, chunk)) return FALSE;
        if (aligned > chunk) {
            if (!RingWrite(r, zeros, aligned - chunk)) return FALSE;
        }
        off += chunk;
    }
    return TRUE;
}

BOOL VagNptCmdIaSetIl(VAG_NPT_RING *r, ULONGLONG ilId)
{
    UCHAR buf[64];
    VAG_NPT_WRITER w;
    WInit(&w, buf, sizeof(buf), VAG_NPT_COM(VAG_NPT_IFACE_D3D11_CTX, 10),
          0, r->ctxObjId);
    WU64(&w, ilId);
    return RingAsync(r, &w);
}

BOOL VagNptCmdIaSetVb(VAG_NPT_RING *r, ULONG slot, ULONGLONG vbId,
                      ULONG stride, ULONG offset)
{
    UCHAR buf[128];
    VAG_NPT_WRITER w;
    WInit(&w, buf, sizeof(buf), VAG_NPT_COM(VAG_NPT_IFACE_D3D11_CTX, 11),
          0, r->ctxObjId);
    WU32(&w, slot);
    WU32(&w, 1UL);
    WCount(&w, 1UL);
    WU64(&w, vbId);
    WCount(&w, 1UL);
    WU32(&w, stride);
    WCount(&w, 1UL);
    WU32(&w, offset);
    return RingAsync(r, &w);
}

BOOL VagNptCmdIaSetTopology(VAG_NPT_RING *r, ULONG topology)
{
    UCHAR buf[64];
    VAG_NPT_WRITER w;
    WInit(&w, buf, sizeof(buf), VAG_NPT_COM(VAG_NPT_IFACE_D3D11_CTX, 17),
          0, r->ctxObjId);
    WU32(&w, topology);
    return RingAsync(r, &w);
}

BOOL VagNptCmdVsSetShader(VAG_NPT_RING *r, ULONGLONG vsId)
{
    UCHAR buf[64];
    VAG_NPT_WRITER w;
    WInit(&w, buf, sizeof(buf), VAG_NPT_COM(VAG_NPT_IFACE_D3D11_CTX, 4),
          0, r->ctxObjId);
    WU64(&w, vsId);
    WCount(&w, 0UL);
    WU32(&w, 0UL);
    return RingAsync(r, &w);
}

BOOL VagNptCmdPsSetShader(VAG_NPT_RING *r, ULONGLONG psId)
{
    UCHAR buf[64];
    VAG_NPT_WRITER w;
    WInit(&w, buf, sizeof(buf), VAG_NPT_COM(VAG_NPT_IFACE_D3D11_CTX, 2),
          0, r->ctxObjId);
    WU64(&w, psId);
    WCount(&w, 0UL);
    WU32(&w, 0UL);
    return RingAsync(r, &w);
}

BOOL VagNptCmdRsSetState(VAG_NPT_RING *r, ULONGLONG rsId)
{
    UCHAR buf[64];
    VAG_NPT_WRITER w;
    WInit(&w, buf, sizeof(buf), VAG_NPT_COM(VAG_NPT_IFACE_D3D11_CTX, 36),
          0, r->ctxObjId);
    WU64(&w, rsId);
    return RingAsync(r, &w);
}

BOOL VagNptCmdRsSetViewport(VAG_NPT_RING *r, ULONG x, ULONG y, ULONG w_px, ULONG h_px)
{
    UCHAR buf[128];
    VAG_NPT_WRITER w;
    WInit(&w, buf, sizeof(buf), VAG_NPT_COM(VAG_NPT_IFACE_D3D11_CTX, 37),
          0, r->ctxObjId);
    WU32(&w, 1UL);
    WCount(&w, 1UL);
    WU32(&w, VagUIntToFloatBits(x));
    WU32(&w, VagUIntToFloatBits(y));
    WU32(&w, VagUIntToFloatBits(w_px));
    WU32(&w, VagUIntToFloatBits(h_px));
    WU32(&w, 0UL);          /* MinDepth 0.0f */
    WU32(&w, 0x3F800000UL); /* MaxDepth 1.0f */
    return RingAsync(r, &w);
}

BOOL VagNptCmdDraw(VAG_NPT_RING *r, ULONG vertexCount, ULONG startVertex)
{
    UCHAR buf[64];
    VAG_NPT_WRITER w;
    WInit(&w, buf, sizeof(buf), VAG_NPT_COM(VAG_NPT_IFACE_D3D11_CTX, 6),
          0, r->ctxObjId);
    WU32(&w, vertexCount);
    WU32(&w, startVertex);
    return RingAsync(r, &w);
}

BOOL VagNptCmdReadback(VAG_NPT_RING *r, PUCHAR dstBase, LONG dstPitch)
{
    if (!r || !r->open || !r->rtTexId || !r->stgTexId ||
        !dstBase || !r->rtW || !r->rtH) {
        return FALSE;
    }
    if (!VagNptCmdCopyResource(r, r->stgTexId, r->rtTexId)) return FALSE;
    if (!VagNptCmdFlush(r)) return FALSE;
    return VagNptCmdMapReadTex2d(r, r->stgTexId, r->rtW, r->rtH, r->rtBpp,
                                 dstBase, dstPitch);
}

BOOL VagNptCmdUpdateTex2d(VAG_NPT_RING *r, ULONGLONG texId, ULONG w_px, ULONG h_px,
                          ULONG bppBytes, const UCHAR *src, LONG pitch)
{
    static const UCHAR zeros[8] = { 0, 0, 0, 0, 0, 0, 0, 0 };
    ULONG y = 0, rowPitch, maxRows;
    if (!r || !r->open || !texId || !w_px || !h_px || !src ||
        (bppBytes != 2UL && bppBytes != 4UL) ||
        pitch < (LONG)(w_px * bppBytes)) {
        return FALSE;
    }
    rowPitch = (ULONG)pitch;
    maxRows = 32768UL / rowPitch;
    if (!maxRows) maxRows = 1UL;
    while (y < h_px) {
        UCHAR hdr[80];
        VAG_NPT_WRITER wr;
        ULONG yEnd = y + maxRows;
        ULONG strip, aligned;
        if (yEnd > h_px) yEnd = h_px;
        strip = (yEnd - y) * rowPitch;
        aligned = (strip + 7UL) & ~7UL;
        if (!RingReserve(r, 80UL + aligned)) return FALSE;
        WInit(&wr, hdr, sizeof(hdr), VAG_NPT_CMD_RESOURCE_UPDATE, 0, texId);
        WU32(&wr, 0UL);                 /* subresource */
        WU32(&wr, rowPitch);            /* row_pitch */
        WU32(&wr, strip);               /* depth_pitch */
        WU32(&wr, strip);               /* byte_size */
        WU32(&wr, (y || yEnd < h_px) ? 1UL : 0UL); /* has_box */
        WU32(&wr, 0UL);                 /* box_left */
        WU32(&wr, y);                   /* box_top */
        WU32(&wr, 0UL);                 /* box_front */
        WU32(&wr, w_px);                /* box_right */
        WU32(&wr, yEnd);                /* box_bottom */
        WU32(&wr, 1UL);                 /* box_back */
        WU32(&wr, 0UL);                 /* copy_flags */
        WU64(&wr, r->ctxObjId);         /* context_id */
        WFinish(&wr);
        if (wr.oom || wr.pos != 80UL) return FALSE;
        WriteU32LE(hdr + 16, 80UL + aligned);
        if (!RingWrite(r, hdr, 80UL)) return FALSE;
        if (!RingWrite(r, src + y * rowPitch, strip)) return FALSE;
        if (aligned > strip) {
            if (!RingWrite(r, zeros, aligned - strip)) return FALSE;
        }
        y = yEnd;
    }
    return TRUE;
}

BOOL VagNptCmdCreateBlendState(VAG_NPT_RING *r, ULONG enable, ULONG srcBlend,
                               ULONG destBlend, ULONG blendOp, ULONG writeMask,
                               ULONGLONG *outId)
{
    UCHAR buf[384];
    VAG_NPT_WRITER w;
    ULONGLONG id;
    ULONG i;
    if (!r || !r->open || !r->devReady) return FALSE;
    id = AllocObjId(r);
    WInit(&w, buf, sizeof(buf), VAG_NPT_COM(VAG_NPT_IFACE_D3D11_DEV, 17),
          VAG_NPT_CMD_FLAG_REPLY, r->devId);
    WPtr(&w, 1);
    WU32(&w, 0UL); /* AlphaToCoverageEnable */
    WU32(&w, 0UL); /* IndependentBlendEnable */
    WCount(&w, 8UL);
    for (i = 0; i < 8UL; ++i) {
        WU32(&w, enable);
        WU32(&w, srcBlend);
        WU32(&w, destBlend);
        WU32(&w, blendOp);
        WU32(&w, srcBlend);
        WU32(&w, destBlend);
        WU32(&w, blendOp);
        WU32(&w, writeMask);
    }
    WU64(&w, id);
    if (!RingSyncHr(r, &w)) return FALSE;
    *outId = id;
    return TRUE;
}

BOOL VagNptCmdOmSetBlend(VAG_NPT_RING *r, ULONGLONG blendId, ULONG sampleMask)
{
    UCHAR buf[64];
    VAG_NPT_WRITER w;
    WInit(&w, buf, sizeof(buf), VAG_NPT_COM(VAG_NPT_IFACE_D3D11_CTX, 28),
          0, r->ctxObjId);
    WU64(&w, blendId);
    WCount(&w, 0UL);
    WU32(&w, sampleMask);
    return RingAsync(r, &w);
}

BOOL VagNptCmdCreateRasterizerState(VAG_NPT_RING *r, ULONG fillMode, ULONG cullMode,
                                    ULONG scissorEnable, ULONGLONG *outId)
{
    UCHAR buf[128];
    VAG_NPT_WRITER w;
    ULONGLONG id;
    if (!r || !r->open || !r->devReady) return FALSE;
    id = AllocObjId(r);
    WInit(&w, buf, sizeof(buf), VAG_NPT_COM(VAG_NPT_IFACE_D3D11_DEV, 19),
          VAG_NPT_CMD_FLAG_REPLY, r->devId);
    WPtr(&w, 1);
    WU32(&w, fillMode);
    WU32(&w, cullMode);
    WU32(&w, 0UL); /* FrontCounterClockwise */
    WU32(&w, 0UL); /* DepthBias */
    WU32(&w, 0UL); /* DepthBiasClamp (0.0f bits) */
    WU32(&w, 0UL); /* SlopeScaledDepthBias (0.0f bits) */
    WU32(&w, 1UL); /* DepthClipEnable */
    WU32(&w, scissorEnable ? 1UL : 0UL);
    WU32(&w, 0UL); /* MultisampleEnable */
    WU32(&w, 0UL); /* AntialiasedLineEnable */
    WU64(&w, id);
    if (!RingSyncHr(r, &w)) return FALSE;
    *outId = id;
    return TRUE;
}

BOOL VagNptCmdRsSetScissor(VAG_NPT_RING *r, LONG left, LONG top,
                           LONG right, LONG bottom)
{
    UCHAR buf[96];
    VAG_NPT_WRITER w;
    WInit(&w, buf, sizeof(buf), VAG_NPT_COM(VAG_NPT_IFACE_D3D11_CTX, 38),
          0, r->ctxObjId);
    WU32(&w, 1UL);
    WCount(&w, 1UL);
    WU32(&w, (ULONG)left);
    WU32(&w, (ULONG)top);
    WU32(&w, (ULONG)right);
    WU32(&w, (ULONG)bottom);
    return RingAsync(r, &w);
}

BOOL VagNptCmdCreateSrv(VAG_NPT_RING *r, ULONGLONG texId, ULONGLONG *outId)
{
    UCHAR buf[96];
    VAG_NPT_WRITER w;
    ULONGLONG id;
    if (!r || !r->open || !r->devReady || !texId || !outId) return FALSE;
    id = AllocObjId(r);
    WInit(&w, buf, sizeof(buf), VAG_NPT_COM(VAG_NPT_IFACE_D3D11_DEV, 4),
          VAG_NPT_CMD_FLAG_REPLY, r->devId);
    WU64(&w, texId);
    WPtr(&w, 0);
    WU64(&w, id);
    if (!RingSyncHr(r, &w)) return FALSE;
    *outId = id;
    return TRUE;
}

BOOL VagNptCmdCreateSampler(VAG_NPT_RING *r, ULONG filter, ULONG addrU,
                            ULONG addrV, ULONG maxAniso, ULONG borderColor,
                            ULONGLONG *outId)
{
    UCHAR buf[256];
    VAG_NPT_WRITER w;
    ULONGLONG id;
    ULONG br, bg, bb, ba;
    if (!r || !r->open || !r->devReady || !outId) return FALSE;
    id = AllocObjId(r);
    br = VagByteToFloatBits((borderColor >> 16) & 0xFFUL);
    bg = VagByteToFloatBits((borderColor >> 8) & 0xFFUL);
    bb = VagByteToFloatBits(borderColor & 0xFFUL);
    ba = VagByteToFloatBits((borderColor >> 24) & 0xFFUL);
    WInit(&w, buf, sizeof(buf), VAG_NPT_COM(VAG_NPT_IFACE_D3D11_DEV, 20),
          VAG_NPT_CMD_FLAG_REPLY, r->devId);
    WPtr(&w, 1);
    WU32(&w, filter);
    WU32(&w, addrU);
    WU32(&w, addrV);
    WU32(&w, addrV); /* addr_w */
    WU32(&w, 0UL);   /* mip_lod_bias 0.0f */
    WU32(&w, maxAniso);
    WU32(&w, 1UL);   /* comparison func NEVER */
    WCount(&w, 4UL);
    WU32(&w, br);
    WU32(&w, bg);
    WU32(&w, bb);
    WU32(&w, ba);
    WU32(&w, 0UL);          /* min_lod */
    WU32(&w, 0x7F7FFFFFUL); /* max_lod */
    WU64(&w, id);
    if (!RingSyncHr(r, &w)) return FALSE;
    *outId = id;
    return TRUE;
}

static BOOL PsSetSlot(VAG_NPT_RING *r, ULONG method, ULONG startSlot,
                      ULONG count, ULONGLONG id)
{
    UCHAR buf[96];
    VAG_NPT_WRITER w;
    if (!r || !r->open || count != 1UL) return FALSE;
    WInit(&w, buf, sizeof(buf), VAG_NPT_COM(VAG_NPT_IFACE_D3D11_CTX, method),
          0, r->ctxObjId);
    WU32(&w, startSlot);
    WU32(&w, count);
    WCount(&w, count);
    WU64(&w, id);
    return RingAsync(r, &w);
}

BOOL VagNptCmdPsSetSrv(VAG_NPT_RING *r, ULONG startSlot, ULONG count, ULONGLONG srvId)
{
    return PsSetSlot(r, 1UL, startSlot, count, srvId);
}

BOOL VagNptCmdPsSetSampler(VAG_NPT_RING *r, ULONG startSlot, ULONG count,
                           ULONGLONG sampId)
{
    return PsSetSlot(r, 3UL, startSlot, count, sampId);
}

BOOL VagNptCmdPsSetCb(VAG_NPT_RING *r, ULONG slot, ULONGLONG cbId)
{
    UCHAR buf[64];
    VAG_NPT_WRITER w;
    if (!r || !r->open) return FALSE;
    WInit(&w, buf, sizeof(buf), VAG_NPT_COM(VAG_NPT_IFACE_D3D11_CTX, 9),
          0, r->ctxObjId);
    WU32(&w, slot);
    WU32(&w, 1UL);
    WCount(&w, 1UL);
    WU64(&w, cbId);
    return RingAsync(r, &w);
}

BOOL VagNptCmdUpdateCb(VAG_NPT_RING *r, ULONGLONG cbId, const VOID *data, ULONG bytes)
{
    static const UCHAR zeros[8] = { 0, 0, 0, 0, 0, 0, 0, 0 };
    UCHAR hdr[80];
    VAG_NPT_WRITER w;
    ULONG aligned;
    if (!r || !r->open || !cbId || !data || !bytes || bytes > 32768UL) return FALSE;
    aligned = (bytes + 7UL) & ~7UL;
    if (!RingReserve(r, 80UL + aligned)) return FALSE;
    WInit(&w, hdr, sizeof(hdr), VAG_NPT_CMD_RESOURCE_UPDATE, 0, cbId);
    WU32(&w, 0UL);     /* subresource */
    WU32(&w, bytes);   /* row_pitch */
    WU32(&w, 0UL);     /* depth_pitch */
    WU32(&w, bytes);   /* byte_size */
    WU32(&w, 0UL);     /* has_box */
    WU32(&w, 0UL);     /* box_left */
    WU32(&w, 0UL);     /* box_top */
    WU32(&w, 0UL);     /* box_front */
    WU32(&w, 0UL);     /* box_right */
    WU32(&w, 0UL);     /* box_bottom */
    WU32(&w, 0UL);     /* box_back */
    WU32(&w, 0UL);     /* copy_flags */
    WU64(&w, r->ctxObjId);
    WFinish(&w);
    if (w.oom || w.pos != 80UL) return FALSE;
    WriteU32LE(hdr + 16, 80UL + aligned);
    if (!RingWrite(r, hdr, 80UL)) return FALSE;
    if (!RingWrite(r, data, bytes)) return FALSE;
    if (aligned > bytes) {
        if (!RingWrite(r, zeros, aligned - bytes)) return FALSE;
    }
    return TRUE;
}

BOOL VagNptCmdCreatePs(VAG_NPT_RING *r, const UCHAR *dxbc, ULONG len, ULONGLONG *outId)
{
    return VagNptCmdCreateShader(r, 12UL, dxbc, len, outId);
}

BOOL VagNptCmdCreateCbBuffer(VAG_NPT_RING *r, ULONG bytes, ULONGLONG *outId)
{
    return VagNptCmdCreateBuffer(r, bytes, VAG_D3D11_USAGE_DEFAULT,
                                 VAG_D3D11_BIND_CONSTANT_BUFFER, 0UL, outId);
}

BOOL VagNptCmdCreatePsVariant(VAG_NPT_RING *r, ULONG mode, ULONG func, ULONGLONG *outId)
{
    if (!r || !outId || mode > 2UL || func > 7UL) return FALSE;
    return VagNptCmdCreateShader(r, 12UL, kVagPsBlobs[mode][func],
                                 kVagPsSizes[mode][func], outId);
}
