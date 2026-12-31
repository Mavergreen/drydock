/* pipeline.c -- conservative end-to-end Piece 3 pipeline over eg_graph. */
#include "electron/pipeline.h"

#include <stdlib.h>
#include <string.h>

static const char *safe_place(const char *url) {
    return url && strlen(url) <= 4096 ? url : NULL;
}

static int add_page_record(eg_graph *g, const epl_page_input *in,
                           size_t *out_index) {
    if (!in->source || !in->url || strlen(in->url) > 4096 ||
        in->source->member == ET_NONE || in->source->mode != EJ_PAGE_BYTES ||
        !(in->source->origin & EJ_ORIGIN_PAGE))
        return EG_INVALID;
    return eg_add_file(g, in->source, out_index);
}

static int ascii_starts_ci(const char *s, const char *pfx) {
    for (; *pfx; s++, pfx++) {
        unsigned char a = (unsigned char)*s, b = (unsigned char)*pfx;
        if (a >= 'A' && a <= 'Z') a = (unsigned char)(a + ('a' - 'A'));
        if (b >= 'A' && b <= 'Z') b = (unsigned char)(b + ('a' - 'A'));
        if (a != b) return 0;
    }
    return 1;
}

static int refuse_page_resolver(eg_graph *g, epl_summary *sum,
                                const char *reason, const char *place) {
    int rc;
    sum->pages_resolver_refused++;
    sum->pages_fail_closed++;
    g->graph_incomplete = 1;
    rc = eg_add_unknown_root(g, EG_ROOT_PAGE, ET_NONE, 0, 0, reason, place);
    return rc == EG_NOMEM ? EG_NOMEM : 1;
}

/* Returns 0 to continue ingest, 1 if refused by resolver rules, or EG_NOMEM. */
static int check_page_resolver(const epl_opts *opts, const epl_page_input *in,
                               eg_graph *g, epl_summary *sum,
                               const char *place) {
    er_request req;
    er_result rres;
    if (!opts->resolver_profile) return 0;
    if (!in->url || strlen(in->url) > 4096)
        return refuse_page_resolver(g, sum, "Page URL is missing or exceeds limit.", place);
    memset(&req, 0, sizeof req);
    req.kind = ER_LOAD_FILE;
    req.app_path = opts->app_path;
    if (ascii_starts_ci(in->url, "file:")) {
        if (strncmp(in->url, "file:///", 8) != 0 || in->url[8] == '/')
            return refuse_page_resolver(g, sum, "Non-local or malformed file: page URL.", place);
        req.spec = in->url + 7;
    } else if (strstr(in->url, "://")) {
        return 0; /* non-file scheme (e.g. http/https/custom) is outside loadFile rules */
    } else {
        req.spec = in->url;
    }
    if (er_resolve(opts->tree, opts->resolver_profile, &req, &rres) != EG_ACCEPT)
        return refuse_page_resolver(g, sum, "Page resolver rejected request.", place);
    sum->resolver_quirks |= rres.quirks;
    if (rres.status != ER_RESOLVED)
        return refuse_page_resolver(g, sum,
                                    rres.reason ? rres.reason : "Page loadFile resolution refused.",
                                    place);
    if (!in->source || rres.bytes_member != in->source->member)
        return refuse_page_resolver(g, sum,
                                    "Resolved page bytes member does not match page input source.",
                                    place);
    return 0;
}

