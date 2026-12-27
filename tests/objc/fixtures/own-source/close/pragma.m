/* A cleanup function that a pragma gives every local variable, inlined without debug information. */
#include "close.h"
__attribute__((always_inline, nodebug)) static inline void drain(const void *p) {
    for (id o in *(NSSet *const *)p) use(o);
}
#pragma clang attribute push(__attribute__((cleanup(drain))), apply_to = variable(is_local))
void pragmatic(NSArray *a) { for (id o in a) { id t = o; use(t); } }
#pragma clang attribute pop
