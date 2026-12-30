#!/usr/bin/env python3
"""G3/G8: build HaloPad for iPadOS (the app shell in port/ios around the native core) and, with
--launch, install and run it on a Simulator.

The app is the same link as scripts/run-core.py (translated Halo and DLLs, the runtime, the Apple
hosts) with port/ios/HaloPadApp.m as its program, packaged as HaloPad.app (ad-hoc signed for the
Simulator). Development builds read their data from the Mac through HALOPAD_* variables passed
by simctl; the app's state (virtual disk, registry, the player's license choice) lives in
generated/halopad-disk-ios/. With --launch the script waits, takes a screenshot of the device
and records stdout/stderr as evidence; it never taps anything in the app.

Usage: .venv/bin/python scripts/build-ios-app.py [--work RUN_DIR] [--device UDID] [--launch] [--wait S]
       .venv/bin/python scripts/build-ios-app.py --iphoneos [--identity NAME --profile FILE.mobileprovision]

--iphoneos builds for a physical iPhone/iPad (iOS 17 for PC-only, 17.4 with Xbox). PC-only builds also write
HaloPad.ipa; personal builds with the Xbox engine stop at the signed HaloPad.app. Halo's
32-bit guest memory is one 4 GiB reservation (port/runtime/halopad_guest.c), so the build asks for
Apple's extended-virtual-addressing and increased-memory-limit entitlements; the provisioning
profile must allow them. Without --identity the app is ad-hoc signed and cannot be installed on a
device; see docs/INSTALL-IPHONE.md.
"""
import argparse
import datetime
import hashlib
import importlib.util
import json
import os
import pathlib
import plistlib
import re
import shutil
import subprocess
import sys
import time
from halopad_package import create_identity
from device_profile import check as check_device_profile
from app_version import validate as validate_app_version

ROOT = pathlib.Path(__file__).resolve().parents[1]
spec = importlib.util.spec_from_file_location('run_core', ROOT / 'scripts' / 'run-core.py')
run_core = importlib.util.module_from_spec(spec)
spec.loader.exec_module(run_core)
spec = importlib.util.spec_from_file_location('xbox_runtime_manifest', ROOT / 'scripts/xbox/runtime_manifest.py')
xbox_runtime_manifest = importlib.util.module_from_spec(spec)
spec.loader.exec_module(xbox_runtime_manifest)
spec = importlib.util.spec_from_file_location('xbox_notices', ROOT / 'scripts/xbox/notices.py')
xbox_notices = importlib.util.module_from_spec(spec)
spec.loader.exec_module(xbox_notices)

TARGET = 'arm64-apple-ios17.0-simulator'
DEVICE_TARGET = 'arm64-apple-ios17.0'
MAC_TARGET = 'arm64-apple-ios17.0-macabi'           # the same UIKit app on Apple silicon Macs (Mac Catalyst)
ENTITLEMENTS = {
    # one 4 GiB PROT_NONE reservation for Halo's 32-bit address space
    'com.apple.developer.kernel.extended-virtual-addressing': True,
    # Halo's maps and tag memory; the default memory limit is tight on older phones
    'com.apple.developer.kernel.increased-memory-limit': True,
}
# a Mac app needs no Apple account: ad-hoc signed and sandboxed, so its files stay in its own container
MAC_ENTITLEMENTS = {
    'com.apple.security.app-sandbox': True,
    'com.apple.security.network.client': True,
    'com.apple.security.network.server': True,
    'com.apple.security.files.user-selected.read-write': True,
}
BUNDLE_ID = 'dev.halopad.HaloPad'
STATE = ROOT / 'generated' / 'halopad-disk-ios'
# the Xbox engine, when it was built on this Mac (scripts/xbox/build-ios.sh; docs/XBOX-ENGINE.md)
XBOX_OUT = ROOT / 'ref' / 'xbox-build' / 'out'

def shown(path):
    """A path for messages: relative inside this checkout, absolute for outputs elsewhere."""
    try:
        return path.relative_to(ROOT)
    except ValueError:
        return path


def xbox_release_tag(revision):
    """Upstream's release tag (build-85) for the picker and About; None when untagged or unavailable.
    Upstream deletes old release tags, so the pin records the name it had (config/xbox-engine.lock.json)."""
    requested = os.environ.get('HALOPAD_XBOX_RELEASE', '')
    if os.environ.get('XBOX_REV') == revision and re.fullmatch(r'build-[0-9]+', requested):
        return requested  # retain the resolved release even if upstream deletes its tag during the build
    lock = json.loads((ROOT / 'config' / 'xbox-engine.lock.json').read_text())
    if lock.get('revision') == revision and str(lock.get('release', '')).startswith('build-'):
        return lock['release']
    try:
        tags = subprocess.run(['git', '-C', str(ROOT / 'ref/xbox-build/vol/engine'), 'tag', '--points-at', revision],
                              capture_output=True, text=True, timeout=10).stdout.split()
    except (OSError, subprocess.SubprocessError):
        return None
    return next((tag for tag in tags if tag.startswith('build-')), None)


