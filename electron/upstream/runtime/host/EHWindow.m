#import "EHWindow.h"
#import <QuartzCore/QuartzCore.h>
#import "EHChannel.h"
#import "EHApp.h"

static NSString *EHJSONEncode(id object) {
    if (!object) return @"null";
    NSData *data = [NSJSONSerialization dataWithJSONObject:object options:0 error:NULL];
    if (!data) return @"null";
    return [[[NSString alloc] initWithData:data encoding:NSUTF8StringEncoding] autorelease];
}

static id EHJSONDecode(NSString *text) {
    if (![text isKindOfClass:[NSString class]]) return nil;
    NSData *data = [text dataUsingEncoding:NSUTF8StringEncoding];
    return data ? [NSJSONSerialization JSONObjectWithData:data options:0 error:NULL] : nil;
}

// A window's content view is laid out below its title bar, and this OS has no
// full-size content view to ask for instead, so the view that holds the page
// keeps the whole of the window's frame whatever it is handed. The page then
// lives inside the content view, which is where a window's content belongs:
// the resize border along the window's edges, the wider reach at its corners
// and its buttons all keep working, and none of it is reimplemented here.
@interface EHFullFrameView : NSView {
    NSColor *_declaredGround;   // the app's own backgroundColor, if it named one
    NSColor *_ground;           // what to paint while the page is held still
}
// Electron's backgroundColor, for an app that sets one.
- (void)setDeclaredGround:(NSColor *)color;
// The colour to stand in for the page for as long as it is being held still, so
// that what a drag uncovers beside it carries on from the page rather than
// interrupting it.
- (void)holdGroundOfPage:(NSView *)page;
- (void)releaseGround;
@end

// How far in from the corner the read is willing to look. It has to clear a
// page's own rounded corner, and there is no asking a page how round it is.
static const CGFloat EHPageCornerReach = 48.0;

// The colour a page ends on at its bottom-right. The page is made to draw the
// piece being read, and that happens with the mouse already down and the window
// not yet following it, so the piece is kept to the shortest run the read can
// work from: a strip the width of the window is a beat of stillness at the top
// of every drag. The read walks in from the corner, because a page's corner is
// usually rounded and the pixels in the curve are half background; the colour
// wanted is the first one the page painted outright.
static NSColor *EHEdgeColorOfPage(NSView *page) {
    NSRect bounds = [page bounds];
    if (NSIsEmptyRect(bounds)) return nil;
    // A page's bottommost row is at its highest y when it draws top-down, which
    // a page, being what it is, does.
    CGFloat bottom = [page isFlipped] ? NSMaxY(bounds) - 1 : NSMinY(bounds);
    CGFloat reach = MIN(NSWidth(bounds), EHPageCornerReach);
    NSRect strip = NSMakeRect(NSMaxX(bounds) - reach, bottom, reach, 1);
    NSBitmapImageRep *rep = [page bitmapImageRepForCachingDisplayInRect:strip];
    if (!rep || [rep pixelsWide] < 1 || [rep pixelsHigh] < 1) return nil;
    [page cacheDisplayInRect:strip toBitmapImageRep:rep];

    for (NSInteger x = [rep pixelsWide] - 1; x >= 0; x--) {
        NSColor *pixel = [rep colorAtX:x y:0];
        // A page drawing through its own compositing layers can answer with
        // nothing at all, and a window filled with nothing would only look
        // broken; something the app or the window can say stands in for it.
        if (pixel && [pixel alphaComponent] > 0.99) return pixel;
    }
    return nil;
}

@implementation EHFullFrameView

- (void)dealloc {
    [self releaseGround];
    [_declaredGround release];
    [super dealloc];
}

- (void)setDeclaredGround:(NSColor *)color {
    [color retain];
    [_declaredGround release];
    _declaredGround = color;
}

- (void)setFrameSize:(NSSize)size {
    NSWindow *window = [self window];
    [super setFrameSize:window ? [window frame].size : size];
}

- (void)holdGroundOfPage:(NSView *)page {
    [self releaseGround];
    // The page's own edge first. An app's backgroundColor answers a different
    // question — what lies behind the page — and only sometimes the same one:
    // Slack names white for behind a page whose edges are aubergine. The read
    // is of the very pixels the uncovered ground has to sit beside, so it wins,
    // and what the app named is what there is to fall back on.
    _ground = [(EHEdgeColorOfPage(page) ?: _declaredGround) retain];
}

- (void)releaseGround {
    [_ground release]; _ground = nil;
}

// The title bar this view stands in front of is still drawn underneath it, and
// a page held still while the window's edge is dragged stops covering it. The
// ground the page leaves is painted here, in the one colour the page ends on,
// so that a window opening up around its page opens onto the page's own edge
// rather than onto the title bar it was put here to replace. Before there is a
// page to take a colour from, the window's background colour is all there is.
- (void)drawRect:(NSRect)dirty {
    NSColor *ground = _ground ?: _declaredGround ?: [[self window] backgroundColor];
    if (!ground) return;
    [ground set];
    NSRectFillUsingOperation(dirty, NSCompositeSourceOver);
}

@end

// WebKit1 lays a page out synchronously whenever the view drawing it changes
// size, so dragging a window edge costs a full reflow per mouse move, which is
// what makes a live resize crawl. A page view holds the size it has for the
// length of the drag and takes the size it was last asked for once the drag is
// over: the window's edges still follow the mouse, the page inside them stays
// as it was, and the whole gesture costs one reflow.
@interface EHPageView : WebView {
    BOOL _frozen;
    BOOL _settingHeldFrame;
    NSRect _frameWhenFrozen;
    NSSize _parentSizeWhenFrozen;
}
- (void)setFrozen:(BOOL)frozen;
@end

@implementation EHPageView

// The frame a frozen page takes instead of the one it was handed: the size it
// already has, at the position that keeps its top-left corner against the
// top-left of what it was asked to fill. Cocoa measures from the bottom-left, so
// a page left where it is would sink as the window grew and hang its content off
// the bottom edge; a page grows downward from its top, and that is the corner
// worth holding still.
- (NSRect)heldFrameWithin:(NSRect)wanted {
    NSRect held = [self frame];
    held.origin.x = NSMinX(wanted);
    held.origin.y = [[self superview] isFlipped] ? NSMinY(wanted)
                                                : NSMaxY(wanted) - NSHeight(held);
    return held;
}

// The size a drag asks for is refused and the move that comes with it is kept.
// Sizes arriving during a drag mean different things depending on who sends
// them — autoresizing steps away from the frame the view has now, an NSWindow
// sizing its content view states a size outright — so none of them are added up;
// the size the page ends at is worked out once, at the end, from the only thing
// that is unambiguous, which is how much its parent grew.
//
// NSView is free to route a frame through any of these three, or none of them,
// so all three are answered, and the guard lets the call this one makes back
// into NSView pass through untouched rather than turning around here.
- (void)setFrame:(NSRect)frame {
    if (!_frozen || _settingHeldFrame) { [super setFrame:frame]; return; }
    _settingHeldFrame = YES;
    [super setFrame:[self heldFrameWithin:frame]];
    _settingHeldFrame = NO;
}

