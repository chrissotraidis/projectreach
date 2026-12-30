/*
 * HaloPadHalo2.m: Halo 2 edition screen (retail disc import, isolated data and
 * save folders, save backup before pin changes, shared HPOverlay controls,
 * About/Diagnostics, and Apple host bridge into the Halo 2 engine).
 */
#import "HaloPadHalo2.h"
#import "HaloPadOverlay.h"
#import <AVFoundation/AVFoundation.h>
#import <UniformTypeIdentifiers/UniformTypeIdentifiers.h>
#import <GameController/GameController.h>
#include <arpa/inet.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <stdatomic.h>
#include <sys/utsname.h>
#include "../halo2/h2_ios.h"
#include "../halo2/h2_xiso.h"
#include "../runtime/halopad_log.h"

static NSString *const HPHalo2SaveRevisionKey = @"HaloPadHalo2SaveRevision";
static NSString *const HPHalo2WidescreenKey = @"HaloPad.halo2Widescreen";
static NSString *const HPHalo2SystemLinkPeersKey = @"HaloPad.halo2SystemLinkPeers";

static NSString *h2_own_addresses(void)
{
	NSMutableArray *found = [NSMutableArray array];
	struct ifaddrs *list = NULL, *entry;
	if (getifaddrs(&list) == 0)
	{
		for (entry = list; entry; entry = entry->ifa_next)
		{
			char text[INET_ADDRSTRLEN];
			if (!entry->ifa_addr || entry->ifa_addr->sa_family != AF_INET || (entry->ifa_flags & IFF_LOOPBACK) ||
				!(entry->ifa_flags & IFF_UP) || strncmp(entry->ifa_name, "en", 2))
				continue;
			inet_ntop(AF_INET, &((struct sockaddr_in *)entry->ifa_addr)->sin_addr, text, sizeof(text));
			if (strncmp(text, "169.254.", 8))
				[found addObject:@(text)];
		}
		freeifaddrs(list);
	}
	return found.count ? [found componentsJoinedByString:@", "] : @"not on a network";
}

BOOL HPHalo2WidescreenEnabled(void)
{
	id v = [NSUserDefaults.standardUserDefaults objectForKey:HPHalo2WidescreenKey];
	return v ? [v boolValue] : YES; /* Default to true 16:9 widescreen on modern Apple displays. */
}

void HPHalo2SetWidescreenEnabled(BOOL enabled)
{
	[NSUserDefaults.standardUserDefaults setBool:enabled forKey:HPHalo2WidescreenKey];
}

static BOOL HPHalo2FillScreenEnabled(void)
{
	return HPSettings.shared.aspect == HPAspectFill;
}

#if TARGET_OS_MACCATALYST
static __weak UIViewController *h2_pointer_owner;
static BOOL h2_pointer_free;

static BOOL h2_pointer_locked(void)
{
	return h2_pointer_owner.view.window.windowScene.pointerLockState.isLocked;
}

static void h2_attach_mouse(GCMouse *mouse)
{
	GCMouseInput *m = mouse.mouseInput;
	m.mouseMovedHandler = ^(GCMouseInput *input, float dx, float dy) {
		(void)input;
		static float rx, ry; /* Keep sub-pixel fractions across slow micro-aim deltas. */
		if (!h2_pointer_locked()) { rx = ry = 0; return; }
		double speed = HPSettings.shared.mouseSpeed;
		rx += (float)(dx * speed);
		ry -= (float)(dy * speed);
		int ix = (int)rx, iy = (int)ry;
		rx -= (float)ix;
		ry -= (float)iy;
		if ((ix || iy) && h2_ios_add_look)
			h2_ios_add_look((float)ix, (float)iy);
	};
	m.leftButton.pressedChangedHandler = ^(GCControllerButtonInput *b, float v, BOOL p) {
		(void)b; (void)v;
		if (h2_pointer_locked() && h2_ios_mouse_button) h2_ios_mouse_button(1, p);
	};
	m.middleButton.pressedChangedHandler = ^(GCControllerButtonInput *b, float v, BOOL p) {
		(void)b; (void)v;
		if (h2_pointer_locked() && h2_ios_mouse_button) h2_ios_mouse_button(2, p);
	};
	m.rightButton.pressedChangedHandler = ^(GCControllerButtonInput *b, float v, BOOL p) {
		(void)b; (void)v;
		if (h2_pointer_locked() && h2_ios_mouse_button) h2_ios_mouse_button(3, p);
	};
	m.scroll.valueChangedHandler = ^(GCControllerDirectionPad *pad, float x, float y) {
		(void)pad; (void)x;
		if (h2_pointer_locked() && y && h2_ios_mouse_wheel) h2_ios_mouse_wheel(y > 0 ? 1 : -1);
	};
}
#endif

static void halo2_log_sink(const char *line)
{
	static atomic_int count;
	int n = atomic_fetch_add(&count, 1);
	if (n < 2000)
		HP_LOG("Halo2: %s", line);
	else if (n == 2000)
		HP_LOG("Halo2: later engine messages are not logged this session");
}

NSString *HPHalo2Root(void)
{
	NSString *documents = NSSearchPathForDirectoriesInDomains(NSDocumentDirectory, NSUserDomainMask, YES).firstObject;
	return [documents stringByAppendingPathComponent:@"Halo 2"];
}

