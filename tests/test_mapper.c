/* SPDX-License-Identifier: GPL-3.0-or-later
 * The mapper (src/mapper.c) builds on the host: it only needs gc_types.h,
 * which carries the SCE pad constants as plain numbers, and libm.
 */
#include <stdio.h>
#include <string.h>

#include "mapper.h"
#include "gc_types.h"

static int fails;
#define CHECK(c) do { if (!(c)) { printf("  FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)
#define CHECK_EQ(a, b) do { long _a = (long)(a), _b = (long)(b); \
    if (_a != _b) { printf("  FAIL %s:%d: %s == %s (%ld != %ld)\n", __FILE__, __LINE__, #a, #b, _a, _b); fails++; } } while (0)

static void test_defaults_and_apply(void) {
    struct gc_profile p;
    struct gc_input in;
    struct gc_combo combo;
    ScePadData out;

    mapper_defaults(&p);
    memset(&in, 0, sizeof in);
    memset(&combo, 0, sizeof combo);
    in.lx = in.ly = in.rx = in.ry = 128;
    in.buttons = GI_BIT(GI_A);
    mapper_apply(&p, &in, &combo, 1000, &out);
    CHECK(out.buttons & SCE_PAD_BUTTON_CROSS);
    CHECK(!(out.buttons & SCE_PAD_BUTTON_CIRCLE));
    CHECK_EQ(out.leftStick.x, 128);
    CHECK_EQ(out.connected, 1);

    /* Every face button keeps its position: A bottom, B right, X left, Y top. */
    in.buttons = GI_BIT(GI_B);
    mapper_apply(&p, &in, &combo, 1000, &out);
    CHECK(out.buttons & SCE_PAD_BUTTON_CIRCLE);
    in.buttons = GI_BIT(GI_X);
    mapper_apply(&p, &in, &combo, 1000, &out);
    CHECK(out.buttons & SCE_PAD_BUTTON_SQUARE);
    in.buttons = GI_BIT(GI_Y);
    mapper_apply(&p, &in, &combo, 1000, &out);
    CHECK(out.buttons & SCE_PAD_BUTTON_TRIANGLE);

    /* Triggers stay analog on L2/R2 and cross the threshold as buttons. */
    memset(&in, 0, sizeof in);
    in.lx = in.ly = in.rx = in.ry = 128;
    in.lt = 200; in.rt = 0;
    mapper_apply(&p, &in, &combo, 1000, &out);
    CHECK_EQ(out.analogButtons.l2, 200);
    CHECK(out.buttons & SCE_PAD_BUTTON_L2);
    CHECK(!(out.buttons & SCE_PAD_BUTTON_R2));

    /* Sticks pass through; with a dead zone a near-centre stick is pulled to 128,
     * and with none (the default) it is left alone. */
    memset(&in, 0, sizeof in);
    in.lx = 129; in.ly = 129; in.rx = 10; in.ry = 250;
    mapper_apply(&p, &in, &combo, 1000, &out);
    CHECK_EQ(out.leftStick.x, 129);
    p.deadzone[0] = 8;               /* 8 % of the travel */
    mapper_apply(&p, &in, &combo, 1000, &out);
    CHECK_EQ(out.leftStick.x, 128);
    CHECK_EQ(out.leftStick.y, 128);
    CHECK_EQ(out.rightStick.x, 10);
    CHECK_EQ(out.rightStick.y, 250);
}

static void test_format_parse_round_trip(void) {
    struct gc_profile a, b;
    char text[4096];
    size_t n;
    int line;

    mapper_defaults(&a);
    a.swap_sticks = 1;
    a.invert[1] = 1;
    a.deadzone[0] = 12;
    a.trigger_threshold = 33;
    n = mapper_format(&a, text, sizeof text);
    CHECK(n > 0 && n < sizeof text);
    memset(&b, 0xa5, sizeof b);
    line = mapper_parse(text, &b);
    CHECK_EQ(line, 0);
    if (line == 0) {
        CHECK_EQ(b.swap_sticks, 1);
        CHECK_EQ(b.invert[1], 1);
        CHECK_EQ(b.deadzone[0], 12);
        CHECK_EQ(b.trigger_threshold, 33);
        CHECK(memcmp(a.map, b.map, sizeof a.map) == 0);
    }
    /* A broken line reports its number and leaves the profile alone. */
    struct gc_profile keep = b;
    line = mapper_parse("bogus_line 1\n", &b);
    CHECK(line > 0);
    CHECK(memcmp(&b, &keep, sizeof b) == 0);
}

static void test_profile_names(void) {
    CHECK_EQ(mapper_profile_index(PROFILE_DEFAULT), -1);  /* Default is built in, never a file */
    CHECK_EQ(mapper_profile_index(mapper_profile_list[0]), 0);
    CHECK_EQ(mapper_profile_index("no-such-name"), -1);
}

/* The PS button is not ours: it must reach the console at once, for exactly as long
 * as it is held, with no combo detector eating it. */
static void test_ps_passes_through(void) {
    struct gc_profile p;
    struct gc_input in;
    struct gc_combo combo;
    struct gc_guide guide;
    ScePadData out;

    mapper_defaults(&p);
    memset(&guide, 0, sizeof guide);
    memset(&combo, 0, sizeof combo);

    /* A short tap: the very first frame already carries PS. */
    memset(&in, 0, sizeof in);
    in.buttons = GI_BIT(GI_XBOX);
    CHECK_EQ(mapper_profile_combo(&guide, &in.buttons, 1000), 0);
    CHECK(in.buttons == GI_BIT(GI_XBOX));          /* not swallowed */
    mapper_apply(&p, &in, &combo, 1000, &out);
    CHECK(out.buttons & SCE_PAD_BUTTON_PS);

    /* Held for three frames: PS on every one of them. */
    for (int i = 0; i < 3; i++) {
        in.buttons = GI_BIT(GI_XBOX);
        CHECK_EQ(mapper_profile_combo(&guide, &in.buttons, 1010 + i * 10), 0);
        mapper_apply(&p, &in, &combo, 1010 + i * 10, &out);
        CHECK(out.buttons & SCE_PAD_BUTTON_PS);
    }
    /* Released: PS goes away in the same frame, no replayed tap afterwards. */
    in.buttons = 0;
    CHECK_EQ(mapper_profile_combo(&guide, &in.buttons, 1100), 0);
    mapper_apply(&p, &in, &combo, 1100, &out);
    CHECK(!(out.buttons & SCE_PAD_BUTTON_PS));
    mapper_apply(&p, &in, &combo, 1110, &out);     /* and stays away */
    CHECK(!(out.buttons & SCE_PAD_BUTTON_PS));

    /* Xbox combined with anything is still not a combo: nothing is swallowed. */
    in.buttons = GI_BIT(GI_XBOX) | GI_BIT(GI_LB);
    CHECK_EQ(mapper_profile_combo(&guide, &in.buttons, 1200), 0);
    CHECK(in.buttons == (GI_BIT(GI_XBOX) | GI_BIT(GI_LB)));
}

/* Menu (Start) + LB/RB changes the profile; View + LB/RB passes through untouched
 * so 8BitDo's View + LB mode-switch combo is never eaten. */
static void test_profile_combo_is_menu(void) {
    struct gc_guide guide;
    uint32_t b;

    memset(&guide, 0, sizeof guide);
    /* Menu alone is the game's Options button: it passes. */
    b = GI_BIT(GI_MENU);
    CHECK_EQ(mapper_profile_combo(&guide, &b, 0), 0);
    CHECK(b == GI_BIT(GI_MENU));
    b = 0;
    CHECK_EQ(mapper_profile_combo(&guide, &b, 10), 0);

    /* Menu + RB: next profile, and the chord is hidden from the game. */
    memset(&guide, 0, sizeof guide);
    b = GI_BIT(GI_MENU);
    mapper_profile_combo(&guide, &b, 0);
    b = GI_BIT(GI_MENU) | GI_BIT(GI_RB);
    CHECK_EQ(mapper_profile_combo(&guide, &b, 10), 1);
    CHECK_EQ(b, 0);
    b = GI_BIT(GI_MENU) | GI_BIT(GI_RB) | GI_BIT(GI_A);   /* A is not ours */
    mapper_profile_combo(&guide, &b, 20);
    CHECK_EQ(b, GI_BIT(GI_A));
    b = 0;
    CHECK_EQ(mapper_profile_combo(&guide, &b, 30), 0);

    /* Menu + LB: previous profile. */
    memset(&guide, 0, sizeof guide);
    b = GI_BIT(GI_MENU);
    mapper_profile_combo(&guide, &b, 0);
    b = GI_BIT(GI_MENU) | GI_BIT(GI_LB);
    CHECK_EQ(mapper_profile_combo(&guide, &b, 10), -1);

    /* View + LB / View + RB is NOT our combo (8BitDo uses View + LB for Switch mode). */
    memset(&guide, 0, sizeof guide);
    b = GI_BIT(GI_VIEW);
    CHECK_EQ(mapper_profile_combo(&guide, &b, 0), 0);
    b = GI_BIT(GI_VIEW) | GI_BIT(GI_LB);
    CHECK_EQ(mapper_profile_combo(&guide, &b, 10), 0);
    CHECK(b == (GI_BIT(GI_VIEW) | GI_BIT(GI_LB)));
    b = GI_BIT(GI_VIEW) | GI_BIT(GI_RB);
    CHECK_EQ(mapper_profile_combo(&guide, &b, 20), 0);
    CHECK(b == (GI_BIT(GI_VIEW) | GI_BIT(GI_RB)));

    /* LB or RB without Menu is just the shoulder button. */
    memset(&guide, 0, sizeof guide);
    b = GI_BIT(GI_RB);
    CHECK_EQ(mapper_profile_combo(&guide, &b, 0), 0);
    CHECK(b == GI_BIT(GI_RB));
}

static void test_view_stick_swipe(void) {
    struct gc_profile p;
    struct gc_input in;
    struct gc_combo c;
    ScePadData out;

    mapper_defaults(&p);
    memset(&c, 0, sizeof c);
    memset(&in, 0, sizeof in);
    in.lx = in.ly = in.rx = in.ry = 128;

    /* View held, then flick right: finger moves left to right, nothing else leaks. */
    in.buttons = GI_BIT(GI_VIEW);
    mapper_apply(&p, &in, &c, 1000, &out);
    CHECK_EQ(out.buttons, 0);
    in.rx = 255;
    mapper_apply(&p, &in, &c, 1050, &out);
    CHECK_EQ(out.touchData.fingers, 1);
    CHECK_EQ(out.rightStick.x, 128);
    int x0 = out.touchData.touch[0].x;
    mapper_apply(&p, &in, &c, 1150, &out);
    CHECK(out.touchData.touch[0].x > x0);
    CHECK_EQ(out.buttons, 0);
    /* Holding the stick does not repeat the swipe. */
    mapper_apply(&p, &in, &c, 1300, &out);
    CHECK_EQ(out.touchData.fingers, 0);
    /* Back to rest, flick up: a second swipe. */
    in.rx = 128;
    mapper_apply(&p, &in, &c, 1320, &out);
    in.ry = 0;
    mapper_apply(&p, &in, &c, 1340, &out);
    CHECK_EQ(out.touchData.fingers, 1);
    int y0 = out.touchData.touch[0].y;
    mapper_apply(&p, &in, &c, 1440, &out);
    CHECK(out.touchData.touch[0].y < y0);
    /* Releasing View after a swipe does not send Create. */
    in.buttons = 0; in.ry = 128;
    mapper_apply(&p, &in, &c, 1600, &out);
    CHECK_EQ(out.buttons, 0);

    /* A short View tap is still Create. */
    memset(&c, 0, sizeof c);
    in.buttons = GI_BIT(GI_VIEW);
    mapper_apply(&p, &in, &c, 2000, &out);
    in.buttons = 0;
    mapper_apply(&p, &in, &c, 2050, &out);
    CHECK(out.buttons & SCE_PAD_BUTTON_CREATE);

    /* A stick already in use (camera) is left alone. */
    memset(&c, 0, sizeof c);
    in.buttons = GI_BIT(GI_VIEW); in.rx = 255;
    mapper_apply(&p, &in, &c, 3000, &out);
    CHECK_EQ(out.touchData.fingers, 0);
    CHECK_EQ(out.rightStick.x, 255);

    CHECK_EQ(c.sw_last, 0);

    /* Swipe works with the click shortcut off, and a tap is still Create. */
    p.touch_combo = 0;
    memset(&c, 0, sizeof c);
    in.rx = 128; in.buttons = GI_BIT(GI_VIEW);
    mapper_apply(&p, &in, &c, 3500, &out);
    in.buttons = 0;
    mapper_apply(&p, &in, &c, 3550, &out);
    CHECK(out.buttons & SCE_PAD_BUTTON_CREATE);
    memset(&c, 0, sizeof c);
    in.buttons = GI_BIT(GI_VIEW);
    mapper_apply(&p, &in, &c, 3600, &out);
    in.rx = 0;
    mapper_apply(&p, &in, &c, 3650, &out);
    CHECK_EQ(out.touchData.fingers, 1);
    CHECK_EQ(c.sw_last, 3);

    /* Switched off: the stick stays a stick. */
    p.touch_swipe = 0;
    memset(&c, 0, sizeof c);
    mapper_apply(&p, &in, &c, 3700, &out);
    CHECK_EQ(out.touchData.fingers, 0);
    CHECK_EQ(out.rightStick.x, 0);
    p.touch_swipe = p.touch_combo = 1;

    /* Another swipe button: L3 swipes, and its tap is still L3. */
    p.swipe_button = GI_LS;
    memset(&c, 0, sizeof c);
    in.rx = 128; in.buttons = GI_BIT(GI_LS);
    mapper_apply(&p, &in, &c, 3800, &out);
    CHECK_EQ(out.buttons, 0);
    in.rx = 255;
    mapper_apply(&p, &in, &c, 3850, &out);
    CHECK_EQ(out.touchData.fingers, 1);
    memset(&c, 0, sizeof c);
    in.rx = 128;
    mapper_apply(&p, &in, &c, 3900, &out);
    in.buttons = 0;
    mapper_apply(&p, &in, &c, 3950, &out);
    CHECK(out.buttons & SCE_PAD_BUTTON_L3);
    /* ... and View is then an ordinary button. */
    memset(&c, 0, sizeof c);
    in.buttons = GI_BIT(GI_VIEW); in.rx = 255;
    mapper_apply(&p, &in, &c, 3960, &out);
    CHECK_EQ(out.touchData.fingers, 0);
    {
        char text[2048];
        struct gc_profile back;
        mapper_format(&p, text, sizeof text);
        CHECK_EQ(mapper_parse(text, &back), 0);
        CHECK_EQ(back.swipe_button, GI_LS);
    }
    p.swipe_button = GI_VIEW;

    /* View + R3 as the click combo, alone and with View also the swipe button. */
    p.combo_keys = COMBO_VIEW_RS;
    memset(&c, 0, sizeof c);
    in.rx = 128; in.buttons = GI_BIT(GI_VIEW);
    mapper_apply(&p, &in, &c, 5000, &out);
    in.buttons = GI_BIT(GI_VIEW) | GI_BIT(GI_RS);
    mapper_apply(&p, &in, &c, 5050, &out);
    CHECK_EQ(out.buttons, SCE_PAD_BUTTON_TOUCH_PAD);
    memset(&c, 0, sizeof c);
    in.buttons = GI_BIT(GI_RS);
    mapper_apply(&p, &in, &c, 5200, &out);
    in.buttons = GI_BIT(GI_VIEW) | GI_BIT(GI_RS);
    mapper_apply(&p, &in, &c, 5250, &out);
    CHECK_EQ(out.buttons, SCE_PAD_BUTTON_TOUCH_PAD);
    /* A button outside the list falls back to View. */
    p.swipe_button = GI_A;
    memset(&c, 0, sizeof c);
    in.buttons = GI_BIT(GI_A);
    mapper_apply(&p, &in, &c, 5400, &out);
    CHECK_EQ(out.buttons, SCE_PAD_BUTTON_CROSS);
    p.swipe_button = GI_VIEW; p.combo_keys = COMBO_VIEW_MENU;

    /* View, then Menu: still the touchpad click. */
    memset(&c, 0, sizeof c);
    in.rx = 128; in.buttons = GI_BIT(GI_VIEW);
    mapper_apply(&p, &in, &c, 4000, &out);
    in.buttons = GI_BIT(GI_VIEW) | GI_BIT(GI_MENU);
    mapper_apply(&p, &in, &c, 4200, &out);
    CHECK_EQ(out.buttons, SCE_PAD_BUTTON_TOUCH_PAD);
}

int main(void) {
    test_view_stick_swipe();
    test_defaults_and_apply();
    test_format_parse_round_trip();
    test_profile_names();
    test_ps_passes_through();
    test_profile_combo_is_menu();
    if (fails) { printf("test_mapper: %d check(s) failed\n", fails); return 1; }
    printf("test_mapper: all checks passed\n");
    return 0;
}
