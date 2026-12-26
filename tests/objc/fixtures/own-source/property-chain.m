#include "decls.h"
@interface B : A
- (NSString *)next;
@end
int here;
void property_chain(A *a, B *b) {
    a.next.next.me.n;
    A.shared.next;
    b.next.length;
    [a.next description];
}