def xbox_build_folder(target):
    renderer = os.environ.get('HALOPAD_XBOX_RENDERER', 'apple-gles')
    if renderer not in ('apple-gles', 'angle-metal'):
        raise ValueError('Unknown HALOPAD_XBOX_RENDERER')
    sdk = 'maccatalyst' if 'macabi' in target else 'iphonesimulator' if 'simulator' in target else 'iphoneos'
    if xbox_runtime_manifest.guest_adaptation.identity()['name'] in xbox_runtime_manifest.guest_adaptation.COUNTED_ADAPTATIONS:
        if renderer != 'angle-metal':
            raise ValueError('Counted visibility requires the ANGLE renderer')
        return XBOX_OUT / (sdk + '-angle-counted')
    return XBOX_OUT / (sdk + '-angle' if renderer == 'angle-metal' else sdk)


def xbox_parts(target):
    """Link inputs for the launch picker and the Xbox engine, or [] without a local engine build."""
    if os.environ.get('HALOPAD_XBOX') == 'off':       # the Windows edition alone (scripts/builder/build.sh)
        return []
    adaptation = xbox_runtime_manifest.guest_adaptation.identity()
    lib = xbox_build_folder(target) / 'libhalopad-xbox.a'
    if not lib.exists():
        if os.environ.get('HALOPAD_XBOX') == 'on':
            raise ValueError('Xbox edition was requested but its library is missing; refusing a PC-only app')
        if adaptation['name'] != 'none':
            raise ValueError('Adapted Xbox library is missing; build it before packaging')
        if os.environ.get('HALOPAD_XBOX_RENDERER') == 'angle-metal':
            raise ValueError('ANGLE candidate library is missing; build it before packaging')
        return []
    if not (lib.parent / 'build.json').exists():
        raise ValueError('Xbox library has no build manifest; run scripts/xbox/build-ios.sh')
    manifest = json.loads((lib.parent / 'build.json').read_text())
    sdk = 'maccatalyst' if 'macabi' in target else 'iphonesimulator' if 'simulator' in target else 'iphoneos'
    if manifest.get('sdk') != sdk:
        raise ValueError('Xbox library SDK differs or is unrecorded; rebuild for the intended platform')
    renderer = os.environ.get('HALOPAD_XBOX_RENDERER', 'apple-gles')
    if manifest.get('renderer', 'apple-gles') != renderer:
        raise ValueError('Xbox library renderer differs from the requested renderer')
    if renderer == 'angle-metal' and manifest.get('angle_source') != json.loads((ROOT / 'config/xbox-angle.lock.json').read_text()):
        raise ValueError('ANGLE library source differs from the renderer pin')
    if renderer == 'angle-metal' and manifest.get('angle_feature_overrides') != (['hasTextureSwizzle'] if sdk == 'iphonesimulator' else []):
        raise ValueError('ANGLE feature overrides differ from the intended platform')
    revision = json.loads((ROOT / 'config' / 'xbox-engine.lock.json').read_text())['revision']
    expected = os.environ.get('XBOX_REV', revision)
    if manifest['revision'] != expected:
        raise ValueError('Xbox library revision differs from the pin; run scripts/xbox/build-ios.sh')
    if manifest.get('guest_adaptation') != adaptation:
        raise ValueError('Xbox guest adaptation differs or is unrecorded; rebuild with the intended adaptation')
    if adaptation['name'] in xbox_runtime_manifest.guest_adaptation.COUNTED_ADAPTATIONS:
        counted = 'angle-counted-' + {'iphoneos': 'iphoneos', 'maccatalyst': 'maccatalyst'}.get(sdk, 'simulator')
        expected_visibility = json.loads((XBOX_OUT / counted / 'counted-visibility-v1/identity.json').read_text())
        if expected_visibility.get('name') != 'counted-visibility-v1' or manifest.get('visibility_backend') != expected_visibility:
            raise ValueError('Xbox counted guest/backend identity mismatch')
    elif manifest.get('visibility_backend'):
        raise ValueError('Counted backend requires its explicit guest adaptation')
    for path, key in ((XBOX_OUT / 'halo_guest.elf', 'guest_sha256'), (lib, 'library_sha256')):
        if hashlib.sha256(path.read_bytes()).hexdigest() != manifest[key]:
            raise ValueError(f'Stale Xbox build: {path.name}; rebuild the Xbox library')
    if manifest.get('runtime_sources') != xbox_runtime_manifest.sources():
        raise ValueError('Xbox library local sources changed or are unrecorded; run scripts/xbox/build-ios.sh')
    graphics = ['-lc++', '-lz', '-framework', 'Metal', '-framework', 'IOSurface'] if renderer == 'angle-metal' else ['-framework', 'OpenGLES']
    if 'macabi' in target:
        graphics += ['-framework', 'IOKit']
    # Security verifies the signed network policy (port/ios/HaloPadXboxNetworkPolicy.h).
    # Include the Halo 2 shell and disc importer alongside the edition picker.
    halo2_weak = [
        '-Wl,-U,_h2_ios_make_view', '-Wl,-U,_h2_ios_view_resized', '-Wl,-U,_h2_ios_start',
        '-Wl,-U,_h2_ios_frames_presented', '-Wl,-U,_h2_ios_controller_connected',
        '-Wl,-U,_h2_ios_set_touch_state', '-Wl,-U,_h2_ios_clear_touch_state',
        '-Wl,-U,_h2_ios_add_look', '-Wl,-U,_h2_ios_key_event', '-Wl,-U,_h2_ios_mouse_button',
        '-Wl,-U,_h2_ios_mouse_wheel', '-Wl,-U,_h2_ios_set_backgrounded',
        '-Wl,-U,_h2_ios_set_widescreen', '-Wl,-U,_h2_ios_set_fill_screen', '-Wl,-U,_h2_log_sink',
    ]
    halo2_shell = [ROOT / 'port' / 'ios' / 'HaloPadHalo2.m', ROOT / 'port' / 'halo2' / 'h2_xiso.c',
                   '-I', str(ROOT / 'port' / 'halo2'), *halo2_weak]
    halo2_lib = ROOT / 'ref' / 'halo2-build' / 'out' / sdk / 'libhalopad-halo2.a'
    if halo2_lib.is_file():
        rpath = '@executable_path/../Frameworks' if 'macabi' in target else '@executable_path/Frameworks'
        halo2_shell += ['-Wl,-force_load', halo2_lib, '-Wl,-rpath,' + rpath, '-framework', 'Metal', '-framework', 'QuartzCore',
                        '-framework', 'AudioToolbox', '-framework', 'CoreFoundation', '-weak_framework', 'CoreHaptics',
                        '-Wl,-U,_port_host_fopen', '-Wl,-U,_port_startup_values_missing',
                        '-Wl,-U,_sound_game_update_waiting']
    return [ROOT / 'port' / 'ios' / 'HaloPadXbox.m', *halo2_shell, lib, '-I', str(ROOT / 'port' / 'xbox'),
            '-I', '/opt/homebrew/include', *graphics, '-framework', 'Security', '-DGLES_SILENCE_DEPRECATION']


