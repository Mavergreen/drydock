/* sends.m -- sends to the classes and methods the overlay stubs bring (tests/objc/objc-overlay-test.sh). MRC. Never
 * executed. */
#import <AppKit/AppKit.h>

@interface WKWebView : NSView
- (void)_close;
- (BOOL)iosOnly;
- (void)drydockNotInAqua;
@end
@interface WKWebsiteDataStore : NSObject
+ (id)dataStoreForIdentifier:(id)identifier;
@end
@interface _WKWebsiteDataStoreConfiguration : NSObject
- (id)initWithDirectory:(id)directory;
@end
@interface _WKProcessPoolConfiguration : NSObject
@end
@interface WebLegacyThing : NSObject
- (void)legacy;
@end
@interface NSAttributedString (Dup)
- (id)_wk_dup;
- (void)drydockSub;
@end

#ifdef REBUILT
int rebuilt(int x) { return x + 1; }
#endif
#ifndef ONLY_CONFIGURATION
void close_one(void) { [[WKWebView alloc] _close]; }
#endif
#if !defined(ONLY_CLOSE) && !defined(ONLY_CONFIGURATION)
void close_two(void) { [[WKWebView alloc] _close]; }

@interface AppWebView : WKWebView
@end
@implementation AppWebView
- (void)relay { [self _close]; }
#ifndef ONLY_CLOSES
- (void)relaySuper { [super _close]; }
- (id)relayDescription { return [self description]; }
#endif
@end
#endif

#if !defined(ONLY_CLOSE) && !defined(ONLY_CLOSES) && !defined(ONLY_CONFIGURATION)
id data_store(id identifier) { return [WKWebsiteDataStore dataStoreForIdentifier:identifier]; }
void set_frame(void) { [[WKWebView alloc] setFrame:NSMakeRect(0, 0, 1, 1)]; }
void set_frame_size(void) { [[WKWebView alloc] setFrameSize:NSMakeSize(1, 1)]; }
void lacks(void) { [[WKWebView alloc] drydockNotInAqua]; }
id spi_class(id directory) { return [[_WKWebsiteDataStoreConfiguration alloc] initWithDirectory:directory]; }
NSUInteger spi_result(void) { return [[[_WKWebsiteDataStoreConfiguration alloc] className] length]; }
id wk_dup(void) { return [[NSAttributedString alloc] _wk_dup]; }
void sub_dup(void) { [[[NSTextField alloc] attributedStringValue] drydockSub]; }
id cluster_dup(void) { return [[NSString alloc] initWithBytes:"" length:0 encoding:NSUTF8StringEncoding]; }
id floor_dup(void) { return [[NSAttributedString alloc] string]; }
#ifdef LEGACY
void legacy(void) { [[WebLegacyThing alloc] legacy]; }
#endif
id any(id x) { [x class]; return [x description]; }
BOOL ios_only(void) { return [[WKWebView alloc] iosOnly]; }
Class store_result(id x) { return [[WKWebsiteDataStore dataStoreForIdentifier:x] classForCoder]; }
void guarded_close(void) {
  WKWebView *w = [WKWebView alloc];
  if ([w respondsToSelector:@selector(_close)]) [w _close];
  if ([w respondsToSelector:@selector(drydockNotInAqua)]) [w drydockNotInAqua];
}
void open_close(id x) { [x _close]; }
@class AppConfiguration;
id app_description(void) { return [[AppConfiguration alloc] description]; }
#endif

#if !defined(ONLY_CLOSE) && !defined(ONLY_CLOSES)
#ifdef REPARENTED
@interface AppConfiguration : _WKProcessPoolConfiguration
#else
@interface AppConfiguration : _WKWebsiteDataStoreConfiguration
#endif
@end
@implementation AppConfiguration
- (id)relayDescription { return [self description]; }
@end
#endif

int main(void) { return 0; }
