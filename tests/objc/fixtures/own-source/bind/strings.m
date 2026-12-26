/* A send whose receiver's type depends on the type of a string literal. */
__attribute__((objc_root_class)) @interface Plain
- (void)reset;
@end
@interface Const : Plain
@end
void NAME(Plain *p, Const *c) { [_Generic("x", char *: p, const char *: c) reset]; }
