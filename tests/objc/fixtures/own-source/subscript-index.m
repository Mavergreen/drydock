#include "decls.h"
typedef enum : unsigned char { First } Index;
@interface Counted : A
@property int k;
@property (assign) NSString *key;
@end
@interface Recounted : Counted
- (NSInteger)k;
@end
int here;
void subscript_index(NSArray *a, NSDictionary *d, Index e, BOOL b, char c, Class m, Counted *p, Recounted *q) {
    a[e];
    a[b];
    a[c];
    a[-1L];
    d[@"k"];
    d[m];
    d[p];
    a[p.k];
    a[q.k];
    a[p.level];
    d[p.key];
    d[d[p]];
    a[[a count]];
}
