/* resolver.h -- evidence-pinned Electron resolver rules from CI run 52947066824.
 * Encodes only measured behavior for Electron 4.0.0, 28.3.3, and 44.12.2
 * (scratch/electron-resolver-probe @ 08c34ee). Every unmeasured condition
 * (ASAR/unpacked, package exports, query/fragment, CSP, non-run-as-node ESM,
 * existing relative loadFile under appPath, symlink chains >1 hop, directory
 * symlinks, relative preloads, require(esm), and other Electron versions)
 * fails closed as ER_UNVERIFIED. */
#ifndef DRYDOCK_ELECTRON_RESOLVER_H
#define DRYDOCK_ELECTRON_RESOLVER_H

#include "electron/graph.h"

enum { ER_PATH_MAX = 4096 };

typedef enum {
    ER_VER_OTHER = 0, /* unmeasured Electron version: fail closed */
    ER_VER_4     = 4, /* Node 10.11.0, Chrome 69.0.3497.106 */
    ER_VER_28    = 28,/* Node 18.18.2, Chrome 120.0.6099.291 */
    ER_VER_44    = 44 /* Node 24.23.0, Chrome 152.0.7977.169 */
} er_version_band;

typedef enum {
    ER_CASE_UNKNOWN     = 0, /* default / cross-host: conservative */
    ER_CASE_SENSITIVE   = 1, /* Linux runners measured in 52947066824 */
    ER_CASE_INSENSITIVE = 2  /* macOS runners measured in 52947066824 */
} er_fs_case;

enum {
    ER_QUIRK_RESOLVE_PATHS_OPT_FAILS_REL    = 1u << 0, /* Electron 4 / Node 10 */
    ER_QUIRK_NO_GLOBALTHIS                  = 1u << 1, /* Electron 4 / Chrome 69 */
    ER_QUIRK_PRELOAD_ERROR_SILENT           = 1u << 2, /* Electron 4: null observed */
    ER_QUIRK_NO_IMPORT_META_RESOLVE         = 1u << 3, /* Electron 28 / Node 18 */
    ER_QUIRK_IMPORT_META_RESOLVE_NONEXISTENT = 1u << 4,/* Electron 44 / Node 24 */
    ER_QUIRK_CROSS_HOST_CASE_AMBIGUOUS      = 1u << 5  /* Linux vs macOS divergence */
};

typedef struct {
    er_version_band version;
    er_fs_case fs_case;
    int cross_host;  /* nonzero: keep case-folding conservative/ambiguous */
    int run_as_node; /* nonzero: ESM runs under ELECTRON_RUN_AS_NODE=1 (measured); 0 stays UNVERIFIED */
} er_profile;

typedef enum {
    ER_LOAD_FILE = 0,
    ER_CJS_REQUIRE = 1,
    ER_CJS_RESOLVE_PATHS_OPT = 2,
    ER_ESM_IMPORT_META_RESOLVE = 3,
    ER_ESM_DYNAMIC_IMPORT = 4,
    ER_PRELOAD = 5
} er_kind;

typedef enum {
    ER_RESOLVED = 0,
    ER_MISSING = 1,
    ER_AMBIGUOUS = 2,
    ER_URL_ONLY_UNPROVEN = 3,    /* import.meta.resolve URL without load proof */
    ER_RESOLVE_LOAD_MISMATCH = 4,/* Node 10: resolve({paths}) fails, require() hits */
    ER_UNVERIFIED = 5            /* unmeasured rule/layout/version */
} er_status;

typedef struct {
    er_kind kind;
    const char *spec;        /* requested specifier or path */
    const char *app_path;    /* tree-relative app.getAppPath() (never cwd) */
    const char *base_dir;    /* tree-relative directory for CJS/ESM */
    const char *process_cwd; /* recorded only to prove loadFile ignores it */
} er_request;

typedef struct {
    er_status status;
    size_t bytes_member;     /* target member for bytes, or ET_NONE */
    char declared_path[ER_PATH_MAX]; /* URL/request path (preserves symlink name) */
    int followed_symlink;
    unsigned quirks;         /* ER_QUIRK_* flags applicable to this result */
    const char *rule_id;     /* static ID from er_rule_table() */
    const char *reason;      /* static explanation */
} er_result;

typedef struct {
    const char *id;
    const char *scope;
    int verified;            /* 1 if measured in 52947066824, 0 if UNVERIFIED */
    const char *evidence;
    const char *summary;
} er_rule_entry;

const er_rule_entry *er_rule_table(size_t *out_count);
unsigned er_profile_quirks(const er_profile *p);

/* Resolve REQ against T under PROFILE using only verified rules.
 * Always fails closed (ER_UNVERIFIED / ER_AMBIGUOUS / ER_URL_ONLY_UNPROVEN)
 * when behavior is unmeasured, ambiguous across hosts, or lacks load proof. */
int er_resolve(const et_tree *t, const er_profile *profile,
               const er_request *req, er_result *out);

/* Record an er_result into G. Only ER_RESOLVED with QUALIFIED != 0 emits
 * EG_BIND_MEMBER; every other outcome (or QUALIFIED == 0) emits EG_BIND_UNKNOWN
 * and keeps edges incomplete. Returns EG_ACCEPT, EG_INVALID, or EG_NOMEM. */
int er_record_fact(eg_graph *g, size_t source, const ej_loaded *bytes,
                   size_t start, size_t end, eg_call call,
                   const char *spec, const er_result *r, int qualified);

#endif
