/* SPDX-License-Identifier: GPL-3.0-or-later
 * Pure rumble packet encoders and rate/error state machine (host-testable).
 */
#pragma once
#include <stddef.h>
#include <stdint.h>
#include "usb_guard.h"

#define RUMBLE_MAX           32
#define RUMBLE_POLL_MS       16
#define RUMBLE_KEEPALIVE_MS  1000
#define RUMBLE_MAX_ERRS      5

struct rumble_state {
    uint8_t last_large;
    uint8_t last_small;
    uint8_t test_large;
    uint8_t test_small;
    uint8_t test_raw;
    uint8_t seq;
    uint8_t err_streak;
    uint8_t disabled;
    long last_poll;
    long last_sent;
    long test_until;
};

/* Build a USB interrupt OUT rumble packet for `kind` (and `vid:pid` for HID).
 * Returns packet length (> 0), or 0 when rumble is not supported for this pad. */
size_t rumble_encode(unsigned kind, uint16_t vid, uint16_t pid,
                     uint8_t large, uint8_t small, uint8_t seq,
                     uint8_t out[RUMBLE_MAX]);

/* 1 when a rumble packet should be sent now (on change, immediate zero, or keepalive). */
int rumble_should_send(const struct rumble_state *st, uint8_t large, uint8_t small, long now);

/* Scale a 0..255 motor level by a 0..200% user intensity setting (clamped to 255). */
static inline uint8_t rumble_scale(uint8_t val, uint8_t pct) {
    if (pct == 0 || val == 0) return 0;
    unsigned scaled = ((unsigned)val * pct + 50u) / 100u;
    return scaled > 255u ? 255u : (uint8_t)scaled;
}

/* Update state after attempting to send a rumble packet (ok == 1 on success). */
void rumble_record(struct rumble_state *st, uint8_t large, uint8_t small, int ok, long now);
