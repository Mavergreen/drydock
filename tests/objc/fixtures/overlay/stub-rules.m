/* stub-rules.m -- one small overlay image per -D (tests/objc/objc-overlay-facts-test.sh). MRC. Never executed. */
#import <AppKit/AppKit.h>

#define CLASS(name, super) @interface name : super @end @implementation name
#define ROOTCLASS(name) __attribute__((objc_root_class)) @interface name @end @implementation name

#ifdef RENAMED          /* linked with -alias, so it exports NAME as well, for a class the runtime calls PREFIX_NAME */
#define PASTE_(p, n) p##_##n
#define PASTE(p, n) PASTE_(p, n)
CLASS(PASTE(PREFIX, RENAMED), NSObject)
- (void)renamed {}
@end
#endif

#ifdef USES_BAR
@interface DrydockBar : NSObject
@end
CLASS(UsesBar, DrydockBar)
- (void)usesBar {}
@end
@implementation DrydockBar (OnBar)
- (void)onBar {}
@end
#endif

#ifdef USES_VIEW
CLASS(UsesView, NSView)
- (void)usesView {}
@end
@implementation NSView (OnView)
- (void)onView {}
@end
#endif

#ifdef MOCK
@interface NopeCard : NSObject
@end
CLASS(MockCard, NopeCard)
- (void)mock {}
- (id)description { return nil; }
@end
CLASS(MockKid, MockCard)
- (void)mockKid {}
@end
@implementation NopeCard (OnNope)
- (void)onNope {}
@end
@implementation MockCard (OnMock)
- (void)onMock {}
@end
CLASS(MockFree, NSObject)
- (void)mockFree {}
@end
#endif

#ifdef ROOT
ROOTCLASS(DrydockRoot)
+ (void)rootOnly {}
#ifdef ROOT_SOME
- (Class)class { return 0; }
#endif
@end
#ifdef ROOT_KID
CLASS(DrydockRootKid, DrydockRoot)
@end
#endif
#endif

#ifdef OWN
CLASS(DrydockOwn, NSObject)
- (void)once {}
- (void)twice {}
- (void)thrice {}
- (void)away {}
- (id)description { return nil; }
@end
@implementation DrydockOwn (One)
- (void)twice {}
@end
@implementation DrydockOwn (Two)
- (void)both {}
- (void)thrice {}
@end
@implementation DrydockOwn (Three)
- (void)both {}
- (void)thrice {}
@end
CLASS(DrydockOwnKid, DrydockOwn)
@end
@implementation NSString (DrydockFloor)
- (NSUInteger)length { return 0; }
- (id)_web_decodeHostName { return self; }
@end
#endif

#ifdef AWAY
@interface DrydockOwn : NSObject
@end
@implementation DrydockOwn (Away)
- (void)away {}
@end
#endif

#ifdef FLOOR_ROOT
@implementation NSString (DrydockFloorRoot)
- (id)description { return nil; }
@end
#endif

#ifdef NONLAZY
CLASS(DrydockLoad, NSObject)
+ (void)load {}
@end
@implementation NSObject (DrydockLoadCat)
+ (void)load {}
@end
#endif

#ifdef TWICE
CLASS(DrydockTwice, NSObject)
- (void)twiceA {}
- (id)twiceB { return nil; }
@end
#endif

#ifdef TWINS
CLASS(DrydockTwinA, NSObject)
@end
CLASS(DrydockTwinB, NSObject)
@end
#endif

#ifdef GHOST            /* DrydockGhost's image has a floor image's install name, but the floor's has no such class */
CLASS(DrydockGhost, NSObject)
@end
#endif
#ifdef USES_GHOST
@interface DrydockGhost : NSObject
@end
#ifdef GHOST_CATEGORY
@implementation DrydockGhost (OnGhost)
- (void)onGhost {}
@end
#else
CLASS(UsesGhost, DrydockGhost)
@end
#endif
#endif
