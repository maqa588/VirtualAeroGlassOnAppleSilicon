// SPDX-License-Identifier: MIT
// XP x86 WDM VirtIO-GPU/Neptune transport driver (v0.5).
// Binds to VirtIO-GPU (1af4:1050, cc 0380 virtio-gpu-gl-pci or cc 0300 virtio-vga-gl)
// and exposes versioned IOCTLs on \\.\XpNeptune0 for lab user-mode clients.
#include <ntifs.h>
#include "xpnpt_ioctl.h"

#define GPU_FEATURES       0x19UL /* VIRGL | RESOURCE_BLOB | CONTEXT_INIT */
#define NEPTUNE_ID         7UL
#define WIRE_VERSION       2UL
#define QUEUE_SIZE         16
#define DMA_SIZE           16384UL
#define REQ_DATA_DWORDS    1024
#define REPLY_DATA_DWORDS  64

#define CMD_RES_UNREF        0x102UL
#define CMD_SET_SCANOUT      0x103UL
#define CMD_RES_FLUSH        0x104UL
#define CMD_GET_CAPSETINFO   0x108UL
#define CMD_GET_CAPSET       0x109UL
#define CMD_RES_CREATEBLOB   0x10cUL
#define CMD_SET_SCANOUT_BLOB 0x10dUL
#define CMD_CTX_CREATE     0x200UL
#define CMD_CTX_DESTROY    0x201UL
#define CMD_SUBMIT_3D      0x207UL
#define CMD_RES_MAPBLOB    0x208UL
#define CMD_RES_UNMAPBLOB  0x209UL

#define RESP_OK            0x1100UL
#define RESP_INFO          0x1102UL
#define RESP_CAPSET        0x1103UL
#define RESP_MAP_INFO      0x1106UL

#define BAR2_SIZE          16384UL
#define EXPECTED_BAR4_SIZE 0x4000000UL

typedef struct _DESCRIPTOR {
    ULONGLONG address;
    ULONG length;
    USHORT flags, next;
} DESCRIPTOR;

typedef struct _REQ_PACKET {
    ULONG type, flags;
    ULONGLONG fence;
    ULONG context, padding;
    ULONG data[REQ_DATA_DWORDS];
} REQ_PACKET;

typedef struct _REPLY_PACKET {
    ULONG type, flags;
    ULONGLONG fence;
    ULONG context, padding;
    ULONG data[REPLY_DATA_DWORDS];
} REPLY_PACKET;

typedef struct _QUEUE {
    DESCRIPTOR desc[QUEUE_SIZE];
    USHORT flags, avail, ring[QUEUE_SIZE];
    volatile USHORT usedFlags, used;
    volatile struct { ULONG id, bytes; } result[QUEUE_SIZE];
    REQ_PACKET request;
    REPLY_PACKET reply;
} QUEUE;

C_ASSERT(FIELD_OFFSET(REQ_PACKET, data) == 24);
C_ASSERT(FIELD_OFFSET(REPLY_PACKET, data) == 24);
C_ASSERT(sizeof(DESCRIPTOR) == 16);
C_ASSERT(FIELD_OFFSET(QUEUE, usedFlags) % 4 == 0);
C_ASSERT(sizeof(QUEUE) <= DMA_SIZE);
C_ASSERT(XPNPT_MAX_SUBMIT_BYTES + 8 <= REQ_DATA_DWORDS * 4);

typedef struct _BLOB_ENTRY {
    BOOLEAN used;
    ULONG resId;
    ULONG offset;
    ULONG size;
    ULONG alignedSize;
    PUCHAR kva;
    PMDL mdl;
    PVOID uva;
    PEPROCESS ownerProcess;
} BLOB_ENTRY;

typedef struct _DEVICE {
    BOOLEAN isControl;
    PDEVICE_OBJECT self, lower, pdo;
    PDEVICE_OBJECT ctrlDevice;
    PDRIVER_OBJECT driverObject;
    KMUTEX lock;
    BOOLEAN symLinkCreated;
    BOOLEAN ready;
    BOOLEAN queueDead;
    BOOLEAN dmaPinned;
    BOOLEAN scanoutActive;

    PUCHAR bar2Base, common, config, notifyBase, notify;
    ULONG barMapLen;
    ULONG multiplier, notifyLength;
    PHYSICAL_ADDRESS hostmem;
    ULONG hostmemSize;

    PDMA_ADAPTER adapter;
    QUEUE *queue;
    PHYSICAL_ADDRESS dma;

    ULONG stage, capsets, wire, caps, lastReply;

    PFILE_OBJECT ownerFile;
    ULONG ctxId;
    ULONG nextCtxId;
    ULONG nextResId;
    BLOB_ENTRY blobs[XPNPT_MAX_BLOBS];
} DEVICE;

typedef struct _CTRL_DEVICE {
    BOOLEAN isControl;
    PDEVICE_OBJECT self;
    DEVICE *owner;
} CTRL_DEVICE;

#define READ16(p, offset) READ_REGISTER_USHORT((PUSHORT)((p) + (offset)))
#define READ32(p, offset) READ_REGISTER_ULONG((PULONG)((p) + (offset)))
#define WRITE16(p, offset, v) WRITE_REGISTER_USHORT((PUSHORT)((p) + (offset)), (v))
#define WRITE32(p, offset, v) WRITE_REGISTER_ULONG((PULONG)((p) + (offset)), (v))

static VOID DelayOneMs(VOID)
{
    LARGE_INTEGER delay;
    delay.QuadPart = -10000;
    KeDelayExecutionThread(KernelMode, FALSE, &delay);
}

static BOOLEAN ResetDevice(PUCHAR common)
{
    ULONG i;
    if (!common) return TRUE;
    WRITE_REGISTER_UCHAR(common + 20, 0);
    for (i = 0; i < 1000; ++i) {
        if (READ_REGISTER_UCHAR(common + 20) == 0) return TRUE;
        DelayOneMs();
    }
    return FALSE;
}

