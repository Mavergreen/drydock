/* plist.h -- an Info.plist's bytes and values, as CoreFoundation takes them. */
#ifndef DRYDOCK_VERDICT_PLIST_H
#define DRYDOCK_VERDICT_PLIST_H

#include "resources/bplist.h"

/* A property list in any of its three forms: binary, XML or the old ASCII one. 0, or 4 with *root NULL and WHY,
 * which is "out of memory" when it is that. */
int vd_plist_read(const uint8_t *b, size_t n, BpNode **root, char *why, size_t whysz);
/* The value of KEY in DICT, its last entry as CoreFoundation keeps it, or NULL. */
BpNode *vd_plist_last(const BpNode *dict, const char *key);
/* A string node's text, NULL when it is not a string or holds NUL. */
const char *vd_plist_string(const BpNode *v);

#endif
