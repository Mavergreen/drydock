#import "EHApp.h"
#import "EHWindow.h"
#import "EHProtocol.h"
#import <CoreServices/CoreServices.h>
#import <objc/runtime.h>
#import <objc/message.h>

// Window server calls for the blur behind a window. They have no public header
// on this OS, so they are declared here.
typedef int CGSConnectionID;
extern CGSConnectionID CGSMainConnectionID(void);
extern CGError CGSSetWindowBackgroundBlurRadius(CGSConnectionID connection,
                                                NSInteger window, int radius);
#import <Carbon/Carbon.h>
#import <IOKit/pwr_mgt/IOPMLib.h>
#import <IOKit/ps/IOPowerSources.h>
#import <IOKit/ps/IOPSKeys.h>
#import <Security/Security.h>
#import <ApplicationServices/ApplicationServices.h>

// SecurityInterface is loaded lazily, so its trust panel is declared here
// rather than pulled in as a link-time dependency.
@interface SFCertificateTrustPanel : NSObject
+ (id)sharedCertificateTrustPanel;
- (NSInteger)runModalForTrust:(SecTrustRef)trust message:(NSString *)message;
- (void)beginSheetForWindow:(NSWindow *)window modalDelegate:(id)delegate
             didEndSelector:(SEL)selector contextInfo:(void *)info
                      trust:(SecTrustRef)trust message:(NSString *)message;
- (NSWindow *)window;
@end
#import <CommonCrypto/CommonCryptor.h>

// Marks a menu item whose title is the wording its role supplied, so the item
// can be renamed as the thing it acts on changes.
static const NSInteger EHRoleLabelledItemTag = 0x45485200;

@implementation EHApp {
    NSMutableDictionary *_windows;   // windowId -> EHWindow
    NSMutableArray *_pendingURLs;    // URLs that arrived before Node was ready
    NSMutableDictionary *_cookieSnapshot;
    NSMutableDictionary *_powerBlockers;     // blockerId -> IOPMAssertionID
    NSInteger _nextBlockerId;
    NSMutableDictionary *_trays;             // trayId -> NSStatusItem
    NSMutableDictionary *_webRequestFilters;  // stage -> URL patterns
    NSMutableDictionary *_downloadResumeData; // downloadId -> engine resume blob
    NSMenu *_popupMenu;                       // the menu a popup is showing
    BOOL _popupCancelled;
    NSMutableDictionary *_hotKeys;           // shortcutId -> hot key record
    NSMutableDictionary *_downloads;         // downloadId -> NSURLDownload
    NSMutableDictionary *_downloadInfo;      // downloadId -> mutable state
    NSInteger _nextDownloadId;
    BOOL _quitting;
    BOOL _nodeReady;
}

- (id)init {
    if (!(self = [super init])) return nil;
    _windows = [[NSMutableDictionary alloc] init];
    _pendingURLs = [[NSMutableArray alloc] init];
    _powerBlockers = [[NSMutableDictionary alloc] init];
    _nextBlockerId = 1;
    _trays = [[NSMutableDictionary alloc] init];
    _hotKeys = [[NSMutableDictionary alloc] init];
    _downloads = [[NSMutableDictionary alloc] init];
    _downloadInfo = [[NSMutableDictionary alloc] init];
    _nextDownloadId = 1;
    return self;
}

- (void)dealloc {
    [[NSNotificationCenter defaultCenter] removeObserver:self];
    [_cookieSnapshot release];
    [_powerBlockers release];
    [_trays release]; [_hotKeys release];
    [_downloads release]; [_downloadInfo release];
    [_windows release]; [_pendingURLs release]; [_channel release]; [_resourcePath release];
    [_rendererRuntimeSource release];
    [super dealloc];
}

- (void)attachChannelWithFileDescriptor:(int)fd {
    EHChannel *channel = [[EHChannel alloc] initWithFileDescriptor:fd];
    [channel setDelegate:self];
    [self setChannel:channel];
    [channel release];
    [_channel start];
}

// Registered before launch completes so a URL that started the app is not missed.
- (void)applicationWillFinishLaunching:(NSNotification *)notification {
    [[NSAppleEventManager sharedAppleEventManager]
        setEventHandler:self
            andSelector:@selector(handleGetURLEvent:withReplyEvent:)
          forEventClass:kInternetEventClass
             andEventID:kAEGetURL];
}

// EH_CONTROL_WINDOW puts a bare window on screen built the simplest way
// possible, to compare against the windows this host builds for the app.
- (void)showControlWindow {
    NSUInteger style = NSTitledWindowMask | NSClosableWindowMask |
                       NSMiniaturizableWindowMask | NSResizableWindowMask;
    NSWindow *control = [[NSWindow alloc] initWithContentRect:NSMakeRect(60, 60, 420, 320)
                                                    styleMask:style
                                                      backing:NSBackingStoreBuffered
                                                        defer:NO];
    [control setTitle:@"CONTROL"];
    WebView *webView = [[WebView alloc] initWithFrame:NSMakeRect(0, 0, 420, 320)
                                            frameName:nil groupName:nil];
    [[webView mainFrame] loadHTMLString:@"<body style='margin:0;background:#0a7d3a;height:100%'></body>"
                                baseURL:nil];
    [control setContentView:webView];
    [control makeKeyAndOrderFront:nil];
}

- (void)applicationDidFinishLaunching:(NSNotification *)notification {
    if (getenv("EH_CONTROL_WINDOW")) [self showControlWindow];
    _nodeReady = YES;
    [self startCookieMonitor];
    [self startPowerMonitor];
    [[NSNotificationCenter defaultCenter] addObserver:self selector:@selector(screensChanged:)
        name:NSApplicationDidChangeScreenParametersNotification object:nil];
    for (NSString *name in @[NSWindowDidEnterFullScreenNotification,
                             NSWindowDidExitFullScreenNotification,
                             NSWindowDidBecomeKeyNotification])
        [[NSNotificationCenter defaultCenter] addObserver:self
            selector:@selector(fullScreenStateChanged:) name:name object:nil];
    [_channel emit:@"app.ready" payload:@{}];
    for (NSString *url in _pendingURLs) [_channel emit:@"app.openUrl" payload:@{@"url": url}];
    [_pendingURLs removeAllObjects];
}

// Custom URL schemes (slack://, etc.) arrive as an Apple Event; Electron
// surfaces them as the app's "open-url" event.
- (void)handleGetURLEvent:(NSAppleEventDescriptor *)event
           withReplyEvent:(NSAppleEventDescriptor *)reply {
    NSString *url = [[event paramDescriptorForKeyword:keyDirectObject] stringValue];
    if (![url length]) return;
    NSLog(@"[host] open-url %@", url);
    if (_nodeReady) [_channel emit:@"app.openUrl" payload:@{@"url": url}];
    else [_pendingURLs addObject:url];
}

// Returned to the system when the user right-clicks the dock icon.
- (NSMenu *)applicationDockMenu:(NSApplication *)sender { return self.dockMenu; }

- (NSApplicationTerminateReply)applicationShouldTerminate:(NSApplication *)sender {
    if (_quitting) return NSTerminateNow;
    [_channel emit:@"app.beforeQuit" payload:@{}];
    return NSTerminateNow;
}

- (BOOL)applicationShouldTerminateAfterLastWindowClosed:(NSApplication *)sender { return NO; }

- (void)channelDidDisconnect:(EHChannel *)channel {
    NSLog(@"[host] node process disconnected; terminating");
    _quitting = YES;
    [NSApp terminate:nil];
}

#pragma mark - Command dispatch

- (EHWindow *)windowForPayload:(NSDictionary *)payload {
    return _windows[@([payload[@"windowId"] integerValue])];
}

- (EHWindow *)windowWithId:(NSInteger)windowId {
    return _windows[@(windowId)];
}

