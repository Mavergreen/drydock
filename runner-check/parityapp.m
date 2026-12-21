// One parity mode per process. WebKit selectors declared for the 10.9 SDK.
#import <Cocoa/Cocoa.h>
#import <dlfcn.h>
#import <objc/runtime.h>
#import <signal.h>
#import <errno.h>
#import <libproc.h>
#import <unistd.h>

@interface NSObject (ParityWK)
+ (id)pageWorld;
+ (id)nonPersistentDataStore;
- (void)setWebsiteDataStore:(id)store;
- (id)websiteDataStore;
- (id)userContentController;
- (id)preferences;
- (void)setJavaScriptCanOpenWindowsAutomatically:(BOOL)value;
- (void)addScriptMessageHandlerWithReply:(id)handler contentWorld:(id)world name:(NSString *)name;
- (id)initWithFrame:(NSRect)rect configuration:(id)config;
- (void)setNavigationDelegate:(id)delegate;
- (void)setUIDelegate:(id)delegate;
- (id)loadRequest:(NSURLRequest *)request;
- (pid_t)_webProcessIdentifier;
- (id)body;
- (id)frameInfo;
- (BOOL)isMainFrame;
- (NSURLRequest *)request;
- (id)webView;
- (id)securityOrigin;
- (void)stopLoading;
- (id)loadHTMLString:(NSString *)html baseURL:(NSURL *)base;
- (id)configuration;
- (void)removeScriptMessageHandlerForName:(NSString *)name;
- (void)removeScriptMessageHandlerForName:(NSString *)name contentWorld:(id)world;
- (void)_close;
- (void)evaluateJavaScript:(NSString *)source inFrame:(id)frame inContentWorld:(id)world
         completionHandler:(void (^)(id, NSError *))callback;
@end

static void checkStep(BOOL ok, NSString *step) {
    if (!ok) { NSLog(@"failed: %@", step); exit(2); }
}
static Class wk(NSString *name) {
    Class c = NSClassFromString(name);
    checkStep(c != Nil, name);
    return c;
}
static id orNull(id v) { return v ? v : [NSNull null]; }

static NSMutableSet *fired;
@interface DeallocSentinel : NSObject {
    NSString *name;
}
@end
@implementation DeallocSentinel
- (id)initNamed:(NSString *)n { if ((self = [super init])) name = [n copy]; return self; }
- (void)dealloc { [fired addObject:name]; [name release]; [super dealloc]; }
@end
static char sentinelKey;
static void watchDealloc(id object, NSString *name) {
    DeallocSentinel *sentinel = [[DeallocSentinel alloc] initNamed:name];
    objc_setAssociatedObject(object, &sentinelKey, sentinel, OBJC_ASSOCIATION_RETAIN);
    [sentinel release];
}
static id kernelPath(pid_t pid) {
    char buf[PROC_PIDPATHINFO_MAXSIZE];
    if (pid <= 0 || proc_pidpath(pid, buf, sizeof buf) <= 0) return [NSNull null];
    return [NSString stringWithUTF8String:buf];
}

@interface Parity : NSObject {
@public
    NSDictionary *inputs;
    NSString *mode, *A, *T;
    NSMutableDictionary *out, *views, *names, *pending, *frames, *requesters, *senders;
    NSMutableArray *msgs, *refused, *trace;
    id page;
    BOOL navArmed, navCancelled, closeOnDestroy, popupControl;
}
@end

@implementation Parity

- (void)finish:(int)code {
    out[@"trace"] = trace;
    out[@"msgs"] = msgs;
    out[@"refused"] = refused;
    NSMutableDictionary *pids = [NSMutableDictionary dictionary], *paths = [NSMutableDictionary dictionary];
    for (NSString *name in views) {
        id v = views[name];
        if (v == [NSNull null]) continue;
        pid_t pid = [v _webProcessIdentifier];
        pids[name] = @(pid);
        paths[name] = kernelPath(pid);
    }
    out[@"rendererPids"] = pids;
    out[@"rendererPaths"] = paths;
    out[@"hostPid"] = @(getpid());
    NSData *data = [NSJSONSerialization dataWithJSONObject:out options:0 error:NULL];
    checkStep(data != nil, @"record");
    fwrite(data.bytes, 1, data.length, stdout);
    fflush(stdout);
    exit(code);
}

- (void)after:(double)seconds do:(dispatch_block_t)block {
    dispatch_after(dispatch_time(DISPATCH_TIME_NOW, (int64_t)(seconds * NSEC_PER_SEC)),
                   dispatch_get_main_queue(), block);
}

// Run next once cond holds or the timeout elapses; elapsed is recorded in the trace.
- (void)until:(BOOL (^)(void))cond within:(double)limit then:(dispatch_block_t)next {
    if (cond()) { next(); return; }
    if (limit <= 0) { [trace addObject:@"until-timeout"]; next(); return; }
    [self after:0.05 do:^{ [self until:cond within:limit - 0.05 then:next]; }];
}

- (NSArray *)messages:(NSString *)op {
    NSMutableArray *r = [NSMutableArray array];
    for (NSDictionary *m in msgs)
        if ([m[@"body"][@"op"] isEqual:op]) [r addObject:m];
    return r;
}
- (NSDictionary *)message:(NSString *)op where:(NSString *)key is:(id)value {
    for (NSDictionary *m in [self messages:op])
        if ([m[@"body"][key] isEqual:value]) return m;
    return nil;
}

- (id)configWithStore:(id)store {
    id config = [wk(@"WKWebViewConfiguration") new];
    [config setWebsiteDataStore:store ? store : [wk(@"WKWebsiteDataStore") nonPersistentDataStore]];
    [[config userContentController] addScriptMessageHandlerWithReply:self contentWorld:page name:@"bridge"];
    [[config preferences] setJavaScriptCanOpenWindowsAutomatically:YES];
    return config;
}

- (id)adopt:(id)view named:(NSString *)name {
    NSRect rect = NSMakeRect(0, 0, 400, 300);
    NSWindow *window = [[NSWindow alloc] initWithContentRect:rect styleMask:NSTitledWindowMask
        backing:NSBackingStoreBuffered defer:NO];
    [window setReleasedWhenClosed:NO];
    [window setContentView:view];
    [window makeKeyAndOrderFront:nil];
    views[name] = view;
    names[[NSValue valueWithNonretainedObject:view]] = name;
    return view;
}

