/*
 * port/halo2/h2_apple_window.m: HaloPad's UIKit + Metal + GameController host
 * for Halo 2 (Mac Catalyst, iPad Simulator, iPhone Simulator, and iOS devices).
 *
 * Implements:
 *   - h2_ios_make_view / h2_ios_view_resized / h2_ios_start / h2_ios_frames_presented
 *   - port_window_library_backend: receives off-screen BGRA8 frames from Halo 2's
 *     Vulkan (MoltenVK) or CPU renderer and presents them onto HaloPad's CAMetalLayer
 *     with aspect-preserving letterboxing (zero SDL2 dependency!).
 *   - GameController + HPOverlay touch input -> port_gamepad_set_state (4 slots)
 *   - Keyboard & mouse input -> port_window_on_key / button / motion / wheel
 *   - Dedicated game thread running AOT-translated Halo 2 on a stack inside h2_guest_base
 */
#import <UIKit/UIKit.h>
#import <QuartzCore/CAMetalLayer.h>
#import <Metal/Metal.h>
#import <GameController/GameController.h>
#import <CoreHaptics/CoreHaptics.h>
#include <math.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "h2_ios.h"
#include "window_backend.h"
#include "host_input.h"

extern uint64_t h2_guest_base;
extern int h2_memory_initialize(void);
extern int h2_load_guest_data(const char *elf_path, uint32_t *ctors_start, uint32_t *ctors_end, uint32_t *entry_main);
extern uint64_t h2_call(uint32_t fn, uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3, uint64_t a4, uint64_t a5);
extern uint64_t h2_call_on(uintptr_t stack_top, uint32_t fn, uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3);
extern void h2_logf(const char *fmt, ...);
extern void port_mac_metal_inline(void) __attribute__((weak));

typedef void (*h2_ctor_fn)(void);
extern h2_ctor_fn h2_first_start[] __asm__("section$start$__DATA$h2_first");
extern h2_ctor_fn h2_first_end[]   __asm__("section$end$__DATA$h2_first");
extern h2_ctor_fn h2_ctors_start[] __asm__("section$start$__DATA$h2_ctors");
extern h2_ctor_fn h2_ctors_end[]   __asm__("section$end$__DATA$h2_ctors");

/* ---- CAMetalLayer view ---- */

@interface H2MetalView : UIView
@end

@implementation H2MetalView
+ (Class)layerClass { return CAMetalLayer.class; }
@end

static H2MetalView *g_view;
static CAMetalLayer *g_layer;
static id<MTLDevice> g_device;
static id<MTLCommandQueue> g_queue;
static id<MTLRenderPipelineState> g_pipeline;
#define H2_TEX_RING 3
static id<MTLTexture> g_textures[H2_TEX_RING];
static dispatch_semaphore_t g_tex_sem;
static unsigned g_tex_slot;
static unsigned g_tex_w, g_tex_h;
static pthread_mutex_t g_metal_lock = PTHREAD_MUTEX_INITIALIZER;
static atomic_int g_frames_presented;
static atomic_int g_backgrounded;
static atomic_int g_widescreen = 1;
static atomic_int g_fill_screen = 0;
static atomic_uint g_view_w = 1280;
static atomic_uint g_view_h = 720;
static pthread_mutex_t g_bg_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t g_bg_cond = PTHREAD_COND_INITIALIZER;
extern void h2_audio_set_paused(int paused) __attribute__((weak));

static NSString *const kBlitShader = @
"#include <metal_stdlib>\n"
"using namespace metal;\n"
"struct VSOut { float4 pos [[position]]; float2 uv; };\n"
"vertex VSOut h2_vs(uint vid [[vertex_id]], constant float4 &rect [[buffer(0)]]) {\n"
"    const float2 corners[4] = { {0,0}, {1,0}, {0,1}, {1,1} };\n"
"    float2 c = corners[vid];\n"
"    VSOut o;\n"
"    o.pos = float4(rect.x + c.x * rect.z, rect.y - c.y * rect.w, 0.0, 1.0);\n"
"    o.uv = c;\n"
"    return o;\n"
"}\n"
"fragment float4 h2_fs(VSOut in [[stage_in]], texture2d<float> tex [[texture(0)]]) {\n"
"    constexpr sampler s(mag_filter::linear, min_filter::linear);\n"
"    float4 c = tex.sample(s, in.uv);\n"
"    return float4(c.rgb, 1.0);\n"
"}\n";