- (id)channel:(EHChannel *)channel
   didReceiveCommand:(NSString *)method
             payload:(NSDictionary *)payload
               error:(NSString **)error {

    // --- app ---
    if ([method isEqualToString:@"app.quit"]) {
        _quitting = YES;
        [NSApp terminate:nil];
        return [NSNull null];
    }
    if ([method isEqualToString:@"app.setName"]) {
        return [NSNull null];
    }
    if ([method isEqualToString:@"app.getPath"]) {
        return [self standardPathFor:payload[@"name"]];
    }
    if ([method isEqualToString:@"app.setBadge"]) {
        NSString *text = payload[@"text"];
        [[NSApp dockTile] setBadgeLabel:([text length] ? text : nil)];
        return [NSNull null];
    }
    if ([method isEqualToString:@"app.setAsDefaultProtocolClient"]) {
        NSString *scheme = payload[@"scheme"];
        NSString *bundleId = [[NSBundle mainBundle] bundleIdentifier];
        if ([scheme length] && [bundleId length]) {
            OSStatus status = LSSetDefaultHandlerForURLScheme(
                (CFStringRef)scheme, (CFStringRef)bundleId);
            return @(status == noErr);
        }
        return @NO;
    }
    if ([method isEqualToString:@"app.focus"]) {
        [NSApp activateIgnoringOtherApps:YES];
        return [NSNull null];
    }

    // --- window ---
    if ([method isEqualToString:@"window.create"]) {
        NSInteger windowId = [payload[@"windowId"] integerValue];
        if (getenv("EH_DEBUG")) {
            NSDictionary *o = payload[@"options"] ?: @{};
            NSLog(@"[host] window %ld options: frame=%@ titleBarStyle=%@ transparent=%@ "
                   "size=%@x%@ alwaysOnTop=%@", (long)windowId,
                  o[@"frame"] ?: @"(unset)", o[@"titleBarStyle"] ?: @"(unset)",
                  o[@"transparent"] ?: @"(unset)", o[@"width"] ?: @"?", o[@"height"] ?: @"?",
                  o[@"alwaysOnTop"] ?: @"(unset)");
        }
        EHWindow *window = [[EHWindow alloc] initWithId:windowId
                                                options:payload[@"options"] ?: @{}
                                                channel:_channel];
        [window setPreloadSource:[self preloadSourceFor:payload[@"options"]]];
        _windows[@(windowId)] = window;
        [window release];
        return @{@"windowId": @(windowId)};
    }
    if ([method isEqualToString:@"window.loadURL"]) {
        NSString *url = payload[@"url"];
        // Debug override for the app's first window, to test a page directly.
        const char *override = getenv("EH_START_URL");
        if (override && [payload[@"windowId"] integerValue] == 1) {
            url = [NSString stringWithUTF8String:override];
            NSLog(@"[host] EH_START_URL overriding first window -> %@", url);
        }
        [[self windowForPayload:payload] loadURL:url];
        return [NSNull null];
    }
    if ([method isEqualToString:@"window.show"]) {
        EHWindow *window = [self windowForPayload:payload];
        [[window window] makeKeyAndOrderFront:nil];
        [NSApp activateIgnoringOtherApps:YES];
        return [NSNull null];
    }
    if ([method isEqualToString:@"window.hide"]) {
        [[[self windowForPayload:payload] window] orderOut:nil];
        return [NSNull null];
    }
    if ([method isEqualToString:@"window.close"] || [method isEqualToString:@"window.destroy"]) {
        EHWindow *window = [self windowForPayload:payload];
        [[window window] close];
        [window teardown];
        [_windows removeObjectForKey:@([payload[@"windowId"] integerValue])];
        return [NSNull null];
    }
    if ([method isEqualToString:@"window.setBounds"]) {
        EHWindow *window = [self windowForPayload:payload];
        NSWindow *native = [window window];
        if (native) {
            // Bounds are the window's own rectangle, title bar included; the
            // content rectangle is asked for separately.
            BOOL contentRelative = [payload[@"content"] boolValue];
            NSRect updated = [native frame];
            if (contentRelative) {
                NSRect content = [native contentRectForFrameRect:updated];
                if (payload[@"width"]) content.size.width = [payload[@"width"] doubleValue];
                if (payload[@"height"]) content.size.height = [payload[@"height"] doubleValue];
                updated = [native frameRectForContentRect:content];
            } else {
                if (payload[@"width"]) updated.size.width = [payload[@"width"] doubleValue];
                if (payload[@"height"]) updated.size.height = [payload[@"height"] doubleValue];
            }
            // Cocoa's origin is bottom-left; Electron's bounds are top-left.
            if (payload[@"x"]) updated.origin.x = [payload[@"x"] doubleValue];
            if (payload[@"y"]) {
                CGFloat screenHeight = [[NSScreen mainScreen] frame].size.height;
                CGFloat top = [payload[@"y"] doubleValue];
                if (contentRelative)
                    top -= NSHeight(updated) - NSHeight([native contentRectForFrameRect:updated]);
                updated.origin.y = screenHeight - top - updated.size.height;
            }
            [native setFrame:updated display:YES];
        }
        return [NSNull null];
    }
    if ([method isEqualToString:@"window.setAlwaysOnTop"]) {
        NSWindow *native = [[self windowForPayload:payload] window];
        [native setLevel:[payload[@"flag"] boolValue] ? NSFloatingWindowLevel : NSNormalWindowLevel];
        return [NSNull null];
    }
    if ([method isEqualToString:@"window.maximize"]) {
        [[[self windowForPayload:payload] window] zoom:nil];
        return [NSNull null];
    }
    if ([method isEqualToString:@"window.minimize"]) {
        [[[self windowForPayload:payload] window] miniaturize:nil];
        return [NSNull null];
    }
    if ([method isEqualToString:@"window.reload"]) {
        [[[self windowForPayload:payload] webView] reload:nil];
        return [NSNull null];
    }
    if ([method isEqualToString:@"window.reloadIgnoringCache"]) {
        WebView *webView = [[self windowForPayload:payload] webView];
        if ([webView respondsToSelector:@selector(reloadFromOrigin:)])
            [webView reloadFromOrigin:nil];
        else
            [webView reload:nil];
        return [NSNull null];
    }
    if ([method isEqualToString:@"window.setUserAgent"]) {
        NSString *userAgent = payload[@"userAgent"];
        WebView *webView = [[self windowForPayload:payload] webView];
        if ([userAgent length]) [webView setCustomUserAgent:userAgent];
        if (getenv("EH_DEBUG")) NSLog(@"[host] user agent -> %@", userAgent);
        return [NSNull null];
    }
    // --- window state ---
    if ([method isEqualToString:@"window.state"]) {
        EHWindow *window = [self windowForPayload:payload];
        NSWindow *native = [window window];
        NSString *what = payload[@"what"];
        if (!native) return @NO;
        // Geometry, in the top-left origin the app side counts in.
        if ([what isEqualToString:@"getBounds"] || [what isEqualToString:@"getContentBounds"]) {
            NSRect frame = [native frame];
            // With the page covering the title bar there is no strip to
            // subtract: the content is the whole window.
            BOOL contentIsWholeWindow = [window hidesTitleBar];
            NSRect rect = ([what isEqualToString:@"getContentBounds"] && !contentIsWholeWindow)
                ? [native contentRectForFrameRect:frame] : frame;
            CGFloat screenHeight = [[NSScreen mainScreen] frame].size.height;
            return @{@"x": @(rect.origin.x),
                     @"y": @(screenHeight - NSMaxY(rect)),
                     @"width": @(rect.size.width), @"height": @(rect.size.height)};
        }
        if ([what isEqualToString:@"getMinimumSize"]) {
            NSSize size = [native contentMinSize];
            return @{@"width": @(size.width), @"height": @(size.height)};
        }
        if ([what isEqualToString:@"getMaximumSize"]) {
            NSSize size = [native contentMaxSize];
            return @{@"width": @(size.width >= FLT_MAX ? 0 : size.width),
                     @"height": @(size.height >= FLT_MAX ? 0 : size.height)};
        }
        if ([what isEqualToString:@"isVisible"]) return @([native isVisible]);
        if ([what isEqualToString:@"isFocused"]) return @([native isKeyWindow]);
        if ([what isEqualToString:@"isMinimized"]) return @([native isMiniaturized]);
        if ([what isEqualToString:@"isMaximized"]) return @([native isZoomed]);
        if ([what isEqualToString:@"isFullScreen"])
            return @(([native styleMask] & NSFullScreenWindowMask) != 0);
        if ([what isEqualToString:@"isFullScreenable"]) return @([window isFullScreenable]);
        if ([what isEqualToString:@"isResizable"])
            return @(([native styleMask] & NSResizableWindowMask) != 0);
        if ([what isEqualToString:@"isMovable"]) return @([native isMovable]);
        if ([what isEqualToString:@"isDocumentEdited"]) return @([native isDocumentEdited]);
        if ([what isEqualToString:@"isAlwaysOnTop"]) return @([native level] > NSNormalWindowLevel);
        if ([what isEqualToString:@"getOpacity"]) return @([native alphaValue]);
        if ([what isEqualToString:@"getTitle"]) return [native title] ?: @"";
        return @NO;
    }
    if ([method isEqualToString:@"window.command"]) {
        EHWindow *window = [self windowForPayload:payload];
        NSWindow *native = [window window];
        NSString *what = payload[@"what"];
        if (!native) return [NSNull null];
        if ([what isEqualToString:@"blur"]) [native resignKeyWindow];
        else if ([what isEqualToString:@"restore"]) [native deminiaturize:nil];
        else if ([what isEqualToString:@"unmaximize"]) [native zoom:nil];
        else if ([what isEqualToString:@"center"]) [native center];
        else if ([what isEqualToString:@"moveTop"]) [native orderFrontRegardless];
        else if ([what isEqualToString:@"flashFrame"]) [NSApp requestUserAttention:NSInformationalRequest];
        else if ([what isEqualToString:@"setFullScreen"]) {
            BOOL wanted = [payload[@"flag"] boolValue];
            BOOL current = ([native styleMask] & NSFullScreenWindowMask) != 0;
            if (wanted != current) [native toggleFullScreen:nil];
        }
        else if ([what isEqualToString:@"setFullScreenable"])
            [window setFullScreenable:[payload[@"flag"] boolValue]];
        else if ([what isEqualToString:@"setResizable"]) {
            NSUInteger mask = [native styleMask];
            if ([payload[@"flag"] boolValue]) mask |= NSResizableWindowMask;
            else mask &= ~NSResizableWindowMask;
            [native setStyleMask:mask];
        }
        else if ([what isEqualToString:@"setMovable"]) [native setMovable:[payload[@"flag"] boolValue]];
        else if ([what isEqualToString:@"setOpacity"]) [native setAlphaValue:[payload[@"value"] doubleValue]];
        else if ([what isEqualToString:@"setDocumentEdited"])
            [native setDocumentEdited:[payload[@"flag"] boolValue]];
        else if ([what isEqualToString:@"setRepresentedFilename"])
            [native setRepresentedFilename:payload[@"value"] ?: @""];
        else if ([what isEqualToString:@"setAspectRatio"]) {
            double ratio = [payload[@"value"] doubleValue];
            if (ratio > 0) [native setContentAspectRatio:NSMakeSize(ratio, 1)];
            else [native setContentResizeIncrements:NSMakeSize(1, 1)];
        }
        else if ([what isEqualToString:@"setMaximumSize"])
            [native setContentMaxSize:NSMakeSize([payload[@"width"] doubleValue] ?: FLT_MAX,
                                                 [payload[@"height"] doubleValue] ?: FLT_MAX)];
        else if ([what isEqualToString:@"setMinimumSize"])
            [native setContentMinSize:NSMakeSize([payload[@"width"] doubleValue],
                                                 [payload[@"height"] doubleValue])];
        else if ([what isEqualToString:@"setSkipTaskbar"]) { /* no taskbar on this platform */ }
        else if ([what isEqualToString:@"setVisibleOnAllWorkspaces"]) {
            NSUInteger behavior =
                [native collectionBehavior] & ~NSWindowCollectionBehaviorCanJoinAllSpaces;
            if ([payload[@"flag"] boolValue]) behavior |= NSWindowCollectionBehaviorCanJoinAllSpaces;
            [native setCollectionBehavior:behavior];
        }
        return [NSNull null];
    }

    // --- app ---
    if ([method isEqualToString:@"app.dock"]) {
        NSString *what = payload[@"what"];
        if ([what isEqualToString:@"bounce"]) {
            return @([NSApp requestUserAttention:[payload[@"critical"] boolValue]
                ? NSCriticalRequest : NSInformationalRequest]);
        }
        if ([what isEqualToString:@"cancelBounce"]) {
            [NSApp cancelUserAttentionRequest:[payload[@"requestId"] integerValue]];
            return [NSNull null];
        }
        if ([what isEqualToString:@"setIcon"]) {
            NSImage *image = [[[NSImage alloc] initWithContentsOfFile:payload[@"path"] ?: @""] autorelease];
            if (image) [NSApp setApplicationIconImage:image];
            return [NSNull null];
        }
        if ([what isEqualToString:@"setMenu"]) {
            self.dockMenu = [self buildMenuFromTemplate:payload[@"template"]];
            return [NSNull null];
        }
        if ([what isEqualToString:@"hide"]) { [NSApp setActivationPolicy:NSApplicationActivationPolicyAccessory]; return [NSNull null]; }
        if ([what isEqualToString:@"show"]) { [NSApp setActivationPolicy:NSApplicationActivationPolicyRegular]; return [NSNull null]; }
        if ([what isEqualToString:@"isVisible"])
            return @([NSApp activationPolicy] == NSApplicationActivationPolicyRegular);
        return [NSNull null];
    }
    if ([method isEqualToString:@"app.isDefaultProtocolClient"]) {
        NSString *scheme = payload[@"scheme"] ?: @"";
        CFStringRef handler = LSCopyDefaultHandlerForURLScheme((CFStringRef)scheme);
        BOOL isDefault = handler && [(NSString *)handler
            caseInsensitiveCompare:[[NSBundle mainBundle] bundleIdentifier] ?: @""] == NSOrderedSame;
        if (handler) CFRelease(handler);
        return @(isDefault);
    }
    if ([method isEqualToString:@"app.getApplicationNameForProtocol"]) {
        NSURL *url = [NSURL URLWithString:payload[@"url"] ?: @""];
        if (!url) return @"";
        CFURLRef appURL = NULL;
        OSStatus status = LSGetApplicationForURL((CFURLRef)url, kLSRolesAll, NULL, &appURL);
        if (status != noErr || !appURL) return @"";
        NSString *name = [[NSFileManager defaultManager]
            displayNameAtPath:[(NSURL *)appURL path]];
        CFRelease(appURL);
        return name ?: @"";
    }
    if ([method isEqualToString:@"app.getLoginItemSettings"]) {
        return @{@"openAtLogin": @([self isLoginItemPresent]),
                 @"openAsHidden": @NO, @"wasOpenedAtLogin": @NO,
                 @"wasOpenedAsHidden": @NO, @"restoreState": @NO,
                 @"executableWillLaunchAtLogin": @([self isLoginItemPresent]),
                 @"launchItems": @[]};
    }
    if ([method isEqualToString:@"app.setLoginItemSettings"]) {
        [self setLoginItemPresent:[payload[@"openAtLogin"] boolValue]];
        return [NSNull null];
    }
    if ([method isEqualToString:@"shell.bounceDownload"]) {
        // Animates the file into the Dock's downloads stack.
        [[NSDistributedNotificationCenter defaultCenter]
            postNotificationName:@"com.apple.DownloadFileFinished"
                          object:payload[@"path"] ?: @""];
        return [NSNull null];
    }
    if ([method isEqualToString:@"app.recentDocuments"]) {
        NSString *what = payload[@"what"];
        if ([what isEqualToString:@"add"]) {
            NSURL *url = [NSURL fileURLWithPath:payload[@"path"] ?: @""];
            if (url) [[NSDocumentController sharedDocumentController] noteNewRecentDocumentURL:url];
        } else if ([what isEqualToString:@"clear"]) {
            [[NSDocumentController sharedDocumentController] clearRecentDocuments:nil];
        }
        return [NSNull null];
    }
    if ([method isEqualToString:@"app.hide"]) { [NSApp hide:nil]; return [NSNull null]; }
    if ([method isEqualToString:@"app.show"]) { [NSApp unhide:nil]; return [NSNull null]; }
    if ([method isEqualToString:@"app.isHidden"]) { return @([NSApp isHidden]); }
    if ([method isEqualToString:@"app.showAboutPanel"]) {
        [NSApp orderFrontStandardAboutPanel:nil];
        return [NSNull null];
    }
    if ([method isEqualToString:@"app.getFileIcon"]) {
        NSImage *icon = [[NSWorkspace sharedWorkspace] iconForFile:payload[@"path"] ?: @""];
        if (!icon) return @{@"png": @""};
        NSBitmapImageRep *rep = [NSBitmapImageRep imageRepWithData:[icon TIFFRepresentation]];
        NSData *png = [rep representationUsingType:NSPNGFileType properties:@{}];
        return @{@"png": png ? [png base64EncodedStringWithOptions:0] : @""};
    }
    if ([method isEqualToString:@"app.setActivationPolicy"]) {
        NSString *policy = payload[@"policy"];
        if ([policy isEqualToString:@"accessory"])
            [NSApp setActivationPolicy:NSApplicationActivationPolicyAccessory];
        else if ([policy isEqualToString:@"prohibited"])
            [NSApp setActivationPolicy:NSApplicationActivationPolicyProhibited];
        else
            [NSApp setActivationPolicy:NSApplicationActivationPolicyRegular];
        return [NSNull null];
    }

    // --- web contents operations ---
    if ([method isEqualToString:@"window.setZoomFactor"]) {
        WebView *webView = [[self windowForPayload:payload] webView];
        float factor = [payload[@"factor"] floatValue] ?: 1.0;
        if ([webView respondsToSelector:@selector(setPageSizeMultiplier:)])
            [webView setPageSizeMultiplier:factor];
        else
            [webView setTextSizeMultiplier:factor];
        return [NSNull null];
    }
    if ([method isEqualToString:@"window.getZoomFactor"]) {
        WebView *webView = [[self windowForPayload:payload] webView];
        if ([webView respondsToSelector:@selector(pageSizeMultiplier)])
            return @([webView pageSizeMultiplier]);
        return @([webView textSizeMultiplier]);
    }
    if ([method isEqualToString:@"window.findInPage"]) {
        WebView *webView = [[self windowForPayload:payload] webView];
        BOOL found = [webView searchFor:payload[@"text"] ?: @""
                              direction:![payload[@"backward"] boolValue]
                          caseSensitive:[payload[@"matchCase"] boolValue]
                                   wrap:YES];
        return @{@"found": @(found)};
    }
    if ([method isEqualToString:@"window.stopFindInPage"]) {
        // Clearing the selection is how a WebKit1 find is dismissed.
        [[[self windowForPayload:payload] webView]
            stringByEvaluatingJavaScriptFromString:@"window.getSelection().removeAllRanges()"];
        return [NSNull null];
    }
    if ([method isEqualToString:@"window.editingCommand"]) {
        WebView *webView = [[self windowForPayload:payload] webView];
        NSString *command = payload[@"command"];
        NSDictionary *selectors = @{
            @"copy": @"copy:", @"cut": @"cut:", @"paste": @"paste:",
            @"selectAll": @"selectAll:", @"delete": @"delete:",
            @"undo": @"undo:", @"redo": @"redo:",
            @"unselect": @"deselectAll:", @"selectWord": @"selectWord:"};
        if ([command isEqualToString:@"unselect"]) {
            [webView stringByEvaluatingJavaScriptFromString:
                @"window.getSelection().removeAllRanges()"];
            return [NSNull null];
        }
        NSString *selectorName = selectors[command ?: @""];
        if (!selectorName) return [NSNull null];
        SEL selector = NSSelectorFromString(selectorName);
        if ([webView respondsToSelector:selector])
            [webView performSelector:selector withObject:nil];
        else
            [[NSApp keyWindow] firstResponder];
        return [NSNull null];
    }
    if ([method isEqualToString:@"window.getURL"]) {
        return @{@"url": [[self windowForPayload:payload] currentURL] ?: @""};
    }
    if ([method isEqualToString:@"window.navigation"]) {
        WebView *webView = [[self windowForPayload:payload] webView];
        NSString *what = payload[@"what"];
        // Stepping through history can restore a page without loading it
        // again, and then no navigation callback arrives. The back/forward
        // list knows where it moved to, so the answer carries the URL.
        if ([what isEqualToString:@"goBack"] || [what isEqualToString:@"goForward"]) {
            BOOL moved = [what isEqualToString:@"goBack"] ? [webView goBack] : [webView goForward];
            NSString *url = [[[webView backForwardList] currentItem] URLString] ?: @"";
            return @{@"ok": @(moved), @"url": url};
        }
        if ([what isEqualToString:@"canGoBack"]) return @([webView canGoBack]);
        if ([what isEqualToString:@"canGoForward"]) return @([webView canGoForward]);
        if ([what isEqualToString:@"stop"]) { [[webView mainFrame] stopLoading]; return [NSNull null]; }
        if ([what isEqualToString:@"clearHistory"]) {
            [webView setMaintainsBackForwardList:NO];
            [webView setMaintainsBackForwardList:YES];
            return [NSNull null];
        }
        return [NSNull null];
    }
    if ([method isEqualToString:@"window.capturePage"]) {
        WebView *webView = [[self windowForPayload:payload] webView];
        NSRect bounds = [webView bounds];
        if (payload[@"width"] && [payload[@"width"] doubleValue] > 0) {
            bounds = NSMakeRect([payload[@"x"] doubleValue], [payload[@"y"] doubleValue],
                                [payload[@"width"] doubleValue], [payload[@"height"] doubleValue]);
        }
        NSBitmapImageRep *rep = [webView bitmapImageRepForCachingDisplayInRect:bounds];
        if (!rep) return @{@"png": @""};
        [webView cacheDisplayInRect:bounds toBitmapImageRep:rep];
        NSData *png = [rep representationUsingType:NSPNGFileType properties:@{}];
        return @{@"png": png ? [png base64EncodedStringWithOptions:0] : @"",
                 @"width": @(NSWidth(bounds)), @"height": @(NSHeight(bounds))};
    }
    if ([method isEqualToString:@"window.printToPDF"]) {
        WebView *webView = [[self windowForPayload:payload] webView];
        NSView *documentView = [[[webView mainFrame] frameView] documentView];
        if (!documentView) return @{@"pdf": @""};
        NSData *pdf = [documentView dataWithPDFInsideRect:[documentView bounds]];
        return @{@"pdf": pdf ? [pdf base64EncodedStringWithOptions:0] : @""};
    }
    if ([method isEqualToString:@"window.print"]) {
        WebView *webView = [[self windowForPayload:payload] webView];
        NSView *documentView = [[[webView mainFrame] frameView] documentView];
        if (documentView) {
            NSPrintOperation *operation = [NSPrintOperation printOperationWithView:documentView];
            [operation setShowsPrintPanel:![payload[@"silent"] boolValue]];
            [operation runOperation];
        }
        return [NSNull null];
    }
    if ([method isEqualToString:@"window.setBackgroundColor"]) {
        NSColor *color = [EHWindow colorFromCSS:payload[@"color"]];
        [[self windowForPayload:payload] setDeclaredBackgroundColor:color];
        return [NSNull null];
    }
    if ([method isEqualToString:@"window.setTitle"]) {
        [[[self windowForPayload:payload] window] setTitle:payload[@"title"] ?: @""];
        return [NSNull null];
    }
    if ([method isEqualToString:@"window.executeJavaScript"]) {
        return [[self windowForPayload:payload] evaluateJavaScript:payload[@"script"]] ?: [NSNull null];
    }
    if ([method isEqualToString:@"window.send"]) {
        [[self windowForPayload:payload] dispatchToRenderer:payload];
        return [NSNull null];
    }
    if ([method isEqualToString:@"window.openDevTools"]) {
        return [NSNull null];   // Web Inspector is opened by the user via the context menu
    }

    // --- dialog ---
    if ([method isEqualToString:@"dialog.showMessageBox"]) {
        NSAlert *alert = [[[NSAlert alloc] init] autorelease];
        [alert setMessageText:payload[@"message"] ?: @""];
        if (payload[@"detail"]) [alert setInformativeText:payload[@"detail"]];
        NSString *type = payload[@"type"];
        if ([type isEqualToString:@"warning"]) [alert setAlertStyle:NSWarningAlertStyle];
        else if ([type isEqualToString:@"error"]) [alert setAlertStyle:NSCriticalAlertStyle];
        else [alert setAlertStyle:NSInformationalAlertStyle];
        if (payload[@"icon"]) {
            NSImage *icon = [self imageFromPayload:payload[@"icon"]];
            if (icon) [alert setIcon:icon];
        }
        NSArray *buttons = payload[@"buttons"];
        if ([buttons count] == 0) buttons = @[@"OK"];
        // Cocoa always makes the first button the default one, so the buttons
        // are added starting from the app's chosen default and the click is
        // mapped back to the app's own ordering afterwards.
        NSInteger defaultId = payload[@"defaultId"] ? [payload[@"defaultId"] integerValue] : 0;
        if (defaultId < 0 || defaultId >= (NSInteger)[buttons count]) defaultId = 0;
        NSMutableArray *order = [NSMutableArray array];
        [order addObject:@(defaultId)];
        for (NSUInteger i = 0; i < [buttons count]; i++)
            if ((NSInteger)i != defaultId) [order addObject:@(i)];
        for (NSNumber *index in order) [alert addButtonWithTitle:buttons[[index unsignedIntegerValue]]];
        NSInteger cancelId = payload[@"cancelId"] ? [payload[@"cancelId"] integerValue] : -1;
        if (cancelId >= 0 && cancelId < (NSInteger)[buttons count]) {
            NSUInteger slot = [order indexOfObject:@(cancelId)];
            if (slot != NSNotFound) [[[alert buttons] objectAtIndex:slot] setKeyEquivalent:@"\033"];
        }
        if (payload[@"checkboxLabel"]) {
            [alert setShowsSuppressionButton:YES];
            [[alert suppressionButton] setTitle:payload[@"checkboxLabel"]];
            [[alert suppressionButton] setState:
                [payload[@"checkboxChecked"] boolValue] ? NSOnState : NSOffState];
        }
        NSWindow *parent = [[self windowForPayload:payload] window];
        NSInteger clicked;
        if (parent) {
            [alert beginSheetModalForWindow:parent modalDelegate:self
                             didEndSelector:@selector(sheetDidEnd:returnCode:contextInfo:)
                                contextInfo:NULL];
            clicked = [NSApp runModalForWindow:[alert window]];
        } else {
            clicked = [alert runModal];
        }
        NSInteger slot = clicked - NSAlertFirstButtonReturn;
        NSInteger response = (slot >= 0 && slot < (NSInteger)[order count]) ?
            [order[slot] integerValue] : 0;
        return @{@"response": @(response),
                 @"checkboxChecked": @([alert showsSuppressionButton] &&
                                       [[alert suppressionButton] state] == NSOnState)};
    }
    if ([method isEqualToString:@"dialog.showOpenDialog"]) {
        NSOpenPanel *panel = [NSOpenPanel openPanel];
        NSArray *properties = payload[@"properties"] ?: @[];
        BOOL wantsDirectories = [properties containsObject:@"openDirectory"];
        [panel setCanChooseFiles:!wantsDirectories || [properties containsObject:@"openFile"]];
        [panel setCanChooseDirectories:wantsDirectories];
        [panel setAllowsMultipleSelection:[properties containsObject:@"multiSelections"]];
        [panel setShowsHiddenFiles:[properties containsObject:@"showHiddenFiles"]];
        [panel setCanCreateDirectories:[properties containsObject:@"createDirectory"]];
        [panel setTreatsFilePackagesAsDirectories:
            [properties containsObject:@"treatPackageAsDirectory"]];
        [panel setResolvesAliases:![properties containsObject:@"noResolveAliases"]];
        [self applyDialogOptions:payload toPanel:panel];
        NSMutableArray *paths = [NSMutableArray array];
        BOOL ok = [self runPanel:panel forPayload:payload] == NSFileHandlingPanelOKButton;
        if (ok) for (NSURL *url in [panel URLs]) [paths addObject:[url path]];
        return @{@"canceled": @(!ok), @"filePaths": paths};
    }
    if ([method isEqualToString:@"dialog.showSaveDialog"]) {
        NSSavePanel *panel = [NSSavePanel savePanel];
        NSString *defaultPath = payload[@"defaultPath"];
        if ([defaultPath length]) {
            BOOL isDirectory = NO;
            [[NSFileManager defaultManager] fileExistsAtPath:defaultPath isDirectory:&isDirectory];
            if (isDirectory) {
                [panel setDirectoryURL:[NSURL fileURLWithPath:defaultPath]];
            } else {
                [panel setNameFieldStringValue:[defaultPath lastPathComponent]];
                NSString *parent = [defaultPath stringByDeletingLastPathComponent];
                if ([parent length] > 1)
                    [panel setDirectoryURL:[NSURL fileURLWithPath:parent]];
            }
        }
        if (payload[@"nameFieldLabel"]) [panel setNameFieldLabel:payload[@"nameFieldLabel"]];
        if (payload[@"showsTagField"]) [panel setShowsTagField:[payload[@"showsTagField"] boolValue]];
        NSArray *properties = payload[@"properties"] ?: @[];
        [panel setCanCreateDirectories:![properties containsObject:@"dontAddToRecent"]];
        [panel setShowsHiddenFiles:[properties containsObject:@"showHiddenFiles"]];
        [panel setTreatsFilePackagesAsDirectories:
            [properties containsObject:@"treatPackageAsDirectory"]];
        [panel setAllowsOtherFileTypes:YES];
        [self applyDialogOptions:payload toPanel:panel];
        BOOL ok = [self runPanel:panel forPayload:payload] == NSFileHandlingPanelOKButton;
        return @{@"canceled": @(!ok), @"filePath": ok ? [[panel URL] path] : @""};
    }
    if ([method isEqualToString:@"dialog.showCertificateTrustDialog"]) {
        SecTrustRef trust = [self trustForCertificatePEM:payload[@"certificate"]];
        if (!trust) return @{};
        // The framework is not linked, so it is brought in on first use.
        if (!NSClassFromString(@"SFCertificateTrustPanel"))
            [[NSBundle bundleWithPath:@"/System/Library/Frameworks/SecurityInterface.framework"] load];
        Class panelClass = NSClassFromString(@"SFCertificateTrustPanel");
        if (!panelClass) { CFRelease(trust); return @{}; }
        SFCertificateTrustPanel *panel = [panelClass sharedCertificateTrustPanel];
        NSWindow *parent = [[self windowForPayload:payload] window];
        NSString *message = payload[@"message"] ?: @"";
        if (parent) {
            [panel beginSheetForWindow:parent modalDelegate:self
                        didEndSelector:@selector(sheetDidEnd:returnCode:contextInfo:)
                           contextInfo:NULL trust:trust message:message];
            [NSApp runModalForWindow:[panel window]];
        } else {
            [panel runModalForTrust:trust message:message];
        }
        CFRelease(trust);
        return @{};
    }

    if ([method isEqualToString:@"app.getAccessibility"]) {
        // A screen reader running is what Electron reports as accessibility
        // support being enabled.
        CFPropertyListRef voiceOver = CFPreferencesCopyAppValue(
            CFSTR("voiceOverOnOffKey"), CFSTR("com.apple.universalaccess"));
        BOOL enabled = voiceOver && CFGetTypeID(voiceOver) == CFBooleanGetTypeID() &&
            CFBooleanGetValue((CFBooleanRef)voiceOver);
        if (voiceOver) CFRelease(voiceOver);
        return @{@"enabled": @(enabled || AXIsProcessTrusted())};
    }
    if ([method isEqualToString:@"app.getLocale"]) {
        NSLocale *locale = [NSLocale currentLocale];
        NSString *language = [[NSLocale preferredLanguages] firstObject] ?: @"en";
        return @{
            @"locale": language,
            @"countryCode": [locale objectForKey:NSLocaleCountryCode] ?: @"US",
            @"systemVersion": [[NSProcessInfo processInfo] operatingSystemVersionString] ?: @"",
        };
    }

    // --- window effects ---
    if ([method isEqualToString:@"window.setVibrancy"]) {
        NSWindow *window = [[self windowForPayload:payload] window];
        if (!window) return [NSNull null];
        NSString *kind = payload[@"type"];
        // This OS has no visual effect view; the blur behind a window is set
        // through the window server directly, which is how it was done before
        // one existed.
        CGSConnectionID connection = CGSMainConnectionID();
        if (![kind isKindOfClass:[NSString class]] || ![kind length]) {
            CGSSetWindowBackgroundBlurRadius(connection, [window windowNumber], 0);
            [window setOpaque:YES];
            [window setBackgroundColor:[NSColor windowBackgroundColor]];
            return [NSNull null];
        }
        [window setOpaque:NO];
        [window setBackgroundColor:[[NSColor windowBackgroundColor] colorWithAlphaComponent:0.85]];
        CGSSetWindowBackgroundBlurRadius(connection, [window windowNumber],
                                         [kind hasPrefix:@"dark"] ? 30 : 20);
        return [NSNull null];
    }
    if ([method isEqualToString:@"window.setSpellChecking"]) {
        [[[self windowForPayload:payload] webView]
            setContinuousSpellCheckingEnabled:[payload[@"enabled"] boolValue]];
        return [NSNull null];
    }
    if ([method isEqualToString:@"window.goToIndex"]) {
        WebView *webView = [[self windowForPayload:payload] webView];
        WebBackForwardList *list = [webView backForwardList];
        NSInteger index = [payload[@"index"] integerValue];
        // The app counts entries from the start of the list; the back/forward
        // list counts them relative to where the page is now.
        NSInteger current = [list backListCount];
        WebHistoryItem *item = [list itemAtIndex:(int)(index - current)];
        if (item) [webView goToBackForwardItem:item];
        return @{@"url": [[list currentItem] URLString] ?: @""};
    }
    if ([method isEqualToString:@"window.reloadRenderer"]) {
        // There is no separate renderer process to end, so the page is torn
        // down and loaded again, which is what the app is asking to happen.
        EHWindow *window = [self windowForPayload:payload];
        NSString *url = [[[[window webView] mainFrame] dataSource] request] ?
            [[[[[window webView] mainFrame] dataSource] request] URL].absoluteString : nil;
        [[window webView] stopLoading:nil];
        if ([url length]) [window loadURL:url];
        return [NSNull null];
    }
    if ([method isEqualToString:@"menu.popup"]) {
        NSMenu *menu = [self buildMenuFromTemplate:payload[@"template"]];
        EHWindow *window = [self windowForPayload:payload];
        NSView *view = [[window window] contentView];
        NSPoint where;
        if (payload[@"x"] && view) {
            where = NSMakePoint([payload[@"x"] doubleValue],
                                NSHeight([view bounds]) - [payload[@"y"] doubleValue]);
        } else if (view) {
            NSPoint mouse = [[window window] mouseLocationOutsideOfEventStream];
            where = [view convertPoint:mouse fromView:nil];
        } else {
            where = NSZeroPoint;
        }

        [_popupMenu release];
        _popupMenu = [menu retain];
        _popupCancelled = NO;
        NSView *anchorView = [view retain];
        dispatch_async(dispatch_get_main_queue(), ^{
            if (!_popupCancelled) {
                if (anchorView) [menu popUpMenuPositioningItem:nil atLocation:where inView:anchorView];
                else [menu popUpMenuPositioningItem:nil
                                         atLocation:[NSEvent mouseLocation] inView:nil];
            }
            [anchorView release];
        });
        return [NSNull null];
    }
    if ([method isEqualToString:@"menu.closePopup"]) {
        _popupCancelled = YES;
        [_popupMenu cancelTracking];
        return [NSNull null];
    }
    if ([method isEqualToString:@"app.relaunch"]) {
        // The replacement waits for this process to go away before starting the
        // bundle again, so the two never overlap.
        NSString *bundlePath = [[NSBundle mainBundle] bundlePath];
        NSString *script = [NSString stringWithFormat:
            @"while kill -0 %d 2>/dev/null; do sleep 0.2; done; /usr/bin/open %@",
            getpid(), [self shellQuoted:bundlePath]];
        [NSTask launchedTaskWithLaunchPath:@"/bin/sh" arguments:@[@"-c", script]];
        return [NSNull null];
    }

    // --- StoreKit ---
    if ([method isEqualToString:@"storeKit.canMakePayments"]) {
        // A bundle distributed outside the Mac App Store has no store account
        // behind it, which is what the receipt says.
        Class queueClass = NSClassFromString(@"SKPaymentQueue");
        if (!queueClass)
            [[NSBundle bundleWithPath:@"/System/Library/Frameworks/StoreKit.framework"] load];
        queueClass = NSClassFromString(@"SKPaymentQueue");
        if (!queueClass) return @NO;
        BOOL (*canMakePayments)(id, SEL) = (BOOL (*)(id, SEL))objc_msgSend;
        BOOL canPay = canMakePayments(queueClass, @selector(canMakePayments));
        NSURL *receipt = [[NSBundle mainBundle] appStoreReceiptURL];
        return @(canPay && receipt &&
                 [[NSFileManager defaultManager] fileExistsAtPath:[receipt path]]);
    }
    if ([method isEqualToString:@"storeKit.getReceiptURL"]) {
        return [[[NSBundle mainBundle] appStoreReceiptURL] absoluteString] ?: @"";
    }

    // Fetches a stylesheet the page is not allowed to read itself, so its
    // drag-region declarations can still be translated. Runs off the main
    // thread, so a slow server cannot stall the interface.
    if ([method isEqualToString:@"css.fetch"]) {
        NSURL *url = [NSURL URLWithString:payload[@"url"] ?: @""];
        if (!url) return @{@"text": @""};
        NSMutableURLRequest *request = [NSMutableURLRequest requestWithURL:url
            cachePolicy:NSURLRequestReturnCacheDataElseLoad timeoutInterval:15];
        NSData *data = [NSURLConnection sendSynchronousRequest:request
                                            returningResponse:NULL error:NULL];
        if (!data) return @{@"text": @""};
        NSString *text = [[[NSString alloc] initWithData:data
                                                encoding:NSUTF8StringEncoding] autorelease];
        return @{@"text": text ?: @""};
    }

    // --- share menu ---
    if ([method isEqualToString:@"share.showPicker"]) {
        NSMutableArray *items = [NSMutableArray array];
        for (NSString *text in payload[@"texts"] ?: @[]) [items addObject:text];
        for (NSString *url in payload[@"urls"] ?: @[]) {
            NSURL *parsed = [NSURL URLWithString:url];
            if (parsed) [items addObject:parsed];
        }
        for (NSString *file in payload[@"filePaths"] ?: @[])
            [items addObject:[NSURL fileURLWithPath:file]];
        if (![items count]) return [NSNull null];

        NSSharingServicePicker *picker =
            [[[NSSharingServicePicker alloc] initWithItems:items] autorelease];
        NSWindow *window = [[self windowForPayload:payload] window];
        NSView *anchorView = [window contentView];
        if (!anchorView) return [NSNull null];
        NSRect box = payload[@"x"] ?
            NSMakeRect([payload[@"x"] doubleValue],
                       NSHeight([anchorView bounds]) - [payload[@"y"] doubleValue], 1, 1) :
            NSMakeRect(NSMidX([anchorView bounds]), NSMidY([anchorView bounds]), 1, 1);
        [picker showRelativeToRect:box ofView:anchorView preferredEdge:NSMinYEdge];
        return [NSNull null];
    }

    // --- views hosted inside a window ---
    if ([method isEqualToString:@"view.setBounds"]) {
        EHWindow *view = [self windowForPayload:payload];
        NSView *webView = [view webView];
        NSView *parent = [webView superview];
        if (!parent) return [NSNull null];
        // Bounds arrive in the top-left origin the app side works in.
        CGFloat height = [payload[@"height"] doubleValue];
        NSRect frame = NSMakeRect([payload[@"x"] doubleValue],
                                  NSHeight([parent bounds]) - [payload[@"y"] doubleValue] - height,
                                  [payload[@"width"] doubleValue], height);
        [webView setFrame:frame];
        return [NSNull null];
    }
    if ([method isEqualToString:@"view.getBounds"]) {
        NSView *webView = [[self windowForPayload:payload] webView];
        NSView *parent = [webView superview];
        NSRect frame = [webView frame];
        return @{@"x": @(frame.origin.x),
                 @"y": @(parent ? NSHeight([parent bounds]) - NSMaxY(frame) : frame.origin.y),
                 @"width": @(frame.size.width), @"height": @(frame.size.height)};
    }
    if ([method isEqualToString:@"view.setAutoResize"]) {
        NSView *webView = [[self windowForPayload:payload] webView];
        NSUInteger mask = NSViewNotSizable;
        if ([payload[@"width"] boolValue]) mask |= NSViewWidthSizable;
        if ([payload[@"height"] boolValue]) mask |= NSViewHeightSizable;
        if ([payload[@"horizontal"] boolValue]) mask |= NSViewMinXMargin | NSViewMaxXMargin;
        if ([payload[@"vertical"] boolValue]) mask |= NSViewMinYMargin | NSViewMaxYMargin;
        [webView setAutoresizingMask:mask];
        return [NSNull null];
    }
    if ([method isEqualToString:@"view.removeFromWindow"]) {
        [[[self windowForPayload:payload] webView] removeFromSuperview];
        return [NSNull null];
    }
    if ([method isEqualToString:@"view.addToWindow"]) {
        EHWindow *view = [self windowWithId:[payload[@"viewId"] integerValue]];
        EHWindow *host = [self windowForPayload:payload];
        if (view && host) [[[host window] contentView] addSubview:[view webView]];
        return [NSNull null];
    }

    // --- desktopCapturer ---
    if ([method isEqualToString:@"desktop.getSources"]) {
        NSArray *types = payload[@"types"] ?: @[@"screen"];
        NSSize thumbnail = NSMakeSize(
            [payload[@"thumbnailWidth"] doubleValue] ?: 150,
            [payload[@"thumbnailHeight"] doubleValue] ?: 150);
        NSMutableArray *sources = [NSMutableArray array];

        if ([types containsObject:@"screen"]) {
            CGDirectDisplayID displays[16];
            uint32_t count = 0;
            CGGetActiveDisplayList(16, displays, &count);
            for (uint32_t i = 0; i < count; i++) {
                CGImageRef shot = CGDisplayCreateImage(displays[i]);
                [sources addObject:@{
                    @"id": [NSString stringWithFormat:@"screen:%u:0", displays[i]],
                    @"name": count == 1 ? @"Entire Screen"
                                        : [NSString stringWithFormat:@"Screen %u", i + 1],
                    @"display_id": [NSString stringWithFormat:@"%u", displays[i]],
                    @"thumbnail": [self encodeImage:shot fitting:thumbnail] ?: @"",
                    @"appIcon": @"",
                }];
                if (shot) CGImageRelease(shot);
            }
        }

        if ([types containsObject:@"window"]) {
            CFArrayRef listing = CGWindowListCopyWindowInfo(
                kCGWindowListOptionOnScreenOnly | kCGWindowListExcludeDesktopElements, kCGNullWindowID);
            for (NSDictionary *entry in (NSArray *)listing) {
                // Menu bars, the dock and other chrome sit in the layers above
                // ordinary windows and are not capture sources.
                if ([entry[(NSString *)kCGWindowLayer] integerValue] != 0) continue;
                NSNumber *number = entry[(NSString *)kCGWindowNumber];
                NSString *title = entry[(NSString *)kCGWindowName];
                NSString *owner = entry[(NSString *)kCGWindowOwnerName] ?: @"";
                CGImageRef shot = CGWindowListCreateImage(CGRectNull,
                    kCGWindowListOptionIncludingWindow, [number unsignedIntValue],
                    kCGWindowImageBoundsIgnoreFraming);
                [sources addObject:@{
                    @"id": [NSString stringWithFormat:@"window:%@:0", number],
                    @"name": [title length] ? title : owner,
                    @"display_id": @"",
                    @"thumbnail": [self encodeImage:shot fitting:thumbnail] ?: @"",
                    @"appIcon": [self encodeApplicationIconFor:
                        entry[(NSString *)kCGWindowOwnerPID]] ?: @"",
                }];
                if (shot) CGImageRelease(shot);
            }
            if (listing) CFRelease(listing);
        }
        return @{@"sources": sources};
    }
    if ([method isEqualToString:@"desktop.capture"]) {
        NSString *sourceId = payload[@"sourceId"] ?: @"";
        NSArray *parts = [sourceId componentsSeparatedByString:@":"];
        if ([parts count] < 2) return @{@"png": @""};
        CGImageRef shot = NULL;
        if ([parts[0] isEqualToString:@"screen"])
            shot = CGDisplayCreateImage((CGDirectDisplayID)[parts[1] intValue]);
        else
            shot = CGWindowListCreateImage(CGRectNull, kCGWindowListOptionIncludingWindow,
                (CGWindowID)[parts[1] intValue], kCGWindowImageBoundsIgnoreFraming);
        NSString *encoded = [self encodeImage:shot fitting:NSZeroSize];
        if (shot) CGImageRelease(shot);
        return @{@"png": encoded ?: @""};
    }

    // --- webRequest ---
    if ([method isEqualToString:@"webRequest.setFilters"]) {
        if (!_webRequestFilters) _webRequestFilters = [[NSMutableDictionary alloc] init];
        NSString *stage = payload[@"stage"] ?: @"";
        NSArray *patterns = payload[@"patterns"];
        if ([patterns isKindOfClass:[NSArray class]]) _webRequestFilters[stage] = patterns;
        else [_webRequestFilters removeObjectForKey:stage];
        return @{};
    }

    // --- menu ---
    if ([method isEqualToString:@"menu.setApplicationMenu"]) {
        NSArray *template = payload[@"template"];
        NSMenu *menu = [self buildMenuFromTemplate:template];
        if (getenv("EH_DEBUG")) {
            NSMutableArray *shape = [NSMutableArray array];
            for (NSDictionary *entry in template)
                [shape addObject:[NSString stringWithFormat:@"%@(sub=%@)", entry[@"label"],
                    [entry[@"submenu"] isKindOfClass:[NSArray class]] ?
                        @([entry[@"submenu"] count]) : @"none"]];
            NSLog(@"[host] menu template: %@ -> NSMenu with %ld items",
                  [shape componentsJoinedByString:@", "], (long)[menu numberOfItems]);
        }
        [NSApp setMainMenu:menu];
        [self fullScreenStateChanged:nil];
        return [NSNull null];
    }

    // --- shell / clipboard ---
    if ([method isEqualToString:@"shell.openExternal"]) {
        NSURL *url = [NSURL URLWithString:payload[@"url"]];
        if (url) [[NSWorkspace sharedWorkspace] openURL:url];
        return [NSNull null];
    }
    if ([method isEqualToString:@"shell.showItemInFolder"]) {
        [[NSWorkspace sharedWorkspace] selectFile:payload[@"path"] inFileViewerRootedAtPath:@""];
        return [NSNull null];
    }
    if ([method isEqualToString:@"shell.beep"]) { NSBeep(); return [NSNull null]; }
    if ([method isEqualToString:@"clipboard.read"]) {
        NSPasteboard *board = [self pasteboardNamed:payload[@"pasteboard"]];
        NSString *what = payload[@"what"];
        if ([what isEqualToString:@"text"])
            return [board stringForType:NSPasteboardTypeString] ?: @"";
        if ([what isEqualToString:@"html"])
            return [board stringForType:NSPasteboardTypeHTML] ?: @"";
        if ([what isEqualToString:@"rtf"]) {
            NSData *rtf = [board dataForType:NSPasteboardTypeRTF];
            return rtf ? [rtf base64EncodedStringWithOptions:0] : @"";
        }
        if ([what isEqualToString:@"image"]) {
            NSData *data = [board dataForType:NSPasteboardTypePNG];
            if (!data) {
                NSData *tiff = [board dataForType:NSPasteboardTypeTIFF];
                if (tiff) {
                    NSBitmapImageRep *rep = [NSBitmapImageRep imageRepWithData:tiff];
                    data = [rep representationUsingType:NSPNGFileType properties:@{}];
                }
            }
            return data ? [data base64EncodedStringWithOptions:0] : @"";
        }
        if ([what isEqualToString:@"bookmark"]) {
            NSString *url = [board stringForType:@"public.url"] ?: @"";
            return @{@"title": [board stringForType:@"public.url-name"] ?: @"", @"url": url};
        }
        if ([what isEqualToString:@"formats"]) {
            NSMutableArray *formats = [NSMutableArray array];
            for (NSString *type in [board types]) [formats addObject:type];
            return formats;
        }
        if ([what isEqualToString:@"custom"])
            return [board stringForType:payload[@"format"] ?: @""] ?: @"";
        return @"";
    }
    if ([method isEqualToString:@"clipboard.write"]) {
        NSPasteboard *board = [self pasteboardNamed:payload[@"pasteboard"]];
        if (![payload[@"append"] boolValue]) [board clearContents];
        NSDictionary *data = payload[@"data"];
        if ([data[@"text"] isKindOfClass:[NSString class]])
            [board setString:data[@"text"] forType:NSPasteboardTypeString];
        if ([data[@"html"] isKindOfClass:[NSString class]])
            [board setString:data[@"html"] forType:NSPasteboardTypeHTML];
        if ([data[@"rtf"] isKindOfClass:[NSString class]]) {
            NSData *rtf = [[[NSData alloc] initWithBase64EncodedString:data[@"rtf"]
                                                               options:0] autorelease];
            if (rtf) [board setData:rtf forType:NSPasteboardTypeRTF];
        }
        if ([data[@"image"] isKindOfClass:[NSString class]]) {
            NSData *png = [[[NSData alloc] initWithBase64EncodedString:data[@"image"]
                                                              options:0] autorelease];
            if (png) [board setData:png forType:NSPasteboardTypePNG];
        }
        if ([data[@"bookmark"] isKindOfClass:[NSString class]])
            [board setString:data[@"bookmark"] forType:@"public.url"];
        NSDictionary *custom = data[@"custom"];
        if ([custom isKindOfClass:[NSDictionary class]]) {
            for (NSString *format in custom) [board setString:custom[format] forType:format];
        }
        return [NSNull null];
    }
    if ([method isEqualToString:@"clipboard.clear"]) {
        [[self pasteboardNamed:payload[@"pasteboard"]] clearContents];
        return [NSNull null];
    }
    if ([method isEqualToString:@"clipboard.has"]) {
        NSPasteboard *board = [self pasteboardNamed:payload[@"pasteboard"]];
        return @([[board types] containsObject:payload[@"format"] ?: @""]);
    }

    // --- safe storage ---
    if ([method isEqualToString:@"safeStorage.isAvailable"]) {
        return @([self safeStorageKey] != nil);
    }
    if ([method isEqualToString:@"safeStorage.encrypt"]) {
        NSData *encrypted = [self encryptString:payload[@"text"] ?: @""];
        return encrypted ? [encrypted base64EncodedStringWithOptions:0] : @"";
    }
    if ([method isEqualToString:@"safeStorage.decrypt"]) {
        NSData *blob = [[[NSData alloc] initWithBase64EncodedString:payload[@"data"] ?: @""
                                                            options:0] autorelease];
        return [self decryptData:blob] ?: @"";
    }

    // --- power ---
    if ([method isEqualToString:@"power.getSystemIdleTime"]) {
        CFTimeInterval idle = CGEventSourceSecondsSinceLastEventType(
            kCGEventSourceStateCombinedSessionState, kCGAnyInputEventType);
        return @((NSInteger)idle);
    }
    if ([method isEqualToString:@"power.isOnBatteryPower"]) {
        CFTypeRef info = IOPSCopyPowerSourcesInfo();
        BOOL onBattery = NO;
        if (info) {
            CFStringRef source = IOPSGetProvidingPowerSourceType(info);
            // IOPSGetProvidingPowerSourceType reports "Battery Power" or "AC Power".
            onBattery = source && CFEqual(source, CFSTR("Battery Power"));
            CFRelease(info);
        }
        return @(onBattery);
    }
    if ([method isEqualToString:@"power.getThermalState"]) {
        // This OS predates NSProcessInfo's thermal state, but the power manager
        // reports how far the CPU is being throttled, which is the same signal.
        CFDictionaryRef status = NULL;
        NSInteger speedLimit = 100;
        if (IOPMCopyCPUPowerStatus(&status) == kIOReturnSuccess && status) {
            NSNumber *limit = (NSNumber *)CFDictionaryGetValue(status, CFSTR("CPU_Speed_Limit"));
            if (limit) speedLimit = [limit integerValue];
            CFRelease(status);
        }
        if (speedLimit >= 100) return @"nominal";
        if (speedLimit >= 75) return @"fair";
        if (speedLimit >= 50) return @"serious";
        return @"critical";
    }
    if ([method isEqualToString:@"power.startBlocker"]) {
        BOOL preventDisplaySleep = [payload[@"type"] isEqualToString:@"prevent-display-sleep"];
        IOPMAssertionID assertion = kIOPMNullAssertionID;
        CFStringRef assertionType = preventDisplaySleep
            ? kIOPMAssertionTypeNoDisplaySleep : kIOPMAssertionTypeNoIdleSleep;
        IOReturn result = IOPMAssertionCreateWithName(assertionType, kIOPMAssertionLevelOn,
            CFSTR("Electron app requested that sleep be prevented"), &assertion);
        if (result != kIOReturnSuccess) return @(-1);
        NSNumber *blockerId = @(_nextBlockerId++);
        _powerBlockers[blockerId] = @(assertion);
        return blockerId;
    }
    if ([method isEqualToString:@"power.stopBlocker"]) {
        NSNumber *blockerId = @([payload[@"blockerId"] integerValue]);
        NSNumber *assertion = _powerBlockers[blockerId];
        if (assertion) {
            IOPMAssertionRelease((IOPMAssertionID)[assertion unsignedIntValue]);
            [_powerBlockers removeObjectForKey:blockerId];
        }
        return [NSNull null];
    }

    // --- system preferences ---
    if ([method isEqualToString:@"systemPreferences.getUserDefault"]) {
        id value = [[NSUserDefaults standardUserDefaults] objectForKey:payload[@"key"] ?: @""];
        NSString *type = payload[@"type"];
        if ([type isEqualToString:@"boolean"]) return @([value boolValue]);
        if ([type isEqualToString:@"integer"]) return @([value integerValue]);
        if ([type isEqualToString:@"float"] || [type isEqualToString:@"double"])
            return @([value doubleValue]);
        if ([value isKindOfClass:[NSString class]] || [value isKindOfClass:[NSNumber class]] ||
            [value isKindOfClass:[NSArray class]] || [value isKindOfClass:[NSDictionary class]])
            return value;
        return value ? [value description] : @"";
    }
    if ([method isEqualToString:@"systemPreferences.setUserDefault"]) {
        [[NSUserDefaults standardUserDefaults] setObject:payload[@"value"]
                                                  forKey:payload[@"key"] ?: @""];
        return [NSNull null];
    }
    if ([method isEqualToString:@"systemPreferences.removeUserDefault"]) {
        [[NSUserDefaults standardUserDefaults] removeObjectForKey:payload[@"key"] ?: @""];
        return [NSNull null];
    }
    if ([method isEqualToString:@"systemPreferences.getAccentColor"]) {
        NSColor *accent = [[NSColor selectedControlColor]
            colorUsingColorSpaceName:NSCalibratedRGBColorSpace];
        if (!accent) return @"007affff";
        return [NSString stringWithFormat:@"%02x%02x%02x%02x",
                (unsigned)([accent redComponent] * 255), (unsigned)([accent greenComponent] * 255),
                (unsigned)([accent blueComponent] * 255), (unsigned)([accent alphaComponent] * 255)];
    }
    if ([method isEqualToString:@"systemPreferences.getColor"]) {
        NSDictionary *colors = @{
            @"control-background": [NSColor controlBackgroundColor],
            @"control": [NSColor controlColor], @"control-text": [NSColor controlTextColor],
            @"disabled-control-text": [NSColor disabledControlTextColor],
            @"highlight": [NSColor highlightColor], @"selected-text": [NSColor selectedTextColor],
            @"selected-text-background": [NSColor selectedTextBackgroundColor],
            @"text": [NSColor textColor], @"window-background": [NSColor windowBackgroundColor],
            @"window-text": [NSColor windowFrameTextColor],
            @"link": [NSColor blueColor], @"header": [NSColor headerColor],
            @"grid": [NSColor gridColor], @"shadow": [NSColor shadowColor]};
        NSColor *color = [colors[payload[@"name"] ?: @""]
            colorUsingColorSpaceName:NSCalibratedRGBColorSpace];
        if (!color) return @"#000000";
        return [NSString stringWithFormat:@"#%02x%02x%02x",
                (unsigned)([color redComponent] * 255), (unsigned)([color greenComponent] * 255),
                (unsigned)([color blueComponent] * 255)];
    }
    if ([method isEqualToString:@"systemPreferences.subscribeNotification"]) {
        NSString *name = payload[@"name"];
        if ([name length]) {
            [[NSDistributedNotificationCenter defaultCenter]
                addObserver:self selector:@selector(distributedNotification:)
                       name:name object:nil];
        }
        return @([payload[@"subscriptionId"] integerValue]);
    }

    // --- shell ---
    if ([method isEqualToString:@"shell.trashItem"]) {
        NSString *path = payload[@"path"] ?: @"";
        NSInteger tag = 0;
        BOOL ok = [[NSWorkspace sharedWorkspace]
            performFileOperation:NSWorkspaceRecycleOperation
                          source:[path stringByDeletingLastPathComponent]
                     destination:@""
                           files:@[[path lastPathComponent]]
                             tag:&tag];
        return @(ok && tag == 0);
    }
    if ([method isEqualToString:@"shell.openPath"]) {
        BOOL ok = [[NSWorkspace sharedWorkspace] openFile:payload[@"path"] ?: @""];
        return ok ? @"" : @"the file could not be opened";
    }

    // --- images ---
    if ([method isEqualToString:@"image.transform"]) {
        NSData *source = [[[NSData alloc] initWithBase64EncodedString:payload[@"png"] ?: @""
                                                              options:0] autorelease];
        NSImage *image = source ? [[[NSImage alloc] initWithData:source] autorelease] : nil;
        if (!image) return @{@"png": @"", @"width": @0, @"height": @0};

        NSSize size = [image size];
        NSString *operation = payload[@"operation"];
        if ([operation isEqualToString:@"resize"]) {
            CGFloat width = [payload[@"width"] doubleValue] ?: size.width;
            CGFloat height = [payload[@"height"] doubleValue] ?: size.height;
            NSImage *resized = [[[NSImage alloc] initWithSize:NSMakeSize(width, height)] autorelease];
            [resized lockFocus];
            [image drawInRect:NSMakeRect(0, 0, width, height)
                     fromRect:NSZeroRect operation:NSCompositeCopy fraction:1.0];
            [resized unlockFocus];
            image = resized;
        } else if ([operation isEqualToString:@"crop"]) {
            NSRect box = NSMakeRect([payload[@"x"] doubleValue], [payload[@"y"] doubleValue],
                                    [payload[@"width"] doubleValue], [payload[@"height"] doubleValue]);
            NSImage *cropped = [[[NSImage alloc] initWithSize:box.size] autorelease];
            [cropped lockFocus];
            [image drawInRect:NSMakeRect(0, 0, box.size.width, box.size.height)
                     fromRect:box operation:NSCompositeCopy fraction:1.0];
            [cropped unlockFocus];
            image = cropped;
        }

        NSBitmapImageRep *rep = [NSBitmapImageRep imageRepWithData:[image TIFFRepresentation]];
        BOOL jpeg = [payload[@"format"] isEqualToString:@"jpeg"];
        NSDictionary *properties = jpeg
            ? @{NSImageCompressionFactor: @([payload[@"quality"] doubleValue] ?: 0.9)}
            : @{};
        NSData *out = [rep representationUsingType:(jpeg ? NSJPEGFileType : NSPNGFileType)
                                        properties:properties];
        return @{@"png": out ? [out base64EncodedStringWithOptions:0] : @"",
                 @"width": @([image size].width), @"height": @([image size].height)};
    }

    // --- global shortcuts ---
    if ([method isEqualToString:@"globalShortcut.register"]) {
        return @([self registerHotKey:payload[@"accelerator"]
                          shortcutId:[payload[@"shortcutId"] integerValue]]);
    }
    if ([method isEqualToString:@"globalShortcut.unregister"]) {
        [self unregisterHotKeyWithId:[payload[@"shortcutId"] integerValue]];
        return [NSNull null];
    }
    if ([method isEqualToString:@"globalShortcut.unregisterAll"]) {
        for (NSNumber *key in [_hotKeys allKeys]) [self unregisterHotKeyWithId:[key integerValue]];
        return [NSNull null];
    }

    // --- notifications ---
    if ([method isEqualToString:@"notification.show"]) {
        NSUserNotification *note = [[[NSUserNotification alloc] init] autorelease];
        [note setTitle:payload[@"title"] ?: @""];
        if ([payload[@"subtitle"] length]) [note setSubtitle:payload[@"subtitle"]];
        [note setInformativeText:payload[@"body"] ?: @""];
        [note setUserInfo:@{@"notificationId": payload[@"notificationId"] ?: @0}];
        if ([payload[@"silent"] boolValue] == NO)
            [note setSoundName:NSUserNotificationDefaultSoundName];
        if ([payload[@"hasReply"] boolValue]) {
            [note setHasReplyButton:YES];
            if ([payload[@"replyPlaceholder"] length])
                [note setResponsePlaceholder:payload[@"replyPlaceholder"]];
        }
        NSArray *actions = payload[@"actions"];
        if ([actions isKindOfClass:[NSArray class]] && [actions count] > 0) {
            [note setHasActionButton:YES];
            [note setActionButtonTitle:actions[0][@"text"] ?: @"Show"];
        }
        NSUserNotificationCenter *center = [NSUserNotificationCenter defaultUserNotificationCenter];
        [center setDelegate:self];
        [center deliverNotification:note];
        return [NSNull null];
    }
    if ([method isEqualToString:@"notification.close"]) {
        NSUserNotificationCenter *center = [NSUserNotificationCenter defaultUserNotificationCenter];
        for (NSUserNotification *note in [center deliveredNotifications]) {
            if ([[note userInfo][@"notificationId"] isEqual:payload[@"notificationId"]])
                [center removeDeliveredNotification:note];
        }
        return [NSNull null];
    }
    if ([method isEqualToString:@"notification.isSupported"]) {
        return @([NSUserNotificationCenter defaultUserNotificationCenter] != nil);
    }

    // --- tray ---
    if ([method isEqualToString:@"tray.create"]) {
        NSStatusItem *item = [[[NSStatusBar systemStatusBar]
            statusItemWithLength:NSVariableStatusItemLength] retain];
        NSNumber *trayId = @([payload[@"trayId"] integerValue]);
        [item setHighlightMode:YES];
        [item setTarget:self];
        [item setAction:@selector(trayClicked:)];
        if ([item respondsToSelector:@selector(button)])
            [[item performSelector:@selector(button)] setTag:[trayId integerValue]];
        _trays[trayId] = item;
        [item release];
        [self applyTrayImage:payload[@"image"] toItem:item];
        if ([payload[@"tooltip"] length]) [item setToolTip:payload[@"tooltip"]];
        return [NSNull null];
    }
    if ([method isEqualToString:@"tray.setImage"]) {
        [self applyTrayImage:payload[@"image"]
                      toItem:_trays[@([payload[@"trayId"] integerValue])]];
        return [NSNull null];
    }
    if ([method isEqualToString:@"tray.setToolTip"]) {
        [_trays[@([payload[@"trayId"] integerValue])] setToolTip:payload[@"tooltip"] ?: @""];
        return [NSNull null];
    }
    if ([method isEqualToString:@"tray.setTitle"]) {
        [_trays[@([payload[@"trayId"] integerValue])] setTitle:payload[@"title"] ?: @""];
        return [NSNull null];
    }
    if ([method isEqualToString:@"tray.setContextMenu"]) {
        NSStatusItem *item = _trays[@([payload[@"trayId"] integerValue])];
        [item setMenu:[self buildMenuFromTemplate:payload[@"template"]]];
        return [NSNull null];
    }
    if ([method isEqualToString:@"tray.destroy"]) {
        NSNumber *trayId = @([payload[@"trayId"] integerValue]);
        NSStatusItem *item = _trays[trayId];
        if (item) [[NSStatusBar systemStatusBar] removeStatusItem:item];
        [_trays removeObjectForKey:trayId];
        return [NSNull null];
    }

    // --- downloads ---
    if ([method isEqualToString:@"download.start"]) {
        NSURL *url = [NSURL URLWithString:payload[@"url"] ?: @""];
        if (!url) { *error = @"invalid download URL"; return nil; }
        NSURLRequest *request = [NSURLRequest requestWithURL:url];
        NSURLDownload *download = [[NSURLDownload alloc] initWithRequest:request delegate:self];
        [self registerDownload:download url:[url absoluteString]];
        [download release];
        return [NSNull null];
    }
    // Pausing keeps the bytes already fetched so the transfer can pick up where
    // it left off. The engine's own resume data is used when it offers any;
    // otherwise the rest is asked for with a range request and joined onto what
    // is already on disk.
    if ([method isEqualToString:@"download.pause"]) {
        NSNumber *key = @([payload[@"downloadId"] integerValue]);
        NSURLDownload *download = _downloads[key];
        NSMutableDictionary *info = _downloadInfo[key];
        if (!download || !info) return @{@"paused": @NO};
        if (![info[@"resumable"] boolValue]) return @{@"paused": @NO};

        [download cancel];
        NSData *resumeData = [download resumeData];
        if (resumeData) {
            if (!_downloadResumeData) _downloadResumeData = [[NSMutableDictionary alloc] init];
            _downloadResumeData[key] = resumeData;
        }
        info[@"paused"] = @YES;
        [_downloads removeObjectForKey:key];

        // Whatever reached disk is what the rest will be added to.
        NSString *savePath = info[@"savePath"] ?: @"";
        NSDictionary *attributes = [[NSFileManager defaultManager]
            attributesOfItemAtPath:savePath error:NULL];
        info[@"resumeFrom"] = attributes[NSFileSize] ?: @0;
        [self updateDownload:key with:@{@"state": @"progressing", @"paused": @YES}];
        return @{@"paused": @YES};
    }
    if ([method isEqualToString:@"download.resume"]) {
        NSNumber *key = @([payload[@"downloadId"] integerValue]);
        NSMutableDictionary *info = _downloadInfo[key];
        if (!info || ![info[@"paused"] boolValue]) return @{@"resumed": @NO};

        NSURLDownload *download = nil;
        NSData *resumeData = _downloadResumeData[key];
        if (resumeData) {
            download = [[NSURLDownload alloc] initWithResumeData:resumeData
                                                        delegate:self
                                                            path:info[@"savePath"] ?: @""];
        }
        if (!download) {
            // Ask for the part that is missing and add it to the file that is
            // already there.
            long long from = [info[@"resumeFrom"] longLongValue];
            NSMutableURLRequest *request = [NSMutableURLRequest requestWithURL:
                [NSURL URLWithString:info[@"url"] ?: @""]];
            [request setValue:[NSString stringWithFormat:@"bytes=%lld-", from]
           forHTTPHeaderField:@"Range"];
            NSString *partPath = [(info[@"savePath"] ?: @"")
                stringByAppendingPathExtension:@"part"];
            info[@"appendTo"] = info[@"savePath"] ?: @"";
            info[@"partPath"] = partPath;
            download = [[NSURLDownload alloc] initWithRequest:request delegate:self];
        }
        if (!download) return @{@"resumed": @NO};

        _downloads[key] = download;
        objc_setAssociatedObject(download, @selector(registerDownload:url:),
                                 key, OBJC_ASSOCIATION_RETAIN);
        [download setDeletesFileUponFailure:NO];
        [_downloadResumeData removeObjectForKey:key];
        info[@"paused"] = @NO;
        [download release];
        [self updateDownload:key with:@{@"state": @"progressing", @"paused": @NO}];
        return @{@"resumed": @YES};
    }
    if ([method isEqualToString:@"download.canResume"]) {
        NSNumber *key = @([payload[@"downloadId"] integerValue]);
        NSMutableDictionary *info = _downloadInfo[key];
        return @([info[@"paused"] boolValue] &&
                 (_downloadResumeData[key] != nil || info[@"resumeFrom"] != nil));
    }
    if ([method isEqualToString:@"download.cancel"]) {
        NSNumber *key = @([payload[@"downloadId"] integerValue]);
        [_downloads[key] cancel];
        [self updateDownload:key with:@{@"state": @"cancelled"}];
        [_channel emit:@"download.done" payload:_downloadInfo[key]];
        [_downloads removeObjectForKey:key];
        return [NSNull null];
    }
    if ([method isEqualToString:@"download.setSavePath"]) {
        NSNumber *key = @([payload[@"downloadId"] integerValue]);
        NSMutableDictionary *info = _downloadInfo[key];
        if (info && payload[@"path"]) info[@"savePath"] = payload[@"path"];
        return [NSNull null];
    }

    // --- custom URL schemes ---
    if ([method isEqualToString:@"protocol.register"]) {
        [NSURLProtocol registerClass:[EHProtocol class]];
        [EHProtocol setChannel:_channel];
        [EHProtocol registerScheme:payload[@"scheme"]];
        // WebKit treats a registered scheme as local so pages served from it can
        // load their own resources.
        if ([payload[@"privileged"] boolValue])
            [WebView registerURLSchemeAsLocal:payload[@"scheme"] ?: @""];
        return @YES;
    }
    if ([method isEqualToString:@"protocol.unregister"]) {
        [EHProtocol unregisterScheme:payload[@"scheme"]];
        return @YES;
    }
    if ([method isEqualToString:@"protocol.isRegistered"]) {
        return @([EHProtocol handlesScheme:payload[@"scheme"]]);
    }
    if ([method isEqualToString:@"protocol.respond"]) {
        [EHProtocol completeRequest:payload[@"requestId"] with:payload];
        return [NSNull null];
    }

    // --- session ---
    if ([method isEqualToString:@"session.clearCache"]) {
        [[NSURLCache sharedURLCache] removeAllCachedResponses];
        return [NSNull null];
    }
    if ([method isEqualToString:@"session.getCacheSize"]) {
        return @([[NSURLCache sharedURLCache] currentDiskUsage]);
    }
    if ([method isEqualToString:@"session.clearAuthCache"]) {
        NSURLCredentialStorage *storage = [NSURLCredentialStorage sharedCredentialStorage];
        NSDictionary *all = [storage allCredentials];
        for (NSURLProtectionSpace *space in all) {
            NSDictionary *credentials = all[space];
            for (NSString *user in credentials)
                [storage removeCredential:credentials[user] forProtectionSpace:space];
        }
        return [NSNull null];
    }
    if ([method isEqualToString:@"session.clearStorageData"]) {
        NSArray *types = payload[@"storages"];
        BOOL all = ![types isKindOfClass:[NSArray class]] || [types count] == 0;
        // An origin narrows this to one site. Without one it clears everything,
        // which is what the app asked for.
        NSString *origin = payload[@"origin"];
        NSString *originHost = [origin length] ? [[NSURL URLWithString:origin] host] : nil;
        if (all || [types containsObject:@"cookies"]) {
            NSHTTPCookieStorage *cookies = [NSHTTPCookieStorage sharedHTTPCookieStorage];
            for (NSHTTPCookie *cookie in [[cookies cookies] copy]) {
                if ([originHost length]) {
                    NSString *domain = [[cookie domain] hasPrefix:@"."]
                        ? [[cookie domain] substringFromIndex:1] : [cookie domain];
                    if (![originHost isEqualToString:domain] &&
                        ![originHost hasSuffix:[@"." stringByAppendingString:domain]]) continue;
                }
                [cookies deleteCookie:cookie];
            }
        }
        if (all || [types containsObject:@"cachestorage"] || [types containsObject:@"filesystem"])
            [[NSURLCache sharedURLCache] removeAllCachedResponses];
        if (all || [types containsObject:@"localstorage"]) {
            // WebKit1 keeps local storage as files under the app's Caches folder.
            NSString *root = [NSSearchPathForDirectoriesInDomains(
                NSCachesDirectory, NSUserDomainMask, YES) firstObject];
            NSString *identifier = [[NSBundle mainBundle] bundleIdentifier] ?: @"";
            NSString *storage = [[root stringByAppendingPathComponent:identifier]
                stringByAppendingPathComponent:@"LocalStorage"];
            [[NSFileManager defaultManager] removeItemAtPath:storage error:NULL];
        }
        return [NSNull null];
    }
    if ([method isEqualToString:@"session.resolveProxy"]) {
        NSDictionary *settings = (NSDictionary *)CFBridgingRelease(CFNetworkCopySystemProxySettings());
        NSURL *url = [NSURL URLWithString:payload[@"url"] ?: @""];
        if (!settings || !url) return @"DIRECT";
        NSArray *proxies = (NSArray *)CFBridgingRelease(CFNetworkCopyProxiesForURL(
            (__bridge CFURLRef)url, (__bridge CFDictionaryRef)settings));
        for (NSDictionary *proxy in proxies) {
            NSString *type = proxy[(NSString *)kCFProxyTypeKey];
            if ([type isEqualToString:(NSString *)kCFProxyTypeNone]) return @"DIRECT";
            NSString *host = proxy[(NSString *)kCFProxyHostNameKey];
            NSNumber *port = proxy[(NSString *)kCFProxyPortNumberKey];
            if (host) return [NSString stringWithFormat:@"PROXY %@:%@", host, port ?: @80];
        }
        return @"DIRECT";
    }

    // --- cookies ---
    // Backed by the shared cookie storage the WebViews already use, so what the
    // app reads here is what the pages actually got.
    if ([method isEqualToString:@"cookies.get"]) {
        NSHTTPCookieStorage *storage = [NSHTTPCookieStorage sharedHTTPCookieStorage];
        NSArray *cookies = payload[@"url"] && [payload[@"url"] length]
            ? [storage cookiesForURL:[NSURL URLWithString:payload[@"url"]]]
            : [storage cookies];
        NSMutableArray *out = [NSMutableArray array];
        for (NSHTTPCookie *cookie in cookies) {
            if (payload[@"name"] && ![[cookie name] isEqualToString:payload[@"name"]]) continue;
            if (payload[@"domain"] && [[cookie domain] rangeOfString:payload[@"domain"]].location == NSNotFound)
                continue;
            [out addObject:[self describeCookie:cookie]];
        }
        return out;
    }
    if ([method isEqualToString:@"cookies.set"]) {
        NSURL *url = [NSURL URLWithString:payload[@"url"] ?: @""];
        NSMutableDictionary *properties = [NSMutableDictionary dictionary];
        properties[NSHTTPCookieName] = payload[@"name"] ?: @"";
        properties[NSHTTPCookieValue] = payload[@"value"] ?: @"";
        properties[NSHTTPCookiePath] = payload[@"path"] ?: @"/";
        properties[NSHTTPCookieDomain] = payload[@"domain"] ?: [url host] ?: @"";
        if ([payload[@"secure"] boolValue]) properties[NSHTTPCookieSecure] = @"TRUE";
        if (payload[@"expirationDate"])
            properties[NSHTTPCookieExpires] =
                [NSDate dateWithTimeIntervalSince1970:[payload[@"expirationDate"] doubleValue]];
        NSHTTPCookie *cookie = [NSHTTPCookie cookieWithProperties:properties];
        if (cookie) [[NSHTTPCookieStorage sharedHTTPCookieStorage] setCookie:cookie];
        return @(cookie != nil);
    }
    if ([method isEqualToString:@"cookies.remove"]) {
        NSHTTPCookieStorage *storage = [NSHTTPCookieStorage sharedHTTPCookieStorage];
        NSURL *url = [NSURL URLWithString:payload[@"url"] ?: @""];
        for (NSHTTPCookie *cookie in [storage cookiesForURL:url]) {
            if ([[cookie name] isEqualToString:payload[@"name"]]) [storage deleteCookie:cookie];
        }
        return [NSNull null];
    }
    if ([method isEqualToString:@"cookies.flushStore"]) {
        // Shared storage persists on its own; nothing to force.
        return [NSNull null];
    }

    // --- screen ---
    if ([method isEqualToString:@"screen.getDisplays"]) {
        NSMutableArray *displays = [NSMutableArray array];
        for (NSScreen *screen in [NSScreen screens])
            [displays addObject:[self describeDisplay:screen]];
        return @{@"displays": displays,
                 @"primaryId": [[self describeDisplay:[[NSScreen screens] firstObject]] objectForKey:@"id"],
                 @"cursor": [self cursorPoint]};
    }
    if ([method isEqualToString:@"screen.getCursorScreenPoint"]) {
        return [self cursorPoint];
    }

    *error = [NSString stringWithFormat:@"unimplemented host command: %@", method];
    return nil;
}