NSString *HPHalo2Data(void)
{
	const char *development = getenv("H2_DATA");
	return development && *development ? @(development) : HPHalo2Root();
}

NSString *HPHalo2Saves(void)
{
	const char *development = getenv("H2_SAVE");
	return development && *development ? @(development) : [HPHalo2Root() stringByAppendingPathComponent:@"save"];
}

BOOL HPHalo2HasData(void)
{
	NSFileManager *files = NSFileManager.defaultManager;
	NSString *root = HPHalo2Data();
	NSArray<NSString *> *required = @[
		@"default.xbe",
		@"maps/mainmenu.map",
		@"maps/shared.map",
		@"maps/single_player_shared.map",
		@"maps/fonts/font_table.txt",
	];
	for (NSString *rel in required)
		if (![files fileExistsAtPath:[root stringByAppendingPathComponent:rel]])
			return NO;
	return YES;
}

NSDictionary *HPHalo2BuildInfo(void)
{
	NSString *path = [NSBundle.mainBundle.resourcePath stringByAppendingPathComponent:@"data/halo2/build.json"];
	NSData *data = [NSData dataWithContentsOfFile:path];
	id obj = data ? [NSJSONSerialization JSONObjectWithData:data options:0 error:nil] : nil;
	return [obj isKindOfClass:NSDictionary.class] ? obj : @{};
}

NSString *HPHalo2SaveIdentity(NSDictionary *build)
{
	NSString *revision = [build[@"revision"] isKindOfClass:NSString.class] ? build[@"revision"] : @"";
	NSString *engine = [build[@"engine_sha256"] isKindOfClass:NSString.class] ? build[@"engine_sha256"] : @"";
	if (!revision.length)
		return @"";
	if (engine.length)
		return [NSString stringWithFormat:@"%@-%@",
			[revision substringToIndex:MIN((NSUInteger)12, revision.length)],
			[engine substringToIndex:MIN((NSUInteger)12, engine.length)]];
	return [revision substringToIndex:MIN((NSUInteger)12, revision.length)];
}

BOOL HPHalo2BackupSaves(NSError **error)
{
	const char *development = getenv("H2_SAVE");
	if (development && *development)
		return YES;
	NSDictionary *build = HPHalo2BuildInfo();
	NSString *revision = HPHalo2SaveIdentity(build);
	if (!revision.length)
		revision = @"shell-preview";
	NSString *previous = [NSUserDefaults.standardUserDefaults stringForKey:HPHalo2SaveRevisionKey];
	if ([revision isEqualToString:previous])
		return YES;
	NSFileManager *files = NSFileManager.defaultManager;
	NSString *saves = HPHalo2Saves();
	NSArray *contents = [files fileExistsAtPath:saves] ? [files contentsOfDirectoryAtPath:saves error:error] : @[];
	if (!contents)
		return NO;
	if (contents.count)
	{
		/* Skip regeneratable Xbox scratch caches (n, t, z) and Vulkan shader caches
		   (driver-code, driver-code.bin, shapes.bin) so backups stay ~4-8 MB instead of >750 MB. */
		NSSet<NSString *> *transient = [NSSet setWithObjects:@"n", @"t", @"z", @"driver-code", @"driver-code.bin", @"shapes.bin", nil];
		NSMutableArray<NSString *> *toBackup = [NSMutableArray array];
		for (NSString *item in contents)
			if (![transient containsObject:item])
				[toBackup addObject:item];
		if (toBackup.count)
		{
			NSString *backupRoot = [HPHalo2Root() stringByAppendingPathComponent:@"Save Backups"];
			NSString *name = [NSString stringWithFormat:@"%@-%.0f", previous ?: @"unversioned", NSDate.date.timeIntervalSince1970];
			NSString *dest = [backupRoot stringByAppendingPathComponent:name];
			if (![files createDirectoryAtPath:dest withIntermediateDirectories:YES attributes:nil error:error])
				return NO;
			for (NSString *item in toBackup)
			{
				NSString *src = [saves stringByAppendingPathComponent:item];
				NSString *dst = [dest stringByAppendingPathComponent:item];
				if (![files copyItemAtPath:src toPath:dst error:error])
				{
					[files removeItemAtPath:dest error:nil];
					return NO;
				}
			}
		}
	}
	[NSUserDefaults.standardUserDefaults setObject:revision forKey:HPHalo2SaveRevisionKey];
	return YES;
}

NSString *HPHalo2ReleaseLabel(NSDictionary *build)
{
	NSString *revision = [build[@"revision"] isKindOfClass:NSString.class] ? build[@"revision"] : @"";
	if (revision.length)
		return [revision substringToIndex:MIN((NSUInteger)8, revision.length)];
	return @"retail-2004";
}

NSString *HPHalo2AboutSummary(void)
{
	NSDictionary *build = HPHalo2BuildInfo();
	NSString *rev = HPHalo2ReleaseLabel(build);
	NSString *renderer = [build[@"renderer"] isKindOfClass:NSString.class] ? build[@"renderer"] : @"Vulkan (MoltenVK)";
	return [NSString stringWithFormat:
		@"Halo 2 (Xbox): Original 2004 retail Xbox Halo 2 on halo2-decompiled (%@, built %@), rendered with %@. "
		@"Files live in Files app → HaloPad → Halo 2; saves stay separate and are backed up before engine pin updates.",
		rev, build[@"built"] ?: @"locally", renderer];
}

