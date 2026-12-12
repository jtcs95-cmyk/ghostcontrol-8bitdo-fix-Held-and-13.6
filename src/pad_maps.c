/* SPDX-License-Identifier: GPL-3.0-or-later
 * Per-VID:PID button-numbering table for HID pads that do not use the 1..11 Xbox order.
 */
#include "pad_maps.h"
#include "input.h"
#include "hid_pad.h"

static const struct pad_map g_maps[] = {
    /* Xbox Nano, wired (xpadneo PR #640): skips usages 3, 6, 9, 10. */
    {
        0x045e, 0x0b4e, "Xbox Nano",
        {
            HID_MAP_NONE,   /* 0  no such usage */
            GI_A,           /* 1  */
            GI_B,           /* 2  */
            HID_MAP_NONE,   /* 3  unused */
            GI_X,           /* 4  */
            GI_Y,           /* 5  */
            HID_MAP_NONE,   /* 6  unused */
            GI_LB,          /* 7  */
            GI_RB,          /* 8  */
            HID_MAP_NONE,   /* 9  unused */
            HID_MAP_NONE,   /* 10 unused */
            GI_VIEW,        /* 11 */
            GI_MENU,        /* 12 */
            GI_XBOX,        /* 13 */
            GI_LS,          /* 14 */
            GI_RS           /* 15 */
        }
    },
    /* Xbox Nano, Bluetooth: same layout, other PID. */
    {
        0x045e, 0x0b4f, "Xbox Nano (Bluetooth)",
        {
            HID_MAP_NONE, GI_A, GI_B, HID_MAP_NONE, GI_X, GI_Y, HID_MAP_NONE,
            GI_LB, GI_RB, HID_MAP_NONE, HID_MAP_NONE,
            GI_VIEW, GI_MENU, GI_XBOX, GI_LS, GI_RS
        }
    },
    /* 8BitDo USB Adapter 2 in D-input mode (measured press-by-press on hardware):
     * A=1 B=2 X=4 Y=5 LB=7 RB=8 View=11 Menu=12 Xbox=13 L3=14 R3=15.
     * Usages 9 and 10 are digital trigger bits; analog triggers come from 0x02 axes. */
    {
        0x2dc8, 0x3105, "8BitDo adapter (D-input)",
        {
            HID_MAP_NONE,   /* 0  no such usage */
            GI_A,           /* 1  */
            GI_B,           /* 2  */
            HID_MAP_NONE,   /* 3  unused */
            GI_X,           /* 4  */
            GI_Y,           /* 5  */
            HID_MAP_NONE,   /* 6  unused */
            GI_LB,          /* 7  */
            GI_RB,          /* 8  */
            HID_MAP_NONE,   /* 9  LT digital (owned by 0x02 Brake axis) */
            HID_MAP_NONE,   /* 10 RT digital (owned by 0x02 Accelerator axis) */
            GI_VIEW,        /* 11 */
            GI_MENU,        /* 12 */
            GI_XBOX,        /* 13 */
            GI_LS,          /* 14 */
            GI_RS           /* 15 */
        }
    },
    /* GameSir G7 SE (wired HID mode, measured from user tester log):
     * same Android/D-input button numbering as 8BitDo D-input and Xbox Nano.
     * Usages 9 and 10 are digital trigger bits; analog triggers come from axes. */
    {
        0x3537, 0x1082, "GameSir G7 SE",
        {
            HID_MAP_NONE,   /* 0  no such usage */
            GI_A,           /* 1  */
            GI_B,           /* 2  */
            HID_MAP_NONE,   /* 3  unused */
            GI_X,           /* 4  */
            GI_Y,           /* 5  */
            HID_MAP_NONE,   /* 6  unused */
            GI_LB,          /* 7  */
            GI_RB,          /* 8  */
            HID_MAP_NONE,   /* 9  LT digital (owned by analog LT axis) */
            HID_MAP_NONE,   /* 10 RT digital (owned by analog RT axis) */
            GI_VIEW,        /* 11 */
            GI_MENU,        /* 12 */
            GI_XBOX,        /* 13 */
            GI_LS,          /* 14 */
            GI_RS           /* 15 */
        }
    },
};

const struct pad_map *pad_map_find(uint16_t vid, uint16_t pid) {
    for (unsigned i = 0; i < sizeof g_maps / sizeof g_maps[0]; i++)
        if (g_maps[i].vid == vid && g_maps[i].pid == pid) return &g_maps[i];
    return 0;
}
