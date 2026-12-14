/* refusals.h -- the refusal census: every refusal of a run, one line per root, in place of the first alone. */

#ifndef DRYDOCK_XCODE_REFUSALS_H
#define DRYDOCK_XCODE_REFUSALS_H

#include <stddef.h>
#include <stdio.h>

typedef struct XRefusals XRefusals;

XRefusals *xr_new(void);   /* NULL when out of memory */
void xr_free(XRefusals *);
/* WHERE is the prefix a single refusal is printed with, "target T" or "target T, LANG" (LANG c, objective-c, c++ or
 * objective-c++); ROOT the setting (or other key) the refusal is rooted at; WHY the message after the prefix. A
 * (WHERE without its language, ROOT) already added is the same line: LANG joins its languages, WHY is the first's.
 * 0, or -1 out of memory. */
int xr_add(XRefusals *, const char *where, const char *root, const char *why);
/* DEPENDANT is refused because of ROOT, the latest line rooted there; named once. 0, or -1 out of memory. */
int xr_note_dependant(XRefusals *, const char *root, const char *dependant);
size_t xr_count(const XRefusals *);
/* In the order added, one line each, "drydock-xcode: WHERE: WHY", WHERE naming every language ("target T, c,
 * objective-c"), then " (also refused through it: D1, D2)" when dependants are noted. 0, or -1 if it cannot write. */
int xr_print(const XRefusals *, FILE *);

#endif