- (void)setFrameSize:(NSSize)size {
    if (!_frozen || _settingHeldFrame) { [super setFrameSize:size]; return; }
    NSRect wanted = [self frame];
    wanted.size = size;
    [self setFrame:wanted];
}

- (void)setFrameOrigin:(NSPoint)origin {
    if (!_frozen || _settingHeldFrame) { [super setFrameOrigin:origin]; return; }
    NSRect wanted = [self frame];
    wanted.origin = origin;
    [self setFrame:wanted];
}

- (void)setFrozen:(BOOL)frozen {
    if (_frozen == frozen) return;
    NSView *parent = [self superview];
    BOOL parentPaintsGround = [parent isKindOfClass:[EHFullFrameView class]];
    if (frozen) {
        // Before the flag, while the page is still the size the window is.
        if (parentPaintsGround) [(EHFullFrameView *)parent holdGroundOfPage:self];
        _frozen = YES;
        _frameWhenFrozen = [self frame];
        _parentSizeWhenFrozen = parent ? [parent bounds].size : [self frame].size;
        return;
    }
    _frozen = NO;
    if (parentPaintsGround) [(EHFullFrameView *)parent releaseGround];
    if (!parent || NSEqualSizes(_parentSizeWhenFrozen, [parent bounds].size)) return;
    // Back to where the drag found it, because AppKit's autoresizing reads the
    // frame a view has as the frame it had before the parent grew, and the
    // corner-holding above has moved it since.
    [super setFrame:_frameWhenFrozen];
    // AppKit's own autoresizing, run once for the whole gesture instead of once
    // per mouse move. The mask and the margins are read the way every skipped
    // step would have read them, so a page that fills its window and a view
    // pinned to one of its edges both land where they would have landed.
    [self resizeWithOldSuperviewSize:_parentSizeWhenFrozen];
    [self setNeedsDisplay:YES];
}

@end

// Every page in a window: the window's own, and any view hosted inside it.
static void EHSetPagesFrozen(NSView *view, BOOL frozen) {
    if ([view isKindOfClass:[EHPageView class]]) [(EHPageView *)view setFrozen:frozen];
    for (NSView *child in [view subviews]) EHSetPagesFrozen(child, frozen);
}

// EH_LIVE_RESIZE=1 lays the page out on every step of a drag instead, which is
// how Electron on an OS whose engine can afford it behaves.
static BOOL EHReflowsDuringLiveResize(void) {
    const char *value = getenv("EH_LIVE_RESIZE");
    return value && *value && strcmp(value, "0") != 0;
}

#pragma mark - Bridge exposed to page JavaScript

@implementation EHBridge

+ (BOOL)isSelectorExcludedFromWebScript:(SEL)selector {
    return !(selector == @selector(sendSync:) ||
             selector == @selector(send:) ||
             selector == @selector(log:) ||
             selector == @selector(preloadFailed:));
}

+ (NSString *)webScriptNameForSelector:(SEL)selector {
    if (selector == @selector(sendSync:)) return @"sendSync";
    if (selector == @selector(send:)) return @"send";
    if (selector == @selector(log:)) return @"log";
    if (selector == @selector(preloadFailed:)) return @"preloadFailed";
    return nil;
}

+ (BOOL)isKeyExcludedFromWebScript:(const char *)name { return YES; }

// Synchronous because WebKit1 dispatches WebScriptObject calls in-process on the
// calling thread; this is what makes ipcRenderer.sendSync faithful.
// Reports a preload failure the way Electron's preload-error event does.
- (void)preloadFailed:(NSString *)message {
    if (!_owner) return;
    [[_owner channel] emit:@"window.preloadError" payload:@{
        @"windowId": @([_owner windowId]), @"error": message ?: @""}];
}

- (NSString *)sendSync:(NSString *)payloadJSON {
    if (!_owner) return @"{}";
    id payload = EHJSONDecode(payloadJSON);
    if (!payload) return @"null";
    NSMutableDictionary *message = [NSMutableDictionary dictionaryWithDictionary:payload];
    message[@"windowId"] = @([_owner windowId]);
    id result = [[_owner channel] callSync:@"ipc.rendererSync" payload:message timeout:30.0];
    return EHJSONEncode(@{@"value": result ?: [NSNull null]});
}

- (void)send:(NSString *)payloadJSON {
    if (!_owner) return;
    id payload = EHJSONDecode(payloadJSON);
    if (!payload) return;
    NSMutableDictionary *message = [NSMutableDictionary dictionaryWithDictionary:payload];
    message[@"windowId"] = @([_owner windowId]);
    [[_owner channel] emit:@"ipc.rendererAsync" payload:message];
}

- (void)log:(NSString *)message { NSLog(@"[renderer] %@", message); }

@end

#pragma mark - Window

@implementation EHWindow {
    EHBridge *_bridge;
    BOOL _showWhenReady;
    BOOL _startsFullScreen;    // the app asked for fullscreen: true
    NSInteger _hostWindowId;   // non-zero when this is a view inside a window
    NSArray *_dragRegions;     // rects the page says drag the window
    NSArray *_controlRegions;  // rects inside those that do not
    id _dragMonitor;           // watches for presses that should move the window
    BOOL _hidesTitleBar;       // page covers the title bar strip
    BOOL _hidesWindowButtons;  // the app draws its own close and minimise
    BOOL _insetWindowButtons;  // the buttons sit further in, as hiddenInset does
    NSView *_cornerClip;       // clips the page to the window's rounded top
}

