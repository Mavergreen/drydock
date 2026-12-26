/* aqua-sends.m -- sends to methods of Aqua WebKit's own classes (tests/objc/objc-aqua-webkit-test.sh), or with -DSTUB a
 * WebKit that defines those classes, for the sends to link against. MRC. Never executed. */
#import <AppKit/AppKit.h>
#import <JavaScriptCore/JavaScriptCore.h>

@interface WKWebView : NSView
@end
@interface WKWebViewConfiguration : NSObject
@end
@interface WKWebsiteDataStore : NSObject
@end
@interface WKPreferences : NSObject
@end
@interface WKProcessPool : NSObject
@end
@interface WKContentWorld : NSObject
@end
@interface WKImmersiveEnvironment : NSObject
@end
@interface WebView : NSView
@end

#ifdef STUB
@implementation WKWebView
@end
@implementation WKWebViewConfiguration
@end
@implementation WKWebsiteDataStore
@end
@implementation WKPreferences
@end
@implementation WKProcessPool
@end
@implementation WKContentWorld
@end
@implementation WKImmersiveEnvironment
@end
@implementation WebView
@end
#else
@interface NSObject (AquaSends)
- (int)_webProcessIdentifier;
+ (id)_sharedProcessPool;
+ (id)_allWebsiteDataTypesIncludingPrivate;
- (BOOL)_developerExtrasEnabled;
+ (BOOL)_isValidCustomScheme:(id)scheme;
- (CFRunLoopRef)_debuggerRunLoop;
+ (id)_standardUserAgentWithApplicationName:(id)name;
- (id)loadRequest:(id)request;
+ (BOOL)handlesURLScheme:(id)scheme;
+ (id)defaultDataStore;
- (double)minimumFontSize;
+ (id)pageWorld;
- (id)mainFrame;
- (BOOL)isLookToScrollEnabled;
- (id)initWithFrame:(NSRect)frame frameName:(id)name groupName:(id)group;
- (void)stopLoading:(id)sender;
@end

@interface AppLegacyView : WebView
@end
@implementation AppLegacyView
@end

void private_sends(id x) {
  [[WKWebView alloc] _webProcessIdentifier];
  [WKProcessPool _sharedProcessPool];
  [WKWebsiteDataStore _allWebsiteDataTypesIncludingPrivate];
  [[WKPreferences alloc] _developerExtrasEnabled];
  [WKWebViewConfiguration _isValidCustomScheme:x];
  [[JSContext alloc] _debuggerRunLoop];
  [WebView _standardUserAgentWithApplicationName:x];
}

void public_sends(id x) {
  [[WKWebView alloc] loadRequest:x];
  [WKWebView handlesURLScheme:x];
  [WKWebsiteDataStore defaultDataStore];
  [[WKPreferences alloc] minimumFontSize];
  [WKContentWorld pageWorld];
  [[WKWebViewConfiguration alloc] copyWithZone:nil];
  [[JSContext alloc] evaluateScript:x];
  [[WebView alloc] mainFrame];
}

void unavailable_sends(void) {
  [[WKPreferences alloc] isLookToScrollEnabled];
  [WKImmersiveEnvironment alloc];
}

void typed_sends(id x) {
  [[[AppLegacyView alloc] initWithFrame:NSZeroRect frameName:x groupName:x] stopLoading:x];
  [[[JSContext alloc] init] evaluateScript:x];
}

int main(void) { return 0; }
#endif
