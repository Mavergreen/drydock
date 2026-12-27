/* own-source.h -- an artifact's own-source receipt (--own-source-receipt; drydock-objc own-receipt writes it, in the format
 * that cli/drydock-objc.c's header gives), and which of the .dSYM's compile units were compiled from its texts. */
#ifndef DRYDOCK_OBJC_OWN_SOURCE_H
#define DRYDOCK_OBJC_OWN_SOURCE_H

#include "report.h"

/* Every string of these three points into the receipt's bytes. */
typedef struct { const char *label, *sha256; uint8_t md5[16]; int arc; } ObjcOwnUnit;
typedef enum { OBJC_OWN_BLOCKED, OBJC_OWN_TYPED, OBJC_OWN_PROTOCOL } ObjcOwnState;
/* A send row. selector is "?" where the receipt couldn't read it. cls is a class, an id<...>'s protocols joined by commas,
 * or "-" when blocked; type is then the reason. */
typedef struct {
    size_t unit; uint32_t line, col; ObjcOwnState state; char kind;   /* + - or ? */
    const char *form, *selector, *cls, *type;
} ObjcOwnRow;
/* A protocol row. kind is '-' or '+' for a method, required or not; 0 where name inherits from the protocol `member`. */
typedef struct { size_t unit; const char *name, *member; char kind; int required; } ObjcOwnMember;
/* A compile unit that no text of the receipt is proved to be; name is NULL where the .dSYM gives none. */
typedef struct { char *name, *reason; } ObjcOwnUnbound;

typedef struct ObjcOwnSource {
    char sha256[65]; char *buf;
    ObjcOwnUnit *units; size_t nunits;       /* by label */
    const ObjcOwnUnit **texts;               /* the units by MD5, then ARC */
    ObjcOwnRow *rows; size_t nrows;          /* by unit, line, column and the receipt's order; repeats kept */
    ObjcOwnMember *members; size_t nmembers; /* by unit, name and the receipt's order; repeats kept */
    size_t **bound, nbounds;                 /* for each .dSYM slice, NULL or what objc_own_unit gives for each unit */
    int measured; size_t nbound;             /* objc_bind_own_source got as far as the units; how many it bound */
    ObjcOwnUnbound *unbound; size_t nunbound;
    size_t closed;                           /* sends closed by a row */
} ObjcOwnSource;

/* Reads the receipt at path into a->own. 0, or 4 after unreadable-input, oversized-input, malformed-own-source-receipt or
 * own-source-tool-mismatch. */
int objc_load_own_receipt(ObjcAnalysis *a, const char *path);
/* After objc_dsym_bind: binds the units of the artifact's x86_64 slices. 0, or 4 after own-source-unbound when none is
 * bound, or oversized-input when their command lines are too much to judge. Nothing to do without a->own. */
int objc_bind_own_source(ObjcAnalysis *a);
/* Closes each open send that the receipt gives one typed row, or an id<...> whose protocol requires the method in 10.9 as in
 * the source. One whose selector the binary doesn't give takes that of the only row at its place. A typed row is compared
 * with what the binary measured of a closed send, a downcast apart: its run-time test may be for any class. An open send
 * that stays so has the reason why added to its own. 0, or 4 after own-source-disagreement. Nothing to do without a->own. */
int objc_apply_own_source(ObjcAnalysis *a);
void objc_own_free(ObjcOwnSource *o);

/* The receipt unit that a->dsym->slices[slice]'s u was compiled from, or SIZE_MAX. */
size_t objc_own_unit(const ObjcAnalysis *a, size_t slice, const ObjcDsymUnit *u);
/* The rows of a receipt unit at exactly line and col, in *rows, and how many; none at line 0 or column 0. */
size_t objc_own_rows(const ObjcOwnSource *o, size_t unit, uint32_t line, uint32_t col, const ObjcOwnRow **rows);
/* Whether a recorded command line compiles its input as own-receipt reads it; *arc says under ARC. 0, or -1 with why set. */
int objc_own_flags(const char *flags, int *arc, char *why, size_t whysz);

#endif
