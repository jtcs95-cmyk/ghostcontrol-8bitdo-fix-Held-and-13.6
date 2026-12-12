/* SPDX-License-Identifier: GPL-3.0-or-later
 * HID descriptor cache (src/hid_cache.c): detach-before-read, bounded retries,
 * per-mtime invalidation on replug / mode switch, no permanent lock-out.
 */
#include <errno.h>
#include <stdio.h>
#include <string.h>

#include "hid_cache.h"
#include "hid_pad.h"

static int fails;
#define CHECK(c) do { if (!(c)) { printf("  FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)
#define CHECK_EQ(a, b) do { long _a = (long)(a), _b = (long)(b); \
    if (_a != _b) { printf("  FAIL %s:%d: %s == %s (%ld != %ld)\n", __FILE__, __LINE__, #a, #b, _a, _b); fails++; } } while (0)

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

/* Gamepad missing X axis (truncated read): must be retried, not cached. */
static const uint8_t no_x_desc[] = {
    0x05, 0x01, 0x09, 0x05, 0xa1, 0x01,
    0x85, 0x01,
    0x05, 0x09, 0x19, 0x01, 0x29, 0x08,
    0x15, 0x00, 0x25, 0x01, 0x75, 0x01, 0x95, 0x08, 0x81, 0x02,
    0xc0,
};

static const uint8_t kbd_desc[] = {
    0x05, 0x01, 0x09, 0x06, 0xa1, 0x01,
    0x05, 0x07, 0x19, 0xe0, 0x29, 0xe7,
    0x15, 0x00, 0x25, 0x01, 0x75, 0x01, 0x95, 0x08, 0x81, 0x02,
    0xc0,
};

static const uint8_t shifted_desc[] = {
    0x09, 0x00,
    0x05, 0x01, 0x09, 0x05, 0xa1, 0x01, 0x85, 0x01,
    0x05, 0x09, 0x19, 0x01, 0x29, 0x0b,
    0x15, 0x00, 0x25, 0x01, 0x75, 0x01, 0x95, 0x0b, 0x81, 0x02,
    0xc0,
};

struct fake {
    int calls, detaches, attached;
    int fail_until;
    int fail_rc;
    const uint8_t *bad_desc;
    int bad_len;
    const uint8_t *good_desc;
    int good_len;
};

static int fake_read(int fd, unsigned iface, uint8_t *buf, size_t len, void *ctx) {
    struct fake *f = ctx;
    (void)fd; (void)iface;
    f->calls++;
    if (f->attached) {
        memcpy(buf, shifted_desc, sizeof shifted_desc);
        return (int)sizeof shifted_desc;
    }
    if (f->calls <= f->fail_until) {
        if (f->bad_desc) {
            memcpy(buf, f->bad_desc, (size_t)f->bad_len);
            return f->bad_len;
        }
        return f->fail_rc;
    }
    if (!f->good_desc || (size_t)f->good_len > len) return -EINVAL;
    memcpy(buf, f->good_desc, (size_t)f->good_len);
    return f->good_len;
}

static int fake_detach(int fd, unsigned iface, void *ctx) {
    struct fake *f = ctx;
    (void)fd; (void)iface;
    f->detaches++;
    f->attached = 0;
    return 0;
}

static void test_detach_then_cache_and_mtime_invalidation(void) {
    struct fake f = { 0, 0, 1, 0, 0, 0, 0, pad_desc, (int)sizeof pad_desc };
    const struct hid_cache_entry *ce;

    hid_cache_reset();
    CHECK_EQ(hid_cache_read(7, 0x2dc8, 0x3105, 0, 1000, fake_read, &f, fake_detach, 0, 0),
             (long)sizeof pad_desc);
    CHECK_EQ(f.detaches, 1);
    CHECK_EQ(f.calls, 1);

    /* Same mtime (e.g. reopen_after_claim): served from cache, 0 USB calls. */
    CHECK_EQ(hid_cache_read(7, 0x2dc8, 0x3105, 0, 1000, fake_read, &f, fake_detach, 0, 0),
             (long)sizeof pad_desc);
    CHECK_EQ(f.calls, 1);
    ce = hid_cache_get(0x2dc8, 0x3105, 0, 1000);
    CHECK(ce != 0 && ce->len == (int)sizeof pad_desc);
    CHECK_EQ(memcmp(ce->d, pad_desc, sizeof pad_desc), 0);

    /* New mtime (replug / mode switch): cache misses and re-reads cleanly! */
    CHECK(hid_cache_get(0x2dc8, 0x3105, 0, 2000) == 0);
    CHECK_EQ(hid_cache_read(7, 0x2dc8, 0x3105, 0, 2000, fake_read, &f, fake_detach, 0, 0),
             (long)sizeof pad_desc);
    CHECK_EQ(f.calls, 2);
}

static void test_failed_read_never_locks_out_next_scan(void) {
    struct fake f = { 0, 0, 0, 4, -EIO, 0, 0, pad_desc, (int)sizeof pad_desc };
    int e1 = 0, e2 = 0;

    hid_cache_reset();
    CHECK_EQ(hid_cache_read(7, 0x2dc8, 0x3105, 0, 1000, fake_read, &f, fake_detach, &e1, &e2), 0);
    CHECK_EQ(f.calls, 4);
    CHECK_EQ(e1, EIO);
    CHECK_EQ(e2, EIO);
    CHECK(hid_cache_get(0x2dc8, 0x3105, 0, 1000) == 0);

    /* Next scan: device recovered, must succeed without being permanently locked out! */
    CHECK_EQ(hid_cache_read(7, 0x2dc8, 0x3105, 0, 1000, fake_read, &f, fake_detach, &e1, &e2),
             (long)sizeof pad_desc);
    CHECK_EQ(f.calls, 5);
    CHECK(hid_cache_get(0x2dc8, 0x3105, 0, 1000) != 0);
}

static void test_truncated_no_x_and_shifted_retried(void) {
    /* Gamepad without X axis must NOT be accepted on first read. */
    struct fake f = { 0, 0, 0, 2, 0, no_x_desc, (int)sizeof no_x_desc, pad_desc, (int)sizeof pad_desc };
    hid_cache_reset();
    CHECK_EQ(hid_cache_read(7, 0x2dc8, 0x3105, 0, 1000, fake_read, &f, fake_detach, 0, 0),
             (long)sizeof pad_desc);
    CHECK_EQ(f.calls, 3);

    /* Shifted (09 00 ...) descriptor is retried, never cached as a verdict. */
    struct fake s = { 0, 0, 0, 2, 0, shifted_desc, (int)sizeof shifted_desc, pad_desc, (int)sizeof pad_desc };
    hid_cache_reset();
    CHECK_EQ(hid_cache_read(7, 0x2dc8, 0x3105, 0, 1000, fake_read, &s, fake_detach, 0, 0),
             (long)sizeof pad_desc);
    CHECK_EQ(s.calls, 3);

    /* Keyboard descriptor is a real verdict: 1 read, no retry storm. */
    struct fake k = { 0, 0, 0, 0, 0, 0, 0, kbd_desc, (int)sizeof kbd_desc };
    hid_cache_reset();
    CHECK_EQ(hid_cache_read(7, 0x2dc8, 0x3106, 1, 1000, fake_read, &k, fake_detach, 0, 0),
             (long)sizeof kbd_desc);
    CHECK_EQ(k.calls, 1);
}

int main(void) {
    test_detach_then_cache_and_mtime_invalidation();
    test_failed_read_never_locks_out_next_scan();
    test_truncated_no_x_and_shifted_retried();
    if (fails) { printf("test_cache: %d check(s) failed\n", fails); return 1; }
    printf("test_cache: all checks passed\n");
    return 0;
}
