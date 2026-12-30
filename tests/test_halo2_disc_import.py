"""Exercise the Halo 2 Darwin disc importer with synthetic XDVDFS fixtures (H3).

Verifies that port/halo2/h2_xiso.c reuses port/xbox/xg_xiso.c's XDVDFS reader,
copies default.xbe, maps/ (with maps/fonts/), and bink/ via exclusive staging,
and rejects each invalid disc class with its own distinct error message.
"""
import ctypes
import hashlib
import pathlib
import shutil
import struct
import subprocess
import sys
import tempfile
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[1]
PROGRESS = ctypes.CFUNCTYPE(None, ctypes.c_double, ctypes.c_void_p)
H2_BUILD = b'02.09.27.09809'
CE_BUILD = b'01.10.12.2276'
SECTOR = 2048


def xdvdfs_directory(entries):
    """Build a right-linked XDVDFS directory tree."""
    records = []
    for name, sector, size, attrs in entries:
        raw = name.encode('ascii') if isinstance(name, str) else name
        rec = bytearray(struct.pack('<HHIIBB', 0, 0, sector, size, attrs, len(raw)) + raw)
        rec.extend(b'\0' * (-len(rec) % 4))
        records.append(rec)
    out = bytearray()
    for idx, rec in enumerate(records):
        if idx + 1 < len(records):
            struct.pack_into('<H', rec, 2, (len(out) + len(rec)) // 4)
        out.extend(rec)
    return bytes(out)


def h2_checksum(payload):
    """Mirror Halo 2's 8-byte XOR checksum (port/link/map_file.c)."""
    w0 = w1 = 0
    count = len(payload) // 8
    if count & 1:
        w0 = 0x08040201
        w1 = 0x80402010
    for i in range(count):
        a, b = struct.unpack_from('<II', payload, i * 8)
        w0 ^= a
        w1 ^= b
    return (w0 ^ w1) & 0xffffffff


def make_h2_map(name='mainmenu', build=H2_BUILD, version=8, map_type=0,
                payload_len=4096, declared_len=None, zero_tail=False, corrupt_checksum=False):
    header = bytearray(0x800)
    total = 0x800 + payload_len
    payload = bytearray(payload_len)
    if not zero_tail:
        for i in range(0, payload_len, 4):
            struct.pack_into('<I', payload, i, (i + 0x12345678) & 0xffffffff)
    csum = h2_checksum(payload)
    if corrupt_checksum:
        csum ^= 0xdeadbeef
    header[0:4] = b'daeh'
    struct.pack_into('<I', header, 4, version)
    struct.pack_into('<I', header, 8, total if declared_len is None else declared_len)
    header[0x120:0x120 + len(build)] = build
    struct.pack_into('<H', header, 0x140, map_type)
    raw_name = name.encode('ascii')[:31]
    header[0x198:0x198 + len(raw_name)] = raw_name
    struct.pack_into('<I', header, 0x2d0, csum)
    header[0x7fc:0x800] = b'toof'
    return bytes(header + payload)


def make_ce_image():
    """Build a synthetic Halo: Combat Evolved Xbox disc image."""
    buf = bytearray(60 * SECTOR)
    ui_map = bytearray(0x800)
    ui_map[0:8] = b'daeh' + struct.pack('<I', 5)
    ui_map[0x40:0x40 + len(CE_BUILD)] = CE_BUILD
    ui_map[0x7fc:0x800] = b'toof'
    maps_dir = xdvdfs_directory([('ui.map', 43, len(ui_map), 0)])
    root_dir = xdvdfs_directory([('maps', 41, len(maps_dir), 0x10), ('default.xbe', 42, 16, 0)])
    buf[0x10000:0x10000 + 28] = b'MICROSOFT*XBOX*MEDIA' + struct.pack('<II', 40, len(root_dir))
    buf[40 * SECTOR:40 * SECTOR + len(root_dir)] = root_dir
    buf[41 * SECTOR:41 * SECTOR + len(maps_dir)] = maps_dir
    buf[42 * SECTOR:42 * SECTOR + 16] = b'XBEH' + b'\0' * 12
    buf[43 * SECTOR:43 * SECTOR + len(ui_map)] = ui_map
    return bytes(buf)


def build_xiso(tree, partition_offset=0):
    """Build a synthetic XDVDFS image from a nested dict of {name: bytes | dict}."""
    next_sector = 40
    placements = []

    def emit_dir(node):
        nonlocal next_sector
        dir_sector = next_sector
        next_sector += 1  # reserve 1 sector for this directory table (tests keep dirs small)
        entries = []
        for name, value in node.items():
            if isinstance(value, dict):
                sub_sector, sub_size = emit_dir(value)
                entries.append((name, sub_sector, sub_size, 0x10))
            else:
                file_sector = next_sector
                sectors = max(1, (len(value) + SECTOR - 1) // SECTOR)
                next_sector += sectors
                placements.append((file_sector, value))
                entries.append((name, file_sector, len(value), 0))
        table = xdvdfs_directory(entries)
        assert len(table) <= SECTOR
        placements.append((dir_sector, table))
        return dir_sector, len(table)

    root_sector, root_size = emit_dir(tree)
    total_size = partition_offset + next_sector * SECTOR
    buf = bytearray(total_size)
    buf[partition_offset + 0x10000:partition_offset + 0x10000 + 28] = (
        b'MICROSOFT*XBOX*MEDIA' + struct.pack('<II', root_sector, root_size)
    )
    for sector, payload in placements:
        start = partition_offset + sector * SECTOR
        buf[start:start + len(payload)] = payload
    return bytes(buf)


def valid_h2_tree(xbe_bytes=None, map_build=H2_BUILD, include_level=True, include_fonts=True, include_bink=True):
    if xbe_bytes is None:
        xbe_bytes = b'XBEH' + b'halo2-synthetic-retail-xbe-fixture' * 4
    maps = {
        'mainmenu.map': make_h2_map('mainmenu', build=map_build),
        'shared.map': make_h2_map('shared', build=map_build),
        'single_player_shared.map': make_h2_map('single_player_shared', build=map_build),
    }
    if include_level:
        maps['01a_tutorial.map'] = make_h2_map('01a_tutorial', build=map_build)
    if include_fonts:
        maps['fonts'] = {
            'font_table.txt': b'synthetic font table\n',
            'fixedsys_9': b'FONT' * 16,
        }
    tree = {'default.xbe': xbe_bytes, 'maps': maps}
    if include_bink:
        tree['bink'] = {
            'intro.bik': b'BIKi' + b'\x01\x02\x03\x04' * 32,
            'credits.bik': b'BIKi' + b'\x05\x06\x07\x08' * 16,
        }
    return tree, hashlib.sha256(xbe_bytes).hexdigest()


@unittest.skipUnless(sys.platform == 'darwin' and shutil.which('clang'),
                     'native Apple Halo 2 importer requires Darwin and clang')
class Halo2DiscImportTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.lib_dir = tempfile.TemporaryDirectory(prefix='halopad-h2-xiso-')
        library = pathlib.Path(cls.lib_dir.name) / 'h2_xiso.dylib'
        subprocess.run([
            'clang', '-std=c11', '-Wall', '-Wextra', '-Werror', '-dynamiclib',
            str(ROOT / 'port/xbox/xg_xiso.c'),
            str(ROOT / 'port/halo2/h2_xiso.c'),
            '-o', str(library),
        ], check=True, capture_output=True)
        cls.lib = ctypes.CDLL(str(library))
        cls.extract = cls.lib.h2_extract_disc
        cls.extract.argtypes = [
            ctypes.c_char_p, ctypes.c_char_p, PROGRESS, ctypes.c_void_p,
            ctypes.c_char_p, ctypes.c_size_t, ctypes.c_char_p, ctypes.c_size_t,
        ]
        cls.extract.restype = ctypes.c_int

        cls.extract_with_hash = cls.lib.h2_extract_disc_with_xbe_sha256
        cls.extract_with_hash.argtypes = [
            ctypes.c_char_p, ctypes.c_char_p, ctypes.c_char_p, PROGRESS, ctypes.c_void_p,
            ctypes.c_char_p, ctypes.c_size_t, ctypes.c_char_p, ctypes.c_size_t,
        ]
        cls.extract_with_hash.restype = ctypes.c_int

    @classmethod
    def tearDownClass(cls):
        cls.lib_dir.cleanup()

    def setUp(self):
        self.temp = tempfile.TemporaryDirectory(prefix='halopad-h2-fixture-')
        self.addCleanup(self.temp.cleanup)
        self.root = pathlib.Path(self.temp.name)
        self.disc = self.root / 'disc.iso'
        self.dest = self.root / 'Halo 2'

    def run_import(self, data, expected_hash=None):
        self.disc.write_bytes(data)
        build = ctypes.create_string_buffer(64)
        error = ctypes.create_string_buffer(512)
        seen = []

        @PROGRESS
        def on_progress(fraction, _ctx):
            seen.append(fraction)

        if expected_hash is None:
            rc = self.extract(str(self.disc).encode(), str(self.dest).encode(),
                              on_progress, None, build, len(build), error, len(error))
        else:
            rc = self.extract_with_hash(str(self.disc).encode(), str(self.dest).encode(),
                                        expected_hash.encode(), on_progress, None,
                                        build, len(build), error, len(error))
        return rc, build.value.decode(), error.value.decode(), seen

    def test_valid_disc_copies_xbe_maps_fonts_bink_and_publishes_exclusively(self):
        tree, xbe_sha = valid_h2_tree()
        rc, build, err, progress = self.run_import(build_xiso(tree), expected_hash=xbe_sha)
        self.assertEqual(rc, 0, err)
        self.assertEqual(build, H2_BUILD.decode())
        self.assertEqual(err, '')
        self.assertTrue(progress and progress[-1] == 1.0)
        self.assertEqual((self.dest / 'default.xbe').read_bytes(), tree['default.xbe'])
        self.assertEqual((self.dest / 'maps/mainmenu.map').read_bytes(), tree['maps']['mainmenu.map'])
        self.assertEqual((self.dest / 'maps/01a_tutorial.map').read_bytes(), tree['maps']['01a_tutorial.map'])
        self.assertEqual((self.dest / 'maps/fonts/font_table.txt').read_bytes(), tree['maps']['fonts']['font_table.txt'])
        self.assertEqual((self.dest / 'bink/intro.bik').read_bytes(), tree['bink']['intro.bik'])
        # Staging folder was cleaned up after exclusive publication.
        self.assertEqual([p.name for p in self.dest.glob('halo2.import-*')], [])
        # Re-importing into an already populated folder refuses and preserves existing files & saves.
        save_file = self.dest / 'save' / 'profile.bin'
        save_file.parent.mkdir(parents=True)
        save_file.write_bytes(b'player-save')
        rc2, _, err2, _ = self.run_import(build_xiso(tree), expected_hash=xbe_sha)
        self.assertEqual(rc2, -1)
        self.assertIn('existing Halo 2 files were kept', err2)
        self.assertEqual(save_file.read_bytes(), b'player-save')

    def test_rejects_each_invalid_case_with_distinct_message(self):
        messages = {}

        # 1. Non-Xbox file
        rc, _, msg, _ = self.run_import(b'not an xbox disc image at all' * 5000)
        self.assertEqual(rc, -1)
        self.assertIn('not an Xbox disc image', msg)
        messages['non_xbox'] = msg

        # 2. CE disc
        rc, _, msg, _ = self.run_import(make_ce_image())
        self.assertEqual(rc, -1)
        self.assertIn('Halo: Combat Evolved', msg)
        messages['ce_disc'] = msg

        # 3. Wrong default.xbe SHA-256 (using public h2_extract_disc against synthetic XBE)
        tree, _ = valid_h2_tree()
        rc, _, msg, _ = self.run_import(build_xiso(tree))
        self.assertEqual(rc, -1)
        self.assertIn('SHA-256', msg)
        messages['wrong_xbe_sha256'] = msg

        # 4. Another Halo 2 build or title updates
        other_tree, other_sha = valid_h2_tree(map_build=b'02.09.27.09815')
        rc, _, msg, _ = self.run_import(build_xiso(other_tree), expected_hash=other_sha)
        self.assertEqual(rc, -1)
        self.assertIn('title updates', msg)
        self.assertIn('02.09.27.09815', msg)
        messages['other_build'] = msg

        # 5. Missing required files (missing font_table.txt, and missing level map)
        no_fonts, sha_nf = valid_h2_tree(include_fonts=False)
        rc, _, msg, _ = self.run_import(build_xiso(no_fonts), expected_hash=sha_nf)
        self.assertEqual(rc, -1)
        self.assertIn('missing required files', msg)
        messages['missing_files'] = msg

        no_level, sha_nl = valid_h2_tree(include_level=False)
        rc, _, msg_nl, _ = self.run_import(build_xiso(no_level), expected_hash=sha_nl)
        self.assertEqual(rc, -1)
        self.assertIn('missing required files', msg_nl)

        # 6. Truncated image
        full_tree, full_sha = valid_h2_tree()
        full_bytes = build_xiso(full_tree)
        rc, _, msg, _ = self.run_import(full_bytes[:-4096], expected_hash=full_sha)
        self.assertEqual(rc, -1)
        self.assertIn('truncated', msg)
        messages['truncated'] = msg

        # Every required rejection category has its own distinct message and wrote nothing.
        self.assertEqual(len(set(messages.values())), 6, messages)
        self.assertFalse(self.dest.exists())

    def test_corrupt_map_checksum_does_not_publish(self):
        tree, xbe_sha = valid_h2_tree()
        tree['maps']['01a_tutorial.map'] = make_h2_map('01a_tutorial', corrupt_checksum=True)
        rc, _, msg, _ = self.run_import(build_xiso(tree), expected_hash=xbe_sha)
        self.assertEqual(rc, -1)
        self.assertIn('checksum', msg)
        self.assertFalse((self.dest / 'default.xbe').exists())
        self.assertFalse((self.dest / 'maps').exists())
        # Failed import must clean up its temporary staging directory so no multi-GB orphan remains.
        self.assertEqual([p.name for p in self.dest.glob('halo2.import-*')], [])

    def test_dotdot_entry_is_rejected(self):
        tree, xbe_sha = valid_h2_tree()
        tree['maps']['..'] = b'escape-attempt'
        rc, _, msg, _ = self.run_import(build_xiso(tree), expected_hash=xbe_sha)
        self.assertEqual(rc, -1)
        self.assertTrue(msg)
        self.assertFalse(self.dest.exists())

    def test_redump_partition_offset_and_zero_tail_and_symlink_refusal(self):
        # Full Redump-style partition offset (0x2080000) succeeds.
        tree, xbe_sha = valid_h2_tree()
        redump_iso = build_xiso(tree, partition_offset=0x2080000)
        rc, build, err, _ = self.run_import(redump_iso, expected_hash=xbe_sha)
        self.assertEqual(rc, 0, err)
        self.assertEqual(build, H2_BUILD.decode())
        self.assertTrue((self.dest / 'default.xbe').is_file())

        # Zero-filled map tail is rejected as truncated.
        self.dest = self.root / 'Halo 2 zero'
        zero_tree, zero_sha = valid_h2_tree()
        zero_tree['maps']['01a_tutorial.map'] = make_h2_map('01a_tutorial', zero_tail=True)
        rc, _, msg, _ = self.run_import(build_xiso(zero_tree), expected_hash=zero_sha)
        self.assertEqual(rc, -1)
        self.assertIn('truncated', msg)
        self.assertFalse(self.dest.exists())

        # Symlink destination is refused without following.
        real_dir = self.root / 'real-dir'
        real_dir.mkdir()
        link_dest = self.root / 'link-dest'
        link_dest.symlink_to(real_dir)
        self.dest = link_dest
        rc, _, msg, _ = self.run_import(build_xiso(tree), expected_hash=xbe_sha)
        self.assertEqual(rc, -1)
        self.assertEqual(list(real_dir.iterdir()), [])


if __name__ == '__main__':
    unittest.main()
