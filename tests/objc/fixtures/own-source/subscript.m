#include "decls.h"
@interface Grid : A
- (Grid *)objectAtIndexedSubscript:(NSUInteger)i;
@end
int here;
void subscript(NSMutableArray *a, NSMutableDictionary *d, Grid *g, id k) {
    d[k];
    d[k] = k;
    (d)[k];
    (d[k]) = k;
    d[k][k];
    a[0] = a[1];
    g[0][1];
    k[0];
    [g me].any[k];
    d[k] ?: k;
    __builtin_choose_expr(1, d[k], 0) = k;
}
