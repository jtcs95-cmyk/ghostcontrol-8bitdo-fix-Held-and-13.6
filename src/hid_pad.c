/* SPDX-License-Identifier: GPL-3.0-or-later
 * HID report descriptor parser and report decoder.
 *
 * Only what a gamepad needs: the top-level Application collection has to say
 * Generic Desktop / Game Pad (0x01/0x05) or Joystick (0x01/0x04) — that is what
 * tells a real pad from the vendor collections some adapters expose (our 8BitDo in
 * DualShock 4 mode answers with usage page 0x8C, which is why it is refused here).
 * Inside it, every Input item becomes a field with its usage, so the decoder knows
 * where each axis and button sits without a single id-specific line.
 *
 * Things real pads do that a naive parser gets wrong, all handled here:
 *  - a descriptor holds more than one top-level collection (the Xbox Nano has a
 *    gamepad, a keyboard and a vendor one) — only the gamepad is used;
 *  - one Usage Page stays in force for many usages, so 05 02 09 c5 … 09 c4 is two
 *    Simulation usages, not one;
 *  - Button usages are not always 1..11 in Xbox order (the Nano skips 3, 6, 9, 10),
 *    so an exception table by USB id goes first.
 */
#include "hid_pad.h"
#include <stdio.h>
#include <string.h>

int hid_descriptor_ok(const uint8_t *d, int n) {
    int nonzero = 0;
    if (!d || n < 8) return 0;
    if (d[0] == 0) return 0;                    /* an item prefix is never 0x00 */
    for (int i = 0; i < 8 && i < n; i++) if (d[i]) nonzero = 1;
    return nonzero;
}

/* ── buttons ────────────────────────────────────────────────────────────── */

/* The usual order, used by every pad that numbers its buttons 1..11. */
static void map_default(uint8_t *map) {
    static const uint8_t order[] = {
        GI_A, GI_B, GI_X, GI_Y, GI_LB, GI_RB, GI_VIEW, GI_MENU, GI_LS, GI_RS, GI_XBOX
    };
    memset(map, 0, HID_USAGE_MAP);
    for (unsigned i = 0; i < sizeof order / sizeof order[0]; i++) map[i + 1] = order[i];
}

/* Xbox Nano (wired 045e:0b4e, Bluetooth 045e:0b4f), from its own descriptor as
 * xpadneo reads it: A=1 B=2 X=4 Y=5 LB=7 RB=8 View=11 Menu=12 Guide=13 L3=14 R3=15.
 * Usages 3, 6, 9 and 10 do not exist on it, so the usual order would shift every
 * button by one from X on. */
static const struct { uint16_t vid, pid; uint8_t usage, gi; } button_exceptions[] = {
    { 0x045e, 0x0b4e,  1, GI_A },   { 0x045e, 0x0b4e,  2, GI_B },
    { 0x045e, 0x0b4e,  4, GI_X },   { 0x045e, 0x0b4e,  5, GI_Y },
    { 0x045e, 0x0b4e,  7, GI_LB },  { 0x045e, 0x0b4e,  8, GI_RB },
    { 0x045e, 0x0b4e, 11, GI_VIEW },{ 0x045e, 0x0b4e, 12, GI_MENU },
    { 0x045e, 0x0b4e, 13, GI_XBOX },{ 0x045e, 0x0b4e, 14, GI_LS },
    { 0x045e, 0x0b4e, 15, GI_RS },
    { 0x045e, 0x0b4f,  1, GI_A },   { 0x045e, 0x0b4f,  2, GI_B },
    { 0x045e, 0x0b4f,  4, GI_X },   { 0x045e, 0x0b4f,  5, GI_Y },
    { 0x045e, 0x0b4f,  7, GI_LB },  { 0x045e, 0x0b4f,  8, GI_RB },
    { 0x045e, 0x0b4f, 11, GI_VIEW },{ 0x045e, 0x0b4f, 12, GI_MENU },
    { 0x045e, 0x0b4f, 13, GI_XBOX },{ 0x045e, 0x0b4f, 14, GI_LS },
    { 0x045e, 0x0b4f, 15, GI_RS },
};

static int map_exception(uint16_t vid, uint16_t pid, uint8_t *map) {
    int any = 0;
    for (unsigned i = 0; i < sizeof button_exceptions / sizeof button_exceptions[0]; i++) {
        if (button_exceptions[i].vid != vid || button_exceptions[i].pid != pid) continue;
        if (!any) memset(map, 0, HID_USAGE_MAP);
        map[button_exceptions[i].usage] = button_exceptions[i].gi;
        any = 1;
    }
    return any;
}

/* ── descriptor parsing ─────────────────────────────────────────────────── */

