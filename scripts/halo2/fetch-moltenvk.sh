#!/bin/sh
# Fetch the pinned official KhronosGroup MoltenVK XCFramework into ignored generated/halo2-moltenvk/.
set -eu

ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
LOCK="$ROOT/config/halo2-moltenvk.lock.json"
OUT="$ROOT/generated/halo2-moltenvk"
XC="$OUT/MoltenVK/MoltenVK/dynamic/MoltenVK.xcframework"

if [ -d "$XC/ios-arm64/MoltenVK.framework" ] && [ -d "$XC/ios-arm64_x86_64-simulator/MoltenVK.framework" ]; then
    echo "MoltenVK already present at $XC"
    exit 0
fi

URL="$(/opt/homebrew/bin/python3 -c 'import json,sys; print(json.load(open(sys.argv[1]))["url"])' "$LOCK" 2>/dev/null || python3 -c 'import json,sys; print(json.load(open(sys.argv[1]))["url"])' "$LOCK")"
mkdir -p "$OUT"
TMP="$OUT/MoltenVK-all.tar"
echo "==> downloading $URL"
curl -fL --retry 3 -o "$TMP" "$URL"
echo "==> extracting into $OUT"
tar -xf "$TMP" -C "$OUT"
rm -f "$TMP"
ls -la "$XC"
