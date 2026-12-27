// SPDX-License-Identifier: MIT
// One-shot XP x86 PnP experiment. No user-accessible device or DMA API.
#include <ntddk.h>

#define GPU_FEATURES 0x19UL /* VIRGL | RESOURCE_BLOB | CONTEXT_INIT */
#define NEPTUNE_ID 7
#define WIRE_VERSION 2
#define QUEUE_SIZE 8
#define GET_CAPSET_INFO 0x108
#define GET_CAPSET 0x109
#define CTX_CREATE 0x200
#define CTX_DESTROY 0x201
#define RESP_OK 0x1100
#define RESP_INFO 0x1102
#define RESP_CAPSET 0x1103

typedef struct {
    PDEVICE_OBJECT lower, pdo;
} DEVICE;

typedef struct {
    ULONGLONG address;
    ULONG length;
    USHORT flags, next;
} DESCRIPTOR;

typedef struct {
    ULONG type, flags;
    ULONGLONG fence;
    ULONG context, padding;
    ULONG data[64];
} PACKET;

typedef struct {
    DESCRIPTOR desc[QUEUE_SIZE];
    USHORT flags, avail, ring[QUEUE_SIZE];
    volatile USHORT usedFlags, used;
    volatile struct { ULONG id, bytes; } result[QUEUE_SIZE];
    PACKET request, reply;
} QUEUE;

C_ASSERT(FIELD_OFFSET(PACKET, data) == 24);
C_ASSERT(sizeof(DESCRIPTOR) == 16);
C_ASSERT(FIELD_OFFSET(QUEUE, usedFlags) % 4 == 0);

typedef struct {
    PUCHAR common, config, notify;
    ULONG multiplier, notifyLength;
    QUEUE *queue;
    PHYSICAL_ADDRESS dma, hostmem;
    ULONG stage, count, wire, caps, lastReply;
} PROBE;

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

static BOOLEAN Reset(PUCHAR common)
{
    ULONG i;
    WRITE_REGISTER_UCHAR(common + 20, 0);
    for (i = 0; i < 1000; ++i) {
        if (READ_REGISTER_UCHAR(common + 20) == 0) return TRUE;
        DelayOneMs();
    }
    return FALSE;
}

static BOOLEAN Configure(PROBE *p)
{
    PUCHAR c = p->common;
    ULONG high, low, index;
    if (!Reset(c)) return FALSE;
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

    p->stage = 4;
    WRITE16(c, 22, 0);
    if (READ16(c, 24) < QUEUE_SIZE || READ16(c, 28)) return FALSE;
    index = READ16(c, 30);
    if ((ULONGLONG)index * p->multiplier > p->notifyLength - 2) return FALSE;
    p->notify += index * p->multiplier;
    p->queue->flags = 1; /* poll, suppress completion interrupts */
    WRITE16(c, 24, QUEUE_SIZE);
    WRITE32(c, 32, p->dma.LowPart);
    WRITE32(c, 36, 0);
    WRITE32(c, 40, p->dma.LowPart + FIELD_OFFSET(QUEUE, flags));
    WRITE32(c, 44, 0);
    WRITE32(c, 48, p->dma.LowPart + FIELD_OFFSET(QUEUE, usedFlags));
    WRITE32(c, 52, 0);
    WRITE16(c, 28, 1);
    WRITE_REGISTER_UCHAR(c + 20, 15);
    return TRUE;
}

// A single outstanding descriptor chain. Never recycle it after a timeout.
static BOOLEAN Send(PROBE *p, ULONG type, ULONG size, ULONG expected, ULONG minimum)
{
    QUEUE *q = p->queue;
    USHORT slot = q->avail % QUEUE_SIZE;
    ULONG i;
    q->request.type = type;
    RtlZeroMemory(&q->reply, sizeof(PACKET));
    q->desc[0].address = p->dma.QuadPart + FIELD_OFFSET(QUEUE, request);
    q->desc[0].length = size;
    q->desc[0].flags = 1;
    q->desc[0].next = 1;
    q->desc[1].address = p->dma.QuadPart + FIELD_OFFSET(QUEUE, reply);
    q->desc[1].length = sizeof(PACKET);
    q->desc[1].flags = 2;
    q->ring[slot] = 0;
    KeMemoryBarrier();
    ++q->avail;
    KeMemoryBarrier();
    WRITE16(p->notify, 0, 0);
    for (i = 0; i < 300; ++i) {
        if (q->used == q->avail) {
            KeMemoryBarrier();
            p->lastReply = q->reply.type;
            return q->result[slot].id == 0 && q->result[slot].bytes >= minimum &&
                   q->result[slot].bytes <= sizeof(PACKET) && q->reply.type == expected;
        }
        DelayOneMs();
    }
    return FALSE;
}

