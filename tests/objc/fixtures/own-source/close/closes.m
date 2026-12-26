/* Sends that their own source closes. */
#include "close.h"
@interface MyView : NSView { NSString *_name; }
@property (assign) NSString *title;
@property (assign) NSArray *names;
@end
@implementation MyView
@synthesize title = _title, names = _names;
- (NSUInteger)lengths:(NSString *)param {
    return [_name length] + [param length] + [self.title length];
}
- (void)eachName {
    for (NSString *s in self.names) { use([s lowercaseString]); }
}
@end
@interface NSString (Mine)
- (NSUInteger)twice;
@end
@implementation NSString (Mine)
- (NSUInteger)twice { return [self length] * 2; }
@end
NSUInteger subscript_and_forin(NSDictionary *d, NSArray *a, id k) {
    NSUInteger n = [(NSString *)d[k] length];
    for (NSString *s in a) { n += [s length]; }
    return n;
}
void unbraced_loop(NSArray *a) {
    for (NSString *s in a) [s lowercaseString];
}
static NSUInteger inlined(NSArray *a) { return [a count]; }
NSUInteger inlines(MyView *v, NSArray *a) { use(v); return inlined(a) + 1; }
BOOL later(NSString *s) { return [s containsString:s]; }
BOOL guarded(NSString *s) {
    if ([s respondsToSelector:@selector(containsString:)]) return [s containsString:s];
    return 0;
}
/* The source's word for NSObject, and for a class it declares anew, is no fact of 10.9. */
@interface NSObject (Hidden)
- (NSUInteger)length;
@end
NSUInteger superclass_receiver(NSObject *o) { return [o length]; }
@interface NSColor : NSObject
- (void)drydockNewer;
@end
void redeclared(NSColor *c) { [c drydockNewer]; }