- (id)view:(NSString *)name store:(id)store path:(NSString *)path {
    id view = [[wk(@"WKWebView") alloc] initWithFrame:NSMakeRect(0, 0, 400, 300)
                                         configuration:[self configWithStore:store]];
    checkStep([view respondsToSelector:@selector(_webProcessIdentifier)], @"WKWebView");
    [self adopt:view named:name];
    [view loadRequest:[NSURLRequest requestWithURL:[NSURL URLWithString:[A stringByAppendingString:path]]]];
    return view;
}

- (void)destroy:(NSString *)name {
    id view = views[name];
    NSWindow *window = [view window];
    // Mavericks is frozen, so the private -[WKWebView _close] is a stable way to end the page.
    if (closeOnDestroy && [view respondsToSelector:@selector(_close)]) {
        [view _close];
        [trace addObject:[@"closed " stringByAppendingString:name]];
    }
    [view removeFromSuperview];
    [window close];
    [names removeObjectForKey:[NSValue valueWithNonretainedObject:view]];
    for (NSString *ident in [senders allKeysForObject:view]) [senders removeObjectForKey:ident];
    views[name] = [NSNull null];
    [view release];
    [trace addObject:[@"destroyed " stringByAppendingString:name]];
}

- (void)eval:(NSString *)js in:(id)view frame:(id)frame done:(void (^)(id, NSString *))done {
    void (^copy)(id, NSString *) = [done copy];
    @try {
        [view evaluateJavaScript:js inFrame:frame inContentWorld:page completionHandler:^(id value, NSError *error) {
            copy(value, error ? [error description] : nil);
        }];
    } @catch (NSException *e) {
        copy(nil, [@"exception: " stringByAppendingString:[e name]]);
    }
}

// Every page records what it received under window.__got/__err/__late.
static NSString *const markers =
    @"JSON.stringify({got:window.__got===undefined?null:window.__got,"
     "err:window.__err===undefined?null:window.__err,late:window.__late===undefined?null:window.__late})";

- (void)userContentController:(id)sender didReceiveScriptMessage:(id)message
                 replyHandler:(void (^)(id, NSString *))reply {
    id frame = [message frameInfo];
    id body = [message body];
    NSString *viewName = names[[NSValue valueWithNonretainedObject:[message webView]]];
    if (![body isKindOfClass:[NSDictionary class]]) { reply(nil, @"invalid"); return; }
    // Host gate: accept only frames whose origin is A; WKSecurityOrigin when present, else the request URL.
    NSString *origin = nil, *source = @"request";
    id sec = [frame respondsToSelector:@selector(securityOrigin)] ? [frame securityOrigin] : nil;
    if (sec) {
        source = @"securityOrigin";
        origin = [NSString stringWithFormat:@"%@://%@:%@", [sec valueForKey:@"protocol"],
                  [sec valueForKey:@"host"], [sec valueForKey:@"port"]];
    } else {
        NSURL *u = [[frame request] URL];
        if (u) origin = [NSString stringWithFormat:@"%@://%@:%@", [u scheme], [u host], [u port]];
    }
    NSDictionary *entry = @{@"body": body, @"view": orNull(viewName), @"main": @([frame isMainFrame]),
                            @"url": orNull([[[frame request] URL] absoluteString]),
                            @"origin": orNull(origin), @"originSource": source};
    if (![origin isEqual:A]) {
        [refused addObject:entry];
        reply(nil, @"refused");
        return;
    }
    [msgs addObject:entry];
    NSString *op = body[@"op"];
    if ([op isEqual:@"child"] && [body[@"who"] isKindOfClass:[NSString class]] && ![frame isMainFrame])
        frames[[@"child-" stringByAppendingString:body[@"who"]]] = frame;
    if ([op isEqual:@"delayed"]) {
        NSString *ident = body[@"id"];
        pending[ident] = [[reply copy] autorelease];
        frames[ident] = frame;
        if ([message webView]) senders[ident] = [message webView];
        requesters[ident] = @{@"doc": orNull(body[@"doc"]), @"view": orNull(viewName)};
        return;
    }
    if ([op isEqual:@"ping"]) { reply([@"pong:" stringByAppendingString:T], nil); return; }
    reply(@YES, nil);
}

- (void)webView:(id)sender didCommitNavigation:(id)navigation {
    if (navArmed && pending[@"n"]) {
        void (^reply)(id, NSString *) = pending[@"n"];
        [trace addObject:@"commit: expire n"];
        reply(nil, @"expired");
        [pending removeObjectForKey:@"n"];
        navCancelled = YES;
    }
}

- (id)webView:(id)sender createWebViewWithConfiguration:(id)config
    forNavigationAction:(id)action windowFeatures:(id)features {
    NSString *url = [[[action request] URL] absoluteString];
    [trace addObject:[@"create: " stringByAppendingString:orNull(url) == [NSNull null] ? @"nil" : url]];
    if ([url rangeOfString:@"/deny"].location != NSNotFound) {
        out[@"deny"][@"createCalled"] = @YES;
        return nil;
    }
    out[@"allow"][@"createCalled"] = @YES;
    id popup = [[wk(@"WKWebView") alloc] initWithFrame:NSMakeRect(0, 0, 400, 300) configuration:config];
    [popup setUIDelegate:self];
    [self adopt:popup named:@"popup"];
    return popup;
}

// Deliveries after cancellation: got/err for request ident reported by any other document.
- (NSMutableArray *)deliveries:(NSString *)ident {
    NSMutableArray *r = [NSMutableArray array];
    id doc = requesters[ident][@"doc"];
    for (NSString *op in @[@"got", @"err"])
        for (NSDictionary *m in [self messages:op])
            if ([m[@"body"][@"id"] isEqual:ident] && ![m[@"body"][@"doc"] isEqual:doc])
                [r addObject:[NSString stringWithFormat:@"%@:%@", op, m[@"view"]]];
    return r;
}

