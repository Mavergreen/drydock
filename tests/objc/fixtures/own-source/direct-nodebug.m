#include "direct.h"
static inline __attribute__((__nodebug__)) int undescribed(void) { return 0; }
int here;
void beside_nodebug(D *d) {
    [d one];
    d.p;
    [d list][0];
    [[d one] old];
}