struct id_bits { uint8_t id; uint32_t bits; };

static uint32_t *bits_of(struct id_bits *t, unsigned *n, uint8_t id) {
    for (unsigned i = 0; i < *n; i++)
        if (t[i].id == id) return &t[i].bits;
    if (*n >= 8) return &t[0].bits;         /* more report ids than a pad needs */
    t[*n].id = id; t[*n].bits = 0;
    return &t[(*n)++].bits;
}

static int32_t item_value(const uint8_t *p, unsigned size, int sign) {
    int32_t v = 0;
    for (unsigned b = 0; b < size; b++) v |= (int32_t)p[b] << (8 * b);
    if (sign && size == 1 && (v & 0x80)) v |= ~0xff;
    if (sign && size == 2 && (v & 0x8000)) v |= ~0xffff;
    return v;
}

/* "gamepad(0x01) keyboard(0x05) vendor(0xFF45/0x63)" — one string for the log. */
static void note_collection(struct hid_pad *pad, uint32_t page, uint32_t usage) {
    char one[40];
    const char *what = 0;
    if (page == 0x01 && (usage == 0x05 || usage == 0x04)) what = "gamepad";
    else if (page == 0x01 && usage == 0x06) what = "keyboard";
    else if (page == 0x01 && usage == 0x02) what = "mouse";
    else if (page == 0x01 && usage == 0x80) what = "system";
    int gamepad = page == 0x01 && (usage == 0x05 || usage == 0x04);
    if (what) snprintf(one, sizeof one, "%s(0x%02x)", what, (unsigned)usage);
    else snprintf(one, sizeof one, "vendor(0x%04X/0x%02x)", (unsigned)page, (unsigned)usage);
    if (!gamepad) pad->others++;
    size_t have = strlen(pad->collections);
    if (have + 1 < sizeof pad->collections)
        snprintf(pad->collections + have, sizeof pad->collections - have, "%s%s",
                 have ? " " : "", one);
}

/* Do we know what to do with this input field? */
static int usage_known(uint16_t page, uint32_t usage) {
    if (page == 0x01)
        return (usage >= 0x30 && usage <= 0x39) || (usage >= 0x90 && usage <= 0x93);
    if (page == 0x02) return usage == 0xc4 || usage == 0xc5;
    return 0;
}