static BOOLEAN ConfigureQueue(DEVICE *dev)
{
    PUCHAR c = dev->common;
    ULONG high, low, index;
    if (!ResetDevice(c)) return FALSE;
    if (dev->queue) {
        RtlZeroMemory(dev->queue, DMA_SIZE);
        dev->queue->flags = 1; /* poll, suppress completion interrupts */
    }
    dev->queueDead = FALSE;
    dev->scanoutActive = FALSE;
    WRITE_REGISTER_UCHAR(c + 20, 1);
    WRITE_REGISTER_UCHAR(c + 20, 3);
    WRITE32(c, 0, 0);
    low = READ32(c, 4);
    WRITE32(c, 0, 1);
    high = READ32(c, 4);
    if (!(high & 1) || (low & GPU_FEATURES) != GPU_FEATURES) return FALSE;
    WRITE32(c, 8, 0);
    WRITE32(c, 12, GPU_FEATURES);
    WRITE32(c, 8, 1);
    WRITE32(c, 12, 1); /* VIRTIO_F_VERSION_1 */
    WRITE_REGISTER_UCHAR(c + 20, 11);
    if (!(READ_REGISTER_UCHAR(c + 20) & 8)) return FALSE;

    dev->stage = 4;
    WRITE16(c, 22, 0);
    if (READ16(c, 24) < QUEUE_SIZE || READ16(c, 28)) return FALSE;
    index = READ16(c, 30);
    if ((ULONGLONG)index * dev->multiplier > dev->notifyLength - 2) return FALSE;
    dev->notify = dev->notifyBase + index * dev->multiplier;
    dev->queue->flags = 1; /* poll, suppress completion interrupts */
    WRITE16(c, 24, QUEUE_SIZE);
    WRITE32(c, 32, dev->dma.LowPart);
    WRITE32(c, 36, 0);
    WRITE32(c, 40, dev->dma.LowPart + FIELD_OFFSET(QUEUE, flags));
    WRITE32(c, 44, 0);
    WRITE32(c, 48, dev->dma.LowPart + FIELD_OFFSET(QUEUE, usedFlags));
    WRITE32(c, 52, 0);
    WRITE16(c, 28, 1);
    WRITE_REGISTER_UCHAR(c + 20, 15);
    return TRUE;
}

static BOOLEAN InitVirtioDeviceLocked(DEVICE *dev)
{
    return ConfigureQueue(dev);
}

// Single outstanding descriptor chain. Never recycle after a timeout.
static BOOLEAN SendCmd(DEVICE *dev, ULONG type, ULONG context,
                       ULONG size, ULONG expected, ULONG minimum)
{
    QUEUE *q = dev->queue;
    USHORT slot;
    ULONG i;
    if (!q || dev->queueDead) return FALSE;
    slot = (USHORT)(q->avail % QUEUE_SIZE);
    q->request.type = type;
    q->request.flags = 0;
    q->request.fence = 0;
    q->request.context = context;
    q->request.padding = 0;
    RtlZeroMemory(&q->reply, sizeof(REPLY_PACKET));
    q->desc[0].address = dev->dma.QuadPart + FIELD_OFFSET(QUEUE, request);
    q->desc[0].length = size;
    q->desc[0].flags = 1;
    q->desc[0].next = 1;
    q->desc[1].address = dev->dma.QuadPart + FIELD_OFFSET(QUEUE, reply);
    q->desc[1].length = sizeof(REPLY_PACKET);
    q->desc[1].flags = 2;
    q->desc[1].next = 0;
    q->ring[slot] = 0;
    KeMemoryBarrier();
    ++q->avail;
    KeMemoryBarrier();
    WRITE16(dev->notify, 0, 0);
    for (i = 0; i < 3000; ++i) {
        if (q->used == q->avail) {
            KeMemoryBarrier();
            dev->lastReply = q->reply.type;
            return q->result[slot].id == 0 &&
                   q->result[slot].bytes >= minimum &&
                   q->result[slot].bytes <= sizeof(REPLY_PACKET) &&
                   q->reply.type == expected;
        }
        DelayOneMs();
    }
    dev->queueDead = TRUE;
    return FALSE;
}

static VOID DestroyBlobEntry(DEVICE *dev, BLOB_ENTRY *b)
{
    KAPC_STATE apc;
    ULONG *d;
    ULONG resId;
    BOOLEAN attached = FALSE;
    BOOLEAN wasMapped;

    if (!b->used) return;
    resId = b->resId;
    wasMapped = (b->uva != NULL || b->kva != NULL || b->mdl != NULL);

    // Always unmap user VA before freeing MDL, kernel VA, or VirtIO blob.
    if (b->uva && b->mdl) {
        if (b->ownerProcess && PsGetCurrentProcess() != b->ownerProcess) {
            KeStackAttachProcess(b->ownerProcess, &apc);
            attached = TRUE;
        }
        MmUnmapLockedPages(b->uva, b->mdl);
        if (attached) KeUnstackDetachProcess(&apc);
        b->uva = NULL;
    }
    if (b->ownerProcess) {
        ObDereferenceObject(b->ownerProcess);
        b->ownerProcess = NULL;
    }
    if (b->mdl) {
        IoFreeMdl(b->mdl);
        b->mdl = NULL;
    }
    if (b->kva) {
        MmUnmapIoSpace(b->kva, b->size);
        b->kva = NULL;
    }

    if (dev->queue && !dev->queueDead && dev->ctxId) {
        d = dev->queue->request.data;
        if (wasMapped) {
            d[0] = resId;
            d[1] = 0;
            (VOID)SendCmd(dev, CMD_RES_UNMAPBLOB, dev->ctxId, 32, RESP_OK, 24);
        }
        d[0] = resId;
        d[1] = 0;
        (VOID)SendCmd(dev, CMD_RES_UNREF, dev->ctxId, 32, RESP_OK, 24);
    }

    RtlZeroMemory(b, sizeof(*b));
}

static VOID DestroySessionLocked(DEVICE *dev)
{
    ULONG i;
    BOOLEAN hadScanout = dev->scanoutActive;
    for (i = 0; i < XPNPT_MAX_BLOBS; ++i) {
        if (dev->blobs[i].used) DestroyBlobEntry(dev, &dev->blobs[i]);
    }
    if (dev->ctxId) {
        if (dev->queue && !dev->queueDead)
            (VOID)SendCmd(dev, CMD_CTX_DESTROY, dev->ctxId, 24, RESP_OK, 24);
        dev->ctxId = 0;
    }
    /* In QEMU virtio-vga-gl, SET_SCANOUT_BLOB sets parent_obj.enable=1 and
     * SET_SCANOUT(res_id=0) does not clear it. Resetting the VirtIO device
     * triggers virtio_gpu_gl_reset -> enable=0 + vim_gl_scanout_disable,
     * immediately restoring XP's Bochs VBE 2D desktop, then re-initializes
     * the control queue so subsequent 3D sessions run without reboot. */
    if (hadScanout && dev->common && dev->queue) {
        dev->scanoutActive = FALSE;
        if (!InitVirtioDeviceLocked(dev))
            dev->queueDead = TRUE;
    }
}

