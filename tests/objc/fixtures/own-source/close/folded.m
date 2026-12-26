/* Two functions of the same code, which a linker can fold, and one of another. FIRST and SECOND leave the other one out. */
#include "close.h"
#ifndef SECOND
NSUInteger first(NSArray *o) { return [o count]; }
NSUInteger alone(NSArray *o) { return [o count] + 3; }
#endif
#ifndef FIRST
#ifndef SECOND
#define SECOND
#endif
SECOND NSUInteger second(NSSet *o) { return [o count]; }
NSUInteger (*pointer)(NSSet *) = second;
#endif
