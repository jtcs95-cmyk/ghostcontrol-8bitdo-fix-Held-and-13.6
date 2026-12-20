/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once
#include <stddef.h>
#include <stdint.h>

/* Read-only identification of a supported controller:
 *   GC_KIND_SWITCH  057e:2009, 2017, 2019, 201a (8BitDo adapter in Switch mode,
 *                   Switch Pro, NSO pads): HID 03/00/00, IN 0x81, OUT 0x01/0x02, 64 B;
 *   GC_KIND_GIP     Xbox One / Series by wire: vendor interface ff/47/d0 (known vendors);
 *   GC_KIND_DS4     explicit DualShock 4 VID:PIDs only: HID 03/00/00 with IN <= 64 B.
 *                   Sony's own ids (054c:05c4, 09cc, 0ba0) are marked sony = 1 and left
 *                   to the console; explicit third-party DS4 clones (146b:0d06/0d08,
 *                   3285:0d16/0d17) are claimed;
 *   GC_KIND_XINPUT  Xbox 360 / XInput: vendor interface ff/5d/01 with interrupt IN <= 32 B
 *                   (045e:028e, fight sticks, 8BitDo adapter in X-input mode 2dc8:3106);
 *   GC_KIND_HID     any other self-describing HID gamepad: HID 03/00/00 with interrupt IN
 *                   <= 64 B (8BitDo D-input 2dc8:3105, Xbox Nano 045e:0b4e, G7 SE, ...).
 *
 * Nothing here detaches, resets, claims or writes. */
enum {
    GC_KIND_NONE = 0,
    GC_KIND_SWITCH = 1,
    GC_KIND_GIP = 2,
    GC_KIND_DS4 = 3,
    GC_KIND_XINPUT = 4,
    GC_KIND_HID = 5
};

struct gc_usb_identity {
    unsigned kind, iface_index, in_ep, out_ep;
    uint16_t vid, pid;
    int sony;           /* 1: Sony-VID DualShock 4 (console keeps its data endpoints) */
    const char *skip;   /* NULL when accepted; else reason (static buffer in usb_guard.c) */
};

enum { GC_USB_NO = 0, GC_USB_YES = 1, GC_USB_INVALID = -1, GC_USB_STORAGE = -2 };

/* Allowed device-level classes: 0x00 (per-interface), 0x03 (HID), 0xef (composite/IAD),
 * 0xff (vendor). Audio, storage, hubs, CDC, printers, cameras and wireless are refused. */
static inline int gc_usb_class_ok(unsigned c) {
    return c == 0x00 || c == 0x03 || c == 0xef || c == 0xff;
}

/* 8BitDo wireless receivers with no paired/active pad enumerate as "IDLE"
 * (2dc8:3107 USB Adapter 2, 2dc8:207d Ultimate 3C+ 2.4G dongle):
 * must never be opened as a pad (opening them wedges the node at EBUSY). */
static inline int gc_usb_is_idle_adapter(uint16_t vid, uint16_t pid) {
    return vid == 0x2dc8 && (pid == 0x3107 || pid == 0x207d);
}

/* Sony devices other than the DS4 ids above (DualSense 0ce6, Edge 0df2, Access 0e5f, ...)
 * are driven by the console itself and must not fall through to generic HID.
 * Pass the sony flag set by gc_usb_kind_by_id. */
static inline int gc_usb_is_sony_native(uint16_t vid, int sony) {
    return vid == 0x054c && !sony;
}

/* Known GIP vendors (wired Xbox One / Series protocol, interface ff/47/d0). */
static inline int gc_usb_gip_vendor(uint16_t vid) {
    switch (vid) {
    case 0x045e: /* Microsoft */
    case 0x0738: /* Mad Catz */
    case 0x0e6f: /* PDP */
    case 0x0f0d: /* Hori */
    case 0x044f: /* Thrustmaster */
    case 0x10f5: /* Turtle Beach */
    case 0x1532: /* Razer */
    case 0x20d6: /* BDA */
    case 0x24c6: /* PowerA */
    case 0x2dc8: /* 8BitDo */
    case 0x2e24: /* Hyperkin */
    case 0x294b: /* Snakebyte */
    case 0x2e95: /* SCUF */
    case 0x2c16: /* Priferential */
    case 0x3285: /* Nacon */
    case 0x3537: /* GameSir */
    case 0x0b05: /* ASUS */
        return 1;
    default:
        return 0;
    }
}

