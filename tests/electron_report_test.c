#include "electron/graph_report.h"

#include <CommonCrypto/CommonDigest.h>
#include <assert.h>
#include <jansson.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static ej_loaded loaded(const char *s, ej_mode mode) {
    ej_loaded x;
    memset(&x, 0, sizeof x);
    x.bytes = (uint8_t *)s;
    x.n = strlen(s);
    x.mode = mode;
    return x;
}

static ej_source make_src(size_t member, const ej_loaded *x) {
    ej_source s;
    memset(&s, 0, sizeof s);
    s.member = member;
    s.size = x->n;
    s.mode = x->mode;
    s.state = EJ_READY;
    CC_SHA256(x->bytes, (CC_LONG)x->n, s.sha256);
    return s;
}

static void check_valid_json_bytes(const char *json, size_t len) {
    json_error_t err;
    json_t *root;
    assert(json && len > 0 && json[len - 1] == '\n' && strlen(json) == len);
    for (size_t i = 0; i < len - 1; i++) {
        unsigned char c = (unsigned char)json[i];
        assert(c >= 0x20 && c != 0x7f);
    }
    root = json_loadb(json, len, JSON_REJECT_DUPLICATES, &err);
    assert(root && json_is_object(root));
    assert(!strcmp(json_string_value(json_object_get(root, "schema")),
                   "drydock.electron.piece3.report.v1"));
    json_decref(root);
}

static void test_invalid_args_and_empty(void) {
    eg_graph g;
    char *json = NULL;
    size_t len = 0;
    ej_inventory inv;
    ep_payload p;
    memset(&g, 0, sizeof g);
    memset(&inv, 0, sizeof inv);
    memset(&p, 0, sizeof p);
    p.main = ET_NONE; p.main_state = EP_MISSING;

    assert(epr_emit_json(NULL, NULL, &json, &len) == EG_INVALID);
    assert(epr_emit_json(&g, NULL, NULL, &len) == EG_INVALID);
    assert(epr_emit_json(&g, NULL, &json, NULL) == EG_INVALID);

    assert(eg_init(&g, &inv, &p) == EG_ACCEPT);
    assert(epr_emit_json(&g, NULL, &json, &len) == EG_ACCEPT);
    check_valid_json_bytes(json, len);
    free(json);
    eg_free(&g);
}

