/* electron_e2e_test.c -- end-to-end Piece 3 harness:
 * inventory -> Lexbor page JSON -> Oxc js_adapter -> resolver -> pipeline -> eg_graph.
 * Accepts optional live parser JSON paths via DRYDOCK_E2E_{PAGE,CJS,ESM}_JSON;
 * otherwise uses pinned JSON captured from live lexbor_gate_mac / drydock-oxc-gate. */
#include "electron/pipeline.h"
#include "electron/resolver.h"

#include <CommonCrypto/CommonDigest.h>
#include <assert.h>
#include <jansson.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static void write_file(const char *path, const void *data, size_t n) {
    FILE *f = fopen(path, "wb");
    assert(f && (!n || fwrite(data, 1, n, f) == n) && fclose(f) == 0);
}

static char *slurp_file(const char *path, size_t *out_n) {
    FILE *f = fopen(path, "rb");
    long sz;
    char *buf;
    assert(f);
    assert(fseek(f, 0, SEEK_END) == 0);
    sz = ftell(f);
    assert(sz >= 0 && fseek(f, 0, SEEK_SET) == 0);
    buf = malloc((size_t)sz + 1);
    assert(buf);
    if (sz) assert(fread(buf, 1, (size_t)sz, f) == (size_t)sz);
    buf[sz] = '\0';
    fclose(f);
    *out_n = (size_t)sz;
    return buf;
}

static void sha256_bytes(const void *data, size_t n, unsigned char out[32]) {
    CC_SHA256(data, (CC_LONG)n, out);
}

static int json_u64(json_t *obj, const char *key, size_t *out) {
    json_t *v = json_object_get(obj, key);
    if (!json_is_integer(v) || json_integer_value(v) < 0) return -1;
    *out = (size_t)json_integer_value(v);
    return 0;
}

static int json_flag_strict(json_t *obj, const char *key) {
    json_t *v = json_object_get(obj, key);
    assert(json_is_integer(v));
    return json_integer_value(v) != 0;
}

typedef struct {
    const char *page_json;
    size_t page_json_len;
    const char *cjs_json;
    size_t cjs_json_len;
    const char *esm_json;
    size_t esm_json_len;
    const char *resolve_opts_json;
    size_t resolve_opts_json_len;
    const char *hazards_json;
    size_t hazards_json_len;
    epg_candidate cands[16];
} e2e_ctx;

/* Parse Lexbor v3.0.0 lexbor_gate_mac JSON output into epg_extraction. */
static int lexbor_json_page_cb(void *vctx, const ej_loaded *pb,
                               const char *url, epg_extraction *ex) {
    e2e_ctx *ctx = (e2e_ctx *)vctx;
    json_error_t err;
    json_t *root, *arr, *flags, *prescan;
    size_t i, n, byte_count = 0, bom_val = 0;
    (void)url;
    root = json_loadb(ctx->page_json, ctx->page_json_len, JSON_REJECT_DUPLICATES, &err);
    assert(root && json_is_object(root));
    assert(json_u64(root, "bytes", &byte_count) == 0 && pb->n == byte_count);
    assert(json_u64(root, "bom", &bom_val) == 0);
    ex->bom = bom_val == 0 ? EPG_BOM_NONE : EPG_BOM_OTHER;
    prescan = json_object_get(root, "prescan");
    ex->charset_safe = json_is_string(prescan) &&
                       (strcmp(json_string_value(prescan), "utf-8") == 0 ||
                        strcmp(json_string_value(prescan), "none") == 0);
    flags = json_object_get(root, "flags");
    assert(json_is_object(flags));
    ex->ok = json_flag_strict(flags, "ok");
    ex->flags = 0;
    if (json_flag_strict(flags, "noscript")) ex->flags |= EPG_FLAG_NOSCRIPT;
    if (json_flag_strict(flags, "iframe_srcdoc")) ex->flags |= EPG_FLAG_IFRAME_SRCDOC;
    if (json_flag_strict(flags, "base")) ex->flags |= EPG_FLAG_BASE;
    if (json_flag_strict(flags, "meta_refresh")) ex->flags |= EPG_FLAG_META_REFRESH;
    if (json_flag_strict(flags, "event_attr")) ex->flags |= EPG_FLAG_EVENT_ATTR;
    if (json_flag_strict(flags, "js_url")) ex->flags |= EPG_FLAG_JS_URL;
    if (json_flag_strict(flags, "object_embed")) ex->flags |= EPG_FLAG_OBJECT_EMBED;
    if (json_flag_strict(flags, "template")) ex->flags |= EPG_FLAG_TEMPLATE;
    if (json_flag_strict(flags, "webview")) ex->flags |= EPG_FLAG_WEBVIEW;
    if (json_flag_strict(flags, "malformed_script_end")) ex->flags |= EPG_FLAG_MALFORMED_SCRIPT_END;
    if (json_flag_strict(flags, "unclosed_script")) ex->flags |= EPG_FLAG_UNCLOSED_SCRIPT;
    if (json_object_get(flags, "foreign_content") &&
        json_flag_strict(flags, "foreign_content")) ex->flags |= EPG_FLAG_FOREIGN_CONTENT;
    if (json_object_get(flags, "meta_content_type") &&
        json_flag_strict(flags, "meta_content_type")) ex->flags |= EPG_FLAG_META_CONTENT_TYPE;
    if (json_object_get(flags, "duplicate_src") &&
        json_flag_strict(flags, "duplicate_src")) ex->flags |= EPG_FLAG_DUPLICATE_SRC;

    arr = json_object_get(root, "candidates");
    assert(json_is_array(arr));
    n = json_array_size(arr);
    assert(n <= sizeof ctx->cands / sizeof ctx->cands[0]);
    for (i = 0; i < n; i++) {
        json_t *c = json_array_get(arr, i);
        json_t *kv, *tv;
        const char *kind;
        assert(json_is_object(c));
        kv = json_object_get(c, "kind");
        assert(json_is_string(kv));
        kind = json_string_value(kv);
        memset(&ctx->cands[i], 0, sizeof ctx->cands[i]);
        tv = json_object_get(c, "script_type");
        if (!tv || !json_is_string(tv)) {
            ctx->cands[i].script_type = EPG_SCRIPT_UNKNOWN;
        } else if (strcmp(json_string_value(tv), "classic") == 0) {
            ctx->cands[i].script_type = EPG_SCRIPT_CLASSIC;
        } else if (strcmp(json_string_value(tv), "module") == 0) {
            ctx->cands[i].script_type = EPG_SCRIPT_MODULE;
        } else {
            ctx->cands[i].script_type = EPG_SCRIPT_UNKNOWN;
        }
        if (strcmp(kind, "external") == 0) {
            ctx->cands[i].kind = EPG_CAND_EXTERNAL;
            assert(json_u64(c, "tag_start", &ctx->cands[i].tag_start) == 0);
            assert(json_u64(c, "tag_end", &ctx->cands[i].tag_end) == 0);
            assert(json_u64(c, "name_start", &ctx->cands[i].name_start) == 0);
            assert(json_u64(c, "name_end", &ctx->cands[i].name_end) == 0);
            assert(json_u64(c, "value_start", &ctx->cands[i].value_start) == 0);
            assert(json_u64(c, "value_end", &ctx->cands[i].value_end) == 0);
        } else if (strcmp(kind, "inline") == 0) {
            ctx->cands[i].kind = EPG_CAND_INLINE;
            assert(json_u64(c, "tag_start", &ctx->cands[i].tag_start) == 0);
            assert(json_u64(c, "body_start", &ctx->cands[i].body_start) == 0);
            assert(json_u64(c, "body_end", &ctx->cands[i].body_end) == 0);
        } else {
            assert(0 && "unknown Lexbor candidate kind");
        }
    }
    ex->candidates = ctx->cands;
    ex->n = n;
    json_decref(root);
    return 0;
}

static eg_context_kind e2e_context_cb(void *ctx, const ej_source *src) {
    (void)ctx;
    if (src->member == 5) return EG_CTX_COMMONJS;
    if (src->member == 6) return EG_CTX_MODULE;
    return EG_CTX_UNKNOWN;
}

