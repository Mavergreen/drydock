#include "decls.h"
int here;
void forin_brace(NSArray *a, id x, id<Quiet> q, id e) {
    for (id o in a) { use(o); }
    for (e in a) {
        [e description];
    }
    for (id o in x) { use(o); }
    for (id o in q) { use(o); }
    for (id o in a) { for (id i in o) { use(i); } }
    for (id o in a) <% use(o); %>
}