static void build_order_graph(eg_graph *g, int reverse) {
    ej_loaded js_a = loaded("eval('1');require('./b');require('./c');", EJ_SCRIPT);
    ej_loaded js_b = loaded("module.exports=1;", EJ_SCRIPT);
    ej_source s[2];
    ej_inventory inv;
    ep_payload p;
    eg_candidate f1_cand, cands[2];
    eg_fact f1, f2;
    size_t view_a, view_b;

    s[0] = make_src(10, &js_a);
    s[1] = make_src(20, &js_b);
    if (reverse) {
        ej_source tmp = s[0]; s[0] = s[1]; s[1] = tmp;
    }
    memset(&inv, 0, sizeof inv);
    inv.source = s; inv.n = 2;
    memset(&p, 0, sizeof p);
    p.main = 10; p.main_state = EP_OK;
    assert(eg_init(g, &inv, &p) == EG_ACCEPT);

    assert(eg_add_context(g, 10, EG_CTX_COMMONJS, NULL, &view_a) == EG_ACCEPT);
    assert(eg_add_context(g, 20, EG_CTX_COMMONJS, NULL, &view_b) == EG_ACCEPT);
    assert(eg_qualify_main(g, view_a, 1) == EG_ACCEPT);

    f1_cand.specifier = "eval('1')"; f1_cand.member = ET_NONE; f1_cand.binding = EG_BIND_UNKNOWN;
    cands[0].specifier = "z_spec"; cands[0].member = ET_NONE; cands[0].binding = EG_BIND_UNKNOWN;
    cands[1].specifier = "a_spec"; cands[1].member = 20; cands[1].binding = EG_BIND_MEMBER;
    if (reverse) {
        eg_candidate tmp = cands[0]; cands[0] = cands[1]; cands[1] = tmp;
    }
    memset(&f1, 0, sizeof f1);
    f1.start = 0; f1.end = 9; f1.call = EG_DYNAMIC_IMPORT; f1.subtype = EG_SUB_EVAL;
    f1.candidate = &f1_cand; f1.n = 1;
    memset(&f2, 0, sizeof f2);
    f2.start = 10; f2.end = 24; f2.call = EG_REQUIRE; f2.subtype = EG_SUB_REQUIRE_RESOLVE_OPTS;
    f2.candidate = cands; f2.n = 2;

    if (!reverse) {
        size_t t1 = ET_NONE, t2[2] = { ET_NONE, view_b };
        assert(eg_add_context_fact(g, view_a, &js_a, &f1, &t1, 1) == EG_ACCEPT);
        assert(eg_add_context_fact(g, view_a, &js_a, &f2, t2, 1) == EG_ACCEPT);
        assert(eg_add_unknown_root(g, EG_ROOT_PAGE, view_a, 0, 9, "reason_a", "file:///a.html") == EG_ACCEPT);
        assert(eg_add_unknown_root(g, EG_ROOT_WORKER, ET_NONE, 0, 0, "reason_b", "worker.js") == EG_ACCEPT);
    } else {
        size_t t1 = ET_NONE, t2[2] = { view_b, ET_NONE };
        assert(eg_add_unknown_root(g, EG_ROOT_WORKER, ET_NONE, 0, 0, "reason_b", "worker.js") == EG_ACCEPT);
        assert(eg_add_unknown_root(g, EG_ROOT_PAGE, view_a, 0, 9, "reason_a", "file:///a.html") == EG_ACCEPT);
        assert(eg_add_context_fact(g, view_a, &js_a, &f2, t2, 1) == EG_ACCEPT);
        assert(eg_add_context_fact(g, view_a, &js_a, &f1, &t1, 1) == EG_ACCEPT);
    }
    assert(eg_evaluate(g) == EG_ACCEPT);
}

static void test_order_independence_and_fields(void) {
    eg_graph g1, g2;
    epl_summary sum;
    char *j1 = NULL, *j2 = NULL;
    size_t l1 = 0, l2 = 0;
    json_error_t err;
    json_t *root, *jsum, *jquirks, *jgraph, *jedges;

    memset(&sum, 0, sizeof sum);
    sum.files_indexed = 2;
    sum.js_processed = 3;
    sum.js_complete = 2;
    sum.js_failed = 1;
    sum.js_resource_limited = 1;
    sum.edges_resolve_load_mismatch = 1;
    sum.resolver_quirks = ER_QUIRK_RESOLVE_PATHS_OPT_FAILS_REL | ER_QUIRK_NO_GLOBALTHIS | (1u << 20);
    sum.graph_incomplete = 1;
    sum.outside = 1;

    build_order_graph(&g1, 0);
    build_order_graph(&g2, 1);
    assert(epr_emit_json(&g1, &sum, &j1, &l1) == EG_ACCEPT);
    assert(epr_emit_json(&g2, &sum, &j2, &l2) == EG_ACCEPT);
    check_valid_json_bytes(j1, l1);
    check_valid_json_bytes(j2, l2);
    assert(l1 == l2 && memcmp(j1, j2, l1) == 0);

    root = json_loadb(j1, l1, JSON_REJECT_DUPLICATES, &err);
    assert(root);
    jsum = json_object_get(root, "summary");
    assert(json_integer_value(json_object_get(jsum, "js_resource_limited")) == 1);
    assert(json_is_true(json_object_get(jsum, "graph_incomplete")));
    jquirks = json_object_get(jsum, "resolver_quirk_names");
    assert(json_array_size(jquirks) == 3);
    assert(!strcmp(json_string_value(json_array_get(jquirks, 0)), "no_globalthis"));
    assert(!strcmp(json_string_value(json_array_get(jquirks, 1)), "resolve_paths_opt_fails_rel"));
    assert(!strcmp(json_string_value(json_array_get(jquirks, 2)), "unknown_quirk"));
    jgraph = json_object_get(root, "graph");
    assert(json_integer_value(json_object_get(jgraph, "main_source_member")) == 10);
    assert(json_integer_value(json_object_get(jgraph, "main_source_index")) == 1);
    jedges = json_object_get(jgraph, "edges");
    assert(json_array_size(jedges) == 2);
    assert(!strcmp(json_string_value(json_object_get(json_array_get(jedges, 0), "subtype")), "eval"));
    assert(json_integer_value(json_object_get(json_array_get(jedges, 0), "source_index")) == 1);
    assert(!strcmp(json_string_value(json_object_get(json_array_get(jedges, 1), "subtype")), "require_resolve_opts"));
    {
        json_t *cands = json_object_get(json_array_get(jedges, 1), "candidates");
        assert(!strcmp(json_string_value(json_object_get(json_array_get(cands, 0), "specifier")), "a_spec"));
        assert(json_integer_value(json_object_get(json_array_get(cands, 0), "target_index")) == 3);
        assert(!strcmp(json_string_value(json_object_get(json_array_get(cands, 1), "specifier")), "z_spec"));
        assert(json_is_null(json_object_get(json_array_get(cands, 1), "target_index")));
    }
    {
        json_t *uroots = json_object_get(jgraph, "unknown_roots");
        assert(json_array_size(uroots) == 2);
        assert(!strcmp(json_string_value(json_object_get(json_array_get(uroots, 0), "root_kind")), "page"));
        assert(json_integer_value(json_object_get(json_array_get(uroots, 0), "source_index")) == 1);
        assert(!strcmp(json_string_value(json_object_get(json_array_get(uroots, 1), "root_kind")), "worker"));
        assert(json_is_null(json_object_get(json_array_get(uroots, 1), "source_index")));
    }
    json_decref(root);

    free(j1);
    free(j2);
    eg_free(&g1);
    eg_free(&g2);
}

