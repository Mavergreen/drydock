#include "decls.h"
int here;
void forin_loose(NSArray *a, NSDictionary *d, A *k) {
    for (id o in a) use(o);
    for (id o in a) [o description];
    for (id o in a) if (k.on) { [o description]; } else k.n = 1;
    for (id o in a) @autoreleasepool { [k me]; }
    for (id o in a) while (k.on) for (id i in d) use(i);
    for (id o in a) ^{ for (id i in d) { [k me]; } }();
}
