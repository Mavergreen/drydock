#include "decls.h"
@protocol Listed
@property (readonly) NSArray *listed;
@end
@protocol Tagged
- (NSMutableArray *)tags;
@end
@interface H : A
+ (H *)first;
@property (assign) NSMutableArray *items;
@property (assign) NSArray *parts;
@property (assign) NSDictionary *map;
@property (assign) NSArray *tags;
@property (assign) id thing;
- (NSArray *)list;
- (instancetype)same;
@end
@interface H (Parts)
- (NSMutableArray *)parts;
@end
@interface H2 : H <Tagged>
- (NSArray *)items;
- (NSMutableArray *)list;
@end
int here;
void subscript_property(H *h, H2 *g, id<Listed> p, id k) {
    h.items[0];
    h.items[0] = k;
    g.items[0];
    h.parts[0];
    h.list[0];
    g.list[0];
    H.first.items[0];
    p.listed[0];
    h.map[k][0];
    h.thing[0];
    h.same.items[0];
    ((NSArray *)h.thing)[0];
    (h.items)[0];
    g.tags[0];
}
@implementation H2
- (NSArray *)items { return super.items[0]; }
- (NSMutableArray *)list { return self.map[@"list"]; }
@end
