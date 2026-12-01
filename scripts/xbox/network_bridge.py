"""HaloPad network policy v1: OpenCE's network version through two host calls.

OpenCE refuses every host whose network version differs from its own. The app
(port/ios/HaloPadXboxNetworkPolicy.h)
verifies a signed compatibility policy and answers two questions for the guest:
which version to announce, and whether a host's version may be joined. Without a
policy both answers are upstream's exact rule.

Four sites use the number (OpenCE build 157 to 160): the LAN advertisement, the
join check, and the internet lobby's listing and filter. Each edit is anchored on
the exact upstream statement, and any other use of HALO_PORT_NETWORK_VERSION in
code fails the build: a partial bridge could announce one version and filter by
another.

Build244 also counts newer games to explain an empty browser. Its extra check
uses the same policy as the filter, so an accepted game is not hidden first.
Build294 adds browser sorting, labels and a join gate, and separates the
client's rejection explanation. Dedicated-server diagnostics are compiled out
of the Android guest; their exact sources and compile guard are checked below.
Build343 also filters listings before queueing them. Its dedicated-server
auto-update checks the protocol before ending a match; that code is likewise
excluded from the guest, and its exact source is checked separately.
Build359 sends the client's version in its join request, and the host refuses
a direct join whose version differs. The request carries the announced
version, and the host's check uses the same acceptance rule as discovery.
Build410 plays with a range of versions through two macros in
halo_port_limits.h, HALO_PORT_NETWORK_VERSION_ADVERTISED and _PLAYS. The
bridge redefines those two for the guest instead of editing each caller: the
announcement follows the policy, and the policy may widen what plays outside
MCC games, never narrow upstream's range. The join request's fallback carries
the announced version, as in 359. The remaining direct uses are logs, a static
default replaced before every join, and newer/older wording inside branches
that already found the version does not play.
"""
import hashlib
import pathlib
import re

CLIENT = pathlib.Path('source/networking/network_client_manager.c')
SERVER = pathlib.Path('source/networking/network_server_message_handler.c')
LOBBY = pathlib.Path('port/linux/src/p2p_lobby.c')
IMPORTS = pathlib.Path('port/android/host_imports.list')
LIMITS = pathlib.Path('port/linux/include/halo_port_limits.h')
MENU = pathlib.Path('port/linux/game/menu_functions.c')
SERVER_MODE_HEADER = pathlib.Path('port/linux/src/server_mode.h')
NAMES = ('host_halopad_network_announce_v1', 'host_halopad_network_accepts_v1')

CLIENT_ANCHOR = b'\ttheirs = network_game_client_advertised_versions[game_index].version;\n'
CLIENT_INSERT = b'''#ifdef HALO_ANDROID
\t/* HaloPad network policy v1: a host version the app's verified policy
\tlists as compatible is joined like this machine's own. */
\t{
\t\textern unsigned int host_halopad_network_accepts_v1(unsigned int, unsigned int);
\t\tif (host_halopad_network_accepts_v1(ours, theirs))
\t\t\tours = theirs;
\t}
#endif
'''
SERVER_ANCHOR = (b'\t\t\tadvertisement.reserved[HALO_PORT_ADVERTISED_VERSION_OFFSET] = (byte)(HALO_PORT_NETWORK_VERSION & 0xFF);\n'
                 b'\t\t\tadvertisement.reserved[HALO_PORT_ADVERTISED_VERSION_OFFSET + 1] = (byte)(HALO_PORT_NETWORK_VERSION >> 8);\n')
