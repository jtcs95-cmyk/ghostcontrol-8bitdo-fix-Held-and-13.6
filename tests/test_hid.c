/* SPDX-License-Identifier: GPL-3.0-or-later
 * Self-describing HID pad parser & decoder (src/hid_pad.c, src/pad_maps.c).
 */
#include <stdio.h>
#include <string.h>

#include "hid_pad.h"
#include "pad_maps.h"

static int fails;
#define CHECK(c) do { if (!(c)) { printf("  FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)
#define CHECK_EQ(a, b) do { long _a = (long)(a), _b = (long)(b); \
    if (_a != _b) { printf("  FAIL %s:%d: %s == %s (%ld != %ld)\n", __FILE__, __LINE__, #a, #b, _a, _b); fails++; } } while (0)
#define CHECK_STR_HAS(a, b) do { const char *_a = (a), *_b = (b); \
    if (!_a || !_b || !strstr(_a, _b)) { printf("  FAIL %s:%d: %s contains %s (\"%s\")\n", \
        __FILE__, __LINE__, #a, #b, _a ? _a : "(null)"); fails++; } } while (0)

static const uint8_t vendor_desc[] = {
    0x06, 0x8c, 0x00, 0x09, 0x01, 0xa1, 0x01,
    0x85, 0x01, 0x09, 0x30, 0x15, 0x00, 0x26, 0xff, 0x00,
    0x75, 0x08, 0x95, 0x01, 0x81, 0x02, 0xc0,
};

/* Standard 11-button USB gamepad (report id 4). */
static const uint8_t pad_desc[] = {
    0x05, 0x01, 0x09, 0x05, 0xa1, 0x01,
    0x85, 0x04,
    0x05, 0x09, 0x19, 0x01, 0x29, 0x0b,
    0x15, 0x00, 0x25, 0x01, 0x75, 0x01, 0x95, 0x0b, 0x81, 0x02,
    0x75, 0x05, 0x95, 0x01, 0x81, 0x03,
    0x05, 0x01, 0x09, 0x39, 0x15, 0x00, 0x25, 0x07, 0x75, 0x08, 0x95, 0x01, 0x81, 0x42,
    0x09, 0x30, 0x09, 0x31, 0x09, 0x32, 0x09, 0x35,
    0x15, 0x00, 0x26, 0xff, 0x00, 0x75, 0x08, 0x95, 0x04, 0x81, 0x02,
    0xc0,
};

/* Output/Feature items interleaved before Input axes, plus a second Input Report ID 2:
 * Output/Feature must NOT shift Input bit offsets, and Report ID 2 must NOT corrupt
 * Report ID 1's payload_bits or fields. */
static const uint8_t mixed_io_desc[] = {
    0x05, 0x01, 0x09, 0x05, 0xa1, 0x01,
    0x85, 0x01,
    0x05, 0x09, 0x19, 0x01, 0x29, 0x08,
    0x15, 0x00, 0x25, 0x01, 0x75, 0x01, 0x95, 0x08, 0x81, 0x02,   /* 8 bits Input */
    /* 16 bits Output and 16 bits Feature on same Report ID 1 */
    0x05, 0x08, 0x09, 0x43, 0x75, 0x08, 0x95, 0x02, 0x91, 0x02,   /* Output */
    0x09, 0x44, 0x75, 0x08, 0x95, 0x02, 0xb1, 0x02,               /* Feature */
    /* Axes Input must start at bit_offset 8 (byte 1 of payload), NOT bit 40! */
    0x05, 0x01, 0x09, 0x30, 0x09, 0x31,
    0x15, 0x00, 0x26, 0xff, 0x00, 0x75, 0x08, 0x95, 0x02, 0x81, 0x02,
    /* Secondary Input Report ID 2 (64 bytes): must not inflate Report ID 1 payload_bits */
    0x85, 0x02, 0x09, 0x32, 0x75, 0x08, 0x95, 0x40, 0x81, 0x02,
    0xc0,
};

static const uint8_t nano_desc[] = {
    0x05, 0x01, 0x09, 0x05, 0xa1, 0x01,
    0x85, 0x01,
    0x05, 0x09, 0x19, 0x01, 0x29, 0x0f,
    0x15, 0x00, 0x25, 0x01, 0x75, 0x01, 0x95, 0x0f, 0x81, 0x02,
    0x75, 0x01, 0x95, 0x01, 0x81, 0x03,
    0x05, 0x01, 0x09, 0x39, 0x15, 0x01, 0x25, 0x08, 0x75, 0x08, 0x95, 0x01, 0x81, 0x42,
    0x05, 0x02, 0x09, 0xc5, 0x15, 0x00, 0x26, 0xff, 0x03, 0x75, 0x10, 0x95, 0x01, 0x81, 0x02,
    0x09, 0xc4, 0x15, 0x00, 0x26, 0xff, 0x03, 0x75, 0x10, 0x95, 0x01, 0x81, 0x02,
    0x05, 0x01, 0x09, 0x30, 0x09, 0x31, 0x09, 0x33, 0x09, 0x34,
    0x15, 0x00, 0x26, 0xff, 0x03, 0x75, 0x10, 0x95, 0x04, 0x81, 0x02,
    0xc0,
    0x05, 0x01, 0x09, 0x06, 0xa1, 0x01,
    0x85, 0x05, 0x05, 0x07, 0x19, 0xe0, 0x29, 0xe7,
    0x15, 0x00, 0x25, 0x01, 0x75, 0x01, 0x95, 0x08, 0x81, 0x02,
    0xc0,
    0x06, 0x45, 0xff, 0x09, 0x63, 0xa1, 0x01,
    0x85, 0x0c, 0x09, 0x01, 0x15, 0x00, 0x26, 0xff, 0x00,
    0x75, 0x08, 0x95, 0x01, 0x81, 0x02,
    0xc0,
};

static void test_parse_vendor_and_ok(void) {
    struct hid_pad pad;
    uint8_t junk[8] = { 0 };
    CHECK_EQ(hid_descriptor_ok(junk, 2), 0);
    CHECK_EQ(hid_descriptor_ok(junk, 8), 0);
    CHECK_EQ(hid_descriptor_ok(pad_desc, (int)sizeof pad_desc), 1);
    junk[0] = 0x05; junk[1] = 0x01;
    CHECK_EQ(hid_descriptor_ok(junk, 8), 1);

    CHECK_EQ(hid_parse_descriptor(vendor_desc, sizeof vendor_desc, 0x2dc8, 0x3107, &pad), 0);
    CHECK_STR_HAS(pad.why, "not a gamepad");
    CHECK_STR_HAS(pad.why, "0x008c");
}

static void test_standard_gamepad(void) {
    struct hid_pad pad;
    struct gc_input in;
    uint8_t r[16];

    CHECK_EQ(hid_parse_descriptor(pad_desc, sizeof pad_desc, 0x1234, 0x5678, &pad), 1);
    CHECK_EQ(pad.report_id, 4);
    CHECK_EQ(pad.map[1], GI_A);
    CHECK_EQ(pad.map[11], GI_XBOX);

    memset(r, 0, sizeof r);
    r[0] = 4; r[1] = 0x01; r[3] = 2; r[4] = 0; r[5] = 255; r[6] = 64; r[7] = 192;
    CHECK_EQ(hid_decode(&pad, r, sizeof r, &in), 1);
    CHECK_EQ(in.buttons, GI_BIT(GI_A) | GI_BIT(GI_RIGHT));
    CHECK_EQ(in.lx, 0); CHECK_EQ(in.ly, 255); CHECK_EQ(in.rx, 64); CHECK_EQ(in.ry, 192);
    r[0] = 5;
    CHECK_EQ(hid_decode(&pad, r, sizeof r, &in), 0);
}

static void test_output_feature_and_second_report_id(void) {
    struct hid_pad pad;
    struct gc_input in;
    uint8_t r[4] = { 0x01, 0x01, 0x20, 0xe0 };

    CHECK_EQ(hid_parse_descriptor(mixed_io_desc, sizeof mixed_io_desc, 0, 0, &pad), 1);
    CHECK_EQ(pad.report_id, 1);
    CHECK_EQ(pad.payload_bits, 24);              /* 8 bits buttons + 16 bits X/Y only */
    CHECK_EQ(pad.fields[1].bit_offset, 8);       /* Output/Feature did not shift Input */
    CHECK_EQ(hid_decode(&pad, r, sizeof r, &in), 1);
    CHECK_EQ(in.buttons, GI_BIT(GI_A));
    CHECK_EQ(in.lx, 0x20);
    CHECK_EQ(in.ly, 0xe0);
}

static void test_nano(void) {
    struct hid_pad pad;
    struct gc_input in;
    char text[256];
    uint8_t r[24];

    CHECK_EQ(hid_parse_descriptor(nano_desc, sizeof nano_desc, 0x045e, 0x0b4e, &pad), 1);
    CHECK_STR_HAS(pad.collections, "gamepad(0x05)");
    CHECK_STR_HAS(pad.collections, "keyboard(0x06)");
    CHECK_STR_HAS(pad.collections, "vendor(0xFF45/0x63)");
    CHECK_EQ(pad.others, 2);

    /* Hat 1..8: 0 is null (neutral, must NOT report GI_UP); 1=Up, 3=Right, 5=Down, 7=Left. */
    memset(r, 0, sizeof r);
    r[0] = 0x01; r[3] = 0;
    CHECK_EQ(hid_decode(&pad, r, sizeof r, &in), 1);
    CHECK_EQ(in.buttons, 0);
    r[3] = 1; CHECK_EQ(hid_decode(&pad, r, sizeof r, &in), 1); CHECK_EQ(in.buttons, GI_BIT(GI_UP));
    r[3] = 3; CHECK_EQ(hid_decode(&pad, r, sizeof r, &in), 1); CHECK_EQ(in.buttons, GI_BIT(GI_RIGHT));
    r[3] = 5; CHECK_EQ(hid_decode(&pad, r, sizeof r, &in), 1); CHECK_EQ(in.buttons, GI_BIT(GI_DOWN));
    r[3] = 7; CHECK_EQ(hid_decode(&pad, r, sizeof r, &in), 1); CHECK_EQ(in.buttons, GI_BIT(GI_LEFT));

    memset(r, 0, sizeof r);
    r[0] = 0x01; r[1] = 1u << 3; r[3] = 0;       /* usage 4 = X */
    CHECK_EQ(hid_decode(&pad, r, sizeof r, &in), 1);
    CHECK_EQ(in.buttons, GI_BIT(GI_X));

    memset(r, 0, sizeof r);
    r[0] = 0x01; r[2] = 1u << 4; r[3] = 0;       /* usage 13 = Guide */
    CHECK_EQ(hid_decode(&pad, r, sizeof r, &in), 1);
    CHECK_EQ(in.buttons, GI_BIT(GI_XBOX));

    memset(r, 0, sizeof r);
    r[0] = 0x01; r[3] = 0; r[4] = 0xff; r[5] = 0x03;  /* Brake = LT */
    CHECK_EQ(hid_decode(&pad, r, sizeof r, &in), 1);
    CHECK_EQ(in.lt, 255); CHECK_EQ(in.rt, 0);

    /* GameSir G7 SE (3537:1082): same Android/D-input button layout; digital b9/b10 ignored. */
    CHECK_EQ(hid_parse_descriptor(nano_desc, sizeof nano_desc, 0x3537, 0x1082, &pad), 1);
    CHECK_EQ(pad.map[4], GI_X);
    CHECK_EQ(pad.map[5], GI_Y);
    CHECK_EQ(pad.map[7], GI_LB);
    CHECK_EQ(pad.map[8], GI_RB);
    CHECK_EQ(pad.map[9], HID_MAP_NONE);
    CHECK_EQ(pad.map[10], HID_MAP_NONE);
    CHECK_EQ(pad.map[11], GI_VIEW);

    hid_map_text(&pad, text, sizeof text);
    CHECK(strstr(text, "=b3") == NULL);
    CHECK_STR_HAS(text, "A=b1");
    CHECK_STR_HAS(text, "X=b4");
    CHECK_STR_HAS(text, "Guide=b13");
}

static void test_fixture_dinput_all_bits(void) {
    char path[160], text[256];
    uint8_t d[1024];
    FILE *f;
    size_t n;
    struct hid_pad pad;
    struct gc_input in;

    static const struct { unsigned bit; uint32_t want; } cases[] = {
        {0, GI_BIT(GI_A)},     {1, GI_BIT(GI_B)},     {2, 0},
        {3, GI_BIT(GI_X)},     {4, GI_BIT(GI_Y)},     {5, 0},
        {6, GI_BIT(GI_LB)},    {7, GI_BIT(GI_RB)},    {8, 0},
        {9, 0},                {10, GI_BIT(GI_VIEW)}, {11, GI_BIT(GI_MENU)},
        {12, GI_BIT(GI_XBOX)}, {13, GI_BIT(GI_LS)},   {14, GI_BIT(GI_RS)},
    };

    snprintf(path, sizeof path, "%s/fixtures/8bitdo-dinput-145.bin", GC_TEST_DIR);
    f = fopen(path, "rb");
    if (!f) { printf("  skip 8bitdo-dinput-145.bin (absent)\n"); return; }
    n = fread(d, 1, sizeof d, f);
    fclose(f);
    CHECK_EQ(n, 145);

    CHECK_EQ(hid_parse_descriptor(d, n, 0x2dc8, 0x3105, &pad), 1);
    CHECK_STR_HAS(pad.collections, "gamepad(0x05)");
    CHECK_EQ(pad.report_id, 0x01);
    CHECK(hid_has_dx(&pad));
    CHECK_EQ(pad.un_seen, 0);

    hid_map_text(&pad, text, sizeof text);
    CHECK_STR_HAS(text, "A=b1");
    CHECK_STR_HAS(text, "X=b4");
    CHECK_STR_HAS(text, "Guide=b13");
    CHECK(strstr(text, "=b3") == NULL);
    CHECK(strstr(text, "=b9") == NULL);

    hid_axes_text(&pad, text, sizeof text);
    CHECK_STR_HAS(text, "X="); CHECK_STR_HAS(text, "Y=");
    CHECK_STR_HAS(text, "Z="); CHECK_STR_HAS(text, "Rz=");
    CHECK_STR_HAS(text, "LT="); CHECK_STR_HAS(text, "RT=");
    CHECK_STR_HAS(text, "hat=");

    for (unsigned i = 0; i < sizeof cases / sizeof cases[0]; i++) {
        uint8_t r[16];
        memset(r, 0, sizeof r);
        r[0] = 0x01;
        r[1 + cases[i].bit / 8] = (uint8_t)(1u << (cases[i].bit % 8));
        r[3] = 0x0f;
        r[4] = r[5] = r[6] = r[7] = 128;
        CHECK_EQ(hid_decode(&pad, r, 10, &in), 1);
        CHECK_EQ(in.buttons, cases[i].want);
        CHECK(!(in.buttons & (GI_BIT(GI_LT) | GI_BIT(GI_RT))));
    }

    /* Triggers on bytes 8 (RT / 0xC4) and 9 (LT / 0xC5). */
    uint8_t r[16];
    memset(r, 0, sizeof r);
    r[0] = 0x01; r[3] = 0x0f; r[4] = r[5] = r[6] = r[7] = 128;
    r[8] = 0xff; r[9] = 0x00;
    CHECK_EQ(hid_decode(&pad, r, 10, &in), 1);
    CHECK_EQ(in.rt, 255); CHECK_EQ(in.lt, 0); CHECK_EQ(in.buttons, 0);
    r[8] = 0x00; r[9] = 0xff;
    CHECK_EQ(hid_decode(&pad, r, 10, &in), 1);
    CHECK_EQ(in.lt, 255); CHECK_EQ(in.rt, 0); CHECK_EQ(in.buttons, 0);
}

static void test_stadia_and_consumer(void) {
    /* Synthetic Stadia-like descriptor: Report ID 3, 4-bit hat (0..7) + 4 pad,
     * 15 buttons declared individually in reverse order (b15..b1) + 1 pad,
     * 4 sticks (1..255), LT (0xC5) and RT (0xC4) (0..255). */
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
    struct hid_pad pad;
    struct gc_input in;

    CHECK_EQ(hid_parse_descriptor(stadia_desc, sizeof stadia_desc, 0x18d1, 0x9400, &pad), 1);
    CHECK_EQ(pad.report_id, 0x03);
    CHECK_STR_HAS(pad.map_name, "Stadia");

    /* Report matching SDL_hidapi_stadia.c layout:
     * r[1]=hat(0=Up), r[2]=0x50 (Guide|Back), r[3]=0x40 (A), r[4..7]=0x80, r[8]=LT, r[9]=RT. */
    uint8_t r[10] = { 0x03, 0x00, 0x50, 0x40, 0x80, 0x80, 0x80, 0x80, 0xc0, 0x40 };
    CHECK_EQ(hid_decode(&pad, r, sizeof r, &in), 1);
    CHECK_EQ(in.buttons, GI_BIT(GI_UP) | GI_BIT(GI_XBOX) | GI_BIT(GI_VIEW) | GI_BIT(GI_A));
    CHECK_EQ(in.lt, 0xc0);
    CHECK_EQ(in.rt, 0x40);

    /* Consumer Page 0x0C (AC Home 0x0223, AC Back 0x0224, Menu 0x0040). */
    static const uint8_t consumer_desc[] = {
        0x05, 0x01, 0x09, 0x05, 0xa1, 0x01,
        0x05, 0x01, 0x09, 0x30, 0x15, 0x00, 0x26, 0xff, 0x00, 0x75, 0x08, 0x95, 0x01, 0x81, 0x02,
        0x05, 0x0c, 0x0a, 0x23, 0x02, 0x0a, 0x24, 0x02, 0x09, 0x40,
        0x15, 0x00, 0x25, 0x01, 0x75, 0x01, 0x95, 0x03, 0x81, 0x02,
        0x75, 0x05, 0x95, 0x01, 0x81, 0x01,
        0xc0
    };
    CHECK_EQ(hid_parse_descriptor(consumer_desc, sizeof consumer_desc, 0x9999, 0x0001, &pad), 1);
    uint8_t cr[2] = { 0x80, 0x07 };
    CHECK_EQ(hid_decode(&pad, cr, sizeof cr, &in), 1);
    CHECK_EQ(in.buttons, GI_BIT(GI_XBOX) | GI_BIT(GI_VIEW) | GI_BIT(GI_MENU));
}

int main(void) {
    test_parse_vendor_and_ok();
    test_standard_gamepad();
    test_output_feature_and_second_report_id();
    test_nano();
    test_fixture_dinput_all_bits();
    test_stadia_and_consumer();
    if (fails) { printf("test_hid: %d check(s) failed\n", fails); return 1; }
    printf("test_hid: all checks passed\n");
    return 0;
}
