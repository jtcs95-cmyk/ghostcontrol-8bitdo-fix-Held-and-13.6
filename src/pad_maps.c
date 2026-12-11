/* SPDX-License-Identifier: GPL-3.0-or-later
 * The table itself. One row per pad that does not follow the usual Xbox order.
 *
 * To add a pad: one row here, one test in tests/test_hid.c, nothing else. The log says
 * everything needed to fill the row (the `hid: map …` line after the pad is plugged in).
 */
#include "pad_maps.h"
#include "input.h"
#include "hid_pad.h"
#include <string.h>
#include "hid_pad.h"

static const struct pad_map g_maps[] = {
    /* Xbox Nano, wired. Button numbering from its own report descriptor as xpadneo
     * reads it on real hardware (PR #640): A=1 B=2 X=4 Y=5 LB=7 RB=8 View=11 Menu=12
     * Guide=13 L3=14 R3=15. Usages 3, 6, 9 and 10 do not exist on this pad, so the
     * usual 1..11 order would shift everything from X on. */
    {
        0x045e, 0x0b4e, "Xbox Nano",
        {
            HID_MAP_NONE,   /* 0  no such usage */
            GI_A,           /* 1  */
            GI_B,           /* 2  */
            HID_MAP_NONE,   /* 3  not present on this pad */
            GI_X,           /* 4  */
            GI_Y,           /* 5  */
            HID_MAP_NONE,   /* 6  not present */
            GI_LB,          /* 7  */
            GI_RB,          /* 8  */
            HID_MAP_NONE,   /* 9  not present */
            HID_MAP_NONE,   /* 10 not present */
            GI_VIEW,        /* 11 */
            GI_MENU,        /* 12 */
            GI_XBOX,        /* 13 */
            GI_LS,          /* 14 */
            GI_RS           /* 15 */
        },
        0
    },
    /* The same pad over Bluetooth: same report descriptor, other id. */
    {
        0x045e, 0x0b4f, "Xbox Nano (Bluetooth)",
        {
            HID_MAP_NONE, GI_A, GI_B, HID_MAP_NONE, GI_X, GI_Y, HID_MAP_NONE,
            GI_LB, GI_RB, HID_MAP_NONE, HID_MAP_NONE,
            GI_VIEW, GI_MENU, GI_XBOX, GI_LS, GI_RS
        },
        0
    },
};

const struct pad_map *pad_map_find(uint16_t vid, uint16_t pid) {
    for (unsigned i = 0; i < sizeof g_maps / sizeof g_maps[0]; i++)
        if (g_maps[i].vid == vid && g_maps[i].pid == pid) return &g_maps[i];
    return 0;
}

int pad_map_apply(const struct pad_map *m, uint8_t *btn) {
    if (!m || !btn) return 0;
    memcpy(btn, m->btn, PAD_MAP_BTN);
    return 1;
}
