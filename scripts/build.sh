#!/usr/bin/env bash
# Build one payload with the right banner — the only supported way.
#
#   scripts/build.sh              -> ghostcontrol-8bitdo v0.7-alpha3
#   scripts/build.sh alpha3-verbose
#   scripts/build.sh alpha3-guide
#
# Why not plain `make`: the banner lives in src/main.c as the default
# VERSION "ghostcontrol-8bitdo v0.6", so a bare make produces a v0.6 payload that is
# really alpha3 (that is how a v0.6 banner ended up on the console). This script exports
# HEAD into a clean tree, rewrites that one line, builds inside the payload docker image
# and prints the banner it really got plus the sha256.
set -eu

banner="${1:-alpha3}"
case "$banner" in
    alpha3|alpha3-verbose|alpha3-guide|alpha2) ;;
    *) echo "usage: $0 [alpha3|alpha3-verbose|alpha3-guide|alpha2]" >&2; exit 2 ;;
esac

root="$(cd "$(dirname "$0")/.." && pwd)"
tmp="$(mktemp -d /tmp/gc-build-XXXXXX)"
trap 'rm -rf "$tmp"' EXIT

git -C "$root" archive HEAD | tar -x -C "$tmp"

python3 - "$tmp/src/main.c" "$banner" <<'PY'
import sys
path, banner = sys.argv[1], sys.argv[2]
s = open(path, encoding='utf-8').read()
old = '#define VERSION   "ghostcontrol-8bitdo v0.6"'
new = '#define VERSION   "ghostcontrol-8bitdo v0.7-%s"' % banner
if old not in s:
    sys.exit('error: VERSION line not found in src/main.c — update scripts/build.sh')
open(path, 'w', encoding='utf-8').write(s.replace(old, new))
PY

docker run --rm -u "$(id -u):$(id -g)" -v "$tmp:/src" -w /src \
    -e PS5_PAYLOAD_SDK=/opt/ps5-payload-sdk \
    ps5upload-payload-build:latest bash -lc 'make' 2>&1 | tee "$tmp/build.log" >/dev/null
warnings=$(grep -c warning "$tmp/build.log" || true)
errors=$(grep -c 'error:' "$tmp/build.log" || true)
elf="$tmp/ghostcontrol-8bitdo.elf"
if [ ! -f "$elf" ]; then
    echo "build failed:" >&2
    grep -E 'error:|warning:' "$tmp/build.log" | head -20 >&2
    exit 1
fi
echo "banner in binary: $(strings "$elf" | grep -m1 'ghostcontrol-8bitdo v' || echo '?')"
echo "warnings: $warnings   errors: $errors"
sha256sum "$elf"
echo "elf: $elf (copied nowhere — use the path above or -o)"
if [ "${2:-}" ]; then cp "$elf" "$2"; echo "copied to $2"; fi