static BOOLEAN AllocBar4Offset(DEVICE *dev, ULONG alignedSize, ULONG *outOffset)
{
    ULONG cand;
    ULONG i;
    BOOLEAN overlap;

    if (!alignedSize || alignedSize > dev->hostmemSize) return FALSE;
    for (cand = 0; cand <= dev->hostmemSize - alignedSize; cand += XPNPT_BLOB_ALIGN) {
        overlap = FALSE;
        for (i = 0; i < XPNPT_MAX_BLOBS; ++i) {
            BLOB_ENTRY *b = &dev->blobs[i];
            if (!b->used || !b->alignedSize) continue;
            if (cand < b->offset + b->alignedSize && cand + alignedSize > b->offset) {
                overlap = TRUE;
                break;
            }
        }
        if (!overlap) {
            *outOffset = cand;
            return TRUE;
        }
    }
    return FALSE;
}

static VOID ReportRegistry(DEVICE *dev)
{
    HANDLE key;
    UNICODE_STRING name;
    ULONG values[5];
    values[0] = dev->stage;
    values[1] = dev->capsets;
    values[2] = dev->wire;
    values[3] = dev->caps;
    values[4] = dev->lastReply;
    if (NT_SUCCESS(IoOpenDeviceRegistryKey(dev->pdo, PLUGPLAY_REGKEY_DEVICE,
                                           KEY_SET_VALUE, &key))) {
        RtlInitUnicodeString(&name, L"XpNptResult");
        ZwSetValueKey(key, &name, 0, REG_BINARY, values, sizeof(values));
        ZwClose(key);
    }
}

static NTSTATUS Complete(PDEVICE_OBJECT device, PIRP irp, PVOID context)
{
    UNREFERENCED_PARAMETER(device);
    UNREFERENCED_PARAMETER(irp);
    KeSetEvent((PKEVENT)context, IO_NO_INCREMENT, FALSE);
    return STATUS_MORE_PROCESSING_REQUIRED;
}

static NTSTATUS WaitLower(DEVICE *dev, PIRP irp)
{
    KEVENT event;
    NTSTATUS status;
    KeInitializeEvent(&event, NotificationEvent, FALSE);
    IoSetCompletionRoutine(irp, Complete, &event, TRUE, TRUE, TRUE);
    status = IoCallDriver(dev->lower, irp);
    if (status == STATUS_PENDING)
        KeWaitForSingleObject(&event, Executive, KernelMode, FALSE, NULL);
    return irp->IoStatus.Status;
}

static BOOLEAN ReadPci(DEVICE *dev, PUCHAR pci)
{
    PIRP irp = IoAllocateIrp(dev->lower->StackSize, FALSE);
    PIO_STACK_LOCATION stack;
    BOOLEAN ok;
    if (!irp) return FALSE;
    stack = IoGetNextIrpStackLocation(irp);
    stack->MajorFunction = IRP_MJ_PNP;
    stack->MinorFunction = IRP_MN_READ_CONFIG;
    stack->Parameters.ReadWriteConfig.WhichSpace = PCI_WHICHSPACE_CONFIG;
    stack->Parameters.ReadWriteConfig.Buffer = pci;
    stack->Parameters.ReadWriteConfig.Offset = 0;
    stack->Parameters.ReadWriteConfig.Length = 256;
    irp->IoStatus.Status = STATUS_NOT_SUPPORTED;
    ok = NT_SUCCESS(WaitLower(dev, irp)) && irp->IoStatus.Information == 256;
    IoFreeIrp(irp);
    return ok;
}

static BOOLEAN MapPciBars(DEVICE *dev, PUCHAR pci,
                          PCM_RESOURCE_LIST raw,
                          PCM_RESOURCE_LIST translated)
{
    ULONG i, pos, steps, offset, span;
    UCHAR capBar = 0xFF, shmBar = 0xFF;
    ULONG capBarBase = 0, shmBarBase = 0;
    ULONG capBarLen = 0, shmBarLen = 0;
    PHYSICAL_ADDRESS capBarTrans, shmBarTrans;
    PCM_PARTIAL_RESOURCE_LIST a, b;

    if (!raw || !translated || raw->Count != 1 || translated->Count != 1) return FALSE;
    if (*(PULONG)pci != 0x10501af4 || pci[11] != 3 ||
        (pci[10] != 0x80 && pci[10] != 0x00)) return FALSE;

    capBarTrans.QuadPart = 0;
    shmBarTrans.QuadPart = 0;

    /* Pass 1: discover VirtIO PCI capability BAR index and shared-memory BAR index */
    pos = pci[0x34];
    for (steps = 0; steps < 48 && pos >= 64 && pos <= 240 && !(pos & 3);
         ++steps, pos = pci[pos + 1]) {
        UCHAR cfgType, barIdx;
        if (pci[pos] != 9 || pci[pos + 2] < 16) continue;
        cfgType = pci[pos + 3];
        barIdx = pci[pos + 4];
        if (barIdx >= 6) continue;
        if (cfgType == 1 || cfgType == 2 || cfgType == 4) {
            if (capBar == 0xFF) capBar = barIdx;
        } else if (cfgType == 8) {
            if (shmBar == 0xFF) shmBar = barIdx;
        }
    }
    if (capBar == 0xFF) capBar = 2;
    if (shmBar == 0xFF) shmBar = 4;

    {
        ULONG rawCap = *(PULONG)(pci + 0x10 + (ULONG)capBar * 4UL);
        ULONG rawShm = *(PULONG)(pci + 0x10 + (ULONG)shmBar * 4UL);
        if ((rawCap & 6UL) == 4UL && capBar < 5 &&
            *(PULONG)(pci + 0x14 + (ULONG)capBar * 4UL) != 0)
            return FALSE;
        if ((rawShm & 6UL) == 4UL && shmBar < 5 &&
            *(PULONG)(pci + 0x14 + (ULONG)shmBar * 4UL) != 0)
            return FALSE;
        capBarBase = rawCap & ~15UL;
        shmBarBase = rawShm & ~15UL;
    }

    a = &raw->List[0].PartialResourceList;
    b = &translated->List[0].PartialResourceList;
    if (a->Count != b->Count) return FALSE;

    for (i = 0; i < a->Count; ++i) {
        PCM_PARTIAL_RESOURCE_DESCRIPTOR r = a->PartialDescriptors + i;
        PCM_PARTIAL_RESOURCE_DESCRIPTOR t = b->PartialDescriptors + i;
        if (r->Type != CmResourceTypeMemory || t->Type != CmResourceTypeMemory) continue;
        if (shmBarBase && r->u.Memory.Start.QuadPart == shmBarBase &&
            t->u.Memory.Length >= 0x100000UL) {
            shmBarTrans = t->u.Memory.Start;
            shmBarLen = t->u.Memory.Length;
        }
        if (capBarBase && r->u.Memory.Start.QuadPart == capBarBase &&
            t->u.Memory.Length >= 4096UL) {
            capBarTrans = t->u.Memory.Start;
            capBarLen = t->u.Memory.Length;
        }
    }
    if (!capBarLen || !shmBarLen) return FALSE;

    dev->bar2Base = MmMapIoSpace(capBarTrans, capBarLen, MmNonCached);
    if (!dev->bar2Base) return FALSE;
    dev->barMapLen = capBarLen;
    dev->hostmem = shmBarTrans;
    dev->hostmemSize = shmBarLen;

    pos = pci[0x34];
    for (steps = 0; steps < 48 && pos >= 64 && pos <= 240 && !(pos & 3);
         ++steps, pos = pci[pos + 1]) {
        if (pci[pos] != 9 || pci[pos + 2] < 16 || pci[pos + 4] != capBar) continue;
        offset = *(PULONG)(pci + pos + 8);
        span = *(PULONG)(pci + pos + 12);
        if (offset >= capBarLen || span > capBarLen - offset || (offset & 3)) continue;
        switch (pci[pos + 3]) {
        case 1:
            if (span >= 56) dev->common = dev->bar2Base + offset;
            break;
        case 2:
            if (span >= 2 && pos <= 236 && pci[pos + 2] >= 20) {
                dev->notifyBase = dev->bar2Base + offset;
                dev->notify = dev->notifyBase;
                dev->notifyLength = span;
                dev->multiplier = *(PULONG)(pci + pos + 16);
            }
            break;
        case 4:
            if (span >= 16) dev->config = dev->bar2Base + offset;
            break;
        }
    }
    return dev->common && dev->config && dev->notify && dev->hostmem.QuadPart != 0;
}

