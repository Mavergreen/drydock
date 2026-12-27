#include "decls.h"
void drain(const void *);
int more(void);
void use(id);
#pragma clang attribute push(__attribute__((cleanup(drain))), apply_to = variable(is_local))
int here;
void forin_cleanup_pragma(NSArray *a, NSArray *s) {
    for (id o in a) { id t = o; use(t); }
    for (id o in a) ;
    for (id o in a) [s count];
}
#pragma clang attribute pop
void after(NSArray *a) { for (id o in a) { } }
