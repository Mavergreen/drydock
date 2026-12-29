/* loads.h -- a program's dylib loads, resolved as 10.9's dyld (dyld-239.5)
 * would, with system paths (/usr/lib/, /System/) read from --root or a floor
 * table, never from the host.
 *
 * A floor table is TSV; `#` lines are comments and the first line is
 * `drydock-floor 1`:
 *   os     VERSION BUILD ARCH
 *   image  PATH INSTALL_NAME MACHINERY(yes|no)
 *   dep    PATH KIND(load|weak|reexport|upward) NAME_AS_WRITTEN   (in load-command order)
 *   rpath  PATH RPATH_AS_WRITTEN
 *   alias  LINK_PATH TARGET_PATH
 */
#ifndef DRYDOCK_LOADS_H
#define DRYDOCK_LOADS_H

#include <stddef.h>
#include <stdint.h>

#define MLD_OK          0
#define MLD_MALFORMED (-1)
#define MLD_UNREADABLE (-2)

/* One row of the graph. status is found, floor, missing, unresolved or
 * no-slice (and, through the _opts calls only, unknown-context or outside, and
 * cycle, a link cycle or more than 32 links, whose path is - or what a lookup
 * stopped at); via is -,
 * absolute, rpath:<LC_RPATH as written>, loader_path or executable_path. Every
 * pointer is valid for the duration of one call. */
typedef struct {
    int depth; const char *loader, *kind, *install_name, *path, *status, *via;
    int machinery;   /* 1 yes, 0 no, -1 unknown (missing, unresolved) */
} mld_row;

typedef struct mld_floor mld_floor;

int  mld_floor_open(const char *path, mld_floor **out);   /* 0, or MLD_MALFORMED with why on stderr */
void mld_floor_free(mld_floor *f);
int  mld_resolve(const char *file, const char *root, const mld_floor *floor,
                 void (*row)(const mld_row *, void *), void *ctx);   /* 0, MLD_MALFORMED, MLD_UNREADABLE */
int  mld_is_system(const char *path);                  /* under /usr/lib/ or /System/ */
const char *mld_default_floor(char *out, size_t outlen); /* share/drydock/loads/reference/floor.tsv beside the real binary, or NULL */

/* Options for the _opts calls. mld_resolve, mld_symbols and mld_cxx_runtimes
 * are these with {root, NULL, MLD_EXEC_SELF}, and no lookup.
 *   confine   NULL, or a host directory: a path that would be read from the host
 *             outside it is never read; its row has status `outside`.
 *             Reads under `root` skip the check: root is the confinement there.
 *             The path is resolved link by link, '..' after a link included; one
 *             that leaves `confine` is `outside`, whether or not its target exists,
 *             and one through more than 32 links is `cycle`, as 10.9 refuses it.
 *   exec_mode where @executable_path points. MLD_EXEC_UNKNOWN: nowhere known, so
 *             an @executable_path name, or an @rpath no found candidate satisfies
 *             while one candidate LC_RPATH uses @executable_path, is
 *             `unknown-context`, not missing. MLD_EXEC_FILE: beside `executable`,
 *             which is read within `exec_confine` (NULL: unconfined); its
 *             LC_RPATHs end every @rpath search, as dyld's do for a dlopen'd image. */
#define MLD_EXEC_SELF    0   /* @executable_path is beside FILE: mld_resolve's rule, unchanged */
#define MLD_EXEC_UNKNOWN 1   /* the loading host is outside the input */
#define MLD_EXEC_FILE    2   /* @executable_path is beside `executable`, read within `exec_confine` */
/*   lookup    NULL, or how the input is read by name instead of from the host: FILE,
 *             and every path beside it or beside an image found through it (@loader_path,
 *             @executable_path under MLD_EXEC_SELF, their LC_RPATHs), is a name passed to
 *             lookup(lookup_ctx, NAME, &file), never opened, and `confine` is not used.
 *             A row's path is then such a name. Absolute names are read as without it,
 *             except that one off the system with no `root` is `outside`; the executable,
 *             and what is beside it, is read from the host within exec_confine. */
#define MLD_LOOKUP_FOUND   0   /* *file: the host file holding it, malloc'd */
#define MLD_LOOKUP_MISSING 1
#define MLD_LOOKUP_OUTSIDE 2   /* *file: the name it stopped at (a link that leaves the input), or NULL */
#define MLD_LOOKUP_CYCLE   3   /* *file: the name of the link that loops, or NULL; the row's status is cycle */
#define MLD_LOOKUP_NOSLICE 4   /* there, but not an image with an x86_64 slice */
/* Why a call failed, without a path: `why` an MLD_WHY_ (0 while none), `name` the image it failed at as the graph
 * names it (a lookup name; a host path in the executable's tree; a system path under root), malloc'd, or NULL.
 * mld_why_text(why) says it in a fixed phrase. With a lookup, an image of the executable's tree that cannot be
 * read does not fail the call: its row is `outside`, and the executable itself, unread, is as if outside its
 * exec_confine. */
