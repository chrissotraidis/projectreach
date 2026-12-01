"""Build a private guest with a small, separately identified HaloPad adaptation.

No upstream sources are stored here. A normal build is unmodified. The optional
experiment checks the complete input file, restores it after Ninja (even on a
failed build), and refuses to overwrite concurrent edits. An uncatchable kill
may leave the checkout dirty; prepare.sh deliberately refuses that state.
"""
import argparse
from contextlib import contextmanager
import fcntl
import hashlib
import importlib.util
import json
import os
import pathlib
import shutil
import signal
import subprocess
_border_spec = importlib.util.spec_from_file_location('border_sampling', pathlib.Path(__file__).with_name('border_sampling.py'))
border_sampling = importlib.util.module_from_spec(_border_spec)
_border_spec.loader.exec_module(border_sampling)
_input_spec = importlib.util.spec_from_file_location('profile_input', pathlib.Path(__file__).with_name('profile_input.py'))
profile_input = importlib.util.module_from_spec(_input_spec)
_input_spec.loader.exec_module(profile_input)
_network_spec = importlib.util.spec_from_file_location('network_bridge', pathlib.Path(__file__).with_name('network_bridge.py'))
network_bridge = importlib.util.module_from_spec(_network_spec)
_network_spec.loader.exec_module(network_bridge)
_geometry_spec = importlib.util.spec_from_file_location('static_geometry', pathlib.Path(__file__).with_name('static_geometry.py'))
static_geometry = importlib.util.module_from_spec(_geometry_spec)
_geometry_spec.loader.exec_module(static_geometry)

RENDERER = pathlib.Path('port/linux/src/d3d8_gl.c')
SOURCE_SHA256 = '5c8c132048b1efaa57d322b9c8a0ef65df07c1755df653c0f1a178ce96831cc6'
# Build74 adds desktop-only Mesa Intel flushing; the Android draw path and our
# insertion sites are unchanged. Keep the historical66/73 identity intact.
REVIEWED_RENDERERS = {
    '80d30410c8db28f4008b92f4e012a1b046ece14e':
        'ad03056fbbce7162e044622fdd17ee0b307706c26844ca5605aed803bdb77ab8',
    # Build85 only adds platform_menus_set_active() in halo_ui_pointer_update;
    # every insertion anchor is unchanged and still unique (reviewed 2026-10-04).
    'c3adcfe5bf917922d732f2551341b1ad00977867':
        'ff150104be97062027b6a65939218bff1b10e202f1b65e4a5a7504c12b5dd99d',
    # Build119 (OpenCE, network version 13) changes only the stage binding in
    # bind_textures; border_sampling.LATER_ANCHORS covers it (reviewed 2026-10-05).
    'a38ede078ae9fa934bb1c2447ea701a42c6b718a':
        'af1cec45a1919ccf4b6129ac61c3f28132fd9f97da85cf092a0d3a45cd51aaeb',
    # Build125 (network version 16): co-op and netcode only; this file is unchanged.
    '13c14df95c63156429e96a9694bb9cecd0379228':
        'af1cec45a1919ccf4b6129ac61c3f28132fd9f97da85cf092a0d3a45cd51aaeb',
    # Build206 uses HALO_GLES, cached samplers and asynchronous visibility.
    '8102e711c353068d22d62efe6bf67ebc8a90a22e':
        '693b1aff55e875c07e4c23703e3af134ef40a0e77fe0512ce19e2ba632db07dc',
    # Build208 fixes guest string conversion, voice validation and menu exit;
    # renderer, shader, camera and input sources are byte-identical to 206.
    'f90d95552797039383049c1f8f79a35ddbe98b2d':
        '693b1aff55e875c07e4c23703e3af134ef40a0e77fe0512ce19e2ba632db07dc',
    # Build244: reviewed GLES query lifecycle, HDR presentation and samplers.
    '6ec42856d73e258e5a8c7e9cd19161f46d89d0e4':
        border_sampling.GLES_244_RENDERER_SHA256,
    # Build273 keeps 244's GLES query lifecycle and adaptation sites. Desktop
    # batching changes stay upstream; preserve Android streaming, CE texture
    # state refresh, ASTC support and the read-FBO reset before presentation.
    '7fb941b0b205edb1f7ecbb0aa6c2d7f5b884732d':
        border_sampling.GLES_273_RENDERER_SHA256,
    # Build294's desktop shader cache/pacing leaves the GLES adaptation sites
    # intact; its new browser requires the separately reviewed network bridge.
    '337b05cfdf203e7c3e3d8af0b1b37894c0b5b057':
        border_sampling.GLES_294_RENDERER_SHA256,
    # Build343 retains border/filter/count/present anchors and adds Android
    # resolution selection. Preserve upstream's pooled/static geometry and
    # visibility sequence bookkeeping; reversed depth stays desktop-only.
    'fc9deb0b10eaae1d62caedb0710968b4e77e6e16':
        border_sampling.GLES_343_RENDERER_SHA256,
    # Build359 adds out-of-memory checks, MCC environment shading, a texture
    # binding kept across render-target creation and a draw-framebuffer reset
    # before the first present blit. Every HaloPad anchor is unchanged.
    '1519c65facbb068e44b956da2769198a83a17847':
        border_sampling.GLES_359_RENDERER_SHA256,
    # Build410's renderer and shader are byte-identical to 359's.
    'd3c46cb50f155b17b122c74a477d68d020046fbe':
        border_sampling.GLES_359_RENDERER_SHA256,
}
ENGINE_LOCK = pathlib.Path(__file__).resolve().parents[2] / 'config/xbox-engine.lock.json'
ENGINE_CHECKOUT = pathlib.Path(__file__).resolve().parents[2] / 'ref/xbox-build/vol/engine'


