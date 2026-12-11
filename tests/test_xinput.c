/* SPDX-License-Identifier: GPL-3.0-or-later
 * XInput report parser (src/xinput_pad.c), on the host.
 *
 * Layout (see the comment at the top of src/xinput_pad.c):
 *   2  d-pad up 0x01, down 0x02, left 0x04, right 0x08,
 *      start 0x10, back 0x20, L3 0x40, R3 0x80
 *   3  LB 0x01, RB 0x02, guide 0x04, A 0x10, B 0x20, X 0x40, Y 0x80
 *   4  LT, 5 RT, 6-13 sticks as int16 LE, Y inverted for the PlayStation view.
 */
#include <stdio.h>
#include <string.h>

#include "xinput_pad.h"
#include "ds4_pad.h"

static int fails;
#define CHECK(c) do { if (!(c)) { printf("  FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)
#define CHECK_EQ(a, b) do { long _a = (long)(a), _b = (long)(b); \
    if (_a != _b) { printf("  FAIL %s:%d: %s == %s (%ld != %ld)\n", __FILE__, __LINE__, #a, #b, _a, _b); fails++; } } while (0)

/* A neutral report: id 0, length 0x14, everything released, sticks centred. */
static void neutral(uint8_t b[20]) {
    memset(b, 0, 20);
    b[0] = 0x00;
    b[1] = 0x14;
}

static void ax(uint8_t *p, int v) {
    p[0] = (uint8_t)(v & 0xff);
    p[1] = (uint8_t)((v >> 8) & 0xff);
}

static void test_buttons(void) {
    static const struct { int byte, bit; int btn; const char *name; } t[] = {
        { 3, 0x01, GI_LB, "LB" }, { 3, 0x02, GI_RB, "RB" },
        { 3, 0x04, GI_XBOX, "guide" }, { 3, 0x10, GI_A, "A" },
        { 3, 0x20, GI_B, "B" }, { 3, 0x40, GI_X, "X" }, { 3, 0x80, GI_Y, "Y" },
        { 2, 0x10, GI_MENU, "start" }, { 2, 0x20, GI_VIEW, "back" },
        { 2, 0x40, GI_LS, "L3" }, { 2, 0x80, GI_RS, "R3" },
    };
    for (unsigned i = 0; i < sizeof t / sizeof t[0]; i++) {
        uint8_t b[20];
        struct gc_input in;
        neutral(b);
        b[t[i].byte] = (uint8_t)t[i].bit;
        memset(&in, 0, sizeof in);
        CHECK_EQ(xinput_handle_packet(b, 20, &in), 1);
        CHECK(in.buttons == GI_BIT(t[i].btn));
        if (in.buttons != GI_BIT(t[i].btn)) printf("  (that was %s)\n", t[i].name);
    }
}

static void test_dpad(void) {
    /* The pad's bits are XInput's own; ours are different, so compare with GI_BIT. */
    static const struct { int bits; uint32_t ours; const char *name; } d[] = {
        { 0x01, GI_BIT(GI_UP), "up" },
        { 0x09, GI_BIT(GI_UP) | GI_BIT(GI_RIGHT), "up-right" },
        { 0x08, GI_BIT(GI_RIGHT), "right" },
        { 0x0a, GI_BIT(GI_DOWN) | GI_BIT(GI_RIGHT), "down-right" },
        { 0x02, GI_BIT(GI_DOWN), "down" },
        { 0x06, GI_BIT(GI_DOWN) | GI_BIT(GI_LEFT), "down-left" },
        { 0x04, GI_BIT(GI_LEFT), "left" },
        { 0x05, GI_BIT(GI_UP) | GI_BIT(GI_LEFT), "up-left" },
    };
    for (unsigned i = 0; i < sizeof d / sizeof d[0]; i++) {
        uint8_t b[20];
        struct gc_input in;
        neutral(b);
        b[2] = (uint8_t)d[i].bits;
        memset(&in, 0, sizeof in);
        CHECK_EQ(xinput_handle_packet(b, 20, &in), 1);
        CHECK_EQ(in.buttons, d[i].ours);
        if (in.buttons != (uint32_t)d[i].bits) printf("  (that was %s)\n", d[i].name);
    }
    /* "released" is 0x00 in a d-pad-only report: nothing pressed. */
    uint8_t b[20];
    struct gc_input in;
    neutral(b);
    memset(&in, 0, sizeof in);
    CHECK_EQ(xinput_handle_packet(b, 20, &in), 1);
    CHECK_EQ(in.buttons, 0);
}

static void test_triggers(void) {
    uint8_t b[20];
    struct gc_input in;
    neutral(b);
    b[4] = 0x00; b[5] = 0xff;
    memset(&in, 0, sizeof in);
    CHECK_EQ(xinput_handle_packet(b, 20, &in), 1);
    CHECK_EQ(in.lt, 0);
    CHECK_EQ(in.rt, 255);
    b[4] = 0x80; b[5] = 0x40;
    CHECK_EQ(xinput_handle_packet(b, 20, &in), 1);
    CHECK_EQ(in.lt, 128);
    CHECK_EQ(in.rt, 64);
}

static void test_sticks(void) {
    uint8_t b[20];
    struct gc_input in;
    neutral(b);                      /* 0,0,0,0 = centred in XInput */
    memset(&in, 0, sizeof in);
    CHECK_EQ(xinput_handle_packet(b, 20, &in), 1);
    CHECK_EQ(in.lx, 128);
    CHECK_EQ(in.rx, 128);
    /* Y is inverted: 0 means centred, so the PlayStation value is 127. */
    CHECK_EQ(in.ly, 127);
    CHECK_EQ(in.ry, 127);

    neutral(b);
    ax(b + 6, 32767); ax(b + 8, 32767); ax(b + 10, -32768); ax(b + 12, -32768);
    CHECK_EQ(xinput_handle_packet(b, 20, &in), 1);
    CHECK_EQ(in.lx, 255);
    CHECK_EQ(in.ly, 0);              /* XInput up positive -> our up is 0 */
    CHECK_EQ(in.rx, 0);
    CHECK_EQ(in.ry, 255);            /* XInput down negative -> our down is 255 */

    neutral(b);
    ax(b + 6, -32768); ax(b + 8, -32768);
    CHECK_EQ(xinput_handle_packet(b, 20, &in), 1);
    CHECK_EQ(in.lx, 0);
    CHECK_EQ(in.ly, 255);
}

static void test_bad_reports(void) {
    uint8_t b[20];
    struct gc_input in, keep;
    /* A short report is refused and the caller's state is untouched. */
    neutral(b);
    b[3] = 0x10;                     /* A pressed, but the report is cut */
    memset(&in, 0, sizeof in);
    in.lx = 42; in.buttons = 0x1234;
    keep = in;
    CHECK_EQ(xinput_handle_packet(b, 13, &in), 0);
    CHECK(memcmp(&in, &keep, sizeof in) == 0);
    /* Wrong first byte is not an input report either. */
    neutral(b);
    b[0] = 0x01;
    CHECK_EQ(xinput_handle_packet(b, 20, &in), 0);
    CHECK(memcmp(&in, &keep, sizeof in) == 0);
    /* NULLs do not crash. */
    CHECK_EQ(xinput_handle_packet(NULL, 20, &in), 0);
    CHECK_EQ(xinput_handle_packet(b, 20, NULL), 0);
}

/* The window the slot waits for the first report, and the fact that a valid report is
 * what closes it: the adapter needs five seconds after 01 03 02, a DualShock 4 one. */
static void test_trial_window(void) {
    uint8_t b[20];
    struct gc_input in;
    CHECK_EQ(XINPUT_TRIAL_MS, 5000);
    CHECK_EQ(DS4_TRIAL_MS, 1000);
    /* A neutral report is a valid one: this is what makes the slot accept the device
     * and clear the window (main.c clears it on the first accepted report). */
    neutral(b);
    memset(&in, 0, sizeof in);
    CHECK_EQ(xinput_handle_packet(b, 20, &in), 1);
    /* Garbage is not, and the slot keeps waiting. */
    b[0] = 0x01;
    CHECK_EQ(xinput_handle_packet(b, 20, &in), 0);
}

int main(void) {
    test_trial_window();
    test_buttons();
    test_dpad();
    test_triggers();
    test_sticks();
    test_bad_reports();
    if (fails) { printf("test_xinput: %d check(s) failed\n", fails); return 1; }
    printf("test_xinput: all checks passed\n");
    return 0;
}
