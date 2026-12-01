"""OpenCE 410's version range: the policy bridges its two macros where they are defined."""
import hashlib
import os
import pathlib
import subprocess
import sys
import tempfile
import unittest
from unittest import mock

ROOT = pathlib.Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / 'scripts/xbox'))
import guest_adaptation as guest
import network_bridge as bridge
from test_xbox_network_policy import engine_tree

REV359 = '1519c65facbb068e44b956da2769198a83a17847'
REV410 = 'd3c46cb50f155b17b122c74a477d68d020046fbe'
LIMITS = (b'#define HALO_PORT_NETWORK_VERSION 44\n#define HALO_PORT_NETWORK_VERSION_OLDEST 43\n'
          b'#define HALO_PORT_NETWORK_VERSION_OLDEST_MCC 44\n/* advertised */\n' + bridge.RANGE_ADVERTISED +
          b'/* plays */\n' + bridge.RANGE_PLAYS)
CLIENT = (b'static word network_game_client_join_version = HALO_PORT_NETWORK_VERSION;\n' +
          bridge.RANGE_CLIENT_JOIN + b'\tunsigned int ours = HALO_PORT_NETWORK_VERSION;\n')
SERVER = (b'\t\t\t\tif (!HALO_PORT_NETWORK_VERSION_PLAYS(version, mcc))\n'
          b'\t\t\t\t\tlog(mcc ? HALO_PORT_NETWORK_VERSION_OLDEST_MCC : HALO_PORT_NETWORK_VERSION_OLDEST,\n'
          b'\t\t\t\t\t\tHALO_PORT_NETWORK_VERSION, version);\n')
LOBBY = (b'\tunsigned int version = HALO_PORT_NETWORK_VERSION_ADVERTISED;\n'
         b'\t\tversion = HALO_PORT_NETWORK_VERSION;\n'
         b'\t\tif (listing.version > HALO_PORT_NETWORK_VERSION)\n')
MENU = (b'\t\tnewer = game->network_version > HALO_PORT_NETWORK_VERSION;\n'
        b'\t\tolder = game->network_version < HALO_PORT_NETWORK_VERSION;\n')


