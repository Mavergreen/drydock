/* A direct method that sends its own selector to another class: inlined, its send keeps its place only with inline line tables. */
__attribute__((objc_root_class)) @interface Inner
- (void)reset;
@end
__attribute__((objc_root_class)) @interface Outer { Inner *_inner; }
- (void)reset __attribute__((objc_direct));
@end
@implementation Inner
- (void)reset { __builtin_trap(); }
@end
@implementation Outer
- (void)reset { [_inner reset]; }
@end
void NAME(Outer *o) {
  [o reset];
}
