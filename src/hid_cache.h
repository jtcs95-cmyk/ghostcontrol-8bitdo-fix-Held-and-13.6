/* SPDX-License-Identifier: GPL-3.0-or-later
 * HID report descriptor cache, keyed by (vid, pid, iface) and invalidated when the
 * USB node's mtime changes (replug or mode switch).
 *
 * On PS5, detaching the console's HID driver before reading GET_DESCRIPTOR(Report)
 * avoids the shifted/corrupted 09 00 ... answers. Once cached for this enumeration,
 * reopening the interface (e.g. reopen_after_claim) reuses the cached bytes without
 * issuing another control transfer.
 */
#pragma once
#include <stddef.h>
#include <stdint.h>

#define HID_CACHE_MAX 8
#define HID_DESC_MAX  1024

struct hid_cache_entry {
    uint16_t vid, pid;
    unsigned iface;
    long mtime;                 /* st_mtime of /dev/ugenX.Y when cached */
    int len;                    /* >0: valid descriptor bytes; 0: empty */
    uint8_t d[HID_DESC_MAX];
};

typedef int (*hid_read_fn)(int fd, unsigned iface, uint8_t *buf, size_t len, void *ctx);
typedef int (*hid_detach_fn)(int fd, unsigned iface, void *ctx);

/* Return cached descriptor for (vid, pid, iface, mtime) if present; otherwise detach
 * once and read up to 4 times (30 ms apart), caching the first valid descriptor
 * (either a gamepad with an X axis, or a real non-gamepad descriptor such as a
 * keyboard/vendor collection). Returns byte count, or 0 on failure.
 * *err1 / *err2 record the first and last negative errno seen (0 if none). */
int hid_cache_read(int fd, uint16_t vid, uint16_t pid, unsigned iface, long mtime,
                   hid_read_fn read, void *ctx, hid_detach_fn detach,
                   int *err1, int *err2);

/* Cached entry for this enumeration (matching mtime, or any when mtime == 0), or NULL. */
const struct hid_cache_entry *hid_cache_get(uint16_t vid, uint16_t pid, unsigned iface, long mtime);

/* Drop a cached entry. */
void hid_cache_forget(uint16_t vid, uint16_t pid, unsigned iface);

/* Clear the cache (for tests). */
void hid_cache_reset(void);
