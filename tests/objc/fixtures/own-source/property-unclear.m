#include "decls.h"
int here;
void property_unclear(A *a) {
    __builtin_choose_expr(1, a.n, 0) = 1;
    __builtin_choose_expr(1, a.level, 0) = 1;
}
