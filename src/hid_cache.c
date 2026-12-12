/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "hid_cache.h"
#include "hid_pad.h"
#include <string.h>
#include <unistd.h>

static struct hid_cache_entry g_cache[HID_CACHE_MAX];

static struct hid_cache_entry *entry_of(uint16_t vid, uint16_t pid, unsigned iface) {
    for (unsigned i = 0; i < HID_CACHE_MAX; i++)
        if (g_cache[i].len > 0 && g_cache[i].vid == vid && g_cache[i].pid == pid &&
            g_cache[i].iface == iface)
            return &g_cache[i];
    return 0;
}

static struct hid_cache_entry *alloc_entry(uint16_t vid, uint16_t pid, unsigned iface) {
    struct hid_cache_entry *e = entry_of(vid, pid, iface);
    if (e) {
        memset(e, 0, sizeof *e);
        return e;
    }
    for (unsigned i = 0; i < HID_CACHE_MAX; i++)
        if (g_cache[i].len == 0) {
            memset(&g_cache[i], 0, sizeof g_cache[i]);
            return &g_cache[i];
        }
    memset(&g_cache[0], 0, sizeof g_cache[0]);
    return &g_cache[0];
}

void hid_cache_reset(void) {
    memset(g_cache, 0, sizeof g_cache);
}

void hid_cache_forget(uint16_t vid, uint16_t pid, unsigned iface) {
    struct hid_cache_entry *e = entry_of(vid, pid, iface);
    if (e) memset(e, 0, sizeof *e);
}

const struct hid_cache_entry *hid_cache_get(uint16_t vid, uint16_t pid, unsigned iface, long mtime) {
    struct hid_cache_entry *e = entry_of(vid, pid, iface);
    if (!e || e->len <= 0) return 0;
    if (mtime && e->mtime != mtime) return 0;
    return e;
}

int hid_cache_read(int fd, uint16_t vid, uint16_t pid, unsigned iface, long mtime,
                   hid_read_fn read, void *ctx, hid_detach_fn detach,
                   int *err1, int *err2) {
    if (err1) *err1 = 0;
    if (err2) *err2 = 0;
    if (!read) return 0;

    const struct hid_cache_entry *hit = hid_cache_get(vid, pid, iface, mtime);
    if (hit) return hit->len;

    if (detach) detach(fd, iface, ctx);

    uint8_t tmp[HID_DESC_MAX];
    for (int attempt = 0; attempt < 4; attempt++) {
        struct hid_pad probe;
        if (attempt) usleep(30 * 1000);
        memset(tmp, 0, sizeof tmp);
        int n = read(fd, iface, tmp, sizeof tmp, ctx);
        if (n <= 0 || !hid_descriptor_ok(tmp, n)) {
            if (err1 && attempt == 0) *err1 = n < 0 ? -n : 0;
            if (err2 && attempt > 0) *err2 = n < 0 ? -n : 0;
            continue;
        }
        hid_parse_descriptor(tmp, (size_t)n, vid, pid, &probe);
        if (!hid_has_app_collection(&probe) || !hid_collections_real(&probe)) {
            if (err1 && attempt == 0) *err1 = n < 0 ? -n : 0;
            if (err2 && attempt > 0) *err2 = n < 0 ? -n : 0;
            continue;
        }
        /* A gamepad descriptor without an X axis is a truncated/corrupt read: retry. */
        if (probe.n > 0 && !hid_has_dx(&probe)) continue;

        struct hid_cache_entry *e = alloc_entry(vid, pid, iface);
        e->vid = vid;
        e->pid = pid;
        e->iface = iface;
        e->mtime = mtime;
        e->len = n;
        memcpy(e->d, tmp, (size_t)n);
        return n;
    }
    return 0;
}
