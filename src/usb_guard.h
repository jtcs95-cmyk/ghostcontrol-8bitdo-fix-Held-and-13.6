/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once
#include <stddef.h>
#include <stdint.h>

/* Read-only identification of a supported controller:
 *   GC_KIND_SWITCH  057e:2009, 2017, 2019, 201a (8BitDo adapter in Switch mode,
 *                   Switch Pro, the NSO pads): HID 03/00/00, IN 0x81,
 *                   OUT 0x01/0x02, 64-byte packets;
 *   GC_KIND_GIP     Xbox One / Series by wire: vendor interface ff/47/d0;
 *   GC_KIND_DS4     a DualShock 4 by cable, and every adapter that presents as
 *                   one: HID 03/00/00 with an interrupt IN of 64 bytes. Sony's
 *                   own ids (054c:05c4, 09cc, 0ba0) are marked sony = 1 and left
 *                   to the console unless GC_DS4_TAKE_SONY is set — the console
 *                   keeps their data endpoints. Third-party pads that speak the
 *                   same report (146b:0d06/0d08 Nacon/BDA, 3285:0d16/0d17 Nacon)
 *                   are ours. The OUT endpoint is not required — DualShock 4 sends
 *                   its lightbar/rumble report 0x05 out of the box, and that is
 *                   not wired up yet;
 *   GC_KIND_XINPUT  the "Xbox 360 controller": vendor interface ff/5d/01 with a
 *                   short interrupt IN. No vendor is checked, because any vendor
 *                   ships one (045e:028e, fight sticks, the 8BitDo adapter in
 *                   X-input mode 2dc8:3106);
 *   GC_KIND_HID     any other pad that describes itself: HID 03/00/00 with an
 *                   interrupt IN, taken last, after the four above. Its report
 *                   descriptor decides whether it is a gamepad at all (the Xbox Nano
 *                   045e:0b4e is one: device class 0xef, pad on a HID interface).
 *
 * Fail-closed twice: the device's own class must be 0x00, 0x03 or 0xff — a
 * headset, a dock, a speaker, a printer or a camera is refused before its
 * configuration is even read — and then the interface must carry one of the
 * signatures above. Nothing here detaches, resets, claims or writes. */
enum { GC_KIND_NONE = 0, GC_KIND_SWITCH = 1, GC_KIND_GIP = 2, GC_KIND_DS4 = 3, GC_KIND_XINPUT = 4,
       GC_KIND_HID = 5 };
struct gc_usb_identity {
    unsigned kind, iface_index, in_ep, out_ep;
    uint16_t vid, pid;
    /* A Sony-vid DualShock 4: the console keeps its data endpoints (AnyPad
     * refuses these for the same reason, usb_pad.c:651), so it is only taken
     * when the owner asks for it. */
    int sony;
    /* Why nothing was taken, for the log: NULL when the device was accepted.
     * Points at a static buffer inside usb_guard.c (single-threaded use). */
    const char *skip;
};

enum { GC_USB_NO = 0, GC_USB_YES = 1, GC_USB_INVALID = -1, GC_USB_STORAGE = -2 };

/* The device's own class must be one of these before its configuration is even read:
 * 0x00 (class on the interfaces), 0x03 (HID) or 0xff (vendor). 0xef is the composite
 * device class ("miscellaneous, use the interface association descriptors") — the Xbox
 * Nano (045e:0b4e) reports it while its pad sits on a plain HID interface inside. */
static inline int gc_usb_class_ok(unsigned c) {
    return c == 0x00 || c == 0x03 || c == 0xef || c == 0xff;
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
                /* The 20-byte report rides an interrupt IN of 32 bytes; the
                 * matching OUT (0x02 on an Xbox 360 pad) is where the LED /
                 * init packet goes, so it is recorded but never required. */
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

/* Returns the controller kind (GC_KIND_*), GC_KIND_NONE for anything else;
 * id->vid / id->pid are set for any device whose descriptor could be read, and
 * id->skip says why a device was left alone. */
unsigned gc_usb_inspect(int fd, struct gc_usb_identity *id);

/* The same, ignoring the kinds whose bit is set in `skip` (1u << GC_KIND_*). A device
 * refused on trial as a DualShock 4 gets another look as a self-describing HID pad. */
unsigned gc_usb_inspect_mask(int fd, struct gc_usb_identity *id, unsigned skip);

/* The same, but only the interface with this index may match (-1: any). Used when a
 * device with two HID interfaces told us which one is the gamepad. */
unsigned gc_usb_inspect_iface(int fd, struct gc_usb_identity *id, int want_iface);
