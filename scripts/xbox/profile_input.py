"""Guarded, read-only input-context bridge for the private paired guest/host."""
import hashlib
import os
import pathlib

INPUT = pathlib.Path('source/input/input_xbox.c')
IMPORTS = pathlib.Path('port/android/host_imports.list')
HASHES = {
    INPUT: 'c923599871b14b6f2ba05e3ee5c5412e61147ae09c063d4d975259ba91309c8b',
    IMPORTS: 'd0e34312ca324e6fda257f9844eba6b460938fff787c90e0c3d5ec210c81e4f0',
}
# Later reviewed inputs. Kept out of HASHES so historical recipe identities stay
# byte-identical. Build85 adds host_sdl_scancode_name/_from_name only (2026-10-04).
REVIEWED = {
    IMPORTS: {'3ce5174d36d3c4e26d5a21005de093fc76de583b732aaf4adf6783de57bb7c6e',
              'bf3d4b4b7848033166e86d85c73cd410fc14623e0ed6c88ef8e50929a6b4a218',
              # Build244 adds host_sdl_show_message_box; input context is unchanged.
              '74535ea7db0610773c0e3470a61b7cf4225d8881807eb5ffb643c8d91bd33503',
              # Build294 adds host_https_get; input context remains unchanged.
              '7b87537be69b4374c940c32409366f49cb6fe6b126abca04508644bc3bb61d56',
              # Build343 adds text input, browser, render policy and Android
              # overlay-device imports; HaloPad implements each on its hosts.
              'f373b1ba6fc340334bb423f539135cf4e86840d14848786ae3208bdeb6ff1db2',
              # Build359 adds the MCC tag-memory reservation imports.
              '36634569b466f20f7b5639246d22a54c31eca1734f8f4cfb24dd7234ecec418f',
              # Build410 adds MCC hashing and Steam Workshop imports; HaloPad's
              # hosts answer them as OpenCE's non-Android builds do.
              'f204c1ea972879ccf63d4d2f2367cafa928a4f2af855dbab5512a4d33a1d73f4'},
    # Build206 only defers the key-repeat clock read until the key is down;
    # input_frame_begin and the preference fields consumed below are unchanged.
    INPUT: {'67177fe1b16ba8e0962afd3423bd705ea6f306a6555c8ab56d3371daeaef5313',
            # Build343 replaces fixed stick dead zones with per-stick settings.
            # The frame-begin hook and controller preference layout are unchanged.
            '9094fd2dff82ae4f4fbb8a837d0aaa6edb80c14046c96cd09652eb67cd88aaf7'},
}
ANCHOR = b'void input_frame_begin(\n\tvoid)\n{\n'
HEADERS = b'#include "interface/player_ui.h"\n'
INSERT = b'''#ifdef HALO_ANDROID
    /* HaloPad input context v1: scalar values, no guest memory offsets. */
    {
        extern void host_halopad_input_context_v1(unsigned int, unsigned int, unsigned int, unsigned int);
        struct game_input_preferences preferences;
        unsigned int low = 0, high = 0;
        unsigned int i;
        input_abstraction_get_local_player_preferences(0, &preferences);
        for (i = 0; i < 12; i++) {
            unsigned int value = preferences.game_control_to_xbox_buttons[i];
            /* Preserve invalidity rather than truncate an unknown enum. */
            if (value > 15) { low = high = 0; break; }
            if (i < 8) low |= value << (i * 4);
            else high |= value << ((i - 8) * 4);
        }
        host_halopad_input_context_v1(ui_widgets_active() ? 1u : 0u,
            low, high, (unsigned int)preferences.joystick_controls);
    }
#endif
'''
IMPORT = b'\nhost_halopad_input_context_v1\n'


def recipe():
    return str(sorted((str(p), h) for p, h in HASHES.items())).encode() + ANCHOR + HEADERS + INSERT + IMPORT


def adapt(path, original):
    digest = hashlib.sha256(original).hexdigest()
    latest = os.environ.get('HALOPAD_XBOX_LATEST') == '1'   # OpenCE's newest release: anchors decide
    if digest != HASHES[path] and digest not in REVIEWED.get(path, ()) and not latest:
        raise ValueError('Input bridge source changed; review upstream first')
    if path == IMPORTS:
        return original + IMPORT
    if original.count(ANCHOR) != 1 or original.count(HEADERS) != 1:
        raise ValueError('Input bridge anchors changed; review upstream first')
    return original.replace(HEADERS, HEADERS + b'#include "interface/ui_widget.h"\n').replace(ANCHOR, ANCHOR + INSERT)


def changes(engine):
    result = []
    for path in HASHES:
        original = (engine / path).read_bytes()
        result.append((engine / path, original, adapt(path, original)))
    return result
