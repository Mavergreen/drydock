/* flags.h -- the clang arguments an Xcode target's resolved settings give a compile, as Xcode 27.2's compile lines
 * show them. */

#ifndef DRYDOCK_XCODE_FLAGS_H
#define DRYDOCK_XCODE_FLAGS_H

#include <stddef.h>

#include "settings.h"

typedef struct {
    const char *arg;
    const char *setting;   /* the setting it came from, or "builtin" */
} XArg;

/* The arguments of a compile in LANGUAGE (c, objective-c, c++ or objective-c++), in the order of Xcode 27.2's
 * compile line: 0 with *out (xf_free it) and *n, or 1 with why naming the setting, its value and where it is set,
 * when a setting flags translates has a value no golden pins the arguments of, is refused for the target's product
 * type or needs an option not given (xs_refused), or leaves the C or C++ standard to the compiler; the arch must be
 * x86_64, the goldens' compiles'. The header maps (hmap.h) and Xcode's implicit DerivedSources paths are among them,
 * "builtin", their settings checked as xh_path checks them. */
int xf_flags(const XSettings *, const char *language, XArg **out, size_t *n, char *why, size_t whysz);
void xf_free(XArg *, size_t);

enum { XF_UNKNOWN, XF_TRANSLATED, XF_NO_EFFECT };
/* A setting's class: XF_TRANSLATED when it bears on a compile (flags gives its arguments, refuses a value no golden
 * pins, or checks for the header maps), XF_NO_EFFECT when Xcode 27.2 knows it and it bears on no compile (signing,
 * linking, Info.plist, the analyzer, paths that matter only through references), XF_UNKNOWN otherwise. */
int xf_classify(const char *setting);

#endif
