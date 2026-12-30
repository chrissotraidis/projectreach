/* Exercise HaloPadHalo2 paths, save backups, picker 3-card presence, and edition switching. */
#import <UIKit/UIKit.h>
#import <UniformTypeIdentifiers/UniformTypeIdentifiers.h>
#import "../port/ios/HaloPadXboxQuality.h"
#include "../port/xbox/xg_ios.h"
#include "../port/xbox/xg_xiso.h"
#include "../port/halo2/h2_ios.h"
#include "../port/halo2/h2_xiso.h"
#include <stdio.h>

static NSString *fixture_root;
static NSUserDefaults *fixture_defaults;
static int checks, failures;

static NSArray *fixture_search_paths(NSSearchPathDirectory directory, NSSearchPathDomainMask domain, BOOL expand)
{
	(void)domain; (void)expand;
	if (directory != NSDocumentDirectory) abort();
	return @[[fixture_root stringByAppendingPathComponent:@"Documents"]];
}
@interface HPH2FixtureBundle : NSObject
+ (instancetype)mainBundle;
- (NSString *)bundlePath;
- (NSString *)resourcePath;
- (NSDictionary *)infoDictionary;
- (id)objectForInfoDictionaryKey:(NSString *)key;
@end
@implementation HPH2FixtureBundle
+ (instancetype)mainBundle { return [self new]; }
- (NSString *)bundlePath { return [fixture_root stringByAppendingPathComponent:@"Bundle"]; }
- (NSString *)resourcePath { return self.bundlePath; }
- (NSDictionary *)infoDictionary { return @{@"CFBundleShortVersionString": @"0.3.18", @"CFBundleVersion": @"1"}; }
- (id)objectForInfoDictionaryKey:(NSString *)key { return self.infoDictionary[key]; }
@end
@interface HPH2FixtureDefaults : NSObject
+ (NSUserDefaults *)standardUserDefaults;
@end
@implementation HPH2FixtureDefaults
+ (NSUserDefaults *)standardUserDefaults { return fixture_defaults; }
@end

#define NSSearchPathForDirectoriesInDomains fixture_search_paths
#define NSBundle HPH2FixtureBundle
#define NSUserDefaults HPH2FixtureDefaults
#include "../port/ios/HaloPadHalo2.m"
#include "../port/ios/HaloPadXbox.m"
#undef NSSearchPathForDirectoriesInDomains
#undef NSBundle
#undef NSUserDefaults

@implementation XGTouchPad
@end
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wincomplete-implementation"
#pragma clang diagnostic ignored "-Wobjc-property-implementation"
@implementation HPOverlay
+ (instancetype)alloc { abort(); }
@end
static HPSettings *fixture_settings;
@implementation HPSettings
+ (instancetype)shared {
	if (!fixture_settings) fixture_settings = [self new];
	return fixture_settings;
}
@end
#pragma clang diagnostic pop

void (*xg_log_sink)(const char *line);
void halopad_log(const char *fmt, ...) { (void)fmt; }
const char *halopad_log_path(void) { return NULL; }
int xg_ios_frames_presented(void) { return 0; }
void xg_ios_set_touch_pad(const struct xg_touch_pad *state) { (void)state; }
void xg_ios_clear_touch_pad(void) {}
void xg_ios_add_touch_look(float dx, float dy) { (void)dx; (void)dy; }
void xg_ios_scroll_scoreboard(float points) { (void)points; }
UIView *xg_ios_make_view(CGRect frame) { return [[UIView alloc] initWithFrame:frame]; }
void xg_ios_view_resized(void) {}
int xg_ios_start(const char *image, const char *data, const char *save) { (void)image; (void)data; (void)save; return 0; }
int xg_ios_controller_connected(void) { return 0; }
void xg_ios_key(int usage, int down) { (void)usage; (void)down; }
void xg_ios_mouse_button(int button, int down) { (void)button; (void)down; }
void xg_ios_mouse_wheel(float steps) { (void)steps; }
int xg_ios_set_network_policy(unsigned int engine, unsigned int announce, unsigned int minimum, unsigned int maximum)
{ (void)engine; (void)announce; (void)minimum; (void)maximum; return 0; }
int xg_extract_maps(const char *image, const char *root, xg_extract_progress progress, void *context,
	char *build, size_t build_size, char *error, size_t error_size)
{ (void)image; (void)root; (void)progress; (void)context; (void)build; (void)build_size; (void)error; (void)error_size; return -1; }
int h2_extract_disc(const char *image, const char *root, xg_extract_progress progress, void *context,
	char *build, size_t build_size, char *error, size_t error_size)
{ (void)image; (void)root; (void)progress; (void)context; (void)build; (void)build_size; (void)error; (void)error_size; return -1; }

