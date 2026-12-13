/* SPDX-License-Identifier: GPL-3.0-or-later
 * Slot lifecycle rules (src/pad_rules.h), scenario by scenario.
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

#define MASK_XBOX   GI_BIT(GI_XBOX)
#define MASK_XINPUT (GI_BIT(GI_XBOX) | GI_BIT(GI_MENU))

struct sim {
    int pad, wait_release, lost, swallow_guide;
    long made_at, retry_at;
    int made;
};

static void sim_reset(struct sim *m) {
    memset(m, 0, sizeof *m);
    m->pad = -1;
}

static void sim_press(struct sim *m, uint32_t mask, uint32_t buttons, long now, int dialog_open) {
    if (m->pad >= 0) return;
    int clear = 0;
    const char *why = pad_block_reason(m->wait_release, buttons, mask, m->lost, 0,
                                       now, m->retry_at, dialog_open, &clear);
    if (clear) m->wait_release = 0;
    if (why) return;
    m->pad = 0x1234;
    m->made_at = now;
    m->swallow_guide = pad_swallow_guide(buttons);
    m->made++;
}

static void scenario_wake_triggers_and_swallow(void) {
    struct sim m;

    /* Switch / HID with Guide: only Xbox makes the pad, and Xbox press is swallowed. */
    sim_reset(&m);
    sim_press(&m, MASK_XBOX, GI_BIT(GI_A), 1000, 0);
    CHECK_EQ(m.made, 0);
    sim_press(&m, MASK_XBOX, GI_BIT(GI_XBOX), 1100, 0);
    CHECK_EQ(m.made, 1);
    CHECK_EQ(m.swallow_guide, 1);

    /* XInput woken by Start: pad is made, and Guide is NOT swallowed (first real Xbox works). */
    sim_reset(&m);
    sim_press(&m, MASK_XINPUT, GI_BIT(GI_MENU), 1000, 0);
    CHECK_EQ(m.made, 1);
    CHECK_EQ(m.swallow_guide, 0);

    /* Unknown HID without Guide (any button): A makes pad, Guide is NOT swallowed. */
    sim_reset(&m);
    sim_press(&m, 0xffffffffu, GI_BIT(GI_A), 1000, 0);
    CHECK_EQ(m.made, 1);
    CHECK_EQ(m.swallow_guide, 0);
}

static void scenario_signout_and_turnoff_wait_release(void) {
    struct sim m;
    sim_reset(&m);
    m.wait_release = 1;

    /* Held Cross/A from confirming sign-out or menu turn-off must not make a pad,
     * even if the pad uses any-button mask. */
    sim_press(&m, 0xffffffffu, GI_BIT(GI_A), 100, 0);
    CHECK_EQ(m.made, 0);
    CHECK_EQ(m.wait_release, 1);

    /* Neutral report clears wait_release without creating a pad. */
    sim_press(&m, 0xffffffffu, 0, 200, 0);
    CHECK_EQ(m.made, 0);
    CHECK_EQ(m.wait_release, 0);

    /* Next real Xbox press creates the pad. */
    sim_press(&m, MASK_XBOX, GI_BIT(GI_XBOX), 300, 0);
    CHECK_EQ(m.made, 1);
}

static void scenario_dialog_and_block_reasons(void) {
    int clear = 0;
    CHECK_EQ(pad_dialog_open(0x1234, -1, 1000, 1000 + PAD_DIALOG_MS - 1), 1);
    CHECK_EQ(pad_dialog_open(0x1234, -1, 1000, 1000 + PAD_DIALOG_MS), 0);
    /* Once the console assigns a user to the pad, the picker dialog is already closed. */
    CHECK_EQ(pad_dialog_open(0x1234, 0x10000001, 1000, 3000), 0);
    CHECK_EQ(pad_dialog_open(-1, -1, 1000, 2000), 0);
    CHECK_EQ(pad_dialog_open(0x1234, -1, 0, 2000), 0);

    CHECK_STR(pad_block_reason(1, GI_BIT(GI_XBOX), MASK_XBOX, 0, 0, 100, 0, 0, &clear), "wait_release");
    CHECK_STR(pad_block_reason(0, GI_BIT(GI_A),    MASK_XBOX, 0, 0, 100, 0, 0, &clear), "no button");
    CHECK_STR(pad_block_reason(0, GI_BIT(GI_XBOX), MASK_XBOX, 1, 0, 100, 0, 0, &clear), "lost");
    CHECK_STR(pad_block_reason(0, GI_BIT(GI_XBOX), MASK_XBOX, 0, 1, 100, 0, 0, &clear), "in console");
    CHECK_STR(pad_block_reason(0, GI_BIT(GI_XBOX), MASK_XBOX, 0, 0, 100, 500, 0, &clear), "retry");
    CHECK_STR(pad_block_reason(0, GI_BIT(GI_XBOX), MASK_XBOX, 0, 0, 100, 0, 1, &clear), "dialog");
    CHECK(pad_block_reason(0, GI_BIT(GI_XBOX), MASK_XBOX, 0, 0, 100, 0, 0, &clear) == 0);
}

