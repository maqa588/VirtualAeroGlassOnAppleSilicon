// SPDX-License-Identifier: MIT
// XP x86 lab only. Restrict installation to the non-VGA VirtIO GPU.
#include <windows.h>
#include <setupapi.h>
#include <newdev.h>
#include <stdio.h>
#include <string.h>
#include "xpnpt_ioctl.h"

#define TARGET_VGA_CC "PCI\\VEN_1AF4&DEV_1050&CC_0300"
#define TARGET_NONVGA "PCI\\VEN_1AF4&DEV_1050&CC_0380"
#define TARGET_VGA    "PCI\\VEN_1AF4&DEV_1050"

static const char *FindMatchingId(HDEVINFO list, SP_DEVINFO_DATA *device, DWORD prop)
{
    char ids[2048] = {0};
    char *id;
    DWORD type;
    if (!SetupDiGetDeviceRegistryPropertyA(list, device, prop,
        &type, (BYTE *)ids, sizeof(ids)-2, NULL) || type != REG_MULTI_SZ)
        return NULL;
    for (id = ids; *id; id += strlen(id) + 1)
        if (!_stricmp(id, TARGET_VGA_CC)) return TARGET_VGA_CC;
    for (id = ids; *id; id += strlen(id) + 1)
        if (!_stricmp(id, TARGET_NONVGA)) return TARGET_NONVGA;
    for (id = ids; *id; id += strlen(id) + 1)
        if (!_stricmp(id, TARGET_VGA)) return TARGET_VGA;
    return NULL;
}

static const char *MatchTarget(HDEVINFO list, SP_DEVINFO_DATA *device)
{
    const char *match = FindMatchingId(list, device, SPDRP_HARDWAREID);
    if (match) return match;
    return FindMatchingId(list, device, SPDRP_COMPATIBLEIDS);
}

static int Inspect(HDEVINFO list, SP_DEVINFO_DATA *device, BOOL remove)
{
    DWORD data[5], size = sizeof(data), type;
    HKEY key;
    LONG rc;
    char service[128] = {0};
    char filters[512] = {0};
    BOOL hasFilter = FALSE;
    char *f;
    SetupDiGetDeviceRegistryPropertyA(list, device, SPDRP_SERVICE, NULL,
        (BYTE *)service, sizeof(service)-1, NULL);
    if (SetupDiGetDeviceRegistryPropertyA(list, device, SPDRP_LOWERFILTERS, &type,
        (BYTE *)filters, sizeof(filters)-2, NULL) && type == REG_MULTI_SZ) {
        for (f = filters; *f; f += strlen(f) + 1)
            if (!_stricmp(f, "xpnpt")) { hasFilter = TRUE; break; }
    }
    printf("VirtIO GPU service: %s (lowerFilter xpnpt: %s)\n",
           service, hasFilter ? "yes" : "no");
    if (_stricmp(service, "xpnpt") && !hasFilter) return 2;
    if (remove) {
        if (SetupDiCallClassInstaller(DIF_REMOVE, list, device)) return 0;
        printf("Remove failed %lu\n", GetLastError());
        return 3;
    }
    key = SetupDiOpenDevRegKey(list, device, DICS_FLAG_GLOBAL, 0, DIREG_DEV, KEY_READ);
    if (key == INVALID_HANDLE_VALUE) return 4;
    rc = RegQueryValueExA(key, "XpNptResult", NULL, &type, (BYTE *)data, &size);
    RegCloseKey(key);
    if (rc || type != REG_BINARY || size != sizeof(data)) {
        printf("Probe result unavailable (%ld)\n", rc);
        return 5;
    }
    printf("stage=%lu capsets=%lu wire=%lu caps=0x%08lx reply=0x%04lx\n",
           data[0], data[1], data[2], data[3], data[4]);
    return (data[0] == 20 || data[0] == 19) ? 0 : 6;
}

int main(int argc, char **argv)
{
    HDEVINFO list;
    SP_DEVINFO_DATA device;
    DWORD i;
    int rc = 1;
    BOOL reboot = FALSE;
    if (argc == 2 && !strcmp(argv[1], "abi")) {
        HANDLE h = CreateFileA(XPNPT_WIN32_PATH_A, GENERIC_READ | GENERIC_WRITE,
                               0, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
        XPNPT_INFO info;
        DWORD bytes = 0;
        if (h == INVALID_HANDLE_VALUE) {
            printf("Live xpnpt.sys unavailable (err=%lu)\n", GetLastError());
            return 1;
        }
        memset(&info, 0, sizeof(info));
        if (!DeviceIoControl(h, IOCTL_XPNPT_GET_INFO, NULL, 0,
                             &info, sizeof(info), &bytes, NULL)) {
            printf("IOCTL_XPNPT_GET_INFO failed (err=%lu)\n", GetLastError());
            CloseHandle(h);
            return 1;
        }
        CloseHandle(h);
        printf("Live xpnpt.sys ABI: %lu (required: %lu)\n",
               info.abi_version, (ULONG)XPNPT_ABI_VERSION);
        return (info.abi_version >= XPNPT_ABI_VERSION) ? 0 : 1;
    }
    if (argc == 2 && !strcmp(argv[1], "install")) {
        const char *hwid = NULL;
        HDEVINFO scan = SetupDiGetClassDevsA(NULL, "PCI", NULL, DIGCF_PRESENT | DIGCF_ALLCLASSES);
        if (scan != INVALID_HANDLE_VALUE) {
            device.cbSize = sizeof(device);
            for (i = 0; SetupDiEnumDeviceInfo(scan, i, &device); ++i) {
                hwid = MatchTarget(scan, &device);
                if (hwid) break;
            }
            SetupDiDestroyDeviceInfoList(scan);
        }
        if (!hwid) hwid = TARGET_NONVGA;
        if (!UpdateDriverForPlugAndPlayDevicesA(NULL, hwid, "C:\\xpnpt\\xpnpt.inf",
            INSTALLFLAG_FORCE, &reboot)) {
            printf("Update failed for %s: 0x%08lx\n", hwid, GetLastError());
            return 7;
        }
        printf("Installed on %s. Reboot required: %d\n", hwid, reboot);
    }
    list = SetupDiGetClassDevsA(NULL, "PCI", NULL, DIGCF_PRESENT | DIGCF_ALLCLASSES);
    if (list == INVALID_HANDLE_VALUE) return 8;
    device.cbSize = sizeof(device);
    for (i = 0; SetupDiEnumDeviceInfo(list, i, &device); ++i) {
        if (!MatchTarget(list, &device)) continue;
        rc = Inspect(list, &device, argc == 2 && !strcmp(argv[1], "remove"));
        break;
    }
    if (rc == 1) puts("No matching VirtIO GPU (1af4:1050)");
    SetupDiDestroyDeviceInfoList(list);
    return rc;
}