static void test_escaping_and_invalid_utf8(void) {
    ej_loaded js = loaded("require('x');", EJ_SCRIPT);
    ej_source s = make_src(1, &js);
    ej_inventory inv;
    ep_payload p;
    eg_graph g;
    eg_candidate cand;
    eg_fact f;
    size_t view;
    char *json = NULL;
    size_t len = 0;
    json_error_t err;
    json_t *root, *jedge, *jcand;
    const char *spec = "a\"b\\c\b\f\n\r\t\x01\x1f\x7f"
                       "\xc3\xa9" "\xe2\x9c\x93" "\xf0\x9f\x9a\x80"
                       "\xff" "\xc0\xaf" "\xe0\x80\xaf" "\xf0\x80\x80\xaf"
                       "\xf4\x90\x80\x80" "\xed\xa0\x80" "\xe2\x9c";
    const char *expected = "a\"b\\c\b\f\n\r\t\x01\x1f\x7f"
                           "\xc3\xa9" "\xe2\x9c\x93" "\xf0\x9f\x9a\x80"
                           "\xef\xbf\xbd" /* ff */
                           "\xef\xbf\xbd\xef\xbf\xbd" /* c0 af */
                           "\xef\xbf\xbd\xef\xbf\xbd\xef\xbf\xbd" /* e0 80 af */
                           "\xef\xbf\xbd\xef\xbf\xbd\xef\xbf\xbd\xef\xbf\xbd" /* f0 80 80 af */
                           "\xef\xbf\xbd\xef\xbf\xbd\xef\xbf\xbd\xef\xbf\xbd" /* f4 90 80 80 */
                           "\xef\xbf\xbd\xef\xbf\xbd\xef\xbf\xbd" /* ed a0 80 */
                           "\xef\xbf\xbd\xef\xbf\xbd"; /* truncated e2 9c */

    memset(&inv, 0, sizeof inv); inv.source = &s; inv.n = 1;
    memset(&p, 0, sizeof p); p.main = 1; p.main_state = EP_OK;
    assert(eg_init(&g, &inv, &p) == EG_ACCEPT);
    assert(eg_add_context(&g, 1, EG_CTX_COMMONJS, NULL, &view) == EG_ACCEPT);
    assert(eg_qualify_main(&g, view, 1) == EG_ACCEPT);
    cand.specifier = spec; cand.member = ET_NONE; cand.binding = EG_BIND_UNKNOWN;
    memset(&f, 0, sizeof f);
    f.start = 0; f.end = 13; f.call = EG_REQUIRE; f.subtype = EG_SUB_COMPUTED_REQUIRE;
    f.candidate = &cand; f.n = 1;
    {
        size_t t = ET_NONE;
        assert(eg_add_context_fact(&g, view, &js, &f, &t, 1) == EG_ACCEPT);
    }
    assert(eg_evaluate(&g) == EG_ACCEPT);
    assert(epr_emit_json(&g, NULL, &json, &len) == EG_ACCEPT);
    check_valid_json_bytes(json, len);
    assert(strstr(json, "\\u0001") != NULL);
    assert(strstr(json, "\\u001f") != NULL);
    assert(strstr(json, "\\u007f") != NULL);
    assert(strstr(json, "\\ufffd") != NULL);
    root = json_loadb(json, len, JSON_REJECT_DUPLICATES, &err);
    assert(root);
    jedge = json_array_get(json_object_get(json_object_get(root, "graph"), "edges"), 0);
    jcand = json_array_get(json_object_get(jedge, "candidates"), 0);
    assert(!strcmp(json_string_value(json_object_get(jcand, "specifier")), expected));
    json_decref(root);

    free(json);
    eg_free(&g);
}

