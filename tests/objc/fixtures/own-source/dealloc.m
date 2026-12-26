#include "decls.h"
@interface Dealloc : A
@end
int here;
@implementation Dealloc
- (void)dealloc {
    [self.next description];
}
@end
