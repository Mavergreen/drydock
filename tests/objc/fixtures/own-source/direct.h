#include "decls.h"
@interface D : A
- (D *)one __attribute__((objc_direct));
+ (D *)two [[clang::__objc_direct__]];
- (D *)old __attribute__((availability(macos, introduced = 10.8)));
- (NSArray *)list __attribute__((objc_direct));
- (id)objectForKeyedSubscript:(id)k __attribute__((objc_direct));
@property (getter=isP, setter=putP:, direct) int p;
@property (readonly) int sent __attribute__((availability(macos, introduced = 10.8)));
@property (class, direct) int cp;
@property (class) int direct;
@end
__attribute__((objc_direct_members)) @interface D ()
- (D *)three;
@property int q;
@end
@interface D (Sent)
+ (D *)one;
@end
@interface Sub : D
- (id)subscripted;
@end
#pragma clang attribute push(__attribute__((objc_direct)), apply_to = objc_method)
@interface D (Pragma)
- (D *)pragged;
@end
#pragma clang attribute pop
