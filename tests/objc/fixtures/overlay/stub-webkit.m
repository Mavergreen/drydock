/* stub-webkit.m -- a stand-in for a replaced WebKit (tests/objc/lib/objc_overlay.sh overlay_stubs). MRC. Never executed. */
#import <AppKit/AppKit.h>

@interface WKWebView : NSView
- (void)_close;
- (BOOL)iosOnly;
@end
@implementation WKWebView
- (void)_close {}
- (void)setFrameSize:(NSSize)size { (void)size; }
- (void)setFrame:(NSRect)frame { (void)frame; }
- (BOOL)iosOnly { return NO; }
@end

@interface WKWebsiteDataStore : NSObject
+ (id)dataStoreForIdentifier:(id)identifier;
@end
@implementation WKWebsiteDataStore
+ (id)dataStoreForIdentifier:(id)identifier { return identifier; }
@end

@interface _WKWebsiteDataStoreConfiguration : NSObject
- (id)initWithDirectory:(id)directory;
@end
@implementation _WKWebsiteDataStoreConfiguration
- (id)initWithDirectory:(id)directory { (void)directory; return self; }
@end

@interface _WKProcessPoolConfiguration : NSObject
@end
@implementation _WKProcessPoolConfiguration
@end

@interface NSAttributedString (WKDup)
- (id)_wk_dup;
@end
@implementation NSAttributedString (WKDup)
- (id)_wk_dup { return self; }
@end
