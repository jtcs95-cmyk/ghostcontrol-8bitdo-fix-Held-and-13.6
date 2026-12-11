/* SPDX-License-Identifier: GPL-3.0-or-later
 * Which USB device is a controller we drive, read from its descriptors
 * only (nothing is sent to it); anything unexpected is refused. */
#include "usb_guard.h"
#include <dev/usb/usb.h>
#include <dev/usb/usb_ioctl.h>
#include <dev/usb/usb_endian.h>
#include <stdio.h>
#include <sys/ioctl.h>

/* Vendors whose wired pads speak GIP — and GIP is what the interface itself
 * says: class 0xff, subclass 0x47, protocol 0xd0, read by gc_usb_parse_config
 * below. The list is the wired id table of xone (github.com/medusalix/xone,
 * transport/wired.c), which matches every one of these vendors together with
 * exactly those interface criteria, so each entry has a device behind it that
 * really speaks GIP. A vendor that only does XInput is not here: its pad fails
 * the interface check anyway, and the entry would promise support we do not
 * have. Microsoft is our own entry (xone matches its pads elsewhere). */
static const struct { uint16_t vid; const char *name; } gip_vendors[] = {
    { 0x045e, "Microsoft" },
    { 0x0738, "Mad Catz" },
    { 0x0e6f, "PDP" },
    { 0x0f0d, "Hori" },
    { 0x044f, "Thrustmaster" },
    { 0x10f5, "Turtle Beach" },
    { 0x1532, "Razer" },
    { 0x20d6, "BDA" },
    { 0x24c6, "PowerA" },
    { 0x2dc8, "8BitDo" },
    { 0x2e24, "Hyperkin" },
    { 0x294b, "Snakebyte" },
    { 0x2e95, "SCUF" },
    { 0x2c16, "Priferential" },
    { 0x3285, "Nacon" },
    { 0x3537, "GameSir" },
    { 0x0b05, "ASUS" },
};

static int gip_vendor(uint16_t vid) {
    for (unsigned i = 0; i < sizeof gip_vendors / sizeof gip_vendors[0]; i++)
        if (gip_vendors[i].vid == vid) return 1;
    return 0;
}

/* Allow-list, not a black list: a controller is 0x00 (class on its interfaces,
 * the usual case for HID and vendor pads), 0x03 (HID) or 0xff (vendor). Every
 * other class is refused here, before the configuration is even read, so the
 * things below are never opened, let alone claimed: audio 0x01 (headsets,
 * speakers, docks with a sound card), CDC 0x02 / 0x0a, image 0x06, printer
 * 0x07, storage 0x08, hub 0x09, smart card 0x0b, video 0x0e, wireless 0xe0. */
static int device_class_ok(uint8_t c) {
    return gc_usb_class_ok(c);
}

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

/* One line for the log, built here: usb_guard.c has no logger of its own and
 * the caller already knows the device path. Single-threaded use. */
static char g_skip[96];

/* One pass over the device's configurations looking for one kind.
 * 1: there and sane, `sel` filled; 0: not there; -1: storage or malformed. */
