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
};

static void sim_reset(struct sim *m) {
    memset(m, 0, sizeof *m);
    m->pad = -1;
}

/* One pass of "a report arrived": trial verdict, then maybe_create_pad. */
static void sim_report(struct sim *m, uint32_t buttons, long now, long trial_until) {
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
    const char *why = pad_block_reason(m->wait_release, buttons, MASK_XINPUT, m->lost, 0, now,
                                       m->retry_at, pad_dialog_open(m->pad, m->made_at, now),
                                       &clear);
    if (clear) m->wait_release = 0;
    if (why) { if (pad_should_log(m->why_at, now)) m->why_at = now; return; }
    m->pad = 0x1234;
    m->made_at = now;
    m->made++;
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
    r[0] = pad_block_reason(1, GI_BIT(GI_XBOX), MASK_XINPUT, 0, 0, 100, 0, 0, &clear);
    r[1] = pad_block_reason(0, GI_BIT(GI_A), MASK_XINPUT, 0, 0, 100, 0, 0, &clear);
    r[2] = pad_block_reason(0, GI_BIT(GI_XBOX), MASK_XINPUT, 1, 0, 100, 0, 0, &clear);
    r[3] = pad_block_reason(0, GI_BIT(GI_XBOX), MASK_XINPUT, 0, 1, 100, 0, 0, &clear);
    r[4] = pad_block_reason(0, GI_BIT(GI_XBOX), MASK_XINPUT, 0, 0, 100, 500, 0, &clear);
    r[5] = pad_block_reason(0, GI_BIT(GI_XBOX), MASK_XINPUT, 0, 0, 5000, 0, 1, &clear);
    r[6] = pad_block_reason(0, GI_BIT(GI_XBOX), MASK_XINPUT, 0, 0, 5000, 0, 0, &clear);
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

int main(void) {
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