def latest_mode():
    """HALOPAD_XBOX_LATEST=1: the builder's attempt at OpenCE's newest release, which HaloPad has
    not reviewed. Every edit's anchor must still be present exactly once (the checks below), and
    scripts/builder/build.sh stops the update when anything does not apply or build."""
    return os.environ.get('HALOPAD_XBOX_LATEST') == '1'


def _latest_source(revision, path):
    """Read the exact unreviewed revision, only in latest mode."""
    if not latest_mode():
        return None
    shown = subprocess.run(['git', '-C', str(ENGINE_CHECKOUT), 'show', f'{revision}:{path}'], capture_output=True)
    return shown.stdout if shown.returncode == 0 else None


def _latest_hash(revision, path):
    source = _latest_source(revision, path)
    return hashlib.sha256(source).hexdigest() if source is not None else None
ANCHOR = b'\tscale[0] = scale[1] = 1.0f;\n#else\n'
INSERT = b'''\t/* HaloPad private experiment: retain logical layout, scale only targets. */
\t{
\t\tconst char *requested = getenv("HALO_TEST_RENDER_SCALE");
\t\tif (requested && !strcmp(requested, "2"))
\t\t\tscale[0] = scale[1] = 2.0f;
\t}
'''
SCALE_244_ANCHOR = b'\tscale[0] = scale[1] = 1.0f;\n\tscreen_supersampling = 1.0f;\n#else\n'
SCALE_244_INSERT = INSERT + b'\tscreen_supersampling = scale[1];\n'
# Build343 can select the window's native resolution. The native HaloPad
# quality picker supplies an explicit 1/2 scale; keep that choice authoritative
# over copied upstream settings while leaving an unset override to upstream.
SCALE_343_ANCHOR = b'\tif (part <= 0.0f)\n\t\treturn;\n'
SCALE_343_INSERT = b'''\t/* HaloPad's Original/Sharper choice keeps the game's logical size. */
\t{
\t\tconst char *requested = getenv("HALO_TEST_RENDER_SCALE");
\t\tif (requested && (!strcmp(requested, "1") || !strcmp(requested, "2")))
\t\t{
\t\t\tscale[0] = scale[1] = !strcmp(requested, "2") ? 2.0f : 1.0f;
\t\t\tscreen_supersampling = scale[1];
\t\t\treturn;
\t\t}
\t}
'''


def scale_recipe(renderer):
    if border_sampling.is_gles_343_family(renderer):
        return SCALE_343_ANCHOR, SCALE_343_INSERT
    if border_sampling.is_gles_244_family(renderer):
        return SCALE_244_ANCHOR, SCALE_244_INSERT
    return ANCHOR, INSERT
