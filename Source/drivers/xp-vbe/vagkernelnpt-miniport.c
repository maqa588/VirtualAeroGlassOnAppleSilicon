/* SPDX-License-Identifier: MIT
 * Miniport forwarding helper: vagvbe.sys -> \Device\VagXpNeptune (xpnpt.sys).
 */
#include <ntifs.h>
#include "vagkernelnpt.h"

LONG VagForwardNeptune(PVOID inBuf, ULONG inLen, PVOID outBuf, ULONG outLen, PULONG outInfo)
{
    OBJECT_ATTRIBUTES attributes;
    UNICODE_STRING name;
    IO_STATUS_BLOCK io;
    HANDLE handle;
    NTSTATUS status;

    if (outInfo) *outInfo = 0;
    if (!inBuf || inLen < sizeof(ULONG)) return 87; /* ERROR_INVALID_PARAMETER */
    if (KeGetCurrentIrql() != PASSIVE_LEVEL) return 1;

    RtlInitUnicodeString(&name, VAG_NPT_DEVICE);
    InitializeObjectAttributes(&attributes, &name, OBJ_KERNEL_HANDLE | OBJ_CASE_INSENSITIVE,
                               NULL, NULL);
    status = ZwCreateFile(&handle, FILE_READ_DATA | FILE_WRITE_DATA | SYNCHRONIZE,
                          &attributes, &io, NULL, 0,
                          FILE_SHARE_READ | FILE_SHARE_WRITE, FILE_OPEN,
                          FILE_SYNCHRONOUS_IO_NONALERT, NULL, 0);
    if (!NT_SUCCESS(status)) return 2; /* ERROR_FILE_NOT_FOUND */

    RtlZeroMemory(&io, sizeof(io));
    status = ZwDeviceIoControlFile(handle, NULL, NULL, NULL, &io,
                                   VAG_NPT_KERNEL_IOCTL,
                                   inBuf, inLen, outBuf, outLen);
    ZwClose(handle);
    if (outInfo && NT_SUCCESS(status)) *outInfo = (ULONG)io.Information;
    return NT_SUCCESS(status) ? 0 : 1;
}
