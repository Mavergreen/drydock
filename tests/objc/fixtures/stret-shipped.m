/* Fixture: a shipped image's own fixtureFrame, returning an object in a register, read after the artifact's code
 * (src/objc/main.c "The shipped closure"). bridge-spills.m's struct-returning send of fixtureFrame was bounded by the
 * artifact's 32-byte rect alone, so that send is cannot-measure (src/objc/reference.c objc_rely_selector_result).
 * Never run. */
__attribute__((objc_root_class))
@interface FixtureStretShipped
- (id)fixtureFrame;
@end

@implementation FixtureStretShipped
- (id)fixtureFrame { return self; }
@end