static int process_pages(const epl_opts *opts, eg_graph *g, epl_summary *sum) {
    for (size_t i = 0; i < opts->npages; i++) {
        const epl_page_input *in = &opts->pages[i];
        const char *place = safe_place(in->url);
        size_t page_index = ET_NONE;
        ej_loaded page_bytes;
        epg_extraction ex;
        epg_result res;
        int rc, cb_rc;
        sum->pages_processed++;
        rc = check_page_resolver(opts, in, g, sum, place);
        if (rc == EG_NOMEM) return EG_NOMEM;
        if (rc == 1) continue;
        rc = add_page_record(g, in, &page_index);
        if (rc == EG_NOMEM) return EG_NOMEM;
        if (rc != EG_ACCEPT) {
            sum->pages_fail_closed++;
            rc = eg_add_unknown_root(g, EG_ROOT_PAGE, ET_NONE, 0, 0,
                                     "Page container record is invalid.",
                                     place);
            if (rc == EG_NOMEM) return EG_NOMEM;
            continue;
        }
        memset(&page_bytes, 0, sizeof page_bytes);
        rc = ej_load_page(opts->tree, in->source, opts->read_limit, &page_bytes);
        if (rc == EJ_LOAD_NOMEM) {
            ej_loaded_free(&page_bytes);
            return EG_NOMEM;
        }
        if (rc != EJ_LOAD_OK) {
            sum->pages_fail_closed++;
            g->source[page_index].edges_complete = 0;
            g->graph_incomplete = 1;
            rc = eg_add_unknown_root(g, EG_ROOT_PAGE, ET_NONE, 0, 0,
                                     page_bytes.why ? page_bytes.why : "Page bytes could not be read.",
                                     place);
            ej_loaded_free(&page_bytes);
            if (rc == EG_NOMEM) return EG_NOMEM;
            continue;
        }
        if (!opts->page_cb) {
            sum->pages_fail_closed++;
            g->source[page_index].edges_complete = 0;
            g->graph_incomplete = 1;
            rc = eg_add_unknown_root(g, EG_ROOT_PAGE, ET_NONE, 0, 0,
                                     "No HTML page extractor is configured.",
                                     place);
            ej_loaded_free(&page_bytes);
            if (rc == EG_NOMEM) return EG_NOMEM;
            continue;
        }
        memset(&ex, 0, sizeof ex);
        cb_rc = opts->page_cb(opts->page_ctx, &page_bytes, in->url, &ex);
        if (cb_rc != 0) {
            sum->pages_fail_closed++;
            g->source[page_index].edges_complete = 0;
            g->graph_incomplete = 1;
            rc = eg_add_unknown_root(g, EG_ROOT_PAGE, ET_NONE, 0, 0,
                                     "HTML page extractor refused this page.",
                                     place);
            ej_loaded_free(&page_bytes);
            if (rc == EG_NOMEM) return EG_NOMEM;
            continue;
        }
        /* Always pass qualified=0 until tree-builder, encoding, and URL gates pass. */
        memset(&res, 0, sizeof res);
        rc = epg_ingest(g, in->source->member, in->url, &page_bytes, &ex, 0, &res);
        ej_loaded_free(&page_bytes);
        if (rc == EG_NOMEM) return EG_NOMEM;
        if (rc != EG_ACCEPT || res.fail_closed) {
            sum->pages_fail_closed++;
            g->source[page_index].edges_complete = 0;
            g->graph_incomplete = 1;
            if (rc != EG_ACCEPT) {
                rc = eg_add_unknown_root(g, EG_ROOT_PAGE, ET_NONE, 0, 0,
                                         "Page ingestion rejected extracted candidates.",
                                         place);
                if (rc == EG_NOMEM) return EG_NOMEM;
            }
        }
        if (rc == EG_ACCEPT) {
            sum->inline_added += res.inline_added;
            sum->external_added += res.external_added;
        }
    }
    return EG_ACCEPT;
}

