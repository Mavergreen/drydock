// The accessibility bridge's frame shapes, reduced from Recaulk's accessibility-bridge.m and accessibility-map.h
// (tests/objc/objc-reader-test.sh, built -Os -fno-objc-arc as Recaulk builds it): an objc_super's address goes to
// objc_msgSendSuper, then self is spilled to a slot and reloaded across calls; a for-in loop's body inlines a chain of
// respondsToSelector: guards whose selectors are hoisted to slots before the loop; a struct-returning send's result
// buffer goes on the frame below self's slot.
#import <AppKit/AppKit.h>
#import <objc/message.h>
#import <objc/runtime.h>

@interface NSObject (FixtureSpillsGetters)
- (NSString *)fixtureRole;
- (NSString *)fixtureLabel;
- (NSString *)fixtureTitle;
- (NSString *)fixtureHelp;
- (NSString *)fixtureValue;
- (BOOL)fixturePerformPress;
- (BOOL)fixturePerformCancel;
- (BOOL)fixturePerformConfirm;
- (BOOL)fixturePerformDecrement;
- (BOOL)fixturePerformDelete;
- (BOOL)fixturePerformIncrement;
- (BOOL)fixturePerformPick;
- (BOOL)fixturePerformRaise;
@end

// fixtureFrame is a rect wherever it is implemented; fixtureBounds is a rect in one class and an object in another.
@interface FixtureSpillsShape : NSObject
- (NSRect)fixtureFrame;
- (NSRect)fixtureBounds;
@end
@implementation FixtureSpillsShape
- (NSRect)fixtureFrame { return NSMakeRect(0, 0, 1, 1); }
- (NSRect)fixtureBounds { return NSZeroRect; }
@end
@interface FixtureSpillsOther : NSObject
- (id)fixtureBounds;
@end
@implementation FixtureSpillsOther
- (id)fixtureBounds { return self; }
@end
#ifndef FIXTURE_FRAME
#define FIXTURE_FRAME fixtureFrame
#endif

Class fixture_spills_floor;
#define SUPER(self) struct objc_super up = { (self), fixture_spills_floor }

static inline __attribute__((always_inline)) BOOL enter(NSObject *self, NSString *question) {
    NSMutableDictionary *perThread = [[NSThread currentThread] threadDictionary];
    NSMutableSet *asking = [perThread objectForKey:@"fixture.asking"];
    if (!asking) {
        asking = [NSMutableSet set];
        [perThread setObject:asking forKey:@"fixture.asking"];
    }
    NSString *q = [NSString stringWithFormat:@"%p %@", (void *)self, question];
    if ([asking containsObject:q]) return NO;
    [asking addObject:q];
    return YES;
}
static inline __attribute__((always_inline)) id answer(NSObject *self, NSString *a) {
#define OBJECT(constant, getter) \
    if ([a isEqualToString:constant]) return [self respondsToSelector:@selector(getter)] ? [self getter] : nil;
    OBJECT(@"AXRole", fixtureRole)
    OBJECT(@"AXDescription", fixtureLabel)
    OBJECT(@"AXTitle", fixtureTitle)
    OBJECT(@"AXHelp", fixtureHelp)
    OBJECT(@"AXValue", fixtureValue)
#undef OBJECT
    return nil;
}
#define GROUP_GETTER(getter) \
    (sel_isEqual(@selector(getter), @selector(fixtureLabel)) || sel_isEqual(@selector(getter), @selector(fixtureRole)))
#define LISTED(constant, getter) \
    if (![names containsObject:constant] && [self respondsToSelector:@selector(getter)] && \
        (!GROUP_GETTER(getter) || answer(self, constant))) \
        [names addObject:constant];

NSArray *fixture_spills_attribute_names(NSObject *self, SEL _cmd) {
    SUPER(self);
    if (!up.super_class) return nil;
    NSArray *inherited = ((NSArray *(*)(struct objc_super *, SEL))objc_msgSendSuper)(&up, @selector(accessibilityAttributeNames));
    if (!enter(self, @"names")) return inherited;
    NSMutableArray *names = [NSMutableArray arrayWithArray:inherited ? inherited : [NSArray array]];
    LISTED(@"AXRole", fixtureRole)
    LISTED(@"AXDescription", fixtureLabel)
    LISTED(@"AXTitle", fixtureTitle)
    LISTED(@"AXHelp", fixtureHelp)
    LISTED(@"AXValue", fixtureValue)
    (void)_cmd;
    return names;
}

NSArray *fixture_spills_frame_names(NSObject *self, SEL _cmd) {
    SUPER(self);
    if (!up.super_class) return nil;
    NSArray *inherited = ((NSArray *(*)(struct objc_super *, SEL))objc_msgSendSuper)(&up, @selector(accessibilityAttributeNames));
    if (!enter(self, @"frame")) return inherited;
    NSMutableArray *names = [NSMutableArray arrayWithArray:inherited ? inherited : [NSArray array]];
    NSRect frame = [(FixtureSpillsShape *)self FIXTURE_FRAME];
    if (!NSIsEmptyRect(frame)) [names addObject:@"AXFrame"];
#define FRAME(n) if (NSWidth([(FixtureSpillsShape *)self FIXTURE_FRAME]) > n) [names addObject:@#n];
#define FRAMES8(n) FRAME(n##0) FRAME(n##1) FRAME(n##2) FRAME(n##3) FRAME(n##4) FRAME(n##5) FRAME(n##6) FRAME(n##7)
    FRAMES8(1) FRAMES8(2) FRAMES8(3) FRAMES8(4) FRAMES8(5)   /* more sends through one buffer than extents a frame records */
#undef FRAMES8
#undef FRAME
    LISTED(@"AXRole", fixtureRole)
    LISTED(@"AXDescription", fixtureLabel)
    LISTED(@"AXTitle", fixtureTitle)
    LISTED(@"AXHelp", fixtureHelp)
    LISTED(@"AXValue", fixtureValue)
    (void)_cmd;
    return names;
}

void fixture_spills_note(NSString *action, BOOL known);
#define ACTION(constant, method) \
    if ([a isEqualToString:constant]) fixture_spills_note(constant, [self respondsToSelector:@selector(method)]);
static inline __attribute__((always_inline)) void action(NSObject *self, NSString *a) {
    ACTION(@"AXPress", fixturePerformPress)
    ACTION(@"AXCancel", fixturePerformCancel)
    ACTION(@"AXConfirm", fixturePerformConfirm)
    ACTION(@"AXDecrement", fixturePerformDecrement)
    ACTION(@"AXDelete", fixturePerformDelete)
    ACTION(@"AXIncrement", fixturePerformIncrement)
    ACTION(@"AXPick", fixturePerformPick)
    ACTION(@"AXRaise", fixturePerformRaise)
}
#undef ACTION

NSArray *fixture_spills_action_names(NSObject *self, SEL _cmd) {
    SUPER(self);
    (void)_cmd;
    if (!up.super_class) return nil;
    NSArray *inherited = ((NSArray *(*)(struct objc_super *, SEL))objc_msgSendSuper)(&up, @selector(accessibilityActionNames));
    if (!enter(self, @"actions")) return inherited;
    NSMutableArray *names = [NSMutableArray arrayWithArray:inherited ? inherited : [NSArray array]];
    NSArray *all = [NSArray arrayWithObjects:@"AXPress", @"AXCancel", @"AXPick", @"AXRaise", nil];
    for (NSString *a in all) action(self, a);
    return names;
}

void fixture_spills_note(NSString *action, BOOL known) { (void)action; (void)known; }
int main(void) { return 0; }