static VOID TeardownHardwareLocked(DEVICE *dev)
{
    UNICODE_STRING symLink;

    dev->ready = FALSE;
    DestroySessionLocked(dev);
    dev->ownerFile = NULL;

    if (dev->symLinkCreated) {
        RtlInitUnicodeString(&symLink, XPNPT_SYMLINK_NAME_W);
        IoDeleteSymbolicLink(&symLink);
        dev->symLinkCreated = FALSE;
    }
    if (dev->ctrlDevice) {
        IoDeleteDevice(dev->ctrlDevice);
        dev->ctrlDevice = NULL;
    }

    if (dev->common) {
        if (!ResetDevice(dev->common)) {
            // Keep the DMA buffer pinned if the device failed to stop.
            dev->dmaPinned = TRUE;
            dev->stage = 10;
            ReportRegistry(dev);
        }
    }

    if (dev->queue && dev->adapter && !dev->dmaPinned) {
        dev->adapter->DmaOperations->FreeCommonBuffer(
            dev->adapter, DMA_SIZE, dev->dma, dev->queue, FALSE);
        dev->queue = NULL;
    }
    if (dev->adapter && !dev->dmaPinned) {
        dev->adapter->DmaOperations->PutDmaAdapter(dev->adapter);
        dev->adapter = NULL;
    }
    if (dev->bar2Base) {
        MmUnmapIoSpace(dev->bar2Base, dev->barMapLen ? dev->barMapLen : BAR2_SIZE);
        dev->bar2Base = NULL;
        dev->barMapLen = 0;
    }
    dev->common = NULL;
    dev->config = NULL;
    dev->notifyBase = NULL;
    dev->notify = NULL;
    dev->hostmem.QuadPart = 0;
    dev->hostmemSize = 0;
    dev->scanoutActive = FALSE;
}

static NTSTATUS StartHardware(DEVICE *dev, PIO_STACK_LOCATION stack)
{
    UCHAR pci[256];
    DEVICE_DESCRIPTION desc;
    UNICODE_STRING devName, symLink;
    ULONG registers, i;
    NTSTATUS status = STATUS_UNSUCCESSFUL;

    KeWaitForSingleObject(&dev->lock, Executive, KernelMode, FALSE, NULL);

    if (dev->ready) {
        KeReleaseMutex(&dev->lock, FALSE);
        return STATUS_SUCCESS;
    }

    dev->queueDead = FALSE;
    dev->stage = 1;
    if (!ReadPci(dev, pci)) goto fail;

    dev->stage = 2;
    if (!MapPciBars(dev, pci,
                    stack->Parameters.StartDevice.AllocatedResources,
                    stack->Parameters.StartDevice.AllocatedResourcesTranslated))
        goto fail;

    if ((pci[4] & 6) != 6) goto fail;

    RtlZeroMemory(&desc, sizeof(desc));
    desc.Version = DEVICE_DESCRIPTION_VERSION;
    desc.Master = TRUE;
    desc.Dma32BitAddresses = TRUE;
    desc.InterfaceType = PCIBus;
    desc.MaximumLength = DMA_SIZE;
    dev->adapter = IoGetDmaAdapter(dev->pdo, &desc, &registers);
    if (!dev->adapter) goto fail;

    dev->queue = dev->adapter->DmaOperations->AllocateCommonBuffer(
        dev->adapter, DMA_SIZE, &dev->dma, FALSE);
    if (!dev->queue) goto fail;
    RtlZeroMemory(dev->queue, DMA_SIZE);
    if (dev->dma.HighPart || dev->dma.LowPart > MAXULONG - sizeof(QUEUE))
        goto fail;

    dev->stage = 3;
    if (!InitVirtioDeviceLocked(dev)) goto fail;

    dev->stage = 5;
    dev->capsets = READ32(dev->config, 12);
    if (dev->capsets > 32) goto fail;
    for (i = 0; i < dev->capsets; ++i) {
        dev->queue->request.data[0] = i;
        if (!SendCmd(dev, CMD_GET_CAPSETINFO, 0, 32, RESP_INFO, 40)) goto fail;
        if (dev->queue->reply.data[0] == NEPTUNE_ID) break;
    }
    if (i == dev->capsets || dev->queue->reply.data[2] > sizeof(dev->queue->reply.data))
        goto fail;

    dev->stage = 6;
    dev->queue->request.data[0] = NEPTUNE_ID;
    if (!SendCmd(dev, CMD_GET_CAPSET, 0, 32, RESP_CAPSET, 32)) goto fail;
    dev->wire = dev->queue->reply.data[0];
    dev->caps = dev->queue->reply.data[1];
    if (dev->wire != WIRE_VERSION) goto fail;

    RtlInitUnicodeString(&devName, XPNPT_DEVICE_NAME_W);
    RtlInitUnicodeString(&symLink, XPNPT_SYMLINK_NAME_W);
    status = IoCreateDevice(dev->driverObject, sizeof(CTRL_DEVICE), &devName,
        FILE_DEVICE_UNKNOWN, FILE_DEVICE_SECURE_OPEN, FALSE, &dev->ctrlDevice);
    if (!NT_SUCCESS(status)) goto fail;
    {
        CTRL_DEVICE *ctrl = dev->ctrlDevice->DeviceExtension;
        RtlZeroMemory(ctrl, sizeof(*ctrl));
        ctrl->isControl = TRUE;
        ctrl->self = dev->ctrlDevice;
        ctrl->owner = dev;
        dev->ctrlDevice->Flags |= DO_BUFFERED_IO;
        dev->ctrlDevice->Flags &= ~DO_DEVICE_INITIALIZING;
    }
    status = IoCreateSymbolicLink(&symLink, &devName);
    if (!NT_SUCCESS(status)) goto fail;
    dev->symLinkCreated = TRUE;

    dev->nextCtxId = 1;
    dev->nextResId = 1;
    dev->ready = TRUE;
    dev->stage = 20;
    ReportRegistry(dev);
    KeReleaseMutex(&dev->lock, FALSE);
    return STATUS_SUCCESS;

fail:
    ReportRegistry(dev);
    TeardownHardwareLocked(dev);
    KeReleaseMutex(&dev->lock, FALSE);
    return NT_SUCCESS(status) ? STATUS_UNSUCCESSFUL : status;
}

