#include "direct.h"
int here;
void direct_calls(D *d, Sub *s, id k) {
    [d one];
    [D two];
    [d three];
    d.p = d.p;
    d.q;
    D.cp;
    d.one;
    d[k];
    [s one];
    s.p;
    [d list][0];
    ([d list])[0];
}
__attribute__((objc_direct_members)) @implementation D (Sent)
+ (D *)one { return 0; }
- (D *)hidden { return 0; }
@end
@implementation Sub
- (id)subscripted { return [self hidden]; }
@end
void sent_calls(D *d) {
    [d old];
    [D one];
    d.sent;
    D.direct;
    [d me];
    [d pragged];
}