static int e2e_js_cb(void *vctx, const ej_source *src, const ej_loaded *bytes,
                     eg_context_kind context, char **out_json, size_t *out_len) {
    e2e_ctx *ctx = (e2e_ctx *)vctx;
    const char *raw = NULL;
    size_t len = 0;
    (void)bytes;
    if (src->member == 5 && context == EG_CTX_COMMONJS) {
        raw = ctx->cjs_json;
        len = ctx->cjs_json_len;
    } else if (src->member == 6 && context == EG_CTX_MODULE) {
        raw = ctx->esm_json;
        len = ctx->esm_json_len;
    } else if (src->member == 11 && context == EG_CTX_COMMONJS) {
        raw = ctx->resolve_opts_json;
        len = ctx->resolve_opts_json_len;
    } else if (src->member == 13 && context == EG_CTX_COMMONJS) {
        raw = ctx->hazards_json;
        len = ctx->hazards_json_len;
    } else {
        return -1;
    }
    *out_json = malloc(len + 1);
    assert(*out_json);
    memcpy(*out_json, raw, len);
    (*out_json)[len] = '\0';
    *out_len = len;
    return 0;
}

static void hash_str(CC_SHA256_CTX *h, const char *s) {
    size_t len = s ? strlen(s) : 0;
    int present = s != NULL;
    CC_SHA256_Update(h, &present, sizeof present);
    CC_SHA256_Update(h, &len, sizeof len);
    if (len) CC_SHA256_Update(h, s, (CC_LONG)len);
}

static void hash_origin(CC_SHA256_CTX *h, const eg_origin *o) {
    char buf[160];
    int n = snprintf(buf, sizeof buf, "O:%d:%d:%zu:%zu:%zu\n",
                     (int)o->kind, (int)o->root_kind, o->source, o->start, o->end);
    assert(n > 0 && (size_t)n < sizeof buf);
    CC_SHA256_Update(h, buf, (CC_LONG)n);
    hash_str(h, o->reason);
    hash_str(h, o->place);
}

/* Produce a deterministic canonical snapshot digest for graph + summary. */
static void graph_digest(const eg_graph *g, const epl_summary *sum,
                         unsigned char out[32]) {
    CC_SHA256_CTX h;
    size_t i;
    char hdr[1024];
    int n;

    CC_SHA256_Init(&h);
    n = snprintf(hdr, sizeof hdr,
                 "s=%zu e=%zu t=%zu o=%zu uo=%zu rc=%d mm=%d rl=%d ms=%zu inc=%d out=%d "
                 "fi=%zu js=%zu/%zu/%zu/%zu/%zu/%zu sh=%zu pg=%zu/%zu/%zu "
                 "er=%zu/%zu/%zu/%zu/%zu ext=%zu inl=%zu no=%zu q=%u\n",
                 g->nsource, g->nedge, g->ntarget, g->norigin, g->nunknown_root,
                 g->roots_complete, g->missing_main, g->root_loss, g->main_source,
                 g->graph_incomplete, g->outside,
                 sum->files_indexed, sum->js_processed, sum->js_complete,
                 sum->js_failed, sum->js_resource_limited,
                 sum->js_unread_seeds, sum->js_unknown_context,
                 sum->shadowed_kept_unknown,
                 sum->pages_processed, sum->pages_fail_closed,
                 sum->pages_resolver_refused,
                 sum->edges_resolved_by_rule, sum->edges_missing,
                 sum->edges_resolve_load_mismatch, sum->edges_url_only_unproven,
                 sum->edges_ambiguous_or_unverified,
                 sum->external_added, sum->inline_added, sum->norigin,
                 sum->resolver_quirks);
    assert(n > 0 && (size_t)n < sizeof hdr);
    CC_SHA256_Update(&h, hdr, (CC_LONG)n);
    hash_str(&h, g->main_place);
    for (i = 0; i < g->nsource; i++) {
        const eg_source *s = &g->source[i];
        int m = snprintf(hdr, sizeof hdr, "S:%zu:%zu:%zu:%zu:%d:%d:%zu:%d:%u:%u:%u:%u\n",
                         s->member, s->page_member, s->page_start, s->page_end,
                         (int)s->context, (int)s->mode, s->size, (int)s->state,
                         s->root, s->has_other_root, s->edges_complete, s->may_reach);
        assert(m > 0 && (size_t)m < sizeof hdr);
        CC_SHA256_Update(&h, hdr, (CC_LONG)m);
        CC_SHA256_Update(&h, s->sha256, 32);
        hash_str(&h, s->page_url);
        hash_str(&h, s->context_key);
        hash_str(&h, s->why);
    }
    for (i = 0; i < g->nedge; i++) {
        const eg_edge *e = &g->edge[i];
        int m = snprintf(hdr, sizeof hdr, "E:%zu:%zu:%zu:%zu:%zu:%zu:%d:%d:%u:%u:%u\n",
                         e->source, e->start, e->end, e->first_candidate,
                         e->n, e->total, (int)e->call, (int)e->subtype,
                         e->unknown, e->resource_limited, e->external_unread);
        assert(m > 0 && (size_t)m < sizeof hdr);
        CC_SHA256_Update(&h, hdr, (CC_LONG)m);
    }
    for (i = 0; i < g->ntarget; i++) {
        const eg_target *t = &g->target[i];
        int m = snprintf(hdr, sizeof hdr, "T:%d:%zu\n", (int)t->binding, t->target);
        assert(m > 0 && (size_t)m < sizeof hdr);
        CC_SHA256_Update(&h, hdr, (CC_LONG)m);
        hash_str(&h, t->specifier);
    }
    for (i = 0; i < g->norigin; i++) hash_origin(&h, &g->origin[i]);
    for (i = 0; i < g->nunknown_root; i++) hash_origin(&h, &g->unknown_root[i]);
    CC_SHA256_Final(out, &h);
}

static void init_dir_member(et_member *m, const char *path, size_t parent) {
    memset(m, 0, sizeof *m);
    m->path = (char *)path;
    m->raw = (char *)path;
    m->parent = parent;
    m->archive = ET_NONE;
    m->twin = ET_NONE;
    m->source = ET_NONE;
    m->kind = MW_DIR;
}

static void init_file_member(et_member *m, const char *path, size_t parent,
                             const char *disk_path, const char *bytes, size_t n) {
    write_file(disk_path, bytes, n);
    memset(m, 0, sizeof *m);
    m->path = (char *)path;
    m->raw = (char *)path;
    m->parent = parent;
    m->archive = ET_NONE;
    m->twin = ET_NONE;
    m->source = ET_NONE;
    m->kind = MW_OPAQUE;
    m->size = n;
    sha256_bytes(bytes, n, m->sha256);
}

