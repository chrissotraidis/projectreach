#!/usr/bin/env python3
"""Build HaloPad's zero-JIT, AOT-translated Halo 2 engine library (libhalopad-halo2.a).

Produces:
  ref/halo2-build/out/halo2_guest.elf           (data-only ELF segments; NEVER PROT_EXEC)
  ref/halo2-build/out/<sdk>/libhalopad-halo2.a  (translated guest + Apple host runtime)
  ref/halo2-build/out/<sdk>/build.json          (build identity manifest)

Supports:
  --mac         Mac Catalyst (arm64-apple-ios17.4-macabi)
  --simulator   iOS Simulator (arm64-apple-ios17.4-simulator)
  --device      iPhoneOS device (arm64-apple-ios17.4)

Leaves ref/halo2-decompiled/ completely clean (zero upstream edits).
"""
import argparse
import concurrent.futures
import csv
import datetime
import hashlib
import importlib.util
import json
import os
import pathlib
import re
import shutil
import subprocess
import sys

ROOT = pathlib.Path(__file__).resolve().parents[2]
UPSTREAM = ROOT / 'ref' / 'halo2-decompiled'
WORK = ROOT / 'ref' / 'halo2-build'
def _find_llvm22_bin(formula, tool, needle):
    for cand in (pathlib.Path(f'/opt/homebrew/opt/{formula}@22/bin'),
                 pathlib.Path(f'/opt/homebrew/opt/{formula}/bin')):
        exe = cand / tool
        if exe.is_file():
            try:
                out = subprocess.check_output([str(exe), '--version'], text=True, stderr=subprocess.STDOUT)
                if needle in out.splitlines()[0]:
                    return cand
            except OSError:
                pass
    return pathlib.Path(f'/opt/homebrew/opt/{formula}@22/bin')


LLVM22 = _find_llvm22_bin('llvm', 'clang', 'version 22.')
LLD22 = _find_llvm22_bin('lld', 'ld.lld', 'LLD 22.')

GUEST_C = ['port/macos/guest/strings.c']
STRONG_DEFS = 'TDBR'
DEFS = STRONG_DEFS + 'VWC'
UNDEF_WEAK = 'wv'
MISSING_DATA_BYTES = 4096
SHARED_SPACING = 4096

# Files left out of HaloPad's Apple host build (replaced by port/halo2/h2_*.{c,m}):
LEFT_OUT = re.compile(
    r'windows|alsa\.c|pulse\.c|evdev|older_linux|arm_faults|sse_fixup|window_system|'
    r'window/window_library|graphics/graphics_program_code|'
    r'runtime/memory|runtime/code_memory|runtime/places_linux|sound/android|'
    r'runtime/player|link/ask_player|library/(blocks|checksum|encode|pages)|online/voice_'
)
MATH = 'acos asin atan atan2 ceil cos exp floor fmod log log10 pow sin sqrt tan'.split()
IMAGE_DEFS = 'BbDdRrGgSsTtWwVv'
HOST_DEFS = 'TDS'


def run(cmd, cwd=None, env=None):
    done = subprocess.run([str(c) for c in cmd], cwd=cwd, env=env, capture_output=True, text=True)
    if done.returncode:
        raise RuntimeError(f'command failed ({done.returncode}): {cmd[0]}\n{(done.stdout + done.stderr)[-4000:]}')
    return done.stdout


def load_py(path, name):
    spec = importlib.util.spec_from_file_location(name, str(path))
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    return mod


def build_passes(pass_dir):
    pass_dir.mkdir(parents=True, exist_ok=True)
    flags = run([LLVM22 / 'llvm-config', '--cxxflags']).split()
    reserve = pass_dir / 'h2_reserve_pass.dylib'
    host_bias = pass_dir / 'h2_host_bias.dylib'
    for src, dst in ((ROOT / 'port/halo2/pass/h2_reserve_pass.cpp', reserve),
                     (ROOT / 'port/halo2/pass/h2_host_bias.cpp', host_bias)):
        if not dst.exists() or dst.stat().st_mtime < src.stat().st_mtime:
            print(f'==> building LLVM pass {dst.name}')
            run([LLVM22 / 'clang++', *flags, '-shared', '-fPIC', '-undefined', 'dynamic_lookup', src, '-o', dst])
    return reserve, host_bias