def compile_icon(app, out, target, minimum):
    partial = out / 'icon-info.plist'
    if 'macabi' in target:
        platform = ['--platform', 'macosx', '--minimum-deployment-target', minimum, '--target-device', 'mac',
                    '--ui-framework-family', 'uikit']
    else:
        platform = ['--platform', 'iphonesimulator' if 'simulator' in target else 'iphoneos',
                    '--minimum-deployment-target', minimum, '--target-device', 'iphone', '--target-device', 'ipad']
    result = subprocess.run([
        'xcrun', 'actool', '--compile', str(app), *platform,
        '--app-icon', 'AppIcon', '--output-partial-info-plist', str(partial),
        str(ROOT / 'assets' / 'Assets.xcassets'),
    ], capture_output=True)
    if result.returncode == 0:
        return plistlib.loads(partial.read_bytes())
    # actool can abort (SIGABRT) on a Mac whose Xcode first-launch setup or simulator services
    # are not ready, after the whole game has compiled (issue padmint#220). The icon is not worth
    # losing that build for: say why, then give the app plain icon files instead.
    detail = (result.stderr or result.stdout or b'').decode('utf-8', 'replace').strip()
    print(f'warning: actool could not compile the app icon (exit {result.returncode}); '
          'HaloPad uses a plain icon instead. Running "xcodebuild -runFirstLaunch" usually fixes actool.'
          + (f'\n{detail[-1200:]}' if detail else ''), file=sys.stderr)
    return plain_icon(app, target)


# The plain icons: (file name, pixel size). iPhone and iPad read CFBundleIconFiles; a Mac reads an .icns.
PLAIN_IOS_ICONS = (('AppIcon60x60@2x.png', 120), ('AppIcon60x60@3x.png', 180),
                   ('AppIcon76x76@2x~ipad.png', 152), ('AppIcon83.5x83.5@2x~ipad.png', 167))
PLAIN_MAC_ICONS = tuple((f'icon_{size}x{size}{suffix}.png', size * scale)
                        for size in (16, 32, 128, 256, 512) for suffix, scale in (('', 1), ('@2x', 2)))


def plain_icon(app, target):
    """Icon files made with macOS's own sips and iconutil, which need no asset catalog compiler."""
    source = ROOT / 'assets' / 'Assets.xcassets' / 'AppIcon.appiconset' / 'AppIcon.png'

    def scaled(size, path):
        subprocess.run(['sips', '-z', str(size), str(size), str(source), '--out', str(path)],
                       check=True, capture_output=True)

    if 'macabi' in target:
        iconset = app / 'AppIcon.iconset'
        iconset.mkdir(exist_ok=True)
        for name, size in PLAIN_MAC_ICONS:
            scaled(size, iconset / name)
        subprocess.run(['iconutil', '-c', 'icns', str(iconset), '-o', str(app / 'AppIcon.icns')],
                       check=True, capture_output=True)
        shutil.rmtree(iconset)
        return {'CFBundleIconFile': 'AppIcon'}
    for name, size in PLAIN_IOS_ICONS:
        scaled(size, app / name)
    return {'CFBundleIcons': {'CFBundlePrimaryIcon': {'CFBundleIconFiles': ['AppIcon60x60']}},
            'CFBundleIcons~ipad': {'CFBundlePrimaryIcon': {
                'CFBundleIconFiles': ['AppIcon60x60', 'AppIcon76x76', 'AppIcon83.5x83.5']}}}


PRODUCT_ID_PATH = 'HKLM\\Software\\Microsoft\\Microsoft Games\\Halo CE'
PRODUCT_ID_NAMES = {'504944', '4469676974616c50726f647563744944'}     # PID, DigitalProductID