static int metal_setup(void)
{
	if (g_pipeline)
		return 1;
	if (!g_device)
		g_device = MTLCreateSystemDefaultDevice();
	if (!g_device)
		return 0;
	if (g_layer)
	{
		g_layer.device = g_device;
		g_layer.pixelFormat = MTLPixelFormatBGRA8Unorm;
		g_layer.framebufferOnly = YES;
		g_layer.maximumDrawableCount = 3;
#if TARGET_OS_MACCATALYST
		g_layer.displaySyncEnabled = NO;
#endif
	}
	g_queue = [g_device newCommandQueue];
	NSError *err = nil;
	id<MTLLibrary> lib = [g_device newLibraryWithSource:kBlitShader options:nil error:&err];
	if (!lib)
	{
		h2_logf("Metal blit shader failed: %s", err.localizedDescription.UTF8String);
		return 0;
	}
	MTLRenderPipelineDescriptor *desc = [MTLRenderPipelineDescriptor new];
	desc.vertexFunction = [lib newFunctionWithName:@"h2_vs"];
	desc.fragmentFunction = [lib newFunctionWithName:@"h2_fs"];
	desc.colorAttachments[0].pixelFormat = MTLPixelFormatBGRA8Unorm;
	g_pipeline = [g_device newRenderPipelineStateWithDescriptor:desc error:&err];
	if (!g_pipeline)
	{
		h2_logf("Metal blit pipeline failed: %s", err.localizedDescription.UTF8String);
		return 0;
	}
	if (!g_tex_sem)
		g_tex_sem = dispatch_semaphore_create(H2_TEX_RING);
	return 1;
}

static FILE *g_vid_cap;
static int g_vid_cap_checked;

static void capture_video_if_requested(const unsigned char *pixels, unsigned w, unsigned h, unsigned pitch)
{
	if (!g_vid_cap_checked)
	{
		g_vid_cap_checked = 1;
		const char *path = getenv("H2_VIDEO_CAPTURE");
		if (path && *path)
		{
			g_vid_cap = fopen(path, "wb");
			if (g_vid_cap)
			{
				setvbuf(g_vid_cap, NULL, _IOFBF, 1024 * 1024);
				h2_logf("VIDEO_CAPTURE_START path=%s", path);
			}
		}
	}
	if (!g_vid_cap)
		return;
	struct { uint64_t pts_ns; uint32_t w, h; } hdr = {
		clock_gettime_nsec_np(CLOCK_MONOTONIC), w, h
	};
	fwrite(&hdr, sizeof(hdr), 1, g_vid_cap);
	size_t row_bytes = (size_t)w * 4;
	if (pitch == row_bytes)
		fwrite(pixels, 1, row_bytes * h, g_vid_cap);
	else
		for (unsigned y = 0; y < h; y++)
			fwrite(pixels + (size_t)y * pitch, 1, row_bytes, g_vid_cap);
}

static void dump_ppm_if_requested(const unsigned char *pixels, unsigned w, unsigned h, unsigned pitch)
{
	const char *path = getenv("H2_FRAME_DUMP");
	if (!path || !*path)
		return;
	int count = atomic_load(&g_frames_presented);
	const char *every_s = getenv("H2_FRAME_DUMP_EVERY");
	int every = every_s && atoi(every_s) > 0 ? atoi(every_s) : 30;
	if (count != 1 && (count % every) != 0)
		return;
	char tmp[1024];
	snprintf(tmp, sizeof(tmp), "%s.tmp", path);
	FILE *f = fopen(tmp, "wb");
	if (!f) return;
	fprintf(f, "P6\n%u %u\n255\n", w, h);
	unsigned char *row = malloc(w * 3);
	if (row)
	{
		for (unsigned y = 0; y < h; y++)
		{
			const unsigned char *src = pixels + (size_t)y * pitch;
			for (unsigned x = 0; x < w; x++)
			{
				row[x * 3 + 0] = src[x * 4 + 2]; /* R */
				row[x * 3 + 1] = src[x * 4 + 1]; /* G */
				row[x * 3 + 2] = src[x * 4 + 0]; /* B */
			}
			fwrite(row, 1, w * 3, f);
		}
		free(row);
	}
	fclose(f);
	rename(tmp, path);
}

UIView *h2_ios_make_view(CGRect frame)
{
	H2MetalView *v = [[H2MetalView alloc] initWithFrame:frame];
	v.backgroundColor = UIColor.blackColor;
	v.contentScaleFactor = UIScreen.mainScreen.scale;
	g_view = v;
	g_layer = (CAMetalLayer *)v.layer;
	g_layer.contentsScale = v.contentScaleFactor;
	CGFloat w = frame.size.width * v.contentScaleFactor;
	CGFloat h = frame.size.height * v.contentScaleFactor;
	if (w >= 1 && h >= 1)
	{
		g_layer.drawableSize = CGSizeMake(w, h);
		atomic_store(&g_view_w, (unsigned)w);
		atomic_store(&g_view_h, (unsigned)h);
	}
	return v;
}

void h2_ios_view_resized(void)
{
	if (!g_view || !g_layer)
		return;
	CGFloat scale = g_view.window.screen.scale ?: UIScreen.mainScreen.scale;
	CGFloat w = g_view.bounds.size.width * scale;
	CGFloat h = g_view.bounds.size.height * scale;
	if (w >= 1 && h >= 1)
	{
		g_layer.contentsScale = scale;
		g_layer.drawableSize = CGSizeMake(w, h);
		atomic_store(&g_view_w, (unsigned)w);
		atomic_store(&g_view_h, (unsigned)h);
	}
}

int h2_ios_frames_presented(void)
{
	return atomic_load(&g_frames_presented);
}

enum h2_ev_kind { EV_KEY = 1, EV_BTN, EV_MOTION, EV_WHEEL, EV_FOCUS };
static void push_ev(int kind, int a, int b);
static void h2_update_rumble_all(void);