def ensure_pc_lists():
    pc = UPSTREAM / 'build/port/mac'
    if not (pc / 'objects.rsp').exists():
        print('==> generating PC object lists (port/macos/link_pc.sh)')
        run(['sh', 'port/macos/link_pc.sh'], cwd=UPSTREAM)
    return pc


def build_guest_elf(reserve_pass, out, jobs):
    """Build unbiased, x27/x28-reserved, jump-table-free halo2_guest.elf + stand_ins.txt."""
    elf = out / 'halo2_guest.elf'
    stand_ins_txt = out / 'stand_ins.txt'
    guest_work = WORK / 'guest'
    guest_work.mkdir(parents=True, exist_ok=True)
    pc = ensure_pc_lists()

    env = dict(os.environ, LC_ALL='C', LANG='C',
               PATH=f'{LLVM22}:{LLD22}:/opt/homebrew/bin:' + os.environ.get('PATH', ''),
               HALO2_PORT_ARM64_BIAS=str(reserve_pass))
    os.environ['PATH'] = env['PATH']
    os.environ['HALO2_PORT_ARM64_BIAS'] = env['HALO2_PORT_ARM64_BIAS']
    old_cwd = os.getcwd()
    os.chdir(UPSTREAM)
    sys.path.insert(0, str(UPSTREAM / 'port'))
    try:
        probe = load_py(UPSTREAM / 'port/probe.py', 'h2_probe')
        link = load_py(UPSTREAM / 'port/link.py', 'h2_link')
        arm = load_py(UPSTREAM / 'port/compat/not_x86/link_arm.py', 'h2_link_arm')
        arm.ENV = env

        game_obj = UPSTREAM / 'build/port/halopad-h2/obj'
        if not (game_obj.exists() and len(list(game_obj.glob('*.o'))) >= 1900):
            print('==> compiling Halo 2 arm64-32 guest objects (x27/x28 reserved, no jump tables)')
            shutil.rmtree(game_obj, ignore_errors=True)
            out_msg = run([sys.executable, 'port/probe.py', '--compiler', 'clang', '--target', 'arm64-32',
                           '--objects', '--opt', '2', '--tag', 'halopad-h2', '--jobs', str(jobs)],
                          cwd=UPSTREAM, env=env)
            print(out_msg.splitlines()[0] if out_msg else 'probe done')

        for d in ('own', 'units', 'copies'):
            (guest_work / d).mkdir(parents=True, exist_ok=True)

        settings = argparse.Namespace(compiler='clang', target='arm64-32', std='gnu++11', cc='cdecl',
                                      compat='port/compat', platform='port/platform', host_dirs=[],
                                      game_build=True, no_game_build=False)

        def compile_one(job):
            source, obj = job
            if obj.exists():
                return source, 0, ''
            if source in GUEST_C:
                done = probe.arm_object(['clang', '--target=thumbv7-pc-windows-msvc', '-D__ELF__=1',
                                         '-DPORT_ARM64_32=1', '-ffreestanding', '-fno-builtin',
                                         '-std=gnu11', '-O2', source], obj, env)
            elif source in arm.GAME_C:
                done = arm.game_c(probe, source, obj)
            else:
                cmd = [c for c in probe.command(settings, source, guest_work) if c != '-fsyntax-only']
                defines = ['-DPORT_ONLINE_NATIVE'] if source.startswith('port/online/') else []
                if source.endswith('member_tables.cpp'):
                    defines.append(link.MEMBER_TABLES_DEFINE)
                done = probe.arm_object(cmd[:-1] + defines + ['-O2', cmd[-1]], obj, env)
            return source, done.returncode, done.stderr

        files = {link.port_object_stem(f): f for f in link.port_link_files()}
        port_sources = {stem: f for stem, f in files.items() if f.endswith('.cpp') or f in arm.GAME_C}
        inline_sources = {f.stem: str(f) for f in (pc / 'keep').glob('*.cpp')}
        job_list = ([(f, guest_work / 'own' / (stem + '.o')) for stem, f in port_sources.items()]
                    + [(f, guest_work / 'units' / (stem + '.o')) for stem, f in inline_sources.items()]
                    + [(f, guest_work / 'own' / (pathlib.Path(f).stem + '.o')) for f in GUEST_C])

        with concurrent.futures.ThreadPoolExecutor(jobs) as pool:
            bad = [d for d in pool.map(compile_one, job_list) if d[1]]
            failed = {s for s, _, _ in bad}
            print(f'==> port & inline units: {len(job_list) - len(bad)} of {len(job_list)} compiled')

            objects, seen = [], set()
            for p in map(pathlib.Path, (pc / 'objects.rsp').read_text().split()):
                stem = re.sub(r'^\d{5}_', '', p.stem)
                if stem in port_sources:
                    obj = guest_work / 'own' / (stem + '.o') if port_sources[stem] not in failed else None
                elif stem in inline_sources:
                    obj = guest_work / 'units' / (stem + '.o') if inline_sources[stem] not in failed else None
                else:
                    obj = game_obj / (stem + '.o') if (game_obj / (stem + '.o')).exists() else None
                if obj:
                    objects.append(obj)
                    seen.add(stem)
            for s in port_sources:
                if s not in seen and port_sources[s] not in failed:
                    objects.append(guest_work / 'own' / (s + '.o'))
            for f in GUEST_C:
                if f not in failed:
                    objects.append(guest_work / 'own' / (pathlib.Path(f).stem + '.o'))

            def read_syms(obj):
                lines = run([LLVM22 / 'llvm-nm', '-P', obj]).splitlines()
                return [(w[0], w[1]) for w in map(str.split, lines)]

            tables = dict(zip(objects, pool.map(read_syms, objects)))
            where = {}
            for obj, names in tables.items():
                for n, k in names:
                    if k in DEFS:
                        where.setdefault(n, []).append(obj)

            records = {m.group(1): n for n in where for m in [re.match(r'\?(\w+)@@3', n)] if m}
            weak, joins = {}, []
            with open(pc / 'inside.tsv') as fh:
                for row in csv.DictReader(fh, delimiter='\t'):
                    if row['verdict'] != 'joined' or row['mangled'] not in where or row['record'] not in records:
                        continue
                    joins.append('"%s" = "%s" + %s;' % (row['mangled'], records[row['record']], row['at']))
                    for obj in where[row['mangled']]:
                        weak.setdefault(obj, []).append(row['mangled'])

            for marked, table in tables.items():
                for mark in [n[len('port_link_replaces_'):] for n, _ in table if n.startswith('port_link_replaces_')]:
                    own_re = re.compile(r'(_?%s(@\d+)?|\?%s@.*)$' % (mark, mark))
                    for obj, names in tables.items():
                        hits = [n for n, k in names if k in DEFS and obj != marked and own_re.match(n)]
                        weak.setdefault(obj, []).extend(hits)

            for p in (pc / 'aside').glob('*.o'):
                stem = re.sub(r'^\d{5}_', '', p.stem)
                for obj in objects:
                    if obj.stem == stem:
                        weak.setdefault(obj, []).extend(
                            n for n, k in tables[obj] if k in STRONG_DEFS and len(where[n]) > 1)

            def copy_obj(numbered):
                num, obj = numbered
                new = guest_work / 'copies' / f'{num:05d}_{obj.name}'
                nmap = guest_work / 'copies' / f'{num:05d}.map'
                nmap.write_text(''.join(f'{n} {n.replace("@", "~")}\n'
                                        for n in sorted({n for n, _ in tables[obj]}) if '@' in n))
                run([LLVM22 / 'llvm-objcopy', *arm.GAME_COPY,
                     *('--weaken-symbol=' + n for n in weak.get(obj, [])),
                     '--redefine-syms=' + str(nmap), obj, new])
                nmap.unlink()
                return new

            copies = list(pool.map(copy_obj, enumerate(objects)))
            mem_o = guest_work / 'h2_memory.o'
            run([LLVM22 / 'clang', '--target=aarch64-linux-gnu', '-c', ROOT / 'port/halo2/h2_memory.s', '-o', mem_o])
            copies.append(mem_o)
            (guest_work / 'joins.ld').write_text('\n'.join(joins).replace('@', '~') + '\n')

            defined, wanted = set(), set()
            for names in pool.map(read_syms, copies):
                for n, k in names:
                    if k == 'U':
                        wanted.add(n)
                    elif k not in UNDEF_WEAK:
                        defined.add(n)
            defined |= {j.split('"')[1].replace('@', '~') for j in joins} | {'__start_game_starts', '__stop_game_starts'}
            header = (UPSTREAM / 'port/macos/pass/shared.h').read_text()
            shared_at = int(re.search(r'^#define\s+SHARED_AT\s+(0x[0-9a-fA-F]+)', header, re.M).group(1), 16)
            shared = re.findall(r'^SHARED\("(.*)"\)', header, re.M)
            places = {n.replace('@', '~'): shared_at + i * SHARED_SPACING for i, n in enumerate(shared)}
            missing = sorted(wanted - defined - set(places))
            data_syms = {n for n in missing if re.search(r'~~3|^\?\?_(?![UV])', n)}

            stub_lines = []
            for n in missing:
                if n in data_syms:
                    stub_lines.append(f'.section ".bss.stand_in","aw",%nobits\n.p2align 4\n.globl "{n}"\n"{n}":\n.skip {MISSING_DATA_BYTES}\n')
                else:
                    # Single 4-byte stub; scripts/halo2/translate.py replaces branches to this address with direct host calls!
                    stub_lines.append(f'.section ".text.stand_in","ax"\n.p2align 2\n.globl "{n}"\n.type "{n}",%function\n"{n}":\nbrk #1\n')
            for n, at in places.items():
                stub_lines.append(f'.globl "{n}"\n.set "{n}", {at:#x}\n')
            stub_lines.append('.section ".data.port_mac_starts","aw"\n.word __start_game_starts, __stop_game_starts\n')
            (guest_work / 'stand_ins.s').write_text(''.join(stub_lines))
            run([LLVM22 / 'clang', '--target=aarch64-linux-gnu', '-c', guest_work / 'stand_ins.s', '-o', guest_work / 'stand_ins.o'])
            stand_ins_txt.write_text('\n'.join(n for n in missing if n not in data_syms) + '\n')

            rsp = guest_work / 'objects.rsp'
            rsp.write_text('\n'.join(map(str, copies + [guest_work / 'stand_ins.o'])) + '\n')
            elf.unlink(missing_ok=True)
            run([LLD22 / 'ld.lld', '-static', '--allow-multiple-definition', '--no-demangle', '-e', '0',
                 '--image-base=0x20000000', '-z', 'max-page-size=0x4000', '-z', 'separate-loadable-segments',
                 '@' + str(rsp), guest_work / 'joins.ld', '-o', elf])
            print(f'==> linked {elf.relative_to(ROOT)} ({elf.stat().st_size} bytes, {len(missing) - len(data_syms)} function imports)')
    finally:
        os.chdir(old_cwd)
    return elf, stand_ins_txt


