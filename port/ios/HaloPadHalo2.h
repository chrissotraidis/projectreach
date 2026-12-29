/* HaloPadHalo2.h: Halo 2 edition paths, save backup, build metadata and view controller. */
#import <UIKit/UIKit.h>

NSString *HPHalo2Root(void);
NSString *HPHalo2Data(void);
NSString *HPHalo2Saves(void);
BOOL HPHalo2HasData(void);
NSDictionary *HPHalo2BuildInfo(void);
NSString *HPHalo2SaveIdentity(NSDictionary *build);
BOOL HPHalo2BackupSaves(NSError **error);
NSString *HPHalo2ReleaseLabel(NSDictionary *build);
NSString *HPHalo2AboutSummary(void);
UIViewController *HPHalo2ViewControllerMake(void (^returnToChooser)(void));
