/* A global function and a static one that identical-code folding merges, each sending to its own class. */
__attribute__((objc_root_class)) @interface A
- (int)n;
@end
__attribute__((objc_root_class)) @interface B
- (int)n;
@end
@implementation A
- (int)n { return 1; }
@end
@implementation B
- (int)n { return 2; }
@end
__attribute__((noinline, optnone)) int sink(int x) { return x ^ 5; }
__attribute__((noinline)) int fa(A *a) { return [a n] + sink(3); }
__attribute__((noinline)) static int sb(B *b) { return [b n] + sink(3); }
int both(A *a, B *b) { return fa(a) + sb(b) * 2; }
