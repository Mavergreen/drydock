/* Legal casts and tests under which a receiver isn't of the class its source gives it. */
#include "close.h"
Class objc_getClass(const char *);
#ifdef PROXY
__attribute__((objc_root_class)) @interface NSProxy
+ (instancetype)alloc;
@end
@interface Stand : NSProxy
@end
@implementation Stand
@end
void proxy_as_view(void) {
    NSView *v = (NSView *)(id)[Stand alloc];
    [v display];
}
#elif defined CLASS
BOOL class_as_object(void) { return [(NSObject *)objc_getClass("NSString") respondsToSelector:@selector(length)]; }
#else
NSUInteger tested_for_another_class(NSView *v) {
    if ([v isKindOfClass:objc_getClass("NSString")]) return [v hash];
    return 0;
}
#endif
