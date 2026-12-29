/* checks.h -- every check task adds one function with this shape. */
#ifndef DRYDOCK_VERDICT_CHECKS_H
#define DRYDOCK_VERDICT_CHECKS_H

#include <stddef.h>
#include <stdint.h>

#include "finding.h"
#include "inventory.h"
#include "loads.h"

struct vd_recaulk;
/* Where a judged image's load resolved, as the loads check found it: what check 8 gives drydock-objc as its
 * --dependency-map. LOADER and H the image (its staged copy), STATUS "found" (TARGET the member, staged),
 * "missing", "outside" (outside the input, or not readable as an image) or "unknown-context". */
typedef struct { size_t loader; int h; char *install; const char *status; size_t target; } vd_dep;
typedef struct { vd_dep *d; size_t n, cap; } vd_deps;
void vd_deps_free(vd_deps *d);
/* How the loads check judged image H of member MI, at [2 * MI + H]: MODE the MLD_EXEC_ its graph had (-1: not
 * judged) and EXEC_MI the member beside which @executable_path pointed, or VD_NONE for --executable; ROOT 1 when a
 * graph was resolved from it. */
typedef struct { int mode, root; size_t exec_mi; } vd_judged;
typedef struct {
    vd_inventory *inv; vd_findings *fs;
    const mld_floor *floor; const mld_exports *ex;
    int full;                        /* --depth full */
    const struct vd_recaulk *recaulk; /* NULL without --recaulk */
    const char *executable;
    const char *references;          /* the Objective-C reference set, at --depth full, and for nibs at either */
    const char *resource_references; /* drydock-resources' reference set, for nibs; NULL when none was found */
    unsigned char *promoted;         /* per member, set by vd_check_members: its link's note is a blocker instead */
    vd_deps deps;                    /* filled by vd_check_loads, read by vd_check_objc and vd_check_runtimes */
    vd_judged *judged;               /* filled by vd_check_loads, read by vd_check_runtimes */
    const char *tool;                /* tool name in stderr messages; NULL for "drydock-verdict" */
    int electron_left_out;           /* skip Objective-C checks on runtime and only_electron == VD_EL_YES images */
    void *electron_state;            /* computed by vd_electron_mark, consumed by vd_check_electron */
} vd_ctx;
#define VD_TOOL(c) ((c) && (c)->tool && *(c)->tool ? (c)->tool : "drydock-verdict")
/* Where every check that resolves loads resolves them, so each judges an image as the loads check did: the stage's
 * empty system root, and --executable's confinement, its directory's parent. */
struct vd_lookup;
typedef struct { char *rootdir, *exec_confine; } vd_resolve;
int  vd_resolve_open(const vd_ctx *c, vd_resolve *r);   /* 0, or 4 (a stage it cannot write, said on stderr) */
void vd_resolve_close(vd_resolve *r);
/* mld_opts through L in context MODE (an MLD_EXEC_) and EXEC_MI, as vd_judged holds them; *exec_name to free. 0, or 4. */
int  vd_resolve_opts(const vd_ctx *c, const vd_resolve *r, struct vd_lookup *l, int mode, size_t exec_mi, char **exec_name,
                     mld_opts *o);
/* What mld says on stderr names stage and host paths: a check says why from structured data instead. */
typedef struct { int saved; } vd_quiet;
void vd_quiet_begin(vd_quiet *k);
void vd_quiet_end(vd_quiet *k);
/* A check's return when it failed and said why on stderr (a stage it cannot write): the run exits 4. */
#define VD_SAID 5
int vd_check_arch(vd_ctx *c);      /* 0, or 4 out of memory */
int vd_check_examined(vd_ctx *c);  /* unexamined and out-of-scope members */
/* Names for another platform, as the examined check judges them. */
int vd_other_platform(const char *address, char out[64]);
int vd_check_skipped(vd_ctx *c);   /* what this run did not check: objc at light depth, each image, Recaulk remedies */
int vd_check_image(vd_ctx *c);     /* checks 2-5: floor, chained-fixups, format, code-signature; 0, or 4 */
int vd_check_loads(vd_ctx *c);     /* checks 6 and 7: loads and symbol; c->deps and c->judged too; 0, or 4 */
/* Check 9: cxx-runtimes over each root the loads check resolved, weak-defs over each executable, dylib and bundle in
 * the context it judged it in, and swift-runtime over c->deps; 0, or 4. */
int vd_check_runtimes(vd_ctx *c);
/* Check 8, at --depth full: drydock-objc's strict analysis of each staged image, run in a forked child from the
 * stage, its shipped loads resolved by c->deps; 0, 4 out of memory, or VD_SAID. */
int vd_check_objc(vd_ctx *c);
/* Turns one child's wait status and report into findings at ADDRESS. A child that never started, could not be set
 * up or could not enter the stage is the run's failure, said on stderr: VD_SAID. Any other outcome that is not a
 * clean report becomes vd_not_examined. Split from the run so tests can feed it any status and any report file.
 * 0, 4, or VD_SAID. */
