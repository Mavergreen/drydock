#include "decls.h"
@protocol Sections
- (NSMutableArray *)objectAtIndexedSubscript:(NSUInteger)i;
@end
@protocol SubSections <Sections>
@end
@interface Kin : A
- (Kin *)self;
- (Kin *)selfish;
- (Kin *)objectAtIndexedSubscript:(NSUInteger)i;
@end
@interface Kin2 : Kin
@end
@interface Box<T : Kin *> : A
@property (assign) T item;
- (T)objectAtIndexedSubscript:(NSUInteger)i;
@end
int here;
void subscript_id(id x, id k, A *a, id<SubSections> p, Kin2 *r, Box<Kin2 *> *b) {
    x[0][1];
    x[k][1];
    ((id)a)[0][0];
    a.any[0][0];
    for (id e in x[0]) { use(e); }
    p[0][1];
    for (id e in p[0]) { use(e); }
    for (id e in r.self) { use(e); }
    for (id e in r.selfish) { use(e); }
    for (id e in b.item) { use(e); }
    b[0][0][1];
}