# World-filtering policy follows the reviewed idea in Tyberious's upstream
# PR 35, not its unmerged config/source patch. Keep HUD/point/non-mip paths intact.
FILTER_ANCHOR = b'\tif (xgpu_capabilities.border_clamp)\n'
FILTER_INSERT = b'''\t/* HaloPad opt-in world filtering, independent of target resolution. */
\tif (xgpu_capabilities.anisotropy && !hires && mipmapped &&
\t\tmin_filter != D3DTEXF_POINT && mip_filter != D3DTEXF_NONE)
\t{
\t\tstatic float requested;
\t\tif (!requested)
\t\t{
\t\t\tconst char *value = getenv("HALO_TEST_ANISOTROPY");
\t\t\tGLint maximum = 1;
\t\t\trequested = value && !strcmp(value, "4") ? 4.0f :
\t\t\t\tvalue && !strcmp(value, "16") ? 16.0f : 1.0f;
\t\t\tglGetIntegerv(0x84ff /* GL_MAX_TEXTURE_MAX_ANISOTROPY_EXT */, &maximum);
\t\t\tif (maximum < 1) maximum = 1;
\t\t\tif (requested > maximum) requested = (float)maximum;
\t\t\tplatform_log("HaloPad world filtering: request %s, effective %.0fx (GPU %.0fx)",
\t\t\t\tvalue ? value : "unset", requested, (float)maximum);
\t\t}
\t\tif (requested > 1.0f && (min_filter != D3DTEXF_ANISOTROPIC ||
\t\t\tstate[D3DTSS_MAXANISOTROPY] < requested))
\t\t\tglSamplerParameterf(sampler, GL_TEXTURE_MAX_ANISOTROPY_EXT, requested);
\t}
'''

# Build144 creates immutable samplers from an input key. Apply the optional
# filtering before that key is compared/cached, while hires/mipmapped are in
# scope. Changing a cached sampler would also change other draws using it.
CACHED_FILTER_RENDERERS = {
    'ddf4e9bbeda3d8f3fdf5258cfaa65f8d54122fb25c6e1eecca89beb8a0022aa4',
    '693b1aff55e875c07e4c23703e3af134ef40a0e77fe0512ce19e2ba632db07dc',
}
CACHED_FILTER_ANCHOR = b'\tinputs[10] = hires;\n'
CACHED_FILTER_INSERT = (b'#ifdef HALO_ANDROID\n' + FILTER_INSERT
    .replace(b'min_filter', b'inputs[0]')
    .replace(b'mip_filter', b'inputs[1]')
    .replace(b'state[D3DTSS_MAXANISOTROPY]', b'inputs[8]')
    .replace(b'\t\tglSamplerParameterf(sampler, GL_TEXTURE_MAX_ANISOTROPY_EXT, requested);',
             b'\t\t{ inputs[0] = D3DTEXF_ANISOTROPIC; inputs[8] = (DWORD)requested; }')
    + b'#endif\n')


def filtering_recipe(renderer, revision=None, original=None):
    if border_sampling.is_gles_244_family(renderer):
        return CACHED_FILTER_ANCHOR, CACHED_FILTER_INSERT.replace(
            b'!hires && mipmapped &&', b'!hires && mipmapped && !rendered &&')
    if renderer in CACHED_FILTER_RENDERERS:
        return CACHED_FILTER_ANCHOR, CACHED_FILTER_INSERT
    # In latest mode, unrelated renderer edits must not select the old patch
    # for the new sampler cache. Keep the exact input hash in the identity;
    # recognize only the layout whose key fields this patch understands.
    if latest_mode():
        if original is None:
            original = _latest_source(revision, RENDERER)
        if original is None or hashlib.sha256(original).hexdigest() != renderer:
            raise ValueError('Renderer filtering source differs from its identity')
        if any(marker in original for marker in
               (b'SAMPLER_STATE_WORDS', b'configured_sampler[', CACHED_FILTER_ANCHOR)):
            required = (
                b'static void configure_sampler(int stage, BOOL mipmapped, BOOL hires)\n{\n',
                b'\tinputs[0] = hires ? D3DTEXF_LINEAR : state[D3DTSS_MINFILTER];\n',
                b'\tinputs[1] = hires ? D3DTEXF_LINEAR : mipmapped ? state[D3DTSS_MIPFILTER] : D3DTEXF_NONE;\n',
                b'\tinputs[8] = state[D3DTSS_MAXANISOTROPY];\n',
                CACHED_FILTER_ANCHOR,
                b'\tif (!configured_sampler[stage] || memcmp(configured[stage], inputs, sizeof(inputs)))\n',
                b'\t\tconfigured_sampler[stage] = sampler_get(stage, inputs);\n',
            )
            positions = [original.find(part) for part in required]
            if any(original.count(part) != 1 for part in required) or positions != sorted(positions):
                raise ValueError('Renderer filtering input changed; review the sampler cache layout')
            return CACHED_FILTER_ANCHOR, CACHED_FILTER_INSERT
    return FILTER_ANCHOR, FILTER_INSERT

