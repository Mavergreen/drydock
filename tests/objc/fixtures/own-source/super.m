#include "decls.h"
@interface S : A
@end
int here;
@implementation S
- (NSString *)description {
    super.n = super.n;
    [ /**/ super me];
    return [super description];
}
+ (Class)class {
    super.shared;
    return [super class];
}
@end
