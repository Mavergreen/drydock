/* patch_engine.h -- drydock-patch's verbs over loaded manifests.
 *
 * Every target is read, hashed and patched in memory before anything is
 * written; every write is staged before any is renamed; a failed rename rolls
 * the renamed ones back from their in-memory originals. Each file is always
 * whole. A crash between two renames can leave the set mixed (never a file
 * torn), and `status` says which file is in which state.
 */
#ifndef DRYDOCK_PATCH_ENGINE_H
#define DRYDOCK_PATCH_ENGINE_H

#include <stdio.h>

#include "patch_manifest.h"

typedef enum { DP_AT_BASE, DP_AT_RESULT, DP_AT_OTHER } dp_state;
typedef enum { DP_APPLY, DP_REMOVE, DP_VERIFY, DP_STATUS, DP_PROVENANCE } dp_verb;
typedef struct { const char *root; FILE *out; FILE *err;
                 int (*before_commit)(int idx, void *ctx); void *hook_ctx;   /* test hook: nonzero fails commit idx */
                 int (*before_stage)(int idx, void *ctx);
                 int (*before_read)(int idx, void *ctx); } dp_opts;

/* Runs verb `v` over ms[0..n). Each target's path is o->root (NULL or "" for
 * none) followed by the manifest's target. A target that is a symlink, has a
 * symlink among its components below root, has more than one link, or that
 * two manifests name, is refused before anything is read. DP_APPLY refuses a
 * result whose code signature is stale, or whose signature outcome is not the
 * one declared; DP_REMOVE does not look, so such a file can always be put
 * back. With no root (or "/"), an apply or remove that changed a file ends by
 * telling the reader, on `err`, to rebuild the shared cache and restart; it
 * does neither itself. The optional before_read test hook runs after fstat
 * and allocation, before reading bytes. A nonzero return fails the read.
 * `before_stage` and
 * `before_commit` (either may be NULL) are test hooks, called with the
 * manifest's index just before that target is staged or renamed; nonzero
 * fails that step. Returns 0 (done, or nothing to do), 1 (refused; for
 * `status`, some target is `other`) or 2 (a target could not be read, or
 * memory ran out). DP_PROVENANCE follows status, suppresses all blocks on
 * duplicate selection, and returns 2 for output failure. */
int dp_run(dp_verb v, dp_manifest *ms, int n, const dp_opts *o);

/* Staged-only v2 grouped operation engine (Task 4).
 *
 * Uses a durable tab-delimited transaction/ownership record at o->tx_path
 * (drydock-d3-tx 1 — never D4 provenance) to persist add-file ownership and
 * track interrupted operations. Refuses NULL/empty root so live / cannot be
 * mutated before Task 5 / Workstream E sign-off.
 *
 * Ordering: on DP_APPLY, honors after=ID and orders DP_OP_ADD before
 * dependent ops; on DP_REMOVE, runs in exact reverse order so dependent
 * targets are restored before owned added files are unlinked.
 *
 * Metadata note: WA_KEEP_FLAGS preserves supported st_flags (e.g., UF_NODUMP)
 * but excludes UF_COMPRESSED because staged replacements hold plain bytes.
 *
 * Signature note: DP_APPLY refuses DP_SIG_STALE and DP_SIG_REFRESH before
 * mutating any file (refresh verification requires separate signing policy).
 *
 * Returns 0 (done or no-op), 1 (refused, foreign/drift, or uncertain state),
 * or 2 (I/O or allocation error). */
typedef enum {
    DP_V2_AT_BASE = 0,
    DP_V2_AT_RESULT,
    DP_V2_AT_ABSENT,
    DP_V2_AT_FOREIGN
} dp_v2_state;

typedef struct {
    const char *root;           /* required staged root (non-empty) */
    const char *payload_dir;    /* directory containing pinned payload basenames */
    const char *tx_path;        /* durable staged transaction/ownership record */
    FILE *out;
    FILE *err;
    int (*before_stage)(int idx, void *ctx);
    int (*before_commit)(int idx, void *ctx);
    int (*before_rollback)(int idx, void *ctx);
    void *hook_ctx;
} dp_v2_opts;

int dp_run_v2(dp_verb v, const dp_manifest *m, const dp_v2_opts *o);

#endif /* DRYDOCK_PATCH_ENGINE_H */
