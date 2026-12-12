/* SPDX-License-Identifier: GPL-3.0-or-later
 * Self-describing HID gamepad parser and decoder.
 * Pure C, no USB ioctls: testable on a host.
 */
#pragma once
#include <stddef.h>
#include <stdint.h>
#include "input.h"

/* One Input item: `count` values of `size` bits starting at `bit_offset` in the
 * report payload (after the optional report id byte). */
struct hid_field {
    uint8_t report_id;
    uint16_t bit_offset;
    uint8_t size;
    uint8_t count;
    uint16_t usage_page;
    uint16_t usage;            /* first usage */
    uint16_t usage_list[8];    /* declared usages in order (non-consecutive lists like X,Y,Z,Rz) */
    uint8_t n_usage;
    int32_t logical_min, logical_max;
    uint8_t is_relative;
};

#define HID_FIELDS_MAX 96
#define HID_USAGE_MAP  256
/* GI_A is 0, so 0 cannot mean "unmapped". */
#define HID_MAP_NONE   0xff

static inline int hid_map_gi(const uint8_t *map, uint32_t usage) {
    return usage < HID_USAGE_MAP && map[usage] != HID_MAP_NONE ? (int)map[usage] : -1;
}

struct hid_pad {
    struct hid_field fields[HID_FIELDS_MAX];
    unsigned n;
    uint8_t report_id;         /* chosen gamepad report id, 0 when descriptor uses no ids */
    int has_report_id;         /* 1 once report_id has been latched from the first gamepad input */
    uint16_t payload_bits;     /* minimum payload length in bits for report_id */
    uint8_t map[HID_USAGE_MAP];
    const char *map_name;
    char collections[128];
    unsigned others;
    uint16_t un_page, un_usage;
    uint8_t un_report;
    int un_seen;
    int bad_collection;        /* 1 when a top-level collection had usage page 0 (shifted junk) */
    char why[80];
};

/* 0: not a usable gamepad (pad->why explains); 1: ready to decode. */
int hid_parse_descriptor(const uint8_t *d, size_t n, uint16_t vid, uint16_t pid,
                         struct hid_pad *pad);

/* 0: wrong report id or truncated; 1: out filled. */
int hid_decode(const struct hid_pad *pad, const uint8_t *report, uint32_t len,
               struct gc_input *out);

/* 1 when a top-level Application collection was seen at all. */
int hid_has_app_collection(const struct hid_pad *pad);

/* 1 when every top-level collection had a non-zero usage page. */
int hid_collections_real(const struct hid_pad *pad);

/* 1 when the gamepad has a Generic Desktop X axis (guards against truncated reads). */
int hid_has_dx(const struct hid_pad *pad);

/* Which button mask creates the virtual pad for this HID controller:
 * GI_BIT(GI_XBOX) | GI_BIT(GI_MENU) (Xbox/Home or Menu/Start/+) when mapped,
 * matching XInput and covering single Joy-Con / fightsticks without Guide;
 * 0xffffffffu (any button) only when neither is present in the descriptor. */
uint32_t hid_make_mask(const struct hid_pad *pad);

/* Compact log strings ("A=b1 B=b2 ..." and "X=0..255 ..."). */
const char *hid_map_text(const struct hid_pad *pad, char *buf, size_t len);
const char *hid_axes_text(const struct hid_pad *pad, char *buf, size_t len);

/* Basic sanity check on raw descriptor bytes (rejects short / 0x00-prefixed answers). */
int hid_descriptor_ok(const uint8_t *d, int n);

/* Single-shot GET_DESCRIPTOR(Report) on EP0 (implemented in hid_usb.c).
 * >0: bytes read; <0: -errno. */
int hid_read_report_descriptor(int fd, unsigned iface, uint8_t *buf, size_t len);
