/* SPDX-License-Identifier: GPL-3.0-or-later
 * The report descriptor, read once while the device is still untouched.
 *
 * A HID node answers GET_DESCRIPTOR reliably exactly once per enumeration. Once a
 * driver has claimed it (and we claim it for the DualShock trial, and again for the HID
 * path) the same request returns two zero bytes or EIO — this is what the D-input
 * adapter did on the console: 145 bytes during the verbose scan, `descriptor
 * unavailable (2 after 3 attempt(s))` and `(-5 …)` once claimed.
 *
 * So the descriptor is read at the one moment it is available — during the inspect, on
 * a fresh fd, before any detach — and kept here for the rest of the run. Opening a pad
 * takes a copy; it never asks the device again.
 */
#pragma once
#include <stddef.h>
#include <stdint.h>

#define HID_CACHE_MAX 8
#define HID_DESC_MAX  1024

struct hid_cache_entry {
    uint16_t vid, pid;
    unsigned iface;
    int len;                    /* >0: descriptor bytes; 0: no entry; -1: read failed */
    uint8_t d[HID_DESC_MAX];
};

/* How the cache reads: the caller passes hid_read_report_descriptor, the test passes
 * something that counts calls. One call, no retries — a second read is exactly what
 * does not work. */
typedef int (*hid_read_fn)(int fd, unsigned iface, uint8_t *buf, size_t len, void *ctx);

/* Read the descriptor of one interface if it is not in the cache yet, and remember the
 * answer either way. Returns the byte count, 0 when the read failed, and -1 when the
 * device was already claimed (then nothing is read at all). */
int hid_cache_probe(int fd, uint16_t vid, uint16_t pid, unsigned iface,
                    hid_read_fn read, void *ctx);

/* From this point the device is claimed; nothing may be read from it again. */
void hid_cache_claim(uint16_t vid, uint16_t pid, unsigned iface);

/* NULL when this interface was never probed. */
const struct hid_cache_entry *hid_cache_get(uint16_t vid, uint16_t pid, unsigned iface);

/* For the tests. */
void hid_cache_reset(void);