static void verify_fail_closed_verdicts(const et_tree *t, const eg_graph *g,
                                        size_t js_view, const ej_loaded *js_bytes) {
    er_profile e4 = { ER_VER_4, ER_CASE_SENSITIVE, 0, 0 };
    er_profile e44_node = { ER_VER_44, ER_CASE_UNKNOWN, 1, 1 };
    er_profile e44_elec = { ER_VER_44, ER_CASE_SENSITIVE, 0, 0 };
    er_request req;
    er_result r;
    eg_graph tmp;
    ej_inventory v;
    ej_source s;
    ep_payload p;

    /* 1. ER_AMBIGUOUS + ER_QUIRK_CROSS_HOST_CASE_AMBIGUOUS (Case.html vs case.html). */
    memset(&req, 0, sizeof req);
    req.kind = ER_LOAD_FILE;
    req.spec = "/pages/case.html";
    assert(er_resolve(t, &e44_node, &req, &r) == EG_ACCEPT);
    assert(r.status == ER_AMBIGUOUS);
    assert(r.quirks & ER_QUIRK_CROSS_HOST_CASE_AMBIGUOUS);

    /* 2. ER_RESOLVE_LOAD_MISMATCH + ER_QUIRK_RESOLVE_PATHS_OPT_FAILS_REL (Electron 4). */
    req.kind = ER_CJS_RESOLVE_PATHS_OPT;
    req.spec = "./noext";
    req.base_dir = "modules";
    assert(er_resolve(t, &e4, &req, &r) == EG_ACCEPT);
    assert(r.status == ER_RESOLVE_LOAD_MISMATCH);
    assert(r.quirks & ER_QUIRK_RESOLVE_PATHS_OPT_FAILS_REL);

    /* 3. ER_URL_ONLY_UNPROVEN + ER_QUIRK_IMPORT_META_RESOLVE_NONEXISTENT (Electron 44). */
    req.kind = ER_ESM_IMPORT_META_RESOLVE;
    req.spec = "./missing.js";
    req.base_dir = "modules";
    assert(er_resolve(t, &e44_node, &req, &r) == EG_ACCEPT);
    assert(r.status == ER_URL_ONLY_UNPROVEN);
    assert(r.quirks & ER_QUIRK_IMPORT_META_RESOLVE_NONEXISTENT);

    /* 4. ER_UNVERIFIED (non-run-as-node ESM & ASAR). */
    req.kind = ER_ESM_DYNAMIC_IMPORT;
    req.spec = "./exact.mjs";
    assert(er_resolve(t, &e44_elec, &req, &r) == EG_ACCEPT);
    assert(r.status == ER_UNVERIFIED);
    assert(strcmp(r.rule_id, "unverified-non-node-esm") == 0);

    req.kind = ER_LOAD_FILE;
    req.spec = "/app.asar/index.html";
    assert(er_resolve(t, &e44_node, &req, &r) == EG_ACCEPT);
    assert(r.status == ER_UNVERIFIED);
    assert(strcmp(r.rule_id, "unverified-asar-unpacked") == 0);

    /* 5. Confirm graph stayed incomplete with shadowed require and dynamic_import kept EG_BIND_UNKNOWN. */
    assert(js_view != ET_NONE);
    assert(g->source[js_view].edges_complete == 0);
    assert(g->source[js_view].first_edge != ET_NONE);
    assert(g->edge[g->source[js_view].first_edge].unknown == 1);
    assert(g->target[g->edge[g->source[js_view].first_edge].first_candidate].binding == EG_BIND_UNKNOWN);
    {
        size_t esm_view = eg_find_context(g, 6, EG_CTX_MODULE, NULL);
        size_t eidx;
        assert(esm_view != ET_NONE);
        assert(g->source[esm_view].edges_complete == 0);
        eidx = g->source[esm_view].first_edge;
        assert(eidx != ET_NONE);
        assert(g->edge[eidx].call == EG_DYNAMIC_IMPORT && g->edge[eidx].unknown == 1 &&
               g->edge[eidx].start == 7 && g->edge[eidx].end == 21 &&
               g->edge[eidx].n == 1 && g->edge[eidx].next == ET_NONE);
        assert(g->target[g->edge[eidx].first_candidate].binding == EG_BIND_UNKNOWN);
        assert(strcmp(g->target[g->edge[eidx].first_candidate].specifier, "'./missing.js'") == 0);
    }
    assert(g->graph_incomplete == 1 && g->outside == 1);

    /* 6. Confirm er_record_fact keeps ER_URL_ONLY_UNPROVEN unknown even if qualified=1. */
    memset(&s, 0, sizeof s);
    s.member = 5; s.path = "main.js"; s.size = js_bytes->n;
    memcpy(s.sha256, g->source[js_view].sha256, 32);
    s.mode = EJ_SCRIPT; s.state = EJ_READY;
    memset(&v, 0, sizeof v); v.source = &s; v.n = 1; v.graph_incomplete = 1;
    memset(&p, 0, sizeof p); p.main = 5; p.main_state = EP_OK;
    assert(eg_init(&tmp, &v, &p) == EG_ACCEPT);
    req.kind = ER_ESM_IMPORT_META_RESOLVE;
    req.spec = "./missing.js";
    req.base_dir = "modules";
    assert(er_resolve(t, &e44_node, &req, &r) == EG_ACCEPT);
    assert(er_record_fact(&tmp, 0, js_bytes, 0, 10, EG_DYNAMIC_IMPORT,
                          "./missing.js", &r, 1) == EG_ACCEPT);
    assert(tmp.nedge == 1 && tmp.edge[0].unknown == 1);
    assert(tmp.target[0].binding == EG_BIND_UNKNOWN);
    eg_free(&tmp);
}

static eg_context_kind e4_context_cb(void *ctx, const ej_source *src) {
    (void)ctx;
    return src->member == 11 ? EG_CTX_COMMONJS : EG_CTX_UNKNOWN;
}

static void verify_e4_pipeline_resolve_mismatch(const et_tree *t,
                                                 const ej_source *e4_src,
                                                 e2e_ctx *ctx) {
    ej_inventory inv;
    ep_payload payload;
    er_profile e4 = { ER_VER_4, ER_CASE_SENSITIVE, 0, 0 };
    epl_opts opts;
    eg_graph g;
    epl_summary sum;
    size_t view, eidx;

    memset(&inv, 0, sizeof inv);
    inv.source = (ej_source *)e4_src;
    inv.n = 1;
    inv.graph_incomplete = 1;
    memset(&payload, 0, sizeof payload);
    payload.main = 11;
    payload.main_state = EP_OK;
    memset(&opts, 0, sizeof opts);
    opts.tree = t;
    opts.payload = &payload;
    opts.inventory = &inv;
    opts.read_limit = (size_t)64 << 20;
    opts.context_cb = e4_context_cb;
    opts.js_cb = e2e_js_cb;
    opts.js_ctx = ctx;
    opts.resolver_profile = &e4;
    opts.app_path = "app";

    assert(epl_run(&opts, &g, &sum) == EG_ACCEPT);
    assert(sum.js_processed == 1 && sum.js_complete == 1 && sum.js_failed == 0);
    assert(sum.edges_resolve_load_mismatch == 1 &&
           sum.edges_resolved_by_rule == 0 && sum.edges_missing == 0 &&
           sum.edges_url_only_unproven == 0 &&
           sum.edges_ambiguous_or_unverified == 0);
    assert(sum.resolver_quirks & ER_QUIRK_RESOLVE_PATHS_OPT_FAILS_REL);
    assert(sum.resolver_quirks & ER_QUIRK_NO_GLOBALTHIS);
    assert(sum.resolver_quirks & ER_QUIRK_PRELOAD_ERROR_SILENT);
    assert(sum.graph_incomplete == 1 && sum.outside == 1);
    view = eg_find_context(&g, 11, EG_CTX_COMMONJS, NULL);
    assert(view != ET_NONE && g.source[view].edges_complete == 0);
    eidx = g.source[view].first_edge;
    assert(eidx != ET_NONE && g.edge[eidx].call == EG_REQUIRE &&
           g.edge[eidx].subtype == EG_SUB_REQUIRE_RESOLVE_OPTS &&
           g.edge[eidx].unknown == 1 &&
           g.target[g.edge[eidx].first_candidate].binding == EG_BIND_UNKNOWN);
    eg_free(&g);
}

static eg_context_kind e4_edge_ctx(void *ctx, const ej_source *src) {
    (void)ctx;
    return src->member == 12 ? EG_CTX_COMMONJS : EG_CTX_UNKNOWN;
}

static int e4_edge_js_cb(void *ctx, const ej_source *src, const ej_loaded *bytes,
                         eg_context_kind context, char **out_json, size_t *out_len) {
    static const char j[] =
        "{\"status\":\"complete\",\"sites\":["
        "{\"kind\":\"require_resolve_opts\",\"binding\":\"unresolved\",\"start\":0,\"end\":42},"
        "{\"kind\":\"require\",\"binding\":\"bound\",\"start\":51,\"end\":65},"
        "{\"kind\":\"require\",\"binding\":\"bound\",\"start\":75,\"end\":84},"
        "{\"kind\":\"require_resolve_opts\",\"binding\":\"unresolved\",\"start\":86,\"end\":123}"
        "]}\n";
    (void)ctx; (void)src; (void)bytes; (void)context;
    *out_json = strdup(j);
    *out_len = strlen(j);
    return *out_json ? 0 : -1;
}

static void verify_pipeline_resolver_edge_cases(const et_tree *t,
                                                  const ej_source *src12) {
    ej_inventory inv;
    ep_payload payload;
    er_profile e4 = { ER_VER_4, ER_CASE_SENSITIVE, 0, 0 };
    epl_opts opts;
    eg_graph g;
    epl_summary sum;

    memset(&inv, 0, sizeof inv);
    inv.source = (ej_source *)src12;
    inv.n = 1;
    inv.graph_incomplete = 1;
    memset(&payload, 0, sizeof payload);
    payload.main = 12;
    payload.main_state = EP_OK;
    memset(&opts, 0, sizeof opts);
    opts.tree = t;
    opts.payload = &payload;
    opts.inventory = &inv;
    opts.read_limit = (size_t)64 << 20;
    opts.context_cb = e4_edge_ctx;
    opts.js_cb = e4_edge_js_cb;
    opts.resolver_profile = &e4;
    opts.app_path = "app";

    assert(epl_run(&opts, &g, &sum) == EG_ACCEPT);
    assert(sum.edges_ambiguous_or_unverified == 2); /* dynamic +x AND empty paths:[] */
    assert(sum.edges_missing == 1);                 /* require('./missing.js') */
    assert(sum.edges_resolved_by_rule == 1);        /* require('./noext') -> noext.js */
    assert(sum.edges_resolve_load_mismatch == 0 && sum.edges_url_only_unproven == 0);
    assert(sum.graph_incomplete == 1 && sum.outside == 1);
    eg_free(&g);
}