- (id)initWithId:(NSInteger)windowId options:(NSDictionary *)options channel:(EHChannel *)channel {
    if (!(self = [super init])) return nil;
    _windowId = windowId;
    _channel = channel;

    CGFloat width = [options[@"width"] doubleValue] ?: 800;
    CGFloat height = [options[@"height"] doubleValue] ?: 600;

    // An app asks for a hidden title bar either by naming a style or by asking
    // for no frame at all. Both keep a real titled window here — that is what
    // draws the rounded corners, the shadow and the window buttons — and the
    // page is laid over the whole of it, including the title bar strip.
    NSString *titleBarStyle = [options[@"titleBarStyle"] isKindOfClass:[NSString class]]
        ? options[@"titleBarStyle"] : nil;
    BOOL wantsFrame = options[@"frame"] ? [options[@"frame"] boolValue] : YES;
    _hidesTitleBar = !wantsFrame ||
        [titleBarStyle isEqualToString:@"hidden"] ||
        [titleBarStyle isEqualToString:@"hiddenInset"] ||
        [titleBarStyle isEqualToString:@"customButtonsOnHover"];
    // A named title bar style keeps the window buttons — that is the whole
    // point of "hidden": no title bar, but the buttons stay. Only an app that
    // asks for no frame at all and names no style is drawing its own.
    _hidesWindowButtons = !wantsFrame && !titleBarStyle;
    _insetWindowButtons = [titleBarStyle isEqualToString:@"hiddenInset"];
    // Apps that ask for a frameless window still get a title bar here. This OS
    // has no full-size content view, and WebKit does not honour
    // -webkit-app-region, so a frameless window would have no way to be moved,
    // no working close or minimise buttons, and square corners. A real title bar
    // costs a strip of height and gets all of that right.
    NSUInteger style = NSTitledWindowMask | NSClosableWindowMask |
                       NSMiniaturizableWindowMask | NSResizableWindowMask;

    // A view lives inside another window's content view instead of owning a
    // window, which is what BrowserView and WebContentsView are.
    _hostWindowId = options[@"hostedInWindowId"] ?
        [options[@"hostedInWindowId"] integerValue] : 0;
    if (!_hostWindowId) {
        _window = [[NSWindow alloc] initWithContentRect:NSMakeRect(0, 0, width, height)
                                              styleMask:style
                                                backing:NSBackingStoreBuffered
                                                  defer:NO];
        [_window setDelegate:self];
        [_window setReleasedWhenClosed:NO];
        [_window center];
        [self setFullScreenable:YES];
    }

    _webView = [[EHPageView alloc] initWithFrame:NSMakeRect(0, 0, width, height)
                                       frameName:nil groupName:@"electron-webkit"];
    // Every request the page makes carries the user agent an Electron build of
    // this app would have sent, rather than the engine's own, which names
    // Safari. Servers do read it. An app that sets its own through
    // webContents.setUserAgent replaces this afterwards.
    const char *defaultUserAgent = getenv("EH_DEFAULT_UA");
    if (defaultUserAgent && *defaultUserAgent)
        [_webView setCustomUserAgent:[NSString stringWithUTF8String:defaultUserAgent]];
    [_webView setAutoresizingMask:NSViewWidthSizable | NSViewHeightSizable];
    [_webView setFrameLoadDelegate:self];
    [_webView setUIDelegate:self];
    [_webView setPolicyDelegate:self];
    [_webView setDownloadDelegate:[NSApp delegate]];
    [_webView setResourceLoadDelegate:self];
    // A window with no title bar of its own is moved by dragging whatever the
    // page nominates, and WebKit reports those areas through its Dashboard
    // machinery, which has to be switched on for a page to be measured at all.
    // The behaviours named here are the ones that make it report:
    //   0 AlwaysSendMouseEventsToAllWindows  1 AlwaysSendActiveNullEventsToPlugIns
    //   3 AllowWheelScrolling                4 UseBackwardCompatibilityMode
    // EH_DASHBOARD_REGIONS overrides the set, for looking into region problems.
    const char *dashboardMode = getenv("EH_DASHBOARD_REGIONS");
    if ((dashboardMode || _hidesTitleBar) &&
        [_webView respondsToSelector:@selector(_setDashboardBehavior:to:)]) {
        if (!dashboardMode) dashboardMode = "0134";
        if (strcmp(dashboardMode, "none") != 0) {
            for (const char *cursor = dashboardMode; *cursor; cursor++) {
                if (*cursor < '0' || *cursor > '9') continue;
                [_webView _setDashboardBehavior:(NSUInteger)(*cursor - '0') to:YES];
            }
        }
        if (getenv("EH_DEBUG"))
            NSLog(@"[host] window drag regions enabled");

        // A press that lands on a region the page declared as draggable moves
        // the window instead of reaching the page.
        EHWindow *window = self;
        _dragMonitor = [[NSEvent addLocalMonitorForEventsMatchingMask:NSLeftMouseDownMask
            handler:^NSEvent *(NSEvent *event) {
                if ([event window] != [window window]) return event;
                if (![window pointDragsWindow:[event locationInWindow]]) return event;
                [window dragWindowFromEvent:event];
                return nil;
            }] retain];
    }
    if (_window && _hidesTitleBar) {
        [self layerContentOverTitleBar];
    } else if (_window) {
        [_window setContentView:_webView];
    } else {
        [_webView setAutoresizingMask:NSViewNotSizable];
        EHWindow *host = [(EHApp *)[NSApp delegate] windowWithId:_hostWindowId];
        [[[host window] contentView] addSubview:_webView];
    }

    _bridge = [[EHBridge alloc] init];
    [_bridge setOwner:self];

    [self configurePreferences:options];
    [self applyOptions:options];
    return self;
}

- (void)dealloc {
    [self teardown];
    [_bridge release]; [_webView release]; [_window release]; [_preloadSource release];

    [super dealloc];
}

// Stops the page and cuts every path back into this object. The page's own
// timers can fire after this window has gone, and the bridge they call through
// holds no reference of its own.
- (void)teardown {
    [_bridge setOwner:nil];
    [[_webView mainFrame] stopLoading];
    [_webView setFrameLoadDelegate:nil];
    [_webView setUIDelegate:nil];
    [_webView setPolicyDelegate:nil];
    [_webView setResourceLoadDelegate:nil];
    [_webView setDownloadDelegate:nil];
    [_webView removeFromSuperview];
    [_window setDelegate:nil];
    if (_dragMonitor) {
        [NSEvent removeMonitor:_dragMonitor];
        [_dragMonitor release]; _dragMonitor = nil;
    }
}

- (void)configurePreferences:(NSDictionary *)options {
    WebPreferences *prefs = [_webView preferences];
    [prefs setJavaScriptEnabled:YES];
    [prefs setJavaScriptCanOpenWindowsAutomatically:YES];
    [prefs setLocalStorageEnabled:YES];
    [prefs setDatabasesEnabled:YES];
    [prefs setOfflineWebApplicationCacheEnabled:YES];
    [prefs setUsesPageCache:NO];
    if ([prefs respondsToSelector:@selector(setDeveloperExtrasEnabled:)])
        [prefs setDeveloperExtrasEnabled:YES];
    if ([prefs respondsToSelector:@selector(setAcceleratedCompositingEnabled:)])
        [prefs setAcceleratedCompositingEnabled:YES];
    if ([prefs respondsToSelector:@selector(setWebGLEnabled:)])
        [prefs setWebGLEnabled:YES];
    if ([prefs respondsToSelector:@selector(setMediaSourceEnabled:)])
        [prefs setMediaSourceEnabled:YES];
    if ([prefs respondsToSelector:@selector(setFetchAPIEnabled:)])
        [prefs setFetchAPIEnabled:YES];
    // Electron's webSecurity:false maps onto the WebPreferences SPI directly.
    NSDictionary *webPreferences = options[@"webPreferences"];
    if ([webPreferences isKindOfClass:[NSDictionary class]] &&
        webPreferences[@"webSecurity"] && ![webPreferences[@"webSecurity"] boolValue]) {
        if ([prefs respondsToSelector:@selector(setWebSecurityEnabled:)])
            [prefs setWebSecurityEnabled:NO];
        if ([prefs respondsToSelector:@selector(setAllowUniversalAccessFromFileURLs:)])
            [prefs setAllowUniversalAccessFromFileURLs:YES];
        if ([prefs respondsToSelector:@selector(setAllowFileAccessFromFileURLs:)])
            [prefs setAllowFileAccessFromFileURLs:YES];
    }
}

