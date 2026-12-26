/* Sends whose receivers the binary gives by itself, each declared as its own class or an ancestor. */
#include "close.h"
@interface AgreeView : NSView
- (AgreeView *)deeper;
@end
@implementation AgreeView
- (AgreeView *)deeper { return self; }
@end
void subclass_as_ancestor(void) {
    NSView *v = [[AgreeView alloc] init];
    [v display];
}
void own_chain(void) { [[[AgreeView alloc] init] deeper]; }
BOOL class_receiver(void) { return [NSString respondsToSelector:@selector(string)]; }
NSUInteger strings(void) {
    NSString *s = [NSString string];
    NSObject *o = [NSString string];
    return [s length] + [[s lowercaseString] length] + [o hash];
}
NSUInteger collections(NSString *k) {
    NSArray *a = [NSArray array];
    NSDictionary *d = [NSDictionary dictionary];
    use(d[k]);
    for (id o in a) { use(o); }
    return [a count] + d.count;
}
