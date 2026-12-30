#!/usr/bin/env bash
# Build minimal LGPL-2.1-or-later FFmpeg (libavcodec + libavutil) for Halo 2
# Bink films and WMA v2 music on Apple platforms (maccatalyst, iphonesimulator, iphoneos).
#
# Matches upstream ref/halo2-decompiled/port/library/film_decoder_build.sh:
#   - Zero GPL components (aborts unless configure reports "LGPL version 2.1 or later")
#   - Only decoders: bink, binkaudio_dct, binkaudio_rdft, wmav2
#   - Pinned release archive SHA-256 in config/halo2-ffmpeg.lock.json
#   - Cached per SDK under ignored ref/halo2-build/ffmpeg/out/<sdk>/
#
# Usage:
#   scripts/halo2/build-ffmpeg-apple.sh [--mac | --simulator | --device | --all] [--jobs N]
set -euo pipefail

ROOT=$(cd "$(dirname "$0")/../.." && pwd)
LOCK="$ROOT/config/halo2-ffmpeg.lock.json"
FF_WORK="$ROOT/ref/halo2-build/ffmpeg"
JOBS=$(sysctl -n hw.ncpu 2>/dev/null || echo 6)
SDKS=()

while [ $# -gt 0 ]; do
    case "$1" in
        --mac) SDKS+=("maccatalyst") ;;
        --simulator) SDKS+=("iphonesimulator") ;;
        --device) SDKS+=("iphoneos") ;;
        --all) SDKS=("maccatalyst" "iphonesimulator" "iphoneos") ;;
        --jobs) JOBS="$2"; shift ;;
        *) echo "usage: $0 [--mac | --simulator | --device | --all] [--jobs N]" >&2; exit 2 ;;
    esac
    shift
