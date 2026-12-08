/* plist_dump.h -- a plist tree as canonical text, one line per leaf, as scripts/plist-canon.py writes it. */

#ifndef DRYDOCK_XCODE_PLIST_DUMP_H
#define DRYDOCK_XCODE_PLIST_DUMP_H

#include <stdio.h>

#include "bplist.h"

/* Writes PATH<TAB>TYPE<TAB>VALUE per leaf: PATH is the /-joined keys and array indices from the root; TYPE is
 * string, data, empty-array or empty-dict; VALUE is the string, lowercase hex for data, empty for the empty types.
 * %, /, tab and newline in a key or string are written %25, %2F, %09, %0A. Keys sort by their bytes; arrays keep
 * their order. 0; -1 on a write error (out is flushed), a node of another type or a NULL root; -2 out of memory. */
int plist_dump(const BpNode *root, FILE *out);

#endif
