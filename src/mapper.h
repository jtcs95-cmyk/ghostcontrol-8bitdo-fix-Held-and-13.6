/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once
#include <stddef.h>
#include <stdint.h>
#include "input.h"
#include "gc_types.h"

/* DualSense targets a controller input can be mapped to. */
enum gc_out {
    GO_NONE, GO_CROSS, GO_CIRCLE, GO_SQUARE, GO_TRIANGLE, GO_L1, GO_R1, GO_L2, GO_R2,
    GO_L3, GO_R3, GO_CREATE, GO_OPTIONS, GO_PS, GO_TOUCHPAD, GO_UP, GO_DOWN,
    GO_LEFT, GO_RIGHT, GO_COUNT
};

/* Profiles are shared by all controllers; each controller remembers which
 * one it uses. Names come from a fixed list of symbols (the page draws one
 * per name), so nobody has to type, and a name fits a console notification. */
#define PROFILE_NAME_MAX 15
#define PROFILE_DEFAULT  "Default"   /* built in, never a file */
#define PROFILES_MAX     12
extern const char *const mapper_profile_list[PROFILES_MAX];

/* A mapping. Inputs are kept by position (Xbox names: a = bottom face
 * button), so a profile means the same on Xbox and Switch layouts. */
enum gc_combo_keys {
    COMBO_VIEW_MENU, COMBO_VIEW_RS, COMBO_VIEW_LS, COMBO_LS_RS, COMBO_KEYS_COUNT
};

struct gc_profile {
    uint8_t map[GI_COUNT];      /* enum gc_out per input */
    uint8_t touch_combo;        /* two buttons together = touchpad click */
    uint8_t combo_keys;         /* which two: enum gc_combo_keys */
    uint8_t touch_swipe;        /* button + right stick = touchpad swipe */
    uint8_t swipe_button;       /* enum gc_in held for a swipe, View by default */
    uint8_t swap_sticks;
    uint8_t invert[4];          /* left x, left y, right x, right y */
    uint8_t deadzone[2];        /* percent, left / right stick */
    uint8_t trigger_threshold;  /* percent of travel at which LT/RT count as pressed */
    uint8_t rumble;             /* 1 = vibration enabled, 0 = off */
    uint8_t rumble_large;       /* percent 0..200, left / large motor */
    uint8_t rumble_small;       /* percent 0..200, right / small motor */
};

/* Touchpad chord detector, one per controller. */
struct gc_combo {
    int mode; uint32_t first, tap; int tap_frames; long t0;
    /* View + right stick swipe */
    int sw_state, sw_used, sw_moving, sw_dx, sw_dy;
    long sw_view_t0, sw_t0;
    uint8_t sw_finger;          /* changes with every swipe */
    uint8_t sw_last;            /* last swipe: 1 up, 2 down, 3 left, 4 right */
    int sw_tap;                 /* frames left of a replayed View tap */
};

void mapper_defaults(struct gc_profile *p);
/* Menu (Start) + RB = next profile, Menu (Start) + LB = previous, one per controller. */
struct gc_guide { int mode; uint32_t prev; };

/* Turn controller state into DualSense input. */
void mapper_apply(const struct gc_profile *p, const struct gc_input *in,
                  struct gc_combo *combo, long now_ms, ScePadData *out);
/* Watch for Menu + LB/RB in *buttons and hide that chord from the game; returns +1
 * (next profile), -1 (previous) or 0. Avoids colliding with 8BitDo's View + LB mode
 * switch, and never holds back the Xbox/PS button. */
int mapper_profile_combo(struct gc_guide *g, uint32_t *buttons, long now_ms);

/* Text form of a profile. parse: 0 ok, else the failing line
 * number; *p is only changed on success. */
size_t mapper_format(const struct gc_profile *p, char *buf, size_t size);
int mapper_parse(const char *text, struct gc_profile *p);
/* Index of a profile name in mapper_profile_list, -1 if it is not one. */
int mapper_profile_index(const char *name);
/* Saved profiles in list order (PROFILE_DEFAULT not included). */
int mapper_profile_names(const char *dir, const char *names[PROFILES_MAX]);
/* <dir>/<name>.ini, or the defaults for PROFILE_DEFAULT; -1 when missing. */
int mapper_profile_load(const char *dir, const char *name, struct gc_profile *p);
int mapper_profile_save(const char *dir, const char *name, const struct gc_profile *p);
/* Raw text file helpers. */
int mapper_read_file(const char *path, char *buf, size_t size);
int mapper_write_file(const char *path, const char *data, size_t len);
