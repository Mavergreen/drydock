/* Direct methods without debug information: inlined, their own sends have the place of the call. */
#include "close.h"
@interface Cell : NSObject
- (NSString *)title;
- (id)objectAtIndexedSubscript:(NSUInteger)i;
@end
@interface Bare : NSObject { @public Cell *_cell; NSArray *_all; }
- (NSString *)title __attribute__((objc_direct, nodebug, always_inline));
- (NSArray *)list __attribute__((objc_direct, nodebug, always_inline));
@end
@implementation Bare
- (NSString *)title { return [_cell title]; }
- (NSArray *)list { use(_cell[1]); return _all; }
@end
NSString *bare_message(Bare *b) { return [b title]; }
NSString *bare_property(Bare *b) { return b.title; }
id bare_shared_start(Bare *b) { return [b list][0]; }
id bare_apart(Bare *b) { return ([b list])[0]; }