void h2_ios_set_backgrounded(int backgrounded)
{
	int bg = backgrounded ? 1 : 0;
	atomic_store(&g_backgrounded, bg);
	port_gamepad_away(bg ? 0xfu : 0u);
	push_ev(EV_FOCUS, bg ? 0 : 1, 0);
	if (bg)
		h2_update_rumble_all();
	if (h2_audio_set_paused)
		h2_audio_set_paused(bg);
	if (!bg)
	{
		pthread_mutex_lock(&g_bg_lock);
		pthread_cond_broadcast(&g_bg_cond);
		pthread_mutex_unlock(&g_bg_lock);
	}
}

void h2_ios_set_widescreen(int enabled)
{
	atomic_store(&g_widescreen, enabled ? 1 : 0);
}

void h2_ios_set_fill_screen(int fill)
{
	atomic_store(&g_fill_screen, fill ? 1 : 0);
}

/* ---- Input queue (UIKit/GameController/HPOverlay -> Halo 2 game thread) ---- */

struct h2_ev { int kind; int a, b; };
#define EV_CAP 512
static struct h2_ev g_evs[EV_CAP];
static unsigned g_ev_head, g_ev_tail;
static pthread_mutex_t g_input_lock = PTHREAD_MUTEX_INITIALIZER;
static struct h2_touch_state g_touch;
static int g_touch_active;
static float g_look_acc_x, g_look_acc_y;
static int g_gamepad_claimed[4];

static void push_ev(int kind, int a, int b)
{
	pthread_mutex_lock(&g_input_lock);
	unsigned next = (g_ev_head + 1) % EV_CAP;
	if (next != g_ev_tail)
	{
		g_evs[g_ev_head] = (struct h2_ev){ kind, a, b };
		g_ev_head = next;
	}
	pthread_mutex_unlock(&g_input_lock);
}

void h2_ios_key_event(uint32_t hid_usage, int pressed)
{
	push_ev(EV_KEY, (int)hid_usage, pressed ? 1 : 0);
}

void h2_ios_mouse_button(int button, int pressed)
{
	push_ev(EV_BTN, button, pressed ? 1 : 0);
}

void h2_ios_mouse_wheel(int delta)
{
	push_ev(EV_WHEEL, delta, 0);
}

void h2_ios_add_look(float dx, float dy)
{
	/* Preserve sub-pixel fractions across 120 Hz ProMotion touch-drag frames so
	   slow precision aiming never rounds small deltas to zero. */
	pthread_mutex_lock(&g_input_lock);
	g_look_acc_x += dx;
	g_look_acc_y += dy;
	int ix = (int)truncf(g_look_acc_x);
	int iy = (int)truncf(g_look_acc_y);
	g_look_acc_x -= (float)ix;
	g_look_acc_y -= (float)iy;
	if (ix || iy)
	{
		unsigned next = (g_ev_head + 1) % EV_CAP;
		if (next != g_ev_tail)
		{
			g_evs[g_ev_head] = (struct h2_ev){ EV_MOTION, ix, iy };
			g_ev_head = next;
		}
	}
	pthread_mutex_unlock(&g_input_lock);
}

void h2_ios_set_touch_state(const struct h2_touch_state *state)
{
	if (!state) return;
	pthread_mutex_lock(&g_input_lock);
	g_touch = *state;
	g_touch_active = 1;
	pthread_mutex_unlock(&g_input_lock);
}

void h2_ios_clear_touch_state(void)
{
	pthread_mutex_lock(&g_input_lock);
	memset(&g_touch, 0, sizeof(g_touch));
	g_touch_active = 0;
	g_look_acc_x = 0.0f;
	g_look_acc_y = 0.0f;
	pthread_mutex_unlock(&g_input_lock);
}

int h2_ios_controller_connected(void)
{
	for (GCController *c in GCController.controllers)
		if (c.extendedGamepad)
			return 1;
	return 0;
}

static short clamp_axis(float v)
{
	if (v > 1.0f) v = 1.0f;
	if (v < -1.0f) v = -1.0f;
	int iv = (int)lroundf(v * 32767.0f);
	if (iv > 32767) iv = 32767;
	if (iv < -32768) iv = -32768;
	return (short)iv;
}

static unsigned char clamp_trigger(float v)
{
	if (v < 0.0f) v = 0.0f;
	if (v > 1.0f) v = 1.0f;
	return (unsigned char)lroundf(v * 255.0f);
}

