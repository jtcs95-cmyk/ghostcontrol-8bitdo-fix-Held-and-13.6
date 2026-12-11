/* SPDX-License-Identifier: GPL-3.0-or-later
 * Deviations from the usual Xbox button order, as data.
 *
 * A pad that numbers its buttons 1..11 in the usual order needs no line here. A pad
 * that does not (the Xbox Nano skips 3, 6, 9 and 10) gets one row, and the parser asks
 * this table first — there is no `if (vid == ...)` anywhere in the parsing code.
 */
#pragma once
#include <stdint.h>

#define PAD_MAP_BTN 16          /* Button page usages that can be mapped */

struct pad_map {
    uint16_t vid, pid;
    const char *name;           /* for the log and the compatibility table */
    /* usage -> enum gc_in; 0 means this usage is not a button on this pad. */
    uint8_t btn[PAD_MAP_BTN];
    /* Non-zero when the axes need more than the usual X/Y/Z-Rz order; 0 today, and the
     * field is here so the next pad can be a row instead of a branch. */
    uint8_t axes_override;
};

/* NULL when the pad follows the usual order. */
const struct pad_map *pad_map_find(uint16_t vid, uint16_t pid);

/* Fill a usage table of PAD_MAP_BTN entries from the row; returns 0 when the row is
 * NULL (nothing to apply). */
int pad_map_apply(const struct pad_map *m, uint8_t *btn);