SERVER_REPLACE = b'''#ifdef HALO_ANDROID
\t\t\t/* HaloPad network policy v1: the version the app's policy announces */
\t\t\t{
\t\t\t\textern unsigned int host_halopad_network_announce_v1(unsigned int);
\t\t\t\tunsigned int announced = host_halopad_network_announce_v1(HALO_PORT_NETWORK_VERSION);

\t\t\t\tadvertisement.reserved[HALO_PORT_ADVERTISED_VERSION_OFFSET] = (byte)(announced & 0xFF);
\t\t\t\tadvertisement.reserved[HALO_PORT_ADVERTISED_VERSION_OFFSET + 1] = (byte)(announced >> 8);
\t\t\t}
#else
''' + SERVER_ANCHOR + b'#endif\n'
LOBBY_DEFINE_ANCHOR = b'static int listing_make(unsigned char *bytes, int flags)\n'
LOBBY_DEFINE = b'''/* HaloPad network policy v1 (the app's verified compatibility policy) */
#ifdef HALO_ANDROID
unsigned int host_halopad_network_announce_v1(unsigned int);
unsigned int host_halopad_network_accepts_v1(unsigned int, unsigned int);
#define halopad_network_announced() host_halopad_network_announce_v1(HALO_PORT_NETWORK_VERSION)
#define halopad_network_accepts(version) host_halopad_network_accepts_v1(HALO_PORT_NETWORK_VERSION, (version))
#else
#define halopad_network_announced() (HALO_PORT_NETWORK_VERSION)
#define halopad_network_accepts(version) ((version) == HALO_PORT_NETWORK_VERSION)
#endif

'''
LOBBY_LISTING = (b'\tbytes[size++] = (unsigned char)(HALO_PORT_NETWORK_VERSION >> 8);\n'
                 b'\tbytes[size++] = (unsigned char)HALO_PORT_NETWORK_VERSION;\n')
LOBBY_LISTING_REPLACE = (b'\tbytes[size++] = (unsigned char)(halopad_network_announced() >> 8);\n'
                         b'\tbytes[size++] = (unsigned char)halopad_network_announced();\n')
LOBBY_FILTER = b'listing.version != HALO_PORT_NETWORK_VERSION ||'
LOBBY_FILTER_REPLACE = b'!halopad_network_accepts(listing.version) ||'
LOBBY_NEWER = b'listing.version > HALO_PORT_NETWORK_VERSION && !(listing.flags & _listing_closed)'
LOBBY_NEWER_REPLACE = (b'listing.version > halopad_network_announced() && '
                       b'!halopad_network_accepts(listing.version) && !(listing.flags & _listing_closed)')
IMPORT = b''.join(b'\n' + name.encode() for name in NAMES) + b'\n'

# Build294 keeps listing_make as a wrapper: the helpers must precede the
# token-taking function that now writes the advertised version.
LOBBY_TOKEN_DEFINE = b'static int listing_make_token(unsigned char *bytes, int flags, const unsigned char *token)\n'
LOBBY_INTAKE_DEFINE = b'static int listing_wanted(const unsigned char *payload, int size, int retained, const unsigned char *key_hash)\n'
LOBBY_INTAKE = b'\tif (!listing_read(payload, size, &listing))\n\t\treturn 0;\n\tif (listing.version != HALO_PORT_NETWORK_VERSION)\n'
LOBBY_INTAKE_REPLACE = LOBBY_INTAKE.replace(b'listing.version != HALO_PORT_NETWORK_VERSION',
                                          b'!halopad_network_accepts(listing.version)')
CLIENT_TELL = (b'void network_game_client_tell_version(\n\tunsigned int theirs,\n\tboolean distributed)\n'
               b'{\n\tunsigned int ours = HALO_PORT_NETWORK_VERSION;\n\tchar message[400];\n')