#pragma mark - Helpers

#pragma mark - Login items

// Login items live in the session's shared file list on this OS.
- (LSSharedFileListRef)loginItemsList {
    return LSSharedFileListCreate(NULL, kLSSharedFileListSessionLoginItems, NULL);
}

- (BOOL)isLoginItemPresent {
    LSSharedFileListRef list = [self loginItemsList];
    if (!list) return NO;
    NSURL *bundleURL = [[NSBundle mainBundle] bundleURL];
    UInt32 seed = 0;
    NSArray *items = (NSArray *)LSSharedFileListCopySnapshot(list, &seed);
    BOOL found = NO;
    for (id item in items) {
        CFURLRef itemURL = NULL;
        if (LSSharedFileListItemResolve((LSSharedFileListItemRef)item, 0, &itemURL, NULL) == noErr
            && itemURL) {
            if ([[(NSURL *)itemURL path] isEqualToString:[bundleURL path]]) found = YES;
            CFRelease(itemURL);
        }
        if (found) break;
    }
    [items release];
    CFRelease(list);
    return found;
}

- (void)setLoginItemPresent:(BOOL)present {
    LSSharedFileListRef list = [self loginItemsList];
    if (!list) return;
    NSURL *bundleURL = [[NSBundle mainBundle] bundleURL];
    if (present) {
        LSSharedFileListItemRef added = LSSharedFileListInsertItemURL(list,
            kLSSharedFileListItemLast, NULL, NULL, (CFURLRef)bundleURL, NULL, NULL);
        if (added) CFRelease(added);
    } else {
        UInt32 seed = 0;
        NSArray *items = (NSArray *)LSSharedFileListCopySnapshot(list, &seed);
        for (id item in items) {
            CFURLRef itemURL = NULL;
            if (LSSharedFileListItemResolve((LSSharedFileListItemRef)item, 0, &itemURL, NULL) == noErr
                && itemURL) {
                if ([[(NSURL *)itemURL path] isEqualToString:[bundleURL path]])
                    LSSharedFileListItemRemove(list, (LSSharedFileListItemRef)item);
                CFRelease(itemURL);
            }
        }
        [items release];
    }
    CFRelease(list);
}