static void fill_from_gc(GCExtendedGamepad *gp, unsigned short *buttons, unsigned char analog[8],
	float *lx, float *ly, float *rx, float *ry)
{
	if (gp.dpad.up.pressed) *buttons |= (1u << 0);
	if (gp.dpad.down.pressed) *buttons |= (1u << 1);
	if (gp.dpad.left.pressed) *buttons |= (1u << 2);
	if (gp.dpad.right.pressed) *buttons |= (1u << 3);
	if (gp.buttonMenu.pressed) *buttons |= (1u << 4);
	if (gp.buttonOptions.pressed) *buttons |= (1u << 5);
	if (gp.leftThumbstickButton.pressed) *buttons |= (1u << 6);
	if (gp.rightThumbstickButton.pressed) *buttons |= (1u << 7);
	if (gp.buttonA.pressed) analog[0] = 255;
	if (gp.buttonB.pressed) analog[1] = 255;
	if (gp.buttonX.pressed) analog[2] = 255;
	if (gp.buttonY.pressed) analog[3] = 255;
	if (gp.rightShoulder.pressed) analog[4] = 255;
	if (gp.leftShoulder.pressed) analog[5] = 255;
	analog[6] = clamp_trigger(gp.leftTrigger.value);
	analog[7] = clamp_trigger(gp.rightTrigger.value);
	*lx = gp.leftThumbstick.xAxis.value;
	*ly = gp.leftThumbstick.yAxis.value;
	*rx = gp.rightThumbstick.xAxis.value;
	*ry = gp.rightThumbstick.yAxis.value;
}

/* ---- CoreHaptics dual-motor controller rumble (ports 0-3) ---- */

struct h2_rumble_slot {
	__strong GCController *controller;
	__strong CHHapticEngine *left_engine;
	__strong CHHapticEngine *right_engine;
	__strong id<CHHapticAdvancedPatternPlayer> left_player;
	__strong id<CHHapticAdvancedPatternPlayer> right_player;
	int left_playing, right_playing;
	unsigned short last_left, last_right;
	uint64_t last_ms;
};
static struct h2_rumble_slot g_rumble[4];
static pthread_mutex_t g_rumble_lock = PTHREAD_MUTEX_INITIALIZER;

static uint64_t h2_monotonic_ms(void)
{
	return clock_gettime_nsec_np(CLOCK_MONOTONIC) / 1000000ull;
}

static void h2_rumble_stop_slot_locked(int port)
{
	struct h2_rumble_slot *s = &g_rumble[port];
	@try {
		if (s->left_player && s->left_playing)
			[s->left_player stopAtTime:CHHapticTimeImmediate error:nil];
		if (s->right_player && s->right_playing)
			[s->right_player stopAtTime:CHHapticTimeImmediate error:nil];
	} @catch (NSException *ex) { (void)ex; }
	s->left_playing = s->right_playing = 0;
	s->last_left = s->last_right = 0;
}

static void h2_rumble_teardown_engines_locked(int port)
{
	h2_rumble_stop_slot_locked(port);
	struct h2_rumble_slot *s = &g_rumble[port];
	@try {
		if (s->left_engine) [s->left_engine stopWithCompletionHandler:nil];
		if (s->right_engine && s->right_engine != s->left_engine) [s->right_engine stopWithCompletionHandler:nil];
	} @catch (NSException *ex) { (void)ex; }
	s->left_player = nil;
	s->right_player = nil;
	s->left_engine = nil;
	s->right_engine = nil;
}

static void h2_rumble_release_slot_locked(int port)
{
	h2_rumble_teardown_engines_locked(port);
	g_rumble[port].controller = nil;
}

static void h2_rumble_drive_motor(GCController *c, GCHapticsLocality locality,
	CHHapticEngine *__strong *eng, id<CHHapticAdvancedPatternPlayer> __strong *ply,
	int *playing, float intensity, float sharpness)
{
	if (!c || !c.haptics || ![CHHapticEngine class])
		return;
	@try {
		if (intensity <= 0.01f)
		{
			if (*ply && *playing)
			{
				NSError *stopErr = nil;
				[*ply stopAtTime:CHHapticTimeImmediate error:&stopErr];
				*playing = 0;
				if (stopErr)
				{
					*ply = nil;
					*eng = nil;
				}
			}
			return;
		}
		if (!*eng)
		{
			CHHapticEngine *e = [c.haptics createEngineWithLocality:locality];
			if (!e)
				e = [c.haptics createEngineWithLocality:GCHapticsLocalityDefault];
			if (!e)
				return;
			e.autoShutdownEnabled = YES;
			NSError *err = nil;
			[e startAndReturnError:&err];
			if (err)
				return;
			CHHapticEventParameter *pInt = [[CHHapticEventParameter alloc] initWithParameterID:CHHapticEventParameterIDHapticIntensity value:1.0f];
			CHHapticEventParameter *pShp = [[CHHapticEventParameter alloc] initWithParameterID:CHHapticEventParameterIDHapticSharpness value:sharpness];
			CHHapticEvent *ev = [[CHHapticEvent alloc] initWithEventType:CHHapticEventTypeHapticContinuous
				parameters:@[pInt, pShp] relativeTime:0 duration:1.0];
			CHHapticPattern *pat = [[CHHapticPattern alloc] initWithEvents:@[ev] parameters:@[] error:&err];
			if (!pat || err)
				return;
			id<CHHapticAdvancedPatternPlayer> player = [e createAdvancedPlayerWithPattern:pat error:&err];
			if (!player || err)
				return;
			player.loopEnabled = YES;
			*eng = e;
			*ply = player;
		}
		NSError *err = nil;
		CHHapticDynamicParameter *dyn = [[CHHapticDynamicParameter alloc]
			initWithParameterID:CHHapticDynamicParameterIDHapticIntensityControl
			value:fminf(1.0f, intensity) relativeTime:0];
		[*ply sendParameters:@[dyn] atTime:CHHapticTimeImmediate error:&err];
		if (err)
		{
			/* Engine was invalidated (e.g. backgrounding or haptics server reset); recreate next tick. */
			*ply = nil;
			*eng = nil;
			*playing = 0;
			return;
		}
		if (!*playing)
		{
			NSError *startErr = nil;
			[*eng startAndReturnError:&startErr];
			if (!startErr)
				[*ply startAtTime:CHHapticTimeImmediate error:&startErr];
			if (startErr)
			{
				*ply = nil;
				*eng = nil;
				*playing = 0;
			}
			else
			{
				*playing = 1;
			}
		}
	} @catch (NSException *ex) {
		(void)ex;
		*ply = nil;
		*eng = nil;
		*playing = 0;
	}
}

