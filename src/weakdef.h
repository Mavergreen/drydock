/* weakdef.h -- `weak-def announce SYMBOL...`: write into one 64-bit slice's
 * weak-bind stream an announcement (opcode 0x48, the name, no DO_BIND) that
 * the image strongly defines each SYMBOL, in strcmp order among the stream's
 * entries, and set MH_WEAK_DEFINES. 10.9's dyld coalesces a library's weak
 * definition to the program's own only when the program announces it. */
#ifndef DRYDOCK_WEAKDEF_H
#define DRYDOCK_WEAKDEF_H

#include <stddef.h>
#include <stdint.h>

#include "binddata.h"

typedef struct { int added, already; uint32_t weak_before, weak_after;
                 uint64_t linkedit_before, linkedit_after; int set_weak_defines; } mwd_report;

/* 0, or MR_REFUSED / MR_FAIL (src/rewrite.h) with the reason on stderr and
 * the image as it was. */
int mwd_announce(uint8_t **pbuf, size_t *psize, const char *const *symbols, int n, mwd_report *rep);

/* Inserts an announcement of each name `weak` does not already announce;
 * the entries point at `symbols`' strings. *added counts them. 0, MR_REFUSED
 * (the stream is not in strcmp name order) or MR_FAIL. */
int mwd_merge(mbd_list *weak, const char *const *symbols, int n, int *added);

#endif
