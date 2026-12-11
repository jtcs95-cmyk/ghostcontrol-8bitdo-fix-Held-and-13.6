/* SPDX-License-Identifier: GPL-3.0-or-later
 * The USB descriptor guard (gc_usb_parse_config, a pure function in
 * src/usb_guard.h), on synthetic configuration descriptors built by hand.
 *
 * A configuration is: 9-byte header, then interfaces, each followed by its
 * endpoints. Nothing here touches a device.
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
    buf[0] = 9; buf[1] = 2; buf[4] = (uint8_t)n_ifaces; buf[5] = 1;   /* value */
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
static int parse(unsigned want, struct gc_usb_identity *id) {
    fix_len();
    memset(id, 0, sizeof *id);
    return gc_usb_parse_config(buf, len, want, -1, id);
}

/* The device class gate: the Xbox Nano reports 0xef (composite) and its pad sits on a
 * plain HID interface inside, so that class must pass — garbage still will not. */
static void test_device_class(void) {
    CHECK_EQ(gc_usb_class_ok(0x00), 1);
    CHECK_EQ(gc_usb_class_ok(0x03), 1);
    CHECK_EQ(gc_usb_class_ok(0xff), 1);
    CHECK_EQ(gc_usb_class_ok(0xef), 1);          /* composite / IAD */
    CHECK_EQ(gc_usb_class_ok(0x08), 0);          /* storage */
    CHECK_EQ(gc_usb_class_ok(0x09), 0);          /* hub */
    CHECK_EQ(gc_usb_class_ok(0x01), 0);          /* audio */
    CHECK_EQ(gc_usb_class_ok(0xe0), 0);          /* wireless */
}