LOBBY_SORT_EDITS = (
    (b'\t\tint other_version = game.network_version != HALO_PORT_NETWORK_VERSION;\n',
     b'\t\tint other_version = !halopad_network_accepts(game.network_version);\n'),
    (b'\t\t\tint before_other = before->network_version != HALO_PORT_NETWORK_VERSION;\n',
     b'\t\t\tint before_other = !halopad_network_accepts(before->network_version);\n'),
)
MENU_DEFINE = b'static void lobby_browser_game_lines(struct p2p_listing const *game, wchar_t *players, wchar_t *rules, short size)\n'
MENU_EDITS = (
    (b'\trules[0] = 0;\n\tif (game->network_version != HALO_PORT_NETWORK_VERSION)\n',
     b'\trules[0] = 0;\n\tif (!halopad_network_accepts(game->network_version))\n'),
    (b'\t\ttext_append_word(rules, size, game->network_version > HALO_PORT_NETWORK_VERSION ?\n',
     b'\t\ttext_append_word(rules, size, game->network_version > halopad_network_announced() ?\n'),
    (b'\t\tother_version = game->network_version != HALO_PORT_NETWORK_VERSION;\n',
     b'\t\tother_version = !halopad_network_accepts(game->network_version);\n'),
    (b'\t\t\tbrowser_word(game->network_version > HALO_PORT_NETWORK_VERSION ? _browser_word_newer : _browser_word_older,\n',
     b'\t\t\tbrowser_word(game->network_version > halopad_network_announced() ? _browser_word_newer : _browser_word_older,\n'),
    (b'\tgame = &lobby_browser.games[index];\n\tif (game->network_version != HALO_PORT_NETWORK_VERSION)\n',
     b'\tgame = &lobby_browser.games[index];\n\tif (!halopad_network_accepts(game->network_version))\n'),
)
# These eight uses only print the actual dedicated-server build in CLI/log/API
# diagnostics. Every one is inside HALO_SERVER_BUILD, which server_mode.h sets
# to zero for HALO_ANDROID. Hash the exact reviewed files, not a server_* glob
# or a count-only exemption: moving a use outside the guard must fail too.
SERVER_ONLY = {
    pathlib.Path('port/linux/game/server_commands.c'): (2, '7e01419aeadf2f1c41182bb765b72aef067f5375a3b80f950c5087c7b5444ee3'),
    pathlib.Path('port/linux/game/server_director.c'): (1, '686d440fc91d11d066ad6bf5d09da5003f6679b41d7b21bd1024e44781ef1b33'),
    pathlib.Path('port/linux/game/server_status.c'): (1, 'ee3885dc1202b0c122e2dd6c80e13b4a67039d11d4ca0e5231cb80071d5d0d8e'),
    pathlib.Path('port/linux/src/server_http.c'): (2, 'b37c6e1c100aae6840c04cde2920754343db960ef2539f43e760fdae3fa4763f'),
    pathlib.Path('port/linux/src/server_mode.c'): (2, 'af057778225a8bd7a12f24b608f7f5bcd8aaea3aa11be62da0ba49f9380d9f43'),
}
SERVER_MODE_SHA256 = 'ea40953710a15a62166310462e28278a4168416bc48f6515bb554faeccaea429'
# Build343: nine uses, including the server's update scheduling decision.
# Every use remains inside HALO_SERVER_BUILD; server_mode.h is unchanged.
SERVER_ONLY_343 = {
    pathlib.Path('port/linux/game/server_commands.c'): (2, '122aa0030ad6f6ddb405a1337fab50713c2f805846a80fae1f97eead0b7b84f6'),
    pathlib.Path('port/linux/game/server_director.c'): (2, '798541aad52f416e4664c1d4199bb239f72377aa51518155eede37f12fcc12c6'),
    pathlib.Path('port/linux/game/server_status.c'): (1, '7ed0c400b77a56cea89ebfe0f6591aeae0d08122c2f428fc92bf647d086e111a'),
    pathlib.Path('port/linux/src/server_http.c'): (2, '31dabc6990900e1a445cb2b2c1bfac20fef92ab4b8a046cd64031466c7a5e031'),
    pathlib.Path('port/linux/src/server_mode.c'): (2, '9695e0679b57429468e9f6e1350bd38657ac8c11e2f350ecb53645d051e03599'),
}
# Build359 adds team switching, vehicle riding and MCC rotation settings to
# three of them. The same uses remain inside HALO_SERVER_BUILD.
SERVER_ONLY_359 = {
    **SERVER_ONLY_343,
    pathlib.Path('port/linux/game/server_commands.c'): (2, '56312b5fbe2fc130c67c77280e6c5dd3c15267874dd4c9ea613460ff1bc48b0e'),
    pathlib.Path('port/linux/game/server_director.c'): (2, 'ce6024a59d18384cb399af6d7d924b00238732aaf1778e1b14b4dfeec5fb1df5'),
    pathlib.Path('port/linux/src/server_http.c'): (2, '353e6feda014f67c51417aef1648fdf8e15f1ba195b6569c768737e2e5ac6cd6'),
}

