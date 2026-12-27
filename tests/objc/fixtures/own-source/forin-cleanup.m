#include "decls.h"
void drain(const void *);
int more(void);
#define CLEAN __attribute__((cleanup(drain)))
int cleanup(id);
@interface NSArray (Tidy)
- (void)cleanup;
@end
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
    for (id o in a) { [s cleanup]; }
    for (id o in a) { cleanup(o); }
    for (id o in a) { __attribute__((unused)) int n = cleanup(o); }
    for (id o in a) { __attribute((cleanup(drain))) id t = o; }
    for (id o in a) { __attribute__((unused, __cleanup__ (drain))) id t = o; }
    for (id o in a) { [[gnu::cleanup(drain)]] id t = o; }
    for (id o in a) { [[__gnu__::__cleanup__(drain)]] id t = o; }
    for (id o in a) { <:<:gnu::cleanup(drain):>:> id t = o; }
    for (id o in a) for (CLEAN id t = o; more(); ) use(t);
    for (id o in a) switch (more()) { case 1: { CLEAN id t = o; [s count]; } }
    for (id o in a) if (more()) { CLEAN id t = o; } else { CLEAN id u = o; }
    for (id o in a) do { CLEAN id t = o; } while (more());
    for (id o in a) if (more()) for (CLEAN id t = o; more(); ) [s count];
    for (id o in a) while (more()) { CLEAN id t = o; }
    for (id o in a) if (more()) { if (more()) { CLEAN id t = o; } use(o); }
    for (id o in a) for (id p in s) { CLEAN id t = p; }
}
