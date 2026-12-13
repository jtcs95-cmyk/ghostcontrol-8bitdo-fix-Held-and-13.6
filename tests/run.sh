#!/usr/bin/env bash
# Host tests for GhostControl. No PS5 SDK, no docker, no console:
#   bash tests/run.sh
# Each test is compiled on its own into tests/build/ and run; the script exits
# non-zero if any of them fails.
set -u

here="$(cd "$(dirname "$0")" && pwd)"
root="$(cd "$here/.." && pwd)"
build="$here/build"
cc="${CC:-cc}"
cflags="-O1 -Wall -Wextra -I $root/src -I $here/shim -DGC_TEST_DIR=\"$here\""

mkdir -p "$build"

names="test_xinput test_ds4 test_guard test_mapper test_hid test_slot test_cache test_multi test_rumble"
declare -a failed=() passed=()

for t in $names; do
    src="$here/$t.c"
    out="$build/$t"
    extra=""
    case "$t" in
        test_xinput) extra="$root/src/xinput_pad.c" ;;
        test_ds4)    extra="$root/src/ds4_pad.c" ;;
        test_mapper) extra="$root/src/mapper.c"; extra="$extra -lm" ;;
        test_hid)    extra="$root/src/hid_pad.c $root/src/pad_maps.c" ;;
        test_cache)  extra="$root/src/hid_pad.c $root/src/pad_maps.c $root/src/hid_cache.c" ;;
        test_multi)  extra="$root/src/xinput_pad.c $root/src/ds4_pad.c $root/src/hid_pad.c $root/src/pad_maps.c $root/src/mapper.c -lm" ;;
        test_rumble) extra="$root/src/rumble.c" ;;
    esac
    # shellcheck disable=SC2086
    if ! $cc $cflags -o "$out" "$src" $extra 2> "$build/$t.build.log"; then
        echo "FAIL $t (does not compile, see tests/build/$t.build.log)"
        cat "$build/$t.build.log"
        failed+=("$t")
        continue
    fi
    if "$out" > "$build/$t.run.log" 2>&1; then
        echo "ok   $t"
        passed+=("$t")
    else
        echo "FAIL $t"
        sed 's/^/     /' "$build/$t.run.log"
        failed+=("$t")
    fi
done

echo
echo "passed: ${#passed[@]}  failed: ${#failed[@]}"
if [ ${#failed[@]} -ne 0 ]; then
    printf 'failed tests: %s\n' "${failed[*]}"
    exit 1
fi
exit 0