# Private host-bridge token, never forwarded to a GLES implementation. The
# paired host/backend is required; normal GL_QUERY_RESULT remains boolean.
COUNT_ANCHOR = b'\tglGetQueryObjectuiv(device.queries[index], GL_QUERY_RESULT, &samples);\n#ifdef HALO_ANDROID\n'
COUNT_INSERT = b'''#ifdef HALO_ANDROID
\tglGetQueryObjectuiv(device.queries[index], 0x48504356u /* HaloPad counted bridge v1 */, &samples);
\t{
\t\tfloat area = device.query_area[index];
\t\tif (area > 1.0f) samples = (GLuint)((double)samples / area + 0.5);
\t}
\tif (result) *result = samples;
\treturn S_OK;
#endif
'''
ATOMIC_ANCHOR = b'xgpu_capabilities.atomic_counters = counters > 0;'
ATOMIC_REPLACE = b'xgpu_capabilities.atomic_counters = FALSE; /* paired counted query backend */'

# Build206 consumes only an available query and then caches its result. Keep
# those updates and the nonblocking fallback; the old early return would leave
# visibility_unread set and return zero when the next query is still pending.
ASYNC_COUNT_ANCHOR = b'\t\t\tglGetQueryObjectuiv(device.queries[index], GL_QUERY_RESULT, &samples);\n#ifdef HALO_GLES\n'
ASYNC_COUNT_REPLACE = b'''#ifdef HALO_ANDROID
\t\t\tglGetQueryObjectuiv(device.queries[index], 0x48504356u /* HaloPad counted bridge v1 */, &samples);
\t\t\t{
\t\t\t\tfloat area = device.query_area[index];
\t\t\t\tif (area > 1.0f) samples = (GLuint)((double)samples / area + 0.5);
\t\t\t}
#else
\t\t\tglGetQueryObjectuiv(device.queries[index], GL_QUERY_RESULT, &samples);
#endif
#if defined(HALO_ANDROID)
\t\t\t/* Already counted and normalized by the paired host bridge. */
#elif defined(HALO_GLES)
'''

# Build244 keeps the entire query-read branch inside HALO_GLES. Preserve its
# pending/result lifecycle and replace only the boolean sample conversion.
COUNT_244_ANCHOR = b'''\t\t\tglGetQueryObjectuiv(device.queries[index], GL_QUERY_RESULT, &samples);
\t\t\t/* ES only says whether any sample passed. The game divides the
\t\t\tcount by the test's area (lens flare brightness,
\t\t\trasterizer_lights.c): report more than any test covers. */
\t\t\tif (samples)
\t\t\t\tsamples = VISIBILITY_ALL_SAMPLES;
'''
COUNT_244_REPLACE = (ASYNC_COUNT_REPLACE.split(b'#else\n', 1)[0] +
                     b'#else\n' + COUNT_244_ANCHOR + b'#endif\n')


def counting_recipe(renderer):
    if border_sampling.is_gles_244_family(renderer):
        return COUNT_244_ANCHOR, COUNT_244_REPLACE
    if renderer == border_sampling.GLES_RENDERER_SHA256:
        return ASYNC_COUNT_ANCHOR, ASYNC_COUNT_REPLACE
    return COUNT_ANCHOR, COUNT_INSERT

