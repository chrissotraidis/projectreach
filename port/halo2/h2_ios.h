/* h2_ios.h: Apple (Mac Catalyst + iOS) host interface for Halo 2. */
#ifndef H2_IOS_H
#define H2_IOS_H

#include <stdint.h>
#ifdef __OBJC__
#import <UIKit/UIKit.h>
#endif

/* Bitmask matching Halo 2's Xbox Duke/S controller layout. */
enum h2_pad_buttons {
	H2_BTN_DPAD_UP    = 1u << 0,
	H2_BTN_DPAD_DOWN  = 1u << 1,
	H2_BTN_DPAD_LEFT  = 1u << 2,
	H2_BTN_DPAD_RIGHT = 1u << 3,
	H2_BTN_START      = 1u << 4,
	H2_BTN_BACK       = 1u << 5,
	H2_BTN_LTHUMB     = 1u << 6,
	H2_BTN_RTHUMB     = 1u << 7,
	H2_BTN_A          = 1u << 8,
	H2_BTN_B          = 1u << 9,
	H2_BTN_X          = 1u << 10,
	H2_BTN_Y          = 1u << 11,
	H2_BTN_BLACK      = 1u << 12,
	H2_BTN_WHITE      = 1u << 13,
};

struct h2_touch_state {
	float lx, ly;   /* -1..1 move stick */
	float rx, ry;   /* -1..1 look stick */
	float lt, rt;   /* 0..1 triggers (left = grenade / dual fire, right = fire) */
	uint32_t buttons;
};

#ifdef __OBJC__
UIView *h2_ios_make_view(CGRect frame) __attribute__((weak));
#endif
void h2_ios_view_resized(void) __attribute__((weak));
int h2_ios_start(const char *data_dir, const char *save_dir) __attribute__((weak));
int h2_ios_frames_presented(void) __attribute__((weak));
int h2_ios_controller_connected(void) __attribute__((weak));
void h2_ios_set_touch_state(const struct h2_touch_state *state) __attribute__((weak));
void h2_ios_clear_touch_state(void) __attribute__((weak));
void h2_ios_add_look(float dx, float dy) __attribute__((weak));
void h2_ios_key_event(uint32_t hid_usage, int pressed) __attribute__((weak));
void h2_ios_mouse_button(int button, int pressed) __attribute__((weak));
void h2_ios_mouse_wheel(int delta) __attribute__((weak));
void h2_ios_set_backgrounded(int backgrounded) __attribute__((weak));
void h2_ios_set_widescreen(int enabled) __attribute__((weak));
void h2_ios_set_fill_screen(int fill) __attribute__((weak));

extern void (*h2_log_sink)(const char *line) __attribute__((weak));

#endif
