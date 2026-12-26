/* Fixture: a consumer of tests/objc/fixtures/table-provider.m's six NSWindow tabbing methods (10.12), sending each
 * as declared -- four to an NSWindow instance, two to the class -- and naming no provider symbol. KIND_CROSS sends
 * instead one instance member to the class and one class member to an instance; COMPUTED_SEL also registers a
 * selector named by its argument, outside any provider; CALL_REGISTER calls the provider's FixtureTabRegisterTable
 * with a table of its own; VIEW_A11Y sends instead the newer SDK's -setAccessibilityLabel: and -accessibilityLabel
 * (NSAccessibility protocol) to an NSButton, an NSControl. BRIDGE calls tests/objc/fixtures/bridge-provider.m's
 * FixtureBridge(cls) with FixtureBridgedView, an NSView, and FixtureBridgedCell, an NSActionCell, each implementing
 * -accessibilityRole: an objc_getClass literal and a +class result each, one of the four a tail jump from
 * bridgeCell; it sends no tabbing message. With BRIDGE, BRIDGE_COMPUTED adds FixtureBridge([c class]), c a send's
 * result; BRIDGE_UNKNOWN adds FixtureBridge(object_getClass(c)); BRIDGE_NOT_OWN adds NSButton; BRIDGE_OWN_MEMBER has
 * FixtureBridgedView implement -accessibilityIsIgnored too; BRIDGE_ANCESTOR_MEMBER adds FixtureBridgedSub, under a
 * FixtureBridgedBase : NSView implementing -accessibilityAttributeNames; BRIDGE_COLLIDE adds the same two classes with
 * no methods at all (a floor class may share FixtureBridgedBase's name); BRIDGE_ROOTLESS adds FixtureBridgedRoot, a
 * root class; BRIDGE_POINTER adds a call through a function pointer; BRIDGE_UNUSED makes no direct call at all (with
 * BRIDGE_POINTER, only that one); BRIDGE_CELL_LACKS leaves -accessibilityRole off FixtureBridgedCell, and
 * BRIDGE_VIEW_LACKS off FixtureBridgedView; BRIDGE_META adds
 * FixtureBridge(objc_getMetaClass("FixtureBridgedMeta")), BRIDGE_META_CLASS [that class], FixtureBridgedMeta an NSView
 * named nowhere else; BRIDGE_SUPERREF adds a tail jump with FixtureBridgedView's metaclass from a superref slot;
 * BRIDGE_NESTED adds FixtureBridgedNested, a subclass of FixtureBridgedView; BRIDGE_HELPER calls FixtureBridgeAdd
 * directly; BRIDGE_CLASS_OVERRIDE adds [FixtureBridgedOdd class], FixtureBridgedOdd an NSView implementing +class. Built for
 * x86_64 against the pinned 10.9 SDK (MRC); read as bytes, never executed. */
#import <AppKit/AppKit.h>
#include <objc/runtime.h>

@interface NSWindow (LaterTabbing)
- (NSString *)tabbingIdentifier;
- (void)setTabbingIdentifier:(NSString *)identifier;
- (NSInteger)tabbingMode;
- (void)setTabbingMode:(NSInteger)mode;
+ (BOOL)allowsAutomaticWindowTabbing;
+ (void)setAllowsAutomaticWindowTabbing:(BOOL)allow;
#ifdef KIND_CROSS
+ (NSInteger)tabbingMode;
- (BOOL)allowsAutomaticWindowTabbing;
#endif
@end

#ifdef VIEW_A11Y
@interface NSView (LaterAccessibility)
- (void)setAccessibilityLabel:(NSString *)label;
- (NSString *)accessibilityLabel;
@end
#endif

#ifdef BRIDGE
extern void FixtureBridge(Class cls);
@interface FixtureBridgedView : NSView
@end
@implementation FixtureBridgedView
#ifndef BRIDGE_VIEW_LACKS
- (id)accessibilityRole { return nil; }
#endif
#ifdef BRIDGE_OWN_MEMBER
- (BOOL)accessibilityIsIgnored { return NO; }
#endif
@end
@interface FixtureBridgedCell : NSActionCell
@end
@implementation FixtureBridgedCell
#ifndef BRIDGE_CELL_LACKS
- (id)accessibilityRole { return nil; }
#endif
@end
#if defined(BRIDGE_ANCESTOR_MEMBER) || defined(BRIDGE_COLLIDE)
@interface FixtureBridgedBase : NSView
@end
@implementation FixtureBridgedBase
#ifdef BRIDGE_ANCESTOR_MEMBER
- (NSArray *)accessibilityAttributeNames { return nil; }
#endif
@end
@interface FixtureBridgedSub : FixtureBridgedBase
@end
@implementation FixtureBridgedSub
#ifdef BRIDGE_ANCESTOR_MEMBER
- (id)accessibilityRole { return nil; }
#endif
@end
#endif
#ifdef BRIDGE_ROOTLESS
__attribute__((objc_root_class))
@interface FixtureBridgedRoot { Class isa; }
@end
@implementation FixtureBridgedRoot
- (id)accessibilityRole { return nil; }
@end
#endif
#if defined(BRIDGE_META) || defined(BRIDGE_META_CLASS)
@interface FixtureBridgedMeta : NSView
@end
@implementation FixtureBridgedMeta
- (id)accessibilityRole { return nil; }
@end
#endif
#ifdef BRIDGE_NESTED
@interface FixtureBridgedNested : FixtureBridgedView
@end
@implementation FixtureBridgedNested
@end
#endif
#ifdef BRIDGE_CLASS_OVERRIDE
@interface FixtureBridgedOdd : NSView
@end
@implementation FixtureBridgedOdd
+ (Class)class { return [NSView class]; }
- (id)accessibilityRole { return nil; }
@end
#endif
#ifdef BRIDGE_HELPER
extern void FixtureBridgeAdd(Class cls);
#endif
#ifdef BRIDGE_SUPERREF
__asm__(".section __DATA,__objc_superrefs,regular,no_dead_strip\n.p2align 3\nLfixture_bridge_metaref:\n"
        ".quad _OBJC_METACLASS_$_FixtureBridgedView\n.text\n.globl _fixtureBridgeMeta\n_fixtureBridgeMeta:\n"
        "movq Lfixture_bridge_metaref(%rip), %rdi\njmp _FixtureBridge\n");
