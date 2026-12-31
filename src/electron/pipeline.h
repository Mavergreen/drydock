/* pipeline.h -- end-to-end Piece 3 pipeline:
 * inventory -> verified page/JS reads -> page extractor -> Oxc JSON adapter -> eg_graph.
 * Parser-neutral: callers supply optional page/JS callbacks (e.g. Lexbor v3.0.0
 * and drydock-oxc-gate). Enforces Decision 1 (explicit execution contexts) and
 * Decision 2 (conservative shadowed require calls). Never claims closure. */
#ifndef DRYDOCK_ELECTRON_PIPELINE_H
#define DRYDOCK_ELECTRON_PIPELINE_H

#include "electron/js_adapter.h"
#include "electron/page.h"
#include "electron/resolver.h"

typedef struct {
    const ej_source *source; /* retained PAGE-origin EJ_PAGE_BYTES record */
    const char *url;         /* page URL context (e.g. file:///...) */
} epl_page_input;

/* Extract raw HTML byte-span candidates from verified PAGE_BYTES.
 * Caller keeps EX->candidates valid until epl_run returns (or the next page_cb call).
 * Return 0 on completion, or nonzero to fail the page closed. */
typedef int (*epl_page_fn)(void *ctx, const ej_loaded *page_bytes,
                           const char *page_url, epg_extraction *ex);

/* Optional explicit execution-context classifier for a JS source member.
 * Return EG_CTX_UNKNOWN when the realm cannot be proved (stays unread). */
typedef eg_context_kind (*epl_context_fn)(void *ctx, const ej_source *src);

/* Produce parser-gate JSON for verified JS bytes in explicit CONTEXT.
 * Caller writes heap-allocated JSON (freed via free()) to *OUT_JSON / *OUT_LEN.
 * Return 0 on success (even when JSON status is invalid/unread/resource),
 * nonzero to fail unread. */
typedef int (*epl_js_fn)(void *ctx, const ej_source *src,
                         const ej_loaded *js_bytes, eg_context_kind context,
                         char **out_json, size_t *out_len);

typedef struct {
    const et_tree *tree;
    const ep_payload *payload;
    const ej_inventory *inventory;
    size_t read_limit;          /* normally 64 MiB */
    const epl_page_input *pages;
    size_t npages;
    epl_page_fn page_cb;
    void *page_ctx;
    epl_context_fn context_cb;
    void *context_ctx;
    epl_js_fn js_cb;
    void *js_ctx;
    const er_profile *resolver_profile; /* NULL skips optional loadFile pre-check and reports ER_QUIRK_CROSS_HOST_CASE_AMBIGUOUS */
    const char *app_path;               /* tree-relative app.getAppPath() for relative loadFile */
} epl_opts;

typedef struct {
    size_t files_indexed;
    size_t js_processed;
    size_t js_complete;
    size_t js_failed;
    size_t js_resource_limited;
    size_t js_unread_seeds;
    size_t js_unknown_context;
    size_t shadowed_kept_unknown;
    size_t pages_processed;
    size_t pages_fail_closed;
    size_t pages_resolver_refused;
    size_t edges_resolved_by_rule;
    size_t edges_missing;
    size_t edges_resolve_load_mismatch;
    size_t edges_url_only_unproven;
    size_t edges_ambiguous_or_unverified;
    size_t inline_added;
    size_t external_added;
    unsigned resolver_quirks;
    int graph_incomplete;
    int outside;
    size_t norigin;
} epl_summary;

/* Run the pipeline into G and fill SUMMARY. On EG_ACCEPT, G is initialized and
 * callers must call eg_free(G). On EG_INVALID/EG_NOMEM, G is already freed or
 * untouched and need not be freed. Returns EG_ACCEPT, EG_INVALID, or EG_NOMEM. */
int epl_run(const epl_opts *opts, eg_graph *g, epl_summary *summary);

#endif
