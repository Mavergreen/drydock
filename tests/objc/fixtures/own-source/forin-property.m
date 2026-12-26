#include "decls.h"
@interface F : A
@property (assign) NSArray *items;
- (NSArray *)list;
@end
@interface F2 : F
- (NSDictionary *)items;
- (NSDictionary *)list;
@end
int here;
void forin_property(F *f, F2 *g, NSDictionary *d) {
    for (id o in f.items) { use(o); }
    for (id o in g.items) { use(o); }
    for (id o in g.list) { use(o); }
    for (id o in d[f]) { use(o); }
    for (id o in (f.items)) { use(o); }
}
