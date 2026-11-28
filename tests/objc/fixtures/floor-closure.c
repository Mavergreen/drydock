/* Fixture: sends whose floor credit depends on which images the artifact loads (src/objc/reference.c,
 * the artifact's floor closure). The same code is linked against different stub libraries; only their
 * install names matter, since the analyzer reads load commands and never the stubs themselves.
 * Read as bytes, never executed. */
#include <objc/runtime.h>
#include <objc/message.h>

typedef void *obj_t;

#define CLS(n) ((obj_t)objc_getClass(n))
#define SEL_(n) sel_registerName(n)
#define SEND0(r, s) ((obj_t (*)(obj_t, SEL))objc_msgSend)((r), SEL_(s))
#define SEND1(r, s, a) ((obj_t (*)(obj_t, SEL, void *))objc_msgSend)((r), SEL_(s), (void *)(a))
#define N __attribute__((noinline, used))

static inline __attribute__((always_inline)) obj_t string(void) { return SEND1(CLS("NSString"), "stringWithUTF8String:", ""); }

/* A method a category in another image puts on a Foundation class. */
N obj_t category_string(void) { obj_t s = string(); return SEND1(s, "containsString:", s); }
/* A class two images define. */
N obj_t duplicate_class(void) { return SEND0(CLS("MGDup"), "dupPing"); }
/* A category a dependency of a required image puts on a required class (Backup's on NSDate, 10.9.5). */
N obj_t loaded_category(void) { return SEND0(CLS("NSDate"), "midnightJan1st1904_BU"); }

/* A category an overridden framework (Security) puts on a Foundation class. */
N obj_t override_category(void) { obj_t s = string(); return SEND0(s, "mgSecurityProbe"); }

int main(void) { return category_string() && duplicate_class() && loaded_category() && override_category(); }