def apple_sdk_flags(sdk_kind):
    if sdk_kind == 'maccatalyst':
        sdk = run(['xcrun', '--sdk', 'macosx', '--show-sdk-path']).strip()
        target = 'arm64-apple-ios17.4-macabi'
        extra = ['-iframework', f'{sdk}/System/iOSSupport/System/Library/Frameworks',
                 '-isystem', f'{sdk}/System/iOSSupport/usr/include']
        return sdk, target, extra
    if sdk_kind == 'iphonesimulator':
        sdk = run(['xcrun', '--sdk', 'iphonesimulator', '--show-sdk-path']).strip()
        return sdk, 'arm64-apple-ios17.4-simulator', []
    sdk = run(['xcrun', '--sdk', 'iphoneos', '--show-sdk-path']).strip()
    return sdk, 'arm64-apple-ios17.4', []


def build_host_and_archive(sdk_kind, host_bias_pass, elf, stand_ins_txt, out, jobs):
    sdk_path, target, extra = apple_sdk_flags(sdk_kind)
    sdk_out = out / sdk_kind
    obj_dir = WORK / f'obj-{sdk_kind}'
    sdk_out.mkdir(parents=True, exist_ok=True)
    obj_dir.mkdir(parents=True, exist_ok=True)

    # Write image variable table for h2_host_bias.cpp
    stand_ins = stand_ins_txt.read_text().split()
    requested = set(stand_ins)
    img_vars = WORK / 'image_variables.txt'
    sym_out = run([LLVM22 / 'llvm-nm', '-P', '--no-demangle', elf])
    addr_lines = []
    for line in sym_out.splitlines():
        w = line.split()
        if len(w) >= 3 and w[0].startswith('?') and w[1] in IMAGE_DEFS and w[0] not in requested:
            addr_lines.append(f'{w[0]} {int(w[2], 16)}\n')
    img_vars.write_text(''.join(addr_lines))
    env = dict(os.environ, HALO2_HOST_IMAGE_VARIABLES=str(img_vars))

    link = load_py(UPSTREAM / 'port/link.py', 'h2_link_host')
    old_cwd = os.getcwd()
    os.chdir(UPSTREAM)
    try:
        port_c = [str(f) for f in link.port_link_files() if str(f).endswith('.c') and not LEFT_OUT.search(str(f))]
    finally:
        os.chdir(old_cwd)

    base = [str(LLVM22 / 'clang'), '-target', target, '-mcpu=apple-a12', '-isysroot', sdk_path, *extra,
            '-std=gnu11', '-O3', '-w', '-D_DARWIN_C_SOURCE',
            '-fno-strict-aliasing', '-fwrapv', '-fno-delete-null-pointer-checks', '-fno-strict-return']
    plugin_flag = f'-fpass-plugin={host_bias_pass}'
    ported = [*base, '-DPORT_LOW_LINK', '-ffp-contract=off', '-fsigned-char',
              '-I', str(UPSTREAM / 'port/platform'), '-I', str(UPSTREAM / 'port/runtime'),
              '-I', str(UPSTREAM / 'port/compat/not_x86'), '-I', str(UPSTREAM / 'port/macos/host'),
              '-include', str(UPSTREAM / 'port/compat/not_x86/x86_names.h'),
              '-include', str(UPSTREAM / 'port/macos/host/compat.h'),
              '-include', str(ROOT / 'port/halo2/h2_game_calls.h'),
              plugin_flag]

    jobs_list = []
    for rel in port_c:
        more = []
        if rel.startswith('port/online/'):
            more.append('-DPORT_ONLINE_NATIVE')
        if rel.startswith(('port/sound/', 'port/library/')):
            more.append('-fms-extensions')
        if rel.startswith('port/sound/'):
            more += ['-I', str(UPSTREAM / 'build/port')]
        if rel.endswith('msvc_runtime.c'):
            more.append('-D__ELF__=1')
        jobs_list.append((UPSTREAM / rel, obj_dir / (rel.replace('/', '__')[:-2] + '.o'), ported + more))

    # Upstream Mac host C files that stay clean (crt.c, stubs.c, language.c, voice_off.c, metal_source.c)
    plugged = [*base, plugin_flag, '-I', str(UPSTREAM / 'port/macos/host')]
    for name, use_pass in (('crt.c', True), ('voice_off.c', True), ('stubs.c', False),
                           ('language.c', False), ('metal_source.c', False)):
        jobs_list.append((UPSTREAM / 'port/macos/host' / name, obj_dir / f'mac_{name[:-2]}.o',
                          plugged if use_pass else base))

    # HaloPad's dynamic-base, zero-JIT Apple host files
    jobs_list.append((ROOT / 'port/halo2/h2_apple_compat.c', obj_dir / 'h2_apple_compat.o',
                      [*plugged, '-I', str(UPSTREAM / 'port/macos/host')]))
    jobs_list.append((ROOT / 'port/halo2/h2_apple_memory.c', obj_dir / 'h2_apple_memory.o', base))
    no_jit_flags = [*base, '-DPORT_LOW_LINK', '-ffp-contract=off', '-fsigned-char',
                    '-I', str(UPSTREAM / 'port/graphics'), '-I', str(UPSTREAM / 'port/platform'),
                    '-I', str(UPSTREAM / 'port/runtime'), '-I', str(UPSTREAM / 'port/compat/not_x86'),
                    '-I', str(UPSTREAM / 'port/macos/host'),
                    '-include', str(UPSTREAM / 'port/compat/not_x86/x86_names.h'),
                    '-include', str(UPSTREAM / 'port/macos/host/compat.h')]
    jobs_list.append((ROOT / 'port/halo2/h2_no_vertex_jit.c', obj_dir / 'h2_no_vertex_jit.o', no_jit_flags))
    jobs_list.append((ROOT / 'port/halo2/h2_apple_audio.c', obj_dir / 'h2_apple_audio.o',
                      [*base, '-I', str(UPSTREAM / 'port/macos/sound'), '-I', str(UPSTREAM / 'port/sound')]))
    # UIKit + Metal + GameController host (Apple clang for ObjC ARC)
    objc_cmd = ['xcrun', 'clang', '-target', target, '-mcpu=apple-a12', '-isysroot', sdk_path, *extra,
                '-O3', '-fobjc-arc',
                '-I', str(ROOT / 'port/halo2'), '-I', str(UPSTREAM / 'port/window'),
                '-I', str(UPSTREAM / 'port/runtime')]
    jobs_list.append((ROOT / 'port/halo2/h2_apple_window.m', obj_dir / 'h2_apple_window.o', objc_cmd))

    def compile_host(item):
        src, dst, cmd = item
        run([*cmd, '-c', src, '-o', dst], cwd=UPSTREAM, env=env)
        return dst

    print(f'==> compiling {len(jobs_list)} Apple host objects for {sdk_kind}')
    with concurrent.futures.ThreadPoolExecutor(jobs) as pool:
        host_objs = list(pool.map(compile_host, jobs_list))

    # Resolve guest stand-in symbols against compiled Apple host objects
    defined = {}
    for line in run([LLVM22 / 'llvm-nm', '-g', '--defined-only', '--no-demangle', '-P', *host_objs]).splitlines():
        w = line.split()
        if len(w) > 1 and w[1] in HOST_DEFS:
            defined[w[0].replace('@', '~')] = w[0]

    imp_lines, matched = [], 0
    for name in stand_ins:
        chosen = None
        for cand in ('_host_' + name, name, '_' + name):
            if cand in defined:
                chosen = defined[cand]
                break
        if not chosen and name in MATH:
            chosen = '_' + name
        if chosen:
            imp_lines.append(f'{name}\t{chosen}\n')
            matched += 1
        else:
            imp_lines.append(f'{name}\n')
    imp_map = sdk_out / 'import_map.tsv'
    new_imp_text = ''.join(imp_lines)
    imp_changed = (not imp_map.is_file()) or (imp_map.read_text() != new_imp_text)
    if imp_changed:
        imp_map.write_text(new_imp_text)
    print(f'==> resolved {matched} of {len(stand_ins)} Halo 2 host imports')

    # Translate guest ELF into Apple Mach-O ARM64 assembly (zero JIT, zero PROT_EXEC)
    guest_s = sdk_out / 'h2_guest.s'
    guest_o = obj_dir / 'h2_guest.o'
    runtime_o = obj_dir / 'h2_runtime.o'
    tr_script = ROOT / 'scripts/halo2/translate.py'
    if (imp_changed or not guest_o.is_file() or not guest_s.is_file()
            or guest_o.stat().st_mtime < max(elf.stat().st_mtime, tr_script.stat().st_mtime)):
        print('==> translating halo2_guest.elf to AOT ARM64 assembly (scripts/halo2/translate.py)')
        out_msg = run([sys.executable, tr_script, elf, guest_s,
                       '--llvm-bin', str(LLVM22), '--import-map', imp_map])
        print('   ', out_msg.strip())
        print(f'==> assembling h2_guest.s for {target}')
        run(['xcrun', 'clang', '-target', target, '-isysroot', sdk_path, '-c', guest_s, '-o', guest_o])
    else:
        print(f'==> reusing {guest_o.relative_to(ROOT)}')
    rt_src = ROOT / 'port/halo2/h2_runtime.s'
    if not runtime_o.is_file() or runtime_o.stat().st_mtime < rt_src.stat().st_mtime:
        run(['xcrun', 'clang', '-target', target, '-isysroot', sdk_path, '-c', rt_src, '-o', runtime_o])

    lib = sdk_out / 'libhalopad-halo2.a'
    run(['libtool', '-static', '-o', lib, *host_objs, guest_o, runtime_o])

    rev = run(['git', '-C', UPSTREAM, 'rev-parse', 'HEAD']).strip()
    manifest = {
        'schema': 1,
        'sdk': sdk_kind,
        'target': target,
        'revision': rev,
        'built': datetime.datetime.now(datetime.timezone.utc).strftime('%Y-%m-%d'),
        'renderer': 'Vulkan (MoltenVK)',
        'vertex_code': 'interpreter',
        'jit': False,
        'guest_sha256': hashlib.sha256(elf.read_bytes()).hexdigest(),
        'engine_sha256': hashlib.sha256(lib.read_bytes()).hexdigest(),
        'runtime_sha256': runtime_sources_hash(),
        'imports_resolved': matched,
        'imports_total': len(stand_ins),
    }
    (sdk_out / 'build.json').write_text(json.dumps(manifest, indent=2) + '\n')
    print(f'==> built {lib.relative_to(ROOT)} ({lib.stat().st_size // (1024 * 1024)} MiB)')
    return lib


