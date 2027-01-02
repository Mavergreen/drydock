#include "electron/js_adapter.h"
#include <CommonCrypto/CommonDigest.h>
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static ej_loaded js_loaded(const char *s, ej_mode mode) {
    ej_loaded x;
    memset(&x, 0, sizeof x);
    x.bytes = (uint8_t *)s;
    x.n = strlen(s);
    x.mode = mode;
    return x;
}
static ej_source js_src(size_t member, const ej_loaded *x) {
    ej_source s;
    memset(&s, 0, sizeof s);
    s.member = member;
    s.size = x->n;
    s.mode = x->mode;
    s.state = EJ_READY;
    CC_SHA256(x->bytes, (CC_LONG)x->n, s.sha256);
    return s;
}
static void setup(eg_graph *g, const ej_loaded *x, size_t *base, size_t *cjs) {
    ej_source s = js_src(1, x);
    ej_inventory v;
    ep_payload p;
    memset(&v, 0, sizeof v);
    memset(&p, 0, sizeof p);
    v.source = &s; v.n = 1;
    p.main = 1; p.main_state = EP_OK;
    assert(eg_init(g, &v, &p) == EG_ACCEPT);
    *base = eg_find_member(g, 1);
    assert(eg_add_context(g, 1, EG_CTX_COMMONJS, NULL, cjs) == EG_ACCEPT);
    assert(eg_qualify_main(g, *cjs, 1) == EG_ACCEPT);
}
static void bulk_adapter(void) {
    const char *frame =
        "{\"status\":\"complete\",\"sites\":["
        "{\"kind\":\"require_resolve\",\"binding\":\"shadowed\",\"start\":0,\"end\":4096},"
        "{\"kind\":\"require_resolve\",\"binding\":\"shadowed\",\"start\":0,\"end\":4096},"
        "{\"kind\":\"worker\",\"binding\":\"unresolved\",\"start\":0,\"end\":4097},"
        "{\"kind\":\"require\",\"binding\":\"bound\",\"start\":4096,\"end\":4097}]}";
    char text[4098];
    memset(text, 'a', sizeof text);
    text[4096] = text[4097] = 0;
    ej_loaded x = js_loaded(text, EJ_SCRIPT);
    x.n = 4097;
    eg_graph g;
    size_t base, view;
    eja_result result;
    setup(&g, &x, &base, &view);
    const char *late_bad =
        "{\"status\":\"complete\",\"sites\":["
        "{\"kind\":\"require\",\"binding\":\"bound\",\"start\":0,\"end\":1},"
        "{\"kind\":\"worker\",\"binding\":\"unresolved\",\"start\":1,\"end\":4098}]}";
    assert(eja_ingest_json(&g, view, &x, late_bad, strlen(late_bad), &result) == EG_ACCEPT);
    assert(result.status == EJA_STATUS_MALFORMED && !result.sites_added &&
           !g.nedge && !g.ntarget && g.graph_incomplete && !g.source[view].edges_complete);
    assert(eja_ingest_json(&g, view, &x, frame, strlen(frame), &result) == EG_ACCEPT);
    assert(result.status == EJA_STATUS_COMPLETE && result.sites_added == 4 &&
           result.require_resolve_sites == 2 && result.shadowed_kept_unknown == 2 &&
           result.worker_sites == 1 && !result.coverage_closed);
    assert(g.nedge == 3 && g.ntarget == 3 && !strcmp(g.target[0].specifier, text) &&
           !strcmp(g.target[1].specifier, "<oversized-specifier>") &&
           !strcmp(g.target[2].specifier, "<binary-specifier>"));
    eg_free(&g);

    /* At the edge cap only the repeated first site can still be accepted. */
    setup(&g, &x, &base, &view);
    eg_candidate c = {text, ET_NONE, EG_BIND_UNKNOWN};
    eg_fact f = {0, 4096, EG_REQUIRE, &c, 1, EG_SUB_REQUIRE_RESOLVE};
    size_t target = ET_NONE;
    assert(eg_add_context_fact(&g, view, &x, &f, &target, 1) == EG_ACCEPT);
    g.nedge = EG_MAX_RECORDS;
    assert(eja_ingest_json(&g, view, &x, frame, strlen(frame), &result) == EG_ACCEPT);
    assert(result.status == EJA_STATUS_RESOURCE && result.sites_added == 2 &&
           result.require_resolve_sites == 2 && result.shadowed_kept_unknown == 2 &&
           !result.worker_sites && result.resource_limited && !result.coverage_closed);
    assert(g.nedge == EG_MAX_RECORDS && g.ntarget == 1 && !g.source[view].edges_complete);
    g.nedge = 1;
    eg_free(&g);
}

