/* js_adapter.h -- narrow JSON/IPC adapter from Oxc semantic gate output into eg_graph.
 * Enforces Decision 1 (explicit context-specific source view) and Decision 2
 * (lexically shadowed require calls remain EG_BIND_UNKNOWN without value flow). */
#ifndef DRYDOCK_ELECTRON_JS_ADAPTER_H
#define DRYDOCK_ELECTRON_JS_ADAPTER_H

#include "electron/graph.h"

typedef enum {
    EJA_STATUS_COMPLETE = 0,
    EJA_STATUS_INVALID  = 1,
    EJA_STATUS_UNREAD   = 2,
    EJA_STATUS_RESOURCE = 3,
    EJA_STATUS_MALFORMED = 4
} eja_status;

typedef struct {
    eja_status status;
    size_t sites_added;
    size_t shadowed_kept_unknown;
    size_t require_resolve_sites;
    size_t require_resolve_opts_sites; /* ER_CJS_RESOLVE_PATHS_OPT / ER_RESOLVE_LOAD_MISMATCH */
    size_t create_require_sites;
    size_t worker_sites;
    size_t import_scripts_sites;
    size_t service_worker_sites;
    size_t eval_sites;
    size_t function_ctor_sites;
    size_t with_stmt_sites;
    size_t computed_require_sites;
    int coverage_closed; /* always 0 for scratch Oxc output without full site proof */
} eja_result;

/* Parse parser-gate JSON {"status":..., "sites":[{"kind":...,"binding":...,"start":N,"end":M}]}
 * and attach conservative EG_BIND_UNKNOWN facts to SOURCE_VIEW (which must be an
 * explicit non-ambiguous context view matching BYTES). Never closes edges_complete.
 * Returns EG_ACCEPT (including when parser reports invalid/unread/resource/malformed),
 * EG_INVALID (invalid graph/view/bytes arguments), or EG_NOMEM. */
int eja_ingest_json(eg_graph *g, size_t source_view, const ej_loaded *bytes,
                    const char *json, size_t json_len, eja_result *out);

#endif
