// Synthetic guest experiment. Declare just the selectors used with the 10.9 SDK.
#import <Cocoa/Cocoa.h>
#import <dlfcn.h>
#import <unistd.h>

@interface NSObject (ProbeWK)
+ (id)worldWithName:(NSString *)name;
+ (id)pageWorld;
+ (id)nonPersistentDataStore;
- (void)setWebsiteDataStore:(id)store;
- (id)userContentController;
- (void)addScriptMessageHandlerWithReply:(id)handler contentWorld:(id)world name:(NSString *)name;
- (id)initWithSource:(NSString *)src injectionTime:(NSInteger)t forMainFrameOnly:(BOOL)main inContentWorld:(id)world;
- (void)addUserScript:(id)script;
- (id)initWithFrame:(NSRect)rect configuration:(id)config;
- (id)loadRequest:(NSURLRequest *)request;
- (pid_t)_webProcessIdentifier;
- (id)body;
- (id)frameInfo;
- (BOOL)isMainFrame;
- (NSURLRequest *)request;
- (id)webView;
- (void)evaluateJavaScript:(NSString *)source inFrame:(id)frame inContentWorld:(id)world
         completionHandler:(void (^)(id,NSError *))callback;
@end

static void checkStep(BOOL ok, NSString *step) {
    if (!ok) { NSLog(@"failed: %@", step); exit(2); }
}
static Class wk(NSString *name) {
    Class c = NSClassFromString(name);
    checkStep(c != Nil, name);
    return c;
}
static void install(id controller, id world, NSString *script) {
    id item = [[wk(@"WKUserScript") alloc] initWithSource:script injectionTime:0
        forMainFrameOnly:YES inContentWorld:world];
    [controller addUserScript:item];
    [item release];
}

@interface Probe : NSObject {
    id view, controller, local, other, page;
    NSURL *url;
    NSDictionary *inputs;
    NSMutableDictionary *results;
    NSMutableArray *decisions;
    BOOL used;
    NSString *samplePath;
}
- (void)start;
@end

@implementation Probe
- (void)read:(NSString *)key world:(id)world source:(NSString *)source {
    [view evaluateJavaScript:source inFrame:nil inContentWorld:world completionHandler:^(id value,NSError *error) {
        if (error) NSLog(@"%@ read: %@",key,error);
        results[key] = value ?: [NSNull null];
    }];
}
- (void)userContentController:(id)sender didReceiveScriptMessage:(id)message
                 replyHandler:(void (^)(id,NSString *))reply {
    NSLog(@"bridge call");
    id frame = [message frameInfo];
    id body = [message body];
    if (sender != controller || [message webView] != view || ![frame isMainFrame] ||
        ![[[frame request] URL] isEqual:url] || ![[message name] isEqual:@"fixture"]) {
        [decisions addObject:@"scope"];
        NSLog(@"unexpected frame or handler");
        reply(nil,@"scope");
    } else if (![body isKindOfClass:[NSString class]] || ![body isEqual:@"check"]) {
        [decisions addObject:@"invalid"];
        reply(nil,@"invalid");
    } else if (used) {
        [decisions addObject:@"replay"];
        reply(nil,@"replay");
    } else {
        used = YES;
        [decisions addObject:@"allowed"];
        results[@"renderer"] = @([view _webProcessIdentifier]);
        [self read:@"local" world:local source:@"window.fixtureLocal"];
        [self read:@"other" world:other source:@"window.fixtureOther.label"];
        [self read:@"localSeesOther" world:local source:@"'fixtureOther' in window"];
        [self read:@"otherSeesLocal" world:other source:@"'fixtureLocal' in window"];
        [self read:@"page" world:page source:@"window.fixtureLocal"];
        reply(inputs[@"control"],nil);
    }
}
- (void)tick {
    if (results[@"localSeesOther"] && results[@"otherSeesLocal"] &&
        results[@"local"] && results[@"other"] && results[@"page"] &&
        [[NSFileManager defaultManager] fileExistsAtPath:samplePath]) {
        results[@"endRenderer"] = @([view _webProcessIdentifier]);
        results[@"decisions"] = decisions;
        results[@"pid"] = @(getpid());
        NSData *data = [NSJSONSerialization dataWithJSONObject:results options:0 error:NULL];
        checkStep(data != nil,@"record");
        fwrite(data.bytes,1,data.length,stdout);
        exit(0);
    }
    [self performSelector:@selector(tick) withObject:nil afterDelay:0.1];
}
- (void)start {
    samplePath = [[[[NSBundle mainBundle] bundlePath] stringByDeletingLastPathComponent]
        stringByAppendingPathComponent:@"sampled"];
    [samplePath retain];
    NSString *path = [[NSBundle mainBundle] pathForResource:@"inputs" ofType:@"json"];
    inputs = [[NSJSONSerialization JSONObjectWithData:[NSData dataWithContentsOfFile:path]
        options:0 error:NULL] retain];
    url = [[NSURL URLWithString:inputs[@"url"]] retain];
    results = [NSMutableDictionary new];
    decisions = [NSMutableArray new];
    Class worlds = wk(@"WKContentWorld");
    local = [[worlds worldWithName:@"preload"] retain];
    other = [[worlds worldWithName:@"1001"] retain];
    page = [[worlds pageWorld] retain];
    id config = [wk(@"WKWebViewConfiguration") new];
    [config setWebsiteDataStore:[wk(@"WKWebsiteDataStore") nonPersistentDataStore]];
    controller = [config userContentController];
    [controller addScriptMessageHandlerWithReply:self contentWorld:page name:@"fixture"];
    // Only the controller's generated hex labels enter the two private scripts.
    install(controller,local,[NSString stringWithFormat:@"window.fixtureLocal='%@';",inputs[@"local"]]);
    install(controller,other,[NSString stringWithFormat:@"window.fixtureOther={label:'%@'};",inputs[@"other"]]);
    install(controller,page,
        @"Object.defineProperty(window,'fixturePublic',{value:Object.freeze({check:async function(){"
         "const channel=window.webkit.messageHandlers.fixture;"
         "try{await channel.postMessage({check:true});return null;}catch(e){}"
         "const token=await channel.postMessage('check');"
         "try{await channel.postMessage('check');return null;}catch(e){}"
         "return token;}})});");
    NSRect rect = NSMakeRect(0,0,500,300);
    NSWindow *window = [[NSWindow alloc] initWithContentRect:rect styleMask:NSTitledWindowMask
        backing:NSBackingStoreBuffered defer:NO];
    view = [[wk(@"WKWebView") alloc] initWithFrame:rect configuration:config];
    checkStep([view respondsToSelector:@selector(_webProcessIdentifier)],@"renderer pid");
    [window setContentView:view];
    [window makeKeyAndOrderFront:nil];
    NSLog(@"loading control");
    [view loadRequest:[NSURLRequest requestWithURL:url]];
    [self tick];
}
@end

int main(void) {
    @autoreleasepool {
        checkStep(dlopen("/System/Library/Frameworks/WebKit.framework/WebKit",RTLD_NOW)!=NULL,@"WebKit");
        [NSApplication sharedApplication];
        [NSApp setActivationPolicy:NSApplicationActivationPolicyRegular];
        [[Probe new] start];
        [NSApp run];
    }
    return 3;
}