static eg_context_kind e4_hazards_ctx(void *ctx, const ej_source *src) {
    (void)ctx;
    return src->member == 13 ? EG_CTX_COMMONJS : EG_CTX_UNKNOWN;
}

static void verify_pipeline_hazards(const et_tree *t, const ej_source *src13,
                                    e2e_ctx *ctx) {
    ej_inventory inv;
    ep_payload payload;
    er_profile e44 = { ER_VER_44, ER_CASE_SENSITIVE, 0, 0 };
    epl_opts opts;
    eg_graph g;
    epl_summary sum;
    size_t view, count = 0;
    int saw_eval = 0, saw_fn = 0, saw_with = 0, saw_creq = 0;

    memset(&inv, 0, sizeof inv);
    inv.source = (ej_source *)src13;
    inv.n = 1;
    inv.graph_incomplete = 1;
    memset(&payload, 0, sizeof payload);
    payload.main = 13;
    payload.main_state = EP_OK;
    memset(&opts, 0, sizeof opts);
    opts.tree = t;
    opts.payload = &payload;
    opts.inventory = &inv;
    opts.read_limit = (size_t)64 << 20;
    opts.context_cb = e4_hazards_ctx;
    opts.js_cb = e2e_js_cb;
    opts.js_ctx = ctx;
    opts.resolver_profile = &e44;
    opts.app_path = "app";

    assert(epl_run(&opts, &g, &sum) == EG_ACCEPT);
    assert(sum.js_processed == 1 && sum.js_complete == 1 && sum.js_failed == 0);
    assert(sum.edges_ambiguous_or_unverified == 10 &&
           sum.edges_resolved_by_rule == 0 && sum.edges_missing == 0 &&
           sum.edges_resolve_load_mismatch == 0 && sum.edges_url_only_unproven == 0);
    assert(sum.graph_incomplete == 1 && sum.outside == 1);
    view = eg_find_context(&g, 13, EG_CTX_COMMONJS, NULL);
    assert(view != ET_NONE && g.source[view].edges_complete == 0);
    for (size_t e = g.source[view].first_edge; e != ET_NONE; e = g.edge[e].next) {
        assert(g.edge[e].unknown == 1);
        assert(g.target[g.edge[e].first_candidate].binding == EG_BIND_UNKNOWN);
        if (g.edge[e].subtype == EG_SUB_EVAL) saw_eval++;
        else if (g.edge[e].subtype == EG_SUB_FUNCTION_CTOR) saw_fn++;
        else if (g.edge[e].subtype == EG_SUB_WITH_STMT) saw_with++;
        else if (g.edge[e].subtype == EG_SUB_COMPUTED_REQUIRE) saw_creq++;
        count++;
    }
    assert(count == 10 && saw_eval == 3 && saw_fn == 2 && saw_with == 1 && saw_creq == 4);
    eg_free(&g);
}

typedef struct {
    const char *index_json;
    size_t index_json_len;
    const char *main_json;
    size_t main_json_len;
    const char *preload_json;
    size_t preload_json_len;
    const char *helper_json;
    size_t helper_json_len;
    const char *worker_json;
    size_t worker_json_len;
    epg_candidate cands[16];
    int big_js_cb_called;
} app_ctx;

static int app_page_cb(void *vctx, const ej_loaded *pb,
                       const char *url, epg_extraction *ex) {
    app_ctx *actx = (app_ctx *)vctx;
    e2e_ctx tmp;
    int rc;
    memset(&tmp, 0, sizeof tmp);
    tmp.page_json = actx->index_json;
    tmp.page_json_len = actx->index_json_len;
    rc = lexbor_json_page_cb(&tmp, pb, url, ex);
    memcpy(actx->cands, tmp.cands, sizeof actx->cands);
    ex->candidates = actx->cands;
    return rc;
}

static eg_context_kind app_context_cb(void *ctx, const ej_source *src) {
    (void)ctx;
    if (src->member == 2 || src->member == 4 || src->member == 6) return EG_CTX_COMMONJS;
    if (src->member == 3) return EG_CTX_PRELOAD;
    if (src->member == 5) return EG_CTX_WORKER;
    return EG_CTX_UNKNOWN;
}

static int app_js_cb(void *vctx, const ej_source *src, const ej_loaded *bytes,
                     eg_context_kind context, char **out_json, size_t *out_len) {
    app_ctx *actx = (app_ctx *)vctx;
    const char *raw = NULL;
    size_t len = 0;
    (void)bytes; (void)context;
    if (src->member == 2) { raw = actx->main_json; len = actx->main_json_len; }
    else if (src->member == 3) { raw = actx->preload_json; len = actx->preload_json_len; }
    else if (src->member == 4) { raw = actx->helper_json; len = actx->helper_json_len; }
    else if (src->member == 5) { raw = actx->worker_json; len = actx->worker_json_len; }
    else if (src->member == 6) {
        actx->big_js_cb_called = 1;
        return -1;
    } else {
        return -1;
    }
    *out_json = malloc(len + 1);
    assert(*out_json);
    memcpy(*out_json, raw, len);
    (*out_json)[len] = '\0';
    *out_len = len;
    return 0;
}

static char *maybe_slurp_dir(const char *dir, const char *name,
                             const char *fallback, size_t fallback_len,
                             const char **out_ptr, size_t *out_len) {
    char path[512];
    char *heap;
    if (dir && dir[0]) {
        int n = snprintf(path, sizeof path, "%s/%s", dir, name);
        assert(n > 0 && (size_t)n < sizeof path);
        heap = slurp_file(path, out_len);
        *out_ptr = heap;
        return heap;
    }
    *out_ptr = fallback;
    *out_len = fallback_len;
    return NULL;
}

/* Realistic multi-file Electron app fixture: main.js, preload.js, index.html,
 * helper.js, worker.js, eval hazard, require.resolve(...,{paths}), and a >2 MiB JS file. */
