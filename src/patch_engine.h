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

#endif /* DRYDOCK_PATCH_ENGINE_H */
