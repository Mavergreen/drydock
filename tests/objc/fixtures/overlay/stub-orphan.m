/* stub-orphan.m -- DrydockNope.framework (-DNOPE), a library neither the floor nor an overlay has, and an image that
 * loads it (tests/objc/lib/objc_overlay.sh). MRC. Never executed. */
#import <Foundation/Foundation.h>

@interface NopeCard : NSObject
- (void)nope;
@end
#ifdef NOPE
@implementation NopeCard
- (void)nope {}
@end
#else
@interface OrphanCard : NopeCard
@end
@implementation OrphanCard
- (void)orphan {}
@end
#endif
