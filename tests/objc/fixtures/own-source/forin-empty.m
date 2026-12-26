#include "decls.h"
int here;
void forin_empty(NSArray *a, NSDictionary *d) {
    for (id o in a) ;
    for (id o in a) { }
    for (id o in a) for (id i in d) ;
}