def checked_product_id(path):
    """The two values scripts/product-id.sh writes, and nothing else."""
    lines = [l for l in path.read_text().splitlines() if l and not l.startswith('#')]
    names = set()
    for line in lines:
        fields = line.split(' ')
        if (len(fields) < 5 or fields[0] != 'value' or ' '.join(fields[1:-3]) != PRODUCT_ID_PATH
                or fields[-2] not in PRODUCT_ID_NAMES or fields[-3] not in ('1', '3')):
            raise ValueError(f'{path} is not a product ID from scripts/product-id.sh')
        names.add(fields[-2])
    if names != PRODUCT_ID_NAMES:
        raise ValueError(f'{path} needs both PID and DigitalProductID')
    return '\n'.join(lines) + '\n'


def sign_built_app(app, identity=None, entitlements=None):
    # Finder/resource-fork metadata can reach the bundle through copied inputs or
    # a synced build folder. Clean only our generated app, never the source files.
    # https://developer.apple.com/library/archive/qa/qa1940/_index.html
    # Copied installer DLLs may retain read-only modes, which prevents xattr cleanup.
    for resource in app.rglob('*'):
        if resource.is_file() and not resource.is_symlink():
            resource.chmod(resource.stat().st_mode | 0o200)
    subprocess.run(['xattr', '-cr', str(app)], check=True)
    command = ['codesign', '--force', '--sign', identity or '-']
    if entitlements:
        command += ['--entitlements', str(entitlements)]
    # Keep diagnostics visible so a failed personal build includes the real error.
    subprocess.run([*command, '--timestamp=none', str(app)], check=True)
    subprocess.run(['codesign', '--verify', '--deep', '--strict', str(app)], check=True)


