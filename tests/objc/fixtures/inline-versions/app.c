/* Fixture: one path inlined from two versions of one crate. demo.c, built once per version (demo 1.0.0 under
 * disambiguator 1V1, 2.0.0 under 2V2), defines demo::helper, always inlined, with a send of objectForKey:, and
 * demo::keep, never inlined, so each version has a symbol its debug map ties to it. Under ThinLTO and -dead_strip,
 * helper has no out-of-line copy; app crate 7Ab:
 *   one   helper 1.0.0 inlined
 *   two   helper 2.0.0 inlined
 *   both  helper 1.0.0 then helper 2.0.0 inlined: two copies along one chain of paths
 * Read as bytes, never executed. */
typedef void *obj_t;

obj_t helper_v1(obj_t d) __asm__("__RNvCs1V1_4demo6helper");
obj_t helper_v2(obj_t d) __asm__("__RNvCs2V2_4demo6helper");
long keep_v1(void) __asm__("__RNvCs1V1_4demo4keep");
long keep_v2(void) __asm__("__RNvCs2V2_4demo4keep");
obj_t one(obj_t d) __asm__("__RNvCs7Ab_3app3one");
obj_t two(obj_t d) __asm__("__RNvCs7Ab_3app3two");
obj_t both(obj_t d) __asm__("__RNvCs7Ab_3app4both");

#define N __attribute__((noinline, used))
N obj_t one(obj_t d) { return helper_v1(d); }
N obj_t two(obj_t d) { return helper_v2(d); }
N obj_t both(obj_t d) { return helper_v2(helper_v1(d)); }

int main(int argc, char **argv) {
    (void)argv;
    if (argc > 99) return (int)(long)one(two(both(0))) + (int)(keep_v1() + keep_v2());
    return 0;
}