static void verify_multi_file_app(void) {
    static const char index_html[] =
        "<!doctype html><meta charset=\"utf-8\">"
        "<script src=\"helper.js\"></script><script>window.__inline=1;</script>\n";
    static const char main_js[] =
        "const h=require('./helper');"
        "require.resolve('./helper',{paths:['.']});"
        "eval('1');\n";
    static const char preload_js[] =
        "window.__preload=require('./helper');\n";
    static const char helper_js[] =
        "module.exports={ok:true};\n";
    static const char worker_js[] =
        "importScripts('./helper.js');\n";

    static const char def_index_json[] =
        "{\"status\":\"incomplete\",\"coverage\":false,\"bytes\":106,\"bom\":0,"
        "\"prescan\":\"utf-8\",\"candidates\":["
        "{\"kind\":\"external\",\"script_type\":\"classic\",\"tag_start\":37,\"tag_end\":44,\"name_start\":45,"
        "\"name_end\":48,\"value_start\":50,\"value_end\":59,\"raw_value\":\"helper.js\"},"
        "{\"kind\":\"inline\",\"script_type\":\"classic\",\"tag_start\":70,\"body_start\":78,\"body_end\":96}],"
        "\"flags\":{\"noscript\":0,\"iframe_srcdoc\":0,\"base\":0,\"meta_refresh\":0,"
        "\"event_attr\":0,\"js_url\":0,\"object_embed\":0,\"template\":0,\"webview\":0,"
        "\"malformed_script_end\":0,\"unclosed_script\":0,\"foreign_content\":0,"
        "\"meta_content_type\":0,\"duplicate_src\":0,\"ok\":1}}\n";
    static const char def_main_json[] =
        "{\"status\":\"complete\",\"sites\":["
        "{\"kind\":\"require\",\"binding\":\"unresolved\",\"start\":16,\"end\":26},"
        "{\"kind\":\"require_resolve_opts\",\"binding\":\"unresolved\",\"start\":28,\"end\":69},"
        "{\"kind\":\"eval\",\"binding\":\"unresolved\",\"start\":70,\"end\":79}]}\n";
    static const char def_preload_json[] =
        "{\"status\":\"complete\",\"sites\":["
        "{\"kind\":\"require\",\"binding\":\"bound\",\"start\":25,\"end\":35}]}\n";
    static const char def_helper_json[] =
        "{\"status\":\"complete\",\"sites\":[]}\n";
    static const char def_worker_json[] =
        "{\"status\":\"complete\",\"sites\":["
        "{\"kind\":\"import_scripts\",\"binding\":\"unresolved\",\"start\":0,\"end\":28}]}\n";

    size_t over_n = (size_t)EJA_MAX_JS_BYTES + 1;
    unsigned char *big_js = malloc(over_n);
    const char *tmpdir = getenv("TMPDIR");
    char root[512];
    char p_app[1024], p_idx[1024], p_main[1024], p_pre[1024], p_hlp[1024], p_wrk[1024], p_big[1024];
    struct stat st;
    et_member m[8];
    et_tree t;
    ej_source inv_src[5], page_src;
    ej_inventory inv;
    ep_payload payload;
    epl_page_input pin;
    app_ctx actx;
    const char *dir = getenv("DRYDOCK_E2E_APP_JSON_DIR");
    char *h1, *h2, *h3, *h4, *h5;
    er_profile e4 = { ER_VER_4, ER_CASE_SENSITIVE, 0, 0 };
    epl_opts opts;
    eg_graph g1, g2;
    epl_summary s1, s2;
    unsigned char d1[32], d2[32];

    assert(big_js);
    memset(big_js, ' ', over_n);
    big_js[0] = '1'; big_js[1] = ';';

    if (!tmpdir || !tmpdir[0]) tmpdir = "/tmp";
    {
        int tn = snprintf(root, sizeof root, "%s/dd-e2e-app-XXXXXX", tmpdir);
        assert(tn > 0 && (size_t)tn < sizeof root);
    }
    assert(mkdtemp(root));
    assert(stat(root, &st) == 0);
    {
        int n;
        n = snprintf(p_app, sizeof p_app, "%s/app", root); assert(n > 0 && (size_t)n < sizeof p_app);
        n = snprintf(p_idx, sizeof p_idx, "%s/app/index.html", root); assert(n > 0 && (size_t)n < sizeof p_idx);
        n = snprintf(p_main, sizeof p_main, "%s/app/main.js", root); assert(n > 0 && (size_t)n < sizeof p_main);
        n = snprintf(p_pre, sizeof p_pre, "%s/app/preload.js", root); assert(n > 0 && (size_t)n < sizeof p_pre);
        n = snprintf(p_hlp, sizeof p_hlp, "%s/app/helper.js", root); assert(n > 0 && (size_t)n < sizeof p_hlp);
        n = snprintf(p_wrk, sizeof p_wrk, "%s/app/worker.js", root); assert(n > 0 && (size_t)n < sizeof p_wrk);
        n = snprintf(p_big, sizeof p_big, "%s/app/bundle_over_2m.js", root); assert(n > 0 && (size_t)n < sizeof p_big);
    }
    assert(mkdir(p_app, 0700) == 0);

    init_dir_member(&m[0], "", ET_NONE);
    init_dir_member(&m[7], "app", 0);
    m[7].raw = "app";
    init_file_member(&m[1], "app/index.html", 7, p_idx, index_html, sizeof index_html - 1);
    m[1].raw = "index.html";
    init_file_member(&m[2], "app/main.js", 7, p_main, main_js, sizeof main_js - 1);
    m[2].raw = "main.js";
    init_file_member(&m[3], "app/preload.js", 7, p_pre, preload_js, sizeof preload_js - 1);
    m[3].raw = "preload.js";
    init_file_member(&m[4], "app/helper.js", 7, p_hlp, helper_js, sizeof helper_js - 1);
    m[4].raw = "helper.js";
    init_file_member(&m[5], "app/worker.js", 7, p_wrk, worker_js, sizeof worker_js - 1);
    m[5].raw = "worker.js";
    init_file_member(&m[6], "app/bundle_over_2m.js", 7, p_big, (const char *)big_js, over_n);
    m[6].raw = "bundle_over_2m.js";
    free(big_js);

    memset(&t, 0, sizeof t);
    t.host = root; t.m = m; t.n = 8;
    t.root_dev = st.st_dev; t.root_ino = st.st_ino; t.root_known = 1;

    memset(inv_src, 0, sizeof inv_src);
    for (size_t i = 0; i < 5; i++) {
        size_t mi = i + 2;
        inv_src[i].member = mi;
        inv_src[i].path = m[mi].path;
        inv_src[i].size = m[mi].size;
        memcpy(inv_src[i].sha256, m[mi].sha256, 32);
        inv_src[i].mode = EJ_SCRIPT;
        inv_src[i].state = EJ_READY;
    }
    memset(&inv, 0, sizeof inv);
    inv.source = inv_src; inv.n = 5; inv.graph_incomplete = 1;

    memset(&payload, 0, sizeof payload);
    payload.main = 2; payload.main_state = EP_OK;

    memset(&page_src, 0, sizeof page_src);
    page_src.member = 1; page_src.path = "app/index.html";
    page_src.size = m[1].size; memcpy(page_src.sha256, m[1].sha256, 32);
    page_src.mode = EJ_PAGE_BYTES; page_src.origin = EJ_ORIGIN_PAGE; page_src.state = EJ_READY;
    pin.source = &page_src; pin.url = "file:///app/index.html";

    memset(&actx, 0, sizeof actx);
    h1 = maybe_slurp_dir(dir, "index.json", def_index_json, sizeof def_index_json - 1, &actx.index_json, &actx.index_json_len);
    h2 = maybe_slurp_dir(dir, "main.json", def_main_json, sizeof def_main_json - 1, &actx.main_json, &actx.main_json_len);
    h3 = maybe_slurp_dir(dir, "preload.json", def_preload_json, sizeof def_preload_json - 1, &actx.preload_json, &actx.preload_json_len);
    h4 = maybe_slurp_dir(dir, "helper.json", def_helper_json, sizeof def_helper_json - 1, &actx.helper_json, &actx.helper_json_len);
    h5 = maybe_slurp_dir(dir, "worker.json", def_worker_json, sizeof def_worker_json - 1, &actx.worker_json, &actx.worker_json_len);

    memset(&opts, 0, sizeof opts);
    opts.tree = &t; opts.payload = &payload; opts.inventory = &inv;
    opts.read_limit = (size_t)64 << 20;
    opts.pages = &pin; opts.npages = 1;
    opts.page_cb = app_page_cb; opts.page_ctx = &actx;
    opts.context_cb = app_context_cb;
    opts.js_cb = app_js_cb; opts.js_ctx = &actx;
    opts.resolver_profile = &e4;
    opts.app_path = "app";

    assert(epl_run(&opts, &g1, &s1) == EG_ACCEPT);
    assert(actx.big_js_cb_called == 0); /* refused before invoking JS parser */
    assert(s1.pages_processed == 1 && s1.pages_fail_closed == 1 &&
           s1.pages_resolver_refused == 0 &&
           s1.external_added == 1 && s1.inline_added == 1);
    assert(s1.js_processed == 5 && s1.js_complete == 4 &&
           s1.js_failed == 1 && s1.js_resource_limited == 1);
    assert(s1.edges_resolved_by_rule == 1 &&       /* main.js require('./helper') */
           s1.edges_resolve_load_mismatch == 1 &&  /* main.js require.resolve('./helper',{paths:['.']}) */
           s1.edges_missing == 0 &&
           s1.edges_url_only_unproven == 0 &&
           s1.edges_ambiguous_or_unverified == 3); /* eval + preload require (non-CJS) + worker importScripts */
    assert(s1.resolver_quirks & ER_QUIRK_RESOLVE_PATHS_OPT_FAILS_REL);
    assert(s1.graph_incomplete == 1 && s1.outside == 1);
    {
        size_t big_idx = eg_find_member(&g1, 6);
        assert(big_idx != ET_NONE);
        assert(g1.source[big_idx].state == EJ_UNREADABLE &&
               g1.source[big_idx].edges_complete == 0 &&
               g1.source[big_idx].why &&
               strstr(g1.source[big_idx].why, "2 MiB") != NULL);
    }
    for (size_t i = 0; i < g1.nsource; i++) {
        assert(g1.source[i].edges_complete == 0);
    }

    assert(epl_run(&opts, &g2, &s2) == EG_ACCEPT);
    assert(actx.big_js_cb_called == 0); /* still never invoked on second run */
    graph_digest(&g1, &s1, d1);
    graph_digest(&g2, &s2, d2);
    assert(memcmp(d1, d2, 32) == 0);

    eg_free(&g1); eg_free(&g2);
    free(h1); free(h2); free(h3); free(h4); free(h5);
    assert(unlink(p_idx) == 0 && unlink(p_main) == 0 && unlink(p_pre) == 0 &&
           unlink(p_hlp) == 0 && unlink(p_wrk) == 0 && unlink(p_big) == 0 &&
           rmdir(p_app) == 0 && rmdir(root) == 0);
}