static void h2_update_rumble_all(void)
{
	if (![CHHapticEngine class])
		return;
	@autoreleasepool {
		uint64_t now = h2_monotonic_ms();
		int bg = atomic_load(&g_backgrounded);
		pthread_mutex_lock(&g_rumble_lock);
		for (int port = 0; port < 4; port++)
		{
			struct h2_rumble_slot *s = &g_rumble[port];
			if (bg)
			{
				if (s->left_engine || s->right_engine || s->left_playing || s->right_playing)
					h2_rumble_teardown_engines_locked(port);
				continue;
			}
			if (!s->controller || !s->controller.haptics)
				continue;
			unsigned short left = 0, right = 0;
			port_gamepad_rumble(port, &left, &right);
			if (left == s->last_left && right == s->last_right)
				continue;
			if ((left || right) && (s->last_left || s->last_right) && (now - s->last_ms) < 40)
				continue;
			s->last_left = left;
			s->last_right = right;
			s->last_ms = now;
			h2_rumble_drive_motor(s->controller, GCHapticsLocalityLeftHandle,
				&s->left_engine, &s->left_player, &s->left_playing, (float)left / 65535.0f, 0.25f);
			h2_rumble_drive_motor(s->controller, GCHapticsLocalityRightHandle,
				&s->right_engine, &s->right_player, &s->right_playing, (float)right / 65535.0f, 0.85f);
		}
		pthread_mutex_unlock(&g_rumble_lock);
	}
}

static void PORT_HOST_CALL h2_pad_send_rumble(void)
{
	h2_update_rumble_all();
}

static void publish_apple_pads(void)
{
	/* Collect up to 4 connected GCExtendedGamepad controllers (supports 2-4p split-screen). */
	GCController *hw[4] = { nil, nil, nil, nil };
	unsigned hw_count = 0;
	for (GCController *c in GCController.controllers)
		if (c.extendedGamepad && hw_count < 4)
			hw[hw_count++] = c;

	pthread_mutex_lock(&g_input_lock);
	struct h2_touch_state t = g_touch;
	int use_touch = g_touch_active;
	pthread_mutex_unlock(&g_input_lock);

	int script_port = port_gamepad_script_port();

	for (int port = 0; port < 4; port++)
	{
		if (port == script_port)
			continue;
		GCController *pad = hw[port];
		pthread_mutex_lock(&g_rumble_lock);
		if (g_rumble[port].controller != pad)
		{
			h2_rumble_release_slot_locked(port);
			g_rumble[port].controller = pad;
		}
		pthread_mutex_unlock(&g_rumble_lock);
		int active = (pad != nil) || (port == 0 && use_touch);
#if !TARGET_OS_MACCATALYST
		/* On iOS/iPadOS, always keep port 0 connected so touch overlay works immediately. */
		if (port == 0)
			active = 1;
#endif
		if (!active)
		{
			if (g_gamepad_claimed[port])
			{
				port_gamepad_disconnect((unsigned)port);
				g_gamepad_claimed[port] = 0;
			}
			continue;
		}
		if (!g_gamepad_claimed[port])
		{
			port_gamepad_connect((unsigned)port);
			g_gamepad_claimed[port] = 1;
		}
		unsigned short buttons = 0;
		unsigned char analog[8] = { 0 };
		float lx = 0, ly = 0, rx = 0, ry = 0;
		if (pad)
			fill_from_gc(pad.extendedGamepad, &buttons, analog, &lx, &ly, &rx, &ry);
		if (port == 0 && use_touch)
		{
			if (t.buttons & H2_BTN_DPAD_UP) buttons |= (1u << 0);
			if (t.buttons & H2_BTN_DPAD_DOWN) buttons |= (1u << 1);
			if (t.buttons & H2_BTN_DPAD_LEFT) buttons |= (1u << 2);
			if (t.buttons & H2_BTN_DPAD_RIGHT) buttons |= (1u << 3);
			if (t.buttons & H2_BTN_START) buttons |= (1u << 4);
			if (t.buttons & H2_BTN_BACK) buttons |= (1u << 5);
			if (t.buttons & H2_BTN_LTHUMB) buttons |= (1u << 6);
			if (t.buttons & H2_BTN_RTHUMB) buttons |= (1u << 7);
			if (t.buttons & H2_BTN_A) analog[0] = 255;
			if (t.buttons & H2_BTN_B) analog[1] = 255;
			if (t.buttons & H2_BTN_X) analog[2] = 255;
			if (t.buttons & H2_BTN_Y) analog[3] = 255;
			if (t.buttons & H2_BTN_BLACK) analog[4] = 255;
			if (t.buttons & H2_BTN_WHITE) analog[5] = 255;
			unsigned char lt = clamp_trigger(t.lt), rt = clamp_trigger(t.rt);
			if (lt > analog[6]) analog[6] = lt;
			if (rt > analog[7]) analog[7] = rt;
			if (fabsf(t.lx) > fabsf(lx)) lx = t.lx;
			if (fabsf(t.ly) > fabsf(ly)) ly = t.ly;
			if (fabsf(t.rx) > fabsf(rx)) rx = t.rx;
			if (fabsf(t.ry) > fabsf(ry)) ry = t.ry;
		}
		port_gamepad_set_state((unsigned)port, buttons, analog,
			clamp_axis(lx), clamp_axis(ly), clamp_axis(rx), clamp_axis(ry));
	}
	h2_update_rumble_all();
}