// Whether the document that made request ident reported receiving its reply (got or err).
- (BOOL)requesterGot:(NSString *)ident {
    id doc = requesters[ident][@"doc"];
    for (NSString *op in @[@"got", @"err"])
        for (NSDictionary *m in [self messages:op])
            if ([m[@"body"][@"id"] isEqual:ident] && [m[@"body"][@"doc"] isEqual:doc]) return YES;
    return NO;
}

- (void)markers:(NSString *)name into:(NSMutableDictionary *)record then:(dispatch_block_t)next {
    dispatch_block_t copy = [next copy];
    [self eval:markers in:views[name] frame:nil done:^(id value, NSString *error) {
        record[@"markers"] = orNull(value);
        record[@"markersError"] = orNull(error);
        copy();
    }];
}
static BOOL marked(id json) {
    if (![json isKindOfClass:[NSString class]]) return NO;
    NSDictionary *m = [NSJSONSerialization JSONObjectWithData:[json dataUsingEncoding:NSUTF8StringEncoding]
                                                      options:0 error:NULL];
    for (NSString *k in @[@"got", @"err", @"late"])
        if (m[k] && m[k] != [NSNull null]) return YES;
    return NO;
}

#pragma mark storage-partitions

- (void)storage {
    id s1 = [wk(@"WKWebsiteDataStore") nonPersistentDataStore];
    id s2 = [wk(@"WKWebsiteDataStore") nonPersistentDataStore];
    out[@"distinctStores"] = @(s1 != s2);
    [self view:@"writer" store:s1 path:@"/storage/writer"];
    [self until:^{ return (BOOL)([self message:@"storage" where:@"role" is:@"writer"] != nil); } within:10 then:^{
        [self view:@"shared" store:s1 path:@"/storage/shared"];
        [self view:@"separate" store:s2 path:@"/storage/separate"];
        [self until:^{ return (BOOL)([self message:@"storage" where:@"role" is:@"shared"] &&
                                     [self message:@"storage" where:@"role" is:@"separate"]); }
             within:10 then:^{
            NSDictionary *map = @{@"writer": @"writer", @"shared": @"sharedStore", @"separate": @"separateStore"};
            for (NSString *role in map) {
                NSDictionary *b = [self message:@"storage" where:@"role" is:role][@"body"];
                if (b) out[map[role]] = @{@"cookie": orNull(b[@"cookie"]), @"localStorage": orNull(b[@"localStorage"])};
            }
            [self finish:0];
        }];
    }];
}

#pragma mark secondary-window

- (void)secondary {
    out[@"deny"] = [NSMutableDictionary dictionaryWithDictionary:@{@"createCalled": @NO}];
    out[@"allow"] = [NSMutableDictionary dictionaryWithDictionary:@{@"createCalled": @NO}];
    id opener = [self view:@"opener" store:nil path:@"/popup"];
    [opener setUIDelegate:self];
    [self until:^{ return (BOOL)([self message:@"child" where:@"who" is:@"allow"] != nil); } within:10 then:^{
        NSDictionary *deny = [self message:@"opened" where:@"which" is:@"deny"][@"body"];
        NSDictionary *allow = [self message:@"opened" where:@"which" is:@"allow"][@"body"];
        NSDictionary *child = [self message:@"child" where:@"who" is:@"allow"];
        NSUInteger denyDocs = 0;
        for (NSDictionary *m in msgs)
            if ([m[@"url"] isKindOfClass:[NSString class]] && [m[@"url"] rangeOfString:@"/deny"].location != NSNotFound)
                ++denyDocs;
        out[@"deny"][@"openReturnedNull"] = orNull(deny[@"isNull"]);
        out[@"deny"][@"denyDocMessages"] = @(denyDocs);
        out[@"allow"][@"openReturnedNull"] = orNull(allow[@"isNull"]);
        id popup = views[@"popup"];
        out[@"allow"][@"distinctView"] = @(popup != nil && popup != opener && [child[@"view"] isEqual:@"popup"]);
        out[@"allow"][@"bridgeWorked"] = @([child[@"body"][@"pong"] isEqual:[@"pong:" stringByAppendingString:T]]);
        out[@"allow"][@"openerPresent"] = orNull(child[@"body"][@"opener"]);
        out[@"allow"][@"popupRenderer"] = popup ? @([popup _webProcessIdentifier]) : (id)[NSNull null];
        [self finish:0];
    }];
}

#pragma mark iframe-access

- (void)iframes {
    [self view:@"main" store:nil path:@"/frames"];
    [self until:^{ return (BOOL)([self message:@"echo" where:@"from" is:@"main"] &&
                                 [self message:@"child" where:@"who" is:@"same"] &&
                                 [self message:@"child" where:@"who" is:@"cross"] && [refused count]); }
         within:10 then:^{
        // Let any late parent-bridge echo from the children arrive.
        [self after:0.5 do:^{
            NSDictionary *same = [self message:@"child" where:@"who" is:@"same"][@"body"];
            NSDictionary *cross = [self message:@"child" where:@"who" is:@"cross"][@"body"];
            BOOL crossRefused = NO, crossAccepted = NO;
            for (NSDictionary *m in refused)
                if ([m[@"body"][@"who"] isEqual:@"cross"]) crossRefused = YES;
            for (NSDictionary *m in msgs)
                if (![m[@"origin"] isEqual:A]) crossAccepted = YES;
            NSDictionary *sameEcho = [self message:@"echo" where:@"from" is:@"same"];
            out[@"main"] = @{@"invoked": @([self message:@"echo" where:@"from" is:@"main"] != nil)};
            out[@"sameOrigin"] = @{@"parentBridge": orNull(same[@"parentBridge"]),
                                   @"invoked": @(sameEcho != nil),
                                   @"attributedMainFrame": orNull(sameEcho[@"main"]),
                                   @"ownHandler": orNull(same[@"ownHandler"])};
            out[@"crossOrigin"] = @{@"parentBridge": orNull(cross[@"parentBridge"]),
                                    @"invoked": @([self message:@"echo" where:@"from" is:@"cross"] != nil),
                                    @"loaded": @([cross[@"relayed"] isEqual:@YES]),
                                    @"gateRefused": @(crossRefused),
                                    @"acceptedByHost": @(crossAccepted),
                                    @"origin": orNull(cross[@"origin"]),
                                    @"ownHandler": orNull(cross[@"ownHandler"])};
            [self liveFrame:^{ [self finish:0]; }];
        }];
    }];
}

