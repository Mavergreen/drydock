#ifndef DRYDOCK_OBJC_TAIL_TAINT_H
#define DRYDOCK_OBJC_TAIL_TAINT_H
/* tail-taint.h -- 0 when no address a lea into [fn, end) makes in the prefix code[0 .. start - fn) at fn can leave but as
 * a load's base, else the rule (objc_tail_taint_rule) that may let it out at *sink; `and` with an immediate in
 * [0, andmax) leaves no address. */
#include <stddef.h>
#include <stdint.h>

int objc_tail_taint(const uint8_t *code, uint64_t fn, uint64_t start, uint64_t end, uint64_t andmax, uint64_t *sink);
const char *objc_tail_taint_rule(int rule);
/* The prefix instructions no path from fn reaches over the walk's own blocks and edges, with no taint and no sinks:
 * padding (nop, int3, ud2) and other, the first other at *first_other; -1 where the walk could not begin or a path
 * runs off the prefix's end. */
int objc_tail_unreached(const uint8_t *code, uint64_t fn, uint64_t start, uint64_t end, int *padding_n, int *other_n,
                        uint64_t *first_other);

#endif
