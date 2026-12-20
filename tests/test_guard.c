/* SPDX-License-Identifier: GPL-3.0-or-later
 * USB descriptor guard (src/usb_guard.h) host tests.
 */
#include <stdio.h>
#include <string.h>

#include "usb_guard.h"

static int fails;
#define CHECK(c) do { if (!(c)) { printf("  FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)
#define CHECK_EQ(a, b) do { long _a = (long)(a), _b = (long)(b); \
    if (_a != _b) { printf("  FAIL %s:%d: %s == %s (%ld != %ld)\n", __FILE__, __LINE__, #a, #b, _a, _b); fails++; } } while (0)

static uint8_t buf[256];
static size_t len;

static void reset(unsigned n_ifaces) {
    memset(buf, 0, sizeof buf);
    buf[0] = 9; buf[1] = 2; buf[4] = (uint8_t)n_ifaces; buf[5] = 1;
    buf[6] = 0; buf[7] = 0x80; buf[8] = 50;
    len = 9;
}
static void iface(unsigned num, unsigned alt, unsigned neps,
                  unsigned cls, unsigned sub, unsigned proto) {
    uint8_t *d = buf + len;
    d[0] = 9; d[1] = 4; d[2] = (uint8_t)num; d[3] = (uint8_t)alt;
    d[4] = (uint8_t)neps; d[5] = (uint8_t)cls; d[6] = (uint8_t)sub; d[7] = (uint8_t)proto;
    len += 9;
}
static void ep(unsigned addr, unsigned attr, unsigned packet, unsigned interval) {
    uint8_t *d = buf + len;
    d[0] = 7; d[1] = 5; d[2] = (uint8_t)addr; d[3] = (uint8_t)attr;
    d[4] = (uint8_t)(packet & 0xff); d[5] = (uint8_t)((packet >> 8) & 0xff);
    d[6] = (uint8_t)interval;
    len += 7;
}
static void fix_len(void) {
    buf[2] = (uint8_t)(len & 0xff);
    buf[3] = (uint8_t)((len >> 8) & 0xff);
}
static int parse_if(unsigned want, int want_iface, struct gc_usb_identity *id) {
    fix_len();
    memset(id, 0, sizeof *id);
    return gc_usb_parse_config(buf, len, want, want_iface, id);
}
static int parse(unsigned want, struct gc_usb_identity *id) {
    return parse_if(want, -1, id);
}

static void test_device_class_and_ids(void) {
    int sony = 0;

    CHECK_EQ(gc_usb_class_ok(0x00), 1);
    CHECK_EQ(gc_usb_class_ok(0x03), 1);
    CHECK_EQ(gc_usb_class_ok(0xff), 1);
    CHECK_EQ(gc_usb_class_ok(0xef), 1);          /* composite / IAD (Xbox Nano) */
    CHECK_EQ(gc_usb_class_ok(0x08), 0);          /* storage */
    CHECK_EQ(gc_usb_class_ok(0x09), 0);          /* hub */
    CHECK_EQ(gc_usb_class_ok(0x01), 0);          /* audio */
    CHECK_EQ(gc_usb_class_ok(0xe0), 0);          /* wireless */

    /* 8BitDo IDLE receivers must be skipped before opening */
    CHECK_EQ(gc_usb_is_idle_adapter(0x2dc8, 0x3107), 1);
    CHECK_EQ(gc_usb_is_idle_adapter(0x2dc8, 0x207d), 1);
    CHECK_EQ(gc_usb_is_idle_adapter(0x2dc8, 0x3106), 0);
    CHECK_EQ(gc_usb_is_idle_adapter(0x2dc8, 0x3105), 0);
    CHECK_EQ(gc_usb_is_idle_adapter(0x2dc8, 0x2069), 0);

    /* Switch Pro & NSO pads */
    CHECK_EQ(gc_usb_kind_by_id(0x057e, 0x2009, &sony), GC_KIND_SWITCH);
    CHECK_EQ(sony, 0);
    CHECK_EQ(gc_usb_kind_by_id(0x057e, 0x2017, &sony), GC_KIND_SWITCH);

    /* Sony DS4 marked sony=1; explicit third-party DS4 clones marked sony=0 */
    CHECK_EQ(gc_usb_kind_by_id(0x054c, 0x05c4, &sony), GC_KIND_DS4);
    CHECK_EQ(sony, 1);
    CHECK_EQ(gc_usb_kind_by_id(0x054c, 0x09cc, &sony), GC_KIND_DS4);
    CHECK_EQ(sony, 1);
    CHECK_EQ(gc_usb_kind_by_id(0x146b, 0x0d06, &sony), GC_KIND_DS4);
    CHECK_EQ(sony, 0);
    CHECK_EQ(gc_usb_kind_by_id(0x3285, 0x0d16, &sony), GC_KIND_DS4);
    CHECK_EQ(sony, 0);

    /* Native Sony controllers (DualSense, Edge, Access) skip generic HID; DS4 does not */
    gc_usb_kind_by_id(0x054c, 0x0ce6, &sony); CHECK_EQ(gc_usb_is_sony_native(0x054c, sony), 1);
    gc_usb_kind_by_id(0x054c, 0x0df2, &sony); CHECK_EQ(gc_usb_is_sony_native(0x054c, sony), 1);
    gc_usb_kind_by_id(0x054c, 0x0e5f, &sony); CHECK_EQ(gc_usb_is_sony_native(0x054c, sony), 1);
    gc_usb_kind_by_id(0x054c, 0x09cc, &sony); CHECK_EQ(gc_usb_is_sony_native(0x054c, sony), 0);
    gc_usb_kind_by_id(0x054c, 0x05c4, &sony); CHECK_EQ(gc_usb_is_sony_native(0x054c, sony), 0);
    gc_usb_kind_by_id(0x2dc8, 0x3105, &sony); CHECK_EQ(gc_usb_is_sony_native(0x2dc8, sony), 0);

    /* Arbitrary unknown VID:PID is NOT guessed as DS4 */
    CHECK_EQ(gc_usb_kind_by_id(0x1234, 0x5678, &sony), GC_KIND_NONE);
    CHECK_EQ(sony, 0);

    /* 8BitDo (0x2dc8) is a GIP vendor, so by_id returns GIP; X-mode/D-input have no
     * ff/47/d0 interface and fall through cleanly to XInput / HID. */
    CHECK_EQ(gc_usb_kind_by_id(0x2dc8, 0x3106, &sony), GC_KIND_GIP);
    CHECK_EQ(gc_usb_kind_by_id(0x2dc8, 0x3105, &sony), GC_KIND_GIP);
}

int main(void) {
    struct gc_usb_identity id;

    test_device_class_and_ids();

    /* Switch */
    reset(1); iface(0, 0, 2, 0x03, 0x00, 0x00);
    ep(0x81, 0x03, 64, 1); ep(0x01, 0x03, 64, 1);
    CHECK_EQ(parse(GC_KIND_SWITCH, &id), GC_USB_YES);
    CHECK_EQ(id.in_ep, 0x81);
    CHECK_EQ(id.out_ep, 0x01);
    CHECK_EQ(id.iface_index, 0);

    /* Explicit DS4: IN 64 is enough, OUT optional */
    reset(1); iface(0, 0, 1, 0x03, 0x00, 0x00);
    ep(0x81, 0x03, 64, 1);
    CHECK_EQ(parse(GC_KIND_DS4, &id), GC_USB_YES);
    CHECK_EQ(id.in_ep, 0x81);
    CHECK_EQ(id.out_ep, 0);

    /* XInput: ff/5d/01, interrupt IN <= 32 B, OUT optional */
    reset(1); iface(0, 0, 2, 0xff, 0x5d, 0x01);
    ep(0x81, 0x03, 32, 4); ep(0x02, 0x03, 32, 4);
    CHECK_EQ(parse(GC_KIND_XINPUT, &id), GC_USB_YES);
    CHECK_EQ(id.in_ep, 0x81);
    CHECK_EQ(id.out_ep, 0x02);
    reset(1); iface(0, 0, 1, 0xff, 0x5d, 0x01);
    ep(0x81, 0x03, 32, 4);
    CHECK_EQ(parse(GC_KIND_XINPUT, &id), GC_USB_YES);

    /* GIP: ff/47/d0 with both directions */
    reset(1); iface(0, 0, 2, 0xff, 0x47, 0xd0);
    ep(0x81, 0x03, 64, 4); ep(0x02, 0x03, 64, 4);
    CHECK_EQ(parse(GC_KIND_GIP, &id), GC_USB_YES);

    /* 2dc8:3106 X-mode: pad on ff/5d/01 + boot keyboard 03/01/01 */
    reset(2);
    iface(0, 0, 2, 0xff, 0x5d, 0x01); ep(0x81, 0x03, 32, 1); ep(0x02, 0x03, 32, 1);
    iface(1, 0, 1, 0x03, 0x01, 0x01); ep(0x83, 0x03, 16, 8);
    CHECK_EQ(parse(GC_KIND_GIP, &id), GC_USB_NO);
    CHECK_EQ(parse(GC_KIND_XINPUT, &id), GC_USB_YES);
    CHECK_EQ(id.iface_index, 0);
    CHECK_EQ(id.in_ep, 0x81);
    CHECK_EQ(id.out_ep, 0x02);
    CHECK(parse(GC_KIND_HID, &id) != GC_USB_YES);

    /* 2dc8:3105 D-input: plain HID 03/00/00 */
    reset(1); iface(0, 0, 2, 0x03, 0x00, 0x00);
    ep(0x81, 0x03, 64, 4); ep(0x02, 0x03, 64, 4);
    CHECK_EQ(parse(GC_KIND_GIP, &id), GC_USB_NO);
    CHECK_EQ(parse(GC_KIND_XINPUT, &id), GC_USB_NO);
    CHECK_EQ(parse(GC_KIND_HID, &id), GC_USB_YES);

    /* Multi-interface HID (G7 SE): want_iface selects interface 1 over 0 */
    reset(2);
    iface(0, 0, 1, 0x03, 0x00, 0x00); ep(0x81, 0x03, 64, 4);
    iface(1, 0, 1, 0x03, 0x00, 0x00); ep(0x82, 0x03, 64, 4);
    CHECK_EQ(parse_if(GC_KIND_HID, 1, &id), GC_USB_YES);
    CHECK_EQ(id.iface_index, 1);
    CHECK_EQ(id.in_ep, 0x82);

    /* Storage and hub refused */
    reset(1); iface(0, 0, 2, 0x08, 0x06, 0x50);
    ep(0x81, 0x02, 512, 0); ep(0x02, 0x02, 512, 0);
    CHECK_EQ(parse(GC_KIND_HID, &id), GC_USB_STORAGE);
    reset(1); iface(0, 0, 1, 0x09, 0x00, 0x00); ep(0x81, 0x03, 2, 12);
    CHECK_EQ(parse(GC_KIND_SWITCH, &id), GC_USB_STORAGE);

    /* Audio, printer, boot keyboard refused */
    reset(1); iface(0, 0, 1, 0x01, 0x01, 0x00); ep(0x81, 0x03, 64, 1);
    CHECK(parse(GC_KIND_HID, &id) != GC_USB_YES);
    reset(1); iface(0, 0, 1, 0x03, 0x01, 0x01); ep(0x81, 0x03, 8, 10);
    CHECK(parse(GC_KIND_HID, &id) != GC_USB_YES);

    /* GIP without OUT refused */
    reset(1); iface(0, 0, 1, 0xff, 0x47, 0xd0); ep(0x81, 0x03, 64, 4);
    CHECK_EQ(parse(GC_KIND_GIP, &id), GC_USB_NO);

    /* Malformed descriptors */
    reset(2); iface(0, 0, 1, 0x03, 0x00, 0x00); ep(0x81, 0x03, 64, 1);
    CHECK_EQ(parse(GC_KIND_HID, &id), GC_USB_INVALID);
    reset(1); iface(0, 0, 2, 0x03, 0x00, 0x00); ep(0x81, 0x03, 64, 1);
    CHECK_EQ(parse(GC_KIND_HID, &id), GC_USB_INVALID);
    reset(1); iface(0, 1, 1, 0x03, 0x00, 0x00); ep(0x81, 0x03, 64, 1);
    CHECK_EQ(parse(GC_KIND_HID, &id), GC_USB_INVALID);
    CHECK_EQ(gc_usb_parse_config(NULL, 32, GC_KIND_HID, -1, &id), GC_USB_INVALID);
    CHECK_EQ(gc_usb_parse_config(buf, 8, GC_KIND_HID, -1, &id), GC_USB_INVALID);

    if (fails) { printf("test_guard: %d check(s) failed\n", fails); return 1; }
    printf("test_guard: all checks passed\n");
    return 0;
}
