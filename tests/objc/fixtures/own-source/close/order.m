/* Sends that a more exact rule closes to a subclass of the class their source declares. */
#include "close.h"
Class objc_getClass(const char *);
@interface NSObject (Hidden)
- (NSUInteger)length;
- (NSObject *)thing;
@end
NSUInteger downcast(NSObject *o) {
    if ([o isKindOfClass:objc_getClass("NSString")]) return [o length];
    return 0;
}
/* The names of Rust functions: a position record names no other. */
NSUInteger placed(NSObject *o) __asm__("__RNvCs1234_7fixture6placed");
NSUInteger placed(NSObject *o) { return [[o thing] length]; }