static NSArray<UTType *> *halo2_disc_content_types(void)
{
	UTType *iso = [UTType typeWithFilenameExtension:@"iso"] ?: UTTypeData;
	UTType *xiso = [UTType typeWithFilenameExtension:@"xiso"] ?: UTTypeData;
	return @[ iso, xiso, UTTypeDiskImage, UTTypeData ];
}

/* Map HaloPad's shared HPOverlay action events onto Halo 2's Xbox gamepad state.
 * Mirrors port/xbox/xg_overlay_input.h: USE (2) and RELOAD (13) share X, so we
 * track held actions as a bitmask until all owning buttons release. */
struct h2_overlay_state {
	uint32_t actions;
	int pause;
	struct h2_touch_state pad;
};

static void h2_apply_overlay_event(struct h2_overlay_state *input, const hp_input *event)
{
	if (!input || !event)
		return;
	if (event->kind == HPI_CANCEL_TOUCH)
	{
		memset(input, 0, sizeof(*input));
		return;
	}
	if (event->kind == HPI_TOUCH_MOVE)
	{
		input->pad.lx = fmaxf(-1.0f, fminf(1.0f, event->move_x));
		input->pad.ly = fmaxf(-1.0f, fminf(1.0f, event->move_y));
	}
	if (event->kind == HPI_ACTION && event->action < 29)
	{
		uint32_t bit = 1u << event->action;
		if (event->down) input->actions |= bit;
		else input->actions &= ~bit;
	}
	if (event->kind == HPI_KEY && event->vk == 0x1b)
		input->pause = event->down;
	static const struct { int action; uint32_t button; } bindings[] = {
		{ 0,  H2_BTN_A },      /* Jump / A */
		{ 1,  H2_BTN_BLACK },  /* Switch grenade / Black */
		{ 2,  H2_BTN_X },      /* Action / X */
		{ 3,  H2_BTN_Y },      /* Switch weapon / Y */
		{ 4,  H2_BTN_B },      /* Melee / B */
		{ 5,  H2_BTN_WHITE },  /* Flashlight / White */
		{ 10, H2_BTN_LTHUMB }, /* Crouch */
		{ 11, H2_BTN_RTHUMB }, /* Zoom */
		{ 12, H2_BTN_BACK },   /* Scoreboard / Back */
		{ 13, H2_BTN_X },      /* Reload / X */
	};
	input->pad.buttons = input->pause ? H2_BTN_START : 0;
	for (unsigned i = 0; i < sizeof(bindings) / sizeof(bindings[0]); i++)
		if (input->actions & (1u << bindings[i].action))
			input->pad.buttons |= bindings[i].button;
	input->pad.lt = (input->actions & (1u << 6)) ? 1.0f : 0.0f;
	input->pad.rt = (input->actions & (1u << 7)) ? 1.0f : 0.0f;
}

@interface HPHalo2ViewController : UIViewController <UIDocumentPickerDelegate, HPOverlayDelegate>
@property(nonatomic, copy) void (^returnToChooser)(void);
@end

@implementation HPHalo2ViewController
{
	UIView *game;
	HPOverlay *pad;
	struct h2_overlay_state touch_state;
	UIView *import_panel;
	UILabel *import_status;
	UIProgressView *import_progress;
	UIButton *import_button;
	UIButton *back_button;
	NSTimer *fps_timer;
	BOOL started;
	BOOL lifecycle_registered;
}

- (void)dealloc
{
	[NSNotificationCenter.defaultCenter removeObserver:self];
	[fps_timer invalidate];
}

- (void)registerLifecycleObservers
{
	if (lifecycle_registered)
		return;
	lifecycle_registered = YES;
	NSNotificationCenter *nc = NSNotificationCenter.defaultCenter;
	[nc addObserver:self selector:@selector(appDidEnterBackground:) name:UIApplicationDidEnterBackgroundNotification object:nil];
	[nc addObserver:self selector:@selector(appWillEnterForeground:) name:UIApplicationWillEnterForegroundNotification object:nil];
	[nc addObserver:self selector:@selector(appDidBecomeActive:) name:UIApplicationDidBecomeActiveNotification object:nil];
	[nc addObserver:self selector:@selector(audioInterrupted:) name:AVAudioSessionInterruptionNotification object:nil];
	[nc addObserver:self selector:@selector(audioRouteChanged:) name:AVAudioSessionRouteChangeNotification object:nil];
}

- (void)appDidEnterBackground:(NSNotification *)note
{
	(void)note;
	if (!started) return;
	[pad clearTouchInput];
	if (h2_ios_clear_touch_state) h2_ios_clear_touch_state();
	if (h2_ios_set_backgrounded) h2_ios_set_backgrounded(1);
}

- (void)appWillEnterForeground:(NSNotification *)note
{
	(void)note;
	if (!started) return;
	[AVAudioSession.sharedInstance setActive:YES error:nil];
	if (h2_ios_set_backgrounded) h2_ios_set_backgrounded(0);
}