// Accepts #rgb, #rrggbb and #aarrggbb, the forms Electron takes.
+ (NSColor *)colorFromCSS:(id)value {
    if (![value isKindOfClass:[NSString class]]) return nil;
    NSString *hex = [(NSString *)value stringByTrimmingCharactersInSet:
        [NSCharacterSet whitespaceCharacterSet]];
    if ([hex hasPrefix:@"#"]) hex = [hex substringFromIndex:1];
    if ([hex length] == 3) {
        NSMutableString *expanded = [NSMutableString string];
        for (NSUInteger i = 0; i < 3; i++)
            [expanded appendFormat:@"%C%C", [hex characterAtIndex:i], [hex characterAtIndex:i]];
        hex = expanded;
    }
    if ([hex length] != 6 && [hex length] != 8) return nil;
    unsigned int packed = 0;
    if (![[NSScanner scannerWithString:hex] scanHexInt:&packed]) return nil;
    CGFloat alpha = 1.0, red, green, blue;
    if ([hex length] == 8) {
        alpha = ((packed >> 24) & 0xff) / 255.0;
        red = ((packed >> 16) & 0xff) / 255.0;
        green = ((packed >> 8) & 0xff) / 255.0;
        blue = (packed & 0xff) / 255.0;
    } else {
        red = ((packed >> 16) & 0xff) / 255.0;
        green = ((packed >> 8) & 0xff) / 255.0;
        blue = (packed & 0xff) / 255.0;
    }
    return [NSColor colorWithCalibratedRed:red green:green blue:blue alpha:alpha];
}

// Electron's backgroundColor is what the app says is behind its page, so it is
// also what stands in for the page while the page is held still through a drag.
// A window always has a background colour of some sort, which is why the one the
// app named is kept apart from it rather than read back off the window.
- (void)setDeclaredBackgroundColor:(NSColor *)color {
    if (!color) return;
    [_window setBackgroundColor:color];
    NSView *pageHost = [_webView superview];
    if ([pageHost isKindOfClass:[EHFullFrameView class]])
        [(EHFullFrameView *)pageHost setDeclaredGround:color];
}

- (void)applyOptions:(NSDictionary *)options {
    if (options[@"title"]) [_window setTitle:options[@"title"]];
    if (options[@"show"]) _showWhenReady = [options[@"show"] boolValue];
    else _showWhenReady = YES;
    if (options[@"alwaysOnTop"] && [options[@"alwaysOnTop"] boolValue])
        [_window setLevel:NSFloatingWindowLevel];
    // Electron's backgroundColor paints the window behind the page. It shows
    // wherever the page does not: during load, and in the corners of apps that
    // round their own root element expecting a frameless window.
    NSColor *background = [EHWindow colorFromCSS:options[@"backgroundColor"]];
    if (background) {
        [self setDeclaredBackgroundColor:background];
        [_webView setDrawsBackground:YES];
    }
    NSNumber *minWidth = options[@"minWidth"], *minHeight = options[@"minHeight"];
    if (minWidth || minHeight)
        [_window setContentMinSize:NSMakeSize([minWidth doubleValue], [minHeight doubleValue])];
    if (options[@"fullscreenable"])
        [self setFullScreenable:[options[@"fullscreenable"] boolValue]];
    if (options[@"fullscreen"]) _startsFullScreen = [options[@"fullscreen"] boolValue];
}

// A window enters AppKit's full screen only if it declares that it can. Without
// this, toggleFullScreen: does nothing and the green button only zooms.
- (void)setFullScreenable:(BOOL)fullScreenable {
    NSUInteger behavior = [_window collectionBehavior] &
        ~(NSWindowCollectionBehaviorFullScreenPrimary |
          NSWindowCollectionBehaviorFullScreenAuxiliary);
    [_window setCollectionBehavior:behavior | (fullScreenable
        ? NSWindowCollectionBehaviorFullScreenPrimary
        : NSWindowCollectionBehaviorFullScreenAuxiliary)];
}

- (BOOL)isFullScreenable {
    return ([_window collectionBehavior] & NSWindowCollectionBehaviorFullScreenPrimary) != 0;
}

- (void)loadURL:(NSString *)url {
    NSURL *target = [NSURL URLWithString:url];
    if (!target) { NSLog(@"[host] bad URL: %@", url); return; }
    [[_webView mainFrame] loadRequest:[NSURLRequest requestWithURL:target]];
}

- (NSString *)evaluateJavaScript:(NSString *)script {
    return [_webView stringByEvaluatingJavaScriptFromString:script];
}

- (void)dispatchToRenderer:(NSDictionary *)message {
    NSString *script = [NSString stringWithFormat:
        @"(function(){ try { window.__electronRuntime && window.__electronRuntime.dispatch(%@); } catch(e) { } })()",
        EHJSONEncode(message)];
    [_webView stringByEvaluatingJavaScriptFromString:script];
}

#pragma mark - WebFrameLoadDelegate

// Injected before any page script runs, which is the WebKit1 equivalent of a
// preload script.
- (void)webView:(WebView *)sender didClearWindowObject:(WebScriptObject *)windowObject
       forFrame:(WebFrame *)frame {
    [windowObject setValue:_bridge forKey:@"__electronHostBridge"];
    // A window with no title bar of its own is moved by dragging whatever the
    // page nominates, so the page's runtime is told to translate those
    // declarations into the ones this engine understands.
    if (_hidesTitleBar) {
        [sender stringByEvaluatingJavaScriptFromString:@"window.__electronDragRegions=true"];
        if (getenv("EH_DRAG_REGION_DEBUG"))
            [sender stringByEvaluatingJavaScriptFromString:
                @"window.__electronDragRegionsDebug=true"];
    }
    if ([_preloadSource length] > 0)
        [sender stringByEvaluatingJavaScriptFromString:_preloadSource];
}

- (void)webView:(WebView *)sender didFinishLoadForFrame:(WebFrame *)frame {
    if (frame != [sender mainFrame]) return;
    // The page is now the current document, so its drag regions can be read.
    if (_hidesTitleBar)
        [sender stringByEvaluatingJavaScriptFromString:
            @"window.__electronScanDragRegions&&window.__electronScanDragRegions()"];
    if (getenv("EH_DEBUG")) {
        NSString *cookies = [sender stringByEvaluatingJavaScriptFromString:
            @"(document.cookie||'').split('; ').map(function(c){return c.split('=')[0];}).join(',')"];
        NSLog(@"[host] window %ld loaded %@ | cookies: %@", (long)_windowId,
              [self urlForFrame:frame],
              [cookies length] ? cookies : @"(none visible to JS)");
    }
    [_channel emit:@"window.didFinishLoad" payload:@{
        @"windowId": @(_windowId), @"loadId": @(_loadId),
        @"url": [self currentURL] ?: @""}];
    // EH_FORCE_SHOW reveals windows the app created hidden and never showed,
    // which is how a stalled startup handshake is diagnosed.
    BOOL forceShow = getenv("EH_FORCE_SHOW") != NULL;
    if ((_showWhenReady || forceShow) && ![_window isVisible]) [self showWindow];
}

// Navigation lifecycle. Apps drive auth and routing off these, so a converted
// app that never sees them silently stops mid-flow.
- (NSString *)urlForFrame:(WebFrame *)frame {
    NSURLRequest *request = [[frame dataSource] request];
    NSString *url = [[request URL] absoluteString];
    return url ?: @"";
}

- (void)webView:(WebView *)sender didStartProvisionalLoadForFrame:(WebFrame *)frame {
    if (frame != [sender mainFrame]) return;
    [_channel emit:@"window.didStartLoading" payload:@{@"windowId": @(_windowId)}];
}