# ES mip assembly runs inside bind_textures, after the current draw's target
# and raster state were applied. Restore real GL state now, not next draw.
WATER_SAVE_ANCHOR = b'\tstatic GLuint draw_framebuffer;\n'
WATER_SAVE = b'''\tGLint saved_read, saved_draw, saved_scissor;
\tglGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &saved_read);
\tglGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &saved_draw);
\tglGetIntegerv(GL_SCISSOR_TEST, &saved_scissor);
'''
WATER_RESTORE_ANCHOR = b'''\tglBindFramebuffer(GL_FRAMEBUFFER, 0);
\t/* the blit bypasses the cached state, so the next draw must re-apply it */
'''
WATER_RESTORE = b'''\tglBindFramebuffer(GL_READ_FRAMEBUFFER, (GLuint)saved_read);
\tglBindFramebuffer(GL_DRAW_FRAMEBUFFER, (GLuint)saved_draw);
\tif (saved_scissor) glEnable(GL_SCISSOR_TEST);
\telse glDisable(GL_SCISSOR_TEST);
\t/* Preserve the in-progress draw; invalidate cached state for later calls. */
'''
# Resolve a potentially new read FBO before selecting/clearing the drawable.
# framebuffer_get binds GL_FRAMEBUFFER on a cache miss, changing both targets.
PRESENT_READ = b'\t\tglBindFramebuffer(GL_READ_FRAMEBUFFER, framebuffer_get(back_buffer->target.texture, 0));\n'
PRESENT_ANCHOR = b'''\t\tglBindFramebuffer(GL_DRAW_FRAMEBUFFER, 0);
\t\tglDisable(GL_SCISSOR_TEST);
\t\tglColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
\t\tglClearColor(0.0f, 0.0f, 0.0f, 1.0f);
\t\tglClear(GL_COLOR_BUFFER_BIT);
''' + PRESENT_READ
PRESENT_REPLACE = PRESENT_READ + PRESENT_ANCHOR[:-len(PRESENT_READ)]
# Build244 can present HDR through a shader before falling back to a blit.
# Prime the read framebuffer before selecting/clearing the drawable. Keep the
# fallback's read bind: an HDR attempt is allowed to change the read target.
PRESENT_244_ANCHOR = b'\t\ty = (window_height - height) / 2;\n' + PRESENT_ANCHOR[:-len(PRESENT_READ)]
PRESENT_244_REPLACE = (b'\t\ty = (window_height - height) / 2;\n' + PRESENT_READ +
                       PRESENT_ANCHOR[:-len(PRESENT_READ)])


def presentation_recipe(renderer):
    if border_sampling.is_gles_244_family(renderer):
        return PRESENT_244_ANCHOR, PRESENT_244_REPLACE
    return PRESENT_ANCHOR, PRESENT_REPLACE
# Direct first-person camera on iOS: upstream compiles display.direct_camera out of
# Android builds (it is not an Android setting), so the view was drawn from the
# tick-blended camera, one to two ticks (33-66 ms) behind the player's look input.
# player_control_update turns facing every frame on every platform; only the guard
# changes. Vehicles, cinematics and third person keep the blended camera upstream.
CAMERA_SOURCE = pathlib.Path('port/linux/game/render_interpolation.c')
REVIEWED_CAMERA = {
    'c3adcfe5bf917922d732f2551341b1ad00977867':
        'fac7667e391ace1ea83d114797dfdcd749646c42a88963462418deacb7e121de',
    'a38ede078ae9fa934bb1c2447ea701a42c6b718a':
        'fac7667e391ace1ea83d114797dfdcd749646c42a88963462418deacb7e121de',
    '13c14df95c63156429e96a9694bb9cecd0379228':
        'fac7667e391ace1ea83d114797dfdcd749646c42a88963462418deacb7e121de',
    # The direct camera guard is unchanged; newer scripted-camera/pose fixes
    # stay upstream's responsibility and are not altered by this adaptation.
    '8102e711c353068d22d62efe6bf67ebc8a90a22e':
        'c65fa8916f7a40e8c77f7fa4a56138b8402a9ca13e7bb068e09660174ec4d16a',
    'f90d95552797039383049c1f8f79a35ddbe98b2d':
        'c65fa8916f7a40e8c77f7fa4a56138b8402a9ca13e7bb068e09660174ec4d16a',
    '6ec42856d73e258e5a8c7e9cd19161f46d89d0e4':
        'c65fa8916f7a40e8c77f7fa4a56138b8402a9ca13e7bb068e09660174ec4d16a',
    # Build273 leaves the camera and its Android guard unchanged.
    '7fb941b0b205edb1f7ecbb0aa6c2d7f5b884732d':
        'c65fa8916f7a40e8c77f7fa4a56138b8402a9ca13e7bb068e09660174ec4d16a',
    # Build294 leaves the camera and its Android guard unchanged.
    '337b05cfdf203e7c3e3d8af0b1b37894c0b5b057':
        'c65fa8916f7a40e8c77f7fa4a56138b8402a9ca13e7bb068e09660174ec4d16a',
    # Build343 fixes weapon-pose interpolation and drawn nav-marker positions;
    # the direct-camera guard and first-person selection remain unchanged.
    'fc9deb0b10eaae1d62caedb0710968b4e77e6e16':
        'c132ab5846cc0154ea9ae5656a15437d484aef6e5dec04eb7d8c76eb1ff9f9dc',
    # Build359 turns the direct camera by the part of a ridden vehicle's yaw not
    # yet drawn; the Android guard this adaptation removes is unchanged.
    '1519c65facbb068e44b956da2769198a83a17847':
        '46bf0c6b79b60e5fd6b01a2ed66414387272d9930dc5826be32168e29ba04bcb',
    # Build410's render_interpolation.c is byte-identical to 359's.
    'd3c46cb50f155b17b122c74a477d68d020046fbe':
        '46bf0c6b79b60e5fd6b01a2ed66414387272d9930dc5826be32168e29ba04bcb',
}
CAMERA_ANCHOR = b'#ifdef HALO_ANDROID\n\t(void)local_player_index;\n\treturn observer;\n#else\n'
CAMERA_REPLACE = (b'#if 0 /* HaloPad: the view turns the frame the finger moves (display.direct_camera) */\n'
                  b'\t(void)local_player_index;\n\treturn observer;\n#else\n')