- (void)appDidBecomeActive:(NSNotification *)note
{
	(void)note;
	if (!started) return;
	[AVAudioSession.sharedInstance setActive:YES error:nil];
	if (h2_ios_set_backgrounded) h2_ios_set_backgrounded(0);
	if (h2_ios_view_resized) h2_ios_view_resized();
}

- (void)audioInterrupted:(NSNotification *)note
{
	if (!started) return;
	NSUInteger type = [note.userInfo[AVAudioSessionInterruptionTypeKey] unsignedIntegerValue];
	if (type == AVAudioSessionInterruptionTypeBegan)
	{
		if (h2_ios_set_backgrounded) h2_ios_set_backgrounded(1);
	}
	else if (type == AVAudioSessionInterruptionTypeEnded)
	{
		[AVAudioSession.sharedInstance setActive:YES error:nil];
		if (h2_ios_set_backgrounded) h2_ios_set_backgrounded(0);
	}
}

- (void)audioRouteChanged:(NSNotification *)note
{
	if (!started) return;
	NSUInteger reason = [note.userInfo[AVAudioSessionRouteChangeReasonKey] unsignedIntegerValue];
	if (reason == AVAudioSessionRouteChangeReasonOldDeviceUnavailable ||
		reason == AVAudioSessionRouteChangeReasonNewDeviceAvailable ||
		reason == AVAudioSessionRouteChangeReasonCategoryChange)
	{
		if (UIApplication.sharedApplication.applicationState == UIApplicationStateActive)
		{
			[AVAudioSession.sharedInstance setActive:YES error:nil];
			if (h2_ios_set_backgrounded) h2_ios_set_backgrounded(0);
		}
	}
}

- (void)showSystemLink
{
	NSString *saved = [NSUserDefaults.standardUserDefaults stringForKey:HPHalo2SystemLinkPeersKey] ?: @"";
	NSString *message = [NSString stringWithFormat:@"HaloPad devices running Halo 2 on the same Wi-Fi or local network find each other automatically in System Link. "
		@"Allow Local Network access on both devices.\n\n"
		@"Across routers or a VPN, add the other players' IP addresses below, separated by commas. "
		@"They can add this device's address: %@.\n\n"
		@"Address changes take effect the next time you open Halo 2.", h2_own_addresses()];
	UIAlertController *alert = [UIAlertController alertControllerWithTitle:@"System Link" message:message
		preferredStyle:UIAlertControllerStyleAlert];
	[alert addTextFieldWithConfigurationHandler:^(UITextField *field) {
		field.text = saved;
		field.placeholder = @"Optional IP addresses";
		field.keyboardType = UIKeyboardTypeNumbersAndPunctuation;
		field.autocorrectionType = UITextAutocorrectionTypeNo;
	}];
	[alert addAction:[UIAlertAction actionWithTitle:@"Cancel" style:UIAlertActionStyleCancel handler:^(UIAlertAction *action) {
		(void)action;
#if TARGET_OS_MACCATALYST
		[self setNeedsUpdateOfPrefersPointerLocked];
#endif
	}]];
	[alert addAction:[UIAlertAction actionWithTitle:@"Save" style:UIAlertActionStyleDefault handler:^(UIAlertAction *action) {
		(void)action;
		NSString *text = [alert.textFields.firstObject.text stringByReplacingOccurrencesOfString:@" " withString:@""];
		[NSUserDefaults.standardUserDefaults setObject:text forKey:HPHalo2SystemLinkPeersKey];
#if TARGET_OS_MACCATALYST
		[self setNeedsUpdateOfPrefersPointerLocked];
#endif
	}]];
	[self presentViewController:alert animated:YES completion:^{
#if TARGET_OS_MACCATALYST
		[self setNeedsUpdateOfPrefersPointerLocked];
#endif
	}];
}

- (void)rebuildEngineMenu
{
	__weak HPHalo2ViewController *weak = self;
	BOOL fill = HPHalo2FillScreenEnabled();
	UIAction *linkAction = [UIAction actionWithTitle:@"System Link…"
		image:[UIImage systemImageNamed:@"network"]
		identifier:nil handler:^(__kindof UIAction *action) {
			(void)action;
			[weak showSystemLink];
		}];
	UIAction *fillAction = [UIAction actionWithTitle:@"Fill Screen"
		image:[UIImage systemImageNamed:@"arrow.up.left.and.arrow.down.right"]
		identifier:nil handler:^(__kindof UIAction *action) {
			(void)action;
			HPSettings.shared.aspect = HPHalo2FillScreenEnabled() ? HPAspectOriginal : HPAspectFill;
			if (h2_ios_set_fill_screen)
				h2_ios_set_fill_screen(HPHalo2FillScreenEnabled() ? 1 : 0);
			[weak rebuildEngineMenu];
		}];
	fillAction.state = fill ? UIMenuElementStateOn : UIMenuElementStateOff;
	pad.engineMenuItems = @[ linkAction, fillAction ];
}

