"""Static and translator unit tests for Halo 2 Apple zero-JIT execution (H9)."""
import importlib.util
import pathlib
import re
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[1]
PORT_H2 = ROOT / 'port/halo2'


def load_translator():
    spec = importlib.util.spec_from_file_location('h2_translate', ROOT / 'scripts/halo2/translate.py')
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    return mod


class Halo2NoJitCodeInspectionTests(unittest.TestCase):
    def test_apple_runtime_contains_no_prot_exec_icache_execv_or_fixed_bias(self):
        runtime_files = [
            PORT_H2 / 'h2_apple_memory.c',
            PORT_H2 / 'h2_apple_window.m',
            PORT_H2 / 'h2_apple_compat.c',
            PORT_H2 / 'h2_apple_audio.c',
            PORT_H2 / 'h2_no_vertex_jit.c',
            PORT_H2 / 'h2_game_calls.h',
        ]
        for path in runtime_files:
            text = path.read_text()
            # Strip comments and string literals so log text ("no PROT_EXEC") does not false-positive.
            code = re.sub(r'/\*.*?\*/', '', text, flags=re.S)
            code = re.sub(r'//.*', '', code)
            code = re.sub(r'"(?:\\.|[^"\\])*"', '""', code)
            self.assertNotIn('PROT_EXEC', code, f'PROT_EXEC found in {path.name}')
            self.assertNotIn('sys_icache_invalidate', code, f'sys_icache_invalidate found in {path.name}')
            self.assertNotIn('execv(', code, f'execv found in {path.name}')
            self.assertNotIn('0x10000000000', code, f'hardcoded 1 TiB GUEST_BIAS found in {path.name}')

    def test_translator_rewrites_memory_adrp_sp_and_indirect_branches(self):
        mod = load_translator()
        t = mod.Translator(imports={0x20001000: '_host_malloc', 0x20001004: '?bink_open_movie@@YAPAXPBDK@Z'})

        t.instruction(0x20000000, 'ldr', 'w0, [x1, #8]')
        self.assertEqual(t.out[-2:], ['\tadd\tx27, x28, w1, uxtw', '\tldr\tw0, [x27, #8]'])

        t.instruction(0x20000004, 'ldr', 'x0, [sp, #16]')
        self.assertEqual(t.out[-1], '\tldr\tx0, [sp, #16]')

        t.instruction(0x20000008, 'adrp', 'x2, 0x20050000 <sym>')
        self.assertEqual(t.out[-2:], ['\tmovz\tw2, #0x0', '\tmovk\tw2, #0x2005, lsl #16'])

        # Nested angle brackets with +0x... offset in MSVC-mangled C++ symbol names
        t.instruction(0x20000020, 'adrp', 'x8, 0x20a51000 <?seen~4PAU<unnamed-type-seen>~A+0x72c>')
        self.assertEqual(t.out[-2:], ['\tmovz\tw8, #0x1000', '\tmovk\tw8, #0x20a5, lsl #16'])

        t.instruction(0x2000000c, 'bl', '0x20001000 <malloc>')
        self.assertEqual(t.out[-1], '\tbl\t_host_malloc')

        t.instruction(0x2000001c, 'b', '0x20001004 <bink_open>')
        self.assertEqual(t.out[-1], '\tb\t"?bink_open_movie@@YAPAXPBDK@Z"')

        t.instruction(0x20000010, 'blr', 'x8')
        self.assertEqual(t.out[-2:], ['\tmov\tw27, w8', '\tbl\t_h2_dispatch'])

        t.instruction(0x20000014, 'add', 'x3, sp, #32')
        self.assertEqual(t.out[-2:], ['\tadd\tx3, sp, #32', '\tmov\tw3, w3'])

        with self.assertRaises(SystemExit):
            t.instruction(0x20000018, 'mov', 'x28, x0')

    def test_bundled_ffmpeg_has_no_jit_or_homebrew_deps(self):
        import subprocess
        ff_root = ROOT / 'ref/halo2-build/ffmpeg/out'
        checked = 0
        for sdk, rels in (
            ('maccatalyst', ('libavcodec.61.dylib', 'libavutil.59.dylib')),
            ('iphonesimulator', ('libavcodec.framework/libavcodec', 'libavutil.framework/libavutil')),
            ('iphoneos', ('libavcodec.framework/libavcodec', 'libavutil.framework/libavutil')),
        ):
            for rel in rels:
                path = ff_root / sdk / rel
                if not path.is_file():
                    continue
                checked += 1
                deps = subprocess.check_output(['otool', '-L', str(path)], text=True)
                self.assertNotIn('/opt/homebrew', deps, f'{path} links Homebrew')
                self.assertNotIn('/film-decoder', deps, f'{path} leaks build prefix')
                syms = subprocess.check_output(['nm', '-u', str(path)], text=True)
                self.assertNotIn('sys_icache_invalidate', syms)
                self.assertNotIn('_mprotect', syms)
                self.assertNotIn('_execv', syms)
        if ff_root.is_dir():
            self.assertGreater(checked, 0)

    def test_h2_no_vertex_jit_object_has_no_jit_or_host_bias_symbols(self):
        import subprocess
        build_root = ROOT / 'ref/halo2-build'
        checked = 0
        for sdk in ('maccatalyst', 'iphonesimulator', 'iphoneos'):
            obj = build_root / f'obj-{sdk}' / 'h2_no_vertex_jit.o'
            if not obj.is_file():
                continue
            checked += 1
            syms = subprocess.check_output(['nm', '-u', str(obj)], text=True)
            for forbidden in ('_mprotect', '_mmap', '_pthread_jit_write_protect', '_sys_icache_invalidate', '_h2_guest_base'):
                self.assertNotIn(forbidden, syms, f'{obj} unexpectedly references {forbidden}')
        if (build_root / 'out').is_dir():
            self.assertGreater(checked, 0)

    def test_d1_input_and_focus_safeguards_present(self):
        win_m = (PORT_H2 / 'h2_apple_window.m').read_text()
        self.assertIn('EV_FOCUS', win_m)
        self.assertIn('port_window_on_focus', win_m)
        self.assertIn('port_gamepad_disconnect', win_m)
        self.assertIn('g_gamepad_claimed[4]', win_m)
        h2_m = (ROOT / 'port/ios/HaloPadHalo2.m').read_text()
        self.assertIn('pressesCancelled:(NSSet<UIPress *> *)presses', h2_m)

    def test_d2_host_bias_elides_host_roots_and_loads_base_lazily(self):
        bias_cpp = (PORT_H2 / 'pass/h2_host_bias.cpp').read_text()
        self.assertIn('is_known_host_root', bias_cpp)
        self.assertIn('Value *get_base()', bias_cpp)

    def test_audio_background_pause_and_save_root_safeguards(self):
        audio_c = (PORT_H2 / 'h2_apple_audio.c').read_text()
        self.assertIn('pthread_cond_broadcast(&returned)', audio_c)
        self.assertIn('pthread_cond_wait(&returned, &lock)', audio_c)
        win_m = (PORT_H2 / 'h2_apple_window.m').read_text()
        self.assertIn('setenv("HALO2_PORT_ROOT", save_dir, 0)', win_m)
        build_py = (ROOT / 'scripts/build-ios-app.py').read_text()
        self.assertIn("'@rpath/libMoltenVK.dylib'", build_py)
        self.assertNotIn('is_relative_to(', build_py)  # Python 3.8 compatibility

    def test_loop2_rumble_syslink_aspect_pointer_and_cached_neon_safeguards(self):
        win_m = (PORT_H2 / 'h2_apple_window.m').read_text()
        self.assertIn('CoreHaptics', win_m)
        self.assertIn('h2_pad_send_rumble', win_m)
        self.assertIn('port_gamepad_backend_calls', win_m)
        self.assertIn('HALO2_PORT_SPLIT_SCREEN_DETAIL', win_m)
        self.assertIn('HALO2_PORT_WINDOW_MOUSE_AIM', win_m)

        h2_m = (ROOT / 'port/ios/HaloPadHalo2.m').read_text()
        self.assertIn('System Link…', h2_m)
        self.assertIn('PORT_ONLINE_BROADCAST', h2_m)
        self.assertIn('HPHalo2FillScreenEnabled', h2_m)
        self.assertIn('!self.presentedViewController', h2_m)

        vjit_c = (PORT_H2 / 'h2_no_vertex_jit.c').read_text()
        self.assertIn('H2_PLAN_CACHE_SLOTS', vjit_c)
        self.assertIn('H2_OP_DOT4_CONST_B', vjit_c)
        self.assertIn('H2_OP_MAD_REG', vjit_c)
        self.assertIn('h2_step_generic', vjit_c)
        self.assertIn('vmulq_laneq_f32', vjit_c)
        self.assertIn('static float rx, ry;', h2_m)

        build_py = (ROOT / 'scripts/build-ios-app.py').read_text()
        self.assertIn('CoreHaptics', build_py)


if __name__ == '__main__':
    unittest.main()
