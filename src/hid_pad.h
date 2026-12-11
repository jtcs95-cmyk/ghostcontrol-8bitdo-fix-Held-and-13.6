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

struct hid_pad {
    struct hid_field fields[HID_FIELDS_MAX];
    unsigned n;
    uint8_t report_id;         /* the input report id, 0 when the descriptor has none */
    uint16_t payload_bits;     /* how long the payload has to be, in bits */
    /* Why this device is not a gamepad we can drive; empty when it is. */
    char why[80];
};

/* 0: this is not a gamepad (pad->why says why). 1: the table is ready. */
int hid_parse_descriptor(const uint8_t *d, size_t n, struct hid_pad *pad);

/* 0: the report is not ours (wrong id or too short). 1: out is filled. */
int hid_decode(const struct hid_pad *pad, const uint8_t *report, uint32_t len,
               struct gc_input *out);

/* A descriptor we can work with: at least a handful of bytes and not a zero answer.
 * A dongle mid-enumeration answers 2 bytes of 00 00, which is not a descriptor. */
int hid_descriptor_ok(const uint8_t *d, int n);

/* Read the report descriptor of a HID interface: GET_DESCRIPTOR on EP0, before any
 * detach (that is the order that works on a PS5). Up to three attempts 20 ms apart,
 * because the same device answers 166 bytes once and 2 bytes of zeros the next time.
 * >0: bytes, <0: -errno; *attempts says how many tries it took. */
int hid_read_report_descriptor(int fd, unsigned iface, uint8_t *buf, size_t len,
                               int *attempts);