def package(exe, out, work, target=TARGET, identity=None, provisioning=None, product_id=None, *, pc=True, app_version='0.3', app_build='1'):
    validate_app_version(app_version, app_build)
    xbox_link = xbox_parts(target)
    xbox = bool(xbox_link)
    halo2_linked = any(str(p).endswith('libhalopad-halo2.a') for p in xbox_link)
    if not pc and (not xbox or product_id):
        raise ValueError('Xbox-only packaging requires the Xbox engine and no PC product ID')
    app = out / 'HaloPad.app'
    if app.exists():
        shutil.rmtree(app)
    app.mkdir(parents=True)
    mac = 'macabi' in target
    # Xbox's futex bridge uses os_sync_* APIs introduced in iOS 17.4/macOS 14.4.
    minimum = ('14.4' if xbox else '14.0') if mac else ('17.4' if xbox else '17.0')
    res = app / 'Contents' / 'Resources' if mac else app         # a Mac bundle: Contents/MacOS, Contents/Resources
    res.mkdir(parents=True, exist_ok=True)
    if mac:
        (app / 'Contents' / 'MacOS').mkdir()
    shutil.copy2(exe, app / 'Contents' / 'MacOS' / 'HaloPad' if mac else app / 'HaloPad')
    info = {
        'CFBundleIdentifier': BUNDLE_ID, 'CFBundleExecutable': 'HaloPad', 'CFBundleName': 'HaloPad',
        'CFBundleDisplayName': 'HaloPad', 'CFBundlePackageType': 'APPL', 'CFBundleVersion': app_build,
        'CFBundleShortVersionString': app_version, 'CFBundleSupportedPlatforms': ['iPhoneSimulator' if 'simulator' in target else 'iPhoneOS'],
        'DTPlatformName': 'macosx' if mac else ('iphonesimulator' if 'simulator' in target else 'iphoneos'),
        'MinimumOSVersion': minimum, 'UIDeviceFamily': [1, 2], 'UIRequiresFullScreen': True, 'UIRequiresFullScreenIgnoredStartingWithVersion': '26', 'UILaunchScreen': {},
        'UIStatusBarHidden': True,
        'UISupportedInterfaceOrientations': ['UIInterfaceOrientationLandscapeLeft', 'UIInterfaceOrientationLandscapeRight'],
        'UISupportedInterfaceOrientations~ipad': ['UIInterfaceOrientationPortrait', 'UIInterfaceOrientationPortraitUpsideDown',
                                             'UIInterfaceOrientationLandscapeLeft', 'UIInterfaceOrientationLandscapeRight'],
        'UIApplicationSceneManifest': {'UIApplicationSupportsMultipleScenes': False},
        # the player's Halo folder is copied into Documents (Files app, Finder) or picked from a folder
        'UIFileSharingEnabled': True, 'LSSupportsOpeningDocumentsInPlace': True,
        # Halo Xbox's system link finds and joins games on the local network
        'NSLocalNetworkUsageDescription': 'HaloPad finds and joins Halo games on your local network.',
    }
    if 'simulator' not in target:
        info['UIRequiredDeviceCapabilities'] = ['arm64', 'metal']
    if mac:
        del info['MinimumOSVersion'], info['UIRequiredDeviceCapabilities']
        info.update({'CFBundleSupportedPlatforms': ['MacOSX'], 'LSMinimumSystemVersion': minimum, 'UIDeviceFamily': [2],
                     'LSApplicationCategoryType': 'public.app-category.action-games'})
    if xbox:
        info['NSBonjourServices'] = ['_halopad._udp']
        shutil.copy2(ROOT / "port/ios/assets/ChooserBackground.png", res / "ChooserBackground.png")
    info.update(compile_icon(res, out, target, minimum))
    with open((app / 'Contents' if mac else app) / 'Info.plist', 'wb') as f:
        plistlib.dump(info, f)
    # the app's own data: the translated image and modules, the reference machine's files, the
    # registry seed and the input profile (the game files are the player's, imported on the device)
    data = res / 'data'
    data.mkdir(parents=True)
    if pc:
        (data / 'modules').mkdir()
        shutil.copy2(run_core.IMAGE, data / 'image.bin')
    guest = XBOX_OUT / 'halo_guest.elf'
    if xbox and guest.exists():
        (data / 'xbox').mkdir()
        shutil.copy2(guest, data / 'xbox' / 'halo_guest.elf')      # upstream's image: this Mac's personal build only
        brokers = XBOX_OUT / 'brokers.txt'                          # online play's brokers (scripts/xbox/build-ios.sh)
        if not brokers.is_file():
            raise ValueError('Xbox brokers.txt missing (online play would find no games); run scripts/xbox/build-ios.sh')
        shutil.copy2(brokers, data / 'xbox' / 'brokers.txt')
        build = json.loads((xbox_build_folder(target) / 'build.json').read_text())
        pin = json.loads((ROOT / 'config/xbox-engine.lock.json').read_text())['revision']
        build['candidate'] = (build['revision'] != pin or build.get('renderer') == 'angle-metal'
                              or build['guest_adaptation']['name'] != 'none')
        build['release'] = xbox_release_tag(build['revision'])
        angle = None
        angle_revision = None
        if build.get('renderer') == 'angle-metal':
            angle = pathlib.Path(os.environ.get('XBOX_ANGLE_SOURCE', ROOT / 'generated/xbox-angle/WebKit/Source/ThirdParty/ANGLE'))
            angle_revision = json.loads((ROOT / 'config/xbox-angle.lock.json').read_text())['revision']
        xbox_notices.write(ROOT / 'ref/xbox-build/vol/engine',
            ROOT / 'ref/xbox-build/ndk/toolchains/llvm/prebuilt/linux-x86_64/sysroot/usr/include',
            res / 'Notices', build['revision'], angle=angle, angle_revision=angle_revision,
            chromium_license=ROOT / 'assets/notices/Chromium-LICENSE.txt')
        build['notices_schema'] = 1
        (data / 'xbox' / 'build.json').write_text(json.dumps(build, indent=2) + '\n')
    sdk_name = 'maccatalyst' if mac else 'iphonesimulator' if 'simulator' in target else 'iphoneos'
    h2_out = ROOT / 'ref' / 'halo2-build' / 'out'
    h2_lib = h2_out / sdk_name / 'libhalopad-halo2.a'
    h2_guest = h2_out / 'halo2_guest.elf'
    h2_manifest = h2_out / sdk_name / 'build.json'
    if halo2_linked and h2_lib.is_file() and h2_guest.is_file() and h2_manifest.is_file():
        (data / 'halo2').mkdir(exist_ok=True)
        shutil.copy2(h2_guest, data / 'halo2' / 'halo2_guest.elf')
        shutil.copy2(h2_manifest, data / 'halo2' / 'build.json')
        mvk_xc = ROOT / 'generated' / 'halo2-moltenvk' / 'MoltenVK' / 'MoltenVK' / 'dynamic' / 'MoltenVK.xcframework'
        fw = (app / 'Contents' / 'Frameworks') if mac else (app / 'Frameworks')
        if mac:
            mvk_candidates = [
                ROOT / 'generated' / 'halo2-moltenvk' / 'MoltenVK' / 'MoltenVK' / 'dynamic' / 'dylib' / 'macOS' / 'libMoltenVK.dylib',
                mvk_xc / 'macos-arm64_x86_64' / 'MoltenVK.framework' / 'MoltenVK',
                pathlib.Path('/opt/homebrew/lib/libMoltenVK.dylib'),
            ]
            mvk = next((p for p in mvk_candidates if p.is_file()), None)
            if mvk:
                fw.mkdir(parents=True, exist_ok=True)
                dst_mvk = fw / 'libMoltenVK.dylib'
                lipo = subprocess.run(['lipo', '-thin', 'arm64', str(mvk), '-output', str(dst_mvk)], capture_output=True)
                if lipo.returncode != 0:
                    shutil.copy2(mvk, dst_mvk)
                dst_mvk.chmod(0o755)
                subprocess.run(['install_name_tool', '-id', '@rpath/libMoltenVK.dylib', str(dst_mvk)], check=True)
                subprocess.run(['codesign', '--force', '--sign', identity or '-', '--timestamp=none', str(dst_mvk)], check=True)
        else:
            slice_name = 'ios-arm64_x86_64-simulator' if 'simulator' in target else 'ios-arm64'
            mvk_fw = mvk_xc / slice_name / 'MoltenVK.framework'
            if mvk_fw.is_dir():
                fw.mkdir(parents=True, exist_ok=True)
                dst_fw = fw / 'MoltenVK.framework'
                if dst_fw.exists():
                    shutil.rmtree(dst_fw)
                shutil.copytree(mvk_fw, dst_fw)
                subprocess.run(['codesign', '--force', '--sign', identity or '-', '--timestamp=none', str(dst_fw)], check=True)
        # Bundle minimal LGPL-2.1+ FFmpeg (libavcodec + libavutil) for Bink films and WMA music, if built.
        ff_dir = ROOT / 'ref' / 'halo2-build' / 'ffmpeg' / 'out' / sdk_name
        notices_dir = res / 'Notices'
        notices_dir.mkdir(parents=True, exist_ok=True)
        if mac:
            for dylib in sorted(ff_dir.glob('libav*.dylib')) if ff_dir.is_dir() else []:
                fw.mkdir(parents=True, exist_ok=True)
                dst_lib = fw / dylib.name
                shutil.copy2(dylib, dst_lib)
                dst_lib.chmod(0o755)
                subprocess.run(['codesign', '--force', '--sign', identity or '-', '--timestamp=none', str(dst_lib)], check=True)
        else:
            for fw_src in sorted(ff_dir.glob('libav*.framework')) if ff_dir.is_dir() else []:
                fw.mkdir(parents=True, exist_ok=True)
                dst_fw = fw / fw_src.name
                if dst_fw.exists():
                    shutil.rmtree(dst_fw)
                shutil.copytree(fw_src, dst_fw)
                subprocess.run(['codesign', '--force', '--sign', identity or '-', '--timestamp=none', str(dst_fw)], check=True)
        mvk_license = next((p for p in (
            ROOT / 'generated' / 'halo2-moltenvk' / 'MoltenVK' / 'LICENSE',
            pathlib.Path('/opt/homebrew/Cellar/molten-vk/1.4.2/LICENSE'),
        ) if p.is_file()), None)
        h2_license = next((p for p in (
            ROOT / 'ref' / 'halo2-decompiled' / 'LICENSE',
            ROOT / 'ref' / 'halo2-decompiled' / 'COPYING',
        ) if p.is_file()), None)
        for notice_src, notice_name in (
            (ff_dir / 'FFmpeg-LGPL-2.1.txt', 'FFmpeg-LGPL-2.1.txt'),
            (mvk_license, 'MoltenVK-LICENSE.txt'),
            (h2_license, 'halo2-decompiled-GPL-3.0.txt'),
        ):
            if notice_src and notice_src.is_file():
                shutil.copy2(notice_src, notices_dir / notice_name)
    if pc:
        for m in sorted((run_core.IMAGE.parent / 'modules').iterdir()):
            if (m / 'image.bin').is_file():
                (data / 'modules' / m.name).mkdir()
                shutil.copy2(m / 'image.bin', data / 'modules' / m.name / 'image.bin')
        shutil.copytree(ROOT / 'ref' / 'inputs' / 'reference-machine', data / 'reference')
        (data / 'config' / 'runtime').mkdir(parents=True)
        shutil.copy2(ROOT / 'config' / 'runtime' / 'registry-machine.txt', data / 'config' / 'runtime' / 'registry-machine.txt')
        if product_id:
            # this player's own product ID, added where missing at launch (halopad_registry.c)
            (data / 'config' / 'runtime' / 'product-id.txt').write_text(checked_product_id(product_id))
        shutil.copy2(ROOT / 'config' / 'profiles' / 'custom-en-1.0.10.0621.json', data / 'profile.json')
        profile = json.loads((data / 'profile.json').read_text())
        stock = json.loads((ROOT / profile['original_root'] / 'MANIFEST.json').read_text())
        objects = work / f'slices-va-{target}'
        inputs = {f'{name}.va.o': objects / f'{name}.va.o' for name in ['haloce', *profile['modules']]}
        inputs['dispatch.ll'] = work / 'va' / 'dispatch.ll'
        inputs.update({p.name: p for p in (work / 'va').glob('halopad-*.ll')})
        core = create_identity(profile, target, inputs, data, stock)
        (data / 'core-identity.json').write_text(json.dumps(core, sort_keys=True, indent=2) + '\n')
    if 'simulator' in target:
        sign_built_app(app)
        return app
    if mac:
        ent = out / 'entitlements.plist'
        with open(ent, 'wb') as f:
            plistlib.dump(MAC_ENTITLEMENTS, f)
        sign_built_app(app, identity, ent)
        return app
    entitlements = dict(ENTITLEMENTS)
    if provisioning:
        shutil.copy2(provisioning, app / 'embedded.mobileprovision')
        granted = check_device_profile(provisioning, BUNDLE_ID, identity)
        entitlements.update({k: granted[k] for k in ('application-identifier', 'com.apple.developer.team-identifier', 'get-task-allow') if k in granted})
    ent = out / 'entitlements.plist'
    with open(ent, 'wb') as f:
        plistlib.dump(entitlements, f)
    sign_built_app(app, identity, ent)
    if xbox:
        # the builder (scripts/builder/build.sh) packages its own IPA from this app
        print('personal Xbox build: signed app' + ('' if os.environ.get('HALOPAD_BUILDER') else ' only; no IPA created'))
        return app
    ipa = out / 'HaloPad.ipa'
    payload = out / 'Payload'
    if payload.exists():
        shutil.rmtree(payload)
    payload.mkdir()
    shutil.copytree(app, payload / 'HaloPad.app', symlinks=True)
    if ipa.exists():
        ipa.unlink()
    subprocess.run(['ditto', '-c', '-k', '--sequesterRsrc', '--keepParent', 'Payload', str(ipa)], cwd=out, check=True)
    shutil.rmtree(payload)
    print('ipa', shown(ipa), '(signed with', (identity or 'ad-hoc; sign before installing') + ')')
    return app