- (void)loadView
{
	UIView *root = [[UIView alloc] initWithFrame:UIScreen.mainScreen.bounds];
	root.backgroundColor = UIColor.blackColor;
	game = h2_ios_make_view ? h2_ios_make_view(root.bounds) : [[UIView alloc] initWithFrame:root.bounds];
	game.autoresizingMask = UIViewAutoresizingFlexibleWidth | UIViewAutoresizingFlexibleHeight;
	[root addSubview:game];
	self.view = root;
}

- (void)viewDidLayoutSubviews
{
	[super viewDidLayoutSubviews];
	if (h2_ios_view_resized)
		h2_ios_view_resized();
}

- (void)viewDidAppear:(BOOL)animated
{
	[super viewDidAppear:animated];
#if TARGET_OS_MACCATALYST
	h2_pointer_owner = self;
	[self becomeFirstResponder];
	static dispatch_once_t mice;
	dispatch_once(&mice, ^{
		for (GCMouse *mouse in GCMouse.mice) h2_attach_mouse(mouse);
		[NSNotificationCenter.defaultCenter addObserverForName:GCMouseDidConnectNotification object:nil
			queue:NSOperationQueue.mainQueue usingBlock:^(NSNotification *n) { h2_attach_mouse(n.object); }];
	});
#endif
	if (started)
		return;
	if (HPHalo2HasData())
		[self startGame];
	else
	{
		[self showImport];
		if (getenv("HALOPAD_HALO2_IMPORT"))
			[self importDiscAtURL:[NSURL fileURLWithPath:@(getenv("HALOPAD_HALO2_IMPORT"))]];
	}
}

- (void)startGame
{
	NSError *error = nil;
	if (!HPHalo2BackupSaves(&error))
	{
		[self showProblem:[@"Your Halo 2 saves could not be backed up before this update. "
			stringByAppendingString:error.localizedDescription ?: @""]];
		return;
	}
	started = YES;
#if TARGET_OS_MACCATALYST
	[self setNeedsUpdateOfPrefersPointerLocked];
#endif
	back_button.hidden = YES;
	import_panel.hidden = YES;
	if (!pad)
	{
		__weak HPHalo2ViewController *weak = self;
		pad = [[HPOverlay alloc] initWithFrame:self.view.bounds inputHandler:^(const hp_input *event) {
			HPHalo2ViewController *owner = weak;
			if (!owner) return;
			h2_apply_overlay_event(&owner->touch_state, event);
			if (event->kind == HPI_CANCEL_TOUCH) {
				if (h2_ios_clear_touch_state) h2_ios_clear_touch_state();
			} else if (event->kind == HPI_MOUSEMOVE) {
				if (h2_ios_add_look) h2_ios_add_look((float)event->dx, (float)event->dy);
			} else {
				if (h2_ios_set_touch_state) h2_ios_set_touch_state(&owner->touch_state.pad);
			}
		}];
		pad.analogMoveReady = YES;
		pad.inGame = YES;
		[pad setControllerLabel:@"A" hint:@"Xbox A. Jump or select in menus." forControl:@"jump"];
		[pad setControllerLabel:@"B" hint:@"Xbox B. Melee or go back in menus." forControl:@"melee"];
		[pad setControllerLabel:@"X" hint:@"Xbox X. Reload, action or dual-wield." forControl:@"action"];
		[pad setControllerLabel:@"X" hint:@"Xbox X. Reload or action." forControl:@"reload"];
		[pad setControllerLabel:@"Y" hint:@"Xbox Y. Switch weapons." forControl:@"switch"];
		pad.controllerConnected = ^BOOL {
			if (getenv("H2_TOUCH_SHOW")) return NO;
			return h2_ios_controller_connected ? (h2_ios_controller_connected() != 0) : (GCController.controllers.count > 0);
		};
		pad.delegate = self;
		[self configureControllerGuide];
		[self rebuildEngineMenu];
		[pad refreshControllerVisibility];
		pad.autoresizingMask = UIViewAutoresizingFlexibleWidth | UIViewAutoresizingFlexibleHeight;
		[self.view addSubview:pad];
		fps_timer = [NSTimer scheduledTimerWithTimeInterval:1 repeats:YES block:^(NSTimer *timer) {
			static int last;
			HPHalo2ViewController *owner = weak;
			if (!owner) { [timer invalidate]; return; }
			int now = h2_ios_frames_presented ? h2_ios_frames_presented() : 0;
			[owner->pad setFramesPerSecond:now - last];
			last = now;
		}];
	}
	[self registerLifecycleObservers];
	AVAudioSession *audio = AVAudioSession.sharedInstance;
	[audio setCategory:AVAudioSessionCategoryPlayback withOptions:AVAudioSessionCategoryOptionMixWithOthers error:nil];
	[audio setActive:YES error:nil];
	[NSFileManager.defaultManager createDirectoryAtPath:HPHalo2Saves() withIntermediateDirectories:YES attributes:nil error:nil];
	if (&h2_log_sink)
		h2_log_sink = halo2_log_sink;
	BOOL widescreen = HPHalo2WidescreenEnabled();
	BOOL fill = HPHalo2FillScreenEnabled();
	if (h2_ios_set_widescreen)
		h2_ios_set_widescreen(widescreen ? 1 : 0);
	if (h2_ios_set_fill_screen)
		h2_ios_set_fill_screen(fill ? 1 : 0);
	NSString *peers = [NSUserDefaults.standardUserDefaults stringForKey:HPHalo2SystemLinkPeersKey];
	if (peers.length)
		setenv("PORT_ONLINE_BROADCAST", peers.UTF8String, 0);
	NSDictionary *build = HPHalo2BuildInfo();
	HP_LOG("Halo2: starting halo2-decompiled %s (%s), data %s, saves %s",
		HPHalo2ReleaseLabel(build).UTF8String,
		widescreen ? "16:9 widescreen" : "4:3 classic",
		HPHalo2Data().fileSystemRepresentation,
		HPHalo2Saves().fileSystemRepresentation);
	if (!h2_ios_start)
	{
		HP_LOG("Halo2: engine library not linked in this build");
		[self showProblem:@"Halo 2 game files are ready in Documents/Halo 2, but the Halo 2 engine library is not linked in this build yet."];
		return;
	}
	if (h2_ios_start(HPHalo2Data().fileSystemRepresentation, HPHalo2Saves().fileSystemRepresentation) != 0)
	{
		HP_LOG("Halo2: the game could not start");
		[self showProblem:@"Halo 2 could not start. Its diagnostic log is in Files → HaloPad → HaloPad Logs."];
	}
}

