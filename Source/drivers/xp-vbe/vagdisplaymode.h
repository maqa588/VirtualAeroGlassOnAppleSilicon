/* SPDX-License-Identifier: MIT — XP display custom-mode registration ABI. */
#ifndef VAG_DISPLAY_MODE_H
#define VAG_DISPLAY_MODE_H
#define VAG_ESCAPE_CUSTOM_MODE 0x56414711UL
#define VAG_ESCAPE_CUSTOM_MODE_REFRESH 0x56414712UL
typedef struct _VAG_DISPLAY_MODE_REQUEST {
    ULONG Width, Height, BitsPerPel;
} VAG_DISPLAY_MODE_REQUEST;
typedef struct _VAG_DISPLAY_MODE_REQUEST_EX {
    ULONG Width, Height, BitsPerPel, RefreshHz;
} VAG_DISPLAY_MODE_REQUEST_EX;
#endif
