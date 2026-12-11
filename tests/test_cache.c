/* SPDX-License-Identifier: GPL-3.0-or-later
 * The descriptor is read once, while the node is fresh — and never again.
 *
 * On the console the D-input adapter answered 145 bytes during the scan and `2 bytes`
 * or `-5` (EIO) once a driver had claimed it. The cache is what keeps the one answer
 * that exists; these checks count the reads, so a regression that goes back to asking
 * a claimed device fails here instead of on someone's console.
 */
#include <errno.h>
#include <stdio.h>
#include <string.h>

#include "hid_cache.h"
#include "hid_pad.h"
#include "pad_maps.h"
#include "pad_rules.h"

static int fails;
#define CHECK(c) do { if (!(c)) { printf("  FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)
#define CHECK_EQ(a, b) do { long _a = (long)(a), _b = (long)(b); \
    if (_a != _b) { printf("  FAIL %s:%d: %s == %s (%ld != %ld)\n", __FILE__, __LINE__, #a, #b, _a, _b); fails++; } } while (0)
#define CHECK_STR_HAS(a, b) do { const char *_a = (a), *_b = (b); \
    if (!_a || !_b || !strstr(_a, _b)) { printf("  FAIL %s:%d: %s contains %s (\"%s\")\n", \
        __FILE__, __LINE__, #a, #b, _a ? _a : "(null)"); fails++; } } while (0)

/* A descriptor both parsers agree on: a plain USB gamepad, X/Y/Z/Rz + hat + 11 buttons. */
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

/* The Nano's gamepad report, enough for the table to prove itself. */
static const uint8_t nano_desc[] = {
    0x05, 0x01, 0x09, 0x05, 0xa1, 0x01, 0x85, 0x01,
    0x05, 0x09, 0x19, 0x01, 0x29, 0x0f,
    0x15, 0x00, 0x25, 0x01, 0x75, 0x01, 0x95, 0x0f, 0x81, 0x02,
    0x75, 0x01, 0x95, 0x01, 0x81, 0x03,
    0x05, 0x01, 0x09, 0x39, 0x15, 0x00, 0x25, 0x07, 0x75, 0x08, 0x95, 0x01, 0x81, 0x42,
    0x05, 0x02, 0x09, 0xc5, 0x15, 0x00, 0x26, 0xff, 0x03, 0x75, 0x10, 0x95, 0x01, 0x81, 0x02,
    0x09, 0xc4, 0x15, 0x00, 0x26, 0xff, 0x03, 0x75, 0x10, 0x95, 0x01, 0x81, 0x02,
    0xc0,
};

struct fake {
    int calls;
    int result;                /* what the read returns: bytes, 0 or -errno */
    const uint8_t *desc;
    int desc_len;
    int last_iface;
};

static int fake_read(int fd, unsigned iface, uint8_t *buf, size_t len, void *ctx) {
    struct fake *f = ctx;
    (void)fd;
    f->calls++;
    f->last_iface = (int)iface;
    if (f->result <= 0) return f->result;
    if ((size_t)f->desc_len > len) return -EINVAL;
    memcpy(buf, f->desc, (size_t)f->desc_len);
    return f->desc_len;
}

/* Read once, before the claim; the next slot takes the copy. */
static void test_read_once(void) {
    struct fake f = { 0, 1, pad_desc, (int)sizeof pad_desc, -1 };
    struct hid_pad pad;
    const struct hid_cache_entry *ce;

    hid_cache_reset();
    CHECK_EQ(hid_cache_probe(7, 0x1234, 0x5678, 0, fake_read, &f), (long)sizeof pad_desc);
    CHECK_EQ(f.calls, 1);                       /* exactly one control request */
    CHECK_EQ(f.last_iface, 0);

    /* Now the device is claimed (detach happened) — from here the node is useless for
     * control transfers, and the cache is the only thing left. */
    hid_cache_claim(0x1234, 0x5678, 0);
    ce = hid_cache_get(0x1234, 0x5678, 0);
    CHECK(ce != 0);
    CHECK_EQ(ce->len, (long)sizeof pad_desc);
    CHECK_EQ(hid_cache_probe(7, 0x1234, 0x5678, 0, fake_read, &f), -1);   /* too late */
    CHECK_EQ(f.calls, 1);                       /* no read after the claim */

    /* A second slot on the same device (the DS4 trial handed it over) uses the copy. */
    CHECK_EQ(hid_parse_descriptor(ce->d, (size_t)ce->len, 0x1234, 0x5678, &pad), 1);
    CHECK_EQ(pad.report_id, 4);
    CHECK_EQ(pad.map[3], GI_X);
    CHECK_STR_HAS(pad.map_name, "standard");
}

/* A failed read is remembered as "no answer", not as "not a gamepad", and is not
 * retried after the claim. */
static void test_failed_read(void) {
    struct fake f = { 0, -5, 0, 0, -1 };        /* -EIO: what the claimed node gave */

    hid_cache_reset();
    CHECK_EQ(hid_cache_probe(7, 0x2dc8, 0x3105, 0, fake_read, &f), 0);
    CHECK_EQ(f.calls, 1);
    CHECK(hid_cache_get(0x2dc8, 0x3105, 0) == 0);
    hid_cache_claim(0x2dc8, 0x3105, 0);
    CHECK_EQ(hid_cache_probe(7, 0x2dc8, 0x3105, 0, fake_read, &f), -1);
    CHECK_EQ(f.calls, 1);                       /* still one: never asked twice */

    /* And the pad is not blacklisted for a read that never happened. */
    CHECK_EQ(pad_hid_may_blacklist(PAD_HID_READ_FAILED), 0);
    CHECK_EQ(pad_hid_may_blacklist(PAD_HID_NO_GAMEPAD), 1);
}

/* The two-byte answer is an answer we cannot use: cached as a failure, not parsed. */
static void test_short_answer(void) {
    struct fake f = { 0, 2, 0, 0, -1 };
    static const uint8_t zeros[2] = { 0, 0 };

    f.desc = zeros;
    hid_cache_reset();
    CHECK_EQ(hid_cache_probe(7, 0x2dc8, 0x3105, 1, fake_read, &f), 0);
    CHECK(hid_cache_get(0x2dc8, 0x3105, 1) == 0);
}

/* Two interfaces: only the one that answered is cached, and the Nano's row is applied
 * from the copy, not from a fresh read. */
static void test_two_interfaces_and_map(void) {
    struct fake a = { 0, -5, 0, 0, -1 };
    struct fake b = { 0, 1, nano_desc, (int)sizeof nano_desc, -1 };
    struct hid_pad pad;
    const struct hid_cache_entry *ce;

    hid_cache_reset();
    CHECK_EQ(hid_cache_probe(7, 0x045e, 0x0b4e, 0, fake_read, &a), 0);
    CHECK_EQ(hid_cache_probe(7, 0x045e, 0x0b4e, 1, fake_read, &b), (long)sizeof nano_desc);
    CHECK_EQ(a.calls, 1);
    CHECK_EQ(b.calls, 1);
    CHECK_EQ(b.last_iface, 1);

    ce = hid_cache_get(0x045e, 0x0b4e, 1);
    CHECK(ce != 0);
    CHECK_EQ(hid_parse_descriptor(ce->d, (size_t)ce->len, 0x045e, 0x0b4e, &pad), 1);
    CHECK_EQ(pad.map[4], GI_X);
    CHECK_EQ(pad.map[13], GI_XBOX);
    CHECK_STR_HAS(pad.map_name, "Nano");
}

int main(void) {
    test_read_once();
    test_failed_read();
    test_short_answer();
    test_two_interfaces_and_map();
    if (fails) { printf("test_cache: %d check(s) failed\n", fails); return 1; }
    printf("test_cache: all checks passed\n");
    return 0;
}
