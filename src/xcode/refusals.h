/* refusals.h -- the refusal census: every refusal of a run, one line per root, in place of the first alone. */

#ifndef DRYDOCK_XCODE_REFUSALS_H
#define DRYDOCK_XCODE_REFUSALS_H

#include <stddef.h>
#include <stdio.h>

typedef struct XRefusals XRefusals;

XRefusals *xr_new(void);   /* NULL when out of memory */
void xr_free(XRefusals *);
/* WHERE is the prefix a single refusal is printed with, "target T"; LANGUAGE the compile it blocks (c, objective-c,
 * c++ or objective-c++), NULL when it blocks the whole target; ROOT the setting (or other key) the refusal is rooted
 * at; WHY the message after the prefix. A (WHERE, ROOT) already added is the same line: LANGUAGE joins its languages,
 * unless that line names none (it blocks every compile already), and WHY is the first's. A ROOT already refused
 * through another line at WHERE (a dependant) adds nothing: it is reported at its root. 0, or -1 out of memory. */
int xr_add(XRefusals *, const char *where, const char *language, const char *root, const char *why);
/* Adds each line of FROM to TO, as xr_add, its WHY after PREFIX and LANGUAGE (NULL: none) joining its languages; its
 * dependants are noted. 0, or -1 out of memory. */
int xr_add_all(XRefusals *to, const XRefusals *from, const char *language, const char *prefix);
/* DEPENDANT is refused because of ROOT, the latest line rooted there; named once. 0, or -1 out of memory. */
int xr_note_dependant(XRefusals *, const char *root, const char *dependant);
size_t xr_count(const XRefusals *);
/* In the order added, one line each, "drydock-xcode: WHERE[, LANGUAGE...]: WHY" ("target T, c, objective-c: ..."),
 * then " (also refused through it: D1, D2)" when dependants are noted. 0, or -1 if it cannot write. */
int xr_print(const XRefusals *, FILE *);

#endif
