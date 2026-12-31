/* graph_report_ea.c -- conservative projection from Piece 3 graph into ea_report. */
#include "electron/graph_report_ea.h"

#include <stdlib.h>

static int cmp_member(const void *a, const void *b) {
    size_t x = *(const size_t *)a, y = *(const size_t *)b;
    return x < y ? -1 : x > y ? 1 : 0;
}

static int count_distinct_js_sources(const eg_graph *g, size_t *out) {
    size_t *members = NULL;
    size_t nm = 0, inline_js = 0, distinct = 0;
    *out = 0;
    if (!g->nsource) return EG_ACCEPT;
    members = calloc(g->nsource, sizeof *members);
    if (!members) return EG_NOMEM;
    for (size_t i = 0; i < g->nsource; i++) {
        if (g->source[i].mode == EJ_PAGE_BYTES) continue;
        if (g->source[i].member == ET_NONE) inline_js++;
        else members[nm++] = g->source[i].member;
    }
    if (nm) {
        qsort(members, nm, sizeof *members, cmp_member);
        distinct = 1;
        for (size_t i = 1; i < nm; i++) {
            if (members[i] != members[i - 1]) distinct++;
        }
    }
    free(members);
    *out = distinct + inline_js;
    return EG_ACCEPT;
}

int epr_project_to_ea_report(const eg_graph *g, const epl_summary *summary,
                             ea_report *r) {
    size_t orig_nf, orig_js;
    size_t js_sources = 0;
    int any_source_incomplete = 0;
    int any_edge_open = 0;
    int incomplete;
    int rc;

    if (!g || !r) return EG_INVALID;
    if ((g->nsource && !g->source) || (g->nedge && !g->edge) ||
        (g->ntarget && !g->target) ||
        (g->nunknown_root && !g->unknown_root) ||
        (g->norigin && !g->origin))
        return EG_INVALID;

    orig_nf = r->nf;
    orig_js = r->javascript;

    if ((rc = count_distinct_js_sources(g, &js_sources)) != EG_ACCEPT)
        return rc;
    if (summary && summary->js_processed > js_sources) {
        js_sources = summary->js_processed;
    }
    if (js_sources > r->javascript) {
        r->javascript = js_sources;
    }

    for (size_t i = 0; i < g->nsource; i++) {
        if (!g->source[i].edges_complete || g->source[i].state != EJ_READY)
            any_source_incomplete = 1;
    }
    for (size_t i = 0; i < g->nedge; i++) {
        if (g->edge[i].unknown || g->edge[i].resource_limited ||
            g->edge[i].external_unread)
            any_edge_open = 1;
    }

    incomplete = g->graph_incomplete || any_source_incomplete || any_edge_open ||
                 g->outside || g->nunknown_root > 0 || g->missing_main ||
                 g->root_loss || !g->roots_complete ||
                 (summary && (summary->graph_incomplete ||
                              summary->outside ||
                              summary->js_failed > 0 ||
                              summary->js_resource_limited > 0 ||
                              summary->js_unread_seeds > 0 ||
                              summary->js_unknown_context > 0 ||
                              summary->js_processed > summary->js_complete ||
                              summary->pages_fail_closed > 0 ||
                              summary->pages_resolver_refused > 0 ||
                              summary->edges_missing > 0 ||
                              summary->edges_resolve_load_mismatch > 0 ||
                              summary->edges_url_only_unproven > 0 ||
                              summary->edges_ambiguous_or_unverified > 0));

    if (incomplete &&
        ea_add(r, EA_UNRESOLVED, "piece3-graph-incomplete", "", NULL,
               "Piece 3 JavaScript/HTML graph is incomplete or unclosed.") != 0)
        goto nomem;
    if (summary && summary->js_resource_limited > 0 &&
        ea_add(r, EA_UNRESOLVED, "piece3-js-resource-limited", "", NULL,
               "%zu JavaScript source(s) exceeded the 2 MiB Oxc RSS budget.",
               summary->js_resource_limited) != 0)
        goto nomem;
    if (summary && summary->edges_resolve_load_mismatch > 0 &&
        ea_add(r, EA_UNRESOLVED, "piece3-resolve-load-mismatch", "", NULL,
               "%zu CommonJS require.resolve({paths}) site(s) mismatch require().",
               summary->edges_resolve_load_mismatch) != 0)
        goto nomem;
    if (summary && summary->edges_url_only_unproven > 0 &&
        ea_add(r, EA_UNRESOLVED, "piece3-url-only-unproven", "", NULL,
               "%zu import.meta.resolve site(s) returned URLs without load proof.",
               summary->edges_url_only_unproven) != 0)
        goto nomem;
    if (summary && summary->pages_resolver_refused > 0 &&
        ea_add(r, EA_UNRESOLVED, "piece3-page-resolver-refused", "", NULL,
               "%zu page URL(s) were refused by resolver rules.",
               summary->pages_resolver_refused) != 0)
        goto nomem;
    if (g->nunknown_root > 0 &&
        ea_add(r, EA_UNRESOLVED, "piece3-unknown-root", "", NULL,
               "%zu unbounded or fail-closed root(s) remain in the graph.",
               g->nunknown_root) != 0)
        goto nomem;
    if (summary && summary->resolver_quirks != 0 &&
        ea_add(r, EA_NOTE, "piece3-resolver-quirks", "", NULL,
               "Observed Electron resolver quirk bitmask 0x%x.",
               summary->resolver_quirks) != 0)
        goto nomem;

    ea_sort(r);
    return EG_ACCEPT;

nomem:
    /* Roll back any findings appended (including partially initialized ea_add
     * entries with NULL fields) and restore r->javascript. */
    for (size_t i = orig_nf; i < r->nf; i++) {
        free(r->f[i].code);
        free(r->f[i].place);
        free(r->f[i].id);
        free(r->f[i].why);
    }
    r->nf = orig_nf;
    r->javascript = orig_js;
    return EG_NOMEM;
}
