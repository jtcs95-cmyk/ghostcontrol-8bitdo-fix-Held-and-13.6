/* SPDX-License-Identifier: GPL-3.0-or-later
 * The life of a slot, scenario by scenario: the reasons XInput used to die "every
 * other time" are written down here, and each one has a check.
 *
 * The rules live in src/pad_rules.h (pure); these tests drive them the way main.c
 * does and count what would have happened: slot closings, pads made, blacklist marks.
 */
#include <stdio.h>
#include <string.h>

#include "pad_rules.h"
#include "input.h"
#include "ds4_pad.h"

static int fails;
#define CHECK(c) do { if (!(c)) { printf("  FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)
#define CHECK_EQ(a, b) do { long _a = (long)(a), _b = (long)(b); \
    if (_a != _b) { printf("  FAIL %s:%d: %s == %s (%ld != %ld)\n", __FILE__, __LINE__, #a, #b, _a, _b); fails++; } } while (0)
#define CHECK_STR(a, b) do { const char *_a = (a), *_b = (b); \
    if (!_a || !_b || strcmp(_a, _b)) { printf("  FAIL %s:%d: %s == %s (\"%s\" != \"%s\")\n", \
        __FILE__, __LINE__, #a, #b, _a ? _a : "(null)", _b ? _b : "(null)"); fails++; } } while (0)

#define MASK_XINPUT (GI_BIT(GI_XBOX) | GI_BIT(GI_MENU))
#define WINDOW      5000

/* One slot, as main.c drives it. */
struct sim {
    int pad;                 /* -1: none */
    int have_state, seen, ok, wait_release, lost;
    long made_at, retry_at, why_at;
    int closed, made, blacklisted;
    int trial;               /* DualShock 4: the format is not proved yet */
    int blocked;             /* a reason said no */
};

static void sim_reset(struct sim *m) {
    memset(m, 0, sizeof *m);
    m->pad = -1;
}

/* One pass of "a report arrived": trial verdict, then maybe_create_pad. */
static void sim_report_mask(struct sim *m, uint32_t mask, uint32_t buttons, long now,
                            long trial_until) {
    int verdict = pad_trial_verdict(m->have_state, m->seen, now, trial_until);
    if (verdict == PAD_TRIAL_FORMAT || verdict == PAD_TRIAL_SILENT) {
        if (pad_may_blacklist(verdict)) m->blacklisted++;
        m->closed++;
        m->pad = -1;
        return;
    }
    m->have_state = 1;
    if (m->pad >= 0) return;                     /* already there */
    int clear = 0;
    const char *why = pad_block_reason(m->wait_release, buttons, mask, m->lost, m->trial, 0, now,
                                       m->retry_at, pad_dialog_open(m->pad, m->made_at, now),
                                       &clear);
    if (clear) m->wait_release = 0;
    if (why) { m->blocked++; if (pad_should_log(m->why_at, now)) m->why_at = now; return; }
    m->pad = 0x1234;
    m->made_at = now;
    m->made++;
}

static void sim_report(struct sim *m, uint32_t buttons, long now, long trial_until) {
    sim_report_mask(m, MASK_XINPUT, buttons, now, trial_until);
}

/* 1. A report inside the window: the slot keeps the device and makes the pad. */
static void scenario_report_inside_window(void) {
    struct sim m;
    sim_reset(&m);
    sim_report(&m, GI_BIT(GI_XBOX), 3000, WINDOW);
    CHECK_EQ(m.closed, 0);
    CHECK_EQ(m.made, 1);
    CHECK_EQ(m.blacklisted, 0);
}

/* 2. A report AFTER the window: the slot closes, and the next scan tries again —
 *    no blacklist by timeout, which is what made XInput work every other time. */
static void scenario_report_after_window(void) {
    struct sim m;
    sim_reset(&m);
    long trial = WINDOW;
    sim_report(&m, 0, 6000, trial);              /* too late: silent verdict */
    CHECK_EQ(m.closed, 1);
    CHECK_EQ(m.blacklisted, 0);                  /* nothing remembered */
    /* the next scan opens it again; now the report comes in time */
    m.have_state = 0;
    sim_report(&m, GI_BIT(GI_XBOX), 1200, 6000 + WINDOW);
    CHECK_EQ(m.made, 1);
    CHECK_EQ(m.closed, 1);
}

/* 3. Nothing at all for three openings: every one closes, none is remembered, and the
 *    device is still tried when reports finally come. */
static void scenario_silent_three_cycles(void) {
    struct sim m;
    sim_reset(&m);
    for (int i = 0; i < 3; i++) sim_report(&m, 0, (long)(i + 1) * (WINDOW + 1000), (long)(i + 1) * WINDOW);
    CHECK_EQ(m.closed, 3);
    CHECK_EQ(m.blacklisted, 0);
    m.have_state = 0; m.seen = 0; m.ok = 0;
    sim_report(&m, GI_BIT(GI_XBOX), 4 * WINDOW + 10, 3 * WINDOW + WINDOW + 5 * WINDOW);
    CHECK_EQ(m.made, 1);
}

/* 4. Reopening fails (EBUSY / ENOENT): an open error is not a reason to remember a
 *    device. Only a wrong format is. */
static void scenario_reopen_fails(void) {
    CHECK_EQ(pad_may_blacklist(PAD_TRIAL_SILENT), 0);   /* EBUSY/ENOENT look like this */
    CHECK_EQ(pad_may_blacklist(PAD_TRIAL_FORMAT), 1);   /* this is a real mismatch */
    CHECK_EQ(pad_may_blacklist(PAD_TRIAL_OK), 0);
}

/* 5. One press makes one pad; pressing again while it exists makes no second one. */
static void scenario_one_pad_per_press(void) {
    struct sim m;
    sim_reset(&m);
    sim_report(&m, GI_BIT(GI_XBOX), 100, WINDOW);
    sim_report(&m, GI_BIT(GI_XBOX), 200, WINDOW);
    sim_report(&m, GI_BIT(GI_A), 300, WINDOW);
    CHECK_EQ(m.made, 1);
}

/* 6. The same report over and over (XInput sends only on change): the slot stays. */
static void scenario_repeats_keep_slot(void) {
    struct sim m;
    sim_reset(&m);
    sim_report(&m, GI_BIT(GI_XBOX), 100, WINDOW);
    for (int i = 0; i < 50; i++) sim_report(&m, GI_BIT(GI_XBOX), 200 + i * 100, WINDOW);
    CHECK_EQ(m.closed, 0);
    /* and silence by itself never closes an XInput slot */
    CHECK_EQ(pad_silence_closes(GC_KIND_XINPUT), 0);
    CHECK_EQ(pad_silence_closes(GC_KIND_GIP), 0);
    CHECK_EQ(pad_silence_closes(GC_KIND_SWITCH), 1);
    CHECK_EQ(pad_silence_closes(GC_KIND_DS4), 1);
    /* liveness is about reads failing, not about new data */
    CHECK_EQ(pad_alive(0, 0), 1);
    CHECK_EQ(pad_alive(1, 0), 0);
    CHECK_EQ(pad_alive(0, 1), 0);
}

/* 7. The console turned the pad off with a button held: the next press makes a new
 *    pad, and the flag does not survive that press. */
static void scenario_wait_release(void) {
    struct sim m;
    sim_reset(&m);
    m.wait_release = 1;
    sim_report(&m, GI_BIT(GI_XBOX), 100, WINDOW);      /* still held: nothing */
    CHECK_EQ(m.made, 0);
    sim_report(&m, 0, 200, WINDOW);                    /* released */
    CHECK_EQ(m.made, 0);
    CHECK_EQ(m.wait_release, 0);
    sim_report(&m, GI_BIT(GI_XBOX), 300, WINDOW);      /* a real press */
    CHECK_EQ(m.made, 1);
}

/* 8. A dialog flag that stuck does not block for ever: the pad it belongs to ages out
 *    of the 15 s window and creation goes ahead. */
static void scenario_dialog_not_forever(void) {
    CHECK_EQ(pad_dialog_open(0x1234, 1000, 1000 + PAD_DIALOG_MS - 1), 1);
    CHECK_EQ(pad_dialog_open(0x1234, 1000, 1000 + PAD_DIALOG_MS), 0);
    /* and a slot with no pad never holds anybody */
    CHECK_EQ(pad_dialog_open(-1, 0, 5000), 0);
    CHECK_EQ(pad_dialog_open(0x1234, 0, 5000), 0);
}

/* 9. Every silent exit from maybe_create_pad has a reason to print, and the line is
 *    throttled to one a second. */
static void scenario_every_exit_is_named(void) {
    int clear = 0;
    const char *r[7];
    r[0] = pad_block_reason(1, GI_BIT(GI_XBOX), MASK_XINPUT, 0, 0, 0, 100, 0, 0, &clear);
    r[1] = pad_block_reason(0, GI_BIT(GI_A), MASK_XINPUT, 0, 0, 0, 100, 0, 0, &clear);
    r[2] = pad_block_reason(0, GI_BIT(GI_XBOX), MASK_XINPUT, 1, 0, 0, 100, 0, 0, &clear);
    r[3] = pad_block_reason(0, GI_BIT(GI_XBOX), MASK_XINPUT, 0, 0, 1, 100, 0, 0, &clear);
    r[4] = pad_block_reason(0, GI_BIT(GI_XBOX), MASK_XINPUT, 0, 0, 0, 100, 500, 0, &clear);
    r[5] = pad_block_reason(0, GI_BIT(GI_XBOX), MASK_XINPUT, 0, 0, 0, 5000, 0, 1, &clear);
    r[6] = pad_block_reason(0, GI_BIT(GI_XBOX), MASK_XINPUT, 0, 0, 0, 5000, 0, 0, &clear);
    for (int i = 0; i < 6; i++) CHECK(r[i] != 0);
    CHECK(r[6] == 0);                                  /* this one goes ahead */
    CHECK_STR(r[0], "wait_release");
    CHECK_STR(r[1], "no button");
    CHECK_STR(r[2], "lost");
    CHECK_STR(r[3], "in console");
    CHECK_STR(r[4], "retry");
    CHECK_STR(r[5], "dialog");
    /* throttle: first time, then not for a second */
    CHECK_EQ(pad_should_log(0, 5000), 1);
    CHECK_EQ(pad_should_log(4400, 5000), 0);
    CHECK_EQ(pad_should_log(4000, 5000), 1);
}

/* XInput is recognised by its id: there is nothing to prove, so there is no trial
 * window at all. Ten seconds of silence keep the slot exactly where it is. */
static void scenario_xinput_has_no_trial(void) {
    struct sim m;
    CHECK_EQ(pad_trial_applies(GC_KIND_XINPUT), 0);
    CHECK_EQ(pad_trial_applies(GC_KIND_GIP), 0);
    CHECK_EQ(pad_trial_applies(GC_KIND_SWITCH), 0);
    CHECK_EQ(pad_trial_applies(GC_KIND_HID), 0);
    CHECK_EQ(pad_trial_applies(GC_KIND_DS4), 1);      /* only the DS4 guess needs proof */

    sim_reset(&m);
    long t = 0;
    for (int i = 0; i < 100; i++) {                  /* ten seconds, nothing arrives */
        t += 100;
        CHECK_EQ(pad_alive(0, 0), 1);                /* reads are fine: the device is here */
    }
    CHECK_EQ(m.closed, 0);
    CHECK_EQ(m.blacklisted, 0);
    /* and when the pad finally speaks, the press makes it — no leftover timer */
    sim_report(&m, GI_BIT(GI_XBOX), t + 10, 0);
    CHECK_EQ(m.made, 1);
    CHECK_EQ(m.closed, 0);
}

/* The DualShock 4 trial stays as it was: a device that never answers is handed back,
 * but not remembered — only a wrong FORMAT is. */
static void scenario_ds4_trial(void) {
    long w = DS4_TRIAL_MS;
    CHECK_EQ(pad_trial_verdict(0, 0, w + 1, w), PAD_TRIAL_SILENT);
    CHECK_EQ(pad_may_blacklist(PAD_TRIAL_SILENT), 0);       /* silence: try again later */
    CHECK_EQ(pad_trial_verdict(0, 1, w + 1, w), PAD_TRIAL_FORMAT);
    CHECK_EQ(pad_may_blacklist(PAD_TRIAL_FORMAT), 1);       /* wrong format: remember */
    CHECK_EQ(pad_trial_verdict(1, 1, w + 1, w), PAD_TRIAL_OK);
    CHECK_EQ(pad_trial_verdict(0, 0, w - 1, w), PAD_TRIAL_WAIT);
}

/* A HID pad and an XInput pad side by side: two slots, each with its own state, and
 * the console dialog is the only thing that serialises them. */
static void scenario_hid_and_xinput_together(void) {
    struct sim hid, xi;
    sim_reset(&hid);
    sim_reset(&xi);
    sim_report_mask(&hid, 0xffffffffu, GI_BIT(GI_A), 1000, 0);   /* HID: any button */
    CHECK_EQ(hid.made, 1);
    CHECK_EQ(xi.made, 0);
    /* The dialog may still be up, so the second pad waits — for at most 15 s. */
    CHECK_EQ(pad_dialog_open(hid.pad, hid.made_at, 2000), 1);
    CHECK_EQ(pad_dialog_open(hid.pad, hid.made_at, 1000 + PAD_DIALOG_MS), 0);
    sim_report(&xi, GI_BIT(GI_XBOX), 1000 + PAD_DIALOG_MS, 0);
    CHECK_EQ(xi.made, 1);
    CHECK_EQ(hid.made, 1);                          /* the first slot is untouched */
    CHECK_EQ(hid.closed, 0);
    CHECK_EQ(xi.closed, 0);
}

/* A HID pad sends on change: a quiet slot is not a dead one. If this flag ever flips
 * for HID, pressing nothing closes the slot every 5 s. */
static void scenario_hid_is_not_closed_for_silence(void) {
    CHECK_EQ(pad_silence_closes(GC_KIND_HID), 0);
    CHECK_EQ(pad_silence_closes(GC_KIND_XINPUT), 0);
    CHECK_EQ(pad_silence_closes(GC_KIND_SWITCH), 1);
    CHECK_EQ(pad_silence_closes(GC_KIND_DS4), 1);
}

/* A read that is armed stays armed however long it waits: a pad that sends only on change
 * completes it on the next press, and that press is the report. The D-input run on the
 * console showed what the old one-second stop-and-rearm did — `read re-armed after
 * 1001 ms` every second, `arms 7 failed 6`, two reports in the first second, none after
 * — while the user pressed every button and the pad stayed dead. */
static void scenario_armed_read_is_left_alone(void) {
    /* The settle gate is the only thing that holds an arming back, and only after a
     * stop: a START that answers EBUSY in the same pass as the stop answers EBUSY on
     * every pass. */
    CHECK_EQ(read_may_arm(0, 100000), 1);                        /* never stopped: arm */
    CHECK_EQ(read_may_arm(100000, 100000), 0);                   /* the stop, same ms */
    CHECK_EQ(read_may_arm(100000, 100000 + READ_SETTLE_MS - 1), 0);
    CHECK_EQ(read_may_arm(100000, 100000 + READ_SETTLE_MS), 1);   /* settle over: arm */
    /* a long wait is not a dead transfer: nothing here turns age into a stop */
    CHECK_EQ(read_may_arm(0, 100000 + 60 * 1000), 1);
    /* An unarmed slot does not wait for a settle. */
    CHECK_EQ(read_may_arm(0, 5), 1);
}

/* Only a START that returned 0 gave us a transfer, so only then is a completion the
 * answer to our own packet. On the console the XInput start packet reported
 * `-> 0 (errno 16)` and never left the host: the completion belonged to the transfer
 * the kernel had kept, and the write took it as its own. */
static void scenario_a_write_needs_its_own_transfer(void) {
    CHECK_EQ(write_owns_completion(1), 1);
    CHECK_EQ(write_owns_completion(0), 0);
    /* a refused START hands out no transfer either */
    CHECK_EQ(read_arm_took(0), 1);
    CHECK_EQ(read_arm_took(-1), 0);
    CHECK_EQ(read_arm_took(-2), 0);
}

/* The DualShock 4 kind is guessed from the interface, so the pad may not exist until the
 * format is proved: on the console a pad was made at 18:18:54 and `not a DS4 (format)`
 * came four seconds later — in between, the console got a pad whose reports we threw
 * away, which is what "random inputs" looked like. */
static void scenario_ds4_needs_the_format_first(void) {
    uint32_t mask = 0xffffffffu;
    int clear = 0;
    const char *why;

    /* trial running, a button is pressed: still no pad */
    why = pad_block_reason(0, GI_BIT(GI_A), mask, 0, 1, 0, 1000, 0, 0, &clear);
    CHECK(why != 0);
    CHECK_STR(why, "format not confirmed");

    /* format proved (trial cleared), same press: nothing in the way */
    why = pad_block_reason(0, GI_BIT(GI_A), mask, 0, 0, 0, 1000, 0, 0, &clear);
    CHECK(why == 0);

    /* the other kinds are unaffected by the trial flag */
    CHECK(pad_block_reason(0, GI_BIT(GI_A), mask, 0, 0, 0, 1000, 0, 0, &clear) == 0);
    CHECK_STR(pad_block_reason(0, 0, mask, 0, 0, 0, 1000, 0, 0, &clear), "no button");

    /* and through the simulator main.c uses: no pad while the trial is on */
    struct sim m;
    sim_reset(&m);
    m.trial = 1;
    sim_report_mask(&m, MASK_XINPUT, GI_BIT(GI_XBOX), 1000, 2000);
    CHECK_EQ(m.made, 0);
    CHECK_EQ(m.blocked, 1);
    m.trial = 0;
    sim_report_mask(&m, MASK_XINPUT, GI_BIT(GI_XBOX), 1000, 0);
    CHECK_EQ(m.made, 1);
}

/* A descriptor that did not parse, or parsed without an X axis, is a bad read: the HID
 * slot got 145 bytes with garbage inside and a map of hat + triggers only. */
static void scenario_truncated_descriptor_is_reread(void) {
    CHECK_EQ(hid_desc_needs_reread(1, 1), 0);   /* parsed, X present: use it */
    CHECK_EQ(hid_desc_needs_reread(1, 0), 1);   /* parsed, no X: read again */
    CHECK_EQ(hid_desc_needs_reread(0, 1), 1);   /* did not parse at all */
}

/* A pad that describes itself must never go through the DualShock trial: the trial
 * claims the interface and the read endpoint then answers EBUSY (arms 5, failed 20). */
static void scenario_self_described_pad_skips_the_trial(void) {
    CHECK_EQ(pad_hid_beats_ds4(GC_KIND_DS4, 0), 1);     /* DS4 by interface, gamepad found */
    CHECK_EQ(pad_hid_beats_ds4(GC_KIND_DS4, -1), 0);    /* nothing found: keep the trial */
    CHECK_EQ(pad_hid_beats_ds4(GC_KIND_XINPUT, 0), 0);  /* the others are decided already */
    CHECK_EQ(pad_hid_beats_ds4(GC_KIND_SWITCH, 0), 0);
    CHECK_EQ(pad_hid_beats_ds4(GC_KIND_HID, 0), 0);
}

/* The scan walks the bus every couple of seconds. A node refused three times in a row is
 * left alone for 15 s — the whole answer to the empty adapter's log spam, and it knows
 * nothing about the device: only the path (main.c keeps the per-path counter). */
static void scenario_node_backoff(void) {
    const long t0 = 1000000;
    int fails = 0;
    long at = 0;

    CHECK_EQ(node_backoff_active(fails, at, t0), 0);       /* fresh node: touched */
    fails = node_failed_again(fails);                      /* 1st refusal */
    CHECK_EQ(fails, 1);
    fails = node_failed_again(fails);                      /* 2nd */
    CHECK_EQ(fails, 2);
    CHECK_EQ(node_backoff_active(fails, at, t0), 0);        /* two is not a window yet */

    fails = node_failed_again(fails);                      /* 3rd: the window starts here */
    at = t0;
    CHECK_EQ(fails, NODE_BACKOFF_FAILS);
    CHECK_EQ(node_backoff_active(fails, at, t0), 1);
    CHECK_EQ(node_backoff_active(fails, at, t0 + NODE_BACKOFF_MS - 1), 1);
    /* The fourth attempt is not before the window is over. */
    CHECK_EQ(node_backoff_active(fails, at, t0 + NODE_BACKOFF_MS), 0);

    /* A refusal after the window starts a fresh one, and the count does not run away. */
    fails = node_failed_again(fails);
    CHECK_EQ(fails, NODE_BACKOFF_FAILS);
    CHECK_EQ(node_failed_again(99), NODE_BACKOFF_FAILS);

    /* The first success drops everything: the node is touched at once. */
    CHECK_EQ(node_backoff_active(0, 0, t0), 0);
    /* And a window is never open on a node that never failed. */
    CHECK_EQ(node_backoff_active(0, t0, t0), 0);
}

int main(void) {
    scenario_hid_is_not_closed_for_silence();
    scenario_self_described_pad_skips_the_trial();
    scenario_node_backoff();
    scenario_truncated_descriptor_is_reread();
    scenario_ds4_needs_the_format_first();
    scenario_armed_read_is_left_alone();
    scenario_a_write_needs_its_own_transfer();
    scenario_xinput_has_no_trial();
    scenario_ds4_trial();
    scenario_hid_and_xinput_together();
    scenario_report_inside_window();
    scenario_report_after_window();
    scenario_silent_three_cycles();
    scenario_reopen_fails();
    scenario_one_pad_per_press();
    scenario_repeats_keep_slot();
    scenario_wait_release();
    scenario_dialog_not_forever();
    scenario_every_exit_is_named();
    if (fails) { printf("test_slot: %d check(s) failed\n", fails); return 1; }
    printf("test_slot: all checks passed\n");
    return 0;
}
