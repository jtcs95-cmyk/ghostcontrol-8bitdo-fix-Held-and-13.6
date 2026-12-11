/* SPDX-License-Identifier: GPL-3.0-or-later
 * The rules that decide a slot's life, kept pure so they can be tested on a host:
 * when a trial window is over, whether a refusal may be remembered, when a pad may be
 * made, and when the silence of a pad means anything at all.
 *
 * Everything here is a question about numbers and flags; main.c owns the devices.
 */
#pragma once
#include <stdint.h>
#include "usb_guard.h"

/* The console shows one "who is using this controller" dialog at a time, and a pad
 * that was just made may still have one open. A pad older than 15 s cannot: the
 * dialog is answered or gone by then, so this can never block for ever. */
#define PAD_DIALOG_MS 15000

static inline int pad_dialog_open(int pad, long made_at, long now) {
    if (pad < 0 || made_at <= 0) return 0;
    return now - made_at < PAD_DIALOG_MS;
}

/* NULL: go ahead and make the pad. Otherwise a short reason for the log.
 * *clear_wait_release is set when the flag has done its job and may be dropped. */
static inline const char *pad_block_reason(int wait_release, uint32_t buttons, uint32_t make_mask,
                                           int lost, int trial, int in_console, long now,
                                           long retry_at, int dialog_open,
                                           int *clear_wait_release) {
    if (clear_wait_release) *clear_wait_release = 0;
    if (wait_release) {
        if (buttons) return "wait_release";
        if (clear_wait_release) *clear_wait_release = 1;
        return "no button";          /* released, but nothing pressed since */
    }
    if (lost) return "lost";
    /* Taken on trial (the DualShock 4 path, where the kind is guessed from the
     * interface): until three reports have proved the format, a pad must not exist.
     * Creating one early is what produced the junk presses — the console got a pad
     * whose reports we then refused to decode. */
    if (trial) return "format not confirmed";
    if (in_console) return "in console";
    if (!(buttons & make_mask)) return "no button";
    if (retry_at && now < retry_at) return "retry";
    if (dialog_open) return "dialog";
    return 0;
}

/* The "pad not made" line is throttled to one a second, otherwise a silent button
 * fills the log. 0: say it now (why_at is the previous one, 0 when never said). */
static inline int pad_should_log(long why_at, long now) {
    return why_at == 0 || now - why_at >= 1000;
}

/* ── the trial window ───────────────────────────────────────────────────────
 * A device is taken on trial when its interface looks right. 0: still waiting,
 * 1: a usable report came (the slot keeps the device), 2: it answered but with the
 * wrong format (DualShock 4), 3: nothing at all.
 */
enum { PAD_TRIAL_WAIT = 0, PAD_TRIAL_OK = 1, PAD_TRIAL_FORMAT = 2, PAD_TRIAL_SILENT = 3 };

/* Which kinds are taken on trial at all. A DualShock 4 is a guess from the interface
 * (any HID pad with a 64-byte IN looks like one), so it has to prove its format.
 * XInput is recognised by its interface AND its id range — nothing to prove, and a
 * window there was what closed working pads. */
static inline int pad_trial_applies(unsigned kind) {
    return kind == GC_KIND_DS4;
}

static inline int pad_trial_verdict(int have_state, int seen, long now, long trial_until) {
    if (have_state) return PAD_TRIAL_OK;
    if (!trial_until || now < trial_until) return PAD_TRIAL_WAIT;
    return seen ? PAD_TRIAL_FORMAT : PAD_TRIAL_SILENT;
}

/* May a refused device be remembered, so the same wrong kind is not tried again in
 * this run? Only a wrong FORMAT may: a device that was merely slow or busy has to be
 * tried again on the next scan, or a pad that missed its window once is dead for the
 * whole run — which is exactly how XInput used to die "every other time". */
static inline int pad_may_blacklist(int verdict) {
    return verdict == PAD_TRIAL_FORMAT;
}

/* Why a HID pad was refused, and which of those may be remembered. A descriptor that
 * could not be READ is a fault of the read (the same dongle answers 166 bytes once and
 * two zero bytes the next time), so it must be retried on the next scan. A descriptor
 * that was read, parsed and has no gamepad collection is a real answer — remembering it
 * saves reading a keyboard and a mouse for ever. */