int vd_objc_ingest(vd_ctx *c, const char *address, int wait_status, const char *report_path);
/* Info.plist, a bundle's executable when it is a link with a problem, nibs, Assets.car and Electron apps; c->promoted
 * too, which vd_check_examined reads, so run it first. Nibs are drydock-resources check of each root's, in a forked
 * child, over a tree in the stage that keeps what drydock-resources reads of their names and nothing else, with the
 * root's images as its binaries. 0, 4 out of memory, or VD_SAID. */
int vd_check_members(vd_ctx *c);
/* Turns the wait status and report of drydock-resources check over ROOT's nibs into findings, each at its nib. A child
 * that never started or could not be set up is the run's failure, said on stderr: VD_SAID. Any other outcome that is
 * not a clean report (exit 2 or 4, a signal, a missing or unparseable report, a finding of a kind or at a nib this
 * build does not know, or one that does not match the exit status) is vd_not_examined at each nib of ROOT, check
 * nibs. 0, 4, or VD_SAID. */
int vd_resources_ingest(vd_ctx *c, size_t root, int wait_status, const char *report_path);
/* Marks every finding at a lowered image's address "measured after the classic lowering". Run after every check.
 * 0, or 4 out of memory. */
int vd_mark_lowered(vd_ctx *c);
/* Computes each member's only_electron for every Electron app once loads are known, before vd_check_objc, and caches
 * per-app state in c->electron_state for vd_check_electron. Callers that invoke vd_electron_mark directly own
 * c->electron_state and must call vd_electron_free(c) when done. 0, or 4 out of memory. */
int vd_electron_mark(vd_ctx *c);
void vd_electron_free(vd_ctx *c);
/* One cause, one blocker: in an Electron app, each blocker at an image only its runtime reaches, or in such an
 * image's framework, made speculative, citing the electron blocker (evidence electron_finding_at). Run after every
 * check that adds a finding at an image. Uses c->electron_state if vd_electron_mark was called earlier; when called
 * directly without vd_electron_mark, computes and frees its temporary state before returning. 0, or 4 out of memory. */
int vd_check_electron(vd_ctx *c);
/* Where the Info.plist candidate MI (vd_info_plist_entry) is read from: 1 with *FROM the staged property list it is,
 * or a link of it ends at through L; 2 with *WHY when it cannot be resolved or read; 0 when it is no candidate, or one
 * the walk could not read, which vd_check_examined blocks; -1 out of memory. */
int vd_bundle_plist(const vd_inventory *inv, struct vd_lookup *l, size_t mi, size_t *from, const char **why);
/* The main executable of the bundle at B (length BL): Contents/MacOS/<CFBundleExecutable> when its Info.plist
 * candidates in Contents, found by vd_bundle_plist through L, name one, else the one executable image in
 * Contents/MacOS; readable for the load graph (staged or graph-copied). VD_NONE when there is none, a candidate cannot
 * be resolved or read, or it names what is not such an image. When the candidates name different executables (one
 * naming none among them), VD_NONE with *DISAGREE the first candidate that differs from the first; else *DISAGREE is
 * VD_NONE. */
size_t vd_bundle_main(const vd_ctx *c, struct vd_lookup *l, const char *b, size_t bl, size_t *disagree);
/* Whether the staged property list M's LSEnvironment holds a key starting DYLD_: 1, 0, or -1 when it cannot be read. */
int vd_plist_dyld_env(const vd_member *m);

/* A code signature's first CodeDirectory: its version, hash type and log2 page size; how many CodeDirectories the
 * signature holds; and the hash type and log2 page size of the first alternate, 0 without one. */
typedef struct { uint32_t version, hash_type, page_log2, ncd, alt_hash_type, alt_page_log2; } vd_cd_shape;
int vd_codesig_recognised(const vd_cd_shape *s);   /* 1 when 10.9's own signatures or drydock-codesign's have it */
/* Reads the shape of the SuperBlob blob[0..n): 0, or -1 when it is malformed or holds no CodeDirectory. */
int vd_codesig_shape(const uint8_t *blob, size_t n, vd_cd_shape *s);

/* The image at ADDRESS was not examined by CHECK, for WHY: a blocker, remedy none-known. 0, or 4 out of memory. */
int vd_not_examined(vd_ctx *c, const char *address, const char *check, const char *why);
/* The same, where WHY is "AT: ..." for another member's address AT, or AT is NULL. AT is then the evidence why_at,
 * unreported, as it is wherever a check's subject holds another member's address inside a sentence. */
int vd_not_examined_at(vd_ctx *c, const char *address, const char *check, const char *why, const char *at);

/* A Mach-O member 10.9's dyld could load: a thin image or a fat file, not in an archive, a .dSYM or a .kext, and
 * not an object, dSYM or kext by its filetype. */
int vd_is_image(const vd_member *m);

#endif