#pragma mark - Safe storage

// A 256-bit key kept in the login keychain, created once per application. This
// is what makes safeStorage actually safe rather than obfuscated.
- (NSData *)safeStorageKey {
    static NSData *cached = nil;
    if (cached) return cached;

    NSString *service = [NSString stringWithFormat:@"%@.safeStorage",
        [[NSBundle mainBundle] bundleIdentifier] ?: @"electron-webkit"];
    const char *serviceName = [service UTF8String];
    const char *account = "encryption-key";

    UInt32 length = 0;
    void *bytes = NULL;
    OSStatus status = SecKeychainFindGenericPassword(NULL,
        (UInt32)strlen(serviceName), serviceName,
        (UInt32)strlen(account), account, &length, &bytes, NULL);
    if (status == errSecSuccess && bytes) {
        cached = [[NSData alloc] initWithBytes:bytes length:length];
        SecKeychainItemFreeContent(NULL, bytes);
        return cached;
    }

    NSMutableData *fresh = [NSMutableData dataWithLength:kCCKeySizeAES256];
    if (SecRandomCopyBytes(kSecRandomDefault, kCCKeySizeAES256, [fresh mutableBytes]) != 0)
        return nil;
    status = SecKeychainAddGenericPassword(NULL,
        (UInt32)strlen(serviceName), serviceName,
        (UInt32)strlen(account), account,
        (UInt32)[fresh length], [fresh bytes], NULL);
    if (status != errSecSuccess) return nil;
    cached = [fresh copy];
    return cached;
}

