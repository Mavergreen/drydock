/* describe.h -- each target's files, settings and clang arguments, with their origins, as one JSON document. */

#ifndef DRYDOCK_XCODE_DESCRIBE_H
#define DRYDOCK_XCODE_DESCRIBE_H

#include <stddef.h>

#include "settings.h"

/* The language a compile of a source of FILE_TYPE is in, as the goldens' compiles show it (sourcecode.c.c c,
 * sourcecode.c.objc objective-c, sourcecode.cpp.cpp c++, sourcecode.cpp.objcpp objective-c++), else NULL. */
const char *xd_language(const char *file_type);

/* The kind of a target of PRODUCT_TYPE: application, framework, static-library, dynamic-library, bundle, tool or
 * unit-test, for com.apple.product-type.application, .framework, .library.static, .library.dynamic, .bundle, .tool and
 * .bundle.unit-test; else NULL. */
const char *xd_kind(const char *product_type);

/* The document for every target of P, in xp_target's order, each resolved with O (whose arch is given):
 * {"schema":1,"xcode","configuration","sdk","arch","targets":[{"name","kind","directory","settings","unresolved",
 * "flags","sources","headers","resources"}...]}, kind as xd_kind gives it, settings as drydock-xcode settings prints
 * them (no empty value), unresolved the names xs_unresolved gives, each {"name","reason"}, flags as xf_flags gives
 * them for each language the target's sources use, in the order c, objective-c, c++, objective-c++, sources, headers
 * and resources as inputs reads them. 0 with *out (malloc'd) of *n bytes, or 1 with why: what xs_resolve refuses; a
 * product type of no kind; for a language used, what xh_check or xf_flags refuses, as flags words it; a source of no
 * known language; COMPILER_FLAGS that are not a string, refer to a setting or do not split (xf_split, '...' words
 * taken); a string not UTF-8; a document longer than xp_output_cap().
 * With O's census, each refusal is added to it, at "target T" (and the languages it blocks), and the targets go on:
 * the settings' (xs_resolve), the product type's and each source's, the header maps' (xh_check_census) worded as
 * flags words them, the arguments' (xf_flags_census), then the document's; a refusal several languages meet is one
 * line naming each. 1 when it met
 * any, *out NULL, why empty, or "out of memory" when the census could not keep one; a refusal of the whole target ends
 * that target, the output cap the run. */
int xd_describe(const XProject *p, const XSettingsOpts *o, char **out, size_t *n, char *why, size_t whysz);

#endif
