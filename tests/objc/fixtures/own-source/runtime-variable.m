#include "decls.h"
id objc_msgSend(id, SEL, ...);
struct objc_super;
id objc_msgSendSuper(struct objc_super *, SEL, ...);
typedef id (*Send)(id, SEL);
int here;
void runtime_variable(A *a, SEL s) {
    ((Send)objc_msgSend)(a, s);
}