static void scenario_silence_and_neutralization(void) {
    /* Continuous streams close after 5 s and neutralize stuck inputs after 500 ms. */
    CHECK_EQ(pad_silence_closes(GC_KIND_SWITCH), 1);
    CHECK_EQ(pad_silence_closes(GC_KIND_DS4), 1);
    CHECK_EQ(pad_silence_closes(GC_KIND_XINPUT), 0);
    CHECK_EQ(pad_silence_closes(GC_KIND_GIP), 0);
    CHECK_EQ(pad_silence_closes(GC_KIND_HID), 0);

    CHECK_EQ(pad_should_neutralize(GC_KIND_SWITCH, 1000, 1499), 0);
    CHECK_EQ(pad_should_neutralize(GC_KIND_SWITCH, 1000, 1500), 1);
    CHECK_EQ(pad_should_neutralize(GC_KIND_DS4, 1000, 1500), 1);
    /* Change-only / wake protocols must NEVER neutralize steady held inputs on silence. */
    CHECK_EQ(pad_should_neutralize(GC_KIND_GIP, 1000, 5000), 0);
    CHECK_EQ(pad_should_neutralize(GC_KIND_XINPUT, 1000, 5000), 0);
    CHECK_EQ(pad_should_neutralize(GC_KIND_HID, 1000, 5000), 0);
}

static void scenario_read_settle(void) {
    CHECK_EQ(read_may_arm(0, 100000), 1);
    CHECK_EQ(read_may_arm(100000, 100000), 0);
    CHECK_EQ(read_may_arm(100000, 100000 + READ_SETTLE_MS - 1), 0);
    CHECK_EQ(read_may_arm(100000, 100000 + READ_SETTLE_MS), 1);
}

static void scenario_node_backoff_and_mode_switch(void) {
    const long t0 = 1000000;
    const long mtime_idle = 1700000001;
    const long mtime_xmode = 1700000005;
    int fails_n = 0;

    CHECK_EQ(node_backoff_active(0, 0, 0, mtime_idle, t0), 0);
    fails_n = node_failed_again(fails_n);
    fails_n = node_failed_again(fails_n);
    CHECK_EQ(node_backoff_active(fails_n, t0, mtime_idle, mtime_idle, t0), 0);
    fails_n = node_failed_again(fails_n);
    CHECK_EQ(fails_n, NODE_BACKOFF_FAILS);
    CHECK_EQ(node_backoff_active(fails_n, t0, mtime_idle, mtime_idle, t0 + NODE_BACKOFF_MS - 1), 1);
    CHECK_EQ(node_backoff_active(fails_n, t0, mtime_idle, mtime_idle, t0 + NODE_BACKOFF_MS), 0);

    /* Mode switch or pad wake changes ugen mtime: backoff clears immediately! */
    CHECK_EQ(node_backoff_active(fails_n, t0, mtime_idle, mtime_xmode, t0 + 100), 0);
    CHECK_EQ(node_failed_again(99), NODE_BACKOFF_FAILS);
}

static void scenario_rate_meter(void) {
    struct rate_meter r;
    memset(&r, 0, sizeof r);

    /* 500 Hz stream (1 report every 2 ms for 1 s). */
    for (int i = 0; i < 500; i++)
        rate_meter_on_report(&r, 1000 + i * 2);
    CHECK_EQ(r.hz, 0);
    rate_meter_on_report(&r, 2000);
    CHECK_EQ(r.hz, 500);

    /* Stream goes quiet: 1 report left in the 2000..3000 window, then 0 after 4000. */
    rate_meter_tick(&r, 2500);
    CHECK_EQ(r.hz, 500);
    rate_meter_tick(&r, 3000);
    CHECK_EQ(r.hz, 1);
    rate_meter_tick(&r, 4000);
    CHECK_EQ(r.hz, 0);

    /* Long silence jump resets rate to 0 without divide-by-zero. */
    rate_meter_on_report(&r, 10000);
    rate_meter_tick(&r, 15000);
    CHECK_EQ(r.hz, 0);
}

int main(void) {
    scenario_wake_triggers_and_swallow();
    scenario_signout_and_turnoff_wait_release();
    scenario_dialog_and_block_reasons();
    scenario_silence_and_neutralization();
    scenario_read_settle();
    scenario_node_backoff_and_mode_switch();
    scenario_rate_meter();
    if (fails) { printf("test_slot: %d check(s) failed\n", fails); return 1; }
    printf("test_slot: all checks passed\n");
    return 0;
}
