#!/usr/bin/env bash
# Mutation check: put each bug of the day back, one at a time, and see that the suite
# goes red. A test that stays green under its own bug is not a test.
#
#   bash tests/mutations.sh
set -u
root="$(cd "$(dirname "$0")/.." && pwd)"
tmp="$(mktemp -d /tmp/gc-mut-XXXXXX)"
git -C "$root" archive HEAD | tar -x -C "$tmp"
cp -r "$root/tests/." "$tmp/tests/" 2>/dev/null
find "$tmp/tests/build" -type f -delete 2>/dev/null

run_case() {
    local name="$1" file="$2" from="$3" to="$4"
    local d
    d="$(mktemp -d /tmp/gc-case-XXXXXX)"
    cp -r "$tmp"/. "$d"/
    python3 - "$d/$file" "$from" "$to" <<'PY'
import sys
path, old, new = sys.argv[1], sys.argv[2], sys.argv[3]
s = open(path, encoding='utf-8').read()
if old not in s:
    sys.exit("mutation target not found in %s" % path)
open(path, 'w', encoding='utf-8').write(s.replace(old, new, 1))
PY
    local out failed
    out=$(cd "$d" && bash tests/run.sh 2>&1)
    failed=$(printf '%s\n' "$out" | grep -E '^FAIL ' | sed 's/^FAIL //;s/ .*//' | tr '\n' ' ')
    if [ -z "$failed" ]; then
        printf '%-44s STILL GREEN  <- the test does not catch it\n' "$name"
    else
        printf '%-44s red: %s\n' "$name" "$failed"
    fi
}

echo "mutation / test that caught it"
run_case "A lost (GI_A = 0 taken as 'no button')" src/hid_pad.c \
    'int gi = hid_map_gi(pad->map, usage);
                if (gi >= 0) {' 'int gi = pad->map[usage];
                if (gi) {'
run_case "unused usage shown as a button"          src/hid_pad.c \
    'if (pad->map[u] == HID_MAP_NONE) continue;' 'if (0) continue;'
run_case "axis field named by usage+k"             src/hid_pad.c \
    'uint32_t usage = k < f->n_usage ? f->usage_list[k] : f->usage + k;' 'uint32_t usage = f->usage + k;'
run_case "triggers swapped (C4/C5)"                src/hid_pad.c \
    'if (usage == 0xc5) { out->lt = axis(v, f->logical_min, f->logical_max); used = 1; }' \
    'if (usage == 0xc4) { out->lt = axis(v, f->logical_min, f->logical_max); used = 1; }'
run_case "cache stores zeros"                      src/hid_cache.c \
    'memcpy(e->d, d, (size_t)len);' 'memset(e->d, 0, (size_t)len);'
run_case "read before the detach"                  src/hid_cache.c \
    '    if (detach) detach(fd, iface, ctx);' '    (void)detach;'
run_case "rewritten answer taken as a verdict"     src/hid_cache.c \
    'if (!hid_has_app_collection(&probe) || !hid_collections_real(&probe)) {' \
    'if (!hid_has_app_collection(&probe)) {'
run_case "gamepad without axes accepted"           src/hid_cache.c \
    'if (probe.n > 0 && !hid_has_dx(&probe)) continue;' ''
run_case "pad allowed before the DS4 format"       src/pad_rules.h \
    '    if (trial) return "format not confirmed";' ''
run_case "dead read never re-armed"                src/pad_rules.h \
    'return pending && arm_at != 0 && now - arm_at > READ_ARM_DEAD_MS;' 'return 0;'
run_case "EBUSY claimed as a transfer"             src/pad_rules.h \
    'return rc == 0;' 'return 1;'
run_case "any first interface taken"               src/hid_pad.c \
    'if (cand[i].n > 0 && cand[i].payload_bits > 0) return (int)i;' 'if (cand[i].n >= 0) return (int)i;'
run_case "self-described pad still tried as DS4"   src/pad_rules.h \
    'return kind == GC_KIND_DS4 && gamepad_iface >= 0;' 'return 0;'
run_case "read failure blacklists the device"      src/pad_rules.h \
    'return reason == PAD_HID_NO_GAMEPAD;' 'return 1;'