# network-policy-v1 is render-camera-v1 plus the network policy bridge.
NETWORK_ADAPTATIONS = ('network-policy-v1',)
CAMERA_ADAPTATIONS = ('render-camera-v1', *NETWORK_ADAPTATIONS)
PRESENT_ADAPTATIONS = ('render-present-v1', *CAMERA_ADAPTATIONS)
INPUT_ADAPTATIONS = ('shared-input-v1', *PRESENT_ADAPTATIONS)
BORDER_ADAPTATIONS = ('render-border-v1', *INPUT_ADAPTATIONS)
QUALITY_ADAPTATIONS = ('render-quality-v1', 'render-visibility-v1', 'render-water-v1', *BORDER_ADAPTATIONS)
COUNTED_ADAPTATIONS = ('render-visibility-v1', 'render-water-v1', *BORDER_ADAPTATIONS)
WATER_ADAPTATIONS = ('render-water-v1', *BORDER_ADAPTATIONS)


def static_geometry_fixed(name, renderer):
    """Build 359's renderer takes upstream's stale static geometry fix (#45) with the
    network policy; earlier builds keep their recorded recipes."""
    return name in NETWORK_ADAPTATIONS and renderer == border_sampling.GLES_359_RENDERER_SHA256


# Builds whose network version range is two macros (network_bridge.ranged_recipe).
RANGED_NETWORK_REVISIONS = ('d3c46cb50f155b17b122c74a477d68d020046fbe',)


def ranged_network(revision):
    if revision in RANGED_NETWORK_REVISIONS:
        return True
    if revision in REVIEWED_RENDERERS:
        return False
    limits = _latest_source(revision, network_bridge.LIMITS)
    return limits is not None and network_bridge.RANGE_PLAYS in limits