- (NSData *)encryptString:(NSString *)text {
    NSData *key = [self safeStorageKey];
    NSData *plain = [text dataUsingEncoding:NSUTF8StringEncoding];
    if (!key || !plain) return nil;

    NSMutableData *iv = [NSMutableData dataWithLength:kCCBlockSizeAES128];
    if (SecRandomCopyBytes(kSecRandomDefault, kCCBlockSizeAES128, [iv mutableBytes]) != 0) return nil;

    size_t capacity = [plain length] + kCCBlockSizeAES128;
    NSMutableData *cipher = [NSMutableData dataWithLength:capacity];
    size_t written = 0;
    CCCryptorStatus status = CCCrypt(kCCEncrypt, kCCAlgorithmAES, kCCOptionPKCS7Padding,
        [key bytes], kCCKeySizeAES256, [iv bytes],
        [plain bytes], [plain length], [cipher mutableBytes], capacity, &written);
    if (status != kCCSuccess) return nil;
    [cipher setLength:written];

    NSMutableData *out = [NSMutableData dataWithData:iv];   // iv is prefixed
    [out appendData:cipher];
    return out;
}

- (NSString *)decryptData:(NSData *)blob {
    NSData *key = [self safeStorageKey];
    if (!key || [blob length] <= kCCBlockSizeAES128) return nil;

    NSData *iv = [blob subdataWithRange:NSMakeRange(0, kCCBlockSizeAES128)];
    NSData *cipher = [blob subdataWithRange:
        NSMakeRange(kCCBlockSizeAES128, [blob length] - kCCBlockSizeAES128)];
    NSMutableData *plain = [NSMutableData dataWithLength:[cipher length] + kCCBlockSizeAES128];
    size_t written = 0;
    CCCryptorStatus status = CCCrypt(kCCDecrypt, kCCAlgorithmAES, kCCOptionPKCS7Padding,
        [key bytes], kCCKeySizeAES256, [iv bytes],
        [cipher bytes], [cipher length], [plain mutableBytes], [plain length], &written);
    if (status != kCCSuccess) return nil;
    [plain setLength:written];
    return [[[NSString alloc] initWithData:plain encoding:NSUTF8StringEncoding] autorelease];
}