# Build359's join request agreement: the client states its version, the host
# refuses a direct join that differs.
CLIENT_JOIN = (b'\t\t\t\tjoin_game_request.network_version = HALO_PORT_NETWORK_VERSION;'
               b' /* port: explicit shared agreement */\n')
CLIENT_JOIN_REPLACE = b'''#ifdef HALO_ANDROID
\t\t\t\t{
\t\t\t\t\t/* HaloPad network policy v1: the version the app's policy announces */
\t\t\t\t\textern unsigned int host_halopad_network_announce_v1(unsigned int);
\t\t\t\t\tjoin_game_request.network_version = (word)host_halopad_network_announce_v1(HALO_PORT_NETWORK_VERSION);
\t\t\t\t}
#else
''' + CLIENT_JOIN + b'#endif\n'
SERVER_JOIN_DEFINE = b'#include "mcc_identity.h" /* port: attach MCC content identity to host settings */\n'
SERVER_JOIN_DECLARE = b'''#ifdef HALO_ANDROID
unsigned int host_halopad_network_accepts_v1(unsigned int, unsigned int); /* HaloPad network policy v1 */
#endif
'''
SERVER_JOIN = b'\t\t\tif (join_game_request.network_version != HALO_PORT_NETWORK_VERSION)\n'
SERVER_JOIN_REPLACE = b'''#ifdef HALO_ANDROID
\t\t\t/* HaloPad network policy v1: a joiner the app's verified policy accepts */
\t\t\tif (!host_halopad_network_accepts_v1(HALO_PORT_NETWORK_VERSION, join_game_request.network_version))
#else
''' + SERVER_JOIN + b'#endif\n'

# Historical live sites; 294 also has the exact reviewed cases above.
KNOWN_USES = {CLIENT: 1, SERVER: 2, LOBBY: 3}
TOKEN = re.compile(rb'\bHALO_PORT_NETWORK_VERSION\b')
COMMENT = re.compile(rb'/\*.*?\*/|//[^\n]*', re.S)


def recipe(newer=False, browser=False, queued=False, joined=False):
    if queued and not browser:
        raise ValueError('Queued listing intake requires the browser bridge')
    if joined and not queued:
        raise ValueError('Join request agreement requires the queued browser bridge')
    original = b''.join((CLIENT_ANCHOR, CLIENT_INSERT, SERVER_ANCHOR, SERVER_REPLACE, LOBBY_DEFINE_ANCHOR,
                     LOBBY_DEFINE, LOBBY_LISTING, LOBBY_LISTING_REPLACE, LOBBY_FILTER,
                     LOBBY_FILTER_REPLACE, IMPORT))
    if newer or browser:
        original += LOBBY_NEWER + LOBBY_NEWER_REPLACE
    if browser:
        original += LOBBY_TOKEN_DEFINE + CLIENT_TELL + CLIENT_INSERT + MENU_DEFINE + LOBBY_DEFINE
        original += b''.join(before + after for before, after in (*LOBBY_SORT_EDITS, *MENU_EDITS))
        original += str(SERVER_MODE_HEADER).encode() + SERVER_MODE_SHA256.encode()
        server_only = SERVER_ONLY_359 if joined else SERVER_ONLY_343 if queued else SERVER_ONLY
        original += b''.join(str(path).encode() + str(count).encode() + digest.encode()
                             for path, (count, digest) in sorted(server_only.items()))
    if queued:
        original += LOBBY_INTAKE_DEFINE + LOBBY_INTAKE + LOBBY_INTAKE_REPLACE
    if joined:
        original += (CLIENT_JOIN + CLIENT_JOIN_REPLACE + SERVER_JOIN_DEFINE + SERVER_JOIN_DECLARE +
                     SERVER_JOIN + SERVER_JOIN_REPLACE)
    return original


