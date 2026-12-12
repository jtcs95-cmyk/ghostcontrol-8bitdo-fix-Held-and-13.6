#!/usr/bin/env bash
# Build one payload in an isolated /tmp copy from committed HEAD inside a Docker
# image with PS5 Payload SDK (override image via GC_BUILD_IMAGE).
#
#   GC_BUILD_IMAGE=<image> scripts/build.sh [version-tag] [dest.elf] [--tester]
#   scripts/build.sh v0.7-test /path/to/GC_v0.7-test_8bitdo.elf --tester
set -eu

image="${GC_BUILD_IMAGE:-ps5-payload-sdk:latest}"
tag="${1:-v0.7-test}"
dest="${2:-}"
tester=""
for arg in "$@"; do
    if [ "$arg" = "--tester" ]; then tester="GC_TESTER=1"; fi
done
if [ "$dest" = "--tester" ]; then dest=""; fi
banner="ghostcontrol-8bitdo ${tag}"

root="$(cd "$(dirname "$0")/.." && pwd)"
tmp="$(mktemp -d /tmp/gc-build-XXXXXX)"
trap 'rm -rf "$tmp"' EXIT

git -C "$root" archive HEAD | tar -x -C "$tmp"

docker run --rm -u "$(id -u):$(id -g)" -v "$tmp:/src" -w /src \
    -e PS5_PAYLOAD_SDK=/opt/ps5-payload-sdk \
    "$image" \
    make "GC_VERSION=${banner}" $tester > "$tmp/build.log" 2>&1 || {
        echo "build failed:" >&2
        cat "$tmp/build.log" >&2
        exit 1
    }

warnings=$(grep -ci 'warning' "$tmp/build.log" || true)
elf="$tmp/ghostcontrol-8bitdo.elf"
if [ ! -f "$elf" ]; then
    echo "build failed: ELF not produced" >&2
    cat "$tmp/build.log" >&2
    exit 1
fi

echo "banner in binary: $(strings "$elf" | grep -m1 'ghostcontrol-8bitdo v' || echo '?')"
echo "tester log: ${tester:-off}"
echo "warnings: $warnings"
sha256sum "$elf"
if [ -n "$dest" ]; then
    mkdir -p "$(dirname "$dest")"
    cp "$elf" "$dest"
    echo "copied to $dest"
fi
