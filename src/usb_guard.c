/* SPDX-License-Identifier: GPL-3.0-or-later
 * Which USB device is a controller we drive, read from its descriptors
 * only (nothing is sent to it); anything unexpected is refused. */
#include "usb_guard.h"
#include <dev/usb/usb.h>
#include <dev/usb/usb_ioctl.h>
#include <dev/usb/usb_endian.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>

static const char *class_name(unsigned c) {
    switch (c) {
    case 0x01: return "audio";
    case 0x02: return "CDC";
    case 0x03: return "HID";
    case 0x06: return "image";
    case 0x07: return "printer";
    case 0x08: return "storage";
    case 0x09: return "hub";
    case 0x0a: return "CDC data";
    case 0x0b: return "smart card";
    case 0x0e: return "video";
    case 0xe0: return "wireless";
    case 0xef: return "miscellaneous";
    default: return "not a controller";
    }
}

/* Single-threaded scratch buffer for id->skip reasons. */
static char g_skip[128];

/* Describe the observed interfaces of the active configuration for rejection logs. */
static void format_seen_ifaces(const uint8_t *p, size_t n, char *out, size_t cap) {
    size_t o = (size_t)snprintf(out, cap, "no pad interface (saw ");
    int any = 0;
    for (size_t pos = 9; pos < n && o + 12 < cap;) {
        if (n - pos < 2 || p[pos] < 2 || p[pos] > n - pos) break;
        const uint8_t *d = p + pos;
        if (d[1] == 4 && d[0] >= 9 && d[3] == 0) {
            o += (size_t)snprintf(out + o, cap - o, "%s%02x/%02x/%02x",
                                  any ? ", " : "", d[5], d[6], d[7]);
            any = 1;
        }
        pos += d[0];
    }
    snprintf(out + o, o < cap ? cap - o : 0, "%s)", any ? "" : "none");
}

/* One pass over the device's configurations looking for one kind.
 * 1: found and sane, `sel` filled; 0: not found; -1: storage or malformed. */
static int try_kind(int fd, const struct usb_device_descriptor *dev,
                    const struct usb_config_descriptor *active, unsigned want, int want_iface,
                    struct gc_usb_identity *sel, uint8_t *active_buf, size_t *active_len) {
    int active_seen = 0, active_match = 0;
    struct gc_usb_identity selected = {0};
    for (unsigned cfg = 0; cfg < dev->bNumConfigurations; ++cfg) {
        uint8_t bytes[1024] = {0};
        struct usb_gen_descriptor full = {0};
        struct gc_usb_identity cand = {0};
        full.ugd_data = bytes; full.ugd_maxlen = sizeof(bytes); full.ugd_config_index = cfg;
        if (ioctl(fd, USB_GET_FULL_DESC, &full) != 0 || full.ugd_actlen > sizeof(bytes))
            return -1;
        int r = gc_usb_parse_config(bytes, full.ugd_actlen, want, want_iface, &cand);
        if (r < 0) return -1;
        if (bytes[5] == active->bConfigurationValue) {
            if (active_seen++ || bytes[4] != active->bNumInterface ||
                ((unsigned)bytes[2] | ((unsigned)bytes[3] << 8)) != (unsigned)UGETW(active->wTotalLength))
                return -1;
            if (active_buf && active_len && !*active_len) {
                memcpy(active_buf, bytes, full.ugd_actlen);
                *active_len = full.ugd_actlen;
            }
            if (r == GC_USB_YES) { selected = cand; active_match = 1; }
        }
    }
    if (active_seen != 1 || !active_match) return 0;
    struct usb_alt_interface alt = {0};
    alt.uai_interface_index = selected.iface_index;
    if (ioctl(fd, USB_GET_ALTINTERFACE, &alt) != 0 || alt.uai_alt_index != 0)
        return -1;
    *sel = selected;
    return 1;
}

static unsigned inspect(int fd, struct gc_usb_identity *id, int want_iface) {
    struct usb_device_descriptor dev = {0};
    struct usb_config_descriptor active = {0};
    if (ioctl(fd, USB_GET_DEVICE_DESC, &dev) != 0 || dev.bLength != 18 ||
        dev.bDescriptorType != 1 || !dev.bNumConfigurations || dev.bNumConfigurations > 8) {
        id->skip = "no device descriptor";
        return GC_KIND_NONE;
    }
    uint16_t vid = UGETW(dev.idVendor), pid = UGETW(dev.idProduct);
    id->vid = vid; id->pid = pid;
    if (!gc_usb_class_ok(dev.bDeviceClass)) {
        snprintf(g_skip, sizeof g_skip, "class 0x%02x (%s)", dev.bDeviceClass,
                 class_name(dev.bDeviceClass));
        id->skip = g_skip;
        return GC_KIND_NONE;
    }
    if (gc_usb_is_idle_adapter(vid, pid)) {
        id->skip = "8BitDo adapter idle (no controller)";
        return GC_KIND_NONE;
    }
    int sony = 0;
    unsigned by_id = gc_usb_kind_by_id(vid, pid, &sony);
    if (gc_usb_is_sony_native(vid, sony)) {
        id->skip = "Sony native device (left to console)";
        return GC_KIND_NONE;
    }
    if (ioctl(fd, USB_GET_CONFIG_DESC, &active) != 0 ||
        active.bLength != 9 || active.bDescriptorType != 2) {
        id->skip = "no config descriptor";
        return GC_KIND_NONE;
    }
    /* Order: explicit VID:PID protocol first (Switch, explicit DS4, GIP),
     * then XInput (ff/5d/01), then generic self-describing HID (03/00/00).
     * XInput must precede HID so composite XInput pads with a secondary HID
     * interface are never misrouted as HID. */
    unsigned kinds[3] = { by_id, GC_KIND_XINPUT, GC_KIND_HID };
    uint8_t active_buf[1024];
    size_t active_len = 0;
    int refused = 0;
    for (unsigned i = 0; i < 3; i++) {
        struct gc_usb_identity sel = {0};
        if (!kinds[i]) continue;
        int r = try_kind(fd, &dev, &active, kinds[i], want_iface, &sel, active_buf, &active_len);
        if (r < 0) refused = 1;
        if (r <= 0) continue;
        sel.kind = kinds[i];
        sel.vid = vid;
        sel.pid = pid;
        sel.sony = (kinds[i] == GC_KIND_DS4 && sony);
        *id = sel;
        id->skip = NULL;
        return kinds[i];
    }
    if (refused) {
        id->skip = "storage or broken descriptors";
    } else if (active_len >= 9) {
        format_seen_ifaces(active_buf, active_len, g_skip, sizeof g_skip);
        id->skip = g_skip;
    } else {
        id->skip = "no pad interface";
    }
    return GC_KIND_NONE;
}

unsigned gc_usb_inspect_iface(int fd, struct gc_usb_identity *id, int want_iface) {
    return inspect(fd, id, want_iface);
}

unsigned gc_usb_inspect(int fd, struct gc_usb_identity *id) {
    return inspect(fd, id, -1);
}
