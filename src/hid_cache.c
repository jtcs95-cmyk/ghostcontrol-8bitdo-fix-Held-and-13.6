/* SPDX-License-Identifier: GPL-3.0-or-later
 * See hid_cache.h: one read per enumeration, at the only moment it works.
 */
#include "hid_cache.h"
#include "hid_pad.h"
#include <string.h>

static struct hid_cache_entry g_cache[HID_CACHE_MAX];
static struct { uint16_t vid, pid; unsigned iface; } g_claimed[HID_CACHE_MAX];
static unsigned g_claimed_n;

static struct hid_cache_entry *entry_of(uint16_t vid, uint16_t pid, unsigned iface) {
    for (unsigned i = 0; i < HID_CACHE_MAX; i++)
        if (g_cache[i].vid == vid && g_cache[i].pid == pid && g_cache[i].iface == iface)
            return &g_cache[i];
    return 0;
}

static struct hid_cache_entry *free_entry(void) {
    for (unsigned i = 0; i < HID_CACHE_MAX; i++)
        if (!g_cache[i].len) {
            memset(&g_cache[i], 0, sizeof g_cache[i]);
            return &g_cache[i];
        }
    /* Full: recycle the oldest slot the cache has. Four pads on one bus at once is
     * already unusual; a fifth re-probes the first one instead of failing. */
    memset(&g_cache[0], 0, sizeof g_cache[0]);
    return &g_cache[0];
}

void hid_cache_reset(void) {
    memset(g_cache, 0, sizeof g_cache);
    memset(g_claimed, 0, sizeof g_claimed);
    g_claimed_n = 0;
}

static int is_claimed(uint16_t vid, uint16_t pid, unsigned iface) {
    for (unsigned i = 0; i < g_claimed_n; i++)
        if (g_claimed[i].vid == vid && g_claimed[i].pid == pid && g_claimed[i].iface == iface)
            return 1;
    return 0;
}

int hid_cache_probe(int fd, uint16_t vid, uint16_t pid, unsigned iface,
                    hid_read_fn read, void *ctx) {
    struct hid_cache_entry *e = entry_of(vid, pid, iface);
    int n;

    if (is_claimed(vid, pid, iface)) return -1;      /* too late: do not touch it */
    if (e && e->len) return e->len;                  /* already asked this run */
    if (!read) return 0;
    if (!e) {
        e = free_entry();
        if (!e) return 0;
        e->vid = vid; e->pid = pid; e->iface = iface;
    }
    n = read(fd, iface, e->d, sizeof e->d, ctx);
    if (n <= 0 || !hid_descriptor_ok(e->d, n)) {     /* two zero bytes is not an answer */
        e->len = -1;                                 /* remembered as "no answer" */
        return 0;
    }
    e->len = n;
    return n;
}

void hid_cache_put(uint16_t vid, uint16_t pid, unsigned iface, const uint8_t *d, int len) {
    struct hid_cache_entry *e = entry_of(vid, pid, iface);
    if (!e) { e = free_entry(); if (!e) return; e->vid = vid; e->pid = pid; e->iface = iface; }
    if (len > 0 && d && len <= HID_DESC_MAX) {
        memcpy(e->d, d, (size_t)len);
        e->len = len;
    } else {
        e->len = -1;
    }
}

void hid_cache_forget(uint16_t vid, uint16_t pid, unsigned iface) {
    struct hid_cache_entry *e = entry_of(vid, pid, iface);
    if (e) memset(e, 0, sizeof *e);
}

int hid_cache_probe_detach(int fd, uint16_t vid, uint16_t pid, unsigned iface,
                           hid_read_fn read, void *ctx, hid_detach_fn detach,
                           int *err1, int *err2) {
    struct hid_cache_entry *e;
    int n;

    if (err1) *err1 = 0;
    if (err2) *err2 = 0;
    if (is_claimed(vid, pid, iface)) return -1;
    if (!read) return 0;
    e = entry_of(vid, pid, iface);
    if (e && e->len > 0) return e->len;          /* already asked this run */
    if (!e) {
        e = free_entry();
        if (!e) return 0;
        e->vid = vid; e->pid = pid; e->iface = iface;
    }
    n = read(fd, iface, e->d, sizeof e->d, ctx);
    if (n > 0 && hid_descriptor_ok(e->d, n)) { e->len = n; return n; }
    if (err1 && n < 0) *err1 = -n;
    /* The console's driver was seen sitting on the interface, and the control request is
     * refused until it is off. Take it off and ask once more — one retry, never a loop. */
    if (detach && detach(fd, iface, ctx) == 0) {
        n = read(fd, iface, e->d, sizeof e->d, ctx);
        if (n > 0 && hid_descriptor_ok(e->d, n)) { e->len = n; return n; }
        if (err2 && n < 0) *err2 = -n;
    }
    e->len = -1;
    return 0;
}

void hid_cache_claim(uint16_t vid, uint16_t pid, unsigned iface) {
    if (is_claimed(vid, pid, iface)) return;
    if (g_claimed_n < HID_CACHE_MAX) {
        g_claimed[g_claimed_n].vid = vid;
        g_claimed[g_claimed_n].pid = pid;
        g_claimed[g_claimed_n].iface = iface;
        g_claimed_n++;
    }
}

const struct hid_cache_entry *hid_cache_get(uint16_t vid, uint16_t pid, unsigned iface) {
    struct hid_cache_entry *e = entry_of(vid, pid, iface);
    return e && e->len > 0 ? e : 0;
}
