#include "decls.h"
id objc_msgSend(id, SEL, ...);
struct objc_super;
id objc_msgSendSuper(struct objc_super *, SEL, ...);
typedef id (*Send)(id, SEL);
@interface A (Sender)
+ (Send)sender;
@end
int here;
void call_of_value(id x, SEL s) {
    [A sender](x, s);
}
