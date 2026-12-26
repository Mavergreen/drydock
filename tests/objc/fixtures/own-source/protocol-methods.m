#include "decls.h"
@protocol Far;
@protocol Root
- (void)root;
@end
@protocol Own <Root, Far>
- (id)take:(id)a and:(id)b;
+ (id)make;
@property (getter=isLit, setter=light:) BOOL lit;
@optional
- (void)maybe;
@property (readonly) int count;
@required
- (void)again;
@end
@protocol Cast
@property (class, readonly) int total;
@end
@protocol Unused <Root>
- (void)unused;
@end
int here;
void protocol_methods(id<Own> p, id x) {
    [p maybe];
    [(id<Cast, Loud>)x shout];
}
