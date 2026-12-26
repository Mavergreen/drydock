#include "decls.h"
int here;
void forin_continue(NSArray *a, A *k) {
    for (id o in a) {
        if (k.on) continue;
        if (k.n) break;
        [o description];
    }
    [k me];
    use(a);
}