- (void)webView:(WebView *)sender didCommitLoadForFrame:(WebFrame *)frame {
    if (frame != [sender mainFrame]) return;
    [_channel emit:@"window.didNavigate" payload:@{
        @"windowId": @(_windowId), @"url": [self urlForFrame:frame]}];
}

- (void)webView:(WebView *)sender didChangeLocationWithinPageForFrame:(WebFrame *)frame {
    if (frame != [sender mainFrame]) return;
    [_channel emit:@"window.didNavigateInPage" payload:@{
        @"windowId": @(_windowId), @"url": [self urlForFrame:frame]}];
}

- (void)webView:(WebView *)sender willPerformClientRedirectToURL:(NSURL *)url
          delay:(NSTimeInterval)delay fireDate:(NSDate *)date forFrame:(WebFrame *)frame {
    if (frame != [sender mainFrame]) return;
    [_channel emit:@"window.willRedirect" payload:@{
        @"windowId": @(_windowId), @"url": [url absoluteString] ?: @""}];
}

- (void)webView:(WebView *)sender didFailLoadWithError:(NSError *)error forFrame:(WebFrame *)frame {
    if (frame != [sender mainFrame]) return;
    NSString *failingURL = [[error userInfo] objectForKey:NSURLErrorFailingURLStringErrorKey];
    [_channel emit:@"window.didFailLoad" payload:@{
        @"windowId": @(_windowId),
        @"loadId": @(_loadId),
        @"errorCode": @([error code]),
        @"errorDescription": [error localizedDescription] ?: @"",
        @"url": failingURL ?: [self urlForFrame:frame] ?: @""}];
}

- (void)webView:(WebView *)sender didFailProvisionalLoadWithError:(NSError *)error forFrame:(WebFrame *)frame {
    [self webView:sender didFailLoadWithError:error forFrame:frame];
}

- (void)webView:(WebView *)sender didReceiveTitle:(NSString *)title forFrame:(WebFrame *)frame {
    if (frame != [sender mainFrame]) return;
    [_window setTitle:title ?: @""];
    [_channel emit:@"window.pageTitleUpdated" payload:@{@"windowId": @(_windowId), @"title": title ?: @""}];
}

#pragma mark - WebUIDelegate

- (void)webView:(WebView *)sender runJavaScriptAlertPanelWithMessage:(NSString *)message
        initiatedByFrame:(WebFrame *)frame {
    NSAlert *alert = [[[NSAlert alloc] init] autorelease];
    [alert setMessageText:message ?: @""];
    [alert runModal];
}

- (BOOL)webView:(WebView *)sender runJavaScriptConfirmPanelWithMessage:(NSString *)message
        initiatedByFrame:(WebFrame *)frame {
    NSAlert *alert = [[[NSAlert alloc] init] autorelease];
    [alert setMessageText:message ?: @""];
    [alert addButtonWithTitle:@"OK"];
    [alert addButtonWithTitle:@"Cancel"];
    return [alert runModal] == NSAlertFirstButtonReturn;
}

- (void)webView:(WebView *)sender setStatusText:(NSString *)text { }

- (NSArray *)webView:(WebView *)sender contextMenuItemsForElement:(NSDictionary *)element
    defaultMenuItems:(NSArray *)defaultMenuItems {
    NSURL *linkURL = element[@"WebElementLinkURL"];
    NSURL *imageURL = element[@"WebElementImageURL"];
    NSString *selection = [sender stringByEvaluatingJavaScriptFromString:
        @"(window.getSelection && window.getSelection().toString()) || ''"];
    [_channel emit:@"window.contextMenu" payload:@{
        @"windowId": @(_windowId),
        @"linkURL": [linkURL absoluteString] ?: @"",
        @"srcURL": [imageURL absoluteString] ?: @"",
        @"selectionText": selection ?: @"",
        @"isEditable": @([[element[@"WebElementIsSelected"] class] isSubclassOfClass:[NSNumber class]]
                         ? [element[@"WebElementIsSelected"] boolValue] : NO)}];
    return defaultMenuItems;
}

// window.open and target=_blank. Electron apps route these to the browser; with
// no window-open handler implemented, opening externally is the useful default.
- (WebView *)webView:(WebView *)sender createWebViewWithRequest:(NSURLRequest *)request {
    NSURL *url = [request URL];
    if (!url) return nil;
    // The app decides: it may want its own window, or the browser.
    id decision = [_channel callSync:@"window.openRequest" payload:@{
        @"windowId": @(_windowId), @"url": [url absoluteString] ?: @""} timeout:5.0];
    NSString *action = [decision isKindOfClass:[NSDictionary class]] ? decision[@"action"] : nil;
    if ([action isEqualToString:@"deny"]) return nil;
    [[NSWorkspace sharedWorkspace] openURL:url];
    return nil;
}

- (void)webView:(WebView *)sender decidePolicyForNavigationAction:(NSDictionary *)actionInformation
        request:(NSURLRequest *)request frame:(WebFrame *)frame
        decisionListener:(id<WebPolicyDecisionListener>)listener {
    if (frame == [sender mainFrame]) {
        [_channel emit:@"window.willNavigate" payload:@{
            @"windowId": @(_windowId), @"url": [[request URL] absoluteString] ?: @""}];
    }
    [listener use];
}

// Content the engine cannot display becomes a download, which is what a
// browser does and what apps expect when a user clicks a file link.
- (void)webView:(WebView *)sender decidePolicyForMIMEType:(NSString *)type
        request:(NSURLRequest *)request frame:(WebFrame *)frame
        decisionListener:(id<WebPolicyDecisionListener>)listener {
    // A server can ask for a download regardless of type, and apps rely on that
    // for file links; the engine on its own would just display an image or PDF.
    BOOL attachment = NO;
    NSURLResponse *response = [[frame provisionalDataSource] response];
    if ([response isKindOfClass:[NSHTTPURLResponse class]]) {
        NSString *disposition = [[(NSHTTPURLResponse *)response allHeaderFields]
                                 objectForKey:@"Content-Disposition"];
        attachment = [[disposition lowercaseString] hasPrefix:@"attachment"];
    }
    if (getenv("EH_DEBUG"))
        NSLog(@"[host] MIME policy: %@ canShow=%d attachment=%d",
              type, (int)[WebView canShowMIMEType:type], (int)attachment);
    if (attachment || ![WebView canShowMIMEType:type]) {
        // Handing this to WebKit would tie the download to this web view, and
        // apps routinely close the window that started it the moment the load
        // reports failure. Owning the download here lets it outlive the window.
        [(EHApp *)[NSApp delegate] beginDownloadWithRequest:request];
        [listener ignore];
        return;
    }
    [listener use];
}

- (void)webView:(WebView *)sender decidePolicyForNewWindowAction:(NSDictionary *)actionInformation
        request:(NSURLRequest *)request newFrameName:(NSString *)frameName
        decisionListener:(id<WebPolicyDecisionListener>)listener {
    NSURL *url = [request URL];
    if (url) [[NSWorkspace sharedWorkspace] openURL:url];
    [listener ignore];
}