/* Verify lexbor_json_page_cb fails closed to EPG_SCRIPT_UNKNOWN when
 * script_type is omitted, non-string, or unrecognized (matching parse_script_type()). */
static void verify_missing_script_type_fails_closed(void) {
    static const char page_html[] = "<script>window.__x=1;</script>\n";
    static const char ext_html[] = "<script src=\"a.js\"></script>\n";
    static const char flags_tail[] =
        "\"flags\":{\"noscript\":0,\"iframe_srcdoc\":0,\"base\":0,\"meta_refresh\":0,"
        "\"event_attr\":0,\"js_url\":0,\"object_embed\":0,\"template\":0,\"webview\":0,"
        "\"malformed_script_end\":0,\"unclosed_script\":0,\"ok\":1}}\n";
    static const char *const inline_heads[] = {
        "{\"status\":\"incomplete\",\"coverage\":false,\"bytes\":31,\"bom\":0,"
        "\"prescan\":\"utf-8\",\"candidates\":[{\"kind\":\"inline\","
        "\"tag_start\":0,\"body_start\":8,\"body_end\":21}],",
        "{\"status\":\"incomplete\",\"coverage\":false,\"bytes\":31,\"bom\":0,"
        "\"prescan\":\"utf-8\",\"candidates\":[{\"kind\":\"inline\",\"script_type\":null,"
        "\"tag_start\":0,\"body_start\":8,\"body_end\":21}],",
        "{\"status\":\"incomplete\",\"coverage\":false,\"bytes\":31,\"bom\":0,"
        "\"prescan\":\"utf-8\",\"candidates\":[{\"kind\":\"inline\",\"script_type\":123,"
        "\"tag_start\":0,\"body_start\":8,\"body_end\":21}],",
        "{\"status\":\"incomplete\",\"coverage\":false,\"bytes\":31,\"bom\":0,"
        "\"prescan\":\"utf-8\",\"candidates\":[{\"kind\":\"inline\",\"script_type\":true,"
        "\"tag_start\":0,\"body_start\":8,\"body_end\":21}],",
        "{\"status\":\"incomplete\",\"coverage\":false,\"bytes\":31,\"bom\":0,"
        "\"prescan\":\"utf-8\",\"candidates\":[{\"kind\":\"inline\",\"script_type\":\"\","
        "\"tag_start\":0,\"body_start\":8,\"body_end\":21}],",
        "{\"status\":\"incomplete\",\"coverage\":false,\"bytes\":31,\"bom\":0,"
        "\"prescan\":\"utf-8\",\"candidates\":[{\"kind\":\"inline\",\"script_type\":\"CLASSic\","
        "\"tag_start\":0,\"body_start\":8,\"body_end\":21}],",
        "{\"status\":\"incomplete\",\"coverage\":false,\"bytes\":31,\"bom\":0,"
        "\"prescan\":\"utf-8\",\"candidates\":[{\"kind\":\"inline\",\"script_type\":\"importmap\","
        "\"tag_start\":0,\"body_start\":8,\"body_end\":21}],"
    };
    static const char ext_head[] =
        "{\"status\":\"incomplete\",\"coverage\":false,\"bytes\":29,\"bom\":0,"
        "\"prescan\":\"utf-8\",\"candidates\":[{\"kind\":\"external\","
        "\"tag_start\":0,\"tag_end\":7,\"name_start\":8,\"name_end\":11,"
        "\"value_start\":13,\"value_end\":17,\"raw_value\":\"a.js\"}],";
    char json_buf[512];
    ej_loaded pb;
    size_t i;
    memset(&pb, 0, sizeof pb);
    pb.bytes = (uint8_t *)page_html;
    pb.n = sizeof page_html - 1;
    pb.mode = EJ_PAGE_BYTES;
    for (i = 0; i < sizeof inline_heads / sizeof inline_heads[0]; i++) {
        e2e_ctx ctx;
        epg_extraction ex;
        eg_graph g;
        ej_source ps;
        epg_result pr;
        int jn = snprintf(json_buf, sizeof json_buf, "%s%s", inline_heads[i], flags_tail);
        assert(jn > 0 && (size_t)jn < sizeof json_buf);
        memset(&ctx, 0, sizeof ctx);
        ctx.page_json = json_buf;
        ctx.page_json_len = (size_t)jn;
        memset(&ex, 0, sizeof ex);
        assert(lexbor_json_page_cb(&ctx, &pb, "file:///t.html", &ex) == 0);
        assert(ex.n == 1 && ex.candidates[0].script_type == EPG_SCRIPT_UNKNOWN);
        memset(&g, 0, sizeof g);
        g.main_source = ET_NONE;
        memset(&ps, 0, sizeof ps);
        ps.member = 1; ps.path = "t.html"; ps.size = pb.n;
        sha256_bytes(page_html, pb.n, ps.sha256);
        ps.mode = EJ_PAGE_BYTES; ps.origin = EJ_ORIGIN_PAGE; ps.state = EJ_READY;
        assert(eg_add_file(&g, &ps, NULL) == EG_ACCEPT);
        memset(&pr, 0, sizeof pr);
        assert(epg_ingest(&g, 1, "file:///t.html", &pb, &ex, 0, &pr) == EG_ACCEPT);
        assert(pr.fail_closed == 1 && pr.inline_added == 0 && pr.external_added == 0);
        assert(pr.reason && strcmp(pr.reason, "Inline script has an unrecognized type attribute.") == 0);
        assert(g.graph_incomplete == 1);
        eg_free(&g);
    }
    {
        e2e_ctx ctx;
        epg_extraction ex;
        eg_graph g;
        ej_source ps;
        epg_result pr;
        int jn = snprintf(json_buf, sizeof json_buf, "%s%s", ext_head, flags_tail);
        assert(jn > 0 && (size_t)jn < sizeof json_buf);
        memset(&pb, 0, sizeof pb);
        pb.bytes = (uint8_t *)ext_html;
        pb.n = sizeof ext_html - 1;
        pb.mode = EJ_PAGE_BYTES;
        memset(&ctx, 0, sizeof ctx);
        ctx.page_json = json_buf;
        ctx.page_json_len = (size_t)jn;
        memset(&ex, 0, sizeof ex);
        assert(lexbor_json_page_cb(&ctx, &pb, "file:///e.html", &ex) == 0);
        assert(ex.n == 1 && ex.candidates[0].script_type == EPG_SCRIPT_UNKNOWN);
        memset(&g, 0, sizeof g);
        g.main_source = ET_NONE;
        memset(&ps, 0, sizeof ps);
        ps.member = 2; ps.path = "e.html"; ps.size = pb.n;
        sha256_bytes(ext_html, pb.n, ps.sha256);
        ps.mode = EJ_PAGE_BYTES; ps.origin = EJ_ORIGIN_PAGE; ps.state = EJ_READY;
        assert(eg_add_file(&g, &ps, NULL) == EG_ACCEPT);
        memset(&pr, 0, sizeof pr);
        assert(epg_ingest(&g, 2, "file:///e.html", &pb, &ex, 0, &pr) == EG_ACCEPT);
        assert(pr.fail_closed == 1 && pr.external_added == 1 && pr.inline_added == 0);
        assert(pr.reason && strcmp(pr.reason, "Script element has an unrecognized type attribute.") == 0);
        assert(g.graph_incomplete == 1);
        eg_free(&g);
    }
}

