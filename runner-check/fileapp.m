// One synthetic file load per process. WebKit selectors for the 10.9 SDK.
#import <Cocoa/Cocoa.h>
#import <dlfcn.h>
#import <unistd.h>

@interface NSObject (FileProbeWK)
+ (id)nonPersistentDataStore;
- (void)setWebsiteDataStore:(id)store;
- (id)userContentController;
- (void)addScriptMessageHandler:(id)handler name:(NSString *)name;
- (id)initWithFrame:(NSRect)frame configuration:(id)config;
- (id)loadFileURL:(NSURL *)url allowingReadAccessToURL:(NSURL *)grant;
- (pid_t)_webProcessIdentifier;
- (id)webView;
- (id)frameInfo;
- (BOOL)isMainFrame;
- (NSURLRequest *)request;
- (id)body;
@end

static void checkStep(BOOL ok, NSString *step) {
    if (!ok) { NSLog(@"failed: %@", step); exit(2); }
}

static Class wk(NSString *name) {
    Class c = NSClassFromString(name);
    checkStep(c != Nil, name);
    return c;
}

static NSData *json(NSDictionary *record) {
    NSData *data = [NSJSONSerialization dataWithJSONObject:record options:0 error:NULL];
    checkStep(data != nil, @"JSON");
    return data;
}

@interface FileProbe : NSObject {
    id view, controller;
    NSURL *url;
    NSMutableDictionary *result;
}
- (void)start;
@end

@implementation FileProbe
- (void)tick {
    if ([[NSFileManager defaultManager] fileExistsAtPath:@"sampled"]) {
        result[@"endRenderer"] = @([view _webProcessIdentifier]);
        NSData *data = json(result);
        checkStep(fwrite(data.bytes, 1, data.length, stdout) == data.length &&
                  fflush(stdout) == 0, @"stdout");
        exit(0);
    }
    [self performSelector:@selector(tick) withObject:nil afterDelay:0.1];
}

- (void)userContentController:(id)sender didReceiveScriptMessage:(id)message {
    id frame = [message frameInfo];
    NSURL *actual = [[frame request] URL];
    id body = [message body];
    checkStep(!result && sender == controller && [message webView] == view &&
              [[message name] isEqual:@"fixture"] && [frame isMainFrame] &&
              [[actual absoluteString] isEqual:[url absoluteString]], @"fixture message");
    checkStep([body isKindOfClass:[NSDictionary class]] &&
              [NSJSONSerialization isValidJSONObject:body], @"fixture body");
    pid_t renderer = [view _webProcessIdentifier];
    checkStep(renderer > 0 && renderer != getpid(), @"renderer");
    checkStep(![[NSFileManager defaultManager] fileExistsAtPath:@"sampled"], @"early sample");
    NSDictionary *ready = @{@"pid": @(getpid()), @"renderer": @(renderer)};
    result = [ready mutableCopy];
    result[@"body"] = body;
    result[@"url"] = [actual path];
    checkStep([json(ready) writeToFile:@"ready" atomically:YES], @"ready");
    [self tick];
}

- (void)start {
    checkStep(![[NSFileManager defaultManager] fileExistsAtPath:@"ready"], @"stale ready");
    NSURL *resource = [[NSBundle mainBundle] URLForResource:@"inputs" withExtension:@"json"];
    NSData *data = resource ? [NSData dataWithContentsOfURL:resource] : nil;
    checkStep(data != nil, @"inputs.json");
    NSDictionary *inputs = [NSJSONSerialization JSONObjectWithData:data options:0 error:NULL];
    checkStep([inputs isKindOfClass:[NSDictionary class]], @"inputs");
    NSString *path = inputs[@"path"], *grant = inputs[@"grant"];
    checkStep([path isKindOfClass:[NSString class]] && [path hasPrefix:@"/"] &&
              [[path lastPathComponent] isEqual:@"index.html"] &&
              [grant isKindOfClass:[NSString class]] &&
              ([grant isEqual:path] || [grant isEqual:[path stringByDeletingLastPathComponent]]),
              @"file grant");
    url = [[NSURL fileURLWithPath:path isDirectory:NO] retain];
    NSURL *access = [NSURL fileURLWithPath:grant isDirectory:![grant isEqual:path]];
    id config = [wk(@"WKWebViewConfiguration") new];
    [config setWebsiteDataStore:[wk(@"WKWebsiteDataStore") nonPersistentDataStore]];
    controller = [config userContentController];
    [controller addScriptMessageHandler:self name:@"fixture"];
    NSRect rect = NSMakeRect(0, 0, 500, 300);
    NSWindow *window = [[NSWindow alloc] initWithContentRect:rect styleMask:NSTitledWindowMask
        backing:NSBackingStoreBuffered defer:NO];
    view = [[wk(@"WKWebView") alloc] initWithFrame:rect configuration:config];
    checkStep([view respondsToSelector:@selector(_webProcessIdentifier)] &&
              [view respondsToSelector:@selector(loadFileURL:allowingReadAccessToURL:)], @"WebKit");
    [window setContentView:view];
    [window makeKeyAndOrderFront:nil];
    checkStep([view loadFileURL:url allowingReadAccessToURL:access] != nil, @"load file");
}
@end

int main(void) {
    @autoreleasepool {
        checkStep(dlopen("/System/Library/Frameworks/WebKit.framework/WebKit", RTLD_NOW) != NULL, @"WebKit");
        [NSApplication sharedApplication];
        [NSApp setActivationPolicy:NSApplicationActivationPolicyRegular];
        [[FileProbe new] start];
        [NSApp run];
    }
    return 3;
}
