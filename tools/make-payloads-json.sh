#!/usr/bin/env bash
# Writes the release's catalog for PS5 Payload Manager (a custom source, schema:
# https://github.com/itsPLK/ps5-payload-manager/blob/main/CUSTOM_REPOSITORIES.md):
# one payload, this release's ELF and its SHA-256, so the manager can install
# and update it. Also writes the icon catalog the payloads.json points at, so
# the manager shows the payload's own icon instead of its generated fallback.
#
#   tools/make-payloads-json.sh GC_v0.5_8bitdo.elf [payloads.json] [icons.json]
#
# Upload both files to the release: `payloads.json` and the icon catalog next to
# it (the catalog's `icons_url` is relative, so it resolves against the release
# asset URL). GitHub serves the latest release's copy at a fixed address, the
# one added to the manager:
#
#   https://github.com/kh-mitya/ghostcontrol-8bitdo/releases/latest/download/payloads.json
#
# The version comes from VERSION in src/main.c and must match the ELF's name.
# The id stays "ghostcontrol-8bitdo" across releases: the manager keeps
# favorites and autoload by id, even though the file name carries the version.
set -euo pipefail

root=$(cd "$(dirname "$0")/.." && pwd)
[[ $# -ge 1 && $# -le 3 ]] || { echo "usage: $0 <GC_vX.Y_8bitdo.elf> [payloads.json] [icons.json]" >&2; exit 2; }
elf=$1
out=${2:-payloads.json}
icons_out=${3:-$(dirname "$out")/icons.json}
repo=kh-mitya/ghostcontrol-8bitdo
icon_key=ghostcontrol
icon_svg=$root/tools/icon0.svg

version=$(sed -n 's/^#define VERSION *"ghostcontrol-8bitdo \(v[0-9.]*\)".*/\1/p' "$root/src/main.c")
[[ -n $version ]] || { echo "$0: no VERSION in src/main.c" >&2; exit 1; }
asset=GC_${version}_8bitdo.elf
[[ -f $elf && $(basename "$elf") == "$asset" ]] || { echo "$0: expected a file named $asset" >&2; exit 1; }
sha=$(sha256sum -- "$elf" | cut -d' ' -f1)

# The manager takes base64 PNG, JPEG or SVG data URIs up to 12,288 characters per
# icon; anything larger rejects the whole icon update.
[[ -f $icon_svg ]] || { echo "$0: no tools/icon0.svg" >&2; exit 1; }
icon_uri="data:image/svg+xml;base64,$(base64 -w0 -- "$icon_svg")"
(( ${#icon_uri} <= 12288 )) || { echo "$0: icon data URI is ${#icon_uri} characters, the manager allows 12288" >&2; exit 1; }

cat > "$out" << EOF
{
  "name": "GhostControl 8BitDo",
  "icons_url": "icons.json",
  "payloads": [
    {
      "id": "ghostcontrol-8bitdo",
      "name": "GhostControl 8BitDo",
      "filename": "$asset",
      "url": "https://github.com/$repo/releases/download/$version/$asset",
      "version": "$version",
      "last_update": "$(date -u +%F)",
      "description": "Play on the PS5 with Xbox, Switch, XInput, and HID/D-input controllers (wired or via 8BitDo adapters): virtual DualSense pads with a button mapper on port 8096 and a Media tile.",
      "category": "Utilities & Tools",
      "checksum": "$sha",
      "author": "kh-mitya",
      "source": "https://github.com/$repo",
      "details_url": "https://github.com/$repo#readme",
      "icon_key": "$icon_key"
    }
  ]
}
EOF

cat > "$icons_out" << EOF
{
  "icons": {
    "$icon_key": "$icon_uri"
  }
}
EOF

python3 -I -c '
import json, sys
payloads = json.load(open(sys.argv[1]))
icons = json.load(open(sys.argv[2]))
item = payloads["payloads"][0]
assert payloads["icons_url"] == "icons.json", payloads["icons_url"]
assert item["checksum"] == sys.argv[3]
assert item["icon_key"] in icons["icons"], "icon_key missing from the icon catalog"
assert len(icons["icons"]) == 1
' "$out" "$icons_out" "$sha"
echo "wrote $out and $icons_out: $asset, sha256 $sha"
