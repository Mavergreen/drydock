#include "decls.h"
id objc_msgSend(id, SEL, ...);
struct objc_super;
id objc_msgSendSuper(struct objc_super *, SEL, ...);
typedef id (*Send)(id, SEL);
int here;
void runtime(A *a, id x, NSString *s, struct objc_super *up) {
    ((Send)objc_msgSend)(a, @selector(me));
    objc_msgSend(x, @selector(setLevel:), 1);
    objc_msgSend(@[s], @selector(count));
    objc_msgSend(a.next, @selector(me));
    objc_msgSendSuper(up, @selector(me));
    ((Send)objc_msgSend)(a, (@selector((setLevel:))));
}