def runtime_sources_hash():
    h = hashlib.sha256()
    paths = [
        ROOT / 'config/halo2-engine.lock.json',
        ROOT / 'scripts/halo2/build-apple.py',
        ROOT / 'scripts/halo2/translate.py',
    ]
    for ext in ('*.c', '*.h', '*.m', '*.s', '*.cpp'):
        paths.extend(sorted((ROOT / 'port/halo2').rglob(ext)))
    for p in sorted(set(paths)):
        if p.is_file():
            h.update(str(p.relative_to(ROOT)).encode())
            h.update(b'\0')
            h.update(p.read_bytes())
            h.update(b'\0')
    return h.hexdigest()


def is_cached_build_fresh(sdk_kind, out):
    sdk_out = out / sdk_kind
    lib = sdk_out / 'libhalopad-halo2.a'
    elf = out / 'halo2_guest.elf'
    manifest_path = sdk_out / 'build.json'
    if not (lib.is_file() and elf.is_file() and manifest_path.is_file()):
        return False
    try:
        manifest = json.loads(manifest_path.read_text())
        lock = json.loads((ROOT / 'config/halo2-engine.lock.json').read_text())
    except Exception:
        return False
    if manifest.get('revision') != lock.get('revision'):
        return False
    if manifest.get('runtime_sha256') != runtime_sources_hash():
        return False
    if hashlib.sha256(elf.read_bytes()).hexdigest() != manifest.get('guest_sha256'):
        return False
    if hashlib.sha256(lib.read_bytes()).hexdigest() != manifest.get('engine_sha256'):
        return False
    return True


