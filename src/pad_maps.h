/* SPDX-License-Identifier: GPL-3.0-or-later
 * Deviations from the standard Xbox button order (1..11), as data.
 *
 * A pad that numbers its buttons 1..11 in the usual order needs no row here. A pad
 * that does not gets one row in pad_maps.c, and the HID parser checks this table first.
 */
#pragma once
#include <stdint.h>

#define PAD_MAP_BTN 16          /* Button page usages 0..15 */

struct pad_map {
    uint16_t vid, pid;
    const char *name;           /* for the log */
    /* usage -> enum gc_in; HID_MAP_NONE (0xff) means this usage is not mapped. */
    uint8_t btn[PAD_MAP_BTN];
};

/* NULL when the pad follows the standard 1..11 Xbox order. */
const struct pad_map *pad_map_find(uint16_t vid, uint16_t pid);
