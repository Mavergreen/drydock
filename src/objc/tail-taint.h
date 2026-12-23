#ifndef DRYDOCK_OBJC_TAIL_TAINT_H
#define DRYDOCK_OBJC_TAIL_TAINT_H
/* tail-taint.h -- 0 when no address a lea into [fn, end) makes in the prefix code[0 .. start - fn) at fn can leave but as
 * a load's base, else the rule (objc_tail_taint_rule) that may let it out at *sink; `and` with an immediate in
 * [0, andmax) leaves no address. */
#include <stddef.h>
#include <stdint.h>

int objc_tail_taint(const uint8_t *code, uint64_t fn, uint64_t start, uint64_t end, uint64_t andmax, uint64_t *sink);
const char *objc_tail_taint_rule(int rule);

#endif
