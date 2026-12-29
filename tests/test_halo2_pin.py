"""Verify Halo 2 upstream source lock and deterministic fetch behavior (H1)."""
import json
import pathlib
import subprocess
import tempfile
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[1]
LOCK = ROOT / 'config/halo2-engine.lock.json'
FETCH = ROOT / 'scripts/halo2/fetch-source.sh'


class Halo2PinTests(unittest.TestCase):
    def test_lock_has_full_commit_and_metadata(self):
        data = json.loads(LOCK.read_text())
        self.assertEqual(data['schema'], 1)
        self.assertEqual(data['name'], 'halo2-decompiled')
        self.assertEqual(data['url'], 'https://github.com/kirklandsig/halo2-decompiled.git')
        self.assertEqual(data['license'], 'GPL-3.0-or-later')
        rev = data['revision']
        self.assertEqual(len(rev), 40)
        self.assertTrue(all(c in '0123456789abcdef' for c in rev.lower()))
        sn = data.get('scarlet_noble_comparison', {})
        self.assertIn('revision', sn)
        self.assertTrue(sn.get('note'))

    def test_two_fetches_produce_identical_commit_in_isolated_target(self):
        data = json.loads(LOCK.read_text())
        expected = data['revision']
        with tempfile.TemporaryDirectory(prefix='halopad-h2-pin-') as tmp:
            tmp_path = pathlib.Path(tmp)
            # Build a tiny local bare repo with a known commit so the test stays fast and offline.
            origin = tmp_path / 'origin.git'
            work = tmp_path / 'work'
            subprocess.run(['git', 'init', '--bare', '-q', str(origin)], check=True)
            subprocess.run(['git', 'init', '-q', str(work)], check=True)
            subprocess.run(['git', '-C', str(work), 'config', 'user.email', 'test@example.com'], check=True)
            subprocess.run(['git', '-C', str(work), 'config', 'user.name', 'Test'], check=True)
            (work / 'README.md').write_text('synthetic halo2 fixture\n')
            subprocess.run(['git', '-C', str(work), 'add', 'README.md'], check=True)
            subprocess.run(['git', '-C', str(work), 'commit', '-q', '-m', 'c1'], check=True)
            rev1 = subprocess.check_output(['git', '-C', str(work), 'rev-parse', 'HEAD'], text=True).strip()
            (work / 'README.md').write_text('synthetic halo2 fixture v2\n')
            subprocess.run(['git', '-C', str(work), 'commit', '-q', '-am', 'c2'], check=True)
            subprocess.run(['git', '-C', str(work), 'push', '-q', str(origin), 'HEAD:refs/heads/main'], check=True)

            lock_file = tmp_path / 'lock.json'
            lock_file.write_text(json.dumps({
                'schema': 1, 'name': 'halo2-decompiled', 'url': str(origin), 'revision': rev1
            }))
            dest = tmp_path / 'checkout'
            env = {'PATH': '/usr/bin:/bin:/opt/homebrew/bin', 'HALO2_LOCK_FILE': str(lock_file),
                   'HALO2_SOURCE_DIR': str(dest)}
            first = subprocess.check_output([str(FETCH)], env=env, text=True).strip()
            second = subprocess.check_output([str(FETCH)], env=env, text=True).strip()
            self.assertEqual(first, rev1)
            self.assertEqual(second, rev1)
            self.assertNotEqual(first, expected)  # sanity: test used isolated fixture

    def test_upstream_source_is_ignored(self):
        result = subprocess.run(['git', '-C', str(ROOT), 'check-ignore', '--no-index', '-q',
                                 'ref/halo2-decompiled/README.md'])
        self.assertEqual(result.returncode, 0)

    def test_ffmpeg_lock_is_strictly_lgpl_with_four_decoders(self):
        ff_lock = ROOT / 'config/halo2-ffmpeg.lock.json'
        data = json.loads(ff_lock.read_text())
        self.assertEqual(data['name'], 'ffmpeg')
        self.assertEqual(data['license'], 'LGPL-2.1-or-later')
        self.assertEqual(len(data['sha256']), 64)
        self.assertEqual(data['decoders'], ['bink', 'binkaudio_dct', 'binkaudio_rdft', 'wmav2'])


if __name__ == '__main__':
    unittest.main()