void port_evdev_start(void)
{
	port_gamepad_backend_calls(NULL, h2_pad_send_rumble);
	publish_apple_pads();
}

void PORT_HOST_CALL port_mac_gamepads_poll(void)
{
	publish_apple_pads();
}

/* ---- Halo 2 port_window_backend (replaces SDL2 window_library.c) ---- */

static int apple_open(char *why, size_t room)
{
	unsigned w = 0, h = 0;
	port_window_first_size(atomic_load(&g_view_w), atomic_load(&g_view_h), &w, &h);
	pthread_mutex_lock(&g_metal_lock);
	int ok = metal_setup();
	pthread_mutex_unlock(&g_metal_lock);
	if (!ok)
		snprintf(why, room, "Metal presentation could not initialize");
	return ok;
}

static void apple_resize(unsigned w, unsigned h) { (void)w; (void)h; }

static void apple_size(unsigned *w, unsigned *h)
{
	*w = atomic_load(&g_view_w);
	*h = atomic_load(&g_view_h);
}

static int apple_show(const unsigned char *pixels, unsigned width, unsigned height, unsigned pitch,
	struct port_window_picture *picture)
{
	if (!pixels || !width || !height)
		return 0;
	int count = atomic_fetch_add(&g_frames_presented, 1) + 1;
	(void)count;
	dump_ppm_if_requested(pixels, width, height, pitch);
	capture_video_if_requested(pixels, width, height, pitch);
	if (atomic_load(&g_backgrounded) || !g_layer)
		return 1;

	@autoreleasepool {
		pthread_mutex_lock(&g_metal_lock);
		if (!metal_setup())
		{
			pthread_mutex_unlock(&g_metal_lock);
			return 0;
		}
		id<CAMetalDrawable> drawable = [g_layer nextDrawable];
		if (!drawable)
		{
			pthread_mutex_unlock(&g_metal_lock);
			return 1;
		}
		unsigned dw = (unsigned)drawable.texture.width;
		unsigned dh = (unsigned)drawable.texture.height;
		if (!dw || !dh)
		{
			pthread_mutex_unlock(&g_metal_lock);
			return 1;
		}
		dispatch_semaphore_t sem = g_tex_sem;
		if (sem && dispatch_semaphore_wait(sem, dispatch_time(DISPATCH_TIME_NOW, 100 * NSEC_PER_MSEC)) != 0)
		{
			/* All H2_TEX_RING slots are still sampled by in-flight GPU work; drop this frame safely. */
			pthread_mutex_unlock(&g_metal_lock);
			return 1;
		}
		if (!g_textures[0] || g_tex_w != width || g_tex_h != height)
		{
			MTLTextureDescriptor *td = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatBGRA8Unorm
				width:width height:height mipmapped:NO];
			td.usage = MTLTextureUsageShaderRead;
			td.storageMode = MTLStorageModeShared;
			for (unsigned i = 0; i < H2_TEX_RING; i++)
				g_textures[i] = [g_device newTextureWithDescriptor:td];
			g_tex_w = width;
			g_tex_h = height;
			g_tex_slot = 0;
		}
		id<MTLTexture> tex = g_textures[g_tex_slot];
		g_tex_slot = (g_tex_slot + 1) % H2_TEX_RING;
		[tex replaceRegion:MTLRegionMake2D(0, 0, width, height) mipmapLevel:0 withBytes:pixels bytesPerRow:pitch];
		struct port_window_picture fit = { 0 };
		if (atomic_load(&g_fill_screen))
		{
			fit.area_width = dw;
			fit.area_height = dh;
			fit.x = 0;
			fit.y = 0;
			fit.width = dw;
			fit.height = dh;
		}
		else
		{
			port_window_fit(width, height, dw, dh, &fit);
		}
		if (picture) *picture = fit;

		float rx = -1.0f + 2.0f * (float)fit.x / (float)dw;
		float ry =  1.0f - 2.0f * (float)fit.y / (float)dh;
		float rw =  2.0f * (float)fit.width / (float)dw;
		float rh =  2.0f * (float)fit.height / (float)dh;
		float rect[4] = { rx, ry, rw, rh };