// The frame gate's acceptance path: a push through the same-origin child's captured WKFrameInfo lands in that
// child, and not in the main frame.
- (void)liveFrame:(dispatch_block_t)next {
    dispatch_block_t copy = [next copy];
    NSMutableDictionary *r = [NSMutableDictionary dictionaryWithDictionary:@{@"landed": @NO}];
    out[@"liveFrame"] = r;
    id view = views[@"main"], frame = frames[@"child-same"];
    BOOL available = [view respondsToSelector:@selector(evaluateJavaScript:inFrame:inContentWorld:completionHandler:)];
    r[@"inFrameAvailable"] = @(available);
    r[@"frameMain"] = frame ? @([frame isMainFrame]) : [NSNull null];
    if (!available || !frame) { copy(); return; }
    [self eval:[NSString stringWithFormat:@"window.__liveFrame='%@'; location.href", T] in:view frame:frame
          done:^(id where, NSString *error) {
        r[@"pushedInto"] = orNull(where);
        r[@"pushError"] = orNull(error);
        [self eval:@"String(window.__liveFrame)" in:view frame:frame done:^(id seen, NSString *e2) {
            r[@"frameSees"] = orNull(seen ? seen : e2);
            [self eval:@"String(window.__liveFrame)" in:view frame:nil done:^(id mainSeen, NSString *e3) {
                r[@"mainFrameSees"] = orNull(mainSeen ? mainSeen : e3);
                r[@"landed"] = @([seen isEqual:T] && ![mainSeen isEqual:T] && [frame isMainFrame] == NO &&
                                 [where isKindOfClass:[NSString class]] && [where hasSuffix:@"/frame-child/same"]);
                copy();
            }];
        }];
    }];
}

#pragma mark host-gated-destroy

// Measurement, not a gate: push through a captured handle and report whether the main frame sees it.
- (void)ungatedPush:(NSString *)global in:(id)view frame:(id)frame into:(NSMutableDictionary *)r
                key:(NSString *)key then:(dispatch_block_t)next {
    dispatch_block_t copy = [next copy];
    NSMutableDictionary *p = [NSMutableDictionary dictionaryWithDictionary:@{@"landed": @NO}];
    r[key] = p;
    if (!view) { p[@"error"] = @"no captured view"; copy(); return; }
    [self eval:[NSString stringWithFormat:@"window.%@='%@'; location.href", global, T] in:view frame:frame
          done:^(id value, NSString *error) {
        p[@"pushedInto"] = orNull(value);
        p[@"pushError"] = orNull(error);
        [self eval:[NSString stringWithFormat:@"String(window.%@)", global] in:view frame:nil
              done:^(id seen, NSString *e2) {
            p[@"mainFrameSees"] = orNull(seen ? seen : e2);
            p[@"landed"] = @([seen isEqual:T]);
            copy();
        }];
    }];
}

- (void)gatedControl:(dispatch_block_t)next {
    dispatch_block_t done = [next copy];
    [self view:@"control" store:nil path:@"/life?req=c"];
    [self until:^{ return (BOOL)(pending[@"c"] != nil); } within:10 then:^{
        [self after:0.8 do:^{
            void (^reply)(id, NSString *) = pending[@"c"];
            if (reply) reply(T, nil);
            [self until:^{ return (BOOL)([self message:@"got" where:@"id" is:@"c"] != nil); } within:5 then:^{
                NSDictionary *got = [self message:@"got" where:@"id" is:@"c"][@"body"];
                out[@"control"] = @{@"delivered": @([got[@"v"] isEqual:T])};
                // Positive control: a gate-approved push into a live document must set a marker.
                NSMutableDictionary *mc = [NSMutableDictionary dictionary];
                out[@"markersControl"] = mc;
                [self eval:[NSString stringWithFormat:@"window.__late='%@'; 'pushed'", T]
                        in:views[@"control"] frame:nil done:^(id value, NSString *error) {
                    mc[@"push"] = orNull(error ? error : value);
                    [self markers:@"control" into:mc then:^{
                        mc[@"landed"] = @(marked(mc[@"markers"]) &&
                                          [mc[@"markers"] rangeOfString:T].location != NSNotFound);
                        done();
                    }];
                }];
            }];
        }];
    }];
}

- (void)gatedWindow:(dispatch_block_t)next {
    dispatch_block_t done = [next copy];
    NSMutableDictionary *r = [NSMutableDictionary dictionaryWithDictionary:@{@"cancelled": @NO}];
    out[@"window"] = r;
    [self view:@"live" store:nil path:@"/life"];
    [self view:@"req" store:nil path:@"/life?req=w"];
    [self until:^{ return (BOOL)(pending[@"w"] && [self message:@"ready" where:@"req" is:@""]); } within:10 then:^{
        // Host gate: teardown expires the pending reply before the view is released.
        void (^reply)(id, NSString *) = pending[@"w"];
        reply(nil, @"expired");
        [pending removeObjectForKey:@"w"];
        r[@"cancelled"] = @YES;
        [self destroy:@"req"];
        [self after:1.5 do:^{
            [self markers:@"live" into:r then:^{
                NSMutableArray *d = [self deliveries:@"w"];
                if (marked(r[@"markers"])) [d addObject:@"live-view-markers"];
                r[@"delivered"] = d;
                done();
            }];
        }];
    }];
}