static NTSTATUS Forward(PDEVICE_OBJECT device, PIRP irp)
{
    DEVICE *dev = device->DeviceExtension;
    IoSkipCurrentIrpStackLocation(irp);
    return IoCallDriver(dev->lower, irp);
}

static NTSTATUS DispatchPassThrough(PDEVICE_OBJECT device, PIRP irp)
{
    BOOLEAN *isCtrl = (BOOLEAN *)device->DeviceExtension;
    if (*isCtrl) {
        irp->IoStatus.Status = STATUS_INVALID_DEVICE_REQUEST;
        irp->IoStatus.Information = 0;
        IoCompleteRequest(irp, IO_NO_INCREMENT);
        return STATUS_INVALID_DEVICE_REQUEST;
    }
    return Forward(device, irp);
}

static NTSTATUS HandleCreate(PDEVICE_OBJECT device, PIRP irp)
{
    BOOLEAN *isCtrl = (BOOLEAN *)device->DeviceExtension;
    DEVICE *dev;
    PIO_STACK_LOCATION stack = IoGetCurrentIrpStackLocation(irp);
    NTSTATUS status;

    if (!*isCtrl) return Forward(device, irp);
    dev = ((CTRL_DEVICE *)device->DeviceExtension)->owner;

    KeWaitForSingleObject(&dev->lock, Executive, KernelMode, FALSE, NULL);
    if (!dev->ready || dev->queueDead) {
        status = STATUS_DEVICE_NOT_READY;
    } else if (dev->ownerFile != NULL) {
        status = STATUS_DEVICE_BUSY;
    } else {
        dev->ownerFile = stack->FileObject;
        status = STATUS_SUCCESS;
    }
    KeReleaseMutex(&dev->lock, FALSE);

    irp->IoStatus.Status = status;
    irp->IoStatus.Information = 0;
    IoCompleteRequest(irp, IO_NO_INCREMENT);
    return status;
}

static NTSTATUS HandleCleanup(PDEVICE_OBJECT device, PIRP irp)
{
    BOOLEAN *isCtrl = (BOOLEAN *)device->DeviceExtension;
    DEVICE *dev;
    PIO_STACK_LOCATION stack = IoGetCurrentIrpStackLocation(irp);

    if (!*isCtrl) return Forward(device, irp);
    dev = ((CTRL_DEVICE *)device->DeviceExtension)->owner;

    KeWaitForSingleObject(&dev->lock, Executive, KernelMode, FALSE, NULL);
    if (stack->FileObject == dev->ownerFile) {
        DestroySessionLocked(dev);
        dev->ownerFile = NULL;
    }
    KeReleaseMutex(&dev->lock, FALSE);

    irp->IoStatus.Status = STATUS_SUCCESS;
    irp->IoStatus.Information = 0;
    IoCompleteRequest(irp, IO_NO_INCREMENT);
    return STATUS_SUCCESS;
}

static NTSTATUS HandleClose(PDEVICE_OBJECT device, PIRP irp)
{
    BOOLEAN *isCtrl = (BOOLEAN *)device->DeviceExtension;
    if (!*isCtrl) return Forward(device, irp);
    irp->IoStatus.Status = STATUS_SUCCESS;
    irp->IoStatus.Information = 0;
    IoCompleteRequest(irp, IO_NO_INCREMENT);
    return STATUS_SUCCESS;
}