# Build410: the version range is two macros; their exact upstream definitions.
RANGE_ADVERTISED = b'#define HALO_PORT_NETWORK_VERSION_ADVERTISED HALO_PORT_NETWORK_VERSION\n'
RANGE_PLAYS = (b'#define HALO_PORT_NETWORK_VERSION_PLAYS(theirs, mcc) \\\n'
               b'\t((unsigned int)(theirs) >= ((mcc) ? HALO_PORT_NETWORK_VERSION_OLDEST_MCC : '
               b'HALO_PORT_NETWORK_VERSION_OLDEST) && \\\n'
               b'\t(unsigned int)(theirs) <= HALO_PORT_NETWORK_VERSION)\n')
RANGE_REPLACE = b'''#ifdef HALO_ANDROID
/* HaloPad network policy v1: the version the app's verified policy announces,
and the versions it plays with outside MCC games besides upstream's range */
unsigned int host_halopad_network_announce_v1(unsigned int);
unsigned int host_halopad_network_accepts_v1(unsigned int, unsigned int);
#define HALO_PORT_NETWORK_VERSION_ADVERTISED host_halopad_network_announce_v1(HALO_PORT_NETWORK_VERSION)
''' + RANGE_PLAYS.replace(b'HALO_PORT_NETWORK_VERSION_PLAYS(theirs, mcc)', b'HALOPAD_UPSTREAM_PLAYS(theirs, mcc)') + b'''#define HALO_PORT_NETWORK_VERSION_PLAYS(theirs, mcc) \\
	(HALOPAD_UPSTREAM_PLAYS(theirs, mcc) || \\
	(!(mcc) && host_halopad_network_accepts_v1(HALO_PORT_NETWORK_VERSION, (unsigned int)(theirs))))
#else
''' + RANGE_ADVERTISED + RANGE_PLAYS + b'#endif\n'
RANGE_CLIENT_JOIN = (b'\t\tnetwork_game_client_join_version = advertised && advertised < HALO_PORT_NETWORK_VERSION &&\n'
                     b'\t\t\tHALO_PORT_NETWORK_VERSION_PLAYS(advertised, FALSE) ? advertised : HALO_PORT_NETWORK_VERSION;\n')
RANGE_CLIENT_JOIN_REPLACE = b'''#ifdef HALO_ANDROID
\t\t/* HaloPad network policy v1: else the version the app's policy announces */
\t\tnetwork_game_client_join_version = advertised && advertised < HALO_PORT_NETWORK_VERSION &&
\t\t\tHALO_PORT_NETWORK_VERSION_PLAYS(advertised, FALSE) ? advertised :
\t\t\t(word)HALO_PORT_NETWORK_VERSION_ADVERTISED;
#else
''' + RANGE_CLIENT_JOIN + b'#endif\n'
# Build410 changes server_commands.c's other commands; its two uses (the
# version command and status line) remain inside HALO_SERVER_BUILD.
SERVER_ONLY_410 = {
    **SERVER_ONLY_359,
    pathlib.Path('port/linux/game/server_commands.c'): (2, '0486a1a34a9a4007dc9476ad53d5735aaaa3ae3b356a5ee7db403321c0cce0c3'),
}
# the direct uses left: client 4 (static default, join fallback twice, the
# rejection's wording), server 1 (a log line), lobby 2 (the MCC fallback to
# its own version, the newer-game count), menu 2 (newer/older wording)
RANGE_USES = {CLIENT: 4, SERVER: 1, LOBBY: 2, MENU: 2}
RANGE_OLDEST = re.compile(rb'\bHALO_PORT_NETWORK_VERSION_OLDEST(?:_MCC)?\b')
RANGE_OLDEST_USES = {SERVER: 2}  # the refused join's log line
REDEFINED = re.compile(rb'#[ \t]*(?:define|undef)[ \t]+HALO_PORT_NETWORK_VERSION')


