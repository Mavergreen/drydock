// A provider root that adds no method, shaped as Recaulk's application-delegate.m: a constructor root that defines an
// observer and a sentinel, observes a key with KVO and hangs the sentinel on each new value (tests/objc/objc-provider-test.sh).
// ADD_METHOD: the root also calls class_addMethod.
#import <AppKit/AppKit.h>
#import <objc/runtime.h>

static char sentinel_key;
static char observing_key;
volatile int __fixture_objc_nothing_added;

@interface FixtureNothingSentinel : NSObject {
@public
    __unsafe_unretained id watched;
}
@end
static void clear_if_still(void *gone) {
    NSApplication *app = NSApp;
    if (app && (void *)[app delegate] == gone) [app setDelegate:nil];
}
@implementation FixtureNothingSentinel
- (void)dealloc {
    if ([NSThread isMainThread]) clear_if_still((void *)watched);
    else dispatch_async_f(dispatch_get_main_queue(), (void *)watched, clear_if_still);
    [super dealloc];
}
@end

@interface FixtureNothingObserver : NSObject
@end
@implementation FixtureNothingObserver
- (void)observeValueForKeyPath:(NSString *)keyPath ofObject:(id)object change:(NSDictionary *)change context:(void *)context {
    if (context != &observing_key) {
        [super observeValueForKeyPath:keyPath ofObject:object change:change context:context];
        return;
    }
    NSObject *delegate = [change objectForKey:NSKeyValueChangeNewKey];
    if (!delegate || delegate == [NSNull null] || objc_getAssociatedObject(delegate, &sentinel_key)) return;
    FixtureNothingSentinel *s = [[FixtureNothingSentinel alloc] init];
    s->watched = delegate;
    objc_setAssociatedObject(delegate, &sentinel_key, s, OBJC_ASSOCIATION_RETAIN_NONATOMIC);
    [s release];
}
- (void)observe {
    NSApplication *app = NSApp;
    if (!app || objc_getAssociatedObject(app, &observing_key)) return;
    objc_setAssociatedObject(app, &observing_key, self, OBJC_ASSOCIATION_RETAIN_NONATOMIC);
    [app addObserver:self forKeyPath:@"delegate" options:NSKeyValueObservingOptionInitial | NSKeyValueObservingOptionNew context:&observing_key];
}
@end

#ifdef ADD_METHOD
static id fixture_nothing_imp(id self, SEL _cmd) { (void)_cmd; return self; }
#endif
__attribute__((noinline)) void __fixture_objc_activate_nothing(void) {
    if (NSAppKitVersionNumber >= 1504) return;
    FixtureNothingObserver *o = [[FixtureNothingObserver alloc] init];
    [o observe];
#ifdef ADD_METHOD
    class_addMethod(objc_getClass("NSView"), sel_registerName("fixtureNothing"), (IMP)fixture_nothing_imp, "@16@0:8");
#endif
    __fixture_objc_nothing_added = 1;
}
__attribute__((constructor)) static void activateAtLoad(void) { __fixture_objc_activate_nothing(); }
