/* nsorder.h -- the order Foundation's -[NSString compare:] gives: UTF-16 units compared once each string is
 * canonically decomposed (É is E and U+0301, so it sorts before Ea; ß and Ø stay whole and sort past ~). */

#ifndef DRYDOCK_XCODE_NSORDER_H
#define DRYDOCK_XCODE_NSORDER_H

#include <stdint.h>

/* S (UTF-8) decomposed into out, which holds 2 * strlen(S) units: their count, or -1 for a character drydock does
 * not know the decomposition of, or two combining marks in a row (Unicode would reorder them). Known: ASCII,
 * Latin-1 and Latin Extended-A, combining marks, the Greek titlecase letters with ypogegrammeni, and nsorder.c's
 * whole() classes, which do not decompose. */
long ns_decompose(const char *s, uint32_t *out);
/* <0, 0 or >0 as compare: orders two decomposed strings; 0 is canonical equivalence. */
int ns_cmp(const uint32_t *a, long an, const uint32_t *b, long bn);

#endif
