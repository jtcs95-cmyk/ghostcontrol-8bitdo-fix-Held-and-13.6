/* SPDX-License-Identifier: GPL-3.0-or-later
 * DualShock 4 over USB: report 0x01, 64 bytes.
 *
 *   0      report id
 *   1-4    left X, left Y, right X, right Y (0x80 is centred, up is low)
 *   5      square 0x10, cross 0x20, circle 0x40, triangle 0x80
 *   6      L1 0x01, R1 0x02, L2 0x04, R2 0x08, share 0x10, options 0x20,
 *          L3 0x40, R3 0x80
 *   7      guide 0x01, touchpad click 0x02, d-pad hat in the low nibble
 *   8-9    L2 and R2, analog
 *
 * The pad streams this report by itself (every 1-4 ms), so nothing is sent to
 * it: unlike the 8BitDo adapter there is no handshake, and unlike GIP the
 * report does not wait for a change. Buttons are mapped by position, the same
 * way switch_pad.c does it: the bottom button is GI_A whatever it is called.
 *
 * The report id is optional: a dongle that passes a pad's own reports through
 * may deliver the payload without it, so the parser accepts both (OmniPad's
 * usb_controllers.c:234-241 does the same with offset = data[0] == 0x01). The
 * Bluetooth layout (report 0x11: different offsets, more bytes) is refused on
 * purpose — this payload only speaks the wired report. */
#include "ds4_pad.h"
#include "usb_io.h"
#include <string.h>

/* 0 = up, 1 = up-right, 2 = right … 7 = up-left, 8 = released. */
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

int ds4_report_ok(const uint8_t *b, uint32_t len) {
    const uint8_t *p;
    if (!b || len < 10 || b[0] != 0x01) return 0;
    p = b + 1;
    if ((p[4] & 0x0f) > 8) return 0;              /* the hat is 0..8, 8 = released */
    if (p[5] == 0xff && p[6] == 0xff) return 0;   /* a dead buffer, not a pad */
    return 1;
}

int ds4_handle_packet(const uint8_t *b, uint32_t len, struct gc_input *o) {
    if (!b || !o || len < 1) return 0;
    unsigned off;
    if (b[0] == 0x01) off = 1;
    else if (b[0] == 0x11) return 0;          /* Bluetooth layout, not ours */
    else off = 0;                             /* a dongle that drops the id */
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
    if (p[6] & 0x01) btn |= GI_BIT(GI_XBOX);  /* guide, the PS button */
    if (p[6] & 0x02) btn |= GI_BIT(GI_SHARE); /* touchpad click */
    o->buttons = btn;
    o->lx = p[0];
    o->ly = p[1];
    o->rx = p[2];
    o->ry = p[3];
    o->lt = p[7];                             /* the analog value, not the bit */
    o->rt = p[8];
    return 1;
}

/* See ds4_pad.h: report 0x05, both motors zero, no CRC over USB. */
int ds4_stop_rumble(int fd, struct usb_fs_endpoint *eps) {
    uint8_t r[32];
    memset(r, 0, sizeof r);
    r[0] = 0x05;                     /* DS4_OUTPUT_REPORT_USB */
    r[1] = 0x03;                     /* compatible vibration | haptics select */
    /* r[4] motor_right, r[5] motor_left stay zero */
    return usb_send(fd, eps, r, sizeof r);
}