// Page console output, including uncaught exceptions, so a renderer that fails
// silently can be diagnosed.
- (void)webView:(WebView *)sender addMessageToConsole:(NSDictionary *)message
     withSource:(NSString *)source {
    NSLog(@"[console] %@:%@ %@",
          message[@"sourceURL"] ?: source ?: @"?",
          message[@"lineNumber"] ?: @"?",
          message[@"message"] ?: message);
}

- (void)webView:(WebView *)sender addMessageToConsole:(NSDictionary *)message {
    [self webView:sender addMessageToConsole:message withSource:nil];
}

#pragma mark - Window lifecycle

- (void)showWindow {
    [_window makeKeyAndOrderFront:nil];
    [NSApp activateIgnoringOtherApps:YES];
    // A window can only be sent full screen once it is on screen.
    if (_startsFullScreen && ([_window styleMask] & NSFullScreenWindowMask) == 0)
        [_window toggleFullScreen:nil];
}

- (BOOL)windowShouldClose:(id)sender {
    [_channel emit:@"window.close" payload:@{@"windowId": @(_windowId)}];
    return YES;
}

- (void)windowWillClose:(NSNotification *)notification {
    [_channel emit:@"window.closed" payload:@{@"windowId": @(_windowId)}];
}

// A drag of a window's edge is one gesture rather than a stream of sizes: the
// pages in the window hold still for its length and lay out once at the end.
- (void)windowWillStartLiveResize:(NSNotification *)notification {
    if (EHReflowsDuringLiveResize()) return;
    NSView *contentView = [_window contentView];
    EHSetPagesFrozen([contentView superview] ?: contentView, YES);
}

- (void)windowDidEndLiveResize:(NSNotification *)notification {
    NSView *contentView = [_window contentView];
    EHSetPagesFrozen([contentView superview] ?: contentView, NO);
}

- (void)windowDidResize:(NSNotification *)notification {
    [self updateCornerMask];

    // A window that is not opaque has its shadow traced from what it has
    // actually drawn, and nothing has been drawn yet at this point, so the
    // shadow is asked for again once the first frame is on screen.
    [_window setHasShadow:YES];
    [_channel emit:@"window.resize" payload:[self framePayload]];
}

- (void)windowDidMove:(NSNotification *)notification {
    [_channel emit:@"window.move" payload:[self framePayload]];
}

// Bounds are the window's own rectangle, counted from the top left; Cocoa
// counts frames from the bottom left.
- (NSDictionary *)framePayload {
    NSRect frame = [_window frame];
    CGFloat screenHeight = [[NSScreen mainScreen] frame].size.height;
    return @{@"windowId": @(_windowId),
             @"width": @(frame.size.width), @"height": @(frame.size.height),
             @"x": @(frame.origin.x),
             @"y": @(screenHeight - NSMaxY(frame))};
}

- (void)windowDidEnterFullScreen:(NSNotification *)notification {
    [_channel emit:@"window.enterFullScreen" payload:@{@"windowId": @(_windowId)}];
}

- (void)windowDidExitFullScreen:(NSNotification *)notification {
    [_channel emit:@"window.leaveFullScreen" payload:@{@"windowId": @(_windowId)}];
}

- (void)windowDidMiniaturize:(NSNotification *)notification {
    [_channel emit:@"window.minimize" payload:@{@"windowId": @(_windowId)}];
}

- (void)windowDidDeminiaturize:(NSNotification *)notification {
    [_channel emit:@"window.restore" payload:@{@"windowId": @(_windowId)}];
}

// Cocoa's zoom covers both directions, so the current state decides which
// Electron event this is.
- (BOOL)windowShouldZoom:(NSWindow *)window toFrame:(NSRect)newFrame {
    [_channel emit:([window isZoomed] ? @"window.unmaximize" : @"window.maximize")
           payload:@{@"windowId": @(_windowId)}];
    return YES;
}

- (void)windowDidBecomeKey:(NSNotification *)notification {
    [_channel emit:@"window.focus" payload:@{@"windowId": @(_windowId)}];
}

- (void)windowDidResignKey:(NSNotification *)notification {
    [_channel emit:@"window.blur" payload:@{@"windowId": @(_windowId)}];
}

#pragma mark - resource loading

// WebKit asks about every resource the page loads, which is where the app's
// webRequest listeners get their say. The app side is only consulted when it
// has a listener whose filter matches, so pages with no listeners load at full
// speed.

// The URL the main frame is showing, which is authoritative however the page
// was reached — a load, a redirect, or a step through the back/forward list.
- (BOOL)hidesTitleBar { return _hidesTitleBar; }

- (NSString *)currentURL {
    return [_webView mainFrameURL] ?: @"";
}

// A cancelled request is pointed at an empty document rather than dropped.
// Returning nil does stop the load, but the frame goes on waiting for a
// resource that never reports back, so the page never finishes loading.
- (NSURLRequest *)cancelledRequest {
    return [NSURLRequest requestWithURL:[NSURL URLWithString:@"data:text/plain,"]];
}

// A request's kind, named the way webRequest names it.
- (NSString *)resourceTypeForRequest:(NSURLRequest *)request dataSource:(WebDataSource *)source {
    if (source && [[source request] isEqual:request]) return @"mainFrame";
    NSString *accept = [request valueForHTTPHeaderField:@"Accept"] ?: @"";
    if ([accept rangeOfString:@"text/css"].location != NSNotFound) return @"stylesheet";
    if ([accept rangeOfString:@"image/"].location != NSNotFound) return @"image";
    NSString *path = [[[request URL] path] pathExtension];
    if ([path isEqualToString:@"js"]) return @"script";
    if ([path isEqualToString:@"css"]) return @"stylesheet";
    if ([@[@"png", @"jpg", @"jpeg", @"gif", @"svg", @"webp", @"ico"] containsObject:path])
        return @"image";
    if ([@[@"woff", @"woff2", @"ttf", @"otf"] containsObject:path]) return @"font";
    return @"xhr";
}

- (NSDictionary *)describeRequest:(NSURLRequest *)request
                       dataSource:(WebDataSource *)source
                       identifier:(id)identifier {
    return @{
        @"windowId": @(_windowId),
        @"requestId": [NSString stringWithFormat:@"%lu", (unsigned long)[identifier hash]],
        @"url": [[request URL] absoluteString] ?: @"",
        @"method": [request HTTPMethod] ?: @"GET",
        @"resourceType": [self resourceTypeForRequest:request dataSource:source],
        @"requestHeaders": [request allHTTPHeaderFields] ?: @{},
    };
}