def build_xbox_only(work, target):
    parts = xbox_parts(target)
    if not parts:
        raise ValueError('Xbox-only build requires a built Xbox engine')
    sdk = run_core.sdk_path(target)
    catalyst = ['-iframework', f'{sdk}/System/iOSSupport/System/Library/Frameworks',
                '-isystem', f'{sdk}/System/iOSSupport/usr/include', '-L', f'{sdk}/System/iOSSupport/usr/lib'] if 'macabi' in target else []
    exe = work / f'HaloPad-Xbox-{target}'
    sources = [ROOT / 'port/ios' / name for name in ('HaloPadXboxApp.m', 'HaloPadOverlay.m')]
    sources.append(ROOT / 'port/runtime/halopad_log.c')
    command = ['xcrun', 'clang', '-target', target, '-isysroot', sdk, *catalyst,
               '-O2', '-fno-fast-math', '-ffp-contract=off', '-fobjc-arc',
               *map(str, sources), *map(str, parts)]
    for framework in ('CoreGraphics', 'UIKit', 'AVFoundation', 'GameController', 'QuartzCore', 'AudioToolbox', 'UniformTypeIdentifiers'):
        command += ['-framework', framework]
    command += ['-o', str(exe)]
    result = subprocess.run(command, capture_output=True, text=True)
    (work / 'link.log').write_text(result.stdout + result.stderr)
    if result.returncode:
        raise RuntimeError('Xbox-only link failed:\n' + result.stderr[-4000:])
    return exe


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument('--work', type=pathlib.Path)
    ap.add_argument('--app-version', default='0.3', help='app marketing version; use three components for releases')
    ap.add_argument('--app-build', default='1', help='app update build number, 1 through 9999')
    ap.add_argument('--xbox-only', action='store_true', help='build without the PC installer, translation or product ID')
    ap.add_argument('--device', default='E129A00F-D338-4FDC-8AE8-BB243E9BA61B', help='Simulator UDID ("HaloPad iPad Pro 13")')
    ap.add_argument('--launch', action='store_true')
    ap.add_argument('--wait', type=int, default=20, help='seconds to let the app run before the screenshot')
    ap.add_argument('--device-data', action='store_true',
                    help='launch without the Mac data paths: the app uses its bundle and Documents, as on a device (the import screen when no game folder is there)')
    ap.add_argument('--scene', type=pathlib.Path,
                    help='development only: a C file whose halopad_app_entry replaces the core start (evidence scenes in tests/)')
    ap.add_argument('--iphoneos', action='store_true', help='build for a physical iPhone/iPad (Xbox personal builds produce an app only)')
    ap.add_argument('--mac', action='store_true', help='build HaloPad.app for Apple silicon Macs (Mac Catalyst; ad-hoc signed)')
    ap.add_argument('--identity', help='codesign identity for --iphoneos, e.g. "Apple Development: Name (TEAMID)"')
    ap.add_argument('--profile', type=pathlib.Path, help='provisioning profile for --iphoneos')
    ap.add_argument('--product-id', type=pathlib.Path,
                    help="your Halo product ID from scripts/product-id.sh (personal builds only; never share the app)")
    a = ap.parse_args()
    try:
        validate_app_version(a.app_version, a.app_build)
    except ValueError as error:
        ap.error(str(error))
    if a.profile and not a.identity:
        ap.error('--profile requires --identity')
    if a.iphoneos and a.profile:
        check_device_profile(a.profile, BUNDLE_ID, a.identity)
    if a.mac:                                               # every compile step uses the macOS SDK
        os.environ['SDKROOT'] = subprocess.run(['xcrun', '--sdk', 'macosx', '--show-sdk-path'], check=True,
                                               capture_output=True, text=True).stdout.strip()
    target = MAC_TARGET if a.mac else DEVICE_TARGET if a.iphoneos else TARGET
    if a.xbox_only:
        if a.product_id or a.scene or a.launch:
            ap.error('--xbox-only does not accept --product-id, --scene or --launch')
        work = (a.work or ROOT / 'generated' / 'xbox-only').resolve()
        work.mkdir(parents=True, exist_ok=True)
        target = target.replace('ios17.0', 'ios17.4')
        exe = build_xbox_only(work, target)
    else:
        work = (a.work or max(run_core.PROFILE.glob('run-*/va/haloce.va.ll'), key=lambda p: p.stat().st_mtime).parent.parent).resolve()
        # The Apple link consumes generated VA runtime IR, not the llasm source directly.
        # A stale VA run can silently link an old missing-import trap into a new app.
        stale = [src.name for src in (ROOT / 'port' / 'llasm-runtime').glob('*.llasm')
                 if not (work / 'va' / f'{src.stem}.ll').exists()
                 or (work / 'va' / f'{src.stem}.ll').stat().st_mtime < src.stat().st_mtime]
        if stale:
            ap.error(f'VA runtime is stale ({", ".join(sorted(stale))}); rerun scripts/va-model.py --work {work} --llasm <built-llasm> before building')
        extra = [ROOT / 'port' / 'ios' / name for name in ('HaloPadOverlay.m', 'HaloPadImport.m', 'HaloPadPackage.m', 'HaloPadDataIdentity.m')] + ([a.scene.resolve()] if a.scene else [])
        # the launch picker is a weak reference: builds without the Xbox engine leave it undefined
        target = MAC_TARGET if a.mac else DEVICE_TARGET if a.iphoneos else TARGET
        xbox = xbox_parts(target)
        if xbox:
            target = target.replace('ios17.0', 'ios17.4')
        extra += ['-Wl,-U,_HPEngineChooserMake', *xbox]
        exe, _ = run_core.build(work, target, ROOT / 'port' / 'ios' / 'HaloPadApp.m', extra=extra)
    app = package(exe, work / f'ios-app-{target}', work, target, a.identity, a.profile, a.product_id,
                  pc=not a.xbox_only, app_version=a.app_version, app_build=a.app_build)
    print('built', shown(app))
    if a.iphoneos or a.mac:
        return 0
    if not a.launch:
        return 0
    stamp = datetime.datetime.utcnow().strftime('%Y%m%dT%H%M%SZ')
    evid = ROOT / 'docs' / 'artifacts' / datetime.date.today().isoformat() / 'G3' / f'ios-app-{stamp}'
    evid.mkdir(parents=True, exist_ok=True)
    STATE.mkdir(parents=True, exist_ok=True)
    env = {'HALOPAD_IMAGE': run_core.IMAGE, 'HALOPAD_MODULE_IMAGES': run_core.IMAGE.parent / 'modules',
           'HALOPAD_REFERENCE_ROOT': ROOT / 'ref' / 'inputs' / 'reference-machine', 'HALOPAD_GAME_ROOT': run_core.GAME_ROOT,
           'HALOPAD_STATE_ROOT': STATE, 'HALOPAD_REPO_ROOT': ROOT, 'HALOPAD_REGISTRY': STATE / 'registry.txt'}
    # development settings from the Mac's environment: Halo's command line, the network policy,
    # an overlay part to open for the screenshot
    env.update({k: os.environ[k] for k in ('HALOPAD_ARGS', 'HALOPAD_NET', 'HALOPAD_OVERLAY_DEMO', 'HALOPAD_TRACE_NET', 'HALOPAD_TRACE_WINDOWS', 'HALOPAD_NO_OVERLAY', 'HALOPAD_TOUCH_SELFTEST', 'HALOPAD_ANALOG_SELFTEST', 'HALOPAD_ANALOG_CAPTURE', 'HALOPAD_ACTION_SELFTEST', 'HALOPAD_TRACE_INPUT', 'HALOPAD_TRACE_TOUCH', 'HALOPAD_TRACE_WEAPON', 'HALOPAD_TRACE_FRAMES', 'HALOPAD_TRACE_LIFECYCLE', 'HALOPAD_SYNC_SHADERS', 'HALOPAD_CHOOSE', 'HALOPAD_FRAME_THROTTLE') if k in os.environ})
    if a.device_data:
        env = {k: v for k, v in env.items() if k not in ('HALOPAD_IMAGE', 'HALOPAD_MODULE_IMAGES', 'HALOPAD_REFERENCE_ROOT', 'HALOPAD_GAME_ROOT',
                                                          'HALOPAD_STATE_ROOT', 'HALOPAD_REPO_ROOT', 'HALOPAD_REGISTRY')}
    child = {'SIMCTL_CHILD_' + k: str(v) for k, v in env.items()}
    dev = a.device
    subprocess.run(['xcrun', 'simctl', 'boot', dev], capture_output=True)          # already booted is fine
    subprocess.run(['xcrun', 'simctl', 'bootstatus', dev, '-b'], check=True, capture_output=True)
    subprocess.run(['xcrun', 'simctl', 'install', dev, str(app)], check=True)
    launch = subprocess.run(['xcrun', 'simctl', 'launch', '--terminate-running-process', f'--stdout={evid / "stdout.txt"}',
                             f'--stderr={evid / "stderr.txt"}', dev, BUNDLE_ID], env=dict(os.environ, **child),
                            capture_output=True, text=True)
    print(launch.stdout.strip(), launch.stderr.strip())
    time.sleep(a.wait)
    shot = evid / 'screen.png'
    subprocess.run(['xcrun', 'simctl', 'io', dev, 'screenshot', str(shot)], check=True, capture_output=True)
    report = {'target': TARGET, 'work': str(work.relative_to(ROOT)), 'device': dev, 'bundle': BUNDLE_ID,
              'launch': launch.stdout.strip(), 'waited_s': a.wait, 'screenshot': shot.name}
    (evid / 'result.json').write_text(json.dumps(report, indent=1) + '\n')
    print('evidence', evid.relative_to(ROOT))
    err = (evid / 'stderr.txt').read_text(errors='replace') if (evid / 'stderr.txt').exists() else ''
    print(err[-1500:])
    return 0


if __name__ == '__main__':
    sys.exit(main())