static void test_malformed_graph_rejected(void) {
    eg_graph g;
    eg_edge bad_edge;
    char *json = NULL;
    size_t len = 0;

    memset(&g, 0, sizeof g);
    g.main_source = 5; /* out of range with nsource == 0 */
    assert(epr_emit_json(&g, NULL, &json, &len) == EG_INVALID && !json && !len);

    memset(&g, 0, sizeof g);
    g.main_source = ET_NONE;
    g.nsource = 1; /* NULL source array */
    json = (char *)"sentinel";
    len = 999;
    assert(epr_emit_json(&g, NULL, &json, &len) == EG_INVALID && !json && !len);

    memset(&g, 0, sizeof g); g.main_source = ET_NONE; g.nedge = 1;
    assert(epr_emit_json(&g, NULL, &json, &len) == EG_INVALID && !json && !len);
    memset(&g, 0, sizeof g); g.main_source = ET_NONE; g.ntarget = 1;
    assert(epr_emit_json(&g, NULL, &json, &len) == EG_INVALID && !json && !len);
    memset(&g, 0, sizeof g); g.main_source = ET_NONE; g.nunknown_root = 1;
    assert(epr_emit_json(&g, NULL, &json, &len) == EG_INVALID && !json && !len);
    memset(&g, 0, sizeof g); g.main_source = ET_NONE; g.norigin = 1;
    assert(epr_emit_json(&g, NULL, &json, &len) == EG_INVALID && !json && !len);

    memset(&g, 0, sizeof g);
    memset(&bad_edge, 0, sizeof bad_edge);
    g.main_source = ET_NONE;
    bad_edge.source = ET_NONE;
    bad_edge.first_candidate = ET_NONE; /* overflow trap if added to n */
    bad_edge.n = 1;
    g.edge = &bad_edge; g.nedge = 1;
    assert(epr_emit_json(&g, NULL, &json, &len) == EG_INVALID && !json && !len);
}

int main(void) {
    test_invalid_args_and_empty();
    test_malformed_graph_rejected();
    test_order_independence_and_fields();
    test_escaping_and_invalid_utf8();
    if (getenv("DRYDOCK_REPORT_DUMP")) {
        eg_graph g;
        epl_summary sum;
        char *json = NULL;
        size_t len = 0;
        memset(&sum, 0, sizeof sum);
        sum.files_indexed = 2; sum.js_processed = 2; sum.js_complete = 2;
        sum.resolver_quirks = ER_QUIRK_RESOLVE_PATHS_OPT_FAILS_REL;
        sum.graph_incomplete = 1; sum.outside = 1;
        build_order_graph(&g, 0);
        assert(epr_emit_json(&g, &sum, &json, &len) == EG_ACCEPT);
        assert(fwrite(json, 1, len, stdout) == len);
        free(json);
        eg_free(&g);
    }
    return 0;
}