static void check(const char *label, BOOL passed)
{
	checks++; failures += !passed;
	printf("%s %s\n", passed ? "PASS" : "FAIL", label);
}

static void write_file(NSString *path, NSData *data)
{
	NSError *err = nil;
	[NSFileManager.defaultManager createDirectoryAtPath:path.stringByDeletingLastPathComponent
		withIntermediateDirectories:YES attributes:nil error:&err];
	[data writeToFile:path atomically:YES];
}

int main(int argc, char **argv)
{
	@autoreleasepool {
		if (argc != 2) return 2;
		fixture_root = @(argv[1]);
		fixture_defaults = [[NSUserDefaults alloc] initWithSuiteName:
			[@"dev.halopad.h2-test." stringByAppendingString:NSUUID.UUID.UUIDString]];

		NSString *h2root = [fixture_root stringByAppendingPathComponent:@"Documents/Halo 2"];
		NSString *h2save = [h2root stringByAppendingPathComponent:@"save"];
		NSString *ceroot = [fixture_root stringByAppendingPathComponent:@"Documents/Halo Xbox"];

		unsetenv("H2_DATA"); unsetenv("H2_SAVE"); unsetenv("HALOPAD_ENGINE"); unsetenv("HALOPAD_CHOOSE");
		check("Halo 2 uses Documents/Halo 2 separate from Halo Xbox",
			[HPHalo2Data() isEqualToString:h2root] && ![HPHalo2Data() isEqualToString:ceroot]);
		check("Halo 2 saves live in Documents/Halo 2/save", [HPHalo2Saves() isEqualToString:h2save]);
		check("Halo 2 is not ready before disc files exist", !HPHalo2HasData());

		write_file([h2root stringByAppendingPathComponent:@"default.xbe"], [@"XBEH" dataUsingEncoding:NSUTF8StringEncoding]);
		write_file([h2root stringByAppendingPathComponent:@"maps/mainmenu.map"], [NSData data]);
		write_file([h2root stringByAppendingPathComponent:@"maps/shared.map"], [NSData data]);
		write_file([h2root stringByAppendingPathComponent:@"maps/single_player_shared.map"], [NSData data]);
		write_file([h2root stringByAppendingPathComponent:@"maps/fonts/font_table.txt"], [NSData data]);
		check("Halo 2 is ready once required retail files are present", HPHalo2HasData());

		/* Save backup on Halo 2 pin change */
		NSData *saveBytes = [@"synthetic halo2 save" dataUsingEncoding:NSUTF8StringEncoding];
		write_file([h2save stringByAppendingPathComponent:@"profile.sav"], saveBytes);
		write_file([fixture_root stringByAppendingPathComponent:@"Bundle/data/halo2/build.json"],
			[NSJSONSerialization dataWithJSONObject:@{@"revision": @"d46f161d5a80ff5df42c5ba6e2732237054d2a2a", @"renderer": @"Vulkan (MoltenVK)"} options:0 error:nil]);
		[fixture_defaults setObject:@"older-pin" forKey:HPHalo2SaveRevisionKey];
		NSError *err = nil;
		check("Halo 2 backs up saves when engine pin changes", HPHalo2BackupSaves(&err));
		NSArray *backups = [NSFileManager.defaultManager contentsOfDirectoryAtPath:[h2root stringByAppendingPathComponent:@"Save Backups"] error:nil];
		check("Halo 2 created one backup copy", backups.count == 1);
		check("Same pin does not create a duplicate backup", HPHalo2BackupSaves(&err) &&
			[[NSFileManager.defaultManager contentsOfDirectoryAtPath:[h2root stringByAppendingPathComponent:@"Save Backups"] error:nil] count] == 1);

		/* About summary mentions Halo 2 and Documents/Halo 2 */
		NSString *about = HPHalo2AboutSummary();
		check("About summary names Halo 2 and pinned revision",
			[about containsString:@"Halo 2"] && [about containsString:@"d46f161d"]);

		/* HALOPAD_ENGINE=halo2 selects HPHalo2ViewController directly; unset opens HPEngineChooser */
		UIViewController *chooser = HPEngineChooserMake(nil);
		check("Default launch opens HPEngineChooser", [chooser isKindOfClass:HPEngineChooser.class]);
		setenv("HALOPAD_ENGINE", "halo2", 1);
		UIViewController *h2vc = HPEngineChooserMake(nil);
		check("HALOPAD_ENGINE=halo2 opens HPHalo2ViewController", [h2vc isKindOfClass:HPHalo2ViewController.class]);
		unsetenv("HALOPAD_ENGINE");

		/* Return-to-chooser callback works on HPHalo2ViewController */
		__block BOOL returned = NO;
		UIViewController *withBack = HPHalo2ViewControllerMake(^{ returned = YES; });
		check("HPHalo2ViewControllerMake wires returnToChooser",
			[withBack isKindOfClass:HPHalo2ViewController.class] && ((HPHalo2ViewController *)withBack).returnToChooser != nil);
		((HPHalo2ViewController *)withBack).returnToChooser();
		check("returnToChooser callback invokes cleanly", returned);

		/* Verify widescreen default (YES) and persistence */
		check("Halo 2 defaults to 16:9 widescreen", HPHalo2WidescreenEnabled());
		HPHalo2SetWidescreenEnabled(NO);
		check("Halo 2 widescreen setting persists off", !HPHalo2WidescreenEnabled());
		HPHalo2SetWidescreenEnabled(YES);
		check("Halo 2 widescreen setting persists on", HPHalo2WidescreenEnabled());

		/* Verify save backup skips transient Xbox/Vulkan caches (n, t, z, driver-code, shapes.bin) */
		write_file([h2save stringByAppendingPathComponent:@"u/00000001/profile"], [@"save" dataUsingEncoding:NSUTF8StringEncoding]);
		write_file([h2save stringByAppendingPathComponent:@"z/scratch.map"], [@"cache" dataUsingEncoding:NSUTF8StringEncoding]);
		write_file([h2save stringByAppendingPathComponent:@"n/cache.bin"], [@"cache" dataUsingEncoding:NSUTF8StringEncoding]);
		write_file([h2save stringByAppendingPathComponent:@"shapes.bin"], [@"shapes" dataUsingEncoding:NSUTF8StringEncoding]);
		[fixture_defaults setObject:@"prior-cache-test" forKey:HPHalo2SaveRevisionKey];
		NSError *cacheErr = nil;
		check("Save backup succeeds with transient caches present", HPHalo2BackupSaves(&cacheErr) && !cacheErr);
		NSArray<NSString *> *backupsAfter = [NSFileManager.defaultManager contentsOfDirectoryAtPath:
			[h2root stringByAppendingPathComponent:@"Save Backups"] error:nil];
		NSString *latestBackup = nil;
		for (NSString *b in backupsAfter)
			if ([b hasPrefix:@"prior-cache-test-"]) latestBackup = b;
		NSString *latestPath = latestBackup ? [[h2root stringByAppendingPathComponent:@"Save Backups"] stringByAppendingPathComponent:latestBackup] : @"";
		check("Save backup includes u/00000001/profile",
			[NSFileManager.defaultManager fileExistsAtPath:[latestPath stringByAppendingPathComponent:@"u/00000001/profile"]]);
		check("Save backup skips transient z/ cache",
			![NSFileManager.defaultManager fileExistsAtPath:[latestPath stringByAppendingPathComponent:@"z"]]);
		check("Save backup skips transient n/ cache",
			![NSFileManager.defaultManager fileExistsAtPath:[latestPath stringByAppendingPathComponent:@"n"]]);
		check("Save backup skips transient shapes.bin",
			![NSFileManager.defaultManager fileExistsAtPath:[latestPath stringByAppendingPathComponent:@"shapes.bin"]]);

		/* Verify System Link peers key, Diagnostics output, and live Fill Screen aspect helper */
		HPSettings.shared.aspect = HPAspectOriginal;
		check("Fill screen is off when aspect is Original", !HPHalo2FillScreenEnabled());
		HPSettings.shared.aspect = HPAspectFill;
		check("Fill screen is on when aspect is Fill", HPHalo2FillScreenEnabled());
		HPSettings.shared.aspect = HPAspectOriginal;

		[fixture_defaults setObject:@"192.168.1.50" forKey:HPHalo2SystemLinkPeersKey];
		NSString *diag = [(HPHalo2ViewController *)withBack overlayDiagnostics:nil];
		check("Diagnostics reports System link addresses set",
			[diag containsString:@"System link addresses: set"]);
		[fixture_defaults removeObjectForKey:HPHalo2SystemLinkPeersKey];
		NSString *diagNone = [(HPHalo2ViewController *)withBack overlayDiagnostics:nil];
		check("Diagnostics reports System link addresses none",
			[diagNone containsString:@"System link addresses: none"]);

		printf("%d checks, %d failures\n", checks, failures);
	}
	return failures != 0;
}