		MTLRenderPassDescriptor *pass = [MTLRenderPassDescriptor renderPassDescriptor];
		pass.colorAttachments[0].texture = drawable.texture;
		pass.colorAttachments[0].loadAction = MTLLoadActionClear;
		pass.colorAttachments[0].clearColor = MTLClearColorMake(0, 0, 0, 1);
		pass.colorAttachments[0].storeAction = MTLStoreActionStore;

		id<MTLCommandBuffer> cb = [g_queue commandBuffer];
		if (!cb)
		{
			if (sem) dispatch_semaphore_signal(sem);
			pthread_mutex_unlock(&g_metal_lock);
			return 1;
		}
		id<MTLRenderCommandEncoder> enc = [cb renderCommandEncoderWithDescriptor:pass];
		[enc setRenderPipelineState:g_pipeline];
		[enc setVertexBytes:rect length:sizeof(rect) atIndex:0];
		[enc setFragmentTexture:tex atIndex:0];
		[enc drawPrimitives:MTLPrimitiveTypeTriangleStrip vertexStart:0 vertexCount:4];
		[enc endEncoding];
		if (sem)
			[cb addCompletedHandler:^(id<MTLCommandBuffer> completed) { (void)completed; dispatch_semaphore_signal(sem); }];
		[cb presentDrawable:drawable];
		[cb commit];
		pthread_mutex_unlock(&g_metal_lock);
	}
	return 1;
}

static void apple_pump(void)
{
	/* Park the game thread cleanly while backgrounded on iOS/iPadOS: drops CPU to ~0%
	   and guarantees zero background Metal/Vulkan GPU submissions. */
	if (atomic_load(&g_backgrounded))
	{
		pthread_mutex_lock(&g_bg_lock);
		while (atomic_load(&g_backgrounded))
			pthread_cond_wait(&g_bg_cond, &g_bg_lock);
		pthread_mutex_unlock(&g_bg_lock);
	}
	publish_apple_pads();
	for (int n = 0; n < 256; n++)
	{
		struct h2_ev ev;
		pthread_mutex_lock(&g_input_lock);
		if (g_ev_tail == g_ev_head)
		{
			pthread_mutex_unlock(&g_input_lock);
			break;
		}
		ev = g_evs[g_ev_tail];
		g_ev_tail = (g_ev_tail + 1) % EV_CAP;
		pthread_mutex_unlock(&g_input_lock);
		if (ev.kind == EV_KEY) port_window_on_key((unsigned)ev.a, ev.b);
		else if (ev.kind == EV_BTN) port_window_on_button((unsigned)ev.a, ev.b);
		else if (ev.kind == EV_MOTION) port_window_on_motion(ev.a, ev.b);
		else if (ev.kind == EV_WHEEL) port_window_on_wheel(ev.a);
		else if (ev.kind == EV_FOCUS) port_window_on_focus(ev.a);
	}
}

static int apple_capture(int on) { (void)on; return 1; }
static int apple_focus(void) { return !atomic_load(&g_backgrounded); }
static int apple_fullscreen(int on) { (void)on; return 0; }
static void apple_describe(char *text, size_t room) { snprintf(text, room, "HaloPad Metal (MoltenVK)"); }
static unsigned apple_id(void) { return 0; }
static int apple_title(const char *t) { (void)t; return 1; }
static int apple_hide(void) { return 1; }
const char *port_window_library_unseen(void) { return NULL; }
const char *port_window_library_renderer(void) { return "Metal"; }
void port_window_library_keep_drawn(int on) { (void)on; }
const unsigned char *port_window_library_drawn(unsigned *w, unsigned *h) { if (w) *w = 0; if (h) *h = 0; return NULL; }

const struct port_window_backend port_window_library_backend = {
	"HaloPad", apple_open, apple_resize, apple_size, apple_show, apple_pump,
	apple_capture, apple_focus, apple_fullscreen, apple_describe, apple_id,
	apple_title, apple_hide, NULL
};

/* ---- Engine thread startup ---- */

struct h2_boot_args {
	uint32_t ctors_start;
	uint32_t ctors_end;
	uint32_t entry_main;
};

static void *h2_game_thread(void *ctx)
{
	struct h2_boot_args args = *(struct h2_boot_args *)ctx;
	free(ctx);

	if (port_mac_metal_inline)
		port_mac_metal_inline();

	/* Run deferred host shared-variable initializers and host constructors now that h2_guest_base is live. */
	for (h2_ctor_fn *c = h2_first_start; c < h2_first_end; ++c)
		(*c)();
	for (h2_ctor_fn *c = h2_ctors_start; c < h2_ctors_end; ++c)
		(*c)();

	/* Run guest static constructors via AOT dispatch (no PROT_EXEC). */
	const uint32_t *guest_ctors = (const uint32_t *)(h2_guest_base | args.ctors_start);
	uint32_t count = (args.ctors_end - args.ctors_start) / sizeof(uint32_t);
	h2_logf("running %u guest constructors", count);
	for (uint32_t i = 0; i < count; ++i)
		h2_call(guest_ctors[i], 0, 0, 0, 0, 0, 0);

	/* Invoke port_low_main(1, {NULL}) — thread stack is already inside h2_guest_base! */
	uint32_t argv_guest = 0x70000000u - 0x4000u;
	memset((void *)(h2_guest_base | argv_guest), 0, 64);
	h2_logf("entering Halo 2 port_low_main at guest 0x%08x", args.entry_main);
	h2_call(args.entry_main, 1, argv_guest, 0, 0, 0, 0);
	h2_logf("Halo 2 port_low_main returned");
	return NULL;
}

