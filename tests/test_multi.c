/* SPDX-License-Identifier: GPL-3.0-or-later
 * 4-controller concurrent simulation: verifies slot isolation, fast sequential
 * pad creation once user is assigned, per-slot profiles, rate meters, and
 * single-slot sign-out without disturbing the other 3 slots.
 */
#include <stdio.h>
#include <string.h>

#include "gc_types.h"
#include "input.h"
#include "pad_rules.h"
#include "xinput_pad.h"
#include "ds4_pad.h"
#include "hid_pad.h"
#include "mapper.h"

static int fails;
#define CHECK(c) do { if (!(c)) { printf("  FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)
#define CHECK_EQ(a, b) do { long _a = (long)(a), _b = (long)(b); \
    if (_a != _b) { printf("  FAIL %s:%d: %s == %s (%ld != %ld)\n", __FILE__, __LINE__, #a, #b, _a, _b); fails++; } } while (0)
#define CHECK_STR(a, b) do { const char *_a = (a), *_b = (b); \
    if (!_a || !_b || strcmp(_a, _b)) { printf("  FAIL %s:%d: %s == %s (\"%s\" != \"%s\")\n", \
        __FILE__, __LINE__, #a, #b, _a ? _a : "(null)", _b ? _b : "(null)"); fails++; } } while (0)

struct multi_slot {
    int used;
    unsigned kind;
    int pad;
    int32_t user;
    long made_at;
    int wait_release;
    int swallow_guide;
    struct gc_input in;
    struct gc_profile map;
    struct gc_combo combo;
    struct rate_meter rate;
    struct hid_pad hid;
};

static struct multi_slot g[4];

static int any_dialog_open(long now) {
    for (int i = 0; i < 4; i++)
        if (g[i].used && pad_dialog_open(g[i].pad, g[i].user, g[i].made_at, now))
            return 1;
    return 0;
}

static const char *try_create(int idx, uint32_t mask, uint32_t buttons, long now) {
    struct multi_slot *s = &g[idx];
    int clear = 0;
    const char *why = pad_block_reason(s->wait_release, buttons, mask, 0, 0,
                                       now, 0, any_dialog_open(now), &clear);
    if (clear) s->wait_release = 0;
    if (why) return why;
    s->pad = 0x100 + idx;
    s->user = -1;
    s->made_at = now;
    s->swallow_guide = pad_swallow_guide(buttons);
    return 0;
}

static void init_slots(void) {
    static const uint8_t stadia_desc[] = {
        0x05, 0x01, 0x09, 0x05, 0xa1, 0x01, 0x85, 0x03,
        0x05, 0x01, 0x09, 0x39, 0x15, 0x00, 0x25, 0x07, 0x75, 0x04, 0x95, 0x01, 0x81, 0x42,
        0x75, 0x04, 0x95, 0x01, 0x81, 0x01,
        0x05, 0x09,
        0x09, 14, 0x09, 15, 0x09, 13, 0x09, 12, 0x09, 9, 0x09, 8, 0x09, 7, 0x09, 11,
        0x09, 10, 0x09, 6, 0x09, 5, 0x09, 4, 0x09, 3, 0x09, 2, 0x09, 1,
        0x15, 0x00, 0x25, 0x01, 0x75, 0x01, 0x95, 15, 0x81, 0x02,
        0x75, 0x01, 0x95, 0x01, 0x81, 0x01,
        0x05, 0x01, 0x09, 0x30, 0x09, 0x31, 0x09, 0x32, 0x09, 0x35,
        0x15, 0x01, 0x26, 0xff, 0x00, 0x75, 0x08, 0x95, 0x04, 0x81, 0x02,
        0x05, 0x02, 0x09, 0xc5, 0x09, 0xc4,
        0x15, 0x00, 0x26, 0xff, 0x00, 0x75, 0x08, 0x95, 0x02, 0x81, 0x02,
        0xc0
    };
    memset(g, 0, sizeof g);
    unsigned kinds[4] = { GC_KIND_XINPUT, GC_KIND_DS4, GC_KIND_HID, GC_KIND_GIP };
    for (int i = 0; i < 4; i++) {
        g[i].used = 1;
        g[i].kind = kinds[i];
        g[i].pad = -1;
        g[i].user = -1;
        mapper_defaults(&g[i].map);
    }
    CHECK_EQ(hid_parse_descriptor(stadia_desc, sizeof stadia_desc, 0x18d1, 0x9400, &g[2].hid), 1);
    /* Distinct output mapping for GI_A on each of the 4 slots. */
    g[0].map.map[GI_A] = GO_CROSS;
    g[1].map.map[GI_A] = GO_CIRCLE;
    g[2].map.map[GI_A] = GO_SQUARE;
    g[3].map.map[GI_A] = GO_TRIANGLE;
}

static void scenario_four_pads_lifecycle_and_isolation(void) {
    init_slots();

    /* Slot 0 wakes at t=1000. Slot 1 is blocked while slot 0's user dialog is open. */
    CHECK(try_create(0, GI_BIT(GI_XBOX) | GI_BIT(GI_MENU), GI_BIT(GI_XBOX), 1000) == 0);
    CHECK_EQ(g[0].pad, 0x100);
    CHECK_STR(try_create(1, GI_BIT(GI_XBOX), GI_BIT(GI_XBOX), 2000), "dialog");
    CHECK_EQ(g[1].pad, -1);

    /* Console assigns user to slot 0 at t=3000 -> slot 1 connects immediately at t=3100. */
    g[0].user = 0x1001;
    CHECK(try_create(1, GI_BIT(GI_XBOX), GI_BIT(GI_XBOX), 3100) == 0);
    CHECK_EQ(g[1].pad, 0x101);
    g[1].user = 0x1002;

    /* Slot 2 (HID) and Slot 3 (GIP) follow immediately once previous user is set. */
    CHECK(try_create(2, 0xffffffffu, GI_BIT(GI_A), 5000) == 0);
    CHECK_EQ(g[2].swallow_guide, 0);
    g[2].user = 0x1003;
    CHECK(try_create(3, GI_BIT(GI_XBOX), GI_BIT(GI_XBOX), 7000) == 0);
    g[3].user = 0x1004;

    /* Feed real protocol packets to slots 0, 1, 2 and manual GIP input to slot 3. */
    uint8_t xrep[20] = { 0x00, 0x14, 0x00, 0x10 }; /* XInput A = bit 4 of byte 3 */
    uint8_t drep[64];
    memset(drep, 0, sizeof drep);
    drep[0] = 0x01; drep[1] = drep[2] = drep[3] = drep[4] = 128; drep[5] = 0x28; /* DS4 Cross(A)=0x20 + neutral hat 8 */
    uint8_t hrep[10] = { 0x03, 0x08, 0x00, 0x40, 0x80, 0x80, 0x80, 0x80, 0x00, 0x00 }; /* Stadia A = 0x40 in byte 3 */

    CHECK_EQ(xinput_handle_packet(xrep, sizeof xrep, &g[0].in), 1);
    CHECK_EQ(ds4_handle_packet(drep, sizeof drep, &g[1].in), 1);
    CHECK_EQ(hid_decode(&g[2].hid, hrep, sizeof hrep, &g[2].in), 1);
    memset(&g[3].in, 0, sizeof g[3].in);
    g[3].in.lx = g[3].in.ly = g[3].in.rx = g[3].in.ry = 128;
    g[3].in.buttons = GI_BIT(GI_A);

    uint32_t want[4] = {
        SCE_PAD_BUTTON_CROSS, SCE_PAD_BUTTON_CIRCLE,
        SCE_PAD_BUTTON_SQUARE, SCE_PAD_BUTTON_TRIANGLE
    };
    for (int i = 0; i < 4; i++) {
        ScePadData out;
        mapper_apply(&g[i].map, &g[i].in, &g[i].combo, 8000, &out);
        CHECK_EQ(out.buttons, want[i]);
    }

    /* Independent report rates across all 4 slots simultaneously. */
    for (long t = 10000; t <= 11000; t += 2) {
        rate_meter_on_report(&g[0].rate, t);                     /* 500 Hz */
        if ((t - 10000) % 4 == 0) rate_meter_on_report(&g[1].rate, t); /* 250 Hz */
        if ((t - 10000) % 8 == 0) rate_meter_on_report(&g[2].rate, t); /* 125 Hz */
        rate_meter_tick(&g[3].rate, t);                          /* 0 Hz (quiet GIP) */
    }
    CHECK_EQ(g[0].rate.hz, 500);
    CHECK_EQ(g[1].rate.hz, 250);
    CHECK_EQ(g[2].rate.hz, 125);
    CHECK_EQ(g[3].rate.hz, 0);

    /* Sign-out on slot 1 must not disturb slots 0, 2, 3. */
    g[1].pad = -1;
    g[1].user = -1;
    g[1].wait_release = 1;
    CHECK_EQ(g[0].pad, 0x100);
    CHECK_EQ(g[2].pad, 0x102);
    CHECK_EQ(g[3].pad, 0x103);
    CHECK_STR(try_create(1, GI_BIT(GI_XBOX), GI_BIT(GI_XBOX), 12000), "wait_release");
    CHECK_STR(try_create(1, GI_BIT(GI_XBOX), 0, 12100), "no button");
    CHECK_EQ(g[1].wait_release, 0);
    CHECK(try_create(1, GI_BIT(GI_XBOX), GI_BIT(GI_XBOX), 12200) == 0);
    CHECK_EQ(g[1].pad, 0x101);
}

int main(void) {
    scenario_four_pads_lifecycle_and_isolation();
    if (fails) { printf("test_multi: %d check(s) failed\n", fails); return 1; }
    printf("test_multi: all checks passed\n");
    return 0;
}