static int process_javascript(const epl_opts *opts, eg_graph *g, epl_summary *sum) {
    for (size_t i = 0; i < opts->inventory->n; i++) {
        const ej_source *src = &opts->inventory->source[i];
        eg_context_kind ctx;
        ej_loaded js_bytes;
        size_t view = ET_NONE;
        char *json = NULL;
        size_t json_len = 0;
        eja_result jres;
        int rc, cb_rc;

        if (src->member == ET_NONE || src->mode == EJ_PAGE_BYTES) continue;
        if (src->state != EJ_READY ||
            (src->mode != EJ_SCRIPT && src->mode != EJ_MODULE)) {
            sum->js_unread_seeds++;
            continue;
        }
        /* Decision 1: never infer execution realm from ej_mode hint alone. */
        ctx = opts->context_cb ? opts->context_cb(opts->context_ctx, src) : EG_CTX_UNKNOWN;
        if (ctx == EG_CTX_UNKNOWN || (unsigned)ctx > EG_CTX_CHILD) {
            sum->js_unknown_context++;
            continue;
        }
        sum->js_processed++;
        if (src->size > EJA_MAX_JS_BYTES) {
            ej_source unread = *src;
            unread.state = EJ_UNREADABLE;
            unread.why = "JS source exceeds 2 MiB Oxc RSS budget.";
            sum->js_resource_limited++;
            sum->js_failed++;
            g->graph_incomplete = 1;
            rc = eg_add_file(g, &unread, NULL);
            if (rc == EG_NOMEM) return EG_NOMEM;
            continue;
        }
        memset(&js_bytes, 0, sizeof js_bytes);
        rc = ej_load_source(opts->tree, src, opts->read_limit, &js_bytes);
        if (rc == EJ_LOAD_NOMEM) {
            ej_loaded_free(&js_bytes);
            return EG_NOMEM;
        }
        if (rc != EJ_LOAD_OK) {
            ej_source unread = *src;
            unread.state = EJ_UNREADABLE;
            unread.why = js_bytes.why ? js_bytes.why : "Source bytes could not be read.";
            sum->js_failed++;
            rc = eg_add_file(g, &unread, NULL);
            ej_loaded_free(&js_bytes);
            if (rc == EG_NOMEM) return EG_NOMEM;
            continue;
        }
        if (js_bytes.n > EJA_MAX_JS_BYTES) {
            ej_source unread = *src;
            unread.state = EJ_UNREADABLE;
            unread.why = "JS source exceeds 2 MiB Oxc RSS budget.";
            sum->js_resource_limited++;
            sum->js_failed++;
            g->graph_incomplete = 1;
            rc = eg_add_file(g, &unread, NULL);
            ej_loaded_free(&js_bytes);
            if (rc == EG_NOMEM) return EG_NOMEM;
            continue;
        }
        rc = eg_add_context(g, src->member, ctx, NULL, &view);
        if (rc == EG_NOMEM) {
            ej_loaded_free(&js_bytes);
            return EG_NOMEM;
        }
        if (rc != EG_ACCEPT) {
            sum->js_failed++;
            ej_loaded_free(&js_bytes);
            continue;
        }
        if (opts->payload->main_state == EP_OK &&
            src->member == opts->payload->main &&
            (ctx == EG_CTX_COMMONJS || ctx == EG_CTX_MODULE)) {
            (void)eg_qualify_main(g, view, 1);
        }
        if (!opts->js_cb) {
            sum->js_failed++;
            ej_loaded_free(&js_bytes);
            continue;
        }
        cb_rc = opts->js_cb(opts->js_ctx, src, &js_bytes, ctx, &json, &json_len);
        if (cb_rc != 0 || !json) {
            sum->js_failed++;
            g->source[view].edges_complete = 0;
            g->graph_incomplete = 1;
            free(json);
            ej_loaded_free(&js_bytes);
            continue;
        }
        memset(&jres, 0, sizeof jres);
        rc = eja_ingest_json(g, view, &js_bytes, json, json_len, &jres);
        free(json);
        ej_loaded_free(&js_bytes);
        if (rc == EG_NOMEM) return EG_NOMEM;
        if (jres.resource_limited) sum->js_resource_limited++;
        if (rc != EG_ACCEPT || jres.status != EJA_STATUS_COMPLETE) {
            sum->js_failed++;
        } else {
            sum->js_complete++;
        }
        sum->shadowed_kept_unknown += jres.shadowed_kept_unknown;
    }
    return EG_ACCEPT;
}

