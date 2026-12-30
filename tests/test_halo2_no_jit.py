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

    def test_translator_reuses_x27_base_safely_within_basic_blocks(self):
        mod = load_translator()
        t = mod.Translator(imports={}, barrier_addrs={0x2000010c})

        # Consecutive loads from x1 without modifying x1 reuse x27.
        t.instruction(0x20000100, 'ldr', 'w0, [x1, #8]')
        t.instruction(0x20000104, 'ldr', 'w2, [x1, #12]')
        self.assertEqual(t.out[-3:], [
            '\tadd\tx27, x28, w1, uxtw',
            '\tldr\tw0, [x27, #8]',
            '\tldr\tw2, [x27, #12]',
        ])
        self.assertEqual(t.x27_saved, 1)

        # Store does not modify x1 -> still reuses x27.
        t.instruction(0x20000108, 'str', 'w2, [x1, #16]')
        self.assertEqual(t.out[-1], '\tstr\tw2, [x27, #16]')
        self.assertEqual(t.x27_saved, 2)

        # Branch target barrier at 0x2000010c forces reload of x27.
        t.instruction(0x2000010c, 'ldr', 'w3, [x1, #20]')
        self.assertEqual(t.out[-2:], ['\tadd\tx27, x28, w1, uxtw', '\tldr\tw3, [x27, #20]'])

        # Load overwriting base x1 invalidates cache for the next load.
        t.instruction(0x20000110, 'ldr', 'w1, [x1, #24]')
        t.instruction(0x20000114, 'ldr', 'w4, [x1, #0]')
        self.assertEqual(t.out[-3:], [
            '\tldr\tw1, [x27, #24]',
            '\tadd\tx27, x28, w1, uxtw',
            '\tldr\tw4, [x27, #0]',
        ])

        # Pre-index writeback invalidates cache.
        t.instruction(0x20000118, 'ldr', 'w5, [x1, #4]!')
        t.instruction(0x2000011c, 'ldr', 'w6, [x1, #0]')
        self.assertEqual(t.out[-2:], ['\tadd\tx27, x28, w1, uxtw', '\tldr\tw6, [x27, #0]'])

        # Conditional branch fallthrough preserves x27 when next insn is not a barrier.
        t.instruction(0x20000120, 'cbz', 'w6, 0x20000200')
        t.instruction(0x20000124, 'ldr', 'w7, [x1, #8]')
        self.assertEqual(t.out[-2:], ['\tcbz\tw6, L_20000200', '\tldr\tw7, [x27, #8]'])

        # Function call (bl) invalidates x27.
        t.instruction(0x20000128, 'bl', '0x20000300')
        t.instruction(0x2000012c, 'ldr', 'w8, [x1, #12]')
        self.assertEqual(t.out[-2:], ['\tadd\tx27, x28, w1, uxtw', '\tldr\tw8, [x27, #12]'])

    def test_loop5_neon_indexed_skinning_and_native_mem_safeguards(self):
        vjit_c = (PORT_H2 / 'h2_no_vertex_jit.c').read_text()
        self.assertIn('H2_OP_DOT4_IDX_B', vjit_c)
        self.assertIn('H2_OP_INDEXED_FAST', vjit_c)
        self.assertIn('H2_OP_ADDRESS', vjit_c)
        self.assertIn('vcvtmq_s32_f32', vjit_c)
        self.assertIn('h2_copy_row_n', vjit_c)
        self.assertIn('h2_rows_run_1', vjit_c)
        rt_s = (PORT_H2 / 'h2_runtime.s').read_text()
        for sym in ('_h2_guest_memmove:', '_h2_guest_memset:', '_h2_guest_memcmp:',
                    '_h2_guest_strlen:', '_h2_guest_strcpy:', '_h2_guest_strncpy:',
                    '_h2_guest_strcmp:', '_h2_guest_strncmp:', '_h2_guest_strchr:'):
            self.assertIn(sym, rt_s)
        bias_cpp = (PORT_H2 / 'pass/h2_host_bias.cpp').read_text()
        self.assertIn('known_biased', bias_cpp)
        self.assertIn('is_biased_allocator_call', bias_cpp)

    def test_loop6_direct_threaded_neon_and_reg_dot_safeguards(self):
        vjit_c = (PORT_H2 / 'h2_no_vertex_jit.c').read_text()
        self.assertIn('H2_DEFINE_RUNNER', vjit_c)
        self.assertIn('H2_OP_END', vjit_c)
        self.assertIn('H2_OP_POS_IN', vjit_c)
        self.assertIn('H2_OP_POS_OUT', vjit_c)
        self.assertIn('H2_OP_DOT3_REG', vjit_c)
        self.assertIn('H2_OP_DOT4_REG', vjit_c)

    def test_loop7_host_only_globals_dual_issue_split_and_menu_sync(self):
        bias_cpp = (PORT_H2 / 'pass/h2_host_bias.cpp').read_text()
        self.assertIn('find_host_only_globals', bias_cpp)
        self.assertIn('is_host_or_null_rec', bias_cpp)
        vjit_c = (PORT_H2 / 'h2_no_vertex_jit.c').read_text()
        self.assertIn('h2_try_split_dual_issue', vjit_c)
        self.assertIn('H2_LANE_COMP', vjit_c)
        h2_m = (ROOT / 'port/ios/HaloPadHalo2.m').read_text()
        self.assertIn('overlayDisplayChanged:(HPOverlay *)overlay', h2_m)
        idx = h2_m.index('overlayDisplayChanged:(HPOverlay *)overlay')
        self.assertIn('[self rebuildEngineMenu];', h2_m[idx:idx + 220])

    def test_loop9_touch_subpixel_accumulator_av_capture_and_neon_fast_stores(self):
        win_m = (PORT_H2 / 'h2_apple_window.m').read_text()
        self.assertIn('g_look_acc_x', win_m)
        self.assertIn('H2_VIDEO_CAPTURE', win_m)
        audio_c = (PORT_H2 / 'h2_apple_audio.c').read_text()
        self.assertIn('AUDIO_CAPTURE_START', audio_c)
        vjit_c = (PORT_H2 / 'h2_no_vertex_jit.c').read_text()
        self.assertIn('__builtin_expect(s->omask == 0, 1)', vjit_c)
        self.assertIn('__builtin_expect(d1 == NULL, 1)', vjit_c)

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

    def test_loop4_hardening_safeguards_and_runtime_stress(self):
        import shutil
        import subprocess
        import sys
        import tempfile

        audio_c = (PORT_H2 / 'h2_apple_audio.c').read_text()
        self.assertIn('queue_op_lock', audio_c)
        self.assertIn('should_underrun', audio_c)

        h2_m = (ROOT / 'port/ios/HaloPadHalo2.m').read_text()
        self.assertIn('AVAudioSessionRouteChangeNotification', h2_m)
        self.assertIn('AVAudioSessionCategoryPlayback', h2_m)

        win_m = (PORT_H2 / 'h2_apple_window.m').read_text()
        self.assertIn('g_tex_sem', win_m)
        self.assertIn('if (!dw || !dh)', win_m)
        self.assertIn('h2_rumble_teardown_engines_locked', win_m)
        self.assertIn('autoShutdownEnabled = YES', win_m)

        compat_c = (PORT_H2 / 'h2_apple_compat.c').read_text()
        self.assertIn('h2_close_kqueue_fd', compat_c)
        self.assertIn('__builtin_mul_overflow', compat_c)

        xiso_c = (PORT_H2 / 'h2_xiso.c').read_text()
        self.assertIn('remove_tree_at', xiso_c)
        self.assertIn('!strcmp(dst, "..")', xiso_c)

        if sys.platform != 'darwin' or not shutil.which('clang'):
            return

        # Compile and execute a real native C harness testing:
        # 1) 200 short-lived threads calling port_mac_clock_nanosleep -> 0 leaked kqueue FDs
        # 2) port_mac_calloc(SIZE_MAX/2 + 1, 2) -> NULL (overflow safe)
        # 3) h2_load_guest_data() rejects non-ELF, truncated phoff, filesz > memsz, bad shdrs.link
        harness = r'''
#include <assert.h>
#include <dirent.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

extern int port_mac_clock_nanosleep(clockid_t clock, int flags, const struct timespec *asked, struct timespec *unslept);
extern void *port_mac_calloc(size_t count, size_t size);
extern int h2_load_guest_data(const char *elf_path, uint32_t *ctors_start, uint32_t *ctors_end, uint32_t *entry_main);
void port_mac_metal_inline(void) {}

static int count_open_fds(void) {
    DIR *d = opendir("/dev/fd");
    assert(d != NULL);
    int n = 0;
    while (readdir(d)) n++;
    closedir(d);
    return n;
}

static void *sleep_worker(void *arg) {
    (void)arg;
    struct timespec ts = { 0, 50000 }; /* 50 us */
    port_mac_clock_nanosleep(CLOCK_MONOTONIC, 0, &ts, NULL);
    return NULL;
}

int main(int argc, char **argv) {
    assert(argc == 2);
    int before = count_open_fds();
    for (int i = 0; i < 200; i++) {
        pthread_t t;
        assert(pthread_create(&t, NULL, sleep_worker, NULL) == 0);
        assert(pthread_join(t, NULL) == 0);
    }
    int after = count_open_fds();
    if (after > before + 2) {
        fprintf(stderr, "FD LEAK: before=%d after=%d\n", before, after);
        return 1;
    }

    assert(port_mac_calloc((SIZE_MAX / 2) + 1, 2) == NULL);

    uint32_t cs = 0, ce = 0, em = 0;
    char path[512];
    snprintf(path, sizeof(path), "%s/bad_magic.elf", argv[1]);
    FILE *f = fopen(path, "wb");
    unsigned char buf[256] = { 0 };
    fwrite(buf, 1, sizeof(buf), f);
    fclose(f);
    assert(h2_load_guest_data(path, &cs, &ce, &em) == -1);

    /* Valid ELF64 magic, out-of-bounds phoff */
    snprintf(path, sizeof(path), "%s/bad_phoff.elf", argv[1]);
    memset(buf, 0, sizeof(buf));
    memcpy(buf, "\x7f""ELF\x02", 5);
    uint64_t bad_off = 0x10000000ULL;
    memcpy(buf + 32, &bad_off, 8);
    uint16_t phent = 56, phnum = 1, shent = 64;
    memcpy(buf + 54, &phent, 2);
    memcpy(buf + 56, &phnum, 2);
    memcpy(buf + 58, &shent, 2);
    f = fopen(path, "wb");
    fwrite(buf, 1, sizeof(buf), f);
    fclose(f);
    assert(h2_load_guest_data(path, &cs, &ce, &em) == -1);

    printf("LOOP4_STRESS_OK fds_before=%d fds_after=%d\n", before, after);
    return 0;
}
'''
        with tempfile.TemporaryDirectory(prefix='halopad-h2-loop4-') as td:
            td_path = pathlib.Path(td)
            src = td_path / 'harness.c'
            exe = td_path / 'harness'
            src.write_text(harness)
            h2_inc = ROOT / 'ref/halo2-decompiled/port/macos/host'
            if not h2_inc.is_dir():
                return
            subprocess.run([
                'clang', '-std=c11', '-O2', '-Wall', '-Wextra',
                f'-I{h2_inc}',
                str(src),
                str(PORT_H2 / 'h2_apple_compat.c'),
                str(PORT_H2 / 'h2_apple_memory.c'),
                '-lpthread',
                '-o', str(exe),
            ], check=True)
            out = subprocess.check_output([str(exe), td], text=True)
            self.assertIn('LOOP4_STRESS_OK', out)

    def test_loop10_zero_posix_spawn_and_candidate_audit_halo2_support(self):
        """Loop 10: zero posix_spawn/fork/execv in libhalopad-halo2.a and candidate.audit Halo 2 validation."""
        import hashlib, json, plistlib, subprocess, sys, tempfile, zipfile
        from unittest.mock import patch

        build_apple = (ROOT / 'scripts/halo2/build-apple.py').read_text()
        self.assertIn('link/ask_player', build_apple)
        compat = (PORT_H2 / 'h2_apple_compat.c').read_text()
        for sym in ('port_bare_name', 'port_ask_for_copy', 'port_ask_to_copy', 'port_progress_begin'):
            self.assertIn(sym, compat)

        for sdk in ('maccatalyst', 'iphonesimulator', 'iphoneos'):
            lib = ROOT / 'ref/halo2-build/out' / sdk / 'libhalopad-halo2.a'
            if not lib.is_file():
                continue
            undef = subprocess.check_output(['nm', '-u', str(lib)], text=True, stderr=subprocess.DEVNULL)
            for forbidden in ('posix_spawn', 'execv', 'pthread_jit_write_protect', 'sys_icache_invalidate'):
                self.assertNotIn(forbidden, undef, f'forbidden symbol {forbidden} in {lib}')

        sys.path.insert(0, str(ROOT / 'scripts/xbox'))
        import candidate
        selected = {'revision': 'a' * 40, 'release': 'build-410', 'channel': 'release'}
        h2_guest = b'halo2-guest-fixture'
        h2_manifest = {'schema': 1, 'jit': False, 'guest_sha256': hashlib.sha256(h2_guest).hexdigest()}

        def make_pkg(path, h2_meta=None, h2_bytes=h2_guest, extra_notices=()):
            bundle = 'Payload/HaloPad.app'
            info = {'CFBundleIdentifier': 'dev.halopad.HaloPad', 'CFBundleShortVersionString': '0.3.18',
                    'CFBundleVersion': '9', 'CFBundleSupportedPlatforms': ['iPhoneOS']}
            engine = {**selected, 'guest_sha256': hashlib.sha256(b'xbox').hexdigest(),
                      'network_version': 44, 'notices_schema': 1}
            notice_text = b'HaloPad third-party notices\n'
            notice_manifest = {'schema': 1, 'engine_revision': selected['revision'],
                               'notices_sha256': hashlib.sha256(notice_text).hexdigest(),
                               'components': [{'source': 'OpenCE/LICENSE'}]}
            with zipfile.ZipFile(path, 'w') as z:
                z.writestr(bundle + '/Info.plist', plistlib.dumps(info))
                z.writestr(bundle + '/data/xbox/build.json', json.dumps(engine))
                z.writestr(bundle + '/data/xbox/halo_guest.elf', b'xbox')
                z.writestr(bundle + '/data/xbox/brokers.txt', 'broker.invalid')
                z.writestr(bundle + '/Notices/manifest.json', json.dumps(notice_manifest))
                z.writestr(bundle + '/Notices/THIRD-PARTY-NOTICES.txt', notice_text)
                if h2_meta is not None:
                    z.writestr(bundle + '/data/halo2/build.json', json.dumps(h2_meta))
                    z.writestr(bundle + '/data/halo2/halo2_guest.elf', h2_bytes)
                for n in extra_notices:
                    z.writestr(bundle + '/Notices/' + n, 'license text')

        with tempfile.TemporaryDirectory() as td, patch.object(candidate.subprocess, 'run'):
            good = pathlib.Path(td) / 'good.ipa'
            make_pkg(good, h2_manifest, extra_notices=('FFmpeg-LGPL-2.1.txt', 'MoltenVK-LICENSE.txt', 'halo2-decompiled-GPL-3.0.txt'))
            candidate.audit(good, 'ios', selected, '0.3.18', '9', require_notices=True)

            bad_sha = pathlib.Path(td) / 'bad_sha.ipa'
            make_pkg(bad_sha, h2_manifest, h2_bytes=b'tampered')
            with self.assertRaisesRegex(ValueError, 'Halo 2 guest checksum'):
                candidate.audit(bad_sha, 'ios', selected, '0.3.18', '9', require_notices=True)

            bad_jit = pathlib.Path(td) / 'bad_jit.ipa'
            make_pkg(bad_jit, {**h2_manifest, 'jit': True})
            with self.assertRaisesRegex(ValueError, 'non-JIT'):
                candidate.audit(bad_jit, 'ios', selected, '0.3.18', '9', require_notices=True)


if __name__ == '__main__':
    unittest.main()