int main(void) {
    struct gc_usb_identity id;

    test_device_class();

    /* ── accepted ─────────────────────────────────────────────────────── */
    reset(1); iface(0, 0, 2, 0x03, 0x00, 0x00);
    ep(0x81, 0x03, 64, 1); ep(0x01, 0x03, 64, 1);
    CHECK_EQ(parse(GC_KIND_SWITCH, &id), GC_USB_YES);
    CHECK_EQ(id.in_ep, 0x81);
    CHECK_EQ(id.out_ep, 0x01);
    CHECK_EQ(id.iface_index, 0);

    /* DualShock 4: IN 64 is enough, the OUT endpoint is optional. */
    reset(1); iface(0, 0, 1, 0x03, 0x00, 0x00);
    ep(0x81, 0x03, 64, 1);
    CHECK_EQ(parse(GC_KIND_DS4, &id), GC_USB_YES);
    CHECK_EQ(id.in_ep, 0x81);
    CHECK_EQ(id.out_ep, 0);

    /* XInput: ff/5d/01, interrupt IN of 32 bytes, OUT recorded but not required. */
    reset(1); iface(0, 0, 2, 0xff, 0x5d, 0x01);
    ep(0x81, 0x03, 32, 4); ep(0x02, 0x03, 32, 4);
    CHECK_EQ(parse(GC_KIND_XINPUT, &id), GC_USB_YES);
    CHECK_EQ(id.in_ep, 0x81);
    CHECK_EQ(id.out_ep, 0x02);
    reset(1); iface(0, 0, 1, 0xff, 0x5d, 0x01);
    ep(0x81, 0x03, 32, 4);
    CHECK_EQ(parse(GC_KIND_XINPUT, &id), GC_USB_YES);

    /* GIP: ff/47/d0 with both directions. */
    reset(1); iface(0, 0, 2, 0xff, 0x47, 0xd0);
    ep(0x81, 0x03, 64, 4); ep(0x02, 0x03, 64, 4);
    CHECK_EQ(parse(GC_KIND_GIP, &id), GC_USB_YES);

    /* Two interfaces: the pad is the second one, the first is a keyboard side
     * (HID, protocol 1), which is refused. */
    reset(2);
    iface(0, 0, 1, 0x03, 0x01, 0x01); ep(0x81, 0x03, 8, 10);   /* keyboard */
    iface(1, 0, 1, 0x03, 0x00, 0x00); ep(0x82, 0x03, 64, 1);
    CHECK_EQ(parse(GC_KIND_DS4, &id), GC_USB_YES);
    CHECK_EQ(id.iface_index, 1);
    CHECK_EQ(id.in_ep, 0x82);

    /* ── the buses the console actually showed, so the paths cannot be confused ── */
    /* 2dc8:3107 IDLE: one HID interface 03/00/00 with a 64-byte IN. The DualShock 4
     * guess takes it and XInput cannot (there is no vendor interface in it). The Switch
     * rule would also take this shape — which is why the guard only ever asks the Switch
     * protocol by its id (057e:2009), never as an interface guess. */
    reset(1); iface(0, 0, 2, 0x03, 0x00, 0x00);
    ep(0x81, 0x03, 64, 8); ep(0x02, 0x03, 64, 8);
    CHECK_EQ(parse(GC_KIND_DS4, &id), GC_USB_YES);
    CHECK_EQ((int)id.iface_index, 0);
    CHECK(parse(GC_KIND_XINPUT, &id) != GC_USB_YES);

    /* 2dc8:3106 X-mode: the pad on the vendor interface 0xff/0x5d/0x01 (32-byte IN), a
     * boot keyboard 03/01/01 next to it. XInput is the pick, and the keyboard can never
     * be read as a DualShock 4 (its subclass/protocol are not 0). */
    reset(2);
    iface(0, 0, 2, 0xff, 0x5d, 0x01); ep(0x81, 0x03, 32, 1); ep(0x02, 0x03, 32, 1);
    iface(1, 0, 1, 0x03, 0x01, 0x01); ep(0x83, 0x03, 16, 8);
    CHECK_EQ(parse(GC_KIND_XINPUT, &id), GC_USB_YES);
    CHECK_EQ((int)id.iface_index, 0);
    CHECK_EQ(id.in_ep, 0x81);
    CHECK(parse(GC_KIND_DS4, &id) != GC_USB_YES);

    /* 057e:2009 Switch: HID 03/00/00 with a 64-byte IN and an OUT on 0x01/0x02. That is
     * the one shape the DualShock 4 rule also accepts, which is why the guard asks the
     * Switch protocol first, by the id, before the interface guesses. */
    reset(1); iface(0, 0, 2, 0x03, 0x00, 0x00);
    ep(0x81, 0x03, 64, 1); ep(0x02, 0x03, 64, 1);
    CHECK_EQ(parse(GC_KIND_SWITCH, &id), GC_USB_YES);
    CHECK_EQ(parse(GC_KIND_DS4, &id), GC_USB_YES);

    /* ── refused ──────────────────────────────────────────────────────── */
    /* Storage (0x08) and hub (0x09) are named as such. */
    reset(1); iface(0, 0, 2, 0x08, 0x06, 0x50);
    ep(0x81, 0x02, 512, 0); ep(0x02, 0x02, 512, 0);
    CHECK_EQ(parse(GC_KIND_DS4, &id), GC_USB_STORAGE);
    reset(1); iface(0, 0, 1, 0x09, 0x00, 0x00); ep(0x81, 0x03, 2, 12);
    CHECK_EQ(parse(GC_KIND_SWITCH, &id), GC_USB_STORAGE);

    /* Audio (0x01) and anything else unknown: not ours, ever. */
    reset(1); iface(0, 0, 1, 0x01, 0x01, 0x00); ep(0x81, 0x03, 64, 1);
    CHECK(parse(GC_KIND_SWITCH, &id) != GC_USB_YES);
    reset(1); iface(0, 0, 1, 0x07, 0x01, 0x02); ep(0x81, 0x02, 64, 0);
    CHECK(parse(GC_KIND_GIP, &id) != GC_USB_YES);

    /* GIP without an OUT endpoint is refused (it needs both). */
    reset(1); iface(0, 0, 1, 0xff, 0x47, 0xd0); ep(0x81, 0x03, 64, 4);
    CHECK_EQ(parse(GC_KIND_GIP, &id), GC_USB_NO);

    /* Wrong interface count in the header. */
    reset(2); iface(0, 0, 1, 0x03, 0x00, 0x00); ep(0x81, 0x03, 64, 1);
    CHECK_EQ(parse(GC_KIND_DS4, &id), GC_USB_INVALID);

    /* Endpoint count in the interface does not match what follows. */
    reset(1); iface(0, 0, 2, 0x03, 0x00, 0x00); ep(0x81, 0x03, 64, 1);
    CHECK_EQ(parse(GC_KIND_DS4, &id), GC_USB_INVALID);

    /* Truncated: the total length claims more than we have. */
    reset(1); iface(0, 0, 1, 0x03, 0x00, 0x00); ep(0x81, 0x03, 64, 1);
    fix_len();
    buf[2] = (uint8_t)((len + 8) & 0xff);
    buf[3] = (uint8_t)(((len + 8) >> 8) & 0xff);
    memset(&id, 0, sizeof id);
    CHECK_EQ(gc_usb_parse_config(buf, len, GC_KIND_DS4, -1, &id), GC_USB_INVALID);

    /* A descriptor that walks off its own end. */
    reset(1); iface(0, 0, 1, 0x03, 0x00, 0x00); ep(0x81, 0x03, 64, 1);
    fix_len();
    len -= 3;                                  /* cut the endpoint in half */
    memset(&id, 0, sizeof id);
    CHECK_EQ(gc_usb_parse_config(buf, len, GC_KIND_DS4, -1, &id), GC_USB_INVALID);

    /* alt != 0 on the first interface: refused (the pad never sits on an alt). */
    reset(1); iface(0, 1, 1, 0x03, 0x00, 0x00); ep(0x81, 0x03, 64, 1);
    CHECK_EQ(parse(GC_KIND_DS4, &id), GC_USB_INVALID);

    /* A composite device (class 0xef on the device, HID inside) — the Nano's shape:
     * the interface checks are the ones that decide, and they still do. */
    reset(1); iface(0, 0, 1, 0x03, 0x00, 0x00); ep(0x81, 0x03, 64, 1);
    CHECK_EQ(parse(GC_KIND_DS4, &id), GC_USB_YES);
    reset(1); iface(0, 0, 1, 0x03, 0x01, 0x01); ep(0x81, 0x03, 8, 10);   /* a keyboard */
    CHECK(parse(GC_KIND_DS4, &id) != GC_USB_YES);

    /* Nothing at all, and NULL. */
    memset(&id, 0, sizeof id);
    CHECK_EQ(gc_usb_parse_config(NULL, 32, GC_KIND_DS4, -1, &id), GC_USB_INVALID);
    CHECK_EQ(gc_usb_parse_config(buf, 8, GC_KIND_DS4, -1, &id), GC_USB_INVALID);

    if (fails) { printf("test_guard: %d check(s) failed\n", fails); return 1; }
    printf("test_guard: all checks passed\n");
    return 0;
}