def identity(name=None, revision=None):
    name = os.environ.get('HALOPAD_XBOX_GUEST_ADAPTATION', 'none') if name is None else name
    if name == 'none':
        return {'name': 'none'}
    if name not in ('render-scale-v1', *QUALITY_ADAPTATIONS):
        raise ValueError('Unknown HALOPAD_XBOX_GUEST_ADAPTATION')
    if revision is None:
        revision = os.environ.get('XBOX_REV') or json.loads(ENGINE_LOCK.read_text())['revision']
    renderer = REVIEWED_RENDERERS.get(revision) or _latest_hash(revision, RENDERER) or SOURCE_SHA256
    recipe = b''.join(scale_recipe(renderer))
    if name in QUALITY_ADAPTATIONS:
        recipe += b''.join(filtering_recipe(renderer, revision))
    if name in COUNTED_ADAPTATIONS:
        recipe += b''.join(counting_recipe(renderer)) + ATOMIC_ANCHOR + ATOMIC_REPLACE
    if name in WATER_ADAPTATIONS:
        recipe += WATER_SAVE_ANCHOR + WATER_SAVE + WATER_RESTORE_ANCHOR + WATER_RESTORE
    if name in BORDER_ADAPTATIONS:
        recipe += border_sampling.recipe(renderer)
    if name in INPUT_ADAPTATIONS:
        recipe += profile_input.recipe()
    if name in PRESENT_ADAPTATIONS:
        recipe += b''.join(presentation_recipe(renderer))
    result = {'name': name, 'upstream_renderer_sha256': renderer}
    if name in CAMERA_ADAPTATIONS:
        camera = REVIEWED_CAMERA.get(revision) or _latest_hash(revision, CAMERA_SOURCE)
        if not camera:
            raise ValueError('Direct camera is reviewed only for builds 85, 119, 125, 206, 208, 244, 273, 294, 343, 359 and 410; review render_interpolation.c first')
        recipe += CAMERA_ANCHOR + CAMERA_REPLACE
        result['upstream_camera_sha256'] = camera
    if name in NETWORK_ADAPTATIONS and ranged_network(revision):
        recipe += network_bridge.ranged_recipe()
    elif name in NETWORK_ADAPTATIONS:
        recipe += network_bridge.recipe(newer=border_sampling.is_gles_244_family(renderer),
                                        browser=renderer in (border_sampling.GLES_294_RENDERER_SHA256,
                                                             border_sampling.GLES_343_RENDERER_SHA256,
                                                             border_sampling.GLES_359_RENDERER_SHA256),
                                        queued=border_sampling.is_gles_343_family(renderer),
                                        joined=renderer == border_sampling.GLES_359_RENDERER_SHA256)
    if static_geometry_fixed(name, renderer):
        recipe += static_geometry.recipe()
    if revision not in REVIEWED_RENDERERS and latest_mode():
        result['reviewed'] = False
    result['recipe_sha256'] = hashlib.sha256(recipe).hexdigest()
    return result


def adapted_camera(original, revision=None):
    """render_interpolation.c with the direct camera allowed on the Android/iOS guest."""
    expected = identity('render-camera-v1', revision)['upstream_camera_sha256']
    if hashlib.sha256(original).hexdigest() != expected or original.count(CAMERA_ANCHOR) != 1:
        raise ValueError('Camera adaptation input changed; review upstream first')
    return original.replace(CAMERA_ANCHOR, CAMERA_REPLACE)


def adapted_source(original, name='render-scale-v1'):
    expected = identity(name)['upstream_renderer_sha256']
    scale_anchor, scale_insert = scale_recipe(expected)
    filter_anchor, filter_insert = filtering_recipe(expected, original=original) if name in QUALITY_ADAPTATIONS else (None, None)
    if hashlib.sha256(original).hexdigest() != expected or original.count(scale_anchor) != 1:
        raise ValueError('Renderer adaptation input changed; review the new upstream source first')
    if name in QUALITY_ADAPTATIONS and original.count(filter_anchor) != 1:
        raise ValueError('Renderer filtering input changed; review the new upstream source first')
    replacement = (scale_insert + scale_anchor if scale_anchor == SCALE_343_ANCHOR else
                   scale_anchor[:-len(b'#else\n')] + scale_insert + b'#else\n')
    modified = original.replace(scale_anchor, replacement)
    if name in QUALITY_ADAPTATIONS:
        replacement = (filter_anchor + filter_insert if filter_anchor == CACHED_FILTER_ANCHOR
                       else filter_insert + filter_anchor)
        modified = modified.replace(filter_anchor, replacement)
    if name in COUNTED_ADAPTATIONS:
        count_anchor, count_insert = counting_recipe(expected)
        if original.count(count_anchor) != 1 or original.count(ATOMIC_ANCHOR) != 1:
            raise ValueError('Renderer visibility input changed; review upstream first')
        replacement = count_insert + count_anchor if count_anchor == COUNT_ANCHOR else count_insert
        modified = modified.replace(count_anchor, replacement)
        modified = modified.replace(ATOMIC_ANCHOR, ATOMIC_REPLACE)
    if name in WATER_ADAPTATIONS:
        if original.count(WATER_SAVE_ANCHOR) != 1 or original.count(WATER_RESTORE_ANCHOR) != 1:
            raise ValueError('Renderer water input changed; review upstream first')
        modified = modified.replace(WATER_SAVE_ANCHOR, WATER_SAVE_ANCHOR + WATER_SAVE)
        modified = modified.replace(WATER_RESTORE_ANCHOR, WATER_RESTORE)
    if name in BORDER_ADAPTATIONS:
        modified = border_sampling.apply_edits(modified, border_sampling.renderer_edits(expected))
    if name in PRESENT_ADAPTATIONS:
        present_anchor, present_replace = presentation_recipe(expected)
        if original.count(present_anchor) != 1:
            raise ValueError('Renderer presentation input changed; review upstream first')
        modified = modified.replace(present_anchor, present_replace)
    if static_geometry_fixed(name, expected):
        modified = static_geometry.adapt(modified)
    return modified


