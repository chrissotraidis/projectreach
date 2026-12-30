"""Verify Halo 2 picker card, paths, save backups, About entry, and CE isolation (H4)."""
import pathlib
import subprocess
import sys
import tempfile
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[1]


@unittest.skipUnless(sys.platform == 'darwin', 'Mac Catalyst / UIKit harness requires Darwin')
class Halo2PickerTests(unittest.TestCase):
    def test_halo2_picker_and_save_paths_compile_and_pass_on_macabi(self):
        sdk = subprocess.check_output(['xcrun', '--sdk', 'macosx', '--show-sdk-path'], text=True).strip()
        with tempfile.TemporaryDirectory(prefix='halopad-h2-picker-') as tmp:
            root = pathlib.Path(tmp)
            exe = root / 'halo2-picker-test'
            fixture = root / 'fixture'
            cmd = [
                'xcrun', 'clang', '-target', 'arm64-apple-ios17.4-macabi', '-isysroot', sdk,
                '-iframework', f'{sdk}/System/iOSSupport/System/Library/Frameworks',
                '-isystem', f'{sdk}/System/iOSSupport/usr/include',
                '-L', f'{sdk}/System/iOSSupport/usr/lib',
                '-fobjc-arc', '-Wall', '-Wextra', '-Wno-unused-function',
                '-I', str(ROOT / 'port/xbox'),
                '-I', str(ROOT / 'port/halo2'),
                '-I', '/opt/homebrew/include',
                str(ROOT / 'tests/halo2_launch_paths_test.m'),
                '-framework', 'Foundation', '-framework', 'CoreGraphics', '-framework', 'UIKit',
                '-framework', 'AVFoundation', '-framework', 'UniformTypeIdentifiers', '-framework', 'GameController',
                '-framework', 'Security',
                '-Wl,-U,_h2_ios_make_view', '-Wl,-U,_h2_ios_view_resized', '-Wl,-U,_h2_ios_start',
                '-Wl,-U,_h2_ios_frames_presented', '-Wl,-U,_h2_ios_controller_connected',
                '-Wl,-U,_h2_ios_set_touch_state', '-Wl,-U,_h2_ios_clear_touch_state',
                '-Wl,-U,_h2_ios_add_look', '-Wl,-U,_h2_ios_key_event', '-Wl,-U,_h2_ios_mouse_button',
                '-Wl,-U,_h2_ios_mouse_wheel', '-Wl,-U,_h2_ios_set_backgrounded',
                '-Wl,-U,_h2_ios_set_widescreen', '-Wl,-U,_h2_ios_set_fill_screen', '-Wl,-U,_h2_log_sink',
                '-o', str(exe),
            ]
            subprocess.run(cmd, check=True, capture_output=True, text=True)
            run = subprocess.run([str(exe), str(fixture)], capture_output=True, text=True)
            self.assertEqual(run.returncode, 0, run.stdout + run.stderr)
            self.assertIn('0 failures', run.stdout)

    def test_picker_source_defines_third_halo2_card_and_preserves_existing_cards(self):
        source = (ROOT / 'port/ios/HaloPadXbox.m').read_text()
        self.assertIn('identifier:@"engine.pc"', source)
        self.assertIn('identifier:@"engine.xbox"', source)
        self.assertIn('identifier:@"engine.halo2"', source)
        self.assertIn('action:@selector(chooseHalo2)', source)
        self.assertIn('HPHalo2AboutSummary', source)


if __name__ == '__main__':
    unittest.main()