int h2_ios_start(const char *data_dir, const char *save_dir)
{
	static int started = 0;
	if (started)
		return 0;
	if (!data_dir || !*data_dir || !save_dir || !*save_dir)
		return -1;

	/* Zero-JIT AOT NEON vertex evaluator (port/halo2/h2_no_vertex_jit.c) runs by default;
	   respect HALO2_PORT_VERTEX_CODE if the caller sets "0" (legacy loops) or "check". */
	setenv("HALO2_PORT_DRIVE_D", data_dir, 1);
	char xbe_path[1024];
	snprintf(xbe_path, sizeof(xbe_path), "%s/default.xbe", data_dir);
	setenv("HALO2_PORT_XBE", xbe_path, 1);
	setenv("HALO2_PORT_ROOT", save_dir, 0);
	setenv("HALO2_PORT_GRAPHICS", "vulkan", 0);
	setenv("HALO2_PORT_WIDESCREEN", atomic_load(&g_widescreen) ? "1" : "0", 0);
	setenv("HALO2_PORT_SPLIT_SCREEN_DETAIL", "1", 0);
	setenv("HALO2_PORT_WINDOW_MOUSE_AIM", "1", 0);
	setenv("HALO2_PORT_SOUND_OUTPUT", "auto", 0);
	setenv("HALO2_PORT_WINDOW_PLAYER", "first", 0);
	setenv("HALO2_PORT_WINDOW", "1", 0);
	/* Ensure MoltenVK uses standard Metal Y-inversion, fast math, and argument buffers
	   when dlopen'd inside Mac Catalyst / iOS app bundles (matches upstream macOS loader). */
	setenv("MVK_CONFIG_SHADER_CONVERSION_FLIP_VERTEX_Y", "1", 0);
	setenv("MVK_CONFIG_FAST_MATH_ENABLED", "1", 0);
	setenv("MVK_CONFIG_USE_METAL_ARGUMENT_BUFFERS", "1", 0);
	/* Prefer bundled Frameworks (MoltenVK + minimal LGPL libavcodec/libavutil for Bink & WMA). */
	NSString *frameworksDir = NSBundle.mainBundle.privateFrameworksPath;
	if (frameworksDir.length)
		setenv("HALO2_PORT_MACOS_LIBRARIES", frameworksDir.fileSystemRepresentation, 0);
	NSString *bundledVk = [frameworksDir stringByAppendingPathComponent:@"libMoltenVK.dylib"];
	NSString *bundledFw = [frameworksDir stringByAppendingPathComponent:@"MoltenVK.framework/MoltenVK"];
	if ([NSFileManager.defaultManager fileExistsAtPath:bundledVk])
		setenv("HALO2_PORT_MACOS_VULKAN", bundledVk.fileSystemRepresentation, 0);
	else if ([NSFileManager.defaultManager fileExistsAtPath:bundledFw])
		setenv("HALO2_PORT_MACOS_VULKAN", bundledFw.fileSystemRepresentation, 0);

	if (h2_memory_initialize() != 0)
		return -1;

	NSString *elfPath = [NSBundle.mainBundle.resourcePath stringByAppendingPathComponent:@"data/halo2/halo2_guest.elf"];
	if (![NSFileManager.defaultManager fileExistsAtPath:elfPath])
	{
		h2_logf("missing bundle data/halo2/halo2_guest.elf");
		return -1;
	}

	struct h2_boot_args *args = calloc(1, sizeof(*args));
	if (!args || h2_load_guest_data(elfPath.fileSystemRepresentation,
		&args->ctors_start, &args->ctors_end, &args->entry_main) != 0)
	{
		free(args);
		return -1;
	}

	started = 1;
	pthread_t tid;
	pthread_attr_t attr;
	pthread_attr_init(&attr);
	/* Place the main game thread's pthread stack inside h2_guest_base (0x70000000, 8 MiB)
	   so stack pointers survive 32-bit guest truncation for all ctors and port_low_main.
	   Pin to QOS_CLASS_USER_INTERACTIVE so Apple Silicon schedules Halo 2 on P-cores. */
	pthread_attr_set_qos_class_np(&attr, QOS_CLASS_USER_INTERACTIVE, 0);
	pthread_attr_setstack(&attr, (void *)(h2_guest_base | 0x70000000u), 0x00800000u);
	int rc = pthread_create(&tid, &attr, h2_game_thread, args);
	pthread_attr_destroy(&attr);
	if (rc != 0)
	{
		started = 0;
		free(args);
		return -1;
	}
	pthread_detach(tid);
	return 0;
}