#pragma mark - Power and system notifications

- (void)startPowerMonitor {
    NSNotificationCenter *workspace = [[NSWorkspace sharedWorkspace] notificationCenter];
    [workspace addObserver:self selector:@selector(powerNotification:)
                      name:NSWorkspaceWillSleepNotification object:nil];
    [workspace addObserver:self selector:@selector(powerNotification:)
                      name:NSWorkspaceDidWakeNotification object:nil];
    [workspace addObserver:self selector:@selector(powerNotification:)
                      name:NSWorkspaceScreensDidSleepNotification object:nil];
    [workspace addObserver:self selector:@selector(powerNotification:)
                      name:NSWorkspaceScreensDidWakeNotification object:nil];
    // Screen lock and unlock are only published on the distributed centre.
    NSDistributedNotificationCenter *distributed = [NSDistributedNotificationCenter defaultCenter];
    [distributed addObserver:self selector:@selector(powerNotification:)
                        name:@"com.apple.screenIsLocked" object:nil];
    [distributed addObserver:self selector:@selector(powerNotification:)
                        name:@"com.apple.screenIsUnlocked" object:nil];
}

- (void)powerNotification:(NSNotification *)notification {
    NSDictionary *names = @{
        NSWorkspaceWillSleepNotification: @"suspend",
        NSWorkspaceDidWakeNotification: @"resume",
        NSWorkspaceScreensDidSleepNotification: @"lock-screen",
        NSWorkspaceScreensDidWakeNotification: @"unlock-screen",
        @"com.apple.screenIsLocked": @"lock-screen",
        @"com.apple.screenIsUnlocked": @"unlock-screen"};
    NSString *event = names[[notification name]];
    if (event) [_channel emit:@"power.event" payload:@{@"event": event}];
}

- (void)distributedNotification:(NSNotification *)notification {
    [_channel emit:@"systemPreferences.notification" payload:@{
        @"name": [notification name] ?: @"",
        @"object": [[notification object] description] ?: @""}];
}

#pragma mark - Clipboard and screen

- (NSPasteboard *)pasteboardNamed:(NSString *)name {
    if ([name isEqualToString:@"find"]) return [NSPasteboard pasteboardWithName:NSFindPboard];
    if ([name isEqualToString:@"selection"]) return [NSPasteboard generalPasteboard];
    return [NSPasteboard generalPasteboard];
}

// Electron reports display geometry with a top-left origin; Cocoa's is
// bottom-left, so y is flipped against the primary screen.
- (NSDictionary *)describeDisplay:(NSScreen *)screen {
    if (!screen) return @{};
    NSScreen *primary = [[NSScreen screens] firstObject];
    CGFloat primaryHeight = primary ? NSHeight([primary frame]) : 0;
    NSRect frame = [screen frame], visible = [screen visibleFrame];
    NSNumber *displayId = [[screen deviceDescription] objectForKey:@"NSScreenNumber"];
    CGFloat scale = [screen respondsToSelector:@selector(backingScaleFactor)]
        ? [screen backingScaleFactor] : 1.0;
    CGDirectDisplayID cgId = (CGDirectDisplayID)[displayId unsignedIntValue];
    return @{
        @"id": displayId ?: @0,
        @"label": [NSString stringWithFormat:@"Display %@", displayId ?: @0],
        @"bounds": @{@"x": @(NSMinX(frame)),
                     @"y": @(primaryHeight - NSMaxY(frame)),
                     @"width": @(NSWidth(frame)), @"height": @(NSHeight(frame))},
        @"workArea": @{@"x": @(NSMinX(visible)),
                       @"y": @(primaryHeight - NSMaxY(visible)),
                       @"width": @(NSWidth(visible)), @"height": @(NSHeight(visible))},
        @"size": @{@"width": @(NSWidth(frame)), @"height": @(NSHeight(frame))},
        @"workAreaSize": @{@"width": @(NSWidth(visible)), @"height": @(NSHeight(visible))},
        @"scaleFactor": @(scale),
        @"rotation": @(CGDisplayRotation(cgId)),
        @"internal": @(CGDisplayIsBuiltin(cgId) != 0),
        @"colorDepth": @24,
        @"depthPerComponent": @8,
        @"colorSpace": @"srgb",
        @"monochrome": @NO,
        @"accelerometerSupport": @"unknown",
        @"touchSupport": @"unavailable",
        @"detected": @YES,
        @"displayFrequency": @(CGDisplayModeGetRefreshRate(
            CGDisplayCopyDisplayMode(cgId)) ?: 60),
        @"nativeOrigin": @{@"x": @(NSMinX(frame)), @"y": @(NSMinY(frame))},
        @"maximumCursorSize": @{@"width": @0, @"height": @0}};
}

- (NSDictionary *)cursorPoint {
    // CoreGraphics already reports the cursor with a top-left origin, which is
    // the way the app side counts, and asking it works from any thread.
    CGEventRef probe = CGEventCreate(NULL);
    CGPoint location = probe ? CGEventGetLocation(probe) : CGPointZero;
    if (probe) CFRelease(probe);
    return @{@"x": @(location.x), @"y": @(location.y)};
}

- (void)screensChanged:(NSNotification *)notification {
    NSMutableArray *displays = [NSMutableArray array];
    for (NSScreen *screen in [NSScreen screens]) [displays addObject:[self describeDisplay:screen]];
    [_channel emit:@"screen.changed" payload:@{@"displays": displays}];
}

#pragma mark - Global shortcuts

// Carbon hot keys are the only way to observe a key combination while another
// application is frontmost.
static OSStatus EHHotKeyHandler(EventHandlerCallRef caller, EventRef event, void *context) {
    EventHotKeyID hotKeyID;
    if (GetEventParameter(event, kEventParamDirectObject, typeEventHotKeyID, NULL,
                          sizeof(hotKeyID), NULL, &hotKeyID) != noErr) return noErr;
    EHApp *app = (EHApp *)context;
    [app hotKeyPressed:hotKeyID.id];
    return noErr;
}

- (void)hotKeyPressed:(UInt32)shortcutId {
    [_channel emit:@"globalShortcut.pressed" payload:@{@"shortcutId": @(shortcutId)}];
}

- (void)installHotKeyHandlerOnce {
    static BOOL installed = NO;
    if (installed) return;
    installed = YES;
    EventTypeSpec eventType = {kEventClassKeyboard, kEventHotKeyPressed};
    InstallApplicationEventHandler(&EHHotKeyHandler, 1, &eventType, self, NULL);
}

// Maps the key names Electron accelerators use onto virtual key codes.
+ (NSDictionary *)virtualKeyCodes {
    static NSDictionary *codes = nil;
    if (codes) return codes;
    codes = [@{
        @"a": @(kVK_ANSI_A), @"b": @(kVK_ANSI_B), @"c": @(kVK_ANSI_C), @"d": @(kVK_ANSI_D),
        @"e": @(kVK_ANSI_E), @"f": @(kVK_ANSI_F), @"g": @(kVK_ANSI_G), @"h": @(kVK_ANSI_H),
        @"i": @(kVK_ANSI_I), @"j": @(kVK_ANSI_J), @"k": @(kVK_ANSI_K), @"l": @(kVK_ANSI_L),
        @"m": @(kVK_ANSI_M), @"n": @(kVK_ANSI_N), @"o": @(kVK_ANSI_O), @"p": @(kVK_ANSI_P),
        @"q": @(kVK_ANSI_Q), @"r": @(kVK_ANSI_R), @"s": @(kVK_ANSI_S), @"t": @(kVK_ANSI_T),
        @"u": @(kVK_ANSI_U), @"v": @(kVK_ANSI_V), @"w": @(kVK_ANSI_W), @"x": @(kVK_ANSI_X),
        @"y": @(kVK_ANSI_Y), @"z": @(kVK_ANSI_Z),
        @"0": @(kVK_ANSI_0), @"1": @(kVK_ANSI_1), @"2": @(kVK_ANSI_2), @"3": @(kVK_ANSI_3),
        @"4": @(kVK_ANSI_4), @"5": @(kVK_ANSI_5), @"6": @(kVK_ANSI_6), @"7": @(kVK_ANSI_7),
        @"8": @(kVK_ANSI_8), @"9": @(kVK_ANSI_9),
        @"f1": @(kVK_F1), @"f2": @(kVK_F2), @"f3": @(kVK_F3), @"f4": @(kVK_F4),
        @"f5": @(kVK_F5), @"f6": @(kVK_F6), @"f7": @(kVK_F7), @"f8": @(kVK_F8),
        @"f9": @(kVK_F9), @"f10": @(kVK_F10), @"f11": @(kVK_F11), @"f12": @(kVK_F12),
        @"f13": @(kVK_F13), @"f14": @(kVK_F14), @"f15": @(kVK_F15), @"f16": @(kVK_F16),
        @"f17": @(kVK_F17), @"f18": @(kVK_F18), @"f19": @(kVK_F19), @"f20": @(kVK_F20),
        @"num0": @(kVK_ANSI_Keypad0), @"num1": @(kVK_ANSI_Keypad1),
        @"num2": @(kVK_ANSI_Keypad2), @"num3": @(kVK_ANSI_Keypad3),
        @"num4": @(kVK_ANSI_Keypad4), @"num5": @(kVK_ANSI_Keypad5),
        @"num6": @(kVK_ANSI_Keypad6), @"num7": @(kVK_ANSI_Keypad7),
        @"num8": @(kVK_ANSI_Keypad8), @"num9": @(kVK_ANSI_Keypad9),
        @"numdec": @(kVK_ANSI_KeypadDecimal), @"numadd": @(kVK_ANSI_KeypadPlus),
        @"numsub": @(kVK_ANSI_KeypadMinus), @"nummult": @(kVK_ANSI_KeypadMultiply),
        @"numdiv": @(kVK_ANSI_KeypadDivide), @"numlock": @(kVK_ANSI_KeypadClear),
        @"clear": @(kVK_ANSI_KeypadClear), @"help": @(kVK_Help),
        @"capslock": @(kVK_CapsLock), @"volumeup": @(kVK_VolumeUp),
        @"volumedown": @(kVK_VolumeDown), @"volumemute": @(kVK_Mute),
        @"space": @(kVK_Space), @"tab": @(kVK_Tab), @"escape": @(kVK_Escape),
        @"esc": @(kVK_Escape), @"return": @(kVK_Return), @"enter": @(kVK_Return),
        @"backspace": @(kVK_Delete), @"delete": @(kVK_ForwardDelete),
        @"up": @(kVK_UpArrow), @"down": @(kVK_DownArrow),
        @"left": @(kVK_LeftArrow), @"right": @(kVK_RightArrow),
        @"home": @(kVK_Home), @"end": @(kVK_End),
        @"pageup": @(kVK_PageUp), @"pagedown": @(kVK_PageDown),
        @"plus": @(kVK_ANSI_Equal), @"=": @(kVK_ANSI_Equal), @"-": @(kVK_ANSI_Minus),
        @"[": @(kVK_ANSI_LeftBracket), @"]": @(kVK_ANSI_RightBracket),
        @"\\": @(kVK_ANSI_Backslash), @";": @(kVK_ANSI_Semicolon),
        @"'": @(kVK_ANSI_Quote), @",": @(kVK_ANSI_Comma), @".": @(kVK_ANSI_Period),
        @"/": @(kVK_ANSI_Slash), @"`": @(kVK_ANSI_Grave)} retain];
    return codes;
}

- (BOOL)registerHotKey:(NSString *)accelerator shortcutId:(NSInteger)shortcutId {
    if (![accelerator isKindOfClass:[NSString class]] || ![accelerator length]) return NO;
    [self installHotKeyHandlerOnce];

    UInt32 modifiers = 0;
    NSString *keyName = nil;
    for (NSString *rawPart in [accelerator componentsSeparatedByString:@"+"]) {
        NSString *part = [rawPart lowercaseString];
        if ([part isEqualToString:@"cmd"] || [part isEqualToString:@"command"] ||
            [part isEqualToString:@"cmdorctrl"] || [part isEqualToString:@"commandorcontrol"] ||
            [part isEqualToString:@"super"] || [part isEqualToString:@"meta"]) modifiers |= cmdKey;
        else if ([part isEqualToString:@"ctrl"] || [part isEqualToString:@"control"]) modifiers |= controlKey;
        else if ([part isEqualToString:@"alt"] || [part isEqualToString:@"option"]) modifiers |= optionKey;
        else if ([part isEqualToString:@"shift"]) modifiers |= shiftKey;
        else keyName = part;
    }
    NSNumber *code = [[self class] virtualKeyCodes][keyName];
    if (!code) return NO;

    EventHotKeyID hotKeyID = {'EHKY', (UInt32)shortcutId};
    EventHotKeyRef ref = NULL;
    OSStatus status = RegisterEventHotKey([code unsignedIntValue], modifiers, hotKeyID,
                                          GetApplicationEventTarget(), 0, &ref);
    if (status != noErr || !ref) return NO;
    _hotKeys[@(shortcutId)] = [NSValue valueWithPointer:ref];
    return YES;
}

