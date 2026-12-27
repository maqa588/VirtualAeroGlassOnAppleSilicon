// SPDX-License-Identifier: MIT
// XP x86 lab only. Restrict installation to the non-VGA VirtIO GPU.
#include <windows.h>
#include <setupapi.h>
#include <newdev.h>
#include <stdio.h>
#include <string.h>

#define TARGET "PCI\\VEN_1AF4&DEV_1050&CC_0380"

static BOOL IsTarget(HDEVINFO list, SP_DEVINFO_DATA *device)
{
    char ids[2048] = {0};
    char *id;
    DWORD type;
    if (!SetupDiGetDeviceRegistryPropertyA(list, device, SPDRP_HARDWAREID,
        &type, (BYTE *)ids, sizeof(ids)-2, NULL) || type != REG_MULTI_SZ)
        return FALSE;
    for (id = ids; *id; id += strlen(id) + 1)
        if (!_stricmp(id, TARGET)) return TRUE;
    return FALSE;
}

static int Inspect(HDEVINFO list, SP_DEVINFO_DATA *device, BOOL remove)
{
    DWORD data[5], size = sizeof(data), type;
    HKEY key;
    LONG rc;
    char service[128] = {0};
    SetupDiGetDeviceRegistryPropertyA(list, device, SPDRP_SERVICE, NULL,
        (BYTE *)service, sizeof(service)-1, NULL);
    printf("Non-VGA VirtIO GPU service: %s\n", service);
    if (_stricmp(service, "xpnpt")) return 2;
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
    if (argc == 2 && !strcmp(argv[1], "install")) {
        if (!UpdateDriverForPlugAndPlayDevicesA(NULL, TARGET, "C:\\xpnpt\\xpnpt.inf",
            INSTALLFLAG_FORCE, &reboot)) {
            printf("Update failed 0x%08lx\n", GetLastError());
            return 7;
        }
        printf("Installed. Reboot required: %d\n", reboot);
    }
    list = SetupDiGetClassDevsA(NULL, "PCI", NULL, DIGCF_PRESENT | DIGCF_ALLCLASSES);
    if (list == INVALID_HANDLE_VALUE) return 8;
    device.cbSize = sizeof(device);
    for (i = 0; SetupDiEnumDeviceInfo(list, i, &device); ++i) {
        if (!IsTarget(list, &device)) continue;
        rc = Inspect(list, &device, argc == 2 && !strcmp(argv[1], "remove"));
        break;
    }
    if (rc == 1) puts("No matching non-VGA VirtIO GPU");
    SetupDiDestroyDeviceInfoList(list);
    return rc;
}
