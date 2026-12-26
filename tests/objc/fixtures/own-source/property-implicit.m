#include "decls.h"
int here;
void property_implicit(A *a) {
    a.level;
    a.level = 1;
    a.level += 2;
    --a.level;
}