- (void)unregisterHotKeyWithId:(NSInteger)shortcutId {
    NSValue *stored = _hotKeys[@(shortcutId)];
    if (!stored) return;
    UnregisterEventHotKey((EventHotKeyRef)[stored pointerValue]);
    [_hotKeys removeObjectForKey:@(shortcutId)];
}

#pragma mark - Notifications and tray

- (void)userNotificationCenter:(NSUserNotificationCenter *)center
       didActivateNotification:(NSUserNotification *)notification {
    NSNumber *notificationId = [notification userInfo][@"notificationId"];
    NSString *name = @"notification.click";
    if ([notification activationType] == NSUserNotificationActivationTypeReplied) {
        [_channel emit:@"notification.reply" payload:@{
            @"notificationId": notificationId ?: @0,
            @"reply": [[notification response] string] ?: @""}];
        return;
    }
    if ([notification activationType] == NSUserNotificationActivationTypeActionButtonClicked)
        name = @"notification.action";
    [_channel emit:name payload:@{@"notificationId": notificationId ?: @0}];
}

// Always present the banner: the app decides when to notify, and this process
// is usually frontmost when it does.
- (BOOL)userNotificationCenter:(NSUserNotificationCenter *)center
     shouldPresentNotification:(NSUserNotification *)notification {
    return YES;
}

// An image sent from the app side, given either as a file path or as base64 PNG
// bytes the way nativeImage carries them.
- (NSImage *)imageFromPayload:(id)payload {
    if ([payload isKindOfClass:[NSString class]])
        return [[[NSImage alloc] initWithContentsOfFile:payload] autorelease];
    if (![payload isKindOfClass:[NSDictionary class]]) return nil;
    NSDictionary *entry = payload;
    if ([entry[@"path"] length])
        return [[[NSImage alloc] initWithContentsOfFile:entry[@"path"]] autorelease];
    NSString *encoded = entry[@"png"] ?: entry[@"data"];
    if (![encoded length]) return nil;
    NSData *bytes = [[[NSData alloc] initWithBase64EncodedString:encoded options:0] autorelease];
    return bytes ? [[[NSImage alloc] initWithData:bytes] autorelease] : nil;
}

// Ends the nested run loop that keeps a sheet modal to its caller.
- (void)sheetDidEnd:(id)sheet returnCode:(NSInteger)code contextInfo:(void *)info {
    [NSApp stopModalWithCode:code];
}

- (void)applyDialogOptions:(NSDictionary *)payload toPanel:(NSSavePanel *)panel {
    if ([payload[@"title"] length]) [panel setTitle:payload[@"title"]];
    if ([payload[@"message"] length]) [panel setMessage:payload[@"message"]];
    if ([payload[@"buttonLabel"] length]) [panel setPrompt:payload[@"buttonLabel"]];
    if ([payload[@"defaultPath"] length] && [panel isKindOfClass:[NSOpenPanel class]])
        [panel setDirectoryURL:[NSURL fileURLWithPath:payload[@"defaultPath"]]];

    // Filters name their extensions per group; the panel takes one flat list,
    // and a "*" group means the app accepts anything.
    NSMutableArray *extensions = [NSMutableArray array];
    for (NSDictionary *filter in payload[@"filters"] ?: @[]) {
        for (NSString *extension in filter[@"extensions"] ?: @[]) {
            if ([extension isEqualToString:@"*"]) return;
            if (![extensions containsObject:extension]) [extensions addObject:extension];
        }
    }
    if ([extensions count]) [panel setAllowedFileTypes:extensions];
}

- (NSInteger)runPanel:(NSSavePanel *)panel forPayload:(NSDictionary *)payload {
    NSWindow *parent = [[self windowForPayload:payload] window];
    if (!parent) return [panel runModal];
    [panel beginSheetModalForWindow:parent completionHandler:^(NSInteger result) {
        [NSApp stopModalWithCode:result];
    }];
    return [NSApp runModalForWindow:panel];
}

// Rebuilds a trust object from the PEM text carried by a certificate object.
- (SecTrustRef)trustForCertificatePEM:(NSString *)pem {
    if (![pem length]) return NULL;
    NSMutableString *body = [NSMutableString string];
    for (NSString *line in [pem componentsSeparatedByString:@"\n"]) {
        NSString *trimmed = [line stringByTrimmingCharactersInSet:
            [NSCharacterSet whitespaceCharacterSet]];
        if ([trimmed hasPrefix:@"-----"] || ![trimmed length]) continue;
        [body appendString:trimmed];
    }
    NSData *der = [[[NSData alloc] initWithBase64EncodedString:body options:0] autorelease];
    if (![der length]) return NULL;
    SecCertificateRef certificate = SecCertificateCreateWithData(NULL, (CFDataRef)der);
    if (!certificate) return NULL;
    SecPolicyRef policy = SecPolicyCreateBasicX509();
    SecTrustRef trust = NULL;
    SecTrustCreateWithCertificates(certificate, policy, &trust);
    CFRelease(policy);
    CFRelease(certificate);
    return trust;
}

// A CoreGraphics image as base64 PNG, scaled to fit the given box when one is
// asked for.
- (NSString *)encodeImage:(CGImageRef)image fitting:(NSSize)box {
    if (!image) return nil;
    NSBitmapImageRep *rep = [[[NSBitmapImageRep alloc] initWithCGImage:image] autorelease];
    if (box.width > 0 && box.height > 0) {
        CGFloat scale = MIN(box.width / (CGFloat)CGImageGetWidth(image),
                            box.height / (CGFloat)CGImageGetHeight(image));
        if (scale < 1) {
            NSSize target = NSMakeSize(round(CGImageGetWidth(image) * scale),
                                       round(CGImageGetHeight(image) * scale));
            NSImage *scaled = [[[NSImage alloc] initWithSize:target] autorelease];
            [scaled lockFocus];
            [[NSGraphicsContext currentContext] setImageInterpolation:NSImageInterpolationHigh];
            [rep drawInRect:NSMakeRect(0, 0, target.width, target.height)];
            [scaled unlockFocus];
            NSData *tiff = [scaled TIFFRepresentation];
            rep = [NSBitmapImageRep imageRepWithData:tiff];
        }
    }
    NSData *png = [rep representationUsingType:NSPNGFileType properties:@{}];
    return png ? [png base64EncodedStringWithOptions:0] : nil;
}

- (NSString *)encodeApplicationIconFor:(NSNumber *)pid {
    if (!pid) return nil;
    NSRunningApplication *owner =
        [NSRunningApplication runningApplicationWithProcessIdentifier:[pid intValue]];
    NSImage *icon = [owner icon];
    if (!icon) return nil;
    [icon setSize:NSMakeSize(32, 32)];
    NSData *tiff = [icon TIFFRepresentation];
    NSBitmapImageRep *rep = [NSBitmapImageRep imageRepWithData:tiff];
    NSData *png = [rep representationUsingType:NSPNGFileType properties:@{}];
    return png ? [png base64EncodedStringWithOptions:0] : nil;
}

- (NSString *)shellQuoted:(NSString *)text {
    return [NSString stringWithFormat:@"'%@'",
        [text stringByReplacingOccurrencesOfString:@"'" withString:@"'\\''"]];
}

#pragma mark - webRequest

// A webRequest URL pattern, in the Chrome extension form the app side uses:
// scheme://host/path, where "*" stands for any run of characters.
- (BOOL)pattern:(NSString *)pattern matchesURL:(NSString *)url {
    if ([pattern isEqualToString:@"*"] || [pattern isEqualToString:@"<all_urls>"]) return YES;
    NSArray *parts = [pattern componentsSeparatedByString:@"*"];
    NSUInteger cursor = 0;
    for (NSUInteger i = 0; i < [parts count]; i++) {
        NSString *piece = parts[i];
        if (![piece length]) continue;
        NSRange found = [url rangeOfString:piece
                                   options:(i == 0 ? NSAnchoredSearch : 0)
                                     range:NSMakeRange(cursor, [url length] - cursor)];
        if (found.location == NSNotFound) return NO;
        cursor = found.location + found.length;
    }
    NSString *last = [parts lastObject];
    if ([parts count] > 1 && [last length] && ![pattern hasSuffix:@"*"])
        return [url hasSuffix:last];
    return YES;
}

- (BOOL)hasWebRequestListenerFor:(NSString *)stage url:(NSString *)url {
    NSArray *patterns = _webRequestFilters[stage];
    if (!patterns) return NO;
    if (![patterns count]) return YES;          // no filter means every URL
    for (NSString *pattern in patterns)
        if ([self pattern:pattern matchesURL:url]) return YES;
    return NO;
}

- (NSDictionary *)askWebRequest:(NSString *)stage details:(NSDictionary *)details {
    NSMutableDictionary *payload = [NSMutableDictionary dictionaryWithDictionary:details];
    payload[@"stage"] = stage;
    id reply = [_channel callSync:@"webRequest.dispatch" payload:payload timeout:5.0];
    return [reply isKindOfClass:[NSDictionary class]] ? reply : @{};
}

- (void)noteWebRequest:(NSString *)stage details:(NSDictionary *)details {
    if (![self hasWebRequestListenerFor:stage url:details[@"url"] ?: @""]) return;
    NSMutableDictionary *payload = [NSMutableDictionary dictionaryWithDictionary:details];
    payload[@"stage"] = stage;
    [_channel emit:@"webRequest.event" payload:payload];
}

- (void)applyTrayImage:(NSString *)path toItem:(NSStatusItem *)item {
    if (![path length] || !item) return;
    NSImage *image = [[[NSImage alloc] initWithContentsOfFile:path] autorelease];
    if (!image) return;
    [image setSize:NSMakeSize(18, 18)];
    // A name ending in Template is macOS's convention for menu-bar artwork that
    // should invert with the menu bar.
    if ([[path lastPathComponent] rangeOfString:@"Template"].location != NSNotFound)
        [image setTemplate:YES];
    [item setImage:image];
}

- (void)trayClicked:(id)sender {
    for (NSNumber *trayId in _trays) {
        if (_trays[trayId] != sender) continue;
        [_channel emit:@"tray.click" payload:@{@"trayId": trayId}];
        return;
    }
}

#pragma mark - Downloads

- (void)beginDownloadWithRequest:(NSURLRequest *)request {
    if (!request) return;
    NSURLDownload *download = [[NSURLDownload alloc] initWithRequest:request delegate:self];
    [self registerDownload:download url:[[request URL] absoluteString]];
    [download release];   // the dictionary holds it for the duration
}

- (NSNumber *)registerDownload:(NSURLDownload *)download url:(NSString *)url {
    [download setDeletesFileUponFailure:NO];
    NSNumber *key = @(_nextDownloadId++);
    _downloads[key] = download;
    _downloadInfo[key] = [NSMutableDictionary dictionaryWithDictionary:@{
        @"downloadId": key, @"url": url ?: @"", @"receivedBytes": @0,
        @"totalBytes": @0, @"state": @"progressing", @"filename": @""}];
    objc_setAssociatedObject(download, @selector(registerDownload:url:), key, OBJC_ASSOCIATION_RETAIN);
    return key;
}

- (NSNumber *)keyForDownload:(NSURLDownload *)download {
    return objc_getAssociatedObject(download, @selector(registerDownload:url:));
}

- (void)updateDownload:(NSNumber *)key with:(NSDictionary *)changes {
    NSMutableDictionary *info = _downloadInfo[key];
    if (!info) return;
    [info addEntriesFromDictionary:changes];
    [_channel emit:@"download.updated" payload:info];
}

- (void)downloadDidBegin:(NSURLDownload *)download {
    NSNumber *key = [self keyForDownload:download];
    if (!key) key = [self registerDownload:download url:@""];
    [_channel emit:@"download.started" payload:_downloadInfo[key]];
}

- (void)download:(NSURLDownload *)download didReceiveResponse:(NSURLResponse *)response {
    NSNumber *key = [self keyForDownload:download];
    if (!key) return;
    NSMutableDictionary *info = _downloadInfo[key];
    NSHTTPURLResponse *http = [response isKindOfClass:[NSHTTPURLResponse class]] ?
        (NSHTTPURLResponse *)response : nil;
    NSDictionary *headers = [http allHeaderFields] ?: @{};

    // A transfer can only be picked up again if the server will serve a range
    // of it and can say the file has not changed underneath.
    BOOL ranges = [[headers[@"Accept-Ranges"] lowercaseString] isEqualToString:@"bytes"];
    BOOL validator = headers[@"ETag"] != nil || headers[@"Last-Modified"] != nil;

    // A response to a range request describes the remainder, not the file, so
    // it must not overwrite what is known about the download as a whole.
    if ([info[@"appendTo"] length]) {
        info[@"resumable"] = @(ranges && validator);
        return;
    }

    long long expected = [response expectedContentLength];
    info[@"resumable"] = @(ranges && validator);
    [self updateDownload:key with:@{
        @"totalBytes": @(expected > 0 ? expected : 0),
        @"mimeType": [response MIMEType] ?: @"",
        @"receivedBytes": @0}];
}

- (void)download:(NSURLDownload *)download didReceiveDataOfLength:(NSUInteger)length {
    NSNumber *key = [self keyForDownload:download];
    if (!key) return;
    NSMutableDictionary *info = _downloadInfo[key];
    long long received = [info[@"receivedBytes"] longLongValue] + (long long)length;
    [self updateDownload:key with:@{@"receivedBytes": @(received)}];
}

// Downloads land in ~/Downloads under a non-colliding name, matching what a
// browser does; an app that set a save path gets that instead.
- (void)download:(NSURLDownload *)download
        decideDestinationWithSuggestedFilename:(NSString *)filename {
    // A continuation writes the remainder beside the file it belongs to, and
    // the app is not asked about it again.
    NSNumber *continuationKey = [self keyForDownload:download];
    NSMutableDictionary *continuation = continuationKey ? _downloadInfo[continuationKey] : nil;
    if ([continuation[@"partPath"] length]) {
        [download setDestination:continuation[@"partPath"] allowOverwrite:YES];
        return;
    }

    NSNumber *key = [self keyForDownload:download];
    NSString *chosen = nil;

    // Electron guarantees will-download runs before the destination is fixed,
    // so the app gets a synchronous say in where this lands (or whether it
    // happens at all).
    if (key) {
        NSMutableDictionary *info = _downloadInfo[key];
        info[@"filename"] = filename ?: @"";
        id decision = [_channel callSync:@"download.willDownload" payload:info timeout:10.0];
        if ([decision isKindOfClass:[NSDictionary class]]) {
            if ([decision[@"cancelled"] boolValue]) {
                [download cancel];
                [self updateDownload:key with:@{@"state": @"cancelled"}];
                [_downloads removeObjectForKey:key];
                return;
            }
            if ([decision[@"savePath"] isKindOfClass:[NSString class]])
                chosen = decision[@"savePath"];
        }
    }

    if (![chosen length]) {
        NSString *directory = [NSHomeDirectory() stringByAppendingPathComponent:@"Downloads"];
        NSString *base = [filename length] ? filename : @"download";
        chosen = [directory stringByAppendingPathComponent:base];
        NSFileManager *manager = [NSFileManager defaultManager];
        NSUInteger counter = 1;
        while ([manager fileExistsAtPath:chosen]) {
            chosen = [directory stringByAppendingPathComponent:
                [NSString stringWithFormat:@"%@-%lu.%@", [base stringByDeletingPathExtension],
                 (unsigned long)counter++, [base pathExtension]]];
        }
    }
    if (key) [self updateDownload:key with:@{
        @"filename": [chosen lastPathComponent], @"savePath": chosen}];
    [download setDestination:chosen allowOverwrite:NO];
}

- (void)downloadDidFinish:(NSURLDownload *)download {
    NSNumber *key = [self keyForDownload:download];
    if (!key) return;
    NSMutableDictionary *info = _downloadInfo[key];

    // A range request wrote the remainder beside the file; joining them makes
    // the whole download.
    NSString *appendTo = info[@"appendTo"];
    NSString *partPath = info[@"partPath"];
    if ([appendTo length] && [partPath length]) {
        NSFileHandle *whole = [NSFileHandle fileHandleForWritingAtPath:appendTo];
        NSData *rest = [NSData dataWithContentsOfFile:partPath];
        if (whole && rest) {
            [whole seekToEndOfFile];
            [whole writeData:rest];
            [whole closeFile];
        }
        [[NSFileManager defaultManager] removeItemAtPath:partPath error:NULL];
        [info removeObjectForKey:@"appendTo"];
        [info removeObjectForKey:@"partPath"];
        NSDictionary *attributes = [[NSFileManager defaultManager]
            attributesOfItemAtPath:appendTo error:NULL];
        if (attributes[NSFileSize]) info[@"receivedBytes"] = attributes[NSFileSize];
    }

    [self updateDownload:key with:@{@"state": @"completed"}];
    [_channel emit:@"download.done" payload:_downloadInfo[key]];
    [_downloads removeObjectForKey:key];
}

- (void)download:(NSURLDownload *)download didFailWithError:(NSError *)error {
    NSNumber *key = [self keyForDownload:download];
    if (!key) return;
    [self updateDownload:key with:@{
        @"state": @"interrupted", @"error": [error localizedDescription] ?: @""}];
    [_channel emit:@"download.done" payload:_downloadInfo[key]];
    [_downloads removeObjectForKey:key];
}

