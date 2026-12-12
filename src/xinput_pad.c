/* SPDX-License-Identifier: GPL-3.0-or-later
 * XInput ("Xbox 360 controller") over USB: 20-byte report, wMaxPacketSize 32.
 * Layout matches Linux xpad.c (xpad360_process_packet); both Y axes inverted. */
#include "xinput_pad.h"

static uint8_t stick(int16_t v) {
    return (uint8_t)(((int32_t)v + 32768) >> 8);   /* -32768..32767 -> 0..255 */
}

static int16_t axis16(const uint8_t *p) {
    return (int16_t)(uint16_t)(p[0] | ((uint16_t)p[1] << 8));
}

int xinput_handle_packet(const uint8_t *b, uint32_t len, struct gc_input *o) {
    if (!b || !o || len < 14 || b[0] != 0x00) return 0;
    uint32_t btn = 0;
    if (b[2] & 0x01) btn |= GI_BIT(GI_UP);
    if (b[2] & 0x02) btn |= GI_BIT(GI_DOWN);
    if (b[2] & 0x04) btn |= GI_BIT(GI_LEFT);
    if (b[2] & 0x08) btn |= GI_BIT(GI_RIGHT);
    if (b[2] & 0x10) btn |= GI_BIT(GI_MENU);   /* start */
    if (b[2] & 0x20) btn |= GI_BIT(GI_VIEW);   /* back */
    if (b[2] & 0x40) btn |= GI_BIT(GI_LS);
    if (b[2] & 0x80) btn |= GI_BIT(GI_RS);
    if (b[3] & 0x01) btn |= GI_BIT(GI_LB);
    if (b[3] & 0x02) btn |= GI_BIT(GI_RB);
    if (b[3] & 0x04) btn |= GI_BIT(GI_XBOX);   /* guide */
    if (b[3] & 0x10) btn |= GI_BIT(GI_A);
    if (b[3] & 0x20) btn |= GI_BIT(GI_B);
    if (b[3] & 0x40) btn |= GI_BIT(GI_X);
    if (b[3] & 0x80) btn |= GI_BIT(GI_Y);
    o->buttons = btn;
    o->lt = b[4];
    o->rt = b[5];
    o->lx = stick(axis16(b + 6));
    o->ly = (uint8_t)(255u - stick(axis16(b + 8)));
    o->rx = stick(axis16(b + 10));
    o->ry = (uint8_t)(255u - stick(axis16(b + 12)));
    return 1;
}
