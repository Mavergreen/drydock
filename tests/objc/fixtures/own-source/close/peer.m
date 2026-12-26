/* One of several units alike but for the class TYPE, so that their sends share a line and a column. */
#include "close.h"
NSUInteger COUNT(TYPE *o) {
    return [o count];
}
NSUInteger SHARED(NSString *s) { return shared(s) + 1; }