- (NSURLRequest *)webView:(WebView *)sender
                 resource:(id)identifier
          willSendRequest:(NSURLRequest *)request
         redirectResponse:(NSURLResponse *)redirectResponse
           fromDataSource:(WebDataSource *)source {
    EHApp *app = (EHApp *)[NSApp delegate];
    NSString *url = [[request URL] absoluteString] ?: @"";

    if ([app hasWebRequestListenerFor:@"beforeRequest" url:url]) {
        NSDictionary *reply = [app askWebRequest:@"beforeRequest"
                                         details:[self describeRequest:request
                                                            dataSource:source
                                                            identifier:identifier]];
        if ([reply[@"cancel"] boolValue]) return [self cancelledRequest];
        NSString *redirect = reply[@"redirectURL"];
        if ([redirect length] && ![redirect isEqualToString:url]) {
            NSMutableURLRequest *moved = [[request mutableCopy] autorelease];
            [moved setURL:[NSURL URLWithString:redirect]];
            request = moved;
            url = redirect;
        }
    }

    if ([app hasWebRequestListenerFor:@"beforeSendHeaders" url:url]) {
        NSDictionary *reply = [app askWebRequest:@"beforeSendHeaders"
                                         details:[self describeRequest:request
                                                            dataSource:source
                                                            identifier:identifier]];
        if ([reply[@"cancel"] boolValue]) return [self cancelledRequest];
        NSDictionary *headers = reply[@"requestHeaders"];
        if ([headers isKindOfClass:[NSDictionary class]]) {
            NSMutableURLRequest *rewritten = [[request mutableCopy] autorelease];
            for (NSString *name in [request allHTTPHeaderFields])
                if (!headers[name]) [rewritten setValue:nil forHTTPHeaderField:name];
            for (NSString *name in headers)
                [rewritten setValue:[headers[name] description] forHTTPHeaderField:name];
            request = rewritten;
        }
    }

    [app noteWebRequest:@"sendHeaders"
                details:[self describeRequest:request dataSource:source identifier:identifier]];
    return request;
}

- (void)webView:(WebView *)sender
       resource:(id)identifier
didReceiveResponse:(NSURLResponse *)response
 fromDataSource:(WebDataSource *)source {
    EHApp *app = (EHApp *)[NSApp delegate];
    NSString *url = [[response URL] absoluteString] ?: @"";
    if (![app hasWebRequestListenerFor:@"headersReceived" url:url] &&
        ![app hasWebRequestListenerFor:@"responseStarted" url:url]) return;

    NSHTTPURLResponse *http = [response isKindOfClass:[NSHTTPURLResponse class]] ?
        (NSHTTPURLResponse *)response : nil;
    NSMutableDictionary *details = [NSMutableDictionary dictionaryWithDictionary:@{
        @"windowId": @(_windowId),
        @"requestId": [NSString stringWithFormat:@"%lu", (unsigned long)[identifier hash]],
        @"url": url,
        @"statusCode": @(http ? [http statusCode] : 200),
        @"responseHeaders": http ? ([http allHeaderFields] ?: @{}) : @{},
        @"resourceType": [self resourceTypeForRequest:[source request] dataSource:source],
    }];
    if ([app hasWebRequestListenerFor:@"headersReceived" url:url])
        [app askWebRequest:@"headersReceived" details:details];
    [app noteWebRequest:@"responseStarted" details:details];
}

- (void)webView:(WebView *)sender
       resource:(id)identifier
didFinishLoadingFromDataSource:(WebDataSource *)source {
    [(EHApp *)[NSApp delegate] noteWebRequest:@"completed" details:@{
        @"windowId": @(_windowId),
        @"requestId": [NSString stringWithFormat:@"%lu", (unsigned long)[identifier hash]],
        @"url": [[[source request] URL] absoluteString] ?: @"",
    }];
}

- (void)webView:(WebView *)sender
       resource:(id)identifier
didFailLoadingWithError:(NSError *)error
 fromDataSource:(WebDataSource *)source {
    [(EHApp *)[NSApp delegate] noteWebRequest:@"errorOccurred" details:@{
        @"windowId": @(_windowId),
        @"requestId": [NSString stringWithFormat:@"%lu", (unsigned long)[identifier hash]],
        @"url": [[[source request] URL] absoluteString] ?: @"",
        @"error": [error localizedDescription] ?: @"net::ERR_FAILED",
    }];
}

#pragma mark - hidden title bar

// This OS has no full-size content view, so the page is put into the window's
// own content view, grown to span the whole window including the title bar
// strip. The window stays a titled one, so its rounded corners, its shadow and
// its resize border are all still the system's own; the buttons are lifted back
// above the page so they stay visible and clickable.
- (void)layerContentOverTitleBar {
    NSView *frameView = [[_window contentView] superview];
    if (!frameView) { [_window setContentView:_webView]; return; }

    // The window was sized as though a title bar would take a strip of it.
    NSRect frame = [_window frame];
    NSRect content = [_window contentRectForFrameRect:frame];
    frame.size.height -= NSHeight(frame) - NSHeight(content);
    [_window setFrame:frame display:NO];
    [_window center];

    // The window's content view is grown to the whole of the frame and the page
    // fills it, so the page covers the title bar strip as well as the area
    // below it. The page is inside the content view rather than beside it,
    // which is what leaves the window resizing from its own edges and corners.
    EHFullFrameView *pageHost =
        [[[EHFullFrameView alloc] initWithFrame:[frameView bounds]] autorelease];
    [_window setContentView:pageHost];
    [pageHost setFrame:[frameView bounds]];
    // Over the title bar's own decoration, which the page is replacing.
    [frameView addSubview:pageHost positioned:NSWindowAbove relativeTo:nil];
    [_webView setFrame:[pageHost bounds]];
    [_webView setAutoresizingMask:NSViewWidthSizable | NSViewHeightSizable];
    [pageHost addSubview:_webView];

    // The window's bottom corners are clipped for us, but its top corners were
    // drawn by the title bar this page is now covering, so the page has to be
    // clipped to the same curve or the window gains square shoulders.
    // The mask goes on the window's own frame view: clipping just the page
    // uncovers what the frame paints underneath, which is what showed as a
    // white notch in the corner. The window itself stays opaque: made
    // see-through instead, it loses its shadow.
    _cornerClip = frameView;
    [_cornerClip setWantsLayer:YES];
    [self updateCornerMask];

    if (getenv("EH_DEBUG"))
        NSLog(@"[host] window %ld covers its title bar (buttons %@)", (long)_windowId,
              _hidesWindowButtons ? @"hidden" : @"kept");
    NSArray *buttons = @[@(NSWindowCloseButton), @(NSWindowMiniaturizeButton),
                         @(NSWindowZoomButton)];
    for (NSNumber *which in buttons) {
        NSButton *button = [_window standardWindowButton:[which unsignedIntegerValue]];
        if (!button) continue;
        if (_hidesWindowButtons) { [button setHidden:YES]; continue; }
        if (_insetWindowButtons) {
            NSRect box = [button frame];
            box.origin.x += 6;
            box.origin.y -= 3;
            [button setFrame:box];
        }
        [button removeFromSuperview];
        [frameView addSubview:button positioned:NSWindowAbove relativeTo:pageHost];
    }
}

