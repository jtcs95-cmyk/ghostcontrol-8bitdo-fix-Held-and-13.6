/* SPDX-License-Identifier: GPL-3.0-or-later
 * Rumble packet encoders for XInput, GIP, DS4, Switch Pro, and Stadia HID.
 */
#include "rumble.h"
#include <string.h>

static uint8_t to_pct(uint8_t v) {
    return (uint8_t)(((unsigned)v * 100u + 127u) / 255u);
}

/* Encode one Switch Pro HD-rumble 4-byte side (standard Nintendo amplitude curve,
 * fixed 160 Hz low band / 320 Hz high band; 0 -> neutral 00 01 40 40). */
static void encode_switch_side(uint8_t strength, int high_band, uint8_t out[4]) {
    if (strength == 0) {
        out[0] = 0x00; out[1] = 0x01; out[2] = 0x40; out[3] = 0x40;
        return;
    }
    /* Map 1..255 onto safe Nintendo encoded amplitude indices (0x08..0xc8, even). */
    static const uint8_t amp_tbl[16] = {
        0x0c, 0x16, 0x20, 0x2a, 0x34, 0x40, 0x4c, 0x58,
        0x64, 0x70, 0x7c, 0x88, 0x94, 0xa0, 0xb0, 0xc0
    };
    uint8_t hf_amp = amp_tbl[strength >> 4];
    uint8_t lf_amp = (uint8_t)((hf_amp >> 1) + 0x40u);
    uint16_t hf = high_band ? 0x0180u : 0x0100u; /* ~320 Hz / ~160 Hz */
    uint8_t lf = high_band ? 0x60u : 0x40u;

    out[0] = (uint8_t)(hf & 0xffu);
    out[1] = (uint8_t)(hf_amp + ((hf >> 8) & 0xffu));
    out[2] = (uint8_t)(lf + ((lf_amp >> 8) & 0xffu));
    out[3] = lf_amp;
}

size_t rumble_encode(unsigned kind, uint16_t vid, uint16_t pid,
                     uint8_t large, uint8_t small, uint8_t seq,
                     uint8_t out[RUMBLE_MAX]) {
    if (!out) return 0;
    memset(out, 0, RUMBLE_MAX);

    switch (kind) {
    case GC_KIND_XINPUT:
        /* Standard Xbox 360 / XInput 8-byte rumble report on interrupt OUT. */
        out[0] = 0x00;
        out[1] = 0x08;
        out[2] = 0x00;
        out[3] = large;
        out[4] = small;
        return 8;

    case GC_KIND_GIP: {
        /* Xbox One / Series GIP rumble command 0x09 (xone / OmniPad-CE). */
        uint8_t gip[13] = {
            0x09, 0x00, seq, 0x09, 0x00, 0x0f,
            0x00, 0x00, to_pct(large), to_pct(small),
            0xff, 0x00, 0xeb
        };
        memcpy(out, gip, sizeof gip);
        return sizeof gip;
    }

    case GC_KIND_DS4:
        /* DS4 USB output report 0x05, flag 0x01 = rumble only (preserves lightbar). */
        out[0] = 0x05;
        out[1] = 0x01;
        out[4] = small;
        out[5] = large;
        return 32;

    case GC_KIND_SWITCH:
        /* Switch Pro rumble-only output report 0x10. */
        out[0] = 0x10;
        out[1] = seq & 0x0fu;
        encode_switch_side(large, 0, out + 2);
        encode_switch_side(small, 1, out + 6);
        return 10;

    case GC_KIND_HID:
        if (vid == 0x18d1 && pid == 0x9400) {
            /* Google Stadia USB rumble output report 0x05 (16-bit LE per motor). */
            out[0] = 0x05;
            out[2] = large;
            out[4] = small;
            return 5;
        }
        return 0;

    default:
        return 0;
    }
}

int rumble_should_send(const struct rumble_state *st, uint8_t large, uint8_t small, long now) {
    if (!st || st->disabled) return 0;
    if (large == 0 && small == 0)
        return st->last_large != 0 || st->last_small != 0;
    if (large != st->last_large || small != st->last_small)
        return !st->last_sent || now - st->last_sent >= RUMBLE_POLL_MS;
    return st->last_sent && now - st->last_sent >= RUMBLE_KEEPALIVE_MS;
}

void rumble_record(struct rumble_state *st, uint8_t large, uint8_t small, int ok, long now) {
    if (!st) return;
    if (ok) {
        st->err_streak = 0;
        st->last_large = large;
        st->last_small = small;
        st->seq++;
        st->last_sent = now ? now : 1;
    } else if (++st->err_streak >= RUMBLE_MAX_ERRS) {
        st->disabled = 1;
    }
}