static void maximum_sorted_frame(void) {
    const size_t count = 65536, capacity = 80 * count + 64;
    char *frame = malloc(capacity), *text = malloc(count + 1);
    assert(frame && text);
    memset(text, 'x', count);
    text[count] = 0;
    ej_loaded x = js_loaded(text, EJ_SCRIPT);
    size_t used = (size_t)snprintf(frame, capacity, "{\"status\":\"complete\",\"sites\":[");
    for (size_t i = 0; i < count; i++) {
        int n = snprintf(frame + used, capacity - used,
                         "%s{\"kind\":\"require\",\"binding\":\"bound\",\"start\":%zu,\"end\":%zu}",
                         i ? "," : "", i, i + 1);
        assert(n > 0 && (size_t)n + 2 < capacity - used);
        used += (size_t)n;
    }
    memcpy(frame + used, "]}", 3);
    eg_graph g;
    size_t base, view;
    eja_result result;
    setup(&g, &x, &base, &view);
#ifdef EG_TEST_HOOK
    extern size_t eg_loaded_hashes, eg_dedup_checks;
    eg_loaded_hashes = eg_dedup_checks = 0;
#endif
    assert(eja_ingest_json(&g, view, &x, frame, used + 2, &result) == EG_ACCEPT);
    assert(result.status == EJA_STATUS_COMPLETE && result.sites_added == count &&
           g.nedge == count && g.ntarget == count && !result.coverage_closed &&
           g.graph_incomplete && !g.source[view].edges_complete);
#ifdef EG_TEST_HOOK
    assert(eg_loaded_hashes == 1 && eg_dedup_checks == 0);
#endif
    eg_free(&g);
    free(text);
    free(frame);
}

static void repeated_loader_spans(void) {
    const char *src = "Reflect.apply(flag ? eval : Reflect.apply, null, []);(flag ? eval : require)(x)";
    const char *frame =
        "{\"status\":\"complete\",\"sites\":["
        "{\"kind\":\"eval\",\"binding\":\"unresolved\",\"start\":0,\"end\":52},"
        "{\"kind\":\"eval\",\"binding\":\"unresolved\",\"start\":0,\"end\":52},"
        "{\"kind\":\"computed_require\",\"binding\":\"unresolved\",\"start\":53,\"end\":79},"
        "{\"kind\":\"eval\",\"binding\":\"unresolved\",\"start\":53,\"end\":79}]}";
    eg_graph g;
    ej_loaded x = js_loaded(src, EJ_SCRIPT);
    size_t base, view;
    eja_result result;
    setup(&g, &x, &base, &view);
#ifdef EG_TEST_HOOK
    extern size_t eg_dedup_checks;
    eg_dedup_checks = 0;
#endif
    assert(eja_ingest_json(&g, view, &x, frame, strlen(frame), &result) == EG_ACCEPT);
    assert(result.status == EJA_STATUS_COMPLETE && result.sites_added == 4 &&
           result.eval_sites == 3 && result.computed_require_sites == 1 && !result.coverage_closed);
    assert(g.nedge == 3 && g.ntarget == 3 && g.graph_incomplete && !g.source[view].edges_complete);
    assert(g.edge[0].start == 0 && g.edge[0].end == 52 && g.edge[0].subtype == EG_SUB_EVAL);
    assert(g.edge[1].start == 53 && g.edge[1].end == 79 && g.edge[1].subtype == EG_SUB_COMPUTED_REQUIRE);
    assert(g.edge[2].start == 53 && g.edge[2].end == 79 && g.edge[2].subtype == EG_SUB_EVAL);
#ifdef EG_TEST_HOOK
    assert(!eg_dedup_checks);
#endif
    eg_free(&g);
}

