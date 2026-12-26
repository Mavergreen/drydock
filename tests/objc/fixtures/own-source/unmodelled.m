#include "decls.h"
int here;
void unmodelled(NSArray *a, NSDictionary *d) {
    d[@"a"][@"b"];
    for (id e in a) [e description];
}