done
[ ${#SDKS[@]} -gt 0 ] || SDKS=("maccatalyst")

URL=$(python3 -c 'import json,sys; print(json.load(open(sys.argv[1]))["url"])' "$LOCK")
SHA=$(python3 -c 'import json,sys; print(json.load(open(sys.argv[1]))["sha256"])' "$LOCK")
VER=$(python3 -c 'import json,sys; print(json.load(open(sys.argv[1]))["version"])' "$LOCK")
CODEC_MAJ=$(python3 -c 'import json,sys; print(json.load(open(sys.argv[1]))["libavcodec_major"])' "$LOCK")
UTIL_MAJ=$(python3 -c 'import json,sys; print(json.load(open(sys.argv[1]))["libavutil_major"])' "$LOCK")

mkdir -p "$FF_WORK/src" "$FF_WORK/out"
ARCHIVE="$FF_WORK/ffmpeg-${VER}.tar.xz"

check_sha() {
    local got
    got=$(shasum -a 256 "$1" | awk '{print $1}')
    [ "$got" = "$SHA" ]
}

if [ ! -f "$ARCHIVE" ] || ! check_sha "$ARCHIVE"; then
    echo "==> fetching pinned FFmpeg ${VER} (${URL})"
    curl -fsSL --retry 2 -o "${ARCHIVE}.tmp" "$URL"
    check_sha "${ARCHIVE}.tmp" || { rm -f "${ARCHIVE}.tmp"; echo "FFmpeg SHA-256 mismatch!" >&2; exit 1; }
    mv -f "${ARCHIVE}.tmp" "$ARCHIVE"
fi

SRC_DIR="$FF_WORK/src/ffmpeg-${VER}"
if [ ! -x "$SRC_DIR/configure" ]; then
    rm -rf "$SRC_DIR"
    mkdir -p "$SRC_DIR"
    tar -xJf "$ARCHIVE" -C "$SRC_DIR" --strip-components=1
fi

write_framework_plist() {
    local fw_dir="$1" name="$2" bundle_id="$3" platform="$4"
    cat > "$fw_dir/Info.plist" <<EOF
<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0">
<dict>
    <key>CFBundleDevelopmentRegion</key><string>en</string>
    <key>CFBundleExecutable</key><string>${name}</string>
    <key>CFBundleIdentifier</key><string>${bundle_id}</string>
    <key>CFBundleInfoDictionaryVersion</key><string>6.0</string>
    <key>CFBundleName</key><string>${name}</string>
    <key>CFBundlePackageType</key><string>FMWK</string>
    <key>CFBundleShortVersionString</key><string>${VER}</string>
    <key>CFBundleVersion</key><string>${VER}</string>
    <key>CFBundleSupportedPlatforms</key><array><string>${platform}</string></array>
    <key>MinimumOSVersion</key><string>17.4</string>
</dict>
</plist>
EOF
}

build_one() {
    local sdk="$1"
    local out_dir="$FF_WORK/out/$sdk"
    local stamp="$out_dir/build.json"
    if [ -f "$stamp" ] && grep -q "\"sha256\": \"${SHA}\"" "$stamp"; then
        if [ "$sdk" = "maccatalyst" ] && [ -f "$out_dir/libavcodec.${CODEC_MAJ}.dylib" ] && [ -f "$out_dir/libavutil.${UTIL_MAJ}.dylib" ]; then
            echo "==> reusing cached LGPL FFmpeg for ${sdk}"
            return 0
        fi
        if [ "$sdk" != "maccatalyst" ] && [ -f "$out_dir/libavcodec.framework/libavcodec" ] && [ -f "$out_dir/libavutil.framework/libavutil" ]; then
            echo "==> reusing cached LGPL FFmpeg frameworks for ${sdk}"
            return 0
        fi
    fi

    local sdk_path target platform extra_c extra_ld
    case "$sdk" in
        maccatalyst)
            sdk_path=$(xcrun --sdk macosx --show-sdk-path)
            target="arm64-apple-ios17.4-macabi"
            platform="MacOSX"
            extra_c="-target ${target} -isysroot ${sdk_path} -isystem ${sdk_path}/System/iOSSupport/usr/include -O3"
            extra_ld="-target ${target} -isysroot ${sdk_path} -L${sdk_path}/System/iOSSupport/usr/lib"
            ;;
        iphonesimulator)
            sdk_path=$(xcrun --sdk iphonesimulator --show-sdk-path)
            target="arm64-apple-ios17.4-simulator"
            platform="iPhoneSimulator"
            extra_c="-target ${target} -isysroot ${sdk_path} -O3"
            extra_ld="-target ${target} -isysroot ${sdk_path}"
            ;;
        iphoneos)
            sdk_path=$(xcrun --sdk iphoneos --show-sdk-path)
            target="arm64-apple-ios17.4"
            platform="iPhoneOS"
            extra_c="-target ${target} -isysroot ${sdk_path} -O3"
            extra_ld="-target ${target} -isysroot ${sdk_path}"
            ;;
    esac

    local bdir="$FF_WORK/build-$sdk"
    local idir="$FF_WORK/install-$sdk"
    rm -rf "$bdir" "$idir" "$out_dir"
    mkdir -p "$bdir" "$idir" "$out_dir"

    local cc
    cc=$(xcrun --find clang)

    echo "==> configuring minimal LGPL FFmpeg ${VER} for ${sdk} (${target})"
    (
        cd "$bdir"
        "$SRC_DIR/configure" \
            --prefix=/film-decoder \
            --arch=arm64 \
            --target-os=darwin \
            --enable-cross-compile \
            --cc="$cc" \
            --as="$cc" \
            --ar="$(xcrun --find ar)" \
            --ranlib="$(xcrun --find ranlib)" \
            --strip="$(xcrun --find strip)" \
            --extra-cflags="$extra_c" \
            --extra-ldflags="$extra_ld" \
            --pkg-config=false \
            --disable-everything \
            --disable-autodetect \
            --disable-programs \
            --disable-doc \
            --disable-network \
            --disable-avdevice \
            --disable-avformat \
            --disable-avfilter \
            --disable-swscale \
            --disable-swresample \
            --disable-debug \
            --disable-static \
            --enable-shared \
            --enable-pic \
            --enable-pthreads \
            --enable-neon \
            --enable-decoder=bink \
            --enable-decoder=binkaudio_dct \
            --enable-decoder=binkaudio_rdft \
            --enable-decoder=wmav2 \
            > configure.out 2>&1 || { tail -n 30 configure.out >&2; exit 1; }
    )

    local licence
    licence=$(sed -n 's/^License: //p' "$bdir/configure.out")
    if [ "$licence" != "LGPL version 2.1 or later" ]; then
        echo "ERROR: FFmpeg configure reported unexpected license: '${licence}'" >&2
        exit 1
    fi

    echo "==> building minimal LGPL FFmpeg ${VER} for ${sdk} (jobs=${JOBS}, license=${licence})"
    make -C "$bdir" -j"$JOBS" > "$bdir/make.out" 2>&1 || { tail -n 30 "$bdir/make.out" >&2; exit 1; }
    make -C "$bdir" install DESTDIR="$idir" > "$bdir/install.out" 2>&1 || { tail -n 30 "$bdir/install.out" >&2; exit 1; }

    local lib_in="$idir/film-decoder/lib"
    local util_in="$lib_in/libavutil.${UTIL_MAJ}.dylib"
    local codec_in="$lib_in/libavcodec.${CODEC_MAJ}.dylib"
    [ -f "$util_in" ] && [ -f "$codec_in" ] || { ls -la "$lib_in" >&2; exit 1; }

    # Verify zero non-Apple external dependencies (only libSystem + libavutil)
    if [ "$sdk" = "maccatalyst" ]; then
        cp -L "$util_in" "$out_dir/libavutil.${UTIL_MAJ}.dylib"
        cp -L "$codec_in" "$out_dir/libavcodec.${CODEC_MAJ}.dylib"
        chmod 755 "$out_dir/libavutil.${UTIL_MAJ}.dylib" "$out_dir/libavcodec.${CODEC_MAJ}.dylib"
        install_name_tool -id "@rpath/libavutil.${UTIL_MAJ}.dylib" "$out_dir/libavutil.${UTIL_MAJ}.dylib"
        install_name_tool -id "@rpath/libavcodec.${CODEC_MAJ}.dylib" "$out_dir/libavcodec.${CODEC_MAJ}.dylib"
        local old_util
        old_util=$(otool -L "$out_dir/libavcodec.${CODEC_MAJ}.dylib" | awk '/libavutil/{print $1; exit}')
        if [ -n "$old_util" ]; then
            install_name_tool -change "$old_util" "@rpath/libavutil.${UTIL_MAJ}.dylib" "$out_dir/libavcodec.${CODEC_MAJ}.dylib"
        fi
        # Ensure libavutil/libavcodec never reference any /opt/homebrew or /film-decoder paths
        if otool -L "$out_dir/libavcodec.${CODEC_MAJ}.dylib" "$out_dir/libavutil.${UTIL_MAJ}.dylib" | grep -qE '/opt/homebrew|/usr/local|/film-decoder'; then
            echo "ERROR: unexpected dylib dependency in Catalyst FFmpeg!" >&2
            otool -L "$out_dir/libavcodec.${CODEC_MAJ}.dylib" "$out_dir/libavutil.${UTIL_MAJ}.dylib" >&2
            exit 1
        fi
    else
        # iOS / iOS Simulator: wrap as Apple dynamic frameworks (required for iOS bundle signing & dlopen @rpath)
        mkdir -p "$out_dir/libavutil.framework" "$out_dir/libavcodec.framework"
        cp -L "$util_in" "$out_dir/libavutil.framework/libavutil"
        cp -L "$codec_in" "$out_dir/libavcodec.framework/libavcodec"
        chmod 755 "$out_dir/libavutil.framework/libavutil" "$out_dir/libavcodec.framework/libavcodec"
        install_name_tool -id "@rpath/libavutil.framework/libavutil" "$out_dir/libavutil.framework/libavutil"
        install_name_tool -id "@rpath/libavcodec.framework/libavcodec" "$out_dir/libavcodec.framework/libavcodec"
        local old_util
        old_util=$(otool -L "$out_dir/libavcodec.framework/libavcodec" | awk '/libavutil/{print $1; exit}')
        if [ -n "$old_util" ]; then
            install_name_tool -change "$old_util" "@rpath/libavutil.framework/libavutil" "$out_dir/libavcodec.framework/libavcodec"
        fi
        write_framework_plist "$out_dir/libavutil.framework" "libavutil" "dev.halopad.libavutil" "$platform"
        write_framework_plist "$out_dir/libavcodec.framework" "libavcodec" "dev.halopad.libavcodec" "$platform"
        if otool -L "$out_dir/libavcodec.framework/libavcodec" "$out_dir/libavutil.framework/libavutil" | grep -qE '/opt/homebrew|/usr/local|/film-decoder'; then
            echo "ERROR: unexpected dylib dependency in ${sdk} FFmpeg!" >&2
            otool -L "$out_dir/libavcodec.framework/libavcodec" "$out_dir/libavutil.framework/libavutil" >&2
            exit 1
        fi
    fi

    cp "$SRC_DIR/COPYING.LGPLv2.1" "$out_dir/FFmpeg-LGPL-2.1.txt"
    cat > "$stamp" <<EOF
{
  "name": "ffmpeg",
  "version": "${VER}",
  "sha256": "${SHA}",
  "license": "LGPL-2.1-or-later",
  "sdk": "${sdk}",
  "target": "${target}",
  "libavcodec_major": ${CODEC_MAJ},
  "libavutil_major": ${UTIL_MAJ},
  "decoders": ["bink", "binkaudio_dct", "binkaudio_rdft", "wmav2"]
}
EOF
    rm -rf "$bdir" "$idir"
    echo "==> built minimal LGPL FFmpeg for ${sdk}:"
    ls -lh "$out_dir"
}

for sdk in "${SDKS[@]}"; do
    build_one "$sdk"
done