/* Explicit VID:PID classification tried before interface-based kinds (XInput, HID). */
static inline unsigned gc_usb_kind_by_id(uint16_t vid, uint16_t pid, int *sony) {
    if (sony) *sony = 0;
    if (vid == 0x057e && (pid == 0x2009 || pid == 0x2017 || pid == 0x2019 || pid == 0x201a))
        return GC_KIND_SWITCH;
    if (vid == 0x054c && (pid == 0x05c4 || pid == 0x09cc || pid == 0x0ba0)) {
        if (sony) *sony = 1;
        return GC_KIND_DS4;
    }
    if ((vid == 0x146b && (pid == 0x0d06 || pid == 0x0d08)) ||
        (vid == 0x3285 && (pid == 0x0d16 || pid == 0x0d17)))
        return GC_KIND_DS4;
    if (gc_usb_gip_vendor(vid))
        return GC_KIND_GIP;
    return GC_KIND_NONE;
}

static inline int gc_usb_parse_config(const uint8_t *p, size_t n, unsigned want,
                                      int want_iface, struct gc_usb_identity *result) {
    unsigned seen[256] = {0}, count = 0, index = 0, last_alt = 0;
    unsigned declared = 0, actual = 0, in = 0, out = 0;
    int have_iface = 0, match = 0, found = 0;
    int needs_out = want != GC_KIND_DS4 && want != GC_KIND_XINPUT && want != GC_KIND_HID;
    if (!p || !result || n < 9 || p[0] != 9 || p[1] != 2 ||
        ((unsigned)p[2] | ((unsigned)p[3] << 8)) != n || !p[4] || !p[5])
        return GC_USB_INVALID;
    for (size_t pos = 9; pos < n;) {
        if (n - pos < 2 || p[pos] < 2 || p[pos] > n - pos) return GC_USB_INVALID;
        const uint8_t *d = p + pos;
        if (d[1] == 4) {                               /* interface */
            if (d[0] < 9 || (have_iface && actual != declared)) return GC_USB_INVALID;
            if (match && in && (out || !needs_out) && !found) {
                found = 1; result->iface_index = index; result->in_ep = in; result->out_ep = out;
            }
            if (d[5] == 8 || d[5] == 9) return GC_USB_STORAGE;
            if (!seen[d[2]]) {
                if (d[3] != 0) return GC_USB_INVALID;
                seen[d[2]] = ++count;
            } else if (index != seen[d[2]] - 1 || d[3] <= last_alt) {
                return GC_USB_INVALID;
            }
            last_alt = d[3]; index = seen[d[2]] - 1;
            declared = d[4]; actual = 0; in = out = 0; have_iface = 1;
            match = d[3] == 0 && (want_iface < 0 || (int)d[2] == want_iface) &&
                    ((want == GC_KIND_SWITCH && d[5] == 3 && d[6] == 0 && d[7] == 0) ||
                     (want == GC_KIND_DS4 && d[5] == 3 && d[6] == 0 && d[7] == 0) ||
                     (want == GC_KIND_HID && d[5] == 3 && d[6] == 0 && d[7] == 0) ||
                     (want == GC_KIND_GIP && d[5] == 0xff && d[6] == 0x47 && d[7] == 0xd0) ||
                     (want == GC_KIND_XINPUT && d[5] == 0xff && d[6] == 0x5d && d[7] == 0x01));
        } else if (d[1] == 5) {                        /* endpoint */
            if (!have_iface || d[0] < 7 || !(d[2] & 15) || (d[2] & 0x70)) return GC_USB_INVALID;
            actual++;
            unsigned packet = d[4] | ((unsigned)d[5] << 8), type = d[3] & 3;
            if (match && want == GC_KIND_SWITCH && packet == 64 && (type == 2 || type == 3)) {
                if (d[2] == 0x81) in = d[2];
                if (d[2] == 0x01 || d[2] == 0x02) out = d[2];
            } else if (match && want == GC_KIND_XINPUT && type == 3 && packet && packet <= 32) {
                if ((d[2] & 0x80) && !in) in = d[2];
                if (!(d[2] & 0x80) && !out) out = d[2];
            } else if (match && (want == GC_KIND_GIP || want == GC_KIND_DS4 ||
                                 want == GC_KIND_HID) && type == 3 && packet && packet <= 64) {
                if ((d[2] & 0x80) && !in) in = d[2];
                if (!(d[2] & 0x80) && !out) out = d[2];
            }
        } else if (d[1] == 1 || d[1] == 2) return GC_USB_INVALID;
        pos += d[0];
    }
    if (!have_iface || actual != declared || count != p[4]) return GC_USB_INVALID;
    if (match && in && (out || !needs_out) && !found) {
        found = 1; result->iface_index = index; result->in_ep = in; result->out_ep = out;
    }
    return found ? GC_USB_YES : GC_USB_NO;
}

/* Returns GC_KIND_*, or GC_KIND_NONE for anything else; sets id->vid/pid and id->skip. */
unsigned gc_usb_inspect(int fd, struct gc_usb_identity *id);

/* Same, restricting matching to interface number `want_iface` (-1: any). */
unsigned gc_usb_inspect_iface(int fd, struct gc_usb_identity *id, int want_iface);