// Neptune v2 group 0, subgroup 1. All fields on this wire are little-endian.
// The first two DWORDs belong to virtio_gpu_cmd_submit, not Neptune.
static ULONG *RingCommand(PROBE *p, ULONG method, ULONG bytes)
{
    ULONG *d = p->queue->request.data;
    RtlZeroMemory(d, sizeof(p->queue->request.data));
    d[0] = bytes;
    d[2] = 0x10000 | method;
    d[6] = bytes;
    d[8] = 1; /* ring id, low half */
    return d + 10;
}

static BOOLEAN WriteExtra(PROBE *p, PUCHAR page, ULONG value)
{
    ULONG i;
    ULONG *body = RingCommand(p, 3, 40);
    body[1] = value;
    if (!Send(p, 0x207, 72, RESP_OK, 24)) return FALSE;
    for (i = 0; i < 300; ++i) {
        if (READ32(page, 192) == value) return TRUE;
        DelayOneMs();
    }
    return FALSE;
}

// Only the host writes the extra word. The guest reads it via BAR4.
// Any failure returns directly to the device reset, without queue reuse.
static BOOLEAN TestBlob(PROBE *p)
{
    ULONG *d = p->queue->request.data;
    ULONG *body;
    PUCHAR page;
    BOOLEAN ok;
    p->stage = 11;
    if (!p->hostmem.QuadPart) return FALSE;
    RtlZeroMemory(d, sizeof(p->queue->request.data));
    d[0] = 1; /* resource */
    d[1] = 2; /* HOST3D */
    d[2] = 1; /* MAPPABLE, zero blob id requests shared memory */
    d[6] = 65536;
    if (!Send(p, 0x10c, 56, RESP_OK, 24)) return FALSE;
    p->stage = 12;
    d[1] = 0;
    d[2] = 0;
    if (!Send(p, 0x208, 40, 0x1106, 32)) return FALSE;
    p->stage = 13;
    page = MmMapIoSpace(p->hostmem, PAGE_SIZE, MmNonCached);
    if (!page) return FALSE;
    body = RingCommand(p, 0, 88);
    body[0] = 1;    /* resource */
    body[1] = 0;    /* head */
    body[2] = 64;   /* tail */
    body[3] = 128;  /* status */
    body[4] = 256;  /* buffer */
    body[5] = 2048;
    body[6] = 192;  /* extra */
    body[7] = 4;
    body[8] = 1000000; /* idle timeout, ns */
    ok = Send(p, 0x207, 120, RESP_OK, 24);
    if (ok) {
        p->stage = 14;
        ok = WriteExtra(p, page, 0x58504e31);
    }
    if (ok) {
        p->stage = 15;
        ok = WriteExtra(p, page, 0x58504e32);
    }
    MmUnmapIoSpace(page, PAGE_SIZE);
    if (!ok) return FALSE;
    p->stage = 16;
    RingCommand(p, 1, 32);
    if (!Send(p, 0x207, 64, RESP_OK, 24)) return FALSE;
    p->stage = 17;
    d[0] = 1;
    d[1] = 0;
    if (!Send(p, 0x209, 32, RESP_OK, 24)) return FALSE;
    p->stage = 18;
    return Send(p, 0x102, 32, RESP_OK, 24);
}