- (void)configureControllerGuide
{
	pad.controllerGuideIntro = @"Touch: MOVE highlights menu items, A (Jump) selects and B (Melee) goes back. In play, drag the screen to aim or drag FIRE while shooting.";
	pad.controllerGuideSections = @[
		@[@"Movement & View", @[@"Left stick", @"Move"], @[@"Right stick", @"Look"],
		  @[@"Left stick click", @"Crouch"], @[@"Right stick click", @"Zoom"]],
		@[@"Combat & Actions", @[@"RT", @"Fire"], @[@"LT", @"Throw grenade / left weapon"],
		  @[@"A", @"Jump"], @[@"B", @"Melee"], @[@"X", @"Reload / action"],
		  @[@"Y", @"Switch weapon"], @[@"LB (White)", @"Flashlight / dual-wield"], @[@"RB (Black)", @"Switch grenade"]],
		@[@"Menus", @[@"Left stick / D-pad", @"Move selection"], @[@"A", @"Select"],
		  @[@"B", @"Back"], @[@"View (Back)", @"Scoreboard"], @[@"Menu (Start)", @"Pause"]]];
	pad.controllerGuideFootnote = @"Default Halo 2 original Xbox controls.";
}

- (void)overlayDisplayChanged:(HPOverlay *)overlay
{
	(void)overlay;
	if (h2_ios_set_fill_screen)
		h2_ios_set_fill_screen(HPHalo2FillScreenEnabled() ? 1 : 0);
	[self rebuildEngineMenu];
}
- (void)overlayRequestsKeyboard:(HPOverlay *)overlay { (void)overlay; }

- (NSURL *)overlayDiagnosticLog:(HPOverlay *)overlay
{
	(void)overlay;
	const char *path = halopad_log_path();
	return path ? [NSURL fileURLWithPath:@(path)] : nil;
}

- (NSString *)overlayDiagnostics:(HPOverlay *)overlay
{
	(void)overlay;
	struct utsname machine;
	NSDictionary *build = HPHalo2BuildInfo();
	NSMutableArray *pads = [NSMutableArray array];
	CGSize screen = self.view.window ? self.view.window.bounds.size : self.view.bounds.size;
	uname(&machine);
	for (GCController *controller in GCController.controllers)
		[pads addObject:controller.vendorName ?: @"controller"];
	return [NSString stringWithFormat:@"HaloPad %@ (build %@), Halo 2 edition\nEngine: halo2-decompiled %@, renderer %@\n"
		@"Device: %s, %@ %@, %.0fx%.0f points\nFrames presented: %d\nControllers: %@\nTouch controls: %@\nSystem link addresses: %@",
		[NSBundle.mainBundle objectForInfoDictionaryKey:@"CFBundleShortVersionString"] ?: @"?",
		[NSBundle.mainBundle objectForInfoDictionaryKey:@"CFBundleVersion"] ?: @"?",
		HPHalo2ReleaseLabel(build), build[@"renderer"] ?: @"Vulkan (MoltenVK)",
		machine.machine, UIDevice.currentDevice.systemName, UIDevice.currentDevice.systemVersion,
		screen.width, screen.height,
		h2_ios_frames_presented ? h2_ios_frames_presented() : 0,
		pads.count ? [pads componentsJoinedByString:@", "] : @"none",
		HPSettings.shared.hideTouchControls ? @"hidden" : @"shown",
		[[NSUserDefaults.standardUserDefaults stringForKey:HPHalo2SystemLinkPeersKey] length] ? @"set" : @"none"];
}

