/* A unit compiled with ARC. */
#include "close.h"
@interface Keeper : NSObject { NSString *_kept; }
@end
@implementation Keeper
- (NSUInteger)keep:(NSString *)s {
    _kept = s;
    return [_kept length];
}
@end