int hid_parse_descriptor(const uint8_t *d, size_t n, uint16_t vid, uint16_t pid,
                         struct hid_pad *pad) {
    struct id_bits ib[8];
    unsigned nib = 0, depth = 0, nusages = 0;
    uint32_t usages[16];
    uint16_t usage_page = 0, usage_min = 0;
    int32_t lmin = 0, lmax = 0;
    uint32_t rsize = 0, rcount = 0;
    uint8_t report_id = 0;
    int app = 0;                            /* inside a gamepad Application collection */
    int saw_app = 0;
    size_t i = 0;

    if (!d || !pad || n == 0) return 0;
    memset(pad, 0, sizeof *pad);
    memset(ib, 0, sizeof ib);
    if (!map_exception(vid, pid, pad->map)) map_default(pad->map);
    while (i < n) {
        uint8_t prefix = d[i];
        unsigned size, type, tag;
        int32_t val;
        if (prefix == 0xfe) {               /* long item: length, tag, data */
            if (i + 1 >= n) break;
            i += 3 + d[i + 1];
            continue;
        }
        size = prefix & 3;
        if (size == 3) size = 4;
        type = (prefix >> 2) & 3;
        tag = prefix >> 4;
        if (i + 1 + size > n) break;
        val = item_value(d + i + 1, size, 0);

        if (type == 0) {                    /* main */
            if (tag == 0xa) {               /* Collection */
                if (depth == 0) {
                    uint32_t u = nusages ? usages[0] : ((uint32_t)usage_page << 16) | usage_min;
                    uint32_t page = u >> 16, use = u & 0xffff;
                    saw_app = 1;
                    app = page == 0x0001 && (use == 0x0005 || use == 0x0004);
                    note_collection(pad, page, use);
                    if (!app && !pad->why[0])
                        snprintf(pad->why, sizeof pad->why,
                                 "top collection is usage page 0x%04x usage 0x%02x, not a gamepad",
                                 (unsigned)page, (unsigned)use);
                }
                depth++;
            } else if (tag == 0xc) {        /* End Collection */
                if (depth) depth--;
                if (!depth) app = 0;
            } else if (tag == 0x8) {        /* Input */
                uint32_t *bits = bits_of(ib, &nib, report_id);
                if (app && !(val & 0x01) && pad->n < HID_FIELDS_MAX) {   /* 0x01 = Constant */
                    struct hid_field *f = &pad->fields[pad->n++];
                    uint32_t u = nusages ? usages[0] : ((uint32_t)usage_page << 16) | usage_min;
                    f->report_id = report_id;
                    f->bit_offset = (uint16_t)*bits;
                    f->size = (uint8_t)rsize;
                    f->count = (uint8_t)rcount;
                    f->usage_page = (uint16_t)(u >> 16);
                    f->usage = (uint16_t)(u & 0xffff);
                    f->logical_min = lmin;
                    f->logical_max = lmax;
                    f->is_input = 1;
                    f->is_relative = (val & 0x04) != 0;
                    if (!pad->report_id) pad->report_id = report_id;
                    if (!usage_known(f->usage_page, f->usage) && !pad->un_seen) {
                        pad->un_seen = 1;
                        pad->un_page = f->usage_page;
                        pad->un_usage = f->usage;
                        pad->un_report = report_id;
                    }
                }
                *bits += rsize * rcount;
            } else if (tag == 0x9 || tag == 0xb) {   /* Output, Feature: count them */
                uint32_t *bits = bits_of(ib, &nib, report_id);
                *bits += rsize * rcount;
            }
            nusages = 0;
        } else if (type == 1) {             /* global */
            int32_t sv = item_value(d + i + 1, size, 1);
            switch (tag) {
            case 0x0: usage_page = (uint16_t)val; break;   /* until the next one */
            case 0x1: lmin = sv; break;
            case 0x2: lmax = sv; break;
            case 0x7: rsize = (uint32_t)val; break;
            case 0x8: report_id = (uint8_t)val; break;
            case 0x9: rcount = (uint32_t)val; break;
            }
        } else if (type == 2) {             /* local */
            if (tag == 0x0) {
                if (nusages < 16) usages[nusages++] = ((uint32_t)usage_page << 16) | (val & 0xffff);
            } else if (tag == 0x1) {
                usage_min = (uint16_t)val;
            } else if (tag == 0x2) {
                /* Usage Minimum/Maximum is how buttons are described: keep the first
                 * usage and let the k-th value become usage_min + k. Report Count says
                 * how many there are. */
                if (nusages < 16) usages[nusages++] = ((uint32_t)usage_page << 16) | usage_min;
            }
        }
        i += 1 + size;
    }
    if (!saw_app) {
        snprintf(pad->why, sizeof pad->why, "no top-level Application collection");
        return 0;
    }
    if (!pad->n) {
        if (!pad->why[0])
            snprintf(pad->why, sizeof pad->why, "a gamepad collection with no input fields");
        return 0;
    }
    pad->why[0] = 0;                        /* a gamepad was found: the others are fine */
    for (unsigned k = 0; k < pad->n; k++) {
        unsigned end = pad->fields[k].bit_offset + pad->fields[k].size * pad->fields[k].count;
        if (end > pad->payload_bits) pad->payload_bits = (uint16_t)end;
    }
    return 1;
}

/* ── text for the log ───────────────────────────────────────────────────── */

static const char *gi_name(uint8_t gi) {
    static const char *const names[] = {
        "A", "B", "X", "Y", "LB", "RB", "LT", "RT", "L3", "R3",
        "View", "Menu", "Guide", "Share", "Up", "Down", "Left", "Right"
    };
    return gi < sizeof names / sizeof names[0] ? names[gi] : "?";
}

const char *hid_map_text(const struct hid_pad *pad, char *buf, size_t len) {
    size_t o = 0;
    buf[0] = 0;
    for (unsigned u = 1; u < HID_USAGE_MAP; u++) {
        if (!pad->map[u]) continue;
        int w = snprintf(buf + o, o < len ? len - o : 0, "%s%s=b%u",
                         o ? " " : "", gi_name(pad->map[u]), u);
        if (w > 0) o += (size_t)w;
        if (o >= len) break;
    }
    return buf;
}

const char *hid_axes_text(const struct hid_pad *pad, char *buf, size_t len) {
    size_t o = 0;
    buf[0] = 0;
    for (unsigned i = 0; i < pad->n && o < len; i++) {
        const struct hid_field *f = &pad->fields[i];
        const char *name = 0;
        if (f->usage_page == 0x01) {
            switch (f->usage) {
            case 0x30: name = "X"; break;  case 0x31: name = "Y"; break;
            case 0x32: name = "Rx"; break; case 0x33: name = "Rx"; break;
            case 0x35: name = "Ry"; break; case 0x34: name = "Ry"; break;
            case 0x39: name = "hat"; break;
            }
        } else if (f->usage_page == 0x02) {
            if (f->usage == 0xc5) name = "LT";      /* brake */
            if (f->usage == 0xc4) name = "RT";      /* accelerator */
        }
        if (!name) continue;
        int w = snprintf(buf + o, o < len ? len - o : 0, "%s%s=%ld..%ld", o ? " " : "",
                         name, (long)f->logical_min, (long)f->logical_max);
        if (w > 0) o += (size_t)w;
    }
    return buf;
}