@contextmanager
def renderer_adaptation(engine, adaptation):
    if adaptation['name'] == 'none':
        yield
        return
    if adaptation != identity(adaptation['name']):
        raise ValueError('Renderer adaptation identity differs from the requested revision/recipe')
    path = engine / RENDERER
    original = path.read_bytes()
    modified = adapted_source(original, adaptation['name'])
    changes = [(path, original, modified)]
    if adaptation['name'] in BORDER_ADAPTATIONS:
        shader_path = engine / border_sampling.SHADER
        shader = shader_path.read_bytes()
        changes.append((shader_path, shader, border_sampling.adapt_shader(
            shader, adaptation['upstream_renderer_sha256'])))
    if adaptation['name'] in INPUT_ADAPTATIONS:
        changes.extend(profile_input.changes(engine))
    if adaptation['name'] in NETWORK_ADAPTATIONS:
        # host_imports.list is also the input bridge's: stack both edits on one file.
        planned = {path: index for index, (path, _, _) in enumerate(changes)}
        for path, original, modified in network_bridge.changes(engine):
            if path in planned:
                prior_path, prior_original, prior_modified = changes[planned[path]]
                changes[planned[path]] = (prior_path, prior_original,
                                          network_bridge.adapt(path.relative_to(engine), prior_modified))
            else:
                changes.append((path, original, modified))
    if adaptation['name'] in CAMERA_ADAPTATIONS:
        camera_path = engine / CAMERA_SOURCE
        camera = camera_path.read_bytes()
        changes.append((camera_path, camera, adapted_camera(camera)))
    try:
        for path, original, modified in changes:
            path.write_bytes(modified)
        yield
    finally:
        changed = []
        for path, original, modified in changes:
            if path.read_bytes() not in (original, modified):
                changed.append(path)
            else:
                # Fresh mtime makes the next unadapted Ninja recompile it.
                path.write_bytes(original)
        if changed:
            raise RuntimeError('Renderer changed during build; preserving it for manual review')


def build(engine, ndk, compiler, out):
    adaptation = identity()  # Reject unknown options before any mutation.
    (engine / 'build').mkdir(exist_ok=True)
    with (engine / 'build/halopad-guest.lock').open('a') as lock:
        fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
        dirty = subprocess.check_output(
            ['git', 'status', '--porcelain', '--untracked-files=no'], cwd=engine, text=True)
        if dirty:
            raise ValueError('Xbox upstream checkout has local edits; preserve them before rebuilding')
        subprocess.run(['python3', 'configure.py', '--release', '--android-ndk', str(ndk),
                        '--android-guest-cc', str(compiler)], cwd=engine, check=True,
                       stdout=subprocess.DEVNULL)
        with renderer_adaptation(engine, adaptation):
            subprocess.run(['ninja', 'build/android/halo_guest.elf'], cwd=engine, check=True)
        out.mkdir(parents=True, exist_ok=True)
        shutil.copyfile(engine / 'build/android/halo_guest.elf', out / 'halo_guest.elf')
        (out / 'guest-adaptation.json').write_text(json.dumps(adaptation, indent=2) + '\n')


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ('engine', 'ndk', 'compiler', 'out'):
        parser.add_argument('--' + name, type=pathlib.Path, required=True)
    args = parser.parse_args()

    def interrupted(signum, frame):
        raise KeyboardInterrupt(f'guest build interrupted by signal {signum}')

    for sig in (signal.SIGTERM, signal.SIGHUP):
        signal.signal(sig, interrupted)
    build(args.engine, args.ndk, args.compiler, args.out)


if __name__ == '__main__':
    main()