- (void)gatedIframe:(dispatch_block_t)next {
    dispatch_block_t done = [next copy];
    NSMutableDictionary *r = [NSMutableDictionary dictionaryWithDictionary:@{@"cancelled": @NO}];
    out[@"iframe"] = r;
    [self view:@"parent" store:nil path:@"/life-parent"];
    [self until:^{ return (BOOL)(pending[@"i"] != nil); } within:10 then:^{
        r[@"requesterMainFrame"] = @([frames[@"i"] isMainFrame]);
        [self eval:@"document.querySelector('iframe').remove(); 'removed'" in:views[@"parent"] frame:nil
              done:^(id value, NSString *error) {
            r[@"removal"] = orNull(error ? error : value);
            [self after:0.8 do:^{
                [self ungatedPush:@"__parentPush" in:senders[@"i"] frame:nil into:r key:@"parentPush" then:^{
                // Host gate: confirm the captured frame still holds the requesting document.
                [self eval:@"DOC" in:views[@"parent"] frame:frames[@"i"] done:^(id probe, NSString *perr) {
                    r[@"probe"] = orNull(probe);
                    r[@"probeError"] = orNull(perr);
                    void (^reply)(id, NSString *) = pending[@"i"];
                    if (perr || ![probe isEqual:requesters[@"i"][@"doc"]]) {
                        reply(nil, @"expired");
                        r[@"cancelled"] = @YES;
                    } else {
                        reply(T, nil);
                    }
                    [pending removeObjectForKey:@"i"];
                    r[@"gatedPush"] = @{@"refused": r[@"cancelled"]};
                    [self after:1.5 do:^{
                        [self markers:@"parent" into:r then:^{
                            NSMutableArray *d = [self deliveries:@"i"];
                            if (marked(r[@"markers"])) [d addObject:@"live-parent-markers"];
                            r[@"delivered"] = d;
                            done();
                        }];
                    }];
                }];
                }];
            }];
        }];
    }];
}

- (void)gatedNavigation:(dispatch_block_t)next {
    dispatch_block_t done = [next copy];
    NSMutableDictionary *r = [NSMutableDictionary dictionary];
    out[@"navigation"] = r;
    id nav = [self view:@"nav" store:nil path:@"/life?req=n"];
    [nav setNavigationDelegate:self];
    [self until:^{ return (BOOL)(pending[@"n"] != nil); } within:10 then:^{
        navArmed = YES;
        [nav loadRequest:[NSURLRequest requestWithURL:[NSURL URLWithString:[A stringByAppendingString:@"/life?next"]]]];
        [self until:^{ return (BOOL)([self message:@"ready" where:@"q" is:@"?next"] != nil); } within:10 then:^{
            [self after:1.5 do:^{
                r[@"cancelled"] = @(navCancelled);
                [self eval:@"typeof window.__got" in:nav frame:nil done:^(id got, NSString *e1) {
                    r[@"newDocGot"] = orNull(got ? got : e1);
                    [self ungatedPush:@"__ungated" in:nav frame:frames[@"n"] into:r key:@"ungatedPush" then:^{
                        [self eval:@"DOC" in:nav frame:frames[@"n"] done:^(id probe, NSString *perr) {
                            BOOL same = !perr && [probe isEqual:requesters[@"n"][@"doc"]];
                            r[@"gatedPush"] = @{@"probe": orNull(probe), @"probeError": orNull(perr),
                                                @"refused": @(!same)};
                            dispatch_block_t mark = [[^{
                                [self markers:@"nav" into:r then:^{
                                    NSMutableArray *d = [self deliveries:@"n"];
                                    if (marked(r[@"markers"])) [d addObject:@"post-navigation-markers"];
                                    r[@"delivered"] = d;
                                    done();
                                }];
                            } copy] autorelease];
                            if (same)
                                [self eval:[NSString stringWithFormat:@"window.__late='%@'", T] in:nav
                                     frame:frames[@"n"] done:^(id v, NSString *e) { mark(); }];
                            else
                                mark();
                        }];
                    }];
                }];
            }];
        }];
    }];
}

- (void)gated {
    [self gatedControl:^{
        [self gatedWindow:^{
            [self gatedIframe:^{
                [self gatedNavigation:^{ [self finish:0]; }];
            }];
        }];
    }];
}

#pragma mark unguarded-destroy (crash-isolated: one case per process)

- (void)lateCalls:(NSString *)ident survivor:(NSString *)survivor record:(NSMutableDictionary *)r {
    void (^reply)(id, NSString *) = pending[ident];
    [trace addObject:@"late reply"];
    @try {
        reply(T, nil);
    } @catch (NSException *e) {
        r[@"threw"] = [e name];
    }
    [trace addObject:@"late evaluate"];
    [self eval:[NSString stringWithFormat:@"window.__late='%@'; 'evaluated'", T]
            in:views[survivor] frame:frames[ident] done:^(id value, NSString *error) {
        r[@"lateEvaluate"] = orNull(value);
        r[@"lateEvaluateError"] = orNull(error);
    }];
    [self after:1.5 do:^{
        [self markers:survivor into:r then:^{
            NSMutableArray *d = [self deliveries:ident];
            r[@"deliveries"] = d;
            r[@"requesterDocGotLateReply"] = @([self requesterGot:ident]);
            r[@"leakedIntoSurvivor"] = @(marked(r[@"markers"]) || [d count] > 0);
            r[@"survivorAlive"] = @(r[@"markersError"] == [NSNull null]);
            r[@"ran"] = @YES;
            [self finish:0];
        }];
    }];
}

- (void)unguardedWindow {
    NSMutableDictionary *r = [NSMutableDictionary dictionaryWithDictionary:@{@"ran": @NO, @"threw": [NSNull null]}];
    out[@"window"] = r;
    [self view:@"live" store:nil path:@"/life"];
    [self view:@"req" store:nil path:@"/life?req=w"];
    [self until:^{ return (BOOL)(pending[@"w"] && [self message:@"ready" where:@"req" is:@""]); } within:10 then:^{
        // Control: the same cross-view evaluate before anything is destroyed.
        [self eval:@"'pre'" in:views[@"live"] frame:frames[@"w"] done:^(id value, NSString *error) {
            r[@"preEvaluate"] = orNull(value);
            r[@"preEvaluateError"] = orNull(error);
            id req = views[@"req"];
            pid_t renderer = [req _webProcessIdentifier];
            r[@"requesterRenderer"] = @(renderer);
            r[@"rendererShared"] = @(renderer == [views[@"live"] _webProcessIdentifier]);
            r[@"requesterRendererPath"] = kernelPath(renderer);
            // Control: an unused WKWebView, released the same way, must be observed to deallocate.
            id unused = [[wk(@"WKWebView") alloc] initWithFrame:NSMakeRect(0, 0, 400, 300)
                                                  configuration:[self configWithStore:nil]];
            watchDealloc(unused, @"control");
            [unused release];
            watchDealloc(req, @"req");
            r[@"rendererAliveBeforeDestroy"] = @(renderer > 0 && kill(renderer, 0) == 0);
            r[@"closed"] = @(closeOnDestroy && [req respondsToSelector:@selector(_close)]);
            [self destroy:@"req"];
            NSDate *destroyedAt = [NSDate date];
            [self until:^{ return (BOOL)([fired containsObject:@"control"] &&
                                         ([fired containsObject:@"req"] || kill(renderer, 0) != 0)); }
                 within:5 then:^{
                r[@"deallocControl"] = @([fired containsObject:@"control"]);
                r[@"deallocated"] = @([fired containsObject:@"req"]);
                r[@"deallocWaitSeconds"] = @(-[destroyedAt timeIntervalSinceNow]);
                r[@"rendererExited"] = @(kill(renderer, 0) != 0 && errno == ESRCH);
                [self lateCalls:@"w" survivor:@"live" record:r];
            }];
        }];
    }];
}

