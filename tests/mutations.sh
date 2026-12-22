#!/usr/bin/env bash
# Mutation check: inject each real bug one at a time and verify the host test suite
# turns red for every single one. Uses the current working tree and cleans up /tmp.
set -eu
root="$(cd "$(dirname "$0")/.." && pwd)"
tmp="$(mktemp -d /tmp/gc-mut-XXXXXX)"
trap 'rm -rf "$tmp"' EXIT

tar -C "$root" --exclude=.git --exclude=tests/build --exclude=bugreports --exclude=.agents -cf - . | tar -C "$tmp" -xf -

missed=0
run_case() {
    local name="$1" file="$2" from="$3" to="$4"
    local d="$tmp/case"
    rm -rf "$d"
    mkdir -p "$d"
    cp -a "$tmp/src" "$tmp/tests" "$d/"
    python3 - "$d/$file" "$from" "$to" <<'PY'
import sys
path, old, new = sys.argv[1], sys.argv[2], sys.argv[3]
s = open(path, encoding='utf-8').read()
if s.count(old) != 1:
    sys.exit("mutation target count=%d in %s" % (s.count(old), path))
open(path, 'w', encoding='utf-8').write(s.replace(old, new, 1))
PY
    local out failed
    out=$(cd "$d" && bash tests/run.sh 2>&1 || true)
    failed=$(printf '%s\n' "$out" | grep -E '^FAIL ' | sed 's/^FAIL //;s/ .*//' | tr '\n' ' ')
    if [ -z "$failed" ]; then
        printf '%-46s STILL GREEN  <- missed!\n' "$name"
        missed=$((missed + 1))
    else
        printf '%-46s red: %s\n' "$name" "$failed"
    fi
}

echo "mutation / test that caught it"
run_case "A lost (GI_A = 0 taken as unmapped)"        src/hid_pad.c \
    '} else if (f->usage_page == 0x09) {
                int gi = hid_map_gi(pad->map, usage);' \
    '} else if (f->usage_page == 0x09) {
                int gi = pad->map[usage] ? (int)pad->map[usage] : -1;'
run_case "unused usage shown in hid_map_text"         src/hid_pad.c \
    'if (pad->map[u] == HID_MAP_NONE) continue;' 'if (0) continue;'
run_case "axis field uses usage+k instead of list"    src/hid_pad.c \
    'uint32_t v = bits_at(p, n, (uint32_t)f->bit_offset + k * f->size, f->size);
            uint32_t usage = k < f->n_usage ? f->usage_list[k] : f->usage + k;' \
    'uint32_t v = bits_at(p, n, (uint32_t)f->bit_offset + k * f->size, f->size);
            uint32_t usage = f->usage + k;'
run_case "triggers swapped (C4/C5)"                   src/hid_pad.c \
    'if (usage == 0xc5) { out->lt = axis(v, f->logical_min, f->logical_max); used = 1; }' \
    'if (usage == 0xc4) { out->lt = axis(v, f->logical_min, f->logical_max); used = 1; }'
run_case "Output item shifts Input bit offset"        src/hid_pad.c \
    '} else if (tag == 0x8) {        /* Input (Output/Feature have separate bit spaces) */' \
    '} else if (tag == 0x8 || tag == 0x9) {'
run_case "1-based hat ignores logical_min (ghost Up)" src/hid_pad.c \
    'out->buttons |= gi_hat((uint32_t)((int32_t)v - f->logical_min));' \
    'out->buttons |= gi_hat(v);'
run_case "profile combo uses View (collides 8BitDo)"  src/mapper.c \
    'const uint32_t menu = GI_BIT(GI_MENU), lb = GI_BIT(GI_LB), rb = GI_BIT(GI_RB);' \
    'const uint32_t menu = GI_BIT(GI_VIEW), lb = GI_BIT(GI_LB), rb = GI_BIT(GI_RB);'
run_case "cache skips detach before read"             src/hid_cache.c \
    'if (detach) detach(fd, iface, ctx);' '(void)detach;'
run_case "cache ignores mtime invalidation"           src/hid_cache.c \
    'if (mtime && e->mtime != mtime) return 0;' 'if (0 && mtime) return 0;'
run_case "cache accepts gamepad without X axis"       src/hid_cache.c \
    'if (probe.n > 0 && !hid_has_dx(&probe)) continue;' ''
run_case "cache accepts shifted page-0 descriptor"    src/hid_cache.c \
    'if (!hid_has_app_collection(&probe) || !hid_collections_real(&probe)) {' \
    'if (!hid_has_app_collection(&probe)) {'
run_case "8BitDo IDLE receivers not skipped"          src/usb_guard.h \
    'return vid == 0x2dc8 && (pid == 0x3107 || pid == 0x207d);' 'return 0;'
run_case "swallow_guide always true (eats next Xbox)" src/pad_rules.h \
    'return (buttons & GI_BIT(GI_XBOX)) != 0;' 'return 1;'
run_case "Switch silence never neutralizes input"     src/pad_rules.h \
    'return pad_silence_closes(kind) && last_rx > 0 && now - last_rx >= PAD_NEUTRALIZE_MS;' \
    'return 0;'
run_case "backoff ignores mtime change on switch"     src/pad_rules.h \
    'if (failed_mtime && cur_mtime && cur_mtime != failed_mtime) return 0;' ''

echo
echo "missed: $missed"
exit "$missed"
