#ifndef DRYDOCK_PATCH_MANIFEST_H
#define DRYDOCK_PATCH_MANIFEST_H

#include <stddef.h>
#include <stdint.h>

/* A drydock-patch manifest (v1 or staged-only v2).
 *
 * v1 (unchanged, same-size byte hunks):
 *   format drydock-patch 1            first directive
 *   target ABSPATH
 *   source AUTHOR TERMS
 *   base sha256 HEX64 BUILD
 *   result sha256 HEX64
 *   signature removed|stale|unchanged
 *   group [from=PATH] [LABEL...]      hunks that follow belong to it
 *   hunk ARCH 0xOFF EXPECTHEX REPLACEHEX
 *
 * v2 (reversible size changes and added files, one operation per target):
 *   format drydock-patch 2            first directive
 *   set ID
 *   source AUTHOR TERMS
 *   build BUILD
 *   target ABSPATH [after=ID]         starts a target operation block
 *   id ID
 *   op delta|replace|add
 *   base sha256 HEX64 BYTES | base absent
 *   result sha256 HEX64 BYTES
 *   signature removed|stale|unchanged|refresh
 *   entitlements keep|strip|refresh|none        (optional)
 *   dyld_cache_member yes|no
 *   ownership OWNER                             (required for add only)
 *   payload forward|reverse BASENAME LEN HEX64
 *   labels LABEL...                             (optional)
 *
 * Hex is lowercase only. dp_load never reads target or payload files. */

/* Approved D3 decoder and I/O bounds (bytes). */
#define DP_V2_MAX_DELTA_BYTES  (2u * 1024u * 1024u)   /* 2 MiB */
#define DP_V2_MAX_TARGET_BYTES (16u * 1024u * 1024u)  /* 16 MiB */
#define DP_V2_MAX_CTRL_BYTES   (1024u * 1024u)        /* 1 MiB */
#define DP_V2_CHUNK_BYTES      (64u * 1024u)          /* 64 KiB per stream */
#define DP_V2_BZ_STREAM_CAP    (3u * 1024u * 1024u)   /* 3 MiB per stream */
#define DP_V2_BZ_TOTAL_CAP     (8u * 1024u * 1024u)   /* 8 MiB aggregate */

typedef enum { DP_SIG_REMOVED, DP_SIG_STALE, DP_SIG_UNCHANGED, DP_SIG_REFRESH } dp_sig;
typedef enum { DP_OP_DELTA = 1, DP_OP_REPLACE, DP_OP_ADD } dp_op_kind;
typedef enum { DP_ENT_UNSPECIFIED = 0, DP_ENT_KEEP, DP_ENT_STRIP, DP_ENT_REFRESH, DP_ENT_NONE } dp_ent;

typedef struct { char *from; char **labels; int nlabels; } dp_group;
typedef struct { int arch;  /* ma_lookup row */ uint64_t off; uint8_t *expect, *replace; size_t len; int group; int line; } dp_hunk;

typedef struct {
    int present;
    char *name;         /* plain relative basename only */
    uint64_t bytes;
    char sha256[65];
    int line;
} dp_payload;

typedef struct {
    char *id;
    char *target;
    char *after_id;     /* NULL if none */
    int after_idx;      /* resolved index in ops[], or -1 */
    dp_op_kind kind;
    int base_absent;
    char base[65];
    uint64_t base_bytes;
    char result[65];
    uint64_t result_bytes;
    dp_sig sig;
    dp_ent ent;
    int dyld_cache_member;
    char *owner;        /* required for DP_OP_ADD; NULL otherwise */
    dp_payload fwd, rev;
    char **labels;
    int nlabels;
    int line;
} dp_op;

typedef struct {
    int version;        /* 1 or 2 */
    char *path /* manifest file */, *set_id /* v2 */, *target, *source, *terms, *build;
    char manifest_sha256[65], base[65], result[65];
    dp_sig sig;
    dp_group *groups; int ngroups;
    dp_hunk *hunks; int nhunks;
    dp_op *ops; int nops;   /* v2 */
} dp_manifest;

/* Loads and checks `path`. Returns 0; 1 when the manifest is refused (err is
 * "FILE:LINE: reason"); 2 when the file cannot be read or memory runs out.
 * Every content problem (including symlinked/non-regular manifest paths) is 1.
 * Hunks stay in file order. Target and payload files are never opened or read.
 * On any nonzero return `m` is zeroed, so dp_free on it is a no-op. */
int  dp_load(const char *path, dp_manifest *m, char *err, size_t errsz);

/* Safe on a zeroed or partly filled manifest; leaves it zeroed. */
void dp_free(dp_manifest *m);

#endif /* DRYDOCK_PATCH_MANIFEST_H */
