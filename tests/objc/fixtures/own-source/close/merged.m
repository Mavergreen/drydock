/* Two sends that the compiler makes into one call. */
#include "close.h"
@interface NSData : NSObject
- (NSUInteger)length;
@end
#define LENGTH(c, s, d) ((c) ? [(s) length] : [(d) length])
NSUInteger two_lines(int c, NSString *s, NSData *d) {
    if (c)
        return [s length];
    return [d length];
}
NSUInteger one_macro(int c, NSString *s, NSData *d) { return LENGTH(c, s, d); }
void before(int);
void column_alone(int c, NSString *s) {
    if (c == 1) { before(1); [s lowercaseString]; }
    else if (c == 2) { before(3);
        [s lowercaseString]; }
}
