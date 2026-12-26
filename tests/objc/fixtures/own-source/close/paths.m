/* One call made of two sends, whose receivers the binary gives path by path. */
#include "close.h"
void work(int);
NSUInteger by_path(int c, NSArray *a, NSSet *b) {
    if (c) {
        work(1);
        return [a count];
    }
    work(2);
    return [b count];
}