enum { PAD_HID_READ_FAILED = 0, PAD_HID_NO_GAMEPAD = 1 };

static inline int pad_hid_may_blacklist(int reason) {
    return reason == PAD_HID_NO_GAMEPAD;
}

/* Silence only means the device is gone for the protocols that stream by
 * themselves (Switch, DualShock 4). An XInput pad and a GIP pad send on change: a
 * quiet minute there is not absence, and closing them on silence was one of the ways
 * XInput died. */
static inline int pad_silence_closes(unsigned kind) {
    return kind == GC_KIND_SWITCH || kind == GC_KIND_DS4;
}

/* A device whose own report descriptor says "gamepad" needs no trial: the descriptor is
 * the proof, and the DualShock trial would claim the interface first and leave the read
 * endpoint answering EBUSY (arms 5, failed 20 — no reports at all). */
static inline int pad_hid_beats_ds4(unsigned kind, int gamepad_iface) {
    return kind == GC_KIND_DS4 && gamepad_iface >= 0;
}

/* A read that is armed is never torn down for being old. A pad that sends only on change
 * keeps its transfer queued until the next press, and that press is what completes it;
 * stopping it after a second cancelled the only transfer a press could land in, and the
 * restart in the same pass answered EBUSY. The D-input run on the console is exactly
 * that: `read re-armed after 1001 ms` for ever, arms 7 failed 6, two reports and no
 * more — a pad that reads as dead while every button works.
 *
 * A transfer the kernel kept from an earlier arming is a different case: START answers
 * EBUSY, its completion is reaped, the endpoint is stopped, and the next arming waits
 * READ_SETTLE_MS. Arming in the same pass as the stop answers EBUSY again. */
#define READ_SETTLE_MS 20
static inline int read_may_arm(long stopped_at, long now) {
    return stopped_at == 0 || now - stopped_at >= READ_SETTLE_MS;
}

/* USB_FS_START is the only thing that hands us a transfer. EBUSY means the kernel kept
 * the previous one, so pretending we have one (in_pending = 1) leaves the slot waiting
 * for a completion that was already delivered. */
static inline int read_arm_took(int rc) {
    return rc == 0;
}

/* USB_FS_COMPLETE reports whichever endpoint finished, and a completion left over from
 * an earlier transfer is reported just the same. Only a START that returned 0 gave us a
 * transfer we own, so only then does a completion say anything about the packet we just
 * queued: on the console a start packet reported `-> 0 (errno 16)` — the write took
 * somebody else's completion and the packet never left the host. */
static inline int write_owns_completion(int start_ok) {
    return start_ok == 1;
}

/* A HID descriptor that parsed but has no X axis is a truncated read, not a pad: the
 * console returned 145 bytes whose middle was garbage and the gamepad lost every axis. */
static inline int hid_desc_needs_reread(int parsed, int has_dx) {
    return !parsed || !has_dx;
}

/* Liveness of the slot itself: the device is gone when reads fail or the node
 * disappears, never because no NEW report arrived. */
static inline int pad_alive(int read_error, int node_gone) {
    return !read_error && !node_gone;
}

/* ── a node that keeps failing ────────────────────────────────────────────────
 * The scan walks /dev/ugenX.Y every couple of seconds. A node it cannot open or
 * inspect is retried on every pass, and the empty 8BitDo adapter in IDLE answered the
 * same read every 1.5 s: two lines, a toast, forever. After three refusals in a row the
 * node is left alone for 15 s. The rule knows only the node path — never vid, pid or
 * kind — so it can never be a statement about a device, and the count is dropped the
 * first time the node opens. */
#define NODE_BACKOFF_FAILS 3
#define NODE_BACKOFF_MS   15000

/* 1: do not touch this node now. The window starts at the failure that reached the
 * limit, so the next attempt is no sooner than NODE_BACKOFF_MS after it. */
static inline int node_backoff_active(int fails, long failed_at, long now) {
    return fails >= NODE_BACKOFF_FAILS && failed_at != 0 && now - failed_at < NODE_BACKOFF_MS;
}

/* One more refusal on the node. The count stops at the limit, so it never overflows, and
 * a refusal after an expired window starts a fresh one. */
static inline int node_failed_again(int fails) {
    return fails < NODE_BACKOFF_FAILS ? fails + 1 : NODE_BACKOFF_FAILS;
}
