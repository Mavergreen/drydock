/* Fixture: an inline map from a .dSYM. Literal sel_registerName / objc_getClass producers, as in
 * guard-coverage.c. Built -O2 -flto=thin with other.c, linked by lld, its DWARF kept by dsymutil; read as
 * bytes, never executed. Each function is named by a Rust v0 symbol (asm label) in crate fixture,
 * disambiguator 1In:
 *   leaf      always inlined: one send of objectForKey:
 *   mid       always inlined: leaf, then a send of count; its unlikely call of fallback is laid out after
 *             outer's body, so each copy of mid has two ranges (DW_AT_ranges)
 *   outer     mid twice and leaf once inlined, and its own send of description
 *   alone     never inlined: the same send of objectForKey:
 *   fallback  never inlined
 *   both      inlined into host, and out of line too, since main calls it through a pointer: a send of copy
 *   host      both inlined, then a send of hash
 * and other.c's remote, where ThinLTO inlines leaf from this unit (DW_FORM_ref_addr to this unit's leaf).
 * Linked with -dead_strip, as rustc links, leaf and mid have no out-of-line copy.
 * -DGUARD makes leaf's send a guarded +objectForKey: to the NSString class, absent from the floor; -DEXTRA_SEND gives
 * it a second. -DIMPL names mid as <fixture::Dict>::mid, for type evidence. -DSUFFIX names outer with an LLVM suffix. */
#include <objc/runtime.h>
#include <objc/message.h>

typedef void *obj_t;

#define CLS(n) ((obj_t)objc_getClass(n))
#define SEL_(n) sel_registerName(n)
#define SEND0(r, s) ((obj_t (*)(obj_t, SEL))objc_msgSend)((r), SEL_(s))
#define SEND1(r, s, a) ((obj_t (*)(obj_t, SEL, obj_t))objc_msgSend)((r), SEL_(s), (a))
#define ASK(r, s, a) ((signed char (*)(obj_t, SEL, SEL))objc_msgSend)((r), SEL_(s), (a))
#define INL __attribute__((always_inline))
#define N __attribute__((noinline, used))

obj_t leaf(obj_t d) __asm__("__RNvCs1In_7fixture4leaf");
#ifdef IMPL
obj_t mid(obj_t d) __asm__("__RNvMCs1In_7fixtureNtB2_4Dict3mid");
#else
obj_t mid(obj_t d) __asm__("__RNvCs1In_7fixture3mid");
#endif
#ifdef SUFFIX
obj_t outer(obj_t d) __asm__("__RNvCs1In_7fixture5outer.llvm.1234");
#else
obj_t outer(obj_t d) __asm__("__RNvCs1In_7fixture5outer");
#endif
obj_t alone(obj_t d) __asm__("__RNvCs1In_7fixture5alone");
obj_t fallback(obj_t d) __asm__("__RNvCs1In_7fixture8fallback");
obj_t remote(obj_t d) __asm__("__RNvCs1In_7fixture6remote");
obj_t both(obj_t d) __asm__("__RNvCs1In_7fixture4both");
obj_t host(obj_t d) __asm__("__RNvCs1In_7fixture4host");

static obj_t volatile spare;
N obj_t fallback(obj_t d) { spare = d; return spare; }
#ifdef GUARD
INL inline obj_t leaf(obj_t d) {
    obj_t c = CLS("NSString");
    if (ASK(c, "respondsToSelector:", SEL_("objectForKey:"))) d = SEND1(c, "objectForKey:", d);
#ifdef EXTRA_SEND
    if (ASK(c, "respondsToSelector:", SEL_("objectForKey:"))) d = SEND1(c, "objectForKey:", d);
#endif
    return d;
}
#else
INL inline obj_t leaf(obj_t d) { return SEND1(d, "objectForKey:", CLS("NSString")); }
#endif
INL inline obj_t mid(obj_t d) {
    obj_t r = leaf(d);
    if (__builtin_expect(!r, 0)) r = fallback(d);
    return SEND0(r, "count");
}
N obj_t outer(obj_t d) { return SEND0(leaf(mid(mid(d))), "description"); }
INL obj_t both(obj_t d) { return SEND0(d, "copy"); }
N obj_t host(obj_t d) { return SEND0(both(d), "hash"); }
static obj_t (*volatile both_ref)(obj_t) = both;
N obj_t alone(obj_t d) { return SEND1(d, "objectForKey:", CLS("NSString")); }

int main(int argc, char **argv) {
    (void)argv;
    if (argc > 99) return (int)(long)outer(alone(remote(host(both_ref(0)))));
    return 0;
}