static const char *skip_ws(const char *p) {
    while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') p++;
    return p;
}

static int parse_paths_array_tail(const char *p) {
    p = skip_ws(p);
    if (*p++ != ',') return -1;
    p = skip_ws(p);
    if (*p++ != '{') return -1;
    p = skip_ws(p);
    if (strncmp(p, "paths", 5) == 0) p += 5;
    else if (strncmp(p, "\"paths\"", 7) == 0) p += 7;
    else if (strncmp(p, "'paths'", 7) == 0) p += 7;
    else return -1;
    p = skip_ws(p);
    if (*p++ != ':') return -1;
    p = skip_ws(p);
    if (*p++ != '[') return -1;
    /* Require a non-empty closed list of plain string literals inside paths:[...]. */
    {
        int count = 0;
        for (;;) {
            char q;
            size_t qlen = 0;
            p = skip_ws(p);
            if (*p == ']') { p++; break; }
            if (*p != '\'' && *p != '"') return -1;
            q = *p++;
            while (*p && *p != q) {
                if (*p == '\\') return -1;
                p++;
                qlen++;
            }
            if (*p++ != q || qlen == 0) return -1;
            count++;
            p = skip_ws(p);
            if (*p == ',') { p++; continue; }
            if (*p == ']') { p++; break; }
            return -1;
        }
        if (count == 0) return -1;
    }
    p = skip_ws(p);
    if (*p == ',') p = skip_ws(p + 1);
    if (*p++ != '}') return -1;
    p = skip_ws(p);
    if (*p == ',') p = skip_ws(p + 1);
    if (*p++ != ')') return -1;
    p = skip_ws(p);
    return *p == '\0' ? 0 : -1;
}

static int extract_quoted_spec(const char *raw, int is_resolve_call,
                               char out[ER_PATH_MAX]) {
    const char *p = raw;
    char q;
    size_t len = 0;

    if (!raw || !raw[0]) return -1;
    if (is_resolve_call) {
        if (strncmp(raw, "require.resolve(", 16) != 0) return -1;
        p = skip_ws(raw + 16);
    }
    if (*p != '\'' && *p != '"') return -1;
    q = *p++;
    while (p[len] && p[len] != q) {
        if (p[len] == '\\') return -1; /* escaped string literal stays unverified */
        if (len + 1 >= ER_PATH_MAX) return -1;
        out[len] = p[len];
        len++;
    }
    if (p[len] != q || len == 0) return -1;
    out[len] = '\0';
    if (is_resolve_call) return parse_paths_array_tail(p + len + 1);
    return p[len + 1] == '\0' ? 0 : -1;
}

static const char *source_base_dir(const epl_opts *opts, size_t member,
                                   char buf[ER_PATH_MAX]) {
    for (size_t i = 0; i < opts->inventory->n; i++) {
        const ej_source *src = &opts->inventory->source[i];
        const char *slash;
        size_t len;
        if (src->member != member || !src->path || !src->path[0]) continue;
        slash = strrchr(src->path, '/');
        if (!slash) break;
        len = (size_t)(slash - src->path);
        if (len == 0 || len >= ER_PATH_MAX) return NULL;
        memcpy(buf, src->path, len);
        buf[len] = '\0';
        return buf;
    }
    return NULL;
}

/* Evaluate resolver rules over JS edges emitted by js_adapter without closing
 * edges_complete or flipping EG_BIND_UNKNOWN. Surfaces ER_RESOLVE_LOAD_MISMATCH
 * and ER_QUIRK_* directly from real eg_graph edges. Note: rule counts are
 * diagnostic only and never prove reachability or absence of shadowed aliases. */
