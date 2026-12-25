/* stub-legacy.m -- the image stub-webkit.m's WebKit re-exports (tests/objc/lib/objc_overlay.sh). MRC. Never executed. */
#import <Foundation/Foundation.h>

@interface WebLegacyThing : NSObject
- (void)legacy;
@end
@implementation WebLegacyThing
- (void)legacy {}
@end

@interface NSAttributedString (WKDupLegacy)
- (id)_wk_dup;
@end
@implementation NSAttributedString (WKDupLegacy)
- (id)_wk_dup { return self; }
@end
