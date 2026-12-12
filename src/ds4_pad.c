/* SPDX-License-Identifier: GPL-3.0-or-later
 * DualShock 4 over USB: report 0x01, 64 bytes.
 */
#include "ds4_pad.h"
#include "usb_io.h"
#include <string.h>

static uint32_t hat(unsigned v) {
    static const uint32_t dirs[8] = {
        GI_BIT(GI_UP),
        GI_BIT(GI_UP) | GI_BIT(GI_RIGHT),
        GI_BIT(GI_RIGHT),
        GI_BIT(GI_DOWN) | GI_BIT(GI_RIGHT),
        GI_BIT(GI_DOWN),
        GI_BIT(GI_DOWN) | GI_BIT(GI_LEFT),
        GI_BIT(GI_LEFT),
        GI_BIT(GI_UP) | GI_BIT(GI_LEFT),
    };
    return v < 8 ? dirs[v] : 0;
}

int ds4_handle_packet(const uint8_t *b, uint32_t len, struct gc_input *o) {
    if (!b || !o || len < 1) return 0;
    unsigned off;
    if (b[0] == 0x01) off = 1;
    else if (b[0] == 0x11) return 0;          /* Bluetooth layout, not wired USB */
    else off = 0;                             /* dongle that strips report id */
    if (len < off + 9) return 0;
    const uint8_t *p = b + off;
    uint32_t btn = hat(p[4] & 0x0f);
    if (p[4] & 0x10) btn |= GI_BIT(GI_X);     /* square, left */
    if (p[4] & 0x20) btn |= GI_BIT(GI_A);     /* cross, bottom */
    if (p[4] & 0x40) btn |= GI_BIT(GI_B);     /* circle, right */
    if (p[4] & 0x80) btn |= GI_BIT(GI_Y);     /* triangle, top */
    if (p[5] & 0x01) btn |= GI_BIT(GI_LB);    /* L1 */
    if (p[5] & 0x02) btn |= GI_BIT(GI_RB);    /* R1 */
    if (p[5] & 0x10) btn |= GI_BIT(GI_VIEW);  /* share */
    if (p[5] & 0x20) btn |= GI_BIT(GI_MENU);  /* options */
    if (p[5] & 0x40) btn |= GI_BIT(GI_LS);    /* L3 */
    if (p[5] & 0x80) btn |= GI_BIT(GI_RS);    /* R3 */
    if (p[6] & 0x01) btn |= GI_BIT(GI_XBOX);  /* PS */
    if (p[6] & 0x02) btn |= GI_BIT(GI_SHARE); /* touchpad click */
    o->buttons = btn;
    o->lx = p[0];
    o->ly = p[1];
    o->rx = p[2];
    o->ry = p[3];
    o->lt = p[7];
    o->rt = p[8];
    return 1;
}

int ds4_stop_rumble(int fd, struct usb_fs_endpoint *eps, int *in_done) {
    uint8_t r[32];
    memset(r, 0, sizeof r);
    r[0] = 0x05;                     /* DS4_OUTPUT_REPORT_USB */
    r[1] = 0x03;                     /* compatible vibration | haptics select */
    return usb_send(fd, eps, in_done, r, sizeof r);
}
