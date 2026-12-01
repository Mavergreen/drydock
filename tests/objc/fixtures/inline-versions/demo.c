/* Fixture: crate demo's own code (app.c), built once per version with DIS its disambiguator. -DGUARD makes helper's
 * send a guarded +objectForKey: to the NSString class, absent from the floor. */
#include <objc/runtime.h>
#include <objc/message.h>
#define S2(x) #x
#define S(x) S2(x)
typedef void *obj_t;
#define SEND1(r, s, a) ((obj_t (*)(obj_t, SEL, obj_t))objc_msgSend)((r), sel_registerName(s), (a))
#define ASK(r, s, a) ((signed char (*)(obj_t, SEL, SEL))objc_msgSend)((r), sel_registerName(s), (a))
obj_t helper(obj_t d) __asm__("__RNvCs" S(DIS) "_4demo6helper");   /* demo::helper */
long keep(void) __asm__("__RNvCs" S(DIS) "_4demo4keep");             /* demo::keep */
__attribute__((always_inline)) inline obj_t helper(obj_t d) {
    obj_t c = (obj_t)objc_getClass("NSString");
#ifdef GUARD
    if (ASK(c, "respondsToSelector:", sel_registerName("objectForKey:"))) d = SEND1(c, "objectForKey:", d);
    return d;
#else
    return SEND1(d, "objectForKey:", c);
#endif
}
__attribute__((noinline, used)) long keep(void) { return 1; }