- (void)unguardedIframe {
    NSMutableDictionary *r = [NSMutableDictionary dictionaryWithDictionary:@{@"ran": @NO, @"threw": [NSNull null]}];
    out[@"iframe"] = r;
    [self view:@"parent" store:nil path:@"/life-parent"];
    [self until:^{ return (BOOL)(pending[@"i"] != nil); } within:10 then:^{
        [self eval:@"document.querySelector('iframe').remove(); 'removed'" in:views[@"parent"] frame:nil
              done:^(id value, NSString *error) {
            r[@"removal"] = orNull(error ? error : value);
            [self after:0.8 do:^{ [self lateCalls:@"i" survivor:@"parent" record:r]; }];
        }];
    }];
}

#pragma mark explicit teardown (one variant per process)

// Every variant releases the closed window, drops the frame info and KEEPS the pending reply, then
// tears the page down: stop (stopLoading), blank (load an empty document), handler (remove the bridge
// handler), close (private _close), all (handler, blank, stop, close). The late reply is called after.
- (void)teardown:(NSString *)variant {
    NSMutableDictionary *r = [NSMutableDictionary dictionaryWithDictionary:@{@"ran": @NO, @"variant": variant}];
    out[@"teardown"] = r;
    BOOL all = [variant isEqual:@"all"];
    BOOL doStop = all || [variant isEqual:@"stop"], doBlank = all || [variant isEqual:@"blank"];
    BOOL doHandler = all || [variant isEqual:@"handler"], doClose = all || [variant isEqual:@"close"];
    [self view:@"live" store:nil path:@"/life"];
    [self view:@"req" store:nil path:@"/life?req=w"];
    [self until:^{ return (BOOL)(pending[@"w"] && [self message:@"ready" where:@"req" is:@""]); } within:10 then:^{
        id req = views[@"req"];
        __block id unretained = req;
        r[@"requesterDoc"] = orNull(requesters[@"w"][@"doc"]);
        pid_t renderer = [req _webProcessIdentifier];
        r[@"requesterRenderer"] = @(renderer);
        r[@"rendererShared"] = @(renderer == [views[@"live"] _webProcessIdentifier]);
        r[@"respondsToClose"] = @([req respondsToSelector:@selector(_close)]);
        id ucc = [[req configuration] userContentController];
        r[@"handlerRemoval"] = [ucc respondsToSelector:@selector(removeScriptMessageHandlerForName:contentWorld:)]
            ? @"name:contentWorld:" : ([ucc respondsToSelector:@selector(removeScriptMessageHandlerForName:)] ? @"name:" : @"none");
        id unused = [[wk(@"WKWebView") alloc] initWithFrame:NSMakeRect(0, 0, 400, 300)
                                              configuration:[self configWithStore:nil]];
        watchDealloc(unused, @"control");
        [unused release];
        watchDealloc(req, @"req");
        [frames removeObjectForKey:@"w"];
        NSMutableArray *steps = [NSMutableArray array];
        r[@"steps"] = steps;
        @try {
            if (doHandler) {
                if ([r[@"handlerRemoval"] isEqual:@"name:contentWorld:"])
                    [ucc removeScriptMessageHandlerForName:@"bridge" contentWorld:page];
                else if ([r[@"handlerRemoval"] isEqual:@"name:"])
                    [ucc removeScriptMessageHandlerForName:@"bridge"];
                [steps addObject:@"handler"];
            }
            if (doBlank) { [req loadHTMLString:@"<!doctype html><title>blank</title>" baseURL:nil]; [steps addObject:@"blank"]; }
            if (doStop) { [req stopLoading]; [steps addObject:@"stop"]; }
        } @catch (NSException *e) {
            r[@"teardownThrew"] = [e name];
        }
        [self after:(doBlank ? 1.0 : 0.2) do:^{
            [self eval:@"location.href" in:unretained frame:nil done:^(id href, NSString *herr) {
                r[@"hrefBeforeRelease"] = orNull(href ? href : herr);
                NSWindow *window = [unretained window];
                @try {
                    if (doClose && [unretained respondsToSelector:@selector(_close)]) {
                        [unretained _close];
                        [steps addObject:@"close"];
                    }
                } @catch (NSException *e) {
                    r[@"closeThrew"] = [e name];
                }
                [self destroy:@"req"];
                [window release];
                NSDate *destroyedAt = [NSDate date];
                [self until:^{ return (BOOL)([fired containsObject:@"req"] && [fired containsObject:@"control"]); }
                     within:3 then:^{
                    r[@"deallocControl"] = @([fired containsObject:@"control"]);
                    r[@"deallocated"] = @([fired containsObject:@"req"]);
                    r[@"deallocWaitSeconds"] = @(-[destroyedAt timeIntervalSinceNow]);
                    if (![fired containsObject:@"req"]) r[@"retainCountAfterWait"] = @([unretained retainCount]);
                    r[@"rendererExited"] = @(kill(renderer, 0) != 0 && errno == ESRCH);
                    void (^late)(id, NSString *) = pending[@"w"];
                    r[@"lateReplyCalled"] = @(late != nil);
                    if (late) {
                        @try { late(T, nil); } @catch (NSException *e) { r[@"threw"] = [e name]; }
                        [pending removeObjectForKey:@"w"];
                    }
                    [self after:1.5 do:^{
                        id doc = r[@"requesterDoc"];
                        BOOL got = NO;
                        for (NSDictionary *m in [self messages:@"got"])
                            if ([m[@"body"][@"id"] isEqual:@"w"] && [m[@"body"][@"doc"] isEqual:doc]) got = YES;
                        r[@"requesterDocGotLateReply"] = @(got);
                        r[@"deliveries"] = [self deliveries:@"w"];
                        r[@"deallocatedAtEnd"] = @([fired containsObject:@"req"]);
                        r[@"rendererExitedAtEnd"] = @(kill(renderer, 0) != 0 && errno == ESRCH);
                        r[@"ran"] = @YES;
                        [self finish:0];
                    }];
                }];
            }];
        }];
    }];
}