- (NSString *)overlayAbout:(HPOverlay *)overlay
{
	(void)overlay;
	NSDictionary *build = HPHalo2BuildInfo();
	return [NSString stringWithFormat:@"HaloPad %@ (%@)\nHalo 2 for the original Xbox (2004 retail), running on halo2-decompiled %@ (built %@).\n"
		@"Rendering: %@.\n\nGame files: Files app → HaloPad → Halo 2\nSaves are backed up whenever the engine pin changes.\n\n"
		@"HaloPad needs your own retail Halo 2 Xbox disc. It includes no game data.",
		[NSBundle.mainBundle objectForInfoDictionaryKey:@"CFBundleShortVersionString"] ?: @"?",
		[NSBundle.mainBundle objectForInfoDictionaryKey:@"CFBundleVersion"] ?: @"?",
		HPHalo2ReleaseLabel(build), build[@"built"] ?: @"locally",
		build[@"renderer"] ?: @"Vulkan (MoltenVK)"];
}

- (NSString *)overlayEditionSwitchNote:(HPOverlay *)overlay
{
	(void)overlay;
	if (!self.returnToChooser)
		return nil;
	return @"Your Halo 2 saves and HaloPad settings stay in their own folder. Pause and choose Save and Quit first to be certain of your checkpoint.";
}

- (void)showProblem:(NSString *)text
{
	UIAlertController *alert = [UIAlertController alertControllerWithTitle:@"Halo 2" message:text preferredStyle:UIAlertControllerStyleAlert];
	[alert addAction:[UIAlertAction actionWithTitle:@"OK" style:UIAlertActionStyleDefault handler:nil]];
	[self presentViewController:alert animated:YES completion:nil];
}

- (void)showImport
{
	if (import_panel)
	{
		import_panel.hidden = NO;
		back_button.hidden = !self.returnToChooser;
		return;
	}
	UIStackView *stack;
	UILabel *title = [UILabel new], *body = [UILabel new];
	import_panel = [UIView new];
	import_panel.backgroundColor = [UIColor colorWithWhite:0.08 alpha:1];
	import_panel.layer.cornerRadius = 20;
	import_panel.translatesAutoresizingMaskIntoConstraints = NO;
	title.text = @"Add your Halo 2 disc";
	title.font = [UIFont systemFontOfSize:26 weight:UIFontWeightBold];
	title.textColor = UIColor.whiteColor;
	body.text = @"Choose a disc image (.iso or .xiso) of your own original Xbox (2004) retail Halo 2 disc without title updates. "
		@"HaloPad verifies default.xbe and maps, then copies about 4 to 5 GB into the Halo 2 folder; you can delete the image afterwards.";
	body.numberOfLines = 0;
	body.textColor = [UIColor colorWithWhite:0.8 alpha:1];
	body.font = [UIFont systemFontOfSize:16];
	import_button = [UIButton buttonWithType:UIButtonTypeSystem];
	[import_button setTitle:@"Choose Disc Image" forState:UIControlStateNormal];
	import_button.titleLabel.font = [UIFont systemFontOfSize:18 weight:UIFontWeightSemibold];
	[import_button addTarget:self action:@selector(pick) forControlEvents:UIControlEventTouchUpInside];
	import_progress = [[UIProgressView alloc] initWithProgressViewStyle:UIProgressViewStyleDefault];
	import_progress.hidden = YES;
	import_status = [UILabel new];
	import_status.textColor = [UIColor colorWithWhite:0.7 alpha:1];
	import_status.numberOfLines = 0;
	import_status.font = [UIFont systemFontOfSize:14];
	stack = [[UIStackView alloc] initWithArrangedSubviews:@[ title, body, import_button, import_progress, import_status ]];
	stack.axis = UILayoutConstraintAxisVertical;
	stack.spacing = 16;
	stack.alignment = UIStackViewAlignmentFill;
	stack.translatesAutoresizingMaskIntoConstraints = NO;
	[import_panel addSubview:stack];
	[self.view addSubview:import_panel];
	back_button = [UIButton buttonWithType:UIButtonTypeSystem];
	[back_button setTitle:@"‹ Editions" forState:UIControlStateNormal];
	back_button.translatesAutoresizingMaskIntoConstraints = NO;
	back_button.hidden = !self.returnToChooser;
	[back_button addTarget:self action:@selector(backToChooser) forControlEvents:UIControlEventTouchUpInside];
	[self.view addSubview:back_button];
	[NSLayoutConstraint activateConstraints:@[
		[back_button.leadingAnchor constraintEqualToAnchor:self.view.safeAreaLayoutGuide.leadingAnchor constant:20],
		[back_button.topAnchor constraintEqualToAnchor:self.view.safeAreaLayoutGuide.topAnchor constant:8],
		[back_button.heightAnchor constraintGreaterThanOrEqualToConstant:44],
		[import_panel.centerXAnchor constraintEqualToAnchor:self.view.centerXAnchor],
		[import_panel.centerYAnchor constraintEqualToAnchor:self.view.centerYAnchor],
		[import_panel.widthAnchor constraintLessThanOrEqualToConstant:520],
		[import_panel.leadingAnchor constraintGreaterThanOrEqualToAnchor:self.view.safeAreaLayoutGuide.leadingAnchor constant:20],
		[import_panel.trailingAnchor constraintLessThanOrEqualToAnchor:self.view.safeAreaLayoutGuide.trailingAnchor constant:-20],
		[stack.topAnchor constraintEqualToAnchor:import_panel.topAnchor constant:28],
		[stack.bottomAnchor constraintEqualToAnchor:import_panel.bottomAnchor constant:-28],
		[stack.leadingAnchor constraintEqualToAnchor:import_panel.leadingAnchor constant:28],
		[stack.trailingAnchor constraintEqualToAnchor:import_panel.trailingAnchor constant:-28]]];
}

