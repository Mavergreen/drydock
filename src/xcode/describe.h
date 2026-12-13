/* describe.h -- each target's files, settings and clang arguments, with their origins, as one JSON document. */

#ifndef DRYDOCK_XCODE_DESCRIBE_H
#define DRYDOCK_XCODE_DESCRIBE_H

#include <stddef.h>

#include "settings.h"

/* The language a compile of a source of FILE_TYPE is in, as the goldens' compiles show it (sourcecode.c.c c,
 * sourcecode.c.objc objective-c, sourcecode.cpp.cpp c++, sourcecode.cpp.objcpp objective-c++), else NULL. */
const char *xd_language(const char *file_type);

/* The document for every target of P, in xp_target's order, each resolved with O (whose arch is given):
 * {"schema":1,"xcode","configuration","sdk","arch","targets":[{"name","settings","flags","sources","headers",
 * "resources"}...]}, settings as drydock-xcode settings prints them (no empty value), flags as xf_flags gives them for
 * each language the target's sources use, in the order c, objective-c, c++, objective-c++, sources, headers and
 * resources as inputs reads them. 0 with *out (malloc'd) of *n bytes, or 1 with why: what xs_resolve refuses; for a
 * language used, what xh_check or xf_flags refuses, as flags words it; a source of no known language; COMPILER_FLAGS
 * that are not a string, refer to a setting or do not split (xf_split, '...' words taken); a string not UTF-8; a
 * document longer than xp_output_cap(). */
int xd_describe(const XProject *p, const XSettingsOpts *o, char **out, size_t *n, char *why, size_t whysz);

#endif