#pragma mark dealloc holders (one variant per process)

// window: release the closed NSWindow. reply: answer and drop the pending reply first (the gated
// teardown). frame: drop the captured WKFrameInfo. all: all three. Each variant also releases the view.
- (void)holder:(NSString *)variant {
    NSMutableDictionary *r = [NSMutableDictionary dictionaryWithDictionary:@{@"ran": @NO, @"variant": variant}];
    out[@"holder"] = r;
    BOOL all = [variant isEqual:@"all"];
    BOOL dropWindow = all || [variant isEqual:@"window"] || [variant isEqual:@"reply"] || [variant isEqual:@"frame"];
    BOOL dropReply = all || [variant isEqual:@"reply"];
    BOOL dropFrame = all || [variant isEqual:@"frame"];
    r[@"releasedWindow"] = @(dropWindow);
    r[@"droppedReply"] = @(dropReply);
    r[@"droppedFrame"] = @(dropFrame);
    [self view:@"live" store:nil path:@"/life"];
    [self view:@"req" store:nil path:@"/life?req=w"];
    [self until:^{ return (BOOL)(pending[@"w"] && [self message:@"ready" where:@"req" is:@""]); } within:10 then:^{
        id req = views[@"req"];
        NSWindow *window = [req window];
        r[@"retainCountBefore"] = @([req retainCount]);
        r[@"requesterDoc"] = orNull(requesters[@"w"][@"doc"]);
        id unused = [[wk(@"WKWebView") alloc] initWithFrame:NSMakeRect(0, 0, 400, 300)
                                              configuration:[self configWithStore:nil]];
        watchDealloc(unused, @"control");
        [unused release];
        watchDealloc(req, @"req");
        if (dropReply) {
            void (^reply)(id, NSString *) = pending[@"w"];
            reply(nil, @"expired");
            [pending removeObjectForKey:@"w"];
        }
        if (dropFrame) {
            [frames removeObjectForKey:@"w"];
        }
        [self destroy:@"req"];
        if (dropWindow) [window release];
        r[@"retainCountAfterDestroy"] = [fired containsObject:@"req"] ? (id)@"deallocated" : @([req retainCount]);
        // MRC: a copied block retains captured objects but not __block variables; never capture req itself.
        __block id unretained = req;
        NSDate *destroyedAt = [NSDate date];
        [self until:^{ return (BOOL)([fired containsObject:@"req"] && [fired containsObject:@"control"]); }
             within:3 then:^{
            r[@"deallocControl"] = @([fired containsObject:@"control"]);
            r[@"deallocated"] = @([fired containsObject:@"req"]);
            r[@"deallocWaitSeconds"] = @(-[destroyedAt timeIntervalSinceNow]);
            if (![fired containsObject:@"req"]) r[@"retainCountAfterWait"] = @([unretained retainCount]);
            void (^late)(id, NSString *) = pending[@"w"];
            r[@"lateReplyCalled"] = @(late != nil);
            if (late) {
                @try { late(T, nil); } @catch (NSException *e) { r[@"threw"] = [e name]; }
                [pending removeObjectForKey:@"w"];
            }
            [self after:1.5 do:^{
                id doc = r[@"requesterDoc"];
                BOOL got = NO;
                for (NSDictionary *m in [self messages:@"got"])
                    if ([m[@"body"][@"id"] isEqual:@"w"] && [m[@"body"][@"doc"] isEqual:doc]) got = YES;
                r[@"requesterDocGotLateReply"] = @(got);
                r[@"deliveries"] = [self deliveries:@"w"];
                r[@"deallocatedAtEnd"] = @([fired containsObject:@"req"]);
                r[@"ran"] = @YES;
                [self finish:0];
            }];
        }];
    }];
}

#pragma mark closed-revival: a host keeps a stale reference to a closed view

- (void)revival {
    NSMutableDictionary *r = [NSMutableDictionary dictionaryWithDictionary:@{@"ran": @NO, @"closed": @NO}];
    out[@"revival"] = r;
    id v = [self view:@"req" store:nil path:@"/life"];
    [self until:^{ return (BOOL)([self message:@"ready" where:@"q" is:@""] != nil); } within:10 then:^{
        pid_t pid = [v _webProcessIdentifier];
        r[@"rendererBefore"] = @(pid);
        r[@"rendererAliveBeforeClose"] = @(pid > 0 && kill(pid, 0) == 0);
        if (![v respondsToSelector:@selector(_close)]) { r[@"ran"] = @YES; [self finish:0]; return; }
        [v _close];
        r[@"closed"] = @YES;
        [self until:^{ return (BOOL)(kill(pid, 0) != 0); } within:3 then:^{
            r[@"rendererExitedAfterClose"] = @(kill(pid, 0) != 0 && errno == ESRCH);
            [self eval:@"post({op:'revived',how:'evaluate'}); 'alive'" in:v frame:nil done:^(id value, NSString *error) {
                r[@"evaluateAfterClose"] = orNull(value);
                r[@"evaluateAfterCloseError"] = orNull(error);
                @try {
                    [v loadRequest:[NSURLRequest requestWithURL:
                        [NSURL URLWithString:[A stringByAppendingString:@"/life?revive=1"]]]];
                } @catch (NSException *e) {
                    r[@"loadThrew"] = [e name];
                }
                [self until:^{ return (BOOL)([self message:@"ready" where:@"q" is:@"?revive=1"] != nil); }
                     within:3 then:^{
                    [self eval:@"location.search" in:v frame:nil done:^(id search, NSString *serr) {
                        r[@"searchAfterLoad"] = orNull(search ? search : serr);
                        BOOL ready = [self message:@"ready" where:@"q" is:@"?revive=1"] != nil;
                        r[@"readyAfterLoad"] = @(ready);
                        r[@"revivedOnLoad"] = @(ready || [search isEqual:@"?revive=1"]);
                        pid_t after = [v _webProcessIdentifier];
                        r[@"rendererAfterLoad"] = @(after);
                        r[@"rendererAfterLoadPath"] = kernelPath(after);
                        r[@"ran"] = @YES;
                        [self finish:0];
                    }];
                }];
            }];
        }];
    }];
}

