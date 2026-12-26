#include "decls.h"
int here;
void untyped(id x, Class c, Class<Loud> cl) {
    [x description];
    [c description];
    [cl shout];
    [^{} description];
}
