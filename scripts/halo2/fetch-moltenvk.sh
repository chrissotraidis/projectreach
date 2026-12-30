#!/bin/sh
# Fetch the pinned official KhronosGroup MoltenVK XCFramework into ignored generated/halo2-moltenvk/
# and verify its SHA-256 against config/halo2-moltenvk.lock.json before extracting.
set -eu

ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
LOCK="$ROOT/config/halo2-moltenvk.lock.json"
OUT="$ROOT/generated/halo2-moltenvk"
XC="$OUT/MoltenVK/MoltenVK/dynamic/MoltenVK.xcframework"
MAC_DYLIB="$OUT/MoltenVK/MoltenVK/dynamic/dylib/macOS/libMoltenVK.dylib"
LICENSE_FILE="$OUT/MoltenVK/LICENSE"

if [ -d "$XC/ios-arm64/MoltenVK.framework" ] && [ -d "$XC/ios-arm64_x86_64-simulator/MoltenVK.framework" ] && [ -f "$MAC_DYLIB" ] && [ -f "$LICENSE_FILE" ]; then
    echo "MoltenVK already present at $XC"
    exit 0
fi

URL="$(python3 -c 'import json,sys; print(json.load(open(sys.argv[1]))["url"])' "$LOCK")"
SHA="$(python3 -c 'import json,sys; print(json.load(open(sys.argv[1])).get("sha256", ""))' "$LOCK")"
mkdir -p "$OUT"
TMP="$OUT/MoltenVK-all.tar.tmp"
echo "==> downloading $URL"
curl -fL --retry 3 -o "$TMP" "$URL"
if [ -n "$SHA" ]; then
    GOT="$(shasum -a 256 "$TMP" | awk '{print $1}')"
    if [ "$GOT" != "$SHA" ]; then
        rm -f "$TMP"
        echo "ERROR: MoltenVK SHA-256 mismatch (expected $SHA, got $GOT)" >&2
        exit 1
    fi
fi
echo "==> extracting into $OUT"
tar -xf "$TMP" -C "$OUT"
rm -f "$TMP"
ls -la "$XC"
