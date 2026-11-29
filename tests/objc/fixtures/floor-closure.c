/* Fixture: sends whose floor credit depends on which images the artifact loads (src/objc/reference.c,
 * the artifact's floor closure). The same code is linked against different stub libraries; only their
 * install names matter, since the analyzer reads load commands and never the stubs themselves.
 * Read as bytes, never executed. */
#include <objc/runtime.h>
#include <objc/message.h>

typedef void *obj_t;
extern obj_t objc_alloc(obj_t cls);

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

/* A class no capture row or SDK declares; one only an image whose methods were not captured defines; one only the floor SDK declares. */
N obj_t outside_class(void) { return SEND0(CLS("MGNowhere"), "new"); }
N obj_t unmeasured_class(void) { return SEND0(CLS("MGLoadedOnly"), "ping"); }
N obj_t sdk_only_class(void) { return SEND0(CLS("MGSdkOnly"), "new"); }

/* A selector a "+alloc" cluster probe lists below NSString, which only a category in another image implements. */
N obj_t cluster_category(void) { return SEND0(objc_alloc(CLS("NSString")), "mgClusterProbe"); }

/* A root selector sent to a receiver of unknown class. */
N obj_t root_unknown(obj_t x) { return SEND0(x, "description"); }

int main(void) {
    return category_string() && duplicate_class() && loaded_category() && override_category() && outside_class() && unmeasured_class() &&
           sdk_only_class() && cluster_category() && root_unknown(0);
}