static void check_js_edges_resolver(const epl_opts *opts, const eg_graph *g,
                                    epl_summary *sum) {
    if (!opts->resolver_profile) return;
    for (size_t i = 0; i < g->nedge; i++) {
        const eg_edge *e = &g->edge[i];
        const eg_source *s;
        er_request req;
        er_result rres;
        char spec_buf[ER_PATH_MAX];
        char dir_buf[ER_PATH_MAX];
        const char *raw_spec;

        if (e->total == ET_NONE || e->source >= g->nsource) continue;
        s = &g->source[e->source];
        if (s->member == ET_NONE || s->mode == EJ_PAGE_BYTES ||
            s->context == EG_CTX_UNKNOWN)
            continue;
        if (e->n != 1 || e->first_candidate >= g->ntarget) {
            sum->edges_ambiguous_or_unverified++;
            continue;
        }
        raw_spec = g->target[e->first_candidate].specifier;
        memset(&req, 0, sizeof req);
        req.app_path = opts->app_path;
        req.base_dir = source_base_dir(opts, s->member, dir_buf);

        switch (e->subtype) {
        case EG_SUB_REQUIRE_RESOLVE_OPTS:
            if (s->context != EG_CTX_COMMONJS ||
                extract_quoted_spec(raw_spec, 1, spec_buf) != 0) {
                sum->edges_ambiguous_or_unverified++;
                continue;
            }
            req.kind = ER_CJS_RESOLVE_PATHS_OPT;
            req.spec = spec_buf;
            break;
        case EG_SUB_REQUIRE:
        case EG_SUB_REQUIRE_RESOLVE:
            if (s->context != EG_CTX_COMMONJS ||
                extract_quoted_spec(raw_spec, 0, spec_buf) != 0) {
                sum->edges_ambiguous_or_unverified++;
                continue;
            }
            req.kind = ER_CJS_REQUIRE;
            req.spec = spec_buf;
            break;
        case EG_SUB_DYNAMIC_IMPORT:
            if (s->context != EG_CTX_MODULE ||
                !opts->resolver_profile->run_as_node ||
                extract_quoted_spec(raw_spec, 0, spec_buf) != 0) {
                sum->edges_ambiguous_or_unverified++;
                continue;
            }
            req.kind = ER_ESM_DYNAMIC_IMPORT;
            req.spec = spec_buf;
            break;
        default:
            sum->edges_ambiguous_or_unverified++;
            continue;
        }
        if (er_resolve(opts->tree, opts->resolver_profile, &req, &rres) != EG_ACCEPT) {
            sum->edges_ambiguous_or_unverified++;
            continue;
        }
        sum->resolver_quirks |= rres.quirks;
        if (rres.status == ER_RESOLVED) sum->edges_resolved_by_rule++;
        else if (rres.status == ER_MISSING) sum->edges_missing++;
        else if (rres.status == ER_RESOLVE_LOAD_MISMATCH) sum->edges_resolve_load_mismatch++;
        else if (rres.status == ER_URL_ONLY_UNPROVEN) sum->edges_url_only_unproven++;
        else sum->edges_ambiguous_or_unverified++;
    }
}

int epl_run(const epl_opts *opts, eg_graph *g, epl_summary *summary) {
    int rc;
    if (!opts || !opts->tree || !opts->payload || !opts->inventory ||
        (opts->npages && !opts->pages) || !g || !summary)
        return EG_INVALID;
    memset(summary, 0, sizeof *summary);
    summary->resolver_quirks = er_profile_quirks(opts->resolver_profile);
    rc = eg_init(g, opts->inventory, opts->payload);
    if (rc != EG_ACCEPT) return rc;
    summary->files_indexed = g->nsource;

    rc = process_pages(opts, g, summary);
    if (rc != EG_ACCEPT) { eg_free(g); return rc; }

    rc = process_javascript(opts, g, summary);
    if (rc != EG_ACCEPT) { eg_free(g); return rc; }

    check_js_edges_resolver(opts, g, summary);

    rc = eg_evaluate(g);
    if (rc != EG_ACCEPT) { eg_free(g); return rc; }
    summary->graph_incomplete = g->graph_incomplete;
    summary->outside = g->outside;
    summary->norigin = g->norigin;
    return EG_ACCEPT;
}
