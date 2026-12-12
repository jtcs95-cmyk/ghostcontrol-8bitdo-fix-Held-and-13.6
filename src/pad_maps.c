/* SPDX-License-Identifier: GPL-3.0-or-later
 * Per-VID:PID button-numbering table for HID pads that do not use the 1..11 Xbox order.
 */
#include "pad_maps.h"
#include "input.h"
#include "hid_pad.h"

/* Common Android / D-input HID layout: skips usages 3 and 6; usages 9 and 10
 * are digital trigger bits (analog triggers come from their own axes). */
#define PAD_LAYOUT_ANDROID_HID { \
    HID_MAP_NONE,   /* 0  no such usage */ \
    GI_A,           /* 1  */ \
    GI_B,           /* 2  */ \
    HID_MAP_NONE,   /* 3  unused */ \
    GI_X,           /* 4  */ \
    GI_Y,           /* 5  */ \
    HID_MAP_NONE,   /* 6  unused */ \
    GI_LB,          /* 7  */ \
    GI_RB,          /* 8  */ \
    HID_MAP_NONE,   /* 9  LT digital (owned by analog LT axis) */ \
    HID_MAP_NONE,   /* 10 RT digital (owned by analog RT axis) */ \
    GI_VIEW,        /* 11 */ \
    GI_MENU,        /* 12 */ \
    GI_XBOX,        /* 13 */ \
    GI_LS,          /* 14 */ \
    GI_RS           /* 15 */ \
}

static const struct pad_map g_maps[] = {
    { 0x045e, 0x0b4e, "Xbox Nano",                PAD_LAYOUT_ANDROID_HID }, /* xpadneo PR #640 */
    { 0x045e, 0x0b4f, "Xbox Nano (Bluetooth)",    PAD_LAYOUT_ANDROID_HID },
    { 0x2dc8, 0x3105, "8BitDo adapter (D-input)", PAD_LAYOUT_ANDROID_HID },
    { 0x3537, 0x1082, "GameSir G7 SE",            PAD_LAYOUT_ANDROID_HID },
};

const struct pad_map *pad_map_find(uint16_t vid, uint16_t pid) {
    for (unsigned i = 0; i < sizeof g_maps / sizeof g_maps[0]; i++)
        if (g_maps[i].vid == vid && g_maps[i].pid == pid) return &g_maps[i];
    return 0;
}
