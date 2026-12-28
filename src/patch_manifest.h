#ifndef DRYDOCK_PATCH_MANIFEST_H
#define DRYDOCK_PATCH_MANIFEST_H

#include <stddef.h>
#include <stdint.h>

/* A drydock-patch manifest: one target file, the hashes it may have before and
 * after, and the same-size byte hunks that turn one into the other. The grammar
 * is one directive per line, '#' comments, shell words (src/script.h):
 *
 *   format drydock-patch 1            first directive
 *   target ABSPATH
 *   source AUTHOR TERMS
 *   base sha256 HEX64 BUILD
 *   result sha256 HEX64
 *   signature removed|stale|unchanged
 *   group [from=PATH] [LABEL...]      hunks that follow belong to it
 *   hunk ARCH 0xOFF EXPECTHEX REPLACEHEX
 *
 * Hex is lowercase only. format, target, source, base, result and signature
 * each appear exactly once. */

typedef enum { DP_SIG_REMOVED, DP_SIG_STALE, DP_SIG_UNCHANGED } dp_sig;
typedef struct { char *from; char **labels; int nlabels; } dp_group;
typedef struct { int arch;  /* ma_lookup row */ uint64_t off; uint8_t *expect, *replace; size_t len; int group; int line; } dp_hunk;
typedef struct { char *path /* manifest file */, *target, *source, *terms, *build;
                 char manifest_sha256[65], base[65], result[65]; dp_sig sig;
                 dp_group *groups; int ngroups; dp_hunk *hunks; int nhunks; } dp_manifest;

/* Loads and checks `path`. Returns 0; 1 when the manifest is refused (err is
 * "FILE:LINE: reason"); 2 when the file cannot be read or memory runs out.
 * Every content problem is 1. Hunks stay in file order. Whether a hunk's slice
 * exists is the engine's question, answered against the target. On any nonzero
 * return `m` is zeroed, so dp_free on it is a no-op. */
int  dp_load(const char *path, dp_manifest *m, char *err, size_t errsz);

/* Safe on a zeroed or partly filled manifest; leaves it zeroed. */
void dp_free(dp_manifest *m);

#endif /* DRYDOCK_PATCH_MANIFEST_H */