int main(void) {
    repeated_loader_spans();
    bulk_adapter();
    maximum_sorted_frame();
    /* Decision 2: shadowed require stays EG_BIND_UNKNOWN and never closes coverage. */
    {
        const char *src = "let o=require;{let require=o;require('__missing__');}";
        const char *json = "{\"status\":\"complete\",\"sites\":[{\"kind\":\"require\",\"binding\":\"shadowed\",\"start\":37,\"end\":50}]}";
        ej_loaded x = js_loaded(src, EJ_SCRIPT);
        eg_graph g;
        size_t base, cjs;
        eja_result res;
        setup(&g, &x, &base, &cjs);
        /* Decision 1: ambiguous base view refused. */
        assert(eja_ingest_json(&g, base, &x, json, strlen(json), &res) == EG_INVALID);
        /* Stale bytes refused. */
        {
            ej_loaded stale = js_loaded("let o=require;{let require=o;require('__different__');}", EJ_SCRIPT);
            assert(eja_ingest_json(&g, cjs, &stale, json, strlen(json), &res) == EG_INVALID);
        }
        assert(eja_ingest_json(&g, cjs, &x, json, strlen(json), &res) == EG_ACCEPT);
        assert(res.status == EJA_STATUS_COMPLETE && res.sites_added == 1 &&
               res.shadowed_kept_unknown == 1 && !res.coverage_closed);
        assert(!g.source[cjs].edges_complete && g.nedge == 1 &&
               g.target[0].binding == EG_BIND_UNKNOWN &&
               !strcmp(g.target[0].specifier, "'__missing__'"));
        eg_roots_qualified(&g);
        assert(eg_evaluate(&g) == EG_ACCEPT && g.outside && g.graph_incomplete);
        eg_free(&g);
    }
    /* Complete with zero sites still never closes edges_complete. */
    {
        const char *src = "1+1;";
        const char *json = "{\"status\":\"complete\",\"sites\":[]}";
        ej_loaded x = js_loaded(src, EJ_SCRIPT);
        eg_graph g;
        size_t base, cjs;
        eja_result res;
        setup(&g, &x, &base, &cjs);
        assert(eja_ingest_json(&g, cjs, &x, json, strlen(json), &res) == EG_ACCEPT);
        assert(res.status == EJA_STATUS_COMPLETE && res.sites_added == 0 && !res.coverage_closed);
        assert(!g.source[cjs].edges_complete && g.graph_incomplete);
        eg_free(&g);
    }
    /* Dynamic import (literal and computed) emits EG_DYNAMIC_IMPORT and stays EG_BIND_UNKNOWN. */
    {
        const char *src = "import('./missing.js');import(dynName);";
        const char *json =
            "{\"status\":\"complete\",\"sites\":["
            "{\"kind\":\"dynamic_import\",\"binding\":\"unresolved\",\"start\":7,\"end\":21},"
            "{\"kind\":\"dynamic_import\",\"binding\":\"unresolved\",\"start\":23,\"end\":38}"
            "]}";
        ej_loaded x = js_loaded(src, EJ_MODULE);
        ej_source s = js_src(1, &x);
        ej_inventory v;
        ep_payload p;
        eg_graph g;
        size_t mod;
        eja_result res;
        memset(&v, 0, sizeof v); v.source = &s; v.n = 1;
        memset(&p, 0, sizeof p); p.main = 1; p.main_state = EP_OK;
        assert(eg_init(&g, &v, &p) == EG_ACCEPT);
        assert(eg_add_context(&g, 1, EG_CTX_MODULE, NULL, &mod) == EG_ACCEPT);
        assert(eg_qualify_main(&g, mod, 1) == EG_ACCEPT);
        assert(eja_ingest_json(&g, mod, &x, json, strlen(json), &res) == EG_ACCEPT);
        assert(res.status == EJA_STATUS_COMPLETE && res.sites_added == 2 &&
               res.shadowed_kept_unknown == 0 && !res.coverage_closed && g.nedge == 2);
        assert(g.edge[0].call == EG_DYNAMIC_IMPORT &&
               g.edge[0].subtype == EG_SUB_DYNAMIC_IMPORT &&
               g.edge[0].unknown == 1 &&
               g.edge[0].start == 7 && g.edge[0].end == 21 &&
               g.target[0].binding == EG_BIND_UNKNOWN &&
               !strcmp(g.target[0].specifier, "'./missing.js'"));
        assert(g.edge[1].call == EG_DYNAMIC_IMPORT &&
               g.edge[1].subtype == EG_SUB_DYNAMIC_IMPORT &&
               g.edge[1].unknown == 1 &&
               g.edge[1].start == 23 && g.edge[1].end == 38 &&
               g.target[1].binding == EG_BIND_UNKNOWN &&
               !strcmp(g.target[1].specifier, "import(dynName)"));
        assert(!g.source[mod].edges_complete && g.graph_incomplete);
        eg_roots_qualified(&g);
        assert(eg_evaluate(&g) == EG_ACCEPT && g.outside && g.graph_incomplete);
        eg_free(&g);
    }
    /* Script/CommonJS mode also accepts dynamic_import conservatively. */
    {
        const char *src = "import('./x.js');";
        const char *json =
            "{\"status\":\"complete\",\"sites\":["
            "{\"kind\":\"dynamic_import\",\"binding\":\"unresolved\",\"start\":7,\"end\":15}"
            "]}";
        ej_loaded x = js_loaded(src, EJ_SCRIPT);
        eg_graph g;
        size_t base, cjs;
        eja_result res;
        setup(&g, &x, &base, &cjs);
        assert(eja_ingest_json(&g, cjs, &x, json, strlen(json), &res) == EG_ACCEPT);
        assert(res.status == EJA_STATUS_COMPLETE && res.sites_added == 1 &&
               res.shadowed_kept_unknown == 0 && !res.coverage_closed &&
               g.nedge == 1 && g.edge[0].call == EG_DYNAMIC_IMPORT &&
               g.edge[0].start == 7 && g.edge[0].end == 15 &&
               g.edge[0].unknown == 1 && g.target[0].binding == EG_BIND_UNKNOWN &&
               !strcmp(g.target[0].specifier, "'./x.js'") &&
               !g.source[cjs].edges_complete && g.graph_incomplete);
        eg_free(&g);
    }
    /* Remaining loader-site kinds: export_from, require_resolve(_opts), create_require,
     * worker, import_scripts, service_worker all remain fail-closed EG_BIND_UNKNOWN. */
    {
        const char *src =
            "export * from './a.js';"
            "export { b } from './b.js';"
            "require.resolve('./c.js');"
            "require.resolve('./d.js',{paths:['.']});"
            "createRequire(import.meta.url);"
            "new Worker('./w.js');"
            "importScripts('./s.js');"
            "navigator.serviceWorker.register('./sw.js');";
        const char *json =
            "{\"status\":\"complete\",\"sites\":["
            "{\"kind\":\"export_from\",\"binding\":\"bound\",\"start\":14,\"end\":22},"
            "{\"kind\":\"export_from\",\"binding\":\"bound\",\"start\":41,\"end\":49},"
            "{\"kind\":\"require_resolve\",\"binding\":\"unresolved\",\"start\":66,\"end\":74},"
            "{\"kind\":\"require_resolve_opts\",\"binding\":\"unresolved\",\"start\":76,\"end\":115},"
            "{\"kind\":\"create_require\",\"binding\":\"unresolved\",\"start\":116,\"end\":146},"
            "{\"kind\":\"worker\",\"binding\":\"unresolved\",\"start\":147,\"end\":167},"
            "{\"kind\":\"import_scripts\",\"binding\":\"unresolved\",\"start\":168,\"end\":191},"
            "{\"kind\":\"service_worker\",\"binding\":\"unresolved\",\"start\":192,\"end\":235}"
            "]}";
        ej_loaded x = js_loaded(src, EJ_MODULE);
        ej_source s = js_src(1, &x);
        ej_inventory v;
        ep_payload p;
        eg_graph g;
        size_t mod;
        eja_result res;
        eg_call exp_calls[] = {
            EG_STATIC_IMPORT, EG_STATIC_IMPORT, EG_REQUIRE, EG_REQUIRE,
            EG_REQUIRE, EG_WORKER, EG_WORKER, EG_WORKER
        };
        eg_loader_subtype exp_subs[] = {
            EG_SUB_EXPORT_FROM, EG_SUB_EXPORT_FROM, EG_SUB_REQUIRE_RESOLVE,
            EG_SUB_REQUIRE_RESOLVE_OPTS, EG_SUB_CREATE_REQUIRE,
            EG_SUB_WORKER, EG_SUB_IMPORT_SCRIPTS, EG_SUB_SERVICE_WORKER
        };
        size_t exp_start[] = { 14, 41, 66, 76, 116, 147, 168, 192 };
        size_t exp_end[] =   { 22, 49, 74, 115, 146, 167, 191, 235 };
        const char *exp_spec[] = {
            "'./a.js'", "'./b.js'", "'./c.js'",
            "require.resolve('./d.js',{paths:['.']})",
            "createRequire(import.meta.url)",
            "new Worker('./w.js')",
            "importScripts('./s.js')",
            "navigator.serviceWorker.register('./sw.js')"
        };
        memset(&v, 0, sizeof v); v.source = &s; v.n = 1;
        memset(&p, 0, sizeof p); p.main = 1; p.main_state = EP_OK;
        assert(eg_init(&g, &v, &p) == EG_ACCEPT);
        assert(eg_add_context(&g, 1, EG_CTX_MODULE, NULL, &mod) == EG_ACCEPT);
        assert(eg_qualify_main(&g, mod, 1) == EG_ACCEPT);
        assert(eja_ingest_json(&g, mod, &x, json, strlen(json), &res) == EG_ACCEPT);
        assert(res.status == EJA_STATUS_COMPLETE && res.sites_added == 8 &&
               res.shadowed_kept_unknown == 0 && !res.coverage_closed && g.nedge == 8);
        assert(res.require_resolve_sites == 1 && res.require_resolve_opts_sites == 1 &&
               res.create_require_sites == 1 && res.worker_sites == 1 &&
               res.import_scripts_sites == 1 && res.service_worker_sites == 1);
        for (size_t i = 0; i < 8; i++) {
            assert(g.edge[i].call == exp_calls[i] &&
                   g.edge[i].subtype == exp_subs[i] &&
                   g.edge[i].unknown == 1 &&
                   g.edge[i].start == exp_start[i] && g.edge[i].end == exp_end[i] &&
                   g.target[i].binding == EG_BIND_UNKNOWN &&
                   !strcmp(g.target[i].specifier, exp_spec[i]));
        }
        assert(!g.source[mod].edges_complete && g.graph_incomplete);
        eg_roots_qualified(&g);
        assert(eg_evaluate(&g) == EG_ACCEPT && g.outside && g.graph_incomplete);
        eg_free(&g);
    }
    /* require_resolve with shadowed and bound bindings. */
    {
        const char *src = "let o=require;{let require=o;require.resolve('x');}require.resolve('y');";
        const char *json =
            "{\"status\":\"complete\",\"sites\":["
            "{\"kind\":\"require_resolve\",\"binding\":\"shadowed\",\"start\":45,\"end\":48},"
            "{\"kind\":\"require_resolve\",\"binding\":\"bound\",\"start\":67,\"end\":70}"
            "]}";
        ej_loaded x = js_loaded(src, EJ_SCRIPT);
        eg_graph g;
        size_t base, cjs;
        eja_result res;
        setup(&g, &x, &base, &cjs);
        assert(eja_ingest_json(&g, cjs, &x, json, strlen(json), &res) == EG_ACCEPT);
        assert(res.status == EJA_STATUS_COMPLETE && res.sites_added == 2 &&
               res.require_resolve_sites == 2 && res.shadowed_kept_unknown == 1 &&
               !res.coverage_closed && g.nedge == 2 &&
               g.edge[0].call == EG_REQUIRE &&
               g.edge[0].subtype == EG_SUB_REQUIRE_RESOLVE &&
               g.edge[0].start == 45 && g.edge[0].end == 48 &&
               g.edge[1].call == EG_REQUIRE &&
               g.edge[1].subtype == EG_SUB_REQUIRE_RESOLVE &&
               g.edge[1].start == 67 && g.edge[1].end == 70 &&
               g.target[0].binding == EG_BIND_UNKNOWN && g.target[1].binding == EG_BIND_UNKNOWN);
        eg_free(&g);
    }
    /* Dynamic/evasive loader hazards: eval, function_ctor, with_stmt, computed_require. */
    {
        const char *src =
            "eval('1');"
            "(0,eval)('2');"
            "globalThis.eval('3');"
            "new Function('return 1');"
            "window.Function('return 2');"
            "with(o){a;}"
            "require(dyn);"
            "module.require('a');"
            "process.mainModule.require('b');"
            "globalThis.require('c');";
        const char *json =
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
            "]}";
        ej_loaded x = js_loaded(src, EJ_SCRIPT);
        eg_graph g;
        size_t base, cjs;
        eja_result res;
        eg_call exp_calls[] = {
            EG_DYNAMIC_IMPORT, EG_DYNAMIC_IMPORT, EG_DYNAMIC_IMPORT,
            EG_DYNAMIC_IMPORT, EG_DYNAMIC_IMPORT, EG_DYNAMIC_IMPORT,
            EG_REQUIRE, EG_REQUIRE, EG_REQUIRE, EG_REQUIRE
        };
        eg_loader_subtype exp_subs[] = {
            EG_SUB_EVAL, EG_SUB_EVAL, EG_SUB_EVAL,
            EG_SUB_FUNCTION_CTOR, EG_SUB_FUNCTION_CTOR, EG_SUB_WITH_STMT,
            EG_SUB_COMPUTED_REQUIRE, EG_SUB_COMPUTED_REQUIRE,
            EG_SUB_COMPUTED_REQUIRE, EG_SUB_COMPUTED_REQUIRE
        };
        size_t exp_start[] = { 0, 10, 24, 45, 70, 98, 109, 122, 142, 174 };
        size_t exp_end[] = { 9, 23, 44, 69, 97, 109, 121, 141, 173, 197 };
        const char *exp_spec[] = {
            "eval('1')", "(0,eval)('2')", "globalThis.eval('3')",
            "new Function('return 1')", "window.Function('return 2')",
            "with(o){a;}", "require(dyn)", "module.require('a')",
            "process.mainModule.require('b')", "globalThis.require('c')"
        };
        setup(&g, &x, &base, &cjs);
        assert(eja_ingest_json(&g, cjs, &x, json, strlen(json), &res) == EG_ACCEPT);
        assert(res.status == EJA_STATUS_COMPLETE && res.sites_added == 10 &&
               !res.coverage_closed && g.nedge == 10 &&
               res.eval_sites == 3 && res.function_ctor_sites == 2 &&
               res.with_stmt_sites == 1 && res.computed_require_sites == 4);
        for (size_t i = 0; i < 10; i++) {
            assert(g.edge[i].call == exp_calls[i] &&
                   g.edge[i].subtype == exp_subs[i] &&
                   g.edge[i].unknown == 1 &&
                   g.edge[i].start == exp_start[i] &&
                   g.edge[i].end == exp_end[i] &&
                   g.target[i].binding == EG_BIND_UNKNOWN &&
                   !strcmp(g.target[i].specifier, exp_spec[i]));
        }
        assert(!g.source[cjs].edges_complete && g.graph_incomplete);
        eg_roots_qualified(&g);
        assert(eg_evaluate(&g) == EG_ACCEPT && g.outside && g.graph_incomplete);
        eg_free(&g);
    }
    /* Malformed/out-of-range/duplicate-key JSON commits zero facts and stays incomplete. */
    {
        const char *src = "require('x');";
        const char *cases[] = {
            "{not-json",
            "{\"status\":\"unknown\",\"sites\":[]}",
            "{\"status\":\"complete\",\"sites\":[{\"kind\":\"require\",\"binding\":\"bound\",\"start\":8,\"end\":99}]}",
            "{\"status\":\"complete\",\"sites\":[{\"kind\":\"bogus_kind\",\"binding\":\"unresolved\",\"start\":8,\"end\":11}]}",
            "{\"status\":\"complete\",\"sites\":[{\"kind\":\"eval\",\"binding\":\"bound\",\"start\":8,\"end\":11}]}",
            "{\"status\":\"complete\",\"sites\":[{\"kind\":\"eval\",\"binding\":\"shadowed\",\"start\":8,\"end\":11}]}",
            "{\"status\":\"complete\",\"sites\":[{\"kind\":\"function_ctor\",\"binding\":\"bound\",\"start\":8,\"end\":11}]}",
            "{\"status\":\"complete\",\"sites\":[{\"kind\":\"function_ctor\",\"binding\":\"shadowed\",\"start\":8,\"end\":11}]}",
            "{\"status\":\"complete\",\"sites\":[{\"kind\":\"with_stmt\",\"binding\":\"bound\",\"start\":8,\"end\":11}]}",
            "{\"status\":\"complete\",\"sites\":[{\"kind\":\"with_stmt\",\"binding\":\"shadowed\",\"start\":8,\"end\":11}]}",
            "{\"status\":\"complete\",\"sites\":[{\"kind\":\"computed_require\",\"binding\":\"bound\",\"start\":8,\"end\":11}]}",
            "{\"status\":\"complete\",\"sites\":[{\"kind\":\"computed_require\",\"binding\":\"shadowed\",\"start\":8,\"end\":11}]}",
            "{\"status\":\"complete\",\"sites\":[{\"kind\":\"dynamic_import\",\"binding\":\"bound\",\"start\":8,\"end\":11}]}",
            "{\"status\":\"complete\",\"sites\":[{\"kind\":\"dynamic_import\",\"binding\":\"shadowed\",\"start\":8,\"end\":11}]}",
            "{\"status\":\"complete\",\"sites\":[{\"kind\":\"worker\",\"binding\":\"bound\",\"start\":8,\"end\":11}]}",
            "{\"status\":\"complete\",\"sites\":[{\"kind\":\"require_resolve_opts\",\"binding\":\"bound\",\"start\":8,\"end\":11}]}",
            "{\"status\":\"complete\",\"sites\":[{\"kind\":\"export_from\",\"binding\":\"shadowed\",\"start\":8,\"end\":11}]}",
            "{\"status\":\"complete\",\"sites\":[{\"kind\":\"import\",\"binding\":\"shadowed\",\"start\":8,\"end\":11}]}",
            "{\"status\":\"complete\",\"sites\":[{\"kind\":\"create_require\",\"binding\":\"bound\",\"start\":8,\"end\":11}]}",
            "{\"status\":\"complete\",\"sites\":[{\"kind\":\"create_require\",\"binding\":\"shadowed\",\"start\":8,\"end\":11}]}",
            "{\"status\":\"complete\",\"sites\":[{\"kind\":\"import_scripts\",\"binding\":\"bound\",\"start\":8,\"end\":11}]}",
            "{\"status\":\"complete\",\"sites\":[{\"kind\":\"import_scripts\",\"binding\":\"shadowed\",\"start\":8,\"end\":11}]}",
            "{\"status\":\"complete\",\"sites\":[{\"kind\":\"service_worker\",\"binding\":\"bound\",\"start\":8,\"end\":11}]}",
            "{\"status\":\"complete\",\"sites\":[{\"kind\":\"service_worker\",\"binding\":\"shadowed\",\"start\":8,\"end\":11}]}",
            "{\"status\":\"complete\",\"sites\":[{\"kind\":\"require_resolve_opts\",\"binding\":\"shadowed\",\"start\":8,\"end\":11}]}",
            "{\"status\":\"complete\",\"sites\":[{\"kind\":\"worker\",\"binding\":\"shadowed\",\"start\":8,\"end\":11}]}",
            "{\"status\":\"complete\",\"status\":\"complete\",\"sites\":[]}",
            "{\"status\":\"invalid\",\"sites\":[]}",
            "{\"status\":\"unread\",\"sites\":[]}",
            "{\"status\":\"resource\",\"sites\":[]}",
        };
        ej_loaded x = js_loaded(src, EJ_SCRIPT);
        for (size_t i = 0; i < sizeof cases / sizeof *cases; i++) {
            eg_graph g;
            size_t base, cjs;
            eja_result res;
            setup(&g, &x, &base, &cjs);
            assert(eja_ingest_json(&g, cjs, &x, cases[i], strlen(cases[i]), &res) == EG_ACCEPT);
            assert(g.nedge == 0 && !res.coverage_closed && !g.source[cjs].edges_complete &&
                   g.graph_incomplete);
            eg_free(&g);
        }
    }
    /* Embedded NUL in specifier avoids silent truncation; EG_CTX_UNKNOWN base view always refused. */
    {
        unsigned char raw[] = "require('a\0b');";
        ej_loaded x;
        const char *json = "{\"status\":\"complete\",\"sites\":[{\"kind\":\"require\",\"binding\":\"bound\",\"start\":8,\"end\":13}]}";
        eg_graph g;
        ej_source s;
        ej_inventory v;
        ep_payload p;
        size_t base, cjs;
        eja_result res;
        memset(&x, 0, sizeof x);
        x.bytes = raw; x.n = sizeof raw - 1; x.mode = EJ_SCRIPT;
        memset(&s, 0, sizeof s);
        s.member = 1; s.size = x.n; s.mode = x.mode; s.state = EJ_READY;
        CC_SHA256(x.bytes, (CC_LONG)x.n, s.sha256);
        memset(&v, 0, sizeof v); v.source = &s; v.n = 1;
        memset(&p, 0, sizeof p); p.main = 1; p.main_state = EP_OK;
        assert(eg_init(&g, &v, &p) == EG_ACCEPT);
        base = eg_find_member(&g, 1);
        assert(eja_ingest_json(&g, base, &x, json, strlen(json), &res) == EG_INVALID);
        assert(eg_add_context(&g, 1, EG_CTX_COMMONJS, NULL, &cjs) == EG_ACCEPT);
        assert(eg_qualify_main(&g, cjs, 1) == EG_ACCEPT);
        assert(eja_ingest_json(&g, cjs, &x, json, strlen(json), &res) == EG_ACCEPT);
        assert(g.nedge == 1 && !strcmp(g.target[0].specifier, "<binary-specifier>") &&
               g.target[0].binding == EG_BIND_UNKNOWN && !res.coverage_closed);
        eg_free(&g);
    }
    /* Empirical 2 MiB JS RSS budget boundary: exact 2 MiB accepted, 2 MiB + 1 refused. */
    {
        const char *tail = "require('x');";
        size_t tlen = strlen(tail);
        unsigned char *buf = malloc((size_t)EJA_MAX_JS_BYTES + 1);
        ej_loaded x;
        ej_source s;
        ej_inventory v;
        ep_payload p;
        eg_graph g;
        size_t cjs;
        eja_result res;
        char json[128];

        assert(buf);
        memset(buf, ' ', (size_t)EJA_MAX_JS_BYTES + 1);
        /* 1. Exact 2 MiB accepted. */
        memcpy(buf + (size_t)EJA_MAX_JS_BYTES - tlen, tail, tlen);
        memset(&x, 0, sizeof x);
        x.bytes = buf; x.n = (size_t)EJA_MAX_JS_BYTES; x.mode = EJ_SCRIPT;
        memset(&s, 0, sizeof s);
        s.member = 1; s.size = x.n; s.mode = x.mode; s.state = EJ_READY;
        CC_SHA256(x.bytes, (CC_LONG)x.n, s.sha256);
        memset(&v, 0, sizeof v); v.source = &s; v.n = 1;
        memset(&p, 0, sizeof p); p.main = 1; p.main_state = EP_OK;
        assert(eg_init(&g, &v, &p) == EG_ACCEPT);
        assert(eg_add_context(&g, 1, EG_CTX_COMMONJS, NULL, &cjs) == EG_ACCEPT);
        assert(eg_qualify_main(&g, cjs, 1) == EG_ACCEPT);
        snprintf(json, sizeof json,
                 "{\"status\":\"complete\",\"sites\":[{\"kind\":\"require\",\"binding\":\"bound\",\"start\":%zu,\"end\":%zu}]}",
                 (size_t)EJA_MAX_JS_BYTES - 5, (size_t)EJA_MAX_JS_BYTES - 2);
        assert(eja_ingest_json(&g, cjs, &x, json, strlen(json), &res) == EG_ACCEPT);
        assert(res.status == EJA_STATUS_COMPLETE && !res.resource_limited &&
               res.sites_added == 1 && !res.coverage_closed && g.nedge == 1 &&
               !g.source[cjs].edges_complete && g.graph_incomplete);
        eg_free(&g);

        /* 2. 2 MiB + 1 refused fail-closed with EJA_STATUS_RESOURCE before parsing JSON. */
        x.n = (size_t)EJA_MAX_JS_BYTES + 1;
        s.size = x.n;
        CC_SHA256(x.bytes, (CC_LONG)x.n, s.sha256);
        assert(eg_init(&g, &v, &p) == EG_ACCEPT);
        assert(eg_add_context(&g, 1, EG_CTX_COMMONJS, NULL, &cjs) == EG_ACCEPT);
        assert(eg_qualify_main(&g, cjs, 1) == EG_ACCEPT);
        assert(eja_ingest_json(&g, cjs, &x, "{not-even-parsed", 16, &res) == EG_ACCEPT);
        assert(res.status == EJA_STATUS_RESOURCE && res.resource_limited == 1 &&
               res.sites_added == 0 && !res.coverage_closed && g.nedge == 0 &&
               !g.source[cjs].edges_complete && g.graph_incomplete);
        eg_free(&g);

        /* 3. Parser-reported "status":"resource" also sets resource_limited = 1. */
        x.bytes = (uint8_t *)"1;"; x.n = 2;
        s.size = 2;
        CC_SHA256(x.bytes, (CC_LONG)x.n, s.sha256);
        assert(eg_init(&g, &v, &p) == EG_ACCEPT);
        assert(eg_add_context(&g, 1, EG_CTX_COMMONJS, NULL, &cjs) == EG_ACCEPT);
        assert(eg_qualify_main(&g, cjs, 1) == EG_ACCEPT);
        assert(eja_ingest_json(&g, cjs, &x, "{\"status\":\"resource\",\"sites\":[]}", 32, &res) == EG_ACCEPT);
        assert(res.status == EJA_STATUS_RESOURCE && res.resource_limited == 1 &&
               res.sites_added == 0 && !res.coverage_closed && g.nedge == 0 &&
               !g.source[cjs].edges_complete && g.graph_incomplete);
        eg_free(&g);
        free(buf);
    }
    return 0;
}