def guest_sources_stamp():
    h = hashlib.sha256()
    for p in (ROOT / 'config/halo2-engine.lock.json',
              ROOT / 'port/halo2/pass/h2_reserve_pass.cpp',
              ROOT / 'port/halo2/h2_memory.s'):
        h.update(p.read_bytes())
        h.update(b'\0')
    return h.hexdigest()


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument('--mac', action='store_true', help='build for Mac Catalyst')
    ap.add_argument('--simulator', action='store_true', help='build for iOS Simulator')
    ap.add_argument('--device', action='store_true', help='build for iPhoneOS device')
    ap.add_argument('--reuse-guest', action='store_true', help='reuse already linked halo2_guest.elf')
    ap.add_argument('--force', action='store_true', help='rebuild even if cached archive matches current sources')
    ap.add_argument('--jobs', type=int, default=6)
    args = ap.parse_args()

    sdk_kind = 'maccatalyst' if args.mac else 'iphoneos' if args.device else 'iphonesimulator'
    out = WORK / 'out'
    out.mkdir(parents=True, exist_ok=True)
    if not args.force and is_cached_build_fresh(sdk_kind, out):
        lib = out / sdk_kind / 'libhalopad-halo2.a'
        print(f'==> reusing up-to-date {lib.relative_to(ROOT)} ({lib.stat().st_size // (1024 * 1024)} MiB)')
        return
    if not (UPSTREAM / 'port/probe.py').is_file():
        print('==> fetching pinned halo2-decompiled source')
        run(['sh', str(ROOT / 'scripts/halo2/fetch-source.sh')], cwd=ROOT)
    reserve_pass, host_bias_pass = build_passes(WORK / 'pass')
    elf = out / 'halo2_guest.elf'
    stand_ins_txt = out / 'stand_ins.txt'
    stamp_path = out / 'guest.stamp'
    want_stamp = guest_sources_stamp()
    stamp_ok = (not stamp_path.is_file()) or (stamp_path.read_text().strip() == want_stamp)
    if not (args.reuse_guest and elf.is_file() and stand_ins_txt.is_file() and stamp_ok):
        elf, stand_ins_txt = build_guest_elf(reserve_pass, out, args.jobs)
        stamp_path.write_text(want_stamp + '\n')
    else:
        if not stamp_path.is_file():
            stamp_path.write_text(want_stamp + '\n')
        print(f'==> reusing {elf.relative_to(ROOT)}')
    build_host_and_archive(sdk_kind, host_bias_pass, elf, stand_ins_txt, out, args.jobs)


if __name__ == '__main__':
    main()