#endif
#ifndef BRIDGE_UNUSED
__attribute__((noinline)) static void bridgeCell(void) { FixtureBridge(objc_getClass("FixtureBridgedCell")); }
#endif
#endif

#ifdef WEAK_APP
@interface FixtureWeakApp : NSObject <NSObject>
@end
@implementation FixtureWeakApp
@end
#endif

#ifdef CALL_REGISTER
typedef struct { const char *selector; const char *types; BOOL classMethod; IMP imp; } ConsumerTabMethod;
extern int FixtureTabRegisterTable(Class cls, const ConsumerTabMethod *table, size_t count, const char **detail);
static void consumerAdded(id self, SEL _cmd) { (void)self; (void)_cmd; }
static const ConsumerTabMethod consumerRows[] = { { "fixtureConsumerAdded", "v16@0:8", NO, (IMP)consumerAdded } };
#endif

int main(int argc, char **argv) {
    if (argc > 99) {
#if defined(BRIDGE) && !defined(BRIDGE_UNUSED)
        FixtureBridge(objc_getClass("FixtureBridgedView"));
        FixtureBridge([FixtureBridgedView class]);
        FixtureBridge([FixtureBridgedCell class]);
        bridgeCell();
#ifdef BRIDGE_COMPUTED
        FixtureBridge([[NSApplication sharedApplication] class]);
#endif
#ifdef BRIDGE_UNKNOWN
        FixtureBridge(object_getClass([NSApplication sharedApplication]));
#endif
#ifdef BRIDGE_NOT_OWN
        FixtureBridge(objc_getClass("NSButton"));
#endif
#if defined(BRIDGE_ANCESTOR_MEMBER) || defined(BRIDGE_COLLIDE)
        FixtureBridge(objc_getClass("FixtureBridgedSub"));
#endif
#ifdef BRIDGE_ROOTLESS
        FixtureBridge(objc_getClass("FixtureBridgedRoot"));
#endif
#ifdef BRIDGE_META
        FixtureBridge(objc_getMetaClass("FixtureBridgedMeta"));
#endif
#ifdef BRIDGE_META_CLASS
        FixtureBridge([objc_getMetaClass("FixtureBridgedMeta") class]);
#endif
#ifdef BRIDGE_NESTED
        FixtureBridge(objc_getClass("FixtureBridgedNested"));
#endif
#ifdef BRIDGE_CLASS_OVERRIDE
        FixtureBridge([FixtureBridgedOdd class]);
#endif
#endif
#ifdef BRIDGE_HELPER
        FixtureBridgeAdd(objc_getClass("FixtureBridgedView"));
#endif
#if defined(BRIDGE) && defined(BRIDGE_POINTER)
        {
            void (*volatile bridge)(Class) = FixtureBridge;
            bridge(objc_getClass("FixtureBridgedView"));
        }
#endif
#ifdef CALL_REGISTER
        const char *detail;
        if (FixtureTabRegisterTable(objc_getClass("NSWindow"), consumerRows, 1, &detail) != 1) return 3;
#endif
#ifdef COMPUTED_SEL
        if (sel_registerName(argv[1]) == NULL) return 2;
#endif
        NSWindow *w = [[NSApplication sharedApplication] keyWindow];
#if defined(VIEW_A11Y)
        NSButton *c = [w standardWindowButton:NSWindowCloseButton];
        [c setAccessibilityLabel:@"fixture"];
        return [c accessibilityLabel] != nil;
#elif defined(BRIDGE)
        return w != nil;
#elif defined(WEAK)
        return [w tabbingIdentifier] != nil && [w tabbingMode] == 0;
#elif defined(KIND_CROSS)
        return (int)[NSWindow tabbingMode] + [w allowsAutomaticWindowTabbing];
#else
        [w setTabbingIdentifier:@"fixture"];
        [w setTabbingMode:[w tabbingMode]];
        [NSWindow setAllowsAutomaticWindowTabbing:![NSWindow allowsAutomaticWindowTabbing]];
        return [w tabbingIdentifier] != nil;
#endif
    }
    return 0;
}