#define MLD_WHY_UNREADABLE 1   /* cannot be opened or read */
#define MLD_WHY_NOT_MACHO  2   /* not a readable Mach-O */
#define MLD_WHY_LC_NAME    3   /* a load command's name lies outside it */
#define MLD_WHY_MACHINERY  4   /* its symbol table or export trie is malformed */
#define MLD_WHY_NO_SLICE   5   /* it has no x86_64 slice */
#define MLD_WHY_BINDS      6   /* its x86_64 slice's binds are refused */
#define MLD_WHY_ROOT       7   /* a path under root cannot be resolved */
#define MLD_WHY_NAME       8   /* a name holds a TAB or a NEWLINE */
#define MLD_WHY_OOM        9
#define MLD_WHY_OTHER     10
typedef struct { int why; char *name; } mld_failure;
const char *mld_why_text(int why);
void mld_failure_clear(mld_failure *f);   /* frees name and zeroes it */
typedef struct {
    const char *root;
    const char *confine;
    int         exec_mode;
    const char *executable, *exec_confine;
    int (*lookup)(void *ctx, const char *name, char **file);   /* an MLD_LOOKUP_ outcome, or <0 out of memory */
    void       *lookup_ctx;
    int         exec_in_input;   /* MLD_EXEC_FILE with a lookup: `executable` is a name of the input, read through
                                  * it, and what is beside it is the input's */
    mld_failure *failure;        /* NULL, or set by a call that fails: the first failure */
} mld_opts;
/* How the _opts calls read o->executable under MLD_EXEC_FILE (exec_in_input 0): MLD_XC_READ, or why they do not. */
#define MLD_XC_READ       0
#define MLD_XC_OUTSIDE    1   /* it resolves outside exec_confine */
#define MLD_XC_NO_SLICE   2   /* it has no x86_64 slice */
#define MLD_XC_UNREADABLE 3   /* it cannot be read as a Mach-O */
#define MLD_XC_LINKS      4   /* its path runs through more than 32 links */
int mld_executable_check(const mld_opts *o);
/* 1 when `path`, resolved physically as 10.9's kernel does, crosses more than 32 links; else 0. */
int mld_too_many_links(const char *path);
int mld_resolve_opts(const char *file, const mld_floor *floor, const mld_opts *o,
                     void (*row)(const mld_row *, void *), void *ctx);

/* cxx-runtimes: one row per image a root reaches that is a libc++ (install-name
 * basename libc++.) or a libc++abi (basename libc++abi, or machinery in an image
 * read from disk; a system image only by its name). */
#define MLD_UNRESOLVED (-3)   /* a non-weak load is no-slice, or non-system and resolves nowhere */
typedef struct {
    const char *entry, *root_kind, *role, *install_name, *path, *machinery, *loaded_by;
} mld_cxx_row;
/* TARGET is one root, or a directory whose executables, bundles and unreached
 * dylibs are each a root; with a lookup, one root's name. 0, 1 when a root reaches more than one libc++abi with
 * machinery, MLD_UNRESOLVED, MLD_MALFORMED or MLD_UNREADABLE. */
int mld_cxx_runtimes(const char *target, const char *root, const mld_floor *floor,
                     void (*row)(const mld_cxx_row *, void *), void *ctx);

int mld_cxx_runtimes_opts(const char *target, const mld_floor *floor, const mld_opts *o,
                          void (*row)(const mld_cxx_row *, void *), void *ctx);
/* A root that reaches an unknown-context, outside or cycle load is judged on what it
 * does reach; that load is neither a runtime nor unresolved. */

/* An exports table is TSV, the whole file or one gzip member of it; `#` lines
 * are comments and the first line is `drydock-exports 1`. For each floor image,
 * in the floor's order:
 *   image  PATH COUNT
 *   export PATH SYMBOL KIND WEAK   (COUNT rows, the image's export trie)
 */
typedef struct mld_exports mld_exports;

/* 0, MLD_MALFORMED or MLD_UNREADABLE, why on stderr. Malformed too unless the
 * table has an image row for exactly FLOOR's images; the table is bound to
 * FLOOR, which must outlive it. */
int  mld_exports_open(const char *path, const mld_floor *floor, mld_exports **out);
void mld_exports_free(mld_exports *ex);
/* present, missing or not-floor (no floor image or alias is IMAGE_PATH); NULL
 * out of memory, or when FLOOR is not the one EX was opened against. Present
 * when IMAGE_PATH or an image it re-exports, its dep reexport rows followed
 * through aliases, exports SYMBOL. */
const char *mld_symbol_status(const mld_floor *floor, const mld_exports *ex,
                              const char *image_path, const char *symbol);
/* As mld_symbol_status, using the floor with which EX was opened. */
const char *mld_symbol_status_in(const mld_exports *ex, const char *image_path, const char *symbol);

/* symbols: one row per (install_name, symbol) FILE's x86_64 slice binds by a
 * library ordinal, in first-bind order. weak is 1 when every bind of it is a weak
 * import. status is mld_symbol_status's for a load that resolves (as mld_resolve)
 * to the floor, and missing for an absolute system path absent from it; missing
 * is weak-missing when weak. A load that is unknown-context, outside or cycle
 * (through mld_symbols_opts) is unknown. Any other load is not-floor. A NULL table is
 * MLD_MALFORMED; mld_symbol_status of one is NULL. FILE is read once. */
typedef struct { const char *arch, *install_name, *symbol, *status; int weak; } mld_sym_row;
int mld_symbols(const char *file, const char *root, const mld_floor *floor, const mld_exports *ex,
                void (*row)(const mld_sym_row *, void *), void *ctx);   /* 0, MLD_MALFORMED, MLD_UNREADABLE */
int mld_symbols_opts(const char *file, const mld_floor *floor, const mld_exports *ex, const mld_opts *o,
                     void (*row)(const mld_sym_row *, void *), void *ctx);

#endif
