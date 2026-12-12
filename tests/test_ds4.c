/* SPDX-License-Identifier: GPL-3.0-or-later
 * DualShock 4 report parser (src/ds4_pad.c), on the host.
 */
#include <stdio.h>
#include <string.h>

#include "ds4_pad.h"

static int fails;
#define CHECK(c) do { if (!(c)) { printf("  FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)
#define CHECK_EQ(a, b) do { long _a = (long)(a), _b = (long)(b); \
    if (_a != _b) { printf("  FAIL %s:%d: %s == %s (%ld != %ld)\n", __FILE__, __LINE__, #a, #b, _a, _b); fails++; } } while (0)

static void neutral(uint8_t b[64]) {
    memset(b, 0, 64);
    b[0] = 0x01;
    b[1] = b[2] = b[3] = b[4] = 0x80;
    b[5] = 0x08;
}

static void test_buttons(void) {
    static const struct { int off, bit, btn; const char *name; } t[] = {
        { 5, 0x10, GI_X, "square" }, { 5, 0x20, GI_A, "cross" },
        { 5, 0x40, GI_B, "circle" }, { 5, 0x80, GI_Y, "triangle" },
        { 6, 0x01, GI_LB, "L1" }, { 6, 0x02, GI_RB, "R1" },
        { 6, 0x10, GI_VIEW, "share" }, { 6, 0x20, GI_MENU, "options" },
        { 6, 0x40, GI_LS, "L3" }, { 6, 0x80, GI_RS, "R3" },
        { 7, 0x01, GI_XBOX, "guide" }, { 7, 0x02, GI_SHARE, "touchpad" },
    };
    for (unsigned i = 0; i < sizeof t / sizeof t[0]; i++) {
        uint8_t b[64];
        struct gc_input in;
        neutral(b);
        b[t[i].off] = (uint8_t)(t[i].off == 5 ? (0x08 | t[i].bit) : t[i].bit);
        memset(&in, 0, sizeof in);
        CHECK_EQ(ds4_handle_packet(b, 64, &in), 1);
        CHECK(in.buttons == GI_BIT(t[i].btn));
        if (in.buttons != GI_BIT(t[i].btn)) printf("  (that was %s: 0x%08lx)\n", t[i].name, (unsigned long)in.buttons);
    }
}

static void test_hat(void) {
    static const struct { int v; uint32_t bits; const char *name; } d[] = {
        { 0, GI_BIT(GI_UP), "up" },
        { 1, GI_BIT(GI_UP) | GI_BIT(GI_RIGHT), "up-right" },
        { 2, GI_BIT(GI_RIGHT), "right" },
        { 3, GI_BIT(GI_DOWN) | GI_BIT(GI_RIGHT), "down-right" },
        { 4, GI_BIT(GI_DOWN), "down" },
        { 5, GI_BIT(GI_DOWN) | GI_BIT(GI_LEFT), "down-left" },
        { 6, GI_BIT(GI_LEFT), "left" },
        { 7, GI_BIT(GI_UP) | GI_BIT(GI_LEFT), "up-left" },
        { 8, 0, "released" },
    };
    for (unsigned i = 0; i < sizeof d / sizeof d[0]; i++) {
        uint8_t b[64];
        struct gc_input in;
        neutral(b);
        b[5] = (uint8_t)d[i].v;
        memset(&in, 0, sizeof in);
        CHECK_EQ(ds4_handle_packet(b, 64, &in), 1);
        CHECK_EQ(in.buttons, d[i].bits);
    }
}

static void test_triggers_and_sticks(void) {
    uint8_t b[64];
    struct gc_input in;
    neutral(b);
    b[8] = 0x00; b[9] = 0xff;
    memset(&in, 0, sizeof in);
    CHECK_EQ(ds4_handle_packet(b, 64, &in), 1);
    CHECK_EQ(in.lt, 0);
    CHECK_EQ(in.rt, 255);
    b[8] = 0x7f;
    CHECK_EQ(ds4_handle_packet(b, 64, &in), 1);
    CHECK_EQ(in.lt, 127);

    neutral(b);
    CHECK_EQ(ds4_handle_packet(b, 64, &in), 1);
    CHECK_EQ(in.lx, 128); CHECK_EQ(in.ly, 128);
    CHECK_EQ(in.rx, 128); CHECK_EQ(in.ry, 128);

    neutral(b);
    b[1] = 0x00; b[2] = 0xff; b[3] = 0x00; b[4] = 0xff;
    CHECK_EQ(ds4_handle_packet(b, 64, &in), 1);
    CHECK_EQ(in.lx, 0); CHECK_EQ(in.ly, 255);
    CHECK_EQ(in.rx, 0); CHECK_EQ(in.ry, 255);
}

static void test_bad_reports(void) {
    uint8_t b[64];
    struct gc_input in, keep;
    neutral(b);
    memset(&in, 0, sizeof in);
    in.rx = 7; in.buttons = 0x55;
    keep = in;
    CHECK_EQ(ds4_handle_packet(b, 5, &in), 0);
    CHECK(memcmp(&in, &keep, sizeof in) == 0);
    neutral(b);
    b[0] = 0x11;
    CHECK_EQ(ds4_handle_packet(b, 64, &in), 0);
    CHECK(memcmp(&in, &keep, sizeof in) == 0);
    CHECK_EQ(ds4_handle_packet(NULL, 64, &in), 0);
    CHECK_EQ(ds4_handle_packet(b, 64, NULL), 0);
}

int main(void) {
    test_buttons();
    test_hat();
    test_triggers_and_sticks();
    test_bad_reports();
    if (fails) { printf("test_ds4: %d check(s) failed\n", fails); return 1; }
    printf("test_ds4: all checks passed\n");
    return 0;
}
