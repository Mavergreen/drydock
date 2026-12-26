#include "decls.h"
typedef enum : NSInteger { Fixed } Kind;
typedef struct __attribute__((objc_boxable)) { int x; } Box;
@interface Typed : A
@property int k;
@property __typeof__((NSInteger)0) tn;
- (int)m;
@end
@interface Retyped : Typed
- (NSInteger)k;
- (NSInteger)m;
@end
int here;
void literals(A *a, const char *s, Kind k, Box b) {
    (void)@[a];
    (void)@{@1: a};
    (void)@YES;
    (void)@'c';
    (void)@-1;
    (void)@1.5;
    (void)@(a.n);
    (void)@(a.level);
    (void)@(k);
    (void)@(s);
    (void)@(b);
    (void)@(1u);
    (void)@"none";
}
void sugared(A *a, Typed *p, Retyped *q, NSUInteger v, NSInteger *x) {
    __auto_type w = v; (void)@(w);
    const __auto_type z = x[1]; (void)@(z);
    __typeof__(a.on) o = 0; (void)@(o);
    (void)@((__typeof__(x[0]))3);
    (void)@(p.tn);
    (void)@(p.k);
    (void)@(q.k);
    (void)@(p.m);
    (void)@(q.m);
}