class Range410Tests(unittest.TestCase):
    def engine(self, root):
        sources = {bridge.LIMITS: LIMITS, bridge.CLIENT: CLIENT, bridge.SERVER: SERVER,
                   bridge.LOBBY: LOBBY, bridge.MENU: MENU,
                   bridge.SERVER_MODE_HEADER: b'#if defined(HALO_ANDROID)\n#define HALO_SERVER_BUILD 0\n#endif\n'}
        for path, (count, _) in bridge.SERVER_ONLY_410.items():
            sources[path] = (b'#if HALO_SERVER_BUILD\n' +
                             b'log_version(HALO_PORT_NETWORK_VERSION);\n' * count + b'#endif\n')
        files = engine_tree(root, sources)
        for patcher in (
            mock.patch.object(bridge, 'SERVER_MODE_SHA256', hashlib.sha256(sources[bridge.SERVER_MODE_HEADER]).hexdigest()),
            mock.patch.object(bridge, 'SERVER_ONLY_410', {
                path: (count, hashlib.sha256(sources[path]).hexdigest())
                for path, (count, _) in bridge.SERVER_ONLY_410.items()}),
        ):
            patcher.start()
            self.addCleanup(patcher.stop)
        return files

    def test_macros_join_fallback_and_imports_are_bridged(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = pathlib.Path(tmp)
            originals = self.engine(root)
            changes = {p.relative_to(root): changed for p, _, changed in bridge.changes(root)}
            self.assertEqual(set(changes), {bridge.LIMITS, bridge.CLIENT, bridge.IMPORTS})
            self.assertIn(bridge.RANGE_REPLACE, changes[bridge.LIMITS])
            self.assertEqual(changes[bridge.LIMITS].count(bridge.RANGE_ADVERTISED), 1)
            self.assertIn(bridge.RANGE_CLIENT_JOIN_REPLACE, changes[bridge.CLIENT])
            self.assertTrue(changes[bridge.IMPORTS].endswith(bridge.IMPORT))
            self.assertEqual({p: (root / p).read_bytes() for p in originals}, originals)

    def test_unreviewed_uses_fail(self):
        cases = (
            (bridge.LOBBY, b'int v = HALO_PORT_NETWORK_VERSION;\n', 'p2p_lobby.c'),
            (bridge.LOBBY, b'int old = theirs >= HALO_PORT_NETWORK_VERSION_OLDEST;\n', 'oldest version'),
            (bridge.MENU, b'#undef HALO_PORT_NETWORK_VERSION_PLAYS\n', 'redefines'),
        )
        with tempfile.TemporaryDirectory() as tmp:
            root = pathlib.Path(tmp)
            originals = self.engine(root)
            for path, added, message in cases:
                with self.subTest(added=added):
                    (root / path).write_bytes(originals[path] + added)
                    with self.assertRaisesRegex(ValueError, message):
                        bridge.changes(root)
                    (root / path).write_bytes(originals[path])
            for path in bridge.SERVER_ONLY_410:
                with self.subTest(path=path):
                    (root / path).write_bytes(originals[path].replace(b'#if HALO_SERVER_BUILD', b'#if 1'))
                    with self.assertRaisesRegex(ValueError, 'dedicated-server source/guard'):
                        bridge.changes(root)
                    (root / path).write_bytes(originals[path])

    def test_identity_uses_the_range_recipe_and_keeps_359(self):
        with mock.patch.dict(os.environ, {'HALOPAD_XBOX_LATEST': '0'}), \
             mock.patch.object(guest, '_latest_source', side_effect=AssertionError('must use reviewed inputs')):
            old = guest.identity('network-policy-v1', REV359)
            new = guest.identity('network-policy-v1', REV410)
        self.assertEqual(new['upstream_renderer_sha256'], old['upstream_renderer_sha256'])
        self.assertEqual(new['upstream_camera_sha256'], old['upstream_camera_sha256'])
        self.assertNotEqual(new['recipe_sha256'], old['recipe_sha256'])
        self.assertNotIn('reviewed', new)

    def test_exact410_limits_and_client_adapt(self):
        checkout = pathlib.Path(os.environ.get('HALOPAD_TEST_ENGINE', guest.ENGINE_CHECKOUT))
        sources = {}
        for path in (bridge.LIMITS, bridge.CLIENT):
            shown = subprocess.run(['git', '-C', str(checkout), 'show', f'{REV410}:{path}'], capture_output=True)
            if shown.returncode:
                self.skipTest('exact OpenCE410 source unavailable; set HALOPAD_TEST_ENGINE')
            sources[path] = shown.stdout
        self.assertIn(bridge.RANGE_REPLACE, bridge.adapt(bridge.LIMITS, sources[bridge.LIMITS]))
        self.assertIn(bridge.RANGE_CLIENT_JOIN_REPLACE, bridge.adapt(bridge.CLIENT, sources[bridge.CLIENT]))

    def test_compiled_macros_follow_the_policy_and_keep_upstream_range(self):
        source = r'''
#include <assert.h>
#include "xg_network_policy.h"
typedef unsigned short word;
#define FALSE 0
POLICY_MODE
static struct xg_network_policy policy;
unsigned int host_halopad_network_announce_v1(unsigned int ours) { return xg_network_policy_announce(&policy, ours); }
unsigned int host_halopad_network_accepts_v1(unsigned int ours, unsigned int theirs) {
    return xg_network_policy_accepts(&policy, ours, theirs);
}
LIMITS
static word network_game_client_join_version;
static unsigned joined(word advertised) {
JOIN
    return network_game_client_join_version;
}
int main(void) {
    assert(HALO_PORT_NETWORK_VERSION_ADVERTISED == 44 && joined(0) == 44 && joined(43) == 43 && joined(45) == 44);
    assert(HALO_PORT_NETWORK_VERSION_PLAYS(43, 0) && HALO_PORT_NETWORK_VERSION_PLAYS(44, 1));
    assert(!HALO_PORT_NETWORK_VERSION_PLAYS(43, 1) && !HALO_PORT_NETWORK_VERSION_PLAYS(45, 0));
    assert(xg_network_policy_set(&policy, 44, 45, 44, 45));
#ifdef HALO_ANDROID
    assert(HALO_PORT_NETWORK_VERSION_ADVERTISED == 45 && joined(0) == 45 && joined(43) == 43);
    assert(HALO_PORT_NETWORK_VERSION_PLAYS(45, 0) && !HALO_PORT_NETWORK_VERSION_PLAYS(45, 1));
#else
    assert(HALO_PORT_NETWORK_VERSION_ADVERTISED == 44 && joined(0) == 44);
    assert(!HALO_PORT_NETWORK_VERSION_PLAYS(45, 0));
#endif
    assert(HALO_PORT_NETWORK_VERSION_PLAYS(43, 0) && !HALO_PORT_NETWORK_VERSION_PLAYS(46, 0));
    return 0;
}
'''
        limits = bridge.adapt(bridge.LIMITS, LIMITS).decode()
        join = bridge.adapt(bridge.CLIENT, bridge.RANGE_CLIENT_JOIN).decode()
        source = source.replace('LIMITS', limits).replace('JOIN', join)
        with tempfile.TemporaryDirectory() as tmp:
            for android in (False, True):
                executable = pathlib.Path(tmp) / str(android)
                built = subprocess.run(['clang', '-x', 'c', '-', '-std=gnu89', '-Wall', '-Wextra', '-Werror',
                                        '-Wno-unused-function', '-fsanitize=address,undefined',
                                        '-I', str(ROOT / 'port/xbox'), '-o', str(executable)],
                                       input=source.replace('POLICY_MODE', '#define HALO_ANDROID 1' if android else ''),
                                       text=True, capture_output=True)
                self.assertEqual(built.returncode, 0, built.stderr)
                ran = subprocess.run([str(executable)], capture_output=True)
                self.assertEqual(ran.returncode, 0, ran.stderr.decode())


if __name__ == '__main__':
    unittest.main()