- (NSDictionary *)describeCookie:(NSHTTPCookie *)cookie {
    NSMutableDictionary *entry = [NSMutableDictionary dictionaryWithDictionary:@{
        @"name": [cookie name] ?: @"", @"value": [cookie value] ?: @"",
        @"domain": [cookie domain] ?: @"", @"path": [cookie path] ?: @"/",
        @"secure": @([cookie isSecure]), @"httpOnly": @([cookie isHTTPOnly]),
        @"session": @([cookie isSessionOnly])}];
    if ([cookie expiresDate])
        entry[@"expirationDate"] = @([[cookie expiresDate] timeIntervalSince1970]);
    return entry;
}

// Apps wait on cookie changes to detect sign-in, so the shared storage's change
// notification is translated into per-cookie events. The notification says only
// that something changed, so the set is diffed to find what.
- (void)startCookieMonitor {
    _cookieSnapshot = [[NSMutableDictionary alloc] init];
    [self snapshotCookies:nil];
    [[NSNotificationCenter defaultCenter]
        addObserver:self selector:@selector(cookiesChanged:)
               name:NSHTTPCookieManagerCookiesChangedNotification
             object:[NSHTTPCookieStorage sharedHTTPCookieStorage]];
}

- (NSString *)keyForCookie:(NSHTTPCookie *)cookie {
    return [NSString stringWithFormat:@"%@\t%@\t%@",
            [cookie name] ?: @"", [cookie domain] ?: @"", [cookie path] ?: @"/"];
}

- (void)snapshotCookies:(NSMutableDictionary *)into {
    NSMutableDictionary *target = into ?: _cookieSnapshot;
    for (NSHTTPCookie *cookie in [[NSHTTPCookieStorage sharedHTTPCookieStorage] cookies])
        target[[self keyForCookie:cookie]] = [cookie value] ?: @"";
}

- (void)cookiesChanged:(NSNotification *)notification {
    NSMutableDictionary *current = [NSMutableDictionary dictionary];
    NSMutableDictionary *cookiesByKey = [NSMutableDictionary dictionary];
    for (NSHTTPCookie *cookie in [[NSHTTPCookieStorage sharedHTTPCookieStorage] cookies]) {
        NSString *key = [self keyForCookie:cookie];
        current[key] = [cookie value] ?: @"";
        cookiesByKey[key] = cookie;
    }
    for (NSString *key in current) {
        NSString *previous = _cookieSnapshot[key];
        if (previous && [previous isEqualToString:current[key]]) continue;
        [_channel emit:@"cookies.changed" payload:@{
            @"cookie": [self describeCookie:cookiesByKey[key]],
            @"cause": previous ? @"overwrite" : @"explicit",
            @"removed": @NO}];
    }
    for (NSString *key in _cookieSnapshot) {
        if (current[key]) continue;
        NSArray *parts = [key componentsSeparatedByString:@"\t"];
        [_channel emit:@"cookies.changed" payload:@{
            @"cookie": @{@"name": parts[0], @"domain": [parts count] > 1 ? parts[1] : @"",
                         @"path": [parts count] > 2 ? parts[2] : @"/", @"value": @""},
            @"cause": @"explicit", @"removed": @YES}];
    }
    [_cookieSnapshot release];
    _cookieSnapshot = [current mutableCopy];
}

- (NSString *)standardPathFor:(NSString *)name {
    NSString *home = NSHomeDirectory();
    if ([name isEqualToString:@"home"]) return home;
    if ([name isEqualToString:@"temp"]) return NSTemporaryDirectory();
    if ([name isEqualToString:@"desktop"]) return [home stringByAppendingPathComponent:@"Desktop"];
    if ([name isEqualToString:@"documents"]) return [home stringByAppendingPathComponent:@"Documents"];
    if ([name isEqualToString:@"downloads"]) return [home stringByAppendingPathComponent:@"Downloads"];
    if ([name isEqualToString:@"music"]) return [home stringByAppendingPathComponent:@"Music"];
    if ([name isEqualToString:@"pictures"]) return [home stringByAppendingPathComponent:@"Pictures"];
    if ([name isEqualToString:@"videos"]) return [home stringByAppendingPathComponent:@"Movies"];
    if ([name isEqualToString:@"exe"]) return [[NSBundle mainBundle] executablePath];
    if ([name isEqualToString:@"module"]) return [[NSBundle mainBundle] bundlePath];
    return [home stringByAppendingPathComponent:@"Library/Application Support"];
}

- (NSString *)preloadSourceFor:(NSDictionary *)options {
    NSMutableString *source = [NSMutableString string];
    if ([_rendererRuntimeSource length]) [source appendString:_rendererRuntimeSource];
    NSDictionary *webPreferences = options[@"webPreferences"];
    NSString *preloadPath = [webPreferences isKindOfClass:[NSDictionary class]] ? webPreferences[@"preload"] : nil;
    if ([preloadPath length]) {
        NSString *preload = [NSString stringWithContentsOfFile:preloadPath
                                                      encoding:NSUTF8StringEncoding error:NULL];
        if (preload) {
            [source appendString:@"\n;(function(){ try {\n"];
            [source appendString:@"var module = {exports:{}}; var exports = module.exports;\n"];
            // Defined inline rather than read from window, so the preload has a
            // usable process object even if the runtime bailed out in this frame.
            [source appendString:@"var process = window.process || {env:{},platform:'darwin',arch:'x64',type:'renderer',versions:{},argv:[],nextTick:function(f){setTimeout(f,0);},on:function(){},once:function(){},cwd:function(){return '/';}};\n"];
            // Fill in anything the object is missing rather than replacing it.
            [source appendString:@"if (!process.env) { process.env = {}; }\n"];
            [source appendString:@"if (!process.argv) { process.argv = []; }\n"];
            [source appendString:@"if (!process.versions) { process.versions = {electron:'28.0.0-webkit', chrome:'120.0.0.0', node:'24.6.0'}; }\n"];
            [source appendString:@"if (!process.platform) { process.platform = 'darwin'; }\n"];
            [source appendString:@"if (!process.nextTick) { process.nextTick = function(f){ setTimeout(f,0); }; }\n"];
            [source appendString:@"if (!process.on) { process.on = function(){}; }\n"];
            [source appendString:@"var require = (window.__electronRuntime && window.__electronRuntime.require) || function(){ return {}; };\n"];
            [source appendString:preload];
            [source appendString:@"\n} catch (e) { window.__electronHostBridge.preloadFailed(String(e)); } })();\n"];
        } else {
            [_channel emit:@"window.preloadError" payload:@{
                @"preloadPath": preloadPath,
                @"error": @"the preload script could not be read"}];
        }
    }
    return source;
}

- (NSMenu *)buildMenuFromTemplate:(NSArray *)items {
    NSMenu *menu = [[[NSMenu alloc] init] autorelease];
    [menu setAutoenablesItems:NO];
    if (![items isKindOfClass:[NSArray class]]) return menu;
    for (NSDictionary *item in items) {
        if (![item isKindOfClass:[NSDictionary class]]) continue;
        if ([item[@"type"] isEqualToString:@"separator"]) {
            [menu addItem:[NSMenuItem separatorItem]];
            continue;
        }
        NSString *label = [self stripMnemonics:item[@"label"]];
        NSMenuItem *menuItem = [[[NSMenuItem alloc] initWithTitle:label
                                                           action:NULL keyEquivalent:@""] autorelease];
        [self applyAccelerator:item[@"accelerator"] toItem:menuItem];

        NSArray *submenu = item[@"submenu"];
        if ([submenu isKindOfClass:[NSArray class]]) {
            NSMenu *child = [self buildMenuFromTemplate:submenu];
            [child setTitle:label];
            [menuItem setSubmenu:child];
            // The Services menu is filled in by the system rather than by the
            // app, so it is handed over rather than built from the template.
            if ([[item[@"role"] lowercaseString] isEqualToString:@"services"])
                [NSApp setServicesMenu:child];
        } else if ([item[@"role"] isKindOfClass:[NSString class]]) {
            // An item showing the wording the role brought with it can be
            // renamed as its state changes; one the app titled itself cannot.
            if ([item[@"roleLabel"] boolValue]) [menuItem setTag:EHRoleLabelledItemTag];
            [self applyRole:item[@"role"] toItem:menuItem];
        } else if (item[@"wireId"]) {
            // Routed back to the app's own click handler.
            [menuItem setTarget:self];
            [menuItem setAction:@selector(menuItemSelected:)];
            [menuItem setRepresentedObject:item[@"wireId"]];
        }

        [menuItem setEnabled:item[@"enabled"] ? [item[@"enabled"] boolValue] : YES];
        if ([item[@"type"] isEqualToString:@"checkbox"] || [item[@"type"] isEqualToString:@"radio"])
            [menuItem setState:[item[@"checked"] boolValue] ? NSOnState : NSOffState];
        [menu addItem:menuItem];
    }
    return menu;
}

// Roles are dispatched through the responder chain, so the standard editing and
// window commands work without involving the main process.
// "&File" is a Windows mnemonic marker; macOS shows the label without it, and
// "&&" is a literal ampersand.
- (NSString *)stripMnemonics:(id)label {
    if (![label isKindOfClass:[NSString class]]) return @"";
    NSMutableString *out = [NSMutableString stringWithCapacity:[label length]];
    NSUInteger length = [label length];
    for (NSUInteger i = 0; i < length; i++) {
        unichar c = [label characterAtIndex:i];
        if (c != '&') { [out appendFormat:@"%C", c]; continue; }
        if (i + 1 < length && [label characterAtIndex:i + 1] == '&') { [out appendString:@"&"]; i++; }
    }
    return out;
}

- (void)applyRole:(NSString *)role toItem:(NSMenuItem *)item {
    if (![role isKindOfClass:[NSString class]]) return;
    NSDictionary *roles = @{
        @"quit": @[@"terminate:", @"q"],
        @"close": @[@"performClose:", @"w"],
        @"minimize": @[@"performMiniaturize:", @"m"],
        @"zoom": @[@"zoom:", @""],
        @"front": @[@"arrangeInFront:", @""],
        @"hide": @[@"hide:", @"h"],
        @"hideothers": @[@"hideOtherApplications:", @"h"],
        @"unhide": @[@"unhideAllApplications:", @""],
        @"copy": @[@"copy:", @"c"],
        @"cut": @[@"cut:", @"x"],
        @"paste": @[@"paste:", @"v"],
        @"pasteandmatchstyle": @[@"pasteAsPlainText:", @"V"],
        @"delete": @[@"delete:", @""],
        @"undo": @[@"undo:", @"z"],
        @"redo": @[@"redo:", @"Z"],
        @"selectall": @[@"selectAll:", @"a"],
        // Page zoom is the engine's own, dispatched down the responder chain to
        // whichever web view is first responder.
        @"zoomin": @[@"zoomPageIn:", @"+"],
        @"zoomout": @[@"zoomPageOut:", @"-"],
        @"resetzoom": @[@"resetPageZoom:", @"0"],
        @"startspeaking": @[@"startSpeaking:", @""],
        @"stopspeaking": @[@"stopSpeaking:", @""],
        @"about": @[@"orderFrontStandardAboutPanel:", @""],
        @"toggledevtools": @[@"", @""]};
    NSString *lowered = [role lowercaseString];
    // Full screen is aimed at the key window rather than sent down the responder
    // chain, so the item is retitled against that window's state. Ctrl+Cmd+F is
    // the key equivalent every Mac app uses for it.
    if ([lowered isEqualToString:@"togglefullscreen"]) {
        [item setTarget:self];
        [item setAction:@selector(toggleFullScreenOfKeyWindow:)];
        if ([[item keyEquivalent] length] == 0) {
            [item setKeyEquivalent:@"f"];
            [item setKeyEquivalentModifierMask:NSCommandKeyMask | NSControlKeyMask];
        }
        return;
    }
    // Reload has no responder-chain equivalent, so it is dispatched here.
    if ([lowered isEqualToString:@"reload"] || [lowered isEqualToString:@"forcereload"]) {
        [item setTarget:self];
        [item setAction:[lowered isEqualToString:@"reload"]
            ? @selector(reloadKeyWindow:) : @selector(reloadKeyWindowIgnoringCache:)];
        if ([[item keyEquivalent] length] == 0) {
            [item setKeyEquivalent:@"r"];
            [item setKeyEquivalentModifierMask:[lowered isEqualToString:@"reload"]
                ? NSCommandKeyMask : (NSCommandKeyMask | NSShiftKeyMask)];
        }
        return;
    }
    NSArray *spec = roles[[role lowercaseString]];
    if (!spec) return;
    NSString *selectorName = spec[0];
    if ([selectorName length] > 0) [item setAction:NSSelectorFromString(selectorName)];
    if ([[item keyEquivalent] length] == 0 && [spec[1] length] > 0) {
        [item setKeyEquivalent:spec[1]];
        [item setKeyEquivalentModifierMask:NSCommandKeyMask];
    }
}

- (EHWindow *)keyEHWindow {
    for (EHWindow *window in [_windows allValues]) {
        if ([[window window] isKeyWindow]) return window;
    }
    return [[_windows allValues] firstObject];
}

- (void)toggleFullScreenOfKeyWindow:(id)sender {
    [[self keyNativeWindow] toggleFullScreen:sender];
}

- (NSWindow *)keyNativeWindow {
    NSWindow *native = [NSApp keyWindow] ?: [NSApp mainWindow];
    return native ?: [[self keyEHWindow] window];
}

// A full screen item wearing the wording its role supplied is named for the
// direction it would move the window: "Enter Full Screen" while the window is a
// window, "Exit Full Screen" while it fills the screen. Menus here do not
// autoenable, so nothing validates the item on the way to the screen and the
// title is written when the state it names changes instead.
- (void)fullScreenStateChanged:(NSNotification *)notification {
    BOOL fullScreen = ([[self keyNativeWindow] styleMask] & NSFullScreenWindowMask) != 0;
    [self retitleFullScreenItemsIn:[NSApp mainMenu] toFullScreen:fullScreen];
}

- (void)retitleFullScreenItemsIn:(NSMenu *)menu toFullScreen:(BOOL)fullScreen {
    for (NSMenuItem *item in [menu itemArray]) {
        if ([item submenu]) [self retitleFullScreenItemsIn:[item submenu] toFullScreen:fullScreen];
        if ([item action] != @selector(toggleFullScreenOfKeyWindow:)) continue;
        if ([item tag] != EHRoleLabelledItemTag) continue;
        [item setTitle:fullScreen ? @"Exit Full Screen" : @"Enter Full Screen"];
    }
}

- (void)reloadKeyWindow:(id)sender {
    [[[self keyEHWindow] webView] reload:sender];
}

- (void)reloadKeyWindowIgnoringCache:(id)sender {
    WebView *webView = [[self keyEHWindow] webView];
    if ([webView respondsToSelector:@selector(reloadFromOrigin:)])
        [webView performSelector:@selector(reloadFromOrigin:) withObject:sender];
    else
        [webView reload:sender];
}

- (void)menuItemSelected:(NSMenuItem *)sender {
    id wireId = [sender representedObject];
    if (wireId) [_channel emit:@"menu.click" payload:@{@"wireId": wireId}];
}

// Translates an Electron accelerator ("CmdOrCtrl+Shift+K") into a key
// equivalent plus modifier mask.
- (void)applyAccelerator:(NSString *)accelerator toItem:(NSMenuItem *)item {
    if (![accelerator isKindOfClass:[NSString class]] || [accelerator length] == 0) return;
    NSArray *parts = [accelerator componentsSeparatedByString:@"+"];
    NSUInteger modifiers = 0;
    NSString *key = nil;
    for (NSString *rawPart in parts) {
        NSString *part = [rawPart lowercaseString];
        if ([part isEqualToString:@"cmd"] || [part isEqualToString:@"command"] ||
            [part isEqualToString:@"cmdorctrl"] || [part isEqualToString:@"commandorcontrol"])
            modifiers |= NSCommandKeyMask;
        else if ([part isEqualToString:@"ctrl"] || [part isEqualToString:@"control"])
            modifiers |= NSControlKeyMask;
        else if ([part isEqualToString:@"alt"] || [part isEqualToString:@"option"])
            modifiers |= NSAlternateKeyMask;
        else if ([part isEqualToString:@"shift"]) modifiers |= NSShiftKeyMask;
        else if ([part isEqualToString:@"super"] || [part isEqualToString:@"meta"])
            modifiers |= NSCommandKeyMask;
        else key = rawPart;
    }
    if (!key) return;

    NSDictionary *named = @{
        @"plus": @"+", @"space": @" ", @"tab": @"\t", @"backspace": @"\b",
        @"delete": @"\177", @"escape": @"\033", @"esc": @"\033",
        @"return": @"\r", @"enter": @"\r",
        @"up": @"\uf700", @"down": @"\uf701", @"left": @"\uf702", @"right": @"\uf703",
        @"home": @"\uf729", @"end": @"\uf72b", @"pageup": @"\uf72c", @"pagedown": @"\uf72d"};
    NSString *lowered = [key lowercaseString];
    NSString *equivalent = named[lowered];
    if (!equivalent && [lowered hasPrefix:@"f"] && [lowered length] <= 3) {
        int number = [[lowered substringFromIndex:1] intValue];
        if (number >= 1 && number <= 12)
            equivalent = [NSString stringWithFormat:@"%C", (unichar)(0xF704 + number - 1)];
    }
    if (!equivalent) equivalent = lowered;
    [item setKeyEquivalent:equivalent];
    [item setKeyEquivalentModifierMask:modifiers];
}

@end