/* ── decoding ───────────────────────────────────────────────────────────── */

static uint32_t bits_at(const uint8_t *p, uint32_t len, uint32_t off, unsigned size) {
    uint32_t v = 0;
    for (unsigned b = 0; b < size; b++) {
        uint32_t bit = off + b;
        if (bit / 8 >= len) return v;
        if (p[bit / 8] & (1u << (bit % 8))) v |= 1u << b;
    }
    return v;
}

static uint8_t axis(uint32_t v, int32_t lo, int32_t hi) {
    int32_t span = hi - lo;
    int32_t d;
    if (span <= 0) return 128;
    d = (int32_t)v - lo;
    if (d < 0) d = 0;
    if (d > span) d = span;
    return (uint8_t)(((int64_t)d * 255 + span / 2) / span);
}

static void hat_to_buttons(uint32_t v, struct gc_input *out) {
    static const uint32_t d[8] = {
        GI_BIT(GI_UP),
        GI_BIT(GI_UP) | GI_BIT(GI_RIGHT),
        GI_BIT(GI_RIGHT),
        GI_BIT(GI_DOWN) | GI_BIT(GI_RIGHT),
        GI_BIT(GI_DOWN),
        GI_BIT(GI_DOWN) | GI_BIT(GI_LEFT),
        GI_BIT(GI_LEFT),
        GI_BIT(GI_UP) | GI_BIT(GI_LEFT),
    };
    if (v < 8) out->buttons |= d[v];
}

int hid_decode(const struct hid_pad *pad, const uint8_t *report, uint32_t len,
               struct gc_input *out) {
    const uint8_t *p;
    uint32_t n;
    int used = 0;

    if (!pad || !report || !out) return 0;
    if (pad->report_id) {
        if (len < 2 || report[0] != pad->report_id) return 0;
        p = report + 1;
        n = len - 1;
    } else {
        p = report;
        n = len;
    }
    if (pad->payload_bits && n * 8 < pad->payload_bits) return 0;   /* cut short */
    memset(out, 0, sizeof *out);
    out->lx = out->ly = out->rx = out->ry = 128;

    for (unsigned i = 0; i < pad->n; i++) {
        const struct hid_field *f = &pad->fields[i];
        for (unsigned k = 0; k < f->count; k++) {
            uint32_t v = bits_at(p, n, (uint32_t)f->bit_offset + k * f->size, f->size);
            uint32_t usage = f->usage + k;
            if (f->is_relative) continue;           /* mice, wheels: not a pad axis */
            if (f->usage_page == 0x01) {            /* Generic Desktop */
                switch (usage) {
                case 0x30: out->lx = axis(v, f->logical_min, f->logical_max); used = 1; break;
                case 0x31: out->ly = axis(v, f->logical_min, f->logical_max); used = 1; break;
                case 0x32: out->rx = axis(v, f->logical_min, f->logical_max); used = 1; break;
                case 0x33: out->rx = axis(v, f->logical_min, f->logical_max); used = 1; break;
                case 0x35: out->ry = axis(v, f->logical_min, f->logical_max); used = 1; break;
                case 0x34: out->ry = axis(v, f->logical_min, f->logical_max); used = 1; break;
                case 0x39: hat_to_buttons(v, out); used = 1; break;
                case 0x90: if (v) out->buttons |= GI_BIT(GI_UP); used = 1; break;
                case 0x91: if (v) out->buttons |= GI_BIT(GI_DOWN); used = 1; break;
                case 0x92: if (v) out->buttons |= GI_BIT(GI_RIGHT); used = 1; break;
                case 0x93: if (v) out->buttons |= GI_BIT(GI_LEFT); used = 1; break;
                }
            } else if (f->usage_page == 0x02) {     /* Simulation Controls */
                if (usage == 0xc5) { out->lt = axis(v, f->logical_min, f->logical_max); used = 1; }
                if (usage == 0xc4) { out->rt = axis(v, f->logical_min, f->logical_max); used = 1; }
            } else if (f->usage_page == 0x09) {     /* Button */
                uint8_t gi = usage < HID_USAGE_MAP ? pad->map[usage] : 0;
                if (gi) {
                    if (v) out->buttons |= GI_BIT(gi);
                    used = 1;
                }
            }
        }
    }
    return used || pad->n > 0;
}