// Rebuilds the rounded-top mask. Only the top corners are shaped: the window
// already clips its own bottom.
- (void)updateCornerMask {
    if (!_cornerClip) return;
    NSRect bounds = [_cornerClip bounds];
    if (NSIsEmptyRect(bounds)) return;
    CGFloat radius = 4.0;   // what this OS uses for a window corner

    CGMutablePathRef path = CGPathCreateMutable();
    CGPathMoveToPoint(path, NULL, 0, 0);
    CGPathAddLineToPoint(path, NULL, 0, NSHeight(bounds) - radius);
    CGPathAddArcToPoint(path, NULL, 0, NSHeight(bounds), radius, NSHeight(bounds), radius);
    CGPathAddLineToPoint(path, NULL, NSWidth(bounds) - radius, NSHeight(bounds));
    CGPathAddArcToPoint(path, NULL, NSWidth(bounds), NSHeight(bounds),
                        NSWidth(bounds), NSHeight(bounds) - radius, radius);
    CGPathAddLineToPoint(path, NULL, NSWidth(bounds), 0);
    CGPathCloseSubpath(path);

    CAShapeLayer *mask = [CAShapeLayer layer];
    [mask setPath:path];
    [mask setFrame:NSRectToCGRect(bounds)];
    [[_cornerClip layer] setMask:mask];
    CGPathRelease(path);
}

#pragma mark - files entering the page

// A File object carries no path, so the paths are captured where they enter:
// a drop onto the page, and the panel behind a file input. The page is then
// able to answer webUtils.getPathForFile by name.
- (void)notePaths:(NSArray *)paths {
    if (![paths count]) return;
    NSMutableArray *entries = [NSMutableArray array];
    for (NSString *path in paths) {
        NSDictionary *attributes = [[NSFileManager defaultManager]
            attributesOfItemAtPath:path error:NULL];
        [entries addObject:@{
            @"path": path,
            @"name": [path lastPathComponent],
            @"size": attributes[NSFileSize] ?: @0,
        }];
    }
    NSData *json = [NSJSONSerialization dataWithJSONObject:entries options:0 error:NULL];
    NSString *encoded = [[[NSString alloc] initWithData:json
                                               encoding:NSUTF8StringEncoding] autorelease];
    [_webView stringByEvaluatingJavaScriptFromString:[NSString stringWithFormat:
        @"if(window.__electronNoteFilePaths)window.__electronNoteFilePaths(%@)", encoded]];
}

- (NSUInteger)webView:(WebView *)sender
    dragDestinationActionMaskForDraggingInfo:(id <NSDraggingInfo>)info {
    NSArray *paths = [[info draggingPasteboard] propertyListForType:NSFilenamesPboardType];
    if ([paths isKindOfClass:[NSArray class]]) [self notePaths:paths];
    return NSUIntegerMax;   // every drag action stays available
}

- (void)webView:(WebView *)sender runOpenPanelForFileButtonWithResultListener:(id)listener {
    [self runOpenPanelWithListener:listener allowMultiple:NO];
}

- (void)webView:(WebView *)sender
    runOpenPanelForFileButtonWithResultListener:(id)listener
                              allowMultipleFiles:(BOOL)allowMultiple {
    [self runOpenPanelWithListener:listener allowMultiple:allowMultiple];
}

- (void)runOpenPanelWithListener:(id)listener allowMultiple:(BOOL)allowMultiple {
    NSOpenPanel *panel = [NSOpenPanel openPanel];
    [panel setCanChooseFiles:YES];
    [panel setCanChooseDirectories:NO];
    [panel setAllowsMultipleSelection:allowMultiple];
    if ([panel runModal] != NSFileHandlingPanelOKButton) {
        if ([listener respondsToSelector:@selector(cancel)]) [listener cancel];
        return;
    }
    NSMutableArray *paths = [NSMutableArray array];
    for (NSURL *url in [panel URLs]) [paths addObject:[url path]];
    [self notePaths:paths];
    if (allowMultiple && [listener respondsToSelector:@selector(chooseFilenames:)])
        [listener chooseFilenames:paths];
    else if ([listener respondsToSelector:@selector(chooseFilename:)])
        [listener chooseFilename:[paths firstObject]];
}

// WebKit recomputes these whenever layout changes, which is how the set of
// draggable areas keeps up with a page that rearranges itself.
- (void)webView:(WebView *)sender dashboardRegionsChanged:(NSDictionary *)regions {
    [self takeRegions:regions];
    if (getenv("EH_DEBUG")) {
        NSMutableArray *shown = [NSMutableArray array];
        for (NSValue *v in _dragRegions) [shown addObject:NSStringFromRect([v rectValue])];
        NSLog(@"[host] drag regions: %@", [shown componentsJoinedByString:@" "]);
    }
}

// Whether a press at this point in the window should move the window rather
// than reach the page.
// Sorts a region dictionary into the two lists the hit test needs.
- (void)takeRegions:(NSDictionary *)regions {
    NSMutableArray *drag = [NSMutableArray array];
    NSMutableArray *control = [NSMutableArray array];
    for (NSString *label in regions) {
        for (id region in regions[label]) {
            NSValue *rect = [NSValue valueWithRect:
                [[region valueForKey:@"dashboardRegionRect"] rectValue]];
            if ([label isEqualToString:@"drag"]) [drag addObject:rect];
            else [control addObject:rect];
        }
    }
    [_dragRegions release]; _dragRegions = [drag copy];
    [_controlRegions release]; _controlRegions = [control copy];
}

- (BOOL)pointDragsWindow:(NSPoint)windowPoint {
    // The window's own buttons sit above the page and inside what the page
    // calls its title bar. A press that lands on one of them belongs to the
    // button, not to the window drag.
    NSView *windowFrame = [[_window contentView] superview];
    NSView *hit = [windowFrame hitTest:[windowFrame convertPoint:windowPoint fromView:nil]];
    if (hit && hit != _webView && ![hit isDescendantOf:_webView]) return NO;

    // WebKit reports regions when it recomputes them, which can be long after
    // the page declared them, so they are asked for afresh here instead.
    if ([_webView respondsToSelector:@selector(_dashboardRegions)]) {
        NSDictionary *current = [_webView _dashboardRegions];
        if ([current count]) [self takeRegions:current];
    }
    if (![_dragRegions count]) return NO;
    // Regions are page coordinates: measured from the top of the document, and
    // shifted by however far it has been scrolled. The frame's document view
    // counts the same way, so converting there lands in the same space; the
    // WebView itself does not, being an ordinary bottom-up view.
    NSView *frameView = (NSView *)[[_webView mainFrame] frameView];
    NSView *documentView = [frameView respondsToSelector:@selector(documentView)]
        ? [(WebFrameView *)frameView documentView] : _webView;
    NSPoint inView = [documentView convertPoint:windowPoint fromView:nil];
    for (NSValue *value in _controlRegions)
        if (NSPointInRect(inView, [value rectValue])) return NO;
    for (NSValue *value in _dragRegions)
        if (NSPointInRect(inView, [value rectValue])) return YES;
    return NO;
}

// Moves the window with the pointer until the button comes back up. This OS has
// no -performWindowDragWithEvent:, so the loop is run here.
- (void)dragWindowFromEvent:(NSEvent *)event {
    NSPoint startMouse = [NSEvent mouseLocation];
    NSRect startFrame = [_window frame];
    for (;;) {
        NSEvent *next = [_window nextEventMatchingMask:
            (NSLeftMouseDraggedMask | NSLeftMouseUpMask)];
        if ([next type] == NSLeftMouseUp) break;
        NSPoint now = [NSEvent mouseLocation];
        [_window setFrameOrigin:NSMakePoint(
            startFrame.origin.x + (now.x - startMouse.x),
            startFrame.origin.y + (now.y - startMouse.y))];
    }
}

@end
