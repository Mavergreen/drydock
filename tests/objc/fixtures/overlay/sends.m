/* sends.m -- sends to the classes and methods the overlay stubs bring (tests/objc/objc-overlay-test.sh). MRC. Never
 * executed. */
#import <AppKit/AppKit.h>

@interface WKWebView : NSView
- (void)_close;
- (void)drydockNotInAqua;
@end
@interface WKWebsiteDataStore : NSObject
+ (id)dataStoreForIdentifier:(id)identifier;
@end
@interface _WKWebsiteDataStoreConfiguration : NSObject
- (id)initWithDirectory:(id)directory;
@end
@interface WebLegacyThing : NSObject
- (void)legacy;
@end
@interface NSAttributedString (Dup)
- (id)_wk_dup;
- (void)drydockSub;
@end

void close_one(void) { [[WKWebView alloc] _close]; }
void close_two(void) { [[WKWebView alloc] _close]; }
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

@interface AppWebView : WKWebView
@end
@implementation AppWebView
- (void)relay { [self _close]; }
- (id)relayDescription { return [self description]; }
@end

int main(void) { return 0; }
