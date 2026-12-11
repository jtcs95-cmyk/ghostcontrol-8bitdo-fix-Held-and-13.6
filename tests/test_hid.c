/* SPDX-License-Identifier: GPL-3.0-or-later
 * The self-describing HID pad (src/hid_pad.c): does the descriptor name a gamepad,
 * and does a report decode into the right buttons and axes.
 *
 * Descriptors are built byte by byte here, the same way they arrive from a device:
 *  item prefix = tag << 4 | type << 2 | size   (size 3 means four bytes)
 *  type 0 = main, 1 = global, 2 = local
 *
 * The pad used for the hard cases is the Xbox Nano, whose descriptor (read by xpadneo
 * on real hardware) breaks three assumptions at once: its buttons are numbered
 * 1,2,4,5,7,8,11..15, one Simulation usage page covers both triggers, and it carries a
 * keyboard and a vendor collection next to the gamepad.
 */
#include <stdio.h>
#include <string.h>

#include "hid_pad.h"
#include "pad_rules.h"
#include "pad_maps.h"
#include "hid_cache.h"

static int fails;
#define CHECK(c) do { if (!(c)) { printf("  FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)
#define CHECK_EQ(a, b) do { long _a = (long)(a), _b = (long)(b); \
    if (_a != _b) { printf("  FAIL %s:%d: %s == %s (%ld != %ld)\n", __FILE__, __LINE__, #a, #b, _a, _b); fails++; } } while (0)
#define CHECK_STR_HAS(a, b) do { const char *_a = (a), *_b = (b); \
    if (!_a || !_b || !strstr(_a, _b)) { printf("  FAIL %s:%d: %s contains %s (\"%s\")\n", \
        __FILE__, __LINE__, #a, #b, _a ? _a : "(null)"); fails++; } } while (0)

/* What an adapter's vendor collection looks like: usage page 0x8C, no Generic
 * Desktop gamepad inside. Our 8BitDo in DualShock 4 mode answers exactly this. */
static const uint8_t vendor_desc[] = {
    0x06, 0x8c, 0x00,       /* Usage Page (Vendor 0x8C) */
    0x09, 0x01,             /* Usage 1 */
    0xa1, 0x01,             /* Collection (Application) */
    0x85, 0x01,             /*   Report ID 1 */
    0x09, 0x30,             /*   Usage 0x30 */
    0x15, 0x00,             /*   Logical Minimum 0 */
    0x26, 0xff, 0x00,       /*   Logical Maximum 255 */
    0x75, 0x08,             /*   Report Size 8 */
    0x95, 0x01,             /*   Report Count 1 */
    0x81, 0x02,             /*   Input (Data,Var,Abs) */
    0xc0,                   /* End Collection */
};

/* A plain USB gamepad: X/Y/Z/Rz, a hat, 11 buttons, report id 4. */
static const uint8_t pad_desc[] = {
    0x05, 0x01, 0x09, 0x05, 0xa1, 0x01,
    0x85, 0x04,
    0x05, 0x09, 0x19, 0x01, 0x29, 0x0b,
    0x15, 0x00, 0x25, 0x01, 0x75, 0x01, 0x95, 0x0b, 0x81, 0x02,
    0x75, 0x05, 0x95, 0x01, 0x81, 0x03,          /* 5 bits of padding */
    0x05, 0x01, 0x09, 0x39, 0x15, 0x00, 0x25, 0x07, 0x75, 0x08, 0x95, 0x01, 0x81, 0x42,
    0x09, 0x30, 0x09, 0x31, 0x09, 0x32, 0x09, 0x35,
    0x15, 0x00, 0x26, 0xff, 0x00, 0x75, 0x08, 0x95, 0x04, 0x81, 0x02,
    0xc0,
};

/* The Nano, in the shape xpadneo reads it:
 *  - gamepad collection, report 0x01: 15 buttons (1,2,4,5,7,8,11..15), hat,
 *    brake (0xC5) and accelerator (0xC4) on ONE Simulation page, four axes;
 *  - a keyboard collection, report 0x05, and a vendor collection 0xFF45/0x63,
 *    report 0x0C, which must be ignored without calling the device "not a gamepad". */
static const uint8_t nano_desc[] = {
    0x05, 0x01, 0x09, 0x05, 0xa1, 0x01,
    0x85, 0x01,
    /* buttons 1..15 */
    0x05, 0x09, 0x19, 0x01, 0x29, 0x0f,
    0x15, 0x00, 0x25, 0x01, 0x75, 0x01, 0x95, 0x0f, 0x81, 0x02,
    0x75, 0x01, 0x95, 0x01, 0x81, 0x03,          /* one pad bit: 16 bits used */
    /* hat */
    0x05, 0x01, 0x09, 0x39, 0x15, 0x00, 0x25, 0x07, 0x75, 0x08, 0x95, 0x01, 0x81, 0x42,
    /* brake then accelerator: ONE 05 02 for both */
    0x05, 0x02, 0x09, 0xc5, 0x15, 0x00, 0x26, 0xff, 0x03, 0x75, 0x10, 0x95, 0x01, 0x81, 0x02,
    0x09, 0xc4, 0x15, 0x00, 0x26, 0xff, 0x03, 0x75, 0x10, 0x95, 0x01, 0x81, 0x02,
    /* X, Y, Rx, Ry */
    0x05, 0x01, 0x09, 0x30, 0x09, 0x31, 0x09, 0x33, 0x09, 0x34,
    0x15, 0x00, 0x26, 0xff, 0x03, 0x75, 0x10, 0x95, 0x04, 0x81, 0x02,
    0xc0,
    /* keyboard collection: not ours */
    0x05, 0x01, 0x09, 0x06, 0xa1, 0x01,
    0x85, 0x05, 0x05, 0x07, 0x19, 0xe0, 0x29, 0xe7,
    0x15, 0x00, 0x25, 0x01, 0x75, 0x01, 0x95, 0x08, 0x81, 0x02,
    0xc0,
    /* vendor collection: not ours either */
    0x06, 0x45, 0xff, 0x09, 0x63, 0xa1, 0x01,
    0x85, 0x0c, 0x09, 0x01, 0x15, 0x00, 0x26, 0xff, 0x00,
    0x75, 0x08, 0x95, 0x01, 0x81, 0x02,
    0xc0,
};

/* The 8BitDo D-input pad as it answered on the console (145 bytes there; this is the
 * same shape): buttons 1..11, hat, X/Y/Z/Rz as ONE field with Report Count 4, and both
 * triggers on one 05 02 page. Three things went wrong on the live run and each one has
 * a check here:
 *  - A (usage 1) disappeared because GI_A is 0 and 0 meant "no button";
 *  - the log named only X and RT, because the axis text stopped at the first usage of a
 *    multi-value field;
 *  - usage 1 was reported as "unhandled page=0x0009", which hid the first bug. */
static const uint8_t dinput_desc[] = {
    0x05, 0x01, 0x09, 0x05, 0xa1, 0x01,
    0x85, 0x01,
    0x05, 0x09, 0x19, 0x01, 0x29, 0x0b,
    0x15, 0x00, 0x25, 0x01, 0x75, 0x01, 0x95, 0x0b, 0x81, 0x02,
    0x75, 0x05, 0x95, 0x01, 0x81, 0x03,
    0x05, 0x01, 0x09, 0x39, 0x15, 0x00, 0x25, 0x07, 0x75, 0x08, 0x95, 0x01, 0x81, 0x42,
    0x09, 0x30, 0x09, 0x31, 0x09, 0x32, 0x09, 0x35,
    0x15, 0x00, 0x26, 0xff, 0x00, 0x75, 0x08, 0x95, 0x04, 0x81, 0x02,
    0x05, 0x02, 0x09, 0xc5, 0x15, 0x00, 0x26, 0xff, 0x00, 0x75, 0x08, 0x95, 0x01, 0x81, 0x02,
    0x09, 0xc4, 0x15, 0x00, 0x26, 0xff, 0x00, 0x75, 0x08, 0x95, 0x01, 0x81, 0x02,
    0xc0,
};

static void neutral_report(uint8_t *r, unsigned buttons, unsigned hat,
                           unsigned brake, unsigned accel) {
    memset(r, 0, 24);
    r[0] = 0x01;
    r[1] = (uint8_t)(buttons & 0xff);
    r[2] = (uint8_t)((buttons >> 8) & 0x7f);
    r[3] = (uint8_t)(hat & 0x0f);
    r[4] = (uint8_t)(brake & 0xff); r[5] = (uint8_t)((brake >> 8) & 0xff);
    r[6] = (uint8_t)(accel & 0xff); r[7] = (uint8_t)((accel >> 8) & 0xff);
}

static void test_parse_vendor(void) {
    struct hid_pad pad;
    CHECK_EQ(hid_parse_descriptor(vendor_desc, sizeof vendor_desc, 0x2dc8, 0x3107, &pad), 0);
    CHECK(strstr(pad.why, "not a gamepad") != NULL);
    CHECK(strstr(pad.why, "0x008c") != NULL);    /* says which page it saw */
    CHECK_EQ(pad.n, 0);
}

static void test_parse_gamepad(void) {
    struct hid_pad pad;
    CHECK_EQ(hid_parse_descriptor(pad_desc, sizeof pad_desc, 0, 0, &pad), 1);
    CHECK_EQ(pad.report_id, 4);
    CHECK_EQ(pad.n, 3);
    CHECK_EQ(pad.fields[0].usage_page, 0x09);
    CHECK_EQ(pad.fields[0].count, 11);
    CHECK_EQ(pad.fields[1].usage, 0x39);
    CHECK_EQ(pad.fields[2].usage, 0x30);
    CHECK_EQ(pad.fields[2].count, 4);
    CHECK_EQ(pad.map[1], GI_A);
    CHECK_EQ(pad.map[2], GI_B);
    CHECK_EQ(pad.map[3], GI_X);
    CHECK_EQ(pad.map[4], GI_Y);
    CHECK_EQ(pad.map[11], GI_XBOX);
}

/* The three Nano facts, one check each. */
static void test_nano(void) {
    struct hid_pad pad;
    char text[256];
    uint8_t r[24];
    struct gc_input in;

    CHECK_EQ(hid_parse_descriptor(nano_desc, sizeof nano_desc, 0x045e, 0x0b4e, &pad), 1);
    /* (c) more than one collection: the gamepad is taken, the others are noted */
    CHECK_STR_HAS(pad.collections, "gamepad(0x05)");
    CHECK_STR_HAS(pad.collections, "keyboard(0x06)");
    CHECK_STR_HAS(pad.collections, "vendor(0xFF45/0x63)");
    CHECK_EQ(pad.others, 2);
    CHECK_EQ(pad.report_id, 0x01);
    CHECK(pad.why[0] == 0);                      /* not "not a gamepad" */

    /* (a) button numbering: X is usage 4, not 3; Guide is 13; the sticks are 14/15 */
    CHECK_EQ(pad.map[1], GI_A);
    CHECK_EQ(pad.map[2], GI_B);
    CHECK_EQ(pad.map[3], HID_MAP_NONE);          /* usage 3 does not exist */
    CHECK_EQ(pad.map[4], GI_X);
    CHECK_EQ(pad.map[5], GI_Y);
    CHECK_EQ(pad.map[7], GI_LB);
    CHECK_EQ(pad.map[8], GI_RB);
    CHECK_EQ(pad.map[11], GI_VIEW);
    CHECK_EQ(pad.map[12], GI_MENU);
    CHECK_EQ(pad.map[13], GI_XBOX);
    CHECK_EQ(pad.map[14], GI_LS);
    CHECK_EQ(pad.map[15], GI_RS);

    neutral_report(r, 1u << 3, 8, 0, 0);         /* usage 4 */
    CHECK_EQ(hid_decode(&pad, r, 24, &in), 1);
    CHECK_EQ(in.buttons, GI_BIT(GI_X));
    neutral_report(r, 1u << 4, 8, 0, 0);         /* usage 5 */
    CHECK_EQ(hid_decode(&pad, r, 24, &in), 1);
    CHECK_EQ(in.buttons, GI_BIT(GI_Y));
    neutral_report(r, 1u << 12, 8, 0, 0);        /* usage 13 = Guide */
    CHECK_EQ(hid_decode(&pad, r, 24, &in), 1);
    CHECK_EQ(in.buttons, GI_BIT(GI_XBOX));
    neutral_report(r, 1u << 13, 8, 0, 0);        /* usage 14 = L3 */
    CHECK_EQ(hid_decode(&pad, r, 24, &in), 1);
    CHECK_EQ(in.buttons, GI_BIT(GI_LS));

    /* (b) one Simulation page for both triggers: brake is C5, accelerator C4 */
    neutral_report(r, 0, 8, 1023, 0);
    CHECK_EQ(hid_decode(&pad, r, 24, &in), 1);
    CHECK_EQ(in.lt, 255);                        /* brake -> LT */
    CHECK_EQ(in.rt, 0);
    neutral_report(r, 0, 8, 0, 1023);
    CHECK_EQ(hid_decode(&pad, r, 24, &in), 1);
    CHECK_EQ(in.rt, 255);                        /* accelerator -> RT, not lost */
    CHECK_EQ(in.lt, 0);

    /* hat and axes */
    neutral_report(r, 0, 2, 0, 0);
    CHECK_EQ(hid_decode(&pad, r, 24, &in), 1);
    CHECK_EQ(in.buttons, GI_BIT(GI_RIGHT));

    /* the log lines the release build prints: only the usages the pad really has */
    hid_map_text(&pad, text, sizeof text);
    CHECK(strstr(text, "=b3") == NULL);          /* usage 3 does not exist */
    CHECK(strstr(text, "=b6") == NULL);
    CHECK(strstr(text, "=b9") == NULL);
    CHECK(strstr(text, "=b10") == NULL);
    CHECK_STR_HAS(text, "X=b4");
    CHECK_STR_HAS(text, "Guide=b13");
    hid_axes_text(&pad, text, sizeof text);
    CHECK_STR_HAS(text, "LT=");
    CHECK_STR_HAS(text, "RT=");
    CHECK_STR_HAS(text, "hat=");
}

/* A descriptor that could not be read is not an answer about the pad. */
static void test_refusal_is_remembered_only_when_it_was_read(void) {
    uint8_t junk[8] = { 0 };
    struct hid_pad pad;

    for (int i = 0; i < 3; i++) CHECK_EQ(hid_descriptor_ok(junk, 2), 0);
    CHECK_EQ(pad_hid_may_blacklist(PAD_HID_READ_FAILED), 0);
    CHECK_EQ(pad_hid_may_blacklist(PAD_HID_NO_GAMEPAD), 1);

    CHECK_EQ(hid_parse_descriptor(vendor_desc, sizeof vendor_desc, 0, 0, &pad), 0);
    CHECK_EQ(pad_hid_may_blacklist(PAD_HID_NO_GAMEPAD), 1);
}

static void test_descriptor_ok(void) {
    uint8_t junk[8] = { 0 };
    CHECK_EQ(hid_descriptor_ok(junk, 2), 0);
    CHECK_EQ(hid_descriptor_ok(junk, 8), 0);
    CHECK_EQ(hid_descriptor_ok(pad_desc, (int)sizeof pad_desc), 1);
    CHECK_EQ(hid_descriptor_ok(vendor_desc, 4), 0);
    junk[0] = 0;
    junk[1] = 0x05;
    CHECK_EQ(hid_descriptor_ok(junk, 8), 0);      /* 0x00 is not an item prefix */
    junk[0] = 0x05;
    junk[1] = 0x01;
    CHECK_EQ(hid_descriptor_ok(junk, 8), 1);
}

static void test_decode_generic(void) {
    struct hid_pad pad;
    struct gc_input in;
    uint8_t r[16];

    CHECK_EQ(hid_parse_descriptor(pad_desc, sizeof pad_desc, 0, 0, &pad), 1);
    memset(r, 0, sizeof r);
    r[0] = 4;
    r[1] = 0x02;                                 /* button 2 */
    r[3] = 0x08;                                 /* hat released */
    r[4] = 128; r[5] = 128; r[6] = 128; r[7] = 128;
    CHECK_EQ(hid_decode(&pad, r, sizeof r, &in), 1);
    CHECK_EQ(in.buttons, GI_BIT(GI_B));
    r[3] = 2;                                    /* hat right */
    CHECK_EQ(hid_decode(&pad, r, sizeof r, &in), 1);
    CHECK_EQ(in.buttons, GI_BIT(GI_B) | GI_BIT(GI_RIGHT));
    r[4] = 0; r[5] = 255;
    CHECK_EQ(hid_decode(&pad, r, sizeof r, &in), 1);
    CHECK_EQ(in.lx, 0);
    CHECK_EQ(in.ly, 255);
    r[0] = 5;
    CHECK_EQ(hid_decode(&pad, r, sizeof r, &in), 0);   /* wrong report id */
}

static void test_dinput_live_descriptor(void) {
    struct hid_pad pad;
    struct gc_input in;
    char text[256];
    uint8_t r[16];

    CHECK_EQ(hid_parse_descriptor(dinput_desc, sizeof dinput_desc, 0x2dc8, 0x3105, &pad), 1);
    CHECK_EQ(pad.n, 5);                          /* buttons, hat, four axes, two triggers */

    /* (1) A is button usage 1 and must be there, in the map and in the log line. */
    CHECK_EQ(pad.map[1], GI_A);
    CHECK_EQ(pad.map[2], GI_B);
    CHECK_EQ(pad.map[11], GI_XBOX);
    hid_map_text(&pad, text, sizeof text);
    CHECK_STR_HAS(text, "A=b1");
    CHECK_STR_HAS(text, "Guide=b11");

    /* (3) nothing about this descriptor is "unhandled": page 0x09 is a button page. */
    CHECK_EQ(pad.un_seen, 0);

    /* (2) all four axes and both triggers, not just the first of each field. */
    hid_axes_text(&pad, text, sizeof text);
    CHECK_STR_HAS(text, "X=0..255");
    CHECK_STR_HAS(text, "Y=0..255");
    CHECK_STR_HAS(text, "Z=0..255");
    CHECK_STR_HAS(text, "Rz=0..255");
    CHECK_STR_HAS(text, "LT=0..255");
    CHECK_STR_HAS(text, "RT=0..255");
    CHECK_STR_HAS(text, "hat=0..7");

    /* And the decode agrees: A on usage 1, the fourth axis on Rz, both triggers. */
    memset(r, 0, sizeof r);
    r[0] = 0x01;
    r[1] = 0x01;                                 /* usage 1 */
    r[3] = 0x08;                                 /* hat released */
    CHECK_EQ(hid_decode(&pad, r, sizeof r, &in), 1);
    CHECK_EQ(in.buttons, GI_BIT(GI_A));

    memset(r, 0, sizeof r);
    r[0] = 0x01;
    r[3] = 0x08;
    r[4] = 0;    r[5] = 100;   r[6] = 200;   r[7] = 255;
    r[8] = 64;   r[9] = 128;                     /* brake, throttle */
    CHECK_EQ(hid_decode(&pad, r, sizeof r, &in), 1);
    CHECK_EQ(in.lx, 0);
    CHECK_EQ(in.ly, 100);
    CHECK_EQ(in.rx, 200);
    CHECK_EQ(in.ry, 255);
    CHECK_EQ(in.lt, 64);
    CHECK_EQ(in.rt, 128);
}

/* The report id byte is a byte of the report, not a field: with a descriptor that says
 * 85 01, byte 0 is the id and payload starts at byte 1; without it, byte 0 is already
 * payload. A pad that decodes shifted by one shows exactly the live symptom (the wrong
 * buttons in the menu, and sometimes no button at all). */
static void test_report_id_offset(void) {
    struct hid_pad pad;
    struct gc_input in;
    uint8_t r[16];

    /* with the id */
    CHECK_EQ(hid_parse_descriptor(dinput_desc, sizeof dinput_desc, 0x2dc8, 0x3105, &pad), 1);
    CHECK_EQ(pad.report_id, 0x01);
    memset(r, 0, sizeof r);
    r[0] = 0x01;                                 /* id */
    r[1] = 0x01;                                 /* Button 1 = A */
    r[3] = 0x08;                                 /* hat centred */
    CHECK_EQ(hid_decode(&pad, r, sizeof r, &in), 1);
    CHECK_EQ(in.buttons, GI_BIT(GI_A));          /* only A, nothing shifted */

    /* a report whose first byte is not the id is not ours at all */
    memset(r, 0, sizeof r);
    r[0] = 0x02;
    r[1] = 0x01;
    r[3] = 0x08;
    CHECK_EQ(hid_decode(&pad, r, sizeof r, &in), 0);

    /* the same descriptor without 85 01: payload starts at byte 0 */
    {
        static uint8_t no_id[sizeof dinput_desc];
        size_t n = 0, i = 0;
        memcpy(no_id, dinput_desc, sizeof no_id);
        /* drop the 85 01 item (two bytes) */
        for (i = 0; i + 1 < sizeof no_id; i++) {
            if (dinput_desc[i] == 0x85 && dinput_desc[i + 1] == 0x01) break;
            no_id[n++] = dinput_desc[i];
        }
        for (i += 2; i < sizeof no_id; i++) no_id[n++] = dinput_desc[i];
        CHECK_EQ(hid_parse_descriptor(no_id, n, 0x2dc8, 0x3105, &pad), 1);
        CHECK_EQ(pad.report_id, 0);
        memset(r, 0, sizeof r);
        r[0] = 0x01;                             /* Button 1, no id byte */
        r[2] = 0x08;                             /* hat centred */
        CHECK_EQ(hid_decode(&pad, r, sizeof r, &in), 1);
        CHECK_EQ(in.buttons, GI_BIT(GI_A));
    }
}

/* The console's HID driver sometimes already sits on the interface, and the control
 * request is refused until it is off. One detach, one retry — and both errnos are kept
 * so the log can say which attempt failed with what. */
struct detach_fake {
    int reads, detaches, fail_first_with, ok_after;
    const uint8_t *desc;
    int desc_len;
};

static int df_read(int fd, unsigned iface, uint8_t *buf, size_t len, void *ctx) {
    struct detach_fake *f = ctx;
    (void)fd; (void)iface;
    f->reads++;
    if (!f->desc) return f->fail_first_with ? -f->fail_first_with : -22;
    if (f->reads == 1 && f->fail_first_with) return -f->fail_first_with;
    if ((size_t)f->desc_len > len) return -22;
    memcpy(buf, f->desc, (size_t)f->desc_len);
    return f->desc_len;
}

static int df_detach(int fd, unsigned iface, void *ctx) {
    struct detach_fake *f = ctx;
    (void)fd; (void)iface;
    f->detaches++;
    return 0;
}

static void test_detach_retry(void) {
    struct detach_fake f = { 0, 0, 25, 0, pad_desc, (int)sizeof pad_desc };
    int e1 = 0, e2 = 0, n;
    const struct hid_cache_entry *ce;

    hid_cache_reset();
    n = hid_cache_probe_detach(9, 0x2dc8, 0x3105, 0, df_read, &f, df_detach, &e1, &e2);
    CHECK_EQ(n, (long)sizeof pad_desc);      /* second attempt succeeded */
    CHECK_EQ(f.reads, 2);
    CHECK_EQ(f.detaches, 1);                 /* exactly one detach, never a loop */
    CHECK_EQ(e1, 25);                        /* ENOTTY from the first attempt */
    CHECK_EQ(e2, 0);
    ce = hid_cache_get(0x2dc8, 0x3105, 0);
    CHECK(ce != 0);
    CHECK_EQ(ce->len, (long)sizeof pad_desc);

    /* Garbage for ever: the loop is bounded (4 reads, one detach), nothing is cached. */
    {
        struct detach_fake g = { 0, 0, 5, 0, 0, 0 };
        g.fail_first_with = 5;
        hid_cache_reset();
        n = hid_cache_probe_detach(9, 0x2dc8, 0x3105, 0, df_read, &g, df_detach, &e1, &e2);
        CHECK_EQ(n, 0);
        CHECK_EQ(g.reads, 4);            /* bounded: never an endless loop */
        CHECK_EQ(g.detaches, 1);
        CHECK_EQ(e1, 5);
        CHECK_EQ(e2, 5);
        CHECK(hid_cache_get(0x2dc8, 0x3105, 0) == 0);
        /* and a forgotten failure is asked again on the next scan */
        hid_cache_forget(0x2dc8, 0x3105, 0);
        CHECK_EQ(hid_cache_probe(9, 0x2dc8, 0x3105, 0, df_read, &g), 0);
        CHECK_EQ(g.reads, 5);
    }
}

/* A pad sends the same report over and over when nothing moves. The decode has to
 * succeed every time, otherwise the slot treats a finished read as "nothing came" and
 * stops being useful. */
static void test_repeated_report(void) {
    struct hid_pad pad;
    struct gc_input in, first;
    uint8_t r[16];
    CHECK_EQ(hid_parse_descriptor(dinput_desc, sizeof dinput_desc, 0x2dc8, 0x3105, &pad), 1);
    memset(r, 0, sizeof r);
    r[0] = 0x01; r[3] = 0x0f; r[4] = 0x83; r[5] = 0x7f; r[6] = 0x82; r[7] = 0x7f;
    CHECK_EQ(hid_decode(&pad, r, 10, &first), 1);
    CHECK_EQ(first.lx, 131);
    CHECK_EQ(first.ly, 127);
    for (int i = 0; i < 3; i++) {
        CHECK_EQ(hid_decode(&pad, r, 10, &in), 1);   /* unchanged, still decoded */
        CHECK_EQ(in.buttons, first.buttons);
        CHECK_EQ(in.lx, first.lx);
    }
    /* exactly the live packet: neutral hat 0x0f is outside 0..7 and sets nothing */
    CHECK_EQ(first.buttons, 0);
}

/* Hat right is right, not up-right and not a stick. */
static void test_hat_directions(void) {
    struct hid_pad pad;
    struct gc_input in;
    static const struct { uint8_t v; uint32_t bits; } cases[] = {
        { 0, GI_BIT(GI_UP) }, { 2, GI_BIT(GI_RIGHT) }, { 4, GI_BIT(GI_DOWN) },
        { 6, GI_BIT(GI_LEFT) }, { 8, 0 },
    };
    uint8_t r[16];
    CHECK_EQ(hid_parse_descriptor(dinput_desc, sizeof dinput_desc, 0x2dc8, 0x3105, &pad), 1);
    for (unsigned i = 0; i < sizeof cases / sizeof cases[0]; i++) {
        memset(r, 0, sizeof r);
        r[0] = 0x01;
        r[3] = cases[i].v;
        CHECK_EQ(hid_decode(&pad, r, sizeof r, &in), 1);
        CHECK_EQ(in.buttons, cases[i].bits);
    }
}

/* The table is data: a pad that follows the usual order has no row, the Nano has one,
 * and adding the next pad is one row plus one check here. */
static void test_map_table(void) {
    const struct pad_map *row = pad_map_find(0x045e, 0x0b4e);
    CHECK(row != 0);
    if (row) {
        CHECK_STR_HAS(row->name, "Nano");
        CHECK_EQ(row->btn[1], GI_A);
        CHECK_EQ(row->btn[4], GI_X);
        CHECK_EQ(row->btn[13], GI_XBOX);
    }
    CHECK(pad_map_find(0x045e, 0x0b4f) != 0);       /* the same pad over Bluetooth */
    CHECK(pad_map_find(0x1234, 0x5678) == 0);       /* anything else: usual order */

    /* A parsed pad of an unknown id gets the usual 1..11 order and says so. */
    struct hid_pad pad;
    CHECK_EQ(hid_parse_descriptor(pad_desc, sizeof pad_desc, 0x1234, 0x5678, &pad), 1);
    CHECK_STR_HAS(pad.map_name, "standard");
    CHECK_EQ(pad.map[3], GI_X);

    struct hid_pad nano;
    CHECK_EQ(hid_parse_descriptor(nano_desc, sizeof nano_desc, 0x045e, 0x0b4e, &nano), 1);
    CHECK_STR_HAS(nano.map_name, "Nano");
}

/* Two HID interfaces: the first that is a gamepad is the one to use. */
static void test_pick_interface(void) {
    struct hid_pad cand[3];
    CHECK_EQ(hid_parse_descriptor(vendor_desc, sizeof vendor_desc, 0, 0, &cand[0]), 0);
    CHECK_EQ(hid_parse_descriptor(pad_desc, sizeof pad_desc, 0, 0, &cand[1]), 1);
    CHECK_EQ(hid_pick_interface(cand, 2), 1);
    /* none of them: -1, and the caller says why */
    CHECK_EQ(hid_parse_descriptor(vendor_desc, sizeof vendor_desc, 0, 0, &cand[0]), 0);
    CHECK_EQ(hid_pick_interface(cand, 1), -1);
}

/* What the cache hands back is what the parser gets: 145 good bytes must still parse as a
 * gamepad after a round trip through the cache. The 18:24 bug was the opposite — the cache
 * said 145 bytes and the parser saw zeros — so the content is checked, not just the length. */
static void test_cache_roundtrip(void) {
    static uint8_t big[145];
    struct detach_fake f = { 0, 0, 0, 0, 0, 0 };
    struct hid_pad pad;
    const struct hid_cache_entry *ce;
    size_t n = sizeof dinput_desc;

    memset(big, 0, sizeof big);
    memcpy(big, dinput_desc, n);             /* the gamepad part; the rest stays zero */

    hid_cache_reset();
    hid_cache_put(0x2dc8, 0x3105, 0, big, (int)sizeof big);
    ce = hid_cache_get(0x2dc8, 0x3105, 0);
    CHECK(ce != 0);
    CHECK_EQ(ce->len, 145);
    /* the bytes are really there — a cache that reports 145 but hands back zeros is
     * exactly what the console log showed */
    CHECK_EQ(ce->d[0], 0x05);
    CHECK_EQ(ce->d[1], 0x01);
    CHECK_EQ(memcmp(ce->d, dinput_desc, n), 0);
    CHECK_EQ(hid_parse_descriptor(ce->d, (size_t)ce->len, 0x2dc8, 0x3105, &pad), 1);
    CHECK_STR_HAS(pad.collections, "gamepad(0x05)");
    CHECK_EQ(pad.map[1], GI_A);
    CHECK(hid_has_dx(&pad));

    /* another interface of the same device: probing it must not wipe interface 0 */
    f.desc = pad_desc; f.desc_len = (int)sizeof pad_desc;
    CHECK(hid_cache_probe(9, 0x2dc8, 0x3105, 1, df_read, &f) > 0);
    ce = hid_cache_get(0x2dc8, 0x3105, 0);
    CHECK(ce != 0);
    CHECK_EQ(ce->len, 145);
    CHECK_EQ(memcmp(ce->d, dinput_desc, n), 0);
    CHECK_EQ(hid_parse_descriptor(ce->d, (size_t)ce->len, 0x2dc8, 0x3105, &pad), 1);
}

/* A keyboard interface answers right away and is a verdict, not a bad read: one attempt,
 * no detach storm. This is the second interface of the 8BitDo in X mode (166 bytes,
 * keyboard + consumer + mouse): we must give up at once and say why. */
static const uint8_t kbd_desc[] = {
    0x05, 0x01, 0x09, 0x06, 0xa1, 0x01, 0x85, 0x05,
    0x05, 0x07, 0x19, 0xe0, 0x29, 0xe7, 0x15, 0x00, 0x25, 0x01,
    0x75, 0x01, 0x95, 0x08, 0x81, 0x02,
    0xc0,
};

struct flaky {
    int reads, good_at;
    const uint8_t *desc;
    int desc_len;
};
static int flaky_read(int fd, unsigned iface, uint8_t *buf, size_t len, void *ctx) {
    struct flaky *f = ctx;
    (void)fd; (void)iface;
    f->reads++;
    if (f->reads < f->good_at) {                 /* the console's garbage answers */
        memset(buf, 0, len);
        buf[0] = 0x00; buf[1] = 0x05;
        return 12;
    }
    if ((size_t)f->desc_len > len) return -22;
    memcpy(buf, f->desc, (size_t)f->desc_len);
    return f->desc_len;
}
static int no_detach(int fd, unsigned iface, void *ctx) { (void)fd; (void)iface; (void)ctx; return 0; }

/* The 18:24 bug: the node answered with something that is not a descriptor. Reading again
 * has to win, and the cache must end up holding the real bytes. */
static void test_garbage_then_descriptor(void) {
    struct flaky f = { 0, 3, dinput_desc, (int)sizeof dinput_desc };   /* good on 3rd read */
    struct hid_pad pad;
    const struct hid_cache_entry *ce;
    int e1 = 0, e2 = 0;

    hid_cache_reset();
    CHECK_EQ(hid_cache_probe_detach(9, 0x2dc8, 0x3105, 0, flaky_read, &f, no_detach, &e1, &e2),
             (long)sizeof dinput_desc);
    CHECK_EQ(f.reads, 3);
    ce = hid_cache_get(0x2dc8, 0x3105, 0);
    CHECK(ce != 0);
    CHECK_EQ(ce->d[0], 0x05);                    /* real bytes, not the garbage */
    CHECK_EQ(hid_parse_descriptor(ce->d, (size_t)ce->len, 0x2dc8, 0x3105, &pad), 1);
    CHECK_STR_HAS(pad.collections, "gamepad(0x05)");
}

/* A keyboard is not a bad read: one attempt and a reason. */
static void test_keyboard_is_a_verdict(void) {
    struct flaky f = { 0, 1, kbd_desc, (int)sizeof kbd_desc };
    struct hid_pad pad;
    const struct hid_cache_entry *ce;
    hid_cache_reset();
    CHECK(hid_cache_probe_detach(9, 0x2dc8, 0x3106, 1, flaky_read, &f, no_detach, 0, 0) > 0);
    CHECK_EQ(f.reads, 1);                        /* no retry storm on a keyboard */
    ce = hid_cache_get(0x2dc8, 0x3106, 1);
    CHECK(ce != 0);
    CHECK_EQ(hid_parse_descriptor(ce->d, (size_t)ce->len, 0x2dc8, 0x3106, &pad), 0);
    CHECK_STR_HAS(pad.why, "not a gamepad");
}

/* The console's HID driver rewrites the answer: two bytes in front (`09 00 05 01 09 05
 * a1 01`), which is what the 18:24 log showed. The read after the detach gives the real
 * descriptor, and that is the one the cache must keep. */
static const uint8_t shifted_desc[] = {
    0x09, 0x00,
    0x05, 0x01, 0x09, 0x05, 0xa1, 0x01,
    0x85, 0x01,
    0x05, 0x09, 0x19, 0x01, 0x29, 0x0b,
    0x15, 0x00, 0x25, 0x01, 0x75, 0x01, 0x95, 0x0b, 0x81, 0x02,
    0xc0,
};

struct attached_fake {
    int attached;                 /* 1: the driver still holds the interface */
    int reads, detaches;
    const uint8_t *clean;
    int clean_len;
};
static int at_read(int fd, unsigned iface, uint8_t *buf, size_t len, void *ctx) {
    struct attached_fake *f = ctx;
    (void)fd; (void)iface;
    f->reads++;
    if (f->attached) {
        memcpy(buf, shifted_desc, sizeof shifted_desc);
        return (int)sizeof shifted_desc;
    }
    if (f->clean_len > (int)len) return -22;
    memcpy(buf, f->clean, (size_t)f->clean_len);
    return f->clean_len;
}
static int at_detach(int fd, unsigned iface, void *ctx) {
    struct attached_fake *f = ctx;
    (void)fd; (void)iface;
    f->detaches++;
    f->attached = 0;
    return 0;
}

/* Even after a detach a device may answer the rewritten form once: it parses to a
 * collection with usage page 0 and no fields, and that must not be taken for a verdict. */
static int shift_read(int fd, unsigned iface, uint8_t *buf, size_t len, void *ctx) {
    int *reads = ctx;
    (void)fd; (void)iface;
    (*reads)++;
    if (*reads <= 2) {                        /* the rewritten answer, twice */
        if (sizeof shifted_desc > len) return -22;
        memcpy(buf, shifted_desc, sizeof shifted_desc);
        return (int)sizeof shifted_desc;
    }
    if (sizeof dinput_desc > len) return -22;
    memcpy(buf, dinput_desc, sizeof dinput_desc);
    return (int)sizeof dinput_desc;
}

static void test_shifted_answer_is_not_a_descriptor(void) {
    int reads = 0;
    struct hid_pad pad;
    const struct hid_cache_entry *ce;

    hid_cache_reset();
    /* detach does nothing here: the device keeps answering the shifted form twice */
    CHECK(hid_cache_probe_detach(9, 0x2dc8, 0x3105, 0, shift_read, &reads, no_detach, 0, 0) > 0);
    CHECK_EQ(reads, 3);                       /* two shifted answers, then the real one */
    ce = hid_cache_get(0x2dc8, 0x3105, 0);
    CHECK(ce != 0);
    CHECK_EQ(ce->d[0], 0x05);
    CHECK_EQ(hid_parse_descriptor(ce->d, (size_t)ce->len, 0x2dc8, 0x3105, &pad), 1);
    CHECK_STR_HAS(pad.collections, "gamepad(0x05)");
}

static void test_detach_before_read(void) {
    struct attached_fake f = { 1, 0, 0, dinput_desc, (int)sizeof dinput_desc };
    struct hid_pad pad;
    const struct hid_cache_entry *ce;

    hid_cache_reset();
    CHECK(hid_cache_probe_detach(9, 0x2dc8, 0x3105, 0, at_read, &f, at_detach, 0, 0) > 0);
    CHECK_EQ(f.detaches, 1);
    CHECK_EQ(f.reads, 1);                     /* detach first: one read, and it is clean */
    ce = hid_cache_get(0x2dc8, 0x3105, 0);
    CHECK(ce != 0);
    CHECK_EQ(ce->d[0], 0x05);                 /* the real descriptor, not `09 00 …` */
    CHECK_EQ(ce->d[2], 0x09);
    CHECK_EQ(hid_parse_descriptor(ce->d, (size_t)ce->len, 0x2dc8, 0x3105, &pad), 1);
    CHECK_STR_HAS(pad.collections, "gamepad(0x05)");
}

/* Fixtures dumped from the console (/data/ghostpad/descs/) live in tests/fixtures/.
 * When one is present the test uses the bytes a real device gave; when it is not, the
 * check is skipped and says so — the repository cannot carry a console dump it never had. */
static void test_fixture(const char *name, uint16_t vid, uint16_t pid, int want_gamepad) {
    char path[160];
    uint8_t d[1024];
    FILE *f;
    size_t n;
    struct hid_pad pad;

    snprintf(path, sizeof path, "%s/fixtures/%s", GC_TEST_DIR, name);
    f = fopen(path, "rb");
    if (!f) { printf("  skip %s (not dumped yet)\n", name); return; }
    n = fread(d, 1, sizeof d, f);
    fclose(f);
    CHECK(n > 0);
    CHECK_EQ(hid_parse_descriptor(d, n, vid, pid, &pad), want_gamepad);
    if (want_gamepad) {
        CHECK(hid_has_dx(&pad));
        CHECK_STR_HAS(pad.collections, "gamepad(0x05)");
    }
}

/* The fixture is the real 145 bytes from the console (05 01 09 05 a1 01 85 01 …):
 * 15 button bits, a 4-bit hat, X/Y/Z/Rz and both triggers on one 0x02 page. */
static void test_fixture_dinput(void) {
    char path[160];
    uint8_t d[1024];
    FILE *f;
    size_t n;
    struct hid_pad pad;
    struct gc_input in;
    char text[256];

    snprintf(path, sizeof path, "%s/fixtures/8bitdo-dinput-145.bin", GC_TEST_DIR);
    f = fopen(path, "rb");
    if (!f) { printf("  skip fixture (not dumped yet)\n"); return; }
    n = fread(d, 1, sizeof d, f);
    fclose(f);
    CHECK_EQ(n, 145);
    CHECK_EQ(hid_parse_descriptor(d, n, 0x2dc8, 0x3105, &pad), 1);
    CHECK_STR_HAS(pad.collections, "gamepad(0x05)");
    CHECK_EQ(pad.report_id, 0x01);
    CHECK(hid_has_dx(&pad));
    CHECK_EQ(pad.map[1], GI_A);
    CHECK_EQ(pad.map[11], GI_XBOX);
    hid_map_text(&pad, text, sizeof text);
    CHECK_STR_HAS(text, "A=b1");
    CHECK_STR_HAS(text, "Guide=b11");
    hid_axes_text(&pad, text, sizeof text);
    CHECK_STR_HAS(text, "X=");
    CHECK_STR_HAS(text, "Y=");
    CHECK_STR_HAS(text, "Z=");
    CHECK_STR_HAS(text, "Rz=");
    CHECK_STR_HAS(text, "LT=");
    CHECK_STR_HAS(text, "RT=");
    CHECK_EQ(pad.un_seen, 0);

    /* a live-shaped packet: id 1, button 1 pressed, hat released, sticks centred */
    memset(&in, 0, sizeof in);
    {
        uint8_t r[16];
        memset(r, 0, sizeof r);
        r[0] = 0x01;
        r[1] = 0x01;
        r[3] = 0x0f;                             /* what the pad really sends */
        CHECK_EQ(hid_decode(&pad, r, 10, &in), 1);
        CHECK_EQ(in.buttons, GI_BIT(GI_A));
    }
}

/* The same 145 bytes with two extra in front are NOT a descriptor: they must not be
 * cached as a success, and the pad must not be refused because of them. */
struct only_shifted { int calls; const uint8_t *d; size_t len; };
static int only_shifted_read(int fd, unsigned iface, uint8_t *buf, size_t len, void *c) {
    struct only_shifted *s2 = c;
    (void)fd; (void)iface;
    s2->calls++;
    if (s2->len > len) return -22;
    memcpy(buf, s2->d, s2->len);
    return (int)s2->len;
}

static void test_fixture_shifted_is_not_cached(void) {
    char path[160];
    static uint8_t d[160];
    FILE *f;
    size_t n;
    struct hid_pad pad;
    struct only_shifted sc;
    const struct hid_cache_entry *ce;

    snprintf(path, sizeof path, "%s/fixtures/8bitdo-dinput-145.bin", GC_TEST_DIR);
    f = fopen(path, "rb");
    if (!f) { printf("  skip shifted fixture (not dumped yet)\n"); return; }
    n = fread(d + 2, 1, sizeof d - 2, f);
    fclose(f);
    d[0] = 0x09; d[1] = 0x00;                    /* two bytes the console answered once */

    /* parsed on its own it is a collection with usage page 0: not a gamepad, not real */
    CHECK_EQ(hid_parse_descriptor(d, n + 2, 0x2dc8, 0x3105, &pad), 0);
    CHECK_EQ(hid_collections_real(&pad), 0);

    /* through the cache: asked again (bounded), never stored as a success */
    hid_cache_reset();
    sc.calls = 0; sc.d = d; sc.len = n + 2;
    CHECK_EQ(hid_cache_probe_detach(9, 0x2dc8, 0x3105, 0, only_shifted_read, &sc, no_detach, 0, 0), 0);
    CHECK_EQ(sc.calls, 4);                       /* bounded retries */
    ce = hid_cache_get(0x2dc8, 0x3105, 0);
    CHECK(ce == 0);
}

static void test_fixtures(void) {
    test_fixture("8bitdo-dinput-145.bin", 0x2dc8, 0x3105, 1);
    test_fixture_dinput();
}

int main(void) {
    test_dinput_live_descriptor();
    test_report_id_offset();
    test_repeated_report();
    test_detach_retry();
    test_cache_roundtrip();
    test_garbage_then_descriptor();
    test_keyboard_is_a_verdict();
    test_detach_before_read();
    test_shifted_answer_is_not_a_descriptor();
    test_fixtures();
    test_fixture_shifted_is_not_cached();
    test_hat_directions();
    test_map_table();
    test_pick_interface();
    test_parse_vendor();
    test_parse_gamepad();
    test_nano();
    test_refusal_is_remembered_only_when_it_was_read();
    test_descriptor_ok();
    test_decode_generic();
    if (fails) { printf("test_hid: %d check(s) failed\n", fails); return 1; }
    printf("test_hid: all checks passed\n");
    return 0;
}