int main(void) {
    /* Exact pinned bytes from resolver-controls/ plus minimal CJS/ESM probes. */
    static const char here_html[] =
        "<!doctype html><meta charset=\"utf-8\"><script src=\"helper.js\"></script>\n";
    static const char helper_js[] = "window.__piece3Static = 'static';\n";
    static const char case_html[] = "<!doctype html><meta charset=\"utf-8\"><title>case</title>\n";
    static const char noext_js[] = "module.exports = 'cjs-noext';\n";
    static const char main_js[] = "let o=require;{let require=o;require('__missing__');}\n";
    static const char main_mjs[] = "import('./missing.js');\n";
    static const char e4_entry_js[] = "require.resolve('./noext',{paths:['.']});\n";
    static const char e4_edge_js[] =
        "require.resolve('./noext'+x,{paths:['.']});require('./missing.js');require('./noext');"
        "require.resolve('./noext',{paths:[]});";
    static const char hazards_js[] =
        "eval('1');(0,eval)('2');globalThis.eval('3');"
        "new Function('return 1');window.Function('return 2');"
        "with(o){a;}require(dyn);module.require('a');"
        "process.mainModule.require('b');globalThis.require('c');\n";

    /* Pinned outputs captured from live lexbor_gate_mac and drydock-oxc-gate. */
    static const char default_page_json[] =
        "{\"status\":\"incomplete\",\"coverage\":false,\"bytes\":71,\"bom\":0,"
        "\"prescan\":\"utf-8\",\"candidates\":[{\"kind\":\"external\",\"script_type\":\"classic\","
        "\"tag_start\":37,\"tag_end\":44,\"name_start\":45,\"name_end\":48,"
        "\"value_start\":50,\"value_end\":59,\"raw_value\":\"helper.js\"}],"
        "\"flags\":{\"noscript\":0,\"iframe_srcdoc\":0,\"base\":0,\"meta_refresh\":0,"
        "\"event_attr\":0,\"js_url\":0,\"object_embed\":0,\"template\":0,\"webview\":0,"
        "\"malformed_script_end\":0,\"unclosed_script\":0,\"ok\":1}}\n";
    static const char default_cjs_json[] =
        "{\"status\":\"complete\",\"sites\":[{\"kind\":\"require\","
        "\"binding\":\"shadowed\",\"start\":37,\"end\":50}]}\n";
    static const char default_esm_json[] =
        "{\"status\":\"complete\",\"sites\":[{\"kind\":\"dynamic_import\","
        "\"binding\":\"unresolved\",\"start\":7,\"end\":21}]}\n";
    static const char default_resolve_opts_json[] =
        "{\"status\":\"complete\",\"sites\":[{\"kind\":\"require_resolve_opts\","
        "\"binding\":\"unresolved\",\"start\":0,\"end\":40}]}\n";
    static const char default_hazards_json[] =
        "{\"status\":\"complete\",\"sites\":["
        "{\"kind\":\"eval\",\"binding\":\"unresolved\",\"start\":0,\"end\":9},"
        "{\"kind\":\"eval\",\"binding\":\"unresolved\",\"start\":10,\"end\":23},"
        "{\"kind\":\"eval\",\"binding\":\"unresolved\",\"start\":24,\"end\":44},"
        "{\"kind\":\"function_ctor\",\"binding\":\"unresolved\",\"start\":45,\"end\":69},"
        "{\"kind\":\"function_ctor\",\"binding\":\"unresolved\",\"start\":70,\"end\":97},"
        "{\"kind\":\"with_stmt\",\"binding\":\"unresolved\",\"start\":98,\"end\":109},"
        "{\"kind\":\"computed_require\",\"binding\":\"unresolved\",\"start\":109,\"end\":121},"
        "{\"kind\":\"computed_require\",\"binding\":\"unresolved\",\"start\":122,\"end\":141},"
        "{\"kind\":\"computed_require\",\"binding\":\"unresolved\",\"start\":142,\"end\":173},"
        "{\"kind\":\"computed_require\",\"binding\":\"unresolved\",\"start\":174,\"end\":197}"
        "]}\n";

    const char *tmpdir = getenv("TMPDIR");
    char root[512];
    char p_pages[1024], p_mods[1024], p_here[1024], p_helper[1024], p_alias[1024];
    char p_case[1024], p_noext[1024], p_main[1024], p_main_m[1024], p_e4_entry[1024], p_e4_edge[1024], p_haz[1024];
    struct stat root_stat;
    et_member m[14];
    et_tree t;
    ej_source inv_src[2], page_src[3], e4_src, e4_edge_src, haz_src;
    ej_inventory inv;
    ep_payload payload;
    epl_page_input pins[3];
    e2e_ctx ctx;
    er_profile xhost = { ER_VER_44, ER_CASE_UNKNOWN, 1, 1 };
    epl_opts opts;
    eg_graph g1, g2;
    epl_summary sum1, sum2;
    unsigned char d1[32], d2[32];
    char *heap_page = NULL, *heap_cjs = NULL, *heap_esm = NULL, *heap_ropts = NULL, *heap_haz = NULL;
    const char *env_p;
    ej_loaded main_loaded;

    if (!tmpdir || !tmpdir[0]) tmpdir = "/tmp";
    {
        int tn = snprintf(root, sizeof root, "%s/dd-e2e-XXXXXX", tmpdir);
        assert(tn > 0 && (size_t)tn < sizeof root);
    }
    assert(mkdtemp(root));
    assert(stat(root, &root_stat) == 0);
    snprintf(p_pages, sizeof p_pages, "%s/pages", root);
    snprintf(p_mods, sizeof p_mods, "%s/modules", root);
    snprintf(p_here, sizeof p_here, "%s/pages/here.html", root);
    snprintf(p_helper, sizeof p_helper, "%s/pages/helper.js", root);
    snprintf(p_alias, sizeof p_alias, "%s/pages/alias.html", root);
    snprintf(p_case, sizeof p_case, "%s/pages/Case.html", root);
    snprintf(p_noext, sizeof p_noext, "%s/modules/noext.js", root);
    snprintf(p_main, sizeof p_main, "%s/main.js", root);
    snprintf(p_main_m, sizeof p_main_m, "%s/main.mjs", root);
    snprintf(p_e4_entry, sizeof p_e4_entry, "%s/modules/e4_entry.js", root);
    snprintf(p_e4_edge, sizeof p_e4_edge, "%s/modules/e4_edge.js", root);
    snprintf(p_haz, sizeof p_haz, "%s/modules/hazards.js", root);
    assert(mkdir(p_pages, 0700) == 0 && mkdir(p_mods, 0700) == 0);

    init_dir_member(&m[0], "", ET_NONE);
    init_file_member(&m[1], "pages/here.html", 9, p_here, here_html, sizeof here_html - 1);
    m[1].raw = "here.html";
    init_file_member(&m[2], "pages/helper.js", 9, p_helper, helper_js, sizeof helper_js - 1);
    m[2].raw = "helper.js";
    init_file_member(&m[3], "pages/Case.html", 9, p_case, case_html, sizeof case_html - 1);
    m[3].raw = "Case.html";
    init_file_member(&m[4], "modules/noext.js", 10, p_noext, noext_js, sizeof noext_js - 1);
    m[4].raw = "noext.js";
    init_file_member(&m[5], "main.js", 0, p_main, main_js, sizeof main_js - 1);
    init_file_member(&m[6], "main.mjs", 0, p_main_m, main_mjs, sizeof main_mjs - 1);
    assert(symlink("here.html", p_alias) == 0);
    memset(&m[7], 0, sizeof m[7]);
    m[7].path = "pages/alias.html"; m[7].raw = "alias.html";
    m[7].target = "pages/here.html"; m[7].parent = 9;
    m[7].archive = ET_NONE; m[7].twin = ET_NONE; m[7].source = ET_NONE;
    m[7].kind = MW_LINK;
    memset(&m[8], 0, sizeof m[8]);
    m[8].path = "modules/exact.mjs"; m[8].raw = "exact.mjs";
    m[8].parent = 10; m[8].archive = ET_NONE; m[8].twin = ET_NONE; m[8].source = ET_NONE;
    m[8].kind = MW_OPAQUE;
    init_dir_member(&m[9], "pages", 0);
    m[9].raw = "pages";
    init_dir_member(&m[10], "modules", 0);
    m[10].raw = "modules";
    init_file_member(&m[11], "modules/e4_entry.js", 10, p_e4_entry, e4_entry_js, sizeof e4_entry_js - 1);
    m[11].raw = "e4_entry.js";
    init_file_member(&m[12], "modules/e4_edge.js", 10, p_e4_edge, e4_edge_js, sizeof e4_edge_js - 1);
    m[12].raw = "e4_edge.js";
    init_file_member(&m[13], "modules/hazards.js", 10, p_haz, hazards_js, sizeof hazards_js - 1);
    m[13].raw = "hazards.js";

    memset(&t, 0, sizeof t);
    t.host = root; t.m = m; t.n = sizeof m / sizeof m[0];
    t.root_dev = root_stat.st_dev; t.root_ino = root_stat.st_ino; t.root_known = 1;

    memset(&ctx, 0, sizeof ctx);
    if ((env_p = getenv("DRYDOCK_E2E_PAGE_JSON")) && env_p[0]) {
        heap_page = slurp_file(env_p, &ctx.page_json_len);
        ctx.page_json = heap_page;
    } else {
        ctx.page_json = default_page_json;
        ctx.page_json_len = sizeof default_page_json - 1;
    }
    if ((env_p = getenv("DRYDOCK_E2E_CJS_JSON")) && env_p[0]) {
        heap_cjs = slurp_file(env_p, &ctx.cjs_json_len);
        ctx.cjs_json = heap_cjs;
    } else {
        ctx.cjs_json = default_cjs_json;
        ctx.cjs_json_len = sizeof default_cjs_json - 1;
    }
    if ((env_p = getenv("DRYDOCK_E2E_ESM_JSON")) && env_p[0]) {
        heap_esm = slurp_file(env_p, &ctx.esm_json_len);
        ctx.esm_json = heap_esm;
    } else {
        ctx.esm_json = default_esm_json;
        ctx.esm_json_len = sizeof default_esm_json - 1;
    }
    if ((env_p = getenv("DRYDOCK_E2E_RESOLVE_OPTS_JSON")) && env_p[0]) {
        heap_ropts = slurp_file(env_p, &ctx.resolve_opts_json_len);
        ctx.resolve_opts_json = heap_ropts;
    } else {
        ctx.resolve_opts_json = default_resolve_opts_json;
        ctx.resolve_opts_json_len = sizeof default_resolve_opts_json - 1;
    }
    if ((env_p = getenv("DRYDOCK_E2E_HAZARDS_JSON")) && env_p[0]) {
        heap_haz = slurp_file(env_p, &ctx.hazards_json_len);
        ctx.hazards_json = heap_haz;
    } else {
        ctx.hazards_json = default_hazards_json;
        ctx.hazards_json_len = sizeof default_hazards_json - 1;
    }

    memset(inv_src, 0, sizeof inv_src);
    inv_src[0].member = 5; inv_src[0].path = "main.js";
    inv_src[0].size = m[5].size; memcpy(inv_src[0].sha256, m[5].sha256, 32);
    inv_src[0].mode = EJ_SCRIPT; inv_src[0].state = EJ_READY;
    inv_src[1].member = 6; inv_src[1].path = "main.mjs";
    inv_src[1].size = m[6].size; memcpy(inv_src[1].sha256, m[6].sha256, 32);
    inv_src[1].mode = EJ_MODULE; inv_src[1].state = EJ_READY;
    memset(&inv, 0, sizeof inv);
    inv.source = inv_src; inv.n = 2; inv.graph_incomplete = 1;

    memset(&payload, 0, sizeof payload);
    payload.main = 5; payload.main_state = EP_OK;

    memset(page_src, 0, sizeof page_src);
    page_src[0].member = 1; page_src[0].path = "pages/here.html";
    page_src[0].size = m[1].size; memcpy(page_src[0].sha256, m[1].sha256, 32);
    page_src[0].mode = EJ_PAGE_BYTES; page_src[0].origin = EJ_ORIGIN_PAGE; page_src[0].state = EJ_READY;
    page_src[1] = page_src[0]; /* alias.html resolves to bytes_member 1 */
    page_src[2].member = 3; page_src[2].path = "pages/Case.html";
    page_src[2].size = m[3].size; memcpy(page_src[2].sha256, m[3].sha256, 32);
    page_src[2].mode = EJ_PAGE_BYTES; page_src[2].origin = EJ_ORIGIN_PAGE; page_src[2].state = EJ_READY;

    pins[0].source = &page_src[0]; pins[0].url = "file:///pages/here.html";
    pins[1].source = &page_src[1]; pins[1].url = "file:///pages/alias.html";
    pins[2].source = &page_src[2]; pins[2].url = "file:///pages/case.html";

    memset(&opts, 0, sizeof opts);
    opts.tree = &t; opts.payload = &payload; opts.inventory = &inv;
    opts.read_limit = (size_t)64 << 20;
    opts.pages = pins; opts.npages = 3;
    opts.page_cb = lexbor_json_page_cb; opts.page_ctx = &ctx;
    opts.context_cb = e2e_context_cb; opts.context_ctx = NULL;
    opts.js_cb = e2e_js_cb; opts.js_ctx = &ctx;
    opts.resolver_profile = &xhost; opts.app_path = "app";

    assert(epl_run(&opts, &g1, &sum1) == EG_ACCEPT);
    assert(sum1.pages_processed == 3);
    assert(sum1.pages_resolver_refused == 1); /* case.html ambiguous cross-host */
    assert(sum1.pages_fail_closed == 3);      /* here.html + alias.html qualified=0, case.html refused */
    assert(sum1.external_added == 2);         /* helper.js from here.html and alias.html */
    assert(sum1.js_processed == 2 && sum1.js_complete == 2 && sum1.js_failed == 0);
    assert(sum1.shadowed_kept_unknown == 1);
    assert(sum1.edges_ambiguous_or_unverified == 2 &&
           sum1.edges_resolved_by_rule == 0 && sum1.edges_missing == 0 &&
           sum1.edges_resolve_load_mismatch == 0 && sum1.edges_url_only_unproven == 0);
    assert(sum1.resolver_quirks & ER_QUIRK_IMPORT_META_RESOLVE_NONEXISTENT);
    assert(sum1.resolver_quirks & ER_QUIRK_CROSS_HOST_CASE_AMBIGUOUS);
    assert(sum1.graph_incomplete == 1 && sum1.outside == 1);

    /* Determinism: second independent run must produce identical SHA-256 digest. */
    assert(epl_run(&opts, &g2, &sum2) == EG_ACCEPT);
    graph_digest(&g1, &sum1, d1);
    graph_digest(&g2, &sum2, d2);
    assert(memcmp(d1, d2, 32) == 0);

    memset(&main_loaded, 0, sizeof main_loaded);
    main_loaded.bytes = (uint8_t *)main_js;
    main_loaded.n = sizeof main_js - 1;
    main_loaded.mode = EJ_SCRIPT;
    verify_fail_closed_verdicts(&t, &g1, eg_find_context(&g1, 5, EG_CTX_COMMONJS, NULL),
                                &main_loaded);

    memset(&e4_src, 0, sizeof e4_src);
    e4_src.member = 11; e4_src.path = "modules/e4_entry.js";
    e4_src.size = m[11].size; memcpy(e4_src.sha256, m[11].sha256, 32);
    e4_src.mode = EJ_SCRIPT; e4_src.state = EJ_READY;
    verify_e4_pipeline_resolve_mismatch(&t, &e4_src, &ctx);

    memset(&e4_edge_src, 0, sizeof e4_edge_src);
    e4_edge_src.member = 12; e4_edge_src.path = "modules/e4_edge.js";
    e4_edge_src.size = m[12].size; memcpy(e4_edge_src.sha256, m[12].sha256, 32);
    e4_edge_src.mode = EJ_SCRIPT; e4_edge_src.state = EJ_READY;
    verify_pipeline_resolver_edge_cases(&t, &e4_edge_src);

    memset(&haz_src, 0, sizeof haz_src);
    haz_src.member = 13; haz_src.path = "modules/hazards.js";
    haz_src.size = m[13].size; memcpy(haz_src.sha256, m[13].sha256, 32);
    haz_src.mode = EJ_SCRIPT; haz_src.state = EJ_READY;
    verify_pipeline_hazards(&t, &haz_src, &ctx);
    verify_multi_file_app();
    verify_missing_script_type_fails_closed();

    eg_free(&g1);
    eg_free(&g2);
    free(heap_page);
    free(heap_cjs);
    free(heap_esm);
    free(heap_ropts);
    free(heap_haz);
    assert(unlink(p_alias) == 0 && unlink(p_here) == 0 && unlink(p_helper) == 0 &&
           unlink(p_case) == 0 && unlink(p_noext) == 0 && unlink(p_e4_entry) == 0 &&
           unlink(p_e4_edge) == 0 && unlink(p_haz) == 0 && unlink(p_main) == 0 && unlink(p_main_m) == 0 &&
           rmdir(p_pages) == 0 && rmdir(p_mods) == 0 && rmdir(root) == 0);
    return 0;
}
