// A BrowserWindow: an NSWindow hosting a WebKit1 WebView, plus the bridge
// object injected into the page's window for renderer-to-main messaging.
#import "WebKitLegacy.h"

@class EHChannel, EHWindow;

@interface EHBridge : NSObject
@property (assign) EHWindow *owner;
// Exposed to page JavaScript as window.__electronHostBridge.
- (NSString *)sendSync:(NSString *)payloadJSON;
- (void)send:(NSString *)payloadJSON;
- (void)log:(NSString *)message;
- (void)preloadFailed:(NSString *)message;
@end

@interface EHWindow : NSObject <NSWindowDelegate>
@property (readonly) NSInteger windowId;
@property (readonly) NSWindow *window;
@property (readonly) WebView *webView;
@property (assign) EHChannel *channel;
// Renderer runtime plus any app preload, injected on each navigation.
@property (copy) NSString *preloadSource;

- (id)initWithId:(NSInteger)windowId options:(NSDictionary *)options channel:(EHChannel *)channel;
- (NSString *)currentURL;
// Whether the page covers the title bar strip.
- (BOOL)hidesTitleBar;
// Stops the page and cuts every path back into this window.
- (void)teardown;
// Identifies the load in progress, so the app can tell which one an event is
// about when several follow each other closely.
@property (assign) NSInteger loadId;
- (void)loadURL:(NSString *)url;
- (void)applyOptions:(NSDictionary *)options;
// Electron's backgroundColor: what the app says is behind its page.
- (void)setDeclaredBackgroundColor:(NSColor *)color;
// Whether AppKit will let this window enter full screen.
- (void)setFullScreenable:(BOOL)fullScreenable;
- (BOOL)isFullScreenable;
- (NSString *)evaluateJavaScript:(NSString *)script;
- (void)dispatchToRenderer:(NSDictionary *)message;
@end
