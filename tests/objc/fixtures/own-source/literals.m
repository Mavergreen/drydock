#include "decls.h"
typedef enum : NSInteger { Fixed } Kind;
typedef struct __attribute__((objc_boxable)) { int x; } Box;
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