static NTSTATUS IoctlBlobCreate(DEVICE *dev, ULONG size, XPNPT_BLOB_CREATE_OUT *out)
{
    ULONG i, slot = XPNPT_MAX_BLOBS, alignedSize, offset, resId;
    BLOB_ENTRY *b;
    ULONG *d;
    PHYSICAL_ADDRESS phys;
    PUCHAR kva = NULL;
    PMDL mdl = NULL;
    PVOID uva = NULL;
    PEPROCESS proc = NULL;
    BOOLEAN created = FALSE, mapped = FALSE;

    if (!dev->ctxId) return STATUS_INVALID_DEVICE_STATE;
    if (!size || size > XPNPT_MAX_BLOB_BYTES || (size & (XPNPT_PAGE_SIZE - 1)))
        return STATUS_INVALID_PARAMETER;

    for (i = 0; i < XPNPT_MAX_BLOBS; ++i) {
        if (!dev->blobs[i].used) { slot = i; break; }
    }
    if (slot == XPNPT_MAX_BLOBS) return STATUS_INSUFFICIENT_RESOURCES;

    alignedSize = (size + XPNPT_BLOB_ALIGN - 1UL) & ~(XPNPT_BLOB_ALIGN - 1UL);
    if (alignedSize < size) return STATUS_INVALID_PARAMETER;
    if (!AllocBar4Offset(dev, alignedSize, &offset))
        return STATUS_INSUFFICIENT_RESOURCES;

    resId = dev->nextResId++;
    if (!resId) resId = dev->nextResId++;

    d = dev->queue->request.data;
    RtlZeroMemory(d, 64);
    d[0] = resId;
    d[1] = 2; /* VIRTIO_GPU_BLOB_MEM_HOST3D */
    d[2] = 1; /* VIRTIO_GPU_BLOB_FLAG_USE_MAPPABLE */
    d[6] = size;
    if (!SendCmd(dev, CMD_RES_CREATEBLOB, dev->ctxId, 56, RESP_OK, 24))
        return STATUS_UNSUCCESSFUL;
    created = TRUE;

    RtlZeroMemory(d, 64);
    d[0] = resId;
    d[1] = 0;
    d[2] = offset;
    d[3] = 0;
    if (!SendCmd(dev, CMD_RES_MAPBLOB, dev->ctxId, 40, RESP_MAP_INFO, 32))
        goto fail;
    mapped = TRUE;

    phys.QuadPart = dev->hostmem.QuadPart + offset;
    kva = MmMapIoSpace(phys, size, MmNonCached);
    if (!kva) goto fail;

    mdl = IoAllocateMdl(kva, size, FALSE, FALSE, NULL);
    if (!mdl) goto fail;
    MmBuildMdlForNonPagedPool(mdl);

    __try {
        uva = MmMapLockedPagesSpecifyCache(
            mdl, UserMode, MmNonCached, NULL, FALSE, NormalPagePriority);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        uva = NULL;
    }
    if (!uva) goto fail;

    proc = PsGetCurrentProcess();
    ObReferenceObject(proc);

    b = &dev->blobs[slot];
    b->used = TRUE;
    b->resId = resId;
    b->offset = offset;
    b->size = size;
    b->alignedSize = alignedSize;
    b->kva = kva;
    b->mdl = mdl;
    b->uva = uva;
    b->ownerProcess = proc;

    out->res_id = resId;
    out->size = size;
    out->user_va = (ULONGLONG)(ULONG_PTR)uva;
    return STATUS_SUCCESS;

fail:
    if (uva && mdl) MmUnmapLockedPages(uva, mdl);
    if (mdl) IoFreeMdl(mdl);
    if (kva) MmUnmapIoSpace(kva, size);
    if (!dev->queueDead) {
        if (mapped) {
            d[0] = resId;
            d[1] = 0;
            (VOID)SendCmd(dev, CMD_RES_UNMAPBLOB, dev->ctxId, 32, RESP_OK, 24);
        }
        if (created) {
            d[0] = resId;
            d[1] = 0;
            (VOID)SendCmd(dev, CMD_RES_UNREF, dev->ctxId, 32, RESP_OK, 24);
        }
    }
    return STATUS_UNSUCCESSFUL;
}

