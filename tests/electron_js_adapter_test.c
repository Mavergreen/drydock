#include "electron/js_adapter.h"
#include <CommonCrypto/CommonDigest.h>
#include <assert.h>
#include <stdio.h>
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
int main(void) {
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
        assert(g.edge[0].call == EG_DYNAMIC_IMPORT && g.edge[0].unknown == 1 &&
               g.edge[0].start == 7 && g.edge[0].end == 21 &&
               g.target[0].binding == EG_BIND_UNKNOWN &&
               !strcmp(g.target[0].specifier, "'./missing.js'"));
        assert(g.edge[1].call == EG_DYNAMIC_IMPORT && g.edge[1].unknown == 1 &&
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
    /* Malformed/out-of-range/duplicate-key JSON commits zero facts and stays incomplete. */
    {
        const char *src = "require('x');";
        const char *cases[] = {
            "{not-json",
            "{\"status\":\"unknown\",\"sites\":[]}",
            "{\"status\":\"complete\",\"sites\":[{\"kind\":\"require\",\"binding\":\"bound\",\"start\":8,\"end\":99}]}",
            "{\"status\":\"complete\",\"sites\":[{\"kind\":\"eval\",\"binding\":\"bound\",\"start\":8,\"end\":11}]}",
            "{\"status\":\"complete\",\"sites\":[{\"kind\":\"dynamic_import\",\"binding\":\"bound\",\"start\":8,\"end\":11}]}",
            "{\"status\":\"complete\",\"sites\":[{\"kind\":\"dynamic_import\",\"binding\":\"shadowed\",\"start\":8,\"end\":11}]}",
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
    return 0;
}
