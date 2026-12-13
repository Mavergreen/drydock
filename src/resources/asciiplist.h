/* asciiplist.h -- read old-style (OpenStep) ASCII property lists, the format of an Xcode project.pbxproj. */

#ifndef DRYDOCK_RESOURCES_ASCIIPLIST_H
#define DRYDOCK_RESOURCES_ASCIIPLIST_H

#include <stddef.h>
#include <stdint.h>

#include "bplist.h"

/* 0 with *root a tree of BP_STRING, BP_DATA, BP_ARRAY and BP_DICT (keys in file order), or 4 with *root NULL and
 * why = "malformed-ascii-plist: <what> at line L column C" (C counts bytes from 1), "not an ASCII plist: XML" or
 * "... binary", or "out of memory".
 * Read: { k = v; } with string keys, ( a, b ) with an optional trailing comma, "quoted" strings with the escapes
 * \\ \" \n \t \r \a \b \f \v, \UXXXX (exactly four hex digits; a surrogate pair is joined) and \o to \ooo up to \177,
 * unquoted strings of [A-Za-z0-9_$+/:.-], <hex data> with whitespace between bytes, and // and block comments.
 * Refused: anything else, bytes that are not UTF-8, a key that holds NUL, a key twice in one dictionary, and
 * nesting deeper than BP_MAX_DEPTH. */
int ap_read(const uint8_t *buf, size_t n, BpNode **root, char *why, size_t whysz);

/* The offset of the first byte of B that does not start a valid UTF-8 sequence (shortest form, no surrogate, at most
 * U+10FFFF), or N. */
size_t ap_utf8_bad(const uint8_t *b, size_t n);

#endif
