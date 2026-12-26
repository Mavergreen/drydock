#include "decls.h"
id objc_msgSend(id, SEL, ...);
struct objc_super;
id objc_msgSendSuper(struct objc_super *, SEL, ...);
typedef id (*Send)(id, SEL, id);
@interface M : A { @public NSDictionary *iv; }
@property (assign) NSDictionary *map;
@end
extern M *m;
static __attribute__((always_inline, nodebug)) M *Get(id p, id k) {
    use([p objectForKeyedSubscript:k]);
    return m;
}
typedef M *(*SendM)(id, SEL, id);
NSDictionary *Plain(void);
int here;
void subscript_call(id p, id k, id j, Send s, SendM t) {
    Plain()[j];
    Get(p, k).map[j];
    Get(p, k)->iv[j];
    t(p, @selector(objectForKeyedSubscript:), k).map[j];
    s(p, @selector(objectForKeyedSubscript:), k)[0][j];
    m.map[Plain()];
}