static int try_kind(int fd, const struct usb_device_descriptor *dev,
                    const struct usb_config_descriptor *active, unsigned want, int want_iface,
                    struct gc_usb_identity *sel) {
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
        if (r < 0) return -1;                          /* storage or malformed */
        if (bytes[5] == active->bConfigurationValue) {
            if (active_seen++ || bytes[4] != active->bNumInterface ||
                ((unsigned)bytes[2] | ((unsigned)bytes[3] << 8)) != (unsigned)UGETW(active->wTotalLength))
                return -1;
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

static unsigned inspect(int fd, struct gc_usb_identity *id, unsigned skip, int want_iface) {
    struct usb_device_descriptor dev = {0};
    struct usb_config_descriptor active = {0};
    if (ioctl(fd, USB_GET_DEVICE_DESC, &dev) != 0 || dev.bLength != 18 ||
        dev.bDescriptorType != 1 || !dev.bNumConfigurations || dev.bNumConfigurations > 8)
        return GC_KIND_NONE;
    id->skip = "no device descriptor";
    if (!device_class_ok(dev.bDeviceClass)) {
        snprintf(g_skip, sizeof g_skip, "class 0x%02x (%s)", dev.bDeviceClass,
                 class_name(dev.bDeviceClass));
        id->skip = g_skip;
        return GC_KIND_NONE;
    }
    uint16_t vid = UGETW(dev.idVendor), pid = UGETW(dev.idProduct);
    id->vid = vid; id->pid = pid;          /* for any device: scan() watches for IDLE */
    /* One descriptor read is enough for everything else on the bus. The
     * 8BitDo adapter changes PID when it changes mode, which re-enumerates it. */
    /* 057e:2009 is the Switch Pro (and the 8BitDo adapter in Switch mode); 2017,
     * 2019 and 201a are the NSO pads (SNES, N64, Genesis): same protocol and the
     * same reports, only another id. */
    unsigned by_id = vid == 0x057e && (pid == 0x2009 || pid == 0x2017 || pid == 0x2019 || pid == 0x201a) ? GC_KIND_SWITCH :
                    /* DualShock 4 by cable, and every adapter that presents as one:
                     * the pad is a plain HID device, the id is all the hint we need,
                     * gc_usb_parse_config then insists on HID 03/00/00 with an
                     * interrupt IN. DS3 (0268) is deliberately not here. */
                    vid == 0x054c && (pid == 0x05c4 || pid == 0x09cc || pid == 0x0ba0) ? GC_KIND_DS4 :
                    /* Third-party pads that speak the DualShock 4 report: the
                     * console does not know them as its own, so their endpoints
                     * stay ours. Ids from SDL's controller_ds4 table. */
                    ((vid == 0x146b && (pid == 0x0d06 || pid == 0x0d08)) ||
                     (vid == 0x3285 && (pid == 0x0d16 || pid == 0x0d17))) ? GC_KIND_DS4 :
                    gip_vendor(vid) ? GC_KIND_GIP : GC_KIND_NONE;
    if (ioctl(fd, USB_GET_CONFIG_DESC, &active) != 0 ||
        active.bLength != 9 || active.bDescriptorType != 2)
        return GC_KIND_NONE;
    /* XInput carries no vendor: a cheap pad, a fight stick, an 8BitDo adapter in
     * X-input mode (2dc8:3106) and an Xbox 360 pad are all over the map. The
     * interface is the evidence (ff/5d/01 with a short interrupt IN), so it is
     * tried last: a pad already known by its id is never taken for one. */
    /* Order matters: an id says what a device is, so that goes first. Then DS4 by
     * its HID interface alone — every dongle in DS4 mode looks like one, and the
     * vendor is no help (GameSir, Brook, Nacon, Mayflash all differ). XInput last,
     * because more than one pad claims that interface. */
    unsigned kinds[4] = { by_id, GC_KIND_DS4, GC_KIND_XINPUT, GC_KIND_HID };
    int refused = 0;
    for (unsigned i = 0; i < 4; i++) {
        struct gc_usb_identity sel = {0};
        int r;
        if (!kinds[i]) continue;
        if (skip & (1u << kinds[i])) continue;
        if (i && kinds[i] == kinds[i - 1]) continue;
        r = try_kind(fd, &dev, &active, kinds[i], want_iface, &sel);
        if (r < 0) refused = 1;
        if (r <= 0) continue;
        sel.kind = kinds[i]; sel.vid = vid; sel.pid = pid;
        sel.sony = vid == 0x054c && kinds[i] == GC_KIND_DS4;
        *id = sel;
        id->skip = NULL;
        return kinds[i];
    }
    if (refused) id->skip = "storage or broken descriptors";
    else id->skip = "no pad interface (ff/47/d0, ff/5d/01, HID 03/00/00)";
    return GC_KIND_NONE;
}

unsigned gc_usb_inspect_mask(int fd, struct gc_usb_identity *id, unsigned skip) {
    return inspect(fd, id, skip, -1);
}

unsigned gc_usb_inspect_iface(int fd, struct gc_usb_identity *id, int want_iface) {
    return inspect(fd, id, 0, want_iface);
}

unsigned gc_usb_inspect(int fd, struct gc_usb_identity *id) {
    return inspect(fd, id, 0, -1);
}