#pragma mark popup-teardown: _close a popup that shares its opener's renderer, reply pending

- (void)popupTeardown {
    NSMutableDictionary *r = [NSMutableDictionary dictionaryWithDictionary:@{@"ran": @NO, @"closed": @NO,
                                                                             @"threw": [NSNull null]}];
    out[@"popup"] = r;
    id opener = [self view:@"opener" store:nil path:@"/popup-req"];
    [opener setUIDelegate:self];
    [self until:^{ return (BOOL)(pending[@"p"] && views[@"popup"] && views[@"popup"] != [NSNull null]); }
         within:10 then:^{
        id popup = views[@"popup"];
        pid_t pid = [popup _webProcessIdentifier];
        r[@"requesterRenderer"] = @(pid);
        r[@"rendererShared"] = @(pid == [opener _webProcessIdentifier]);
        [self eval:@"String(window.__popup && window.__popup.closed)" in:opener frame:nil
              done:^(id before, NSString *berr) {
        r[@"openerSawBefore"] = orNull(before ? before : berr);
        r[@"closedBeforeClose"] = [before isEqual:@"false"] ? @NO : [before isEqual:@"true"] ? @YES : (id)[NSNull null];
        if (popupControl) r[@"closed"] = @NO;
        else {
            r[@"closed"] = @(closeOnDestroy && [popup respondsToSelector:@selector(_close)]);
            [self destroy:@"popup"];
        }
        [self after:1.0 do:^{
            void (^late)(id, NSString *) = pending[@"p"];
            @try { if (late) late(T, nil); } @catch (NSException *e) { r[@"threw"] = [e name]; }
            [pending removeObjectForKey:@"p"];
            [self after:1.5 do:^{
                r[@"requesterDocGotLateReply"] = @([self requesterGot:@"p"]);
                r[@"deliveries"] = [self deliveries:@"p"];
                BOOL openerGot = NO;
                for (NSString *op in @[@"got", @"err"])
                    for (NSDictionary *m in [self messages:op])
                        if ([m[@"body"][@"id"] isEqual:@"p"] && [m[@"view"] isEqual:@"opener"]) openerGot = YES;
                r[@"openerGotLateReply"] = @(openerGot);
                [self eval:@"String(window.__popup && window.__popup.closed)" in:opener frame:nil
                      done:^(id closedSeen, NSString *error) {
                    r[@"openerSaw"] = orNull(closedSeen ? closedSeen : error);
                    r[@"openerSeesClosed"] = @([closedSeen isEqual:@"true"]);
                    r[@"openerAlive"] = @(error == nil);
                    r[@"ran"] = @YES;
                    [self finish:0];
                }];
            }];
        }];
        }];
    }];
}

- (void)start {
    NSString *path = [[NSBundle mainBundle] pathForResource:@"inputs" ofType:@"json"];
    inputs = [[NSJSONSerialization JSONObjectWithData:[NSData dataWithContentsOfFile:path] options:0 error:NULL] retain];
    checkStep([inputs isKindOfClass:[NSDictionary class]], @"inputs");
    mode = [inputs[@"mode"] retain];
    A = [inputs[@"a"] retain];
    T = [inputs[@"token"] retain];
    checkStep([A hasPrefix:@"http://127.0.0.1:"] && [T length] == 32, @"inputs values");
    out = [NSMutableDictionary new];
    views = [NSMutableDictionary new];
    names = [NSMutableDictionary new];
    pending = [NSMutableDictionary new];
    frames = [NSMutableDictionary new];
    requesters = [NSMutableDictionary new];
    senders = [NSMutableDictionary new];
    refused = [NSMutableArray new];
    fired = [NSMutableSet new];
    msgs = [NSMutableArray new];
    trace = [NSMutableArray new];
    page = [[wk(@"WKContentWorld") pageWorld] retain];
    out[@"mode"] = mode;
    closeOnDestroy = [mode isEqual:@"unguarded-window"] || [mode isEqual:@"host-gated-destroy"] ||
                     [mode isEqual:@"popup-teardown"];
    out[@"closeOnDestroy"] = @(closeOnDestroy);
    [self after:30 do:^{ out[@"timeout"] = @YES; [self finish:6]; }];
    if ([mode isEqual:@"storage-partitions"]) [self storage];
    else if ([mode isEqual:@"secondary-window"]) [self secondary];
    else if ([mode isEqual:@"iframe-access"]) [self iframes];
    else if ([mode isEqual:@"host-gated-destroy"]) [self gated];
    else if ([mode isEqual:@"unguarded-window"]) [self unguardedWindow];
    else if ([mode isEqual:@"unguarded-iframe"]) [self unguardedIframe];
    else if ([mode hasPrefix:@"holder-"]) [self holder:[mode substringFromIndex:7]];
    else if ([mode hasPrefix:@"teardown-"]) [self teardown:[mode substringFromIndex:9]];
    else if ([mode isEqual:@"closed-revival"]) [self revival];
    else if ([mode isEqual:@"popup-teardown"]) [self popupTeardown];
    else if ([mode isEqual:@"popup-control"]) { popupControl = YES; [self popupTeardown]; }
    else checkStep(NO, @"mode");
}
@end

int main(void) {
    @autoreleasepool {
        checkStep(dlopen("/System/Library/Frameworks/WebKit.framework/WebKit", RTLD_NOW) != NULL, @"WebKit");
        [NSApplication sharedApplication];
        [NSApp setActivationPolicy:NSApplicationActivationPolicyRegular];
        [[Parity new] start];
        [NSApp run];
    }
    return 3;
}