static VOID Handshake(PROBE *p)
{
    QUEUE *q = p->queue;
    ULONG i;
    p->stage = 3;
    if (!Configure(p)) return;
    p->stage = 5;
    p->count = READ32(p->config, 12);
    if (p->count > 32) return;
    for (i = 0; i < p->count; ++i) {
        q->request.data[0] = i;
        if (!Send(p, GET_CAPSET_INFO, 32, RESP_INFO, 40)) return;
        if (q->reply.data[0] == NEPTUNE_ID) break;
    }
    if (i == p->count || q->reply.data[2] > sizeof(q->reply.data)) return;
    p->stage = 6;
    q->request.data[0] = NEPTUNE_ID;
    if (!Send(p, GET_CAPSET, 32, RESP_CAPSET, 32)) return;
    p->wire = q->reply.data[0];
    p->caps = q->reply.data[1];
    if (p->wire != WIRE_VERSION) return;
    p->stage = 7;
    q->request.context = 1;
    q->request.data[0] = 5;
    q->request.data[1] = NEPTUNE_ID;
    RtlCopyMemory(&q->request.data[2], "xpnpt", 5);
    if (!Send(p, CTX_CREATE, 96, RESP_OK, 24)) return;
    if (!TestBlob(p)) return;
    p->stage = 8;
    if (Send(p, CTX_DESTROY, 24, RESP_OK, 24)) p->stage = 19;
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

// The VAG non-VGA device uses BAR2 for all modern capabilities.
// Map only its assigned register range, never the framebuffer or hostmem.
static PUCHAR MapRegisters(PROBE *p, PUCHAR pci, PCM_RESOURCE_LIST raw,
                          PCM_RESOURCE_LIST translated)
{
    ULONG i, pos, steps, length = 0, bar, offset, span;
    PUCHAR base = NULL;
    PCM_PARTIAL_RESOURCE_LIST a, b;
    if (!raw || !translated || raw->Count != 1 || translated->Count != 1) return NULL;
    if (*(PULONG)pci != 0x10501af4 || pci[11] != 3 || pci[10] != 0x80) return NULL;
    bar = *(PULONG)(pci + 0x18) & ~15UL;
    a = &raw->List[0].PartialResourceList;
    b = &translated->List[0].PartialResourceList;
    if (a->Count != b->Count) return NULL;
    /* Only accept the dedicated test configuration, BAR4 below 4 GiB. */
    for (i = 0; i < a->Count; ++i) {
        PCM_PARTIAL_RESOURCE_DESCRIPTOR r = a->PartialDescriptors + i;
        PCM_PARTIAL_RESOURCE_DESCRIPTOR t = b->PartialDescriptors + i;
        if (r->Type == CmResourceTypeMemory && t->Type == CmResourceTypeMemory &&
            !*(PULONG)(pci + 0x24) &&
            r->u.Memory.Start.QuadPart == (*(PULONG)(pci + 0x20) & ~15UL) &&
            r->u.Memory.Length == 0x4000000 && t->u.Memory.Length == 0x4000000)
            p->hostmem = t->u.Memory.Start;
    }
    for (i = 0; i < a->Count; ++i) {
        PCM_PARTIAL_RESOURCE_DESCRIPTOR r = a->PartialDescriptors + i;
        PCM_PARTIAL_RESOURCE_DESCRIPTOR t = b->PartialDescriptors + i;
        if (r->Type == CmResourceTypeMemory && t->Type == CmResourceTypeMemory &&
            r->u.Memory.Start.QuadPart == bar && t->u.Memory.Length == 16384) {
            length = t->u.Memory.Length;
            base = MmMapIoSpace(t->u.Memory.Start, length, MmNonCached);
            break;
        }
    }
    if (!base) return NULL;
    pos = pci[0x34];
    for (steps = 0; steps < 48 && pos >= 64 && pos <= 240 && !(pos & 3);
         ++steps, pos = pci[pos + 1]) {
        if (pci[pos] != 9 || pci[pos+2] < 16 || pci[pos+4] != 2) continue;
        offset = *(PULONG)(pci + pos + 8);
        span = *(PULONG)(pci + pos + 12);
        if (offset >= length || span > length - offset || (offset & 3)) continue;
        switch (pci[pos+3]) {
        case 1:
            if (span >= 56) p->common = base + offset;
            break;
        case 2:
            if (span >= 2 && pos <= 236 && pci[pos+2] >= 20) {
                p->notify = base + offset;
                p->notifyLength = span;
                p->multiplier = *(PULONG)(pci + pos + 16);
            }
            break;
        case 4:
            if (span >= 16) p->config = base + offset;
            break;
        }
    }
    return base;
}

static VOID Report(DEVICE *dev, PROBE *p)
{
    HANDLE key;
    UNICODE_STRING name;
    ULONG values[5];
    values[0] = p->stage;
    values[1] = p->count;
    values[2] = p->wire;
    values[3] = p->caps;
    values[4] = p->lastReply;
    if (NT_SUCCESS(IoOpenDeviceRegistryKey(dev->pdo, PLUGPLAY_REGKEY_DEVICE,
                                           KEY_SET_VALUE, &key))) {
        RtlInitUnicodeString(&name, L"XpNptResult");
        ZwSetValueKey(key, &name, 0, REG_BINARY, values, sizeof(values));
        ZwClose(key);
    }
}

static VOID ProbeDevice(DEVICE *dev, PIO_STACK_LOCATION stack)
{
    PROBE p;
    UCHAR pci[256];
    PUCHAR base;
    DEVICE_DESCRIPTION desc;
    PDMA_ADAPTER adapter;
    ULONG registers;
    RtlZeroMemory(&p, sizeof(p));
    p.stage = 1;
    if (!ReadPci(dev, pci)) goto done;
    p.stage = 2;
    base = MapRegisters(&p, pci, stack->Parameters.StartDevice.AllocatedResources,
                        stack->Parameters.StartDevice.AllocatedResourcesTranslated);
    if (!base) goto done;
    if (p.common && p.config && p.notify && (pci[4] & 6) == 6) {
        RtlZeroMemory(&desc, sizeof(desc));
        desc.Version = DEVICE_DESCRIPTION_VERSION;
        desc.Master = TRUE;
        desc.Dma32BitAddresses = TRUE;
        desc.InterfaceType = PCIBus;
        desc.MaximumLength = PAGE_SIZE;
        adapter = IoGetDmaAdapter(dev->pdo, &desc, &registers);
        if (adapter) {
            p.queue = adapter->DmaOperations->AllocateCommonBuffer(
                adapter, PAGE_SIZE, &p.dma, FALSE);
            if (p.queue) {
                RtlZeroMemory(p.queue, PAGE_SIZE);
                if (!p.dma.HighPart && p.dma.LowPart <= MAXULONG - sizeof(QUEUE))
                    Handshake(&p);
                if (Reset(p.common)) {
                    adapter->DmaOperations->FreeCommonBuffer(
                        adapter, PAGE_SIZE, p.dma, p.queue, FALSE);
                } else {
                    // Keep the DMA page pinned if the device failed to stop.
                    p.stage = 10;
                }
            }
            adapter->DmaOperations->PutDmaAdapter(adapter);
        }
    }
    MmUnmapIoSpace(base, 16384);
done:
    Report(dev, &p);
}

static NTSTATUS Forward(PDEVICE_OBJECT device, PIRP irp)
{
    DEVICE *dev = device->DeviceExtension;
    IoSkipCurrentIrpStackLocation(irp);
    return IoCallDriver(dev->lower, irp);
}

static NTSTATUS Power(PDEVICE_OBJECT device, PIRP irp)
{
    DEVICE *dev = device->DeviceExtension;
    PoStartNextPowerIrp(irp);
    IoSkipCurrentIrpStackLocation(irp);
    return PoCallDriver(dev->lower, irp);
}

static NTSTATUS Pnp(PDEVICE_OBJECT device, PIRP irp)
{
    DEVICE *dev = device->DeviceExtension;
    PIO_STACK_LOCATION stack = IoGetCurrentIrpStackLocation(irp);
    NTSTATUS status;
    switch (stack->MinorFunction) {
    case IRP_MN_START_DEVICE:
        IoCopyCurrentIrpStackLocationToNext(irp);
        status = WaitLower(dev, irp);
        if (NT_SUCCESS(status)) ProbeDevice(dev, stack);
        IoCompleteRequest(irp, IO_NO_INCREMENT);
        return status;
    case IRP_MN_REMOVE_DEVICE:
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
    NTSTATUS status = IoCreateDevice(driver, sizeof(DEVICE), NULL,
        FILE_DEVICE_UNKNOWN, FILE_DEVICE_SECURE_OPEN, FALSE, &device);
    if (!NT_SUCCESS(status)) return status;
    dev = device->DeviceExtension;
    dev->pdo = pdo;
    dev->lower = IoAttachDeviceToDeviceStack(device, pdo);
    if (!dev->lower) {
        IoDeleteDevice(device);
        return STATUS_NO_SUCH_DEVICE;
    }
    device->Flags |= DO_POWER_PAGABLE;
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
        driver->MajorFunction[i] = Forward;
    driver->MajorFunction[IRP_MJ_PNP] = Pnp;
    driver->MajorFunction[IRP_MJ_POWER] = Power;
    driver->DriverExtension->AddDevice = AddDevice;
    driver->DriverUnload = Unload;
    return STATUS_SUCCESS;
}
