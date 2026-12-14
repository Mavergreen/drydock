/* flags.h -- the clang arguments an Xcode target's resolved settings give a compile, as Xcode 27.2's compile lines
 * show them. */

#ifndef DRYDOCK_XCODE_FLAGS_H
#define DRYDOCK_XCODE_FLAGS_H

#include <stddef.h>

#include "refusals.h"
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
/* xf_flags, each refusal added to CENSUS at "target T" in LANGUAGE, rooted at the setting it is about (CENSUS then
 * drops one the resolver's census holds, at its root or through it), and the translation going on to the rest: a
 * header map xh_path refuses, as "flags needs the header maps hmap cannot write: WHY", rooted at the setting
 * xh_refused_setting names. Only an arch or language flags does not compile for, or memory, stops it. 0 with *out
 * and *n as xf_flags gives them, or 1 when it met any refusal (in xf_flags's order, so the first is xf_flags's),
 * *out NULL. */
int xf_flags_census(const XSettings *, const char *language, XRefusals *, XArg **out, size_t *n);
void xf_free(XArg *, size_t);

/* The words of VALUE, split as Xcode 27.2 splits a list setting: at spaces, "..." one word without its quotes
 * (settings-space-in-path), \" a quote (settings-defines' QUOTED=\"a b\" makes QUOTED="a and b"); with
 * SINGLE_QUOTES, '...' one word without its quotes too, as Xcode splits a source's COMPILER_FLAGS (settings-per-file's
 * '-DSPACED=a b'). What no golden pins is refused: a single quote otherwise, a double quote or backslash within
 * single quotes, a backslash before other than a double quote, a quote opening or closing within a word, a tab or
 * line break, an unterminated quote, an empty quoted word. 0 with *words (xf_free_words them) and *n, or 1 with *bad
 * naming what ("out of memory" when it is that). */
int xf_split(const char *value, int single_quotes, char ***words, size_t *n, const char **bad);
void xf_free_words(char **words, size_t n);

enum { XF_UNKNOWN, XF_TRANSLATED, XF_NO_EFFECT };
/* A setting's class: XF_TRANSLATED when it bears on a compile (flags gives its arguments, refuses a value no golden
 * pins, or checks for the header maps), XF_NO_EFFECT when Xcode 27.2 knows it and it bears on no compile (signing,
 * linking, Info.plist, the analyzer, paths that matter only through references), XF_UNKNOWN otherwise. */
int xf_classify(const char *setting);

#endif