- (void)backToChooser
{
	if (!started && import_button.enabled && self.returnToChooser)
		self.returnToChooser();
}

- (void)pick
{
	UIDocumentPickerViewController *picker = [[UIDocumentPickerViewController alloc] initForOpeningContentTypes:halo2_disc_content_types()];
	picker.delegate = self;
	[self presentViewController:picker animated:YES completion:nil];
}

struct h2_import_progress_ctx {
	__unsafe_unretained UIProgressView *bar;
	int last_percent;
};

static void h2_import_progress_update(double fraction, void *context)
{
	struct h2_import_progress_ctx *ctx = (struct h2_import_progress_ctx *)context;
	int percent = (int)(fraction * 100);
	if (!ctx || percent == ctx->last_percent)
		return;
	ctx->last_percent = percent;
	UIProgressView *progress = ctx->bar;
	dispatch_async(dispatch_get_main_queue(), ^{ progress.progress = (float)fraction; });
}

- (void)documentPicker:(UIDocumentPickerViewController *)controller didPickDocumentsAtURLs:(NSArray<NSURL *> *)urls
{
	(void)controller;
	NSURL *url = urls.firstObject;
	if (url)
		[self importDiscAtURL:url];
}

- (void)importDiscAtURL:(NSURL *)url
{
	NSString *destination = HPHalo2Data();
	UIProgressView *progress = import_progress;
	if (!url)
		return;
	import_button.enabled = NO;
	back_button.enabled = NO;
	import_progress.progress = 0;
	import_progress.hidden = NO;
	import_status.text = @"Verifying and copying Halo 2 files from your disc…";
	dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^{
		char build[64], error[512];
		struct h2_import_progress_ctx pctx = { .bar = progress, .last_percent = -1 };
		BOOL access = [url startAccessingSecurityScopedResource];
		int result = h2_extract_disc(url.fileSystemRepresentation, destination.fileSystemRepresentation,
			h2_import_progress_update, &pctx, build, sizeof(build), error, sizeof(error));
		NSString *message = @(error), *maps_build = @(build);
		if (access)
			[url stopAccessingSecurityScopedResource];
		dispatch_async(dispatch_get_main_queue(), ^{
			if (result == 0)
			{
				HP_LOG("Halo2: imported retail disc build %s", maps_build.UTF8String);
				[self startGame];
				return;
			}
			self->import_button.enabled = YES;
			self->back_button.enabled = YES;
			self->import_progress.hidden = YES;
			self->import_status.text = message;
		});
	});
}

- (BOOL)prefersStatusBarHidden { return YES; }
- (BOOL)prefersHomeIndicatorAutoHidden { return YES; }
- (UIInterfaceOrientationMask)supportedInterfaceOrientations
{
	return UIDevice.currentDevice.userInterfaceIdiom == UIUserInterfaceIdiomPad
		? UIInterfaceOrientationMaskAll
		: UIInterfaceOrientationMaskLandscape;
}

#if TARGET_OS_MACCATALYST
- (BOOL)canBecomeFirstResponder { return YES; }
- (BOOL)prefersPointerLocked { return started && !h2_pointer_free && !self.presentedViewController; }
- (void)pressesBegan:(NSSet<UIPress *> *)presses withEvent:(UIPressesEvent *)event
{
	if (self.presentedViewController || !started)
	{
		[super pressesBegan:presses withEvent:event];
		return;
	}
	for (UIPress *press in presses)
	{
		if (press.key.keyCode == UIKeyboardHIDUsageKeyboardF12)
		{
			h2_pointer_free = !h2_pointer_free;
			if (h2_pointer_free && h2_ios_mouse_button)
			{
				h2_ios_mouse_button(1, 0);
				h2_ios_mouse_button(2, 0);
				h2_ios_mouse_button(3, 0);
			}
			[self setNeedsUpdateOfPrefersPointerLocked];
			return;
		}
		if (press.key && h2_ios_key_event)
			h2_ios_key_event((uint32_t)press.key.keyCode, 1);
	}
	[super pressesBegan:presses withEvent:event];
}
- (void)pressesEnded:(NSSet<UIPress *> *)presses withEvent:(UIPressesEvent *)event
{
	for (UIPress *press in presses)
		if (press.key && h2_ios_key_event)
			h2_ios_key_event((uint32_t)press.key.keyCode, 0);
	[super pressesEnded:presses withEvent:event];
}
- (void)pressesCancelled:(NSSet<UIPress *> *)presses withEvent:(UIPressesEvent *)event
{
	for (UIPress *press in presses)
		if (press.key && h2_ios_key_event)
			h2_ios_key_event((uint32_t)press.key.keyCode, 0);
	[super pressesCancelled:presses withEvent:event];
}
#endif
@end

UIViewController *HPHalo2ViewControllerMake(void (^returnToChooser)(void))
{
	HPHalo2ViewController *controller = [HPHalo2ViewController new];
	controller.returnToChooser = returnToChooser;
	return controller;
}
