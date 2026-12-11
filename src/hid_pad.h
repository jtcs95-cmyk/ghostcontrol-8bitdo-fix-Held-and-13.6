/* SPDX-License-Identifier: GPL-3.0-or-later
 * A gamepad that describes itself: the HID report descriptor is read from the
 * device and every field is mapped by its Usage, so an unknown pad needs no code.
 * Pure C, no USB: the descriptor read lives in hid_usb.c, this file is testable
 * on a host.
 */
#pragma once
#include <stddef.h>
#include <stdint.h>
#include "input.h"

/* One Input item: a run of `count` values of `size` bits at `bit_offset` in the
 * report payload (after the report id byte). */
struct hid_field {
    uint8_t report_id;
    uint16_t bit_offset;
    uint8_t size;
    uint8_t count;
    uint16_t usage_page;
    uint16_t usage;            /* the first usage; the k-th value is usage + k */
    int32_t logical_min, logical_max;
    uint8_t is_input;
    uint8_t is_relative;
};

#define HID_FIELDS_MAX 96
#define HID_USAGE_MAP  256        /* Button usage -> enum gc_in, 0 = not a button */

struct hid_pad {
    struct hid_field fields[HID_FIELDS_MAX];
    unsigned n;
    uint8_t report_id;         /* the gamepad report id, 0 when the descriptor has none */
    uint16_t payload_bits;     /* how long the payload has to be, in bits */
    /* Button page usage -> gc_in. A few pads number their buttons in their own way
     * (the Xbox Nano skips 3, 6, 9 and 10), so the table can come from an exception
     * list instead of the usual 1..11 order. */
    uint8_t map[HID_USAGE_MAP];
    const char *map_name;      /* where the order came from, for the log */
    /* One line for the log: which top-level collections the descriptor has, in the
     * order they appear, e.g. "gamepad(0x01) keyboard(0x05) vendor(0xFF45/0x63)". */
    char collections[128];
    unsigned others;           /* top-level collections that are not the gamepad */
    /* The first field we do not know what to do with, for the log. */
    uint16_t un_page, un_usage;
    uint8_t un_report;
    int un_seen;
    /* Why this device is not a gamepad we can drive; empty when it is. */
    char why[80];
};

/* 0: this is not a gamepad (pad->why says why). 1: the table is ready.
 * vid/pid are only used for the button-numbering exceptions. */
int hid_parse_descriptor(const uint8_t *d, size_t n, uint16_t vid, uint16_t pid,
                         struct hid_pad *pad);

/* 0: the report is not ours (wrong id or too short). 1: out is filled. */
int hid_decode(const struct hid_pad *pad, const uint8_t *report, uint32_t len,
               struct gc_input *out);

/* Which of several parsed interfaces is the gamepad: the first one that parsed.
 * -1 when none did. With two HID interfaces (the GameSir G7 SE) the first is often not
 * the pad, so the choice is a rule, not a guess in the caller. */
int hid_pick_interface(const struct hid_pad *cand, unsigned n);

/* Text for the log: "A=b1 B=b2 X=b4 …" and "X=0..1023 Y=… LT=… hat=0..7". Both
 * return the buffer, which is never NULL for a parsed pad. */
const char *hid_map_text(const struct hid_pad *pad, char *buf, size_t len);
const char *hid_axes_text(const struct hid_pad *pad, char *buf, size_t len);

/* A descriptor we can work with: at least a handful of bytes and not a zero answer.
 * A dongle mid-enumeration answers 2 bytes of 00 00, which is not a descriptor. */
int hid_descriptor_ok(const uint8_t *d, int n);

/* Read the report descriptor of a HID interface: GET_DESCRIPTOR on EP0, before any
 * detach (that is the order that works on a PS5). Up to three attempts 20 ms apart,
 * because the same device answers 166 bytes once and 2 bytes of zeros the next time.
 * >0: bytes, <0: -errno; *attempts says how many tries it took. */
int hid_read_report_descriptor(int fd, unsigned iface, uint8_t *buf, size_t len,
                               int *attempts);
