/* SPDX-License-Identifier: GPL-3.0-or-later
 * Pure slot lifecycle rules shared by main.c and host tests (tests/test_slot.c).
 */
#pragma once
#include <stdint.h>
#include "input.h"
#include "usb_guard.h"

/* The console shows one "who is using this controller" dialog at a time. A pad
 * younger than PAD_DIALOG_MS may still have its dialog up. */
#define PAD_DIALOG_MS        15000
#define PAD_NEUTRALIZE_MS    500    /* continuous stream silent: zero stuck input */
#define PAD_SILENCE_CLOSE_MS 5000   /* continuous stream silent: close and reconnect */
#define READ_SETTLE_MS       20     /* wait after USB_FS_STOP before re-arming IN */
#define NODE_BACKOFF_FAILS   3
#define NODE_BACKOFF_MS      15000

static inline int pad_dialog_open(int pad, int32_t user, long made_at, long now) {
    if (pad < 0 || user != -1 || made_at <= 0) return 0;
    return now - made_at < PAD_DIALOG_MS;
}

/* NULL: go ahead and create the virtual pad. Otherwise a short reason string.
 * *clear_wait_release is set to 1 once all buttons have been released. */
static inline const char *pad_block_reason(int wait_release, uint32_t buttons, uint32_t make_mask,
                                           int lost, int in_console, long now,
                                           long retry_at, int dialog_open,
                                           int *clear_wait_release) {
    if (clear_wait_release) *clear_wait_release = 0;
    if (wait_release) {
        if (buttons) return "wait_release";
        if (clear_wait_release) *clear_wait_release = 1;
        return "no button";
    }
    if (lost) return "lost";
    if (in_console) return "in console";
    if (!(buttons & make_mask)) return "no button";
    if (retry_at && now < retry_at) return "retry";
    if (dialog_open) return "dialog";
    return 0;
}

/* Only swallow the Guide/Xbox button after pad creation if Guide was actually held
 * when the pad was created (otherwise a Start/any-button creation would eat the
 * user's first real Xbox press). */
static inline int pad_swallow_guide(uint32_t buttons) {
    return (buttons & GI_BIT(GI_XBOX)) != 0;
}

/* Continuous-stream protocols (Switch, DS4) never go quiet on their own, so silence
 * means the link stalled. Change-only / wake-based protocols (GIP, XInput, HID) stay
 * open through silence and close only on USB error or node change/disappearance. */
static inline int pad_silence_closes(unsigned kind) {
    return kind == GC_KIND_SWITCH || kind == GC_KIND_DS4;
}

/* Neutralize cached sticks/buttons after PAD_NEUTRALIZE_MS of silence on continuous
 * streams so a radio hiccup never holds the last press for 5 seconds. */
static inline int pad_should_neutralize(unsigned kind, long last_rx, long now) {
    return pad_silence_closes(kind) && last_rx > 0 && now - last_rx >= PAD_NEUTRALIZE_MS;
}

/* Arming IN in the same tick as USB_FS_STOP returns EBUSY; wait READ_SETTLE_MS. */
static inline int read_may_arm(long stopped_at, long now) {
    return stopped_at == 0 || now - stopped_at >= READ_SETTLE_MS;
}

/* Backoff for a /dev/ugenX.Y node that failed NODE_BACKOFF_FAILS times in a row.
 * Clears immediately when the node's mtime changes (replug or adapter mode switch). */
static inline int node_backoff_active(int fails, long failed_at, long failed_mtime,
                                      long cur_mtime, long now) {
    if (failed_mtime && cur_mtime && cur_mtime != failed_mtime) return 0;
    return fails >= NODE_BACKOFF_FAILS && failed_at != 0 && now - failed_at < NODE_BACKOFF_MS;
}

static inline int node_failed_again(int fails) {
    return fails < NODE_BACKOFF_FAILS ? fails + 1 : NODE_BACKOFF_FAILS;
}

/* Rolling 1 s report rate meter (reports/s shown on the web page). */
struct rate_meter {
    uint32_t count;
    long window_start;
    uint16_t hz;
};

static inline void rate_meter_tick(struct rate_meter *r, long now) {
    if (!r->window_start) return;
    long dt = now - r->window_start;
    if (dt < 1000) return;
    if (dt >= 2000 && r->count == 0) {
        r->hz = 0;
    } else {
        uint64_t hz = ((uint64_t)r->count * 1000u + (uint64_t)(dt / 2)) / (uint64_t)dt;
        r->hz = hz > 65535u ? 65535u : (uint16_t)hz;
    }
    r->count = 0;
    r->window_start = now ? now : 1;
}

static inline void rate_meter_on_report(struct rate_meter *r, long now) {
    if (!r->window_start) {
        r->window_start = now ? now : 1;
        r->count = 1;
        return;
    }
    if (now - r->window_start >= 1000) rate_meter_tick(r, now);
    r->count++;
}
