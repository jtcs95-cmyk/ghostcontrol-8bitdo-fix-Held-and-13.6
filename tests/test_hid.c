/* SPDX-License-Identifier: GPL-3.0-or-later
 * The self-describing HID pad (src/hid_pad.c): does the descriptor name a gamepad,
 * and does a report decode into the right buttons and axes.
 *
 * Descriptors are built byte by byte here, the same way they arrive from a device:
 *  item prefix = tag << 4 | type << 2 | size   (size 3 means four bytes)
 *  type 0 = main, 1 = global, 2 = local
 */
#include <stdio.h>
#include <string.h>

#include "hid_pad.h"
#include "pad_rules.h"

static int fails;
#define CHECK(c) do { if (!(c)) { printf("  FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)
#define CHECK_EQ(a, b) do { long _a = (long)(a), _b = (long)(b); \
    if (_a != _b) { printf("  FAIL %s:%d: %s == %s (%ld != %ld)\n", __FILE__, __LINE__, #a, #b, _a, _b); fails++; } } while (0)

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

/* A plain USB gamepad, the shape every generic pad ships: X/Y/Z/Rz, a hat, 11
 * buttons, report id 1, 64 bytes. */
static const uint8_t pad_desc[] = {
    0x05, 0x01,             /* Usage Page (Generic Desktop) */
    0x09, 0x05,             /* Usage (Game Pad) */
    0xa1, 0x01,             /* Collection (Application) */
    0x85, 0x04,             /*   Report ID 4 */
    /* 11 buttons: usage min 1, max 11 */
    0x05, 0x09,             /*   Usage Page (Button) */
    0x19, 0x01,             /*   Usage Minimum 1 */
    0x29, 0x0b,             /*   Usage Maximum 11 */
    0x15, 0x00,             /*   Logical Minimum 0 */
    0x25, 0x01,             /*   Logical Maximum 1 */
    0x75, 0x01,             /*   Report Size 1 */
    0x95, 0x0b,             /*   Report Count 11 */
    0x81, 0x02,             /*   Input (Data,Var,Abs) */
    0x75, 0x05,             /*   Report Size 5 (padding to 16 bits) */
    0x95, 0x01,             /*   Report Count 1 */
    0x81, 0x03,             /*   Input (Const) */
    /* hat */
    0x05, 0x01,             /*   Usage Page (Generic Desktop) */
    0x09, 0x39,             /*   Usage (Hat switch) */
    0x15, 0x00,
    0x25, 0x07,             /*   Logical 0..7 */
    0x75, 0x08,
    0x95, 0x01,
    0x81, 0x42,             /*   Input (Data,Var,Abs,Null) */
    /* X, Y, Z, Rz */
    0x09, 0x30,             /*   Usage (X) */
    0x09, 0x31,             /*   Usage (Y) */
    0x09, 0x32,             /*   Usage (Z) */
    0x09, 0x35,             /*   Usage (Rz) */
    0x15, 0x00,
    0x26, 0xff, 0x00,       /*   Logical 0..255 */
    0x75, 0x08,
    0x95, 0x04,             /*   four axes */
    0x81, 0x02,
    0xc0,                   /* End Collection */
};

/* report id 4, 11 button bits, 5 padding, hat, then X/Y/Z/Rz */
static void build_report(uint8_t *r, unsigned buttons, unsigned hat,
                         unsigned x, unsigned y, unsigned z, unsigned rz) {
    memset(r, 0, 16);
    r[0] = 0x04;
    r[1] = (uint8_t)(buttons & 0xff);
    r[2] = (uint8_t)((buttons >> 8) & 0x07);
    r[3] = (uint8_t)(hat & 0x0f);
    r[4] = (uint8_t)x; r[5] = (uint8_t)y; r[6] = (uint8_t)z; r[7] = (uint8_t)rz;
}

static void test_parse_vendor(void) {
    struct hid_pad pad;
    CHECK_EQ(hid_parse_descriptor(vendor_desc, sizeof vendor_desc, &pad), 0);
    CHECK(pad.why[0] != 0);
    CHECK(strstr(pad.why, "not a gamepad") != NULL);
    CHECK(strstr(pad.why, "0x008c") != NULL);    /* says which page it saw */
    CHECK_EQ(pad.n, 0);
}

static void test_parse_gamepad(void) {
    struct hid_pad pad;
    CHECK_EQ(hid_parse_descriptor(pad_desc, sizeof pad_desc, &pad), 1);
    CHECK_EQ(pad.report_id, 4);
    CHECK_EQ(pad.n, 3);                          /* buttons, hat, four axes */
    if (pad.n == 3) {
        CHECK_EQ(pad.fields[0].usage_page, 0x09);
        CHECK_EQ(pad.fields[0].usage, 1);
        CHECK_EQ(pad.fields[0].count, 11);
        CHECK_EQ(pad.fields[0].bit_offset, 0);
        CHECK_EQ(pad.fields[1].usage_page, 0x01);
        CHECK_EQ(pad.fields[1].usage, 0x39);     /* hat */
        CHECK_EQ(pad.fields[1].bit_offset, 16);
        CHECK_EQ(pad.fields[2].usage, 0x30);     /* X */
        CHECK_EQ(pad.fields[2].bit_offset, 24);
        CHECK_EQ(pad.fields[2].count, 4);
    }
}

static void test_decode(void) {
    struct hid_pad pad;
    struct gc_input in;
    uint8_t r[16];
    CHECK_EQ(hid_parse_descriptor(pad_desc, sizeof pad_desc, &pad), 1);

    /* Button 2 is B, not A. */
    build_report(r, 1u << 1, 8, 128, 128, 128, 128);
    CHECK_EQ(hid_decode(&pad, r, sizeof r, &in), 1);
    CHECK_EQ(in.buttons, GI_BIT(GI_B));
    /* Button 1 is A, button 11 is the Guide. */
    build_report(r, 1u << 0, 8, 128, 128, 128, 128);
    CHECK_EQ(hid_decode(&pad, r, sizeof r, &in), 1);
    CHECK_EQ(in.buttons, GI_BIT(GI_A));
    build_report(r, 1u << 10, 8, 128, 128, 128, 128);
    CHECK_EQ(hid_decode(&pad, r, sizeof r, &in), 1);
    CHECK_EQ(in.buttons, GI_BIT(GI_XBOX));

    /* Hat 4 is down-right? No: 0 up, 2 right, 4 down. */
    build_report(r, 0, 2, 128, 128, 128, 128);
    CHECK_EQ(hid_decode(&pad, r, sizeof r, &in), 1);
    CHECK_EQ(in.buttons, GI_BIT(GI_RIGHT));
    build_report(r, 0, 8, 128, 128, 128, 128);   /* released */
    CHECK_EQ(hid_decode(&pad, r, sizeof r, &in), 1);
    CHECK_EQ(in.buttons, 0);

    /* Axis ends, and the centre. */
    build_report(r, 0, 8, 0, 255, 128, 128);
    CHECK_EQ(hid_decode(&pad, r, sizeof r, &in), 1);
    CHECK_EQ(in.lx, 0);
    CHECK_EQ(in.ly, 255);
    CHECK_EQ(in.rx, 128);
    CHECK_EQ(in.ry, 128);

    /* A report with the wrong id or too short is not ours. */
    build_report(r, 0, 8, 128, 128, 128, 128);
    r[0] = 0x05;
    CHECK_EQ(hid_decode(&pad, r, sizeof r, &in), 0);
    r[0] = 0x04;
    CHECK_EQ(hid_decode(&pad, r, 3, &in), 0);
}

/* A dongle mid-enumeration answers two zero bytes: not a descriptor, so the read is
 * retried instead of being believed. */
static void test_descriptor_ok(void) {
    uint8_t junk[8] = { 0 };
    CHECK_EQ(hid_descriptor_ok(junk, 2), 0);          /* 00 00 */
    CHECK_EQ(hid_descriptor_ok(junk, 8), 0);          /* eight zeros */
    CHECK_EQ(hid_descriptor_ok(pad_desc, (int)sizeof pad_desc), 1);
    CHECK_EQ(hid_descriptor_ok(vendor_desc, 4), 0);   /* too short to be useful */
    junk[0] = 0; junk[1] = 0x05;
    CHECK_EQ(hid_descriptor_ok(junk, 8), 0);          /* 0x00 is not an item prefix */
    junk[0] = 0x05; junk[1] = 0x01;
    CHECK_EQ(hid_descriptor_ok(junk, 8), 1);
}

/* A descriptor that could not be read is not an answer about the pad: the same dongle
 * answers 166 bytes once and two zero bytes the next time, so the device has to be
 * tried again on the next scan. A descriptor that WAS read and has no gamepad inside is
 * a real answer and is remembered. */
static void test_refusal_is_remembered_only_when_it_was_read(void) {
    uint8_t junk[8] = { 0 };
    struct hid_pad pad;

    /* three failed reads in a row: nothing to remember */
    for (int i = 0; i < 3; i++)
        CHECK_EQ(hid_descriptor_ok(junk, 2), 0);
    CHECK_EQ(pad_hid_may_blacklist(PAD_HID_READ_FAILED), 0);
    CHECK_EQ(pad_hid_may_blacklist(PAD_HID_NO_GAMEPAD), 1);

    /* a descriptor that parsed but has no gamepad collection: remembered */
    CHECK_EQ(hid_parse_descriptor(vendor_desc, sizeof vendor_desc, &pad), 0);
    CHECK_EQ(pad_hid_may_blacklist(PAD_HID_NO_GAMEPAD), 1);
}

int main(void) {
    test_refusal_is_remembered_only_when_it_was_read();
    test_descriptor_ok();
    test_parse_vendor();
    test_parse_gamepad();
    test_decode();
    if (fails) { printf("test_hid: %d check(s) failed\n", fails); return 1; }
    printf("test_hid: all checks passed\n");
    return 0;
}
