#include "decls.h"
int here;
void forin_shared(NSArray *a, NSDictionary *d) {
    for (id o in a) for (id i in d) { use(i); }
}