static NTSTATUS HandleDeviceControl(PDEVICE_OBJECT device, PIRP irp)
{
    BOOLEAN *isCtrl = (BOOLEAN *)device->DeviceExtension;
    DEVICE *dev;
    PIO_STACK_LOCATION stack = IoGetCurrentIrpStackLocation(irp);
    ULONG code = stack->Parameters.DeviceIoControl.IoControlCode;
    ULONG inLen = stack->Parameters.DeviceIoControl.InputBufferLength;
    ULONG outLen = stack->Parameters.DeviceIoControl.OutputBufferLength;
    PVOID buf = irp->AssociatedIrp.SystemBuffer;
    NTSTATUS status = STATUS_INVALID_DEVICE_REQUEST;
    ULONG_PTR info = 0;

    if (!*isCtrl) return Forward(device, irp);
    dev = ((CTRL_DEVICE *)device->DeviceExtension)->owner;

    KeWaitForSingleObject(&dev->lock, Executive, KernelMode, FALSE, NULL);

    if (!dev->ready || dev->queueDead) {
        status = STATUS_DEVICE_NOT_READY;
        goto done;
    }
    if (stack->FileObject != dev->ownerFile) {
        status = STATUS_ACCESS_DENIED;
        goto done;
    }

    switch (code) {
    case IOCTL_XPNPT_GET_INFO: {
        XPNPT_INFO *out = (XPNPT_INFO *)buf;
        if (outLen < sizeof(XPNPT_INFO)) {
            status = STATUS_BUFFER_TOO_SMALL;
            break;
        }
        RtlZeroMemory(out, sizeof(*out));
        out->abi_version = XPNPT_ABI_VERSION;
        out->wire_version = dev->wire;
        out->caps_flags = dev->caps;
        out->capset_count = dev->capsets;
        out->hostmem_size = dev->hostmemSize;
        out->max_submit_bytes = XPNPT_MAX_SUBMIT_BYTES;
        out->bar4_lo = dev->hostmem.LowPart;
        out->bar4_hi = dev->hostmem.HighPart;
        info = sizeof(XPNPT_INFO);
        status = STATUS_SUCCESS;
        break;
    }
    case IOCTL_XPNPT_CTX_CREATE: {
        XPNPT_CTX_CREATE_IN *in = (XPNPT_CTX_CREATE_IN *)buf;
        XPNPT_CTX_CREATE_OUT *out = (XPNPT_CTX_CREATE_OUT *)buf;
        char nameCopy[64];
        ULONG nameLen = 0, ctxId;
        ULONG *d;
        if (inLen < sizeof(XPNPT_CTX_CREATE_IN) || outLen < sizeof(XPNPT_CTX_CREATE_OUT)) {
            status = STATUS_BUFFER_TOO_SMALL;
            break;
        }
        if (dev->ctxId) {
            status = STATUS_DEVICE_BUSY;
            break;
        }
        RtlCopyMemory(nameCopy, in->name, sizeof(nameCopy));
        nameCopy[63] = '\0';
        while (nameLen < 63 && nameCopy[nameLen]) ++nameLen;
        if (!nameLen) {
            RtlCopyMemory(nameCopy, "xpnpt", 5);
            nameLen = 5;
        }
        ctxId = dev->nextCtxId++;
        if (!ctxId) ctxId = dev->nextCtxId++;
        d = dev->queue->request.data;
        RtlZeroMemory(d, 72);
        d[0] = nameLen;
        d[1] = NEPTUNE_ID;
        RtlCopyMemory(&d[2], nameCopy, nameLen);
        if (!SendCmd(dev, CMD_CTX_CREATE, ctxId, 96, RESP_OK, 24)) {
            status = STATUS_UNSUCCESSFUL;
            break;
        }
        dev->ctxId = ctxId;
        out->ctx_id = ctxId;
        info = sizeof(XPNPT_CTX_CREATE_OUT);
        status = STATUS_SUCCESS;
        break;
    }
    case IOCTL_XPNPT_CTX_DESTROY: {
        DestroySessionLocked(dev);
        status = STATUS_SUCCESS;
        break;
    }
    case IOCTL_XPNPT_BLOB_CREATE: {
        XPNPT_BLOB_CREATE_IN *in = (XPNPT_BLOB_CREATE_IN *)buf;
        XPNPT_BLOB_CREATE_OUT out;
        if (inLen < sizeof(XPNPT_BLOB_CREATE_IN) || outLen < sizeof(XPNPT_BLOB_CREATE_OUT)) {
            status = STATUS_BUFFER_TOO_SMALL;
            break;
        }
        RtlZeroMemory(&out, sizeof(out));
        status = IoctlBlobCreate(dev, in->size, &out);
        if (NT_SUCCESS(status)) {
            RtlCopyMemory(buf, &out, sizeof(out));
            info = sizeof(out);
        }
        break;
    }
    case IOCTL_XPNPT_BLOB_DESTROY: {
        XPNPT_BLOB_DESTROY_IN *in = (XPNPT_BLOB_DESTROY_IN *)buf;
        ULONG i;
        if (inLen < sizeof(XPNPT_BLOB_DESTROY_IN)) {
            status = STATUS_BUFFER_TOO_SMALL;
            break;
        }
        status = STATUS_NOT_FOUND;
        for (i = 0; i < XPNPT_MAX_BLOBS; ++i) {
            if (dev->blobs[i].used && dev->blobs[i].resId == in->res_id) {
                DestroyBlobEntry(dev, &dev->blobs[i]);
                status = STATUS_SUCCESS;
                break;
            }
        }
        break;
    }
    case IOCTL_XPNPT_SUBMIT_3D: {
        ULONG *d;
        if (!dev->ctxId) {
            status = STATUS_INVALID_DEVICE_STATE;
            break;
        }
        if (inLen < 4 || inLen > XPNPT_MAX_SUBMIT_BYTES || (inLen & 3)) {
            status = STATUS_INVALID_PARAMETER;
            break;
        }
        d = dev->queue->request.data;
        d[0] = inLen;
        d[1] = 0;
        RtlCopyMemory(d + 2, buf, inLen);
        if (!SendCmd(dev, CMD_SUBMIT_3D, dev->ctxId, 32 + inLen, RESP_OK, 24)) {
            status = STATUS_UNSUCCESSFUL;
            break;
        }
        status = STATUS_SUCCESS;
        break;
    }
    case IOCTL_XPNPT_SCANOUT_BLOB_CREATE: {
        XPNPT_SCANOUT_BLOB_CREATE_IN *in = (XPNPT_SCANOUT_BLOB_CREATE_IN *)buf;
        XPNPT_SCANOUT_BLOB_CREATE_OUT *out = (XPNPT_SCANOUT_BLOB_CREATE_OUT *)buf;
        ULONG i, slot = XPNPT_MAX_BLOBS, resId;
        ULONG *d;
        BLOB_ENTRY *b;
        if (inLen < sizeof(XPNPT_SCANOUT_BLOB_CREATE_IN) ||
            outLen < sizeof(XPNPT_SCANOUT_BLOB_CREATE_OUT)) {
            status = STATUS_BUFFER_TOO_SMALL;
            break;
        }
        if (!dev->ctxId) {
            status = STATUS_INVALID_DEVICE_STATE;
            break;
        }
        if (!in->size || !in->blob_id) {
            status = STATUS_INVALID_PARAMETER;
            break;
        }
        for (i = 0; i < XPNPT_MAX_BLOBS; ++i) {
            if (!dev->blobs[i].used) { slot = i; break; }
        }
        if (slot == XPNPT_MAX_BLOBS) {
            status = STATUS_INSUFFICIENT_RESOURCES;
            break;
        }
        resId = dev->nextResId++;
        if (!resId) resId = dev->nextResId++;
        d = dev->queue->request.data;
        RtlZeroMemory(d, 32);
        d[0] = resId;
        d[1] = 2; /* VIRTIO_GPU_BLOB_MEM_HOST3D */
        d[2] = 0; /* blob_flags: unmapped scanout blob */
        d[3] = 0;
        d[4] = (ULONG)(in->blob_id & 0xFFFFFFFFULL);
        d[5] = (ULONG)(in->blob_id >> 32);
        d[6] = in->size;
        d[7] = 0;
        if (!SendCmd(dev, CMD_RES_CREATEBLOB, dev->ctxId, 56, RESP_OK, 24)) {
            status = STATUS_UNSUCCESSFUL;
            break;
        }
        b = &dev->blobs[slot];
        RtlZeroMemory(b, sizeof(*b));
        b->used = TRUE;
        b->resId = resId;
        b->size = in->size;
        out->res_id = resId;
        info = sizeof(XPNPT_SCANOUT_BLOB_CREATE_OUT);
        status = STATUS_SUCCESS;
        break;
    }
    case IOCTL_XPNPT_SET_SCANOUT_BLOB: {
        XPNPT_SET_SCANOUT_BLOB_IN *in = (XPNPT_SET_SCANOUT_BLOB_IN *)buf;
        ULONG *d;
        if (inLen < sizeof(XPNPT_SET_SCANOUT_BLOB_IN)) {
            status = STATUS_BUFFER_TOO_SMALL;
            break;
        }
        if (!in->res_id || in->width < 16 || in->height < 16 ||
            in->stride < in->width * 4UL) {
            status = STATUS_INVALID_PARAMETER;
            break;
        }
        d = dev->queue->request.data;
        RtlZeroMemory(d, 72);
        d[0] = in->x;
        d[1] = in->y;
        d[2] = in->width;
        d[3] = in->height;
        d[4] = in->scanout_id;
        d[5] = in->res_id;
        d[6] = in->width;
        d[7] = in->height;
        d[8] = in->format;
        d[9] = 0;
        d[10] = in->stride;
        d[14] = in->offset;
        if (!SendCmd(dev, CMD_SET_SCANOUT_BLOB, 0, 96, RESP_OK, 24)) {
            status = STATUS_UNSUCCESSFUL;
            break;
        }
        dev->scanoutActive = TRUE;
        status = STATUS_SUCCESS;
        break;
    }
    case IOCTL_XPNPT_FLUSH_SCANOUT: {
        XPNPT_FLUSH_SCANOUT_IN *in = (XPNPT_FLUSH_SCANOUT_IN *)buf;
        ULONG *d;
        if (inLen < sizeof(XPNPT_FLUSH_SCANOUT_IN)) {
            status = STATUS_BUFFER_TOO_SMALL;
            break;
        }
        if (!in->res_id || !in->width || !in->height) {
            status = STATUS_INVALID_PARAMETER;
            break;
        }
        d = dev->queue->request.data;
        RtlZeroMemory(d, 24);
        d[0] = in->x;
        d[1] = in->y;
        d[2] = in->width;
        d[3] = in->height;
        d[4] = in->res_id;
        d[5] = 0;
        if (!SendCmd(dev, CMD_RES_FLUSH, 0, 48, RESP_OK, 24)) {
            status = STATUS_UNSUCCESSFUL;
            break;
        }
        status = STATUS_SUCCESS;
        break;
    }
    default:
        status = STATUS_INVALID_DEVICE_REQUEST;
        break;
    }

done:
    KeReleaseMutex(&dev->lock, FALSE);
    irp->IoStatus.Status = status;
    irp->IoStatus.Information = info;
    IoCompleteRequest(irp, IO_NO_INCREMENT);
    return status;
}

