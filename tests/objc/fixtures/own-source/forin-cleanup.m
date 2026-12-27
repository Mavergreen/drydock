#include "decls.h"
void drain(const void *);
int more(void);
#define CLEAN __attribute__((cleanup(drain)))
int here;
void forin_cleanup(NSArray *a, NSArray *s) {
    for (id o in a) { CLEAN id t = o; }
    for (__attribute__((__cleanup__(drain))) id o in a) { [s count]; }
    for (CLEAN id o in a) ;
    for (CLEAN id o in a) [s count];
    for (id o in a) { for (id p in s) { CLEAN id t = p; } }
    for (id o in a) { for (id p in s) { } CLEAN id t = o; }
    for (id o in a) if (more()) { CLEAN id t = o; [s count]; }
    { CLEAN id t = a; for (id o in a) { } }
}