def ranged_recipe():
    return b''.join((RANGE_ADVERTISED, RANGE_PLAYS, RANGE_REPLACE, RANGE_CLIENT_JOIN,
                     RANGE_CLIENT_JOIN_REPLACE, IMPORT,
                     str(SERVER_MODE_HEADER).encode(), SERVER_MODE_SHA256.encode(),
                     *(str(path).encode() + str(count).encode() + digest.encode()
                       for path, (count, digest) in sorted(SERVER_ONLY_410.items()))))


def ranged(engine):
    limits = engine / LIMITS
    return limits.is_file() and RANGE_PLAYS in limits.read_bytes()


def code_uses(source):
    return len(TOKEN.findall(COMMENT.sub(b'', source)))


def check_ranged_uses(engine):
    """Build410: the macros are bridged where they are defined; every direct use is reviewed."""
    unexpected = []
    known = {**RANGE_USES, **{path: count for path, (count, _) in SERVER_ONLY_410.items()}}
    for path, expected in ((SERVER_MODE_HEADER, SERVER_MODE_SHA256),
                           *((path, digest) for path, (_, digest) in SERVER_ONLY_410.items())):
        if not (engine / path).is_file() or hashlib.sha256((engine / path).read_bytes()).hexdigest() != expected:
            unexpected.append(f'{path} (unreviewed dedicated-server source/guard)')
    for folder in ('source', 'port'):
        for path in sorted((engine / folder).rglob('*')):
            if path.suffix not in ('.c', '.h') or not path.is_file():
                continue
            relative = path.relative_to(engine)
            if relative == LIMITS:
                continue
            code = COMMENT.sub(b'', path.read_bytes())
            if REDEFINED.search(code):
                unexpected.append(f'{relative} (redefines a network version macro)')
            count = len(TOKEN.findall(code))
            if count != known.get(relative, 0):
                unexpected.append(f'{relative} ({count})')
            oldest = len(RANGE_OLDEST.findall(code))
            if oldest != RANGE_OLDEST_USES.get(relative, 0):
                unexpected.append(f'{relative} (oldest version {oldest})')
    if unexpected:
        raise ValueError('OpenCE uses its network version in unreviewed places: ' + ', '.join(unexpected) +
                         '; review the network bridge first')


def check_uses(engine):
    """Every use must be bridged or in an exact reviewed server-only source."""
    if ranged(engine):
        check_ranged_uses(engine)
        return
    unexpected = []
    lobby = (engine / LOBBY).read_bytes()
    browser = LOBBY_TOKEN_DEFINE in lobby
    queued = LOBBY_INTAKE_DEFINE in lobby
    joined = CLIENT_JOIN in (engine / CLIENT).read_bytes()
    known = dict(KNOWN_USES)
    if browser:
        known.update({CLIENT: 2, LOBBY: 7 if queued else 6, MENU: 5})
        server_only = SERVER_ONLY_359 if joined else SERVER_ONLY_343 if queued else SERVER_ONLY
        known.update({path: count for path, (count, _) in server_only.items()})
        if joined:
            # the request's version, and the host's check and its log line
            known.update({CLIENT: 3, SERVER: 4})
        for path, expected in ((SERVER_MODE_HEADER, SERVER_MODE_SHA256),
                               *((path, digest) for path, (_, digest) in server_only.items())):
            if not (engine / path).is_file() or hashlib.sha256((engine / path).read_bytes()).hexdigest() != expected:
                unexpected.append(f'{path} (unreviewed dedicated-server source/guard)')
    for folder in ('source', 'port'):
        for path in sorted((engine / folder).rglob('*')):
            if path.suffix not in ('.c', '.h') or not path.is_file():
                continue
            relative = path.relative_to(engine)
            if relative == LIMITS:
                continue
            source = path.read_bytes()
            count = code_uses(source)
            expected = known.get(relative, 0)
            if not browser and relative == LOBBY and source.count(LOBBY_NEWER) == 1:
                expected += 1
            if count != expected:
                unexpected.append(f'{relative} ({count})')
    if unexpected:
        raise ValueError('OpenCE uses its network version in unreviewed places: ' + ', '.join(unexpected) +
                         '; review the network bridge first')