static NTSTATUS Power(PDEVICE_OBJECT device, PIRP irp)
{
    BOOLEAN *isCtrl = (BOOLEAN *)device->DeviceExtension;
    DEVICE *dev;
    if (*isCtrl) {
        PoStartNextPowerIrp(irp);
        irp->IoStatus.Status = STATUS_INVALID_DEVICE_REQUEST;
        irp->IoStatus.Information = 0;
        IoCompleteRequest(irp, IO_NO_INCREMENT);
        return STATUS_INVALID_DEVICE_REQUEST;
    }
    dev = device->DeviceExtension;
    PoStartNextPowerIrp(irp);
    IoSkipCurrentIrpStackLocation(irp);
    return PoCallDriver(dev->lower, irp);
}

static NTSTATUS Pnp(PDEVICE_OBJECT device, PIRP irp)
{
    BOOLEAN *isCtrl = (BOOLEAN *)device->DeviceExtension;
    DEVICE *dev;
    PIO_STACK_LOCATION stack = IoGetCurrentIrpStackLocation(irp);
    NTSTATUS status;

    if (*isCtrl) {
        irp->IoStatus.Status = STATUS_INVALID_DEVICE_REQUEST;
        irp->IoStatus.Information = 0;
        IoCompleteRequest(irp, IO_NO_INCREMENT);
        return STATUS_INVALID_DEVICE_REQUEST;
    }
    dev = device->DeviceExtension;

    switch (stack->MinorFunction) {
    case IRP_MN_START_DEVICE:
        IoCopyCurrentIrpStackLocationToNext(irp);
        status = WaitLower(dev, irp);
        if (NT_SUCCESS(status)) {
            /* Never block vagvbe.sys 2D display startup if Neptune transport init fails. */
            (VOID)StartHardware(dev, stack);
        }
        irp->IoStatus.Status = status;
        irp->IoStatus.Information = 0;
        IoCompleteRequest(irp, IO_NO_INCREMENT);
        return status;
    case IRP_MN_QUERY_STOP_DEVICE:
    case IRP_MN_CANCEL_STOP_DEVICE:
    case IRP_MN_QUERY_REMOVE_DEVICE:
    case IRP_MN_CANCEL_REMOVE_DEVICE:
        irp->IoStatus.Status = STATUS_SUCCESS;
        return Forward(device, irp);
    case IRP_MN_STOP_DEVICE:
        KeWaitForSingleObject(&dev->lock, Executive, KernelMode, FALSE, NULL);
        TeardownHardwareLocked(dev);
        KeReleaseMutex(&dev->lock, FALSE);
        irp->IoStatus.Status = STATUS_SUCCESS;
        return Forward(device, irp);
    case IRP_MN_SURPRISE_REMOVAL:
        KeWaitForSingleObject(&dev->lock, Executive, KernelMode, FALSE, NULL);
        TeardownHardwareLocked(dev);
        KeReleaseMutex(&dev->lock, FALSE);
        irp->IoStatus.Status = STATUS_SUCCESS;
        return Forward(device, irp);
    case IRP_MN_REMOVE_DEVICE:
        KeWaitForSingleObject(&dev->lock, Executive, KernelMode, FALSE, NULL);
        TeardownHardwareLocked(dev);
        KeReleaseMutex(&dev->lock, FALSE);
        irp->IoStatus.Status = STATUS_SUCCESS;
        status = Forward(device, irp);
        IoDetachDevice(dev->lower);
        IoDeleteDevice(device);
        return status;
    default:
        return Forward(device, irp);
    }
}

static NTSTATUS AddDevice(PDRIVER_OBJECT driver, PDEVICE_OBJECT pdo)
{
    PDEVICE_OBJECT device;
    DEVICE *dev;
    NTSTATUS status;

    /* Unnamed WDM lower filter DO sitting between pci.sys PDO and vagvbe.sys FDO. */
    status = IoCreateDevice(driver, sizeof(DEVICE), NULL,
        FILE_DEVICE_UNKNOWN, FILE_DEVICE_SECURE_OPEN, FALSE, &device);
    if (!NT_SUCCESS(status)) return status;

    dev = device->DeviceExtension;
    RtlZeroMemory(dev, sizeof(*dev));
    KeInitializeMutex(&dev->lock, 0);
    dev->isControl = FALSE;
    dev->self = device;
    dev->pdo = pdo;
    dev->driverObject = driver;
    dev->lower = IoAttachDeviceToDeviceStack(device, pdo);
    if (!dev->lower) {
        IoDeleteDevice(device);
        return STATUS_NO_SUCH_DEVICE;
    }
    device->Flags |= (dev->lower->Flags & (DO_BUFFERED_IO | DO_DIRECT_IO | DO_POWER_PAGABLE));
    device->Flags &= ~DO_DEVICE_INITIALIZING;
    return STATUS_SUCCESS;
}

static VOID Unload(PDRIVER_OBJECT driver)
{
    UNREFERENCED_PARAMETER(driver);
}

NTSTATUS DriverEntry(PDRIVER_OBJECT driver, PUNICODE_STRING path)
{
    ULONG i;
    UNREFERENCED_PARAMETER(path);
    for (i = 0; i <= IRP_MJ_MAXIMUM_FUNCTION; ++i)
        driver->MajorFunction[i] = DispatchPassThrough;
    driver->MajorFunction[IRP_MJ_CREATE] = HandleCreate;
    driver->MajorFunction[IRP_MJ_CLEANUP] = HandleCleanup;
    driver->MajorFunction[IRP_MJ_CLOSE] = HandleClose;
    driver->MajorFunction[IRP_MJ_DEVICE_CONTROL] = HandleDeviceControl;
    driver->MajorFunction[IRP_MJ_PNP] = Pnp;
    driver->MajorFunction[IRP_MJ_POWER] = Power;
    driver->DriverExtension->AddDevice = AddDevice;
    driver->DriverUnload = Unload;
    return STATUS_SUCCESS;
}
