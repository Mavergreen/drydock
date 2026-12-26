#include "decls.h"
int here;
void protocol(id<Loud> p, id<Quiet, Loud> q) {
    [p shout];
    [q hush];
    p.cry;
}