def _replace(original, anchor, replacement, what):
    if original.count(anchor) != 1:
        raise ValueError(f'Network bridge anchor changed ({what}); review upstream first')
    return original.replace(anchor, replacement)


def adapt(path, original):
    if path == IMPORTS:
        if any(name.encode() in original for name in NAMES):
            raise ValueError('Upstream already declares a HaloPad network import; review upstream first')
        return original + IMPORT
    if path == LIMITS:
        result = _replace(original, RANGE_ADVERTISED, b'', 'advertised version')
        return _replace(result, RANGE_PLAYS, RANGE_REPLACE, 'version range')
    if path == CLIENT:
        if RANGE_CLIENT_JOIN in original:
            return _replace(original, RANGE_CLIENT_JOIN, RANGE_CLIENT_JOIN_REPLACE, 'join request version')
        result = _replace(original, CLIENT_ANCHOR, CLIENT_ANCHOR + CLIENT_INSERT, 'join check')
        if code_uses(original) >= 2:
            result = _replace(result, CLIENT_TELL, CLIENT_TELL + CLIENT_INSERT, 'join rejection explanation')
        if CLIENT_JOIN in original:
            result = _replace(result, CLIENT_JOIN, CLIENT_JOIN_REPLACE, 'join request version')
        return result
    if path == SERVER:
        result = _replace(original, SERVER_ANCHOR, SERVER_REPLACE, 'LAN advertisement')
        if code_uses(original) == 4:
            result = _replace(result, SERVER_JOIN_DEFINE, SERVER_JOIN_DEFINE + SERVER_JOIN_DECLARE,
                              'join admission helper')
            result = _replace(result, SERVER_JOIN, SERVER_JOIN_REPLACE, 'join admission check')
        return result
    if path == LOBBY:
        browser = LOBBY_TOKEN_DEFINE in original
        define = LOBBY_TOKEN_DEFINE if browser else LOBBY_DEFINE_ANCHOR
        result = _replace(original, define, LOBBY_DEFINE + define, 'lobby helpers')
        result = _replace(result, LOBBY_LISTING, LOBBY_LISTING_REPLACE, 'lobby listing')
        if browser or LOBBY_NEWER in result:
            result = _replace(result, LOBBY_NEWER, LOBBY_NEWER_REPLACE, 'newer-game count')
        result = _replace(result, LOBBY_FILTER, LOBBY_FILTER_REPLACE, 'lobby filter')
        if LOBBY_INTAKE_DEFINE in original:
            result = _replace(result, LOBBY_INTAKE, LOBBY_INTAKE_REPLACE, 'lobby queue intake')
        if browser:
            for before, after in LOBBY_SORT_EDITS:
                result = _replace(result, before, after, 'lobby compatibility sort')
        return result
    if path == MENU:
        result = _replace(original, MENU_DEFINE, LOBBY_DEFINE + MENU_DEFINE, 'browser helpers')
        for before, after in MENU_EDITS:
            result = _replace(result, before, after, 'browser compatibility display/join')
        return result
    raise ValueError(f'not a network bridge source: {path}')


def changes(engine):
    check_uses(engine)
    result = []
    if ranged(engine):
        for path in (LIMITS, CLIENT, IMPORTS):
            original = (engine / path).read_bytes()
            result.append((engine / path, original, adapt(path, original)))
        return result
    browser = LOBBY_TOKEN_DEFINE in (engine / LOBBY).read_bytes()
    for path in (CLIENT, SERVER, LOBBY, IMPORTS, *((MENU,) if browser else ())):
        original = (engine / path).read_bytes()
        result.append((engine / path, original, adapt(path, original)))
    return result
