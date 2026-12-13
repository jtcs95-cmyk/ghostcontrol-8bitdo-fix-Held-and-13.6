/* SPDX-License-Identifier: GPL-3.0-or-later
 * Byte-for-byte unit tests for rumble encoders and rate/error state machine.
 */
#include <stdio.h>
#include <string.h>

#include "rumble.h"

static int fails;
#define CHECK(c) do { if (!(c)) { printf("  FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)
#define CHECK_EQ(a, b) do { long _a = (long)(a), _b = (long)(b); \
    if (_a != _b) { printf("  FAIL %s:%d: %s == %s (%ld != %ld)\n", __FILE__, __LINE__, #a, #b, _a, _b); fails++; } } while (0)

static void test_encoders(void) {
    uint8_t pkt[RUMBLE_MAX];

    /* XInput: 00 08 00 <large> <small> 00 00 00 */
    CHECK_EQ(rumble_encode(GC_KIND_XINPUT, 0x2dc8, 0x3106, 200, 90, 3, pkt), 8);
    CHECK_EQ(pkt[0], 0x00); CHECK_EQ(pkt[1], 0x08); CHECK_EQ(pkt[2], 0x00);
    CHECK_EQ(pkt[3], 200);  CHECK_EQ(pkt[4], 90);
    CHECK_EQ(pkt[5], 0x00); CHECK_EQ(pkt[6], 0x00); CHECK_EQ(pkt[7], 0x00);

    /* GIP: 13-byte command 0x09 with 0..100% scaling */
    CHECK_EQ(rumble_encode(GC_KIND_GIP, 0x045e, 0x0b12, 255, 128, 7, pkt), 13);
    CHECK_EQ(pkt[0], 0x09); CHECK_EQ(pkt[2], 7); CHECK_EQ(pkt[5], 0x0f);
    CHECK_EQ(pkt[8], 100);  CHECK_EQ(pkt[9], 50);
    CHECK_EQ(pkt[10], 0xff); CHECK_EQ(pkt[12], 0xeb);

    /* DS4: 32-byte report 0x05, flag 0x01 (rumble only), [4]=small, [5]=large */
    CHECK_EQ(rumble_encode(GC_KIND_DS4, 0x146b, 0x0d06, 220, 110, 0, pkt), 32);
    CHECK_EQ(pkt[0], 0x05); CHECK_EQ(pkt[1], 0x01);
    CHECK_EQ(pkt[4], 110);  CHECK_EQ(pkt[5], 220);

    /* Switch Pro: 10-byte report 0x10; zero = neutral 00 01 40 40 on both sides */
    CHECK_EQ(rumble_encode(GC_KIND_SWITCH, 0x057e, 0x2009, 0, 0, 0x15, pkt), 10);
    CHECK_EQ(pkt[0], 0x10); CHECK_EQ(pkt[1], 0x05);
    CHECK_EQ(pkt[2], 0x00); CHECK_EQ(pkt[3], 0x01); CHECK_EQ(pkt[4], 0x40); CHECK_EQ(pkt[5], 0x40);
    CHECK_EQ(pkt[6], 0x00); CHECK_EQ(pkt[7], 0x01); CHECK_EQ(pkt[8], 0x40); CHECK_EQ(pkt[9], 0x40);

    /* Switch Pro non-zero produces non-neutral bytes on active side(s) */
    CHECK_EQ(rumble_encode(GC_KIND_SWITCH, 0x057e, 0x2009, 200, 0, 1, pkt), 10);
    CHECK(pkt[3] != 0x01);
    CHECK_EQ(pkt[6], 0x00); CHECK_EQ(pkt[7], 0x01); CHECK_EQ(pkt[8], 0x40); CHECK_EQ(pkt[9], 0x40);

    /* Google Stadia HID: 5-byte report 0x05 */
    CHECK_EQ(rumble_encode(GC_KIND_HID, 0x18d1, 0x9400, 180, 75, 0, pkt), 5);
    CHECK_EQ(pkt[0], 0x05); CHECK_EQ(pkt[2], 180); CHECK_EQ(pkt[4], 75);

    /* Generic HID without known rumble report returns 0 */
    CHECK_EQ(rumble_encode(GC_KIND_HID, 0x1234, 0x5678, 180, 75, 0, pkt), 0);

    /* Per-motor intensity scaling (0..200%, clamped to 255) */
    CHECK_EQ(rumble_scale(200, 0), 0);
    CHECK_EQ(rumble_scale(200, 50), 100);
    CHECK_EQ(rumble_scale(200, 100), 200);
    CHECK_EQ(rumble_scale(80, 200), 160);
    CHECK_EQ(rumble_scale(200, 200), 255);
    CHECK_EQ(rumble_scale(255, 100), 255);
}

static void test_state_machine(void) {
    struct rumble_state st;
    memset(&st, 0, sizeof st);

    /* Silence when already at zero does not send. */
    CHECK_EQ(rumble_should_send(&st, 0, 0, 1000), 0);

    /* First non-zero change sends immediately. */
    CHECK_EQ(rumble_should_send(&st, 150, 0, 1000), 1);
    rumble_record(&st, 150, 0, 1, 1000);
    CHECK_EQ(st.seq, 1);

    /* Same level inside keepalive window does not resend; keepalive at +1000 ms does. */
    CHECK_EQ(rumble_should_send(&st, 150, 0, 1500), 0);
    CHECK_EQ(rumble_should_send(&st, 150, 0, 2000), 1);

    /* Dropping to zero sends immediately even inside the 16 ms poll interval. */
    CHECK_EQ(rumble_should_send(&st, 0, 0, 1002), 1);
    rumble_record(&st, 0, 0, 1, 1002);
    CHECK_EQ(rumble_should_send(&st, 0, 0, 1003), 0);

    /* 5 consecutive write errors disable rumble for this slot. */
    for (int i = 0; i < RUMBLE_MAX_ERRS - 1; i++) {
        rumble_record(&st, 100, 100, 0, 2000 + i * 20);
        CHECK_EQ(st.disabled, 0);
    }
    rumble_record(&st, 100, 100, 0, 3000);
    CHECK_EQ(st.disabled, 1);
    CHECK_EQ(rumble_should_send(&st, 200, 200, 4000), 0);
}

int main(void) {
    test_encoders();
    test_state_machine();
    if (fails) { printf("test_rumble: %d check(s) failed\n", fails); return 1; }
    printf("test_rumble: all checks passed\n");
    return 0;
}
