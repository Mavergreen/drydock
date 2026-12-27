/* Sends that their own source must not close. */
#include "close.h"
@interface Owner : NSObject
@property (assign) NSDictionary *map;
@property (assign) BOOL more;
@end
Owner *owner(void);
NSArray *list(void);
id nested_subscript(NSDictionary *d, id x, id y) { return d[x][y]; }
void shared_brace(NSArray *a, NSDictionary *d) {
    for (id o in a) for (id i in d) { use(i); }
}
void do_while(NSArray *a, NSDictionary *d, Owner *n) {
    for (id o in a) do { for (id i in d) { use(i); } } while (n.more);
}
id subscript_of_call(void) { return list()[0]; }
id subscript_of_property_of_call(id k) { return owner().map[k]; }
NSUInteger id_receiver(id o) { return [o length]; }
@protocol Counted
- (NSUInteger)count;
@end
NSUInteger protocol_receiver(id<Counted> o) { return [o count]; }
id objc_msgSend(id, SEL, ...);
NSString *variable_selector(NSString *s, SEL which) { return ((NSString *(*)(NSString *, SEL))objc_msgSend)(s, which); }
@protocol Styled
- (void)applyStyle;
@end
@interface Panel : NSView <Styled>
@end
@implementation Panel
- (void)applyStyle { use(self); }
@end
/* A Panel, whose -applyStyle an NSView lacks. */
void method_of_its_protocol(NSView<Styled> *v) { [v applyStyle]; }
void method_of_its_class(NSView<Styled> *v) { [v display]; }
