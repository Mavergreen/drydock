#include "decls.h"
@protocol Base
- (void)based;
@end
@protocol Styled <Base>
- (void)applyStyle;
+ (void)own;
@property (readonly) NSArray *list;
- (id)objectForKeyedSubscript:(id)k;
@end
@protocol Deep
- (void)deep;
@end
@protocol Taken <Deep>
- (void)taken;
@end
@interface Top : NSObject <Taken>
- (void)own;
@end
@interface V : Top
+ (void)applyStyle;
@end
@interface V (Cat) <Loud>
- (void)fromCategory;
@end
@interface V ()
- (void)fromExtension;
@end
@interface Taker<T> : NSObject
@end
@interface Argued : Taker<id<Styled>> <Quiet>
@end
typedef V<Styled> SV;
int here;
void qualified(V<Styled> *v, __kindof V<Styled> *k, SV *t, id o, Argued<Styled> *g, NSArray<Styled> *a) {
    [v applyStyle]; [v based]; [k applyStyle]; [t applyStyle]; [g applyStyle]; [g hush];
    v.list; v[o];
    [v own]; [v taken]; [v deep]; [v shout]; [k own]; [t own];
    [v fromCategory]; [v fromExtension]; [v description];
    [SV applyStyle]; [V applyStyle];
    for (id e in a) { }
}
