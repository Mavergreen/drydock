#ifndef DRYDOCK_XCODE_XCCONFIG_H
#define DRYDOCK_XCODE_XCCONFIG_H
#include <stddef.h>

/* One NAME[cond]... = value line of an .xcconfig file, or of a file it includes. */
typedef struct {
    const char *name;
    const char *cond;  /* the conditions as written, "[sdk=macosx*][arch=x86_64]", or "" */
    const char *value; /* trimmed, without a trailing // comment or ; */
    const char *file;  /* the file it is in, relative to root_real */
    unsigned line;     /* its line, from 1 */
} XcAssign;

/*
 * Reads the .xcconfig file PATH, the assignments in file order with each include spliced where it stands.
 * `#include "F"` is relative to the including file's directory; `#include? "F"` of a missing file is skipped.
 * root_real is a real path (the project's directory); a file whose real path is not under it is refused, the
 * top-level PATH included, as is an include cycle, includes nested deeper than 32, and any line that is not
 * blank, a // comment, an include, or NAME[cond]* = value. `//` begins a comment anywhere outside a double-quoted
 * string. Returns 0 with *out (xc_free it) and *n, or -1 with why = "FILE:LINE: reason" (FILE relative to root_real).
 */
int xc_read(const char *path, const char *root_real, XcAssign **out, size_t *n, char *why, size_t whysz);
void xc_free(XcAssign *, size_t);

#endif
