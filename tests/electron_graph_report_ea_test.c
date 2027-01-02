#include "electron/content_digests.h"
#include "electron/graph_report.h"
#include "electron/main_graph.h"
#include "electron/graph_report_ea.h"

#include <CommonCrypto/CommonDigest.h>
#include <assert.h>
#include <jansson.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static ec_content *g_content = NULL;

static void init_ea(ea_report *r) {
    memset(r, 0, sizeof *r);
    r->tool = "drydock-electron-test";
    r->name = strdup("TestApp.app");
    r->tree.content = g_content;
    r->payload.root = ET_NONE;
    r->payload.chosen = ET_NONE;
    r->payload.main = ET_NONE;
    assert(r->name && r->tree.content);
}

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

/* Verify raw RFC 8785 JCS bytes: ASCII bytewise-sorted object keys,
 * no whitespace outside strings, no trailing newline, no unescaped control chars. */
static void jcs_skip_str(const char **pp, const char *end, const char **out_start, size_t *out_len) {
    const char *p = *pp;
    assert(p < end && *p == '"');
    p++;
    if (out_start) *out_start = p;
    while (p < end && *p != '"') {
        if (*p == '\\') {
            p++;
            assert(p < end);
            assert(*p == '"' || *p == '\\' || *p == 'b' || *p == 'f' ||
                   *p == 'n' || *p == 'r' || *p == 't' || *p == 'u');
            if (*p == 'u') {
                assert(end - p >= 5);
                for (int k = 1; k <= 4; k++) {
                    char h = p[k];
                    assert((h >= '0' && h <= '9') || (h >= 'a' && h <= 'f'));
                }
                p += 4;
            }
        }
        p++;
    }
    assert(p < end && *p == '"');
    if (out_len) *out_len = (size_t)(p - *out_start);
    *pp = p + 1;
}

static void assert_raw_jcs(const char **pp, const char *end) {
    const char *p = *pp;
    assert(p < end);
    if (*p == '{') {
        char prev[128];
        size_t prev_len = 0;
        int has_prev = 0;
        p++;
        if (p < end && *p == '}') { *pp = p + 1; return; }
        for (;;) {
            const char *ks = NULL;
            size_t kl = 0;
            jcs_skip_str(&p, end, &ks, &kl);
            assert(kl < sizeof prev);
            for (size_t i = 0; i < kl; i++) assert((unsigned char)ks[i] < 0x80 && ks[i] != '\\');
            if (has_prev) {
                size_t min_l = prev_len < kl ? prev_len : kl;
                int c = memcmp(prev, ks, min_l);
                assert(c < 0 || (c == 0 && prev_len < kl));
            }
            memcpy(prev, ks, kl);
            prev_len = kl;
            has_prev = 1;
            assert(p < end && *p == ':');
            p++;
            assert_raw_jcs(&p, end);
            assert(p < end);
            if (*p == ',') { p++; continue; }
            assert(*p == '}');
            *pp = p + 1;
            return;
        }
    } else if (*p == '[') {
        p++;
        if (p < end && *p == ']') { *pp = p + 1; return; }
        for (;;) {
            assert_raw_jcs(&p, end);
            assert(p < end);
            if (*p == ',') { p++; continue; }
            assert(*p == ']');
            *pp = p + 1;
            return;
        }
    } else if (*p == '"') {
        jcs_skip_str(&p, end, NULL, NULL);
        *pp = p;
    } else {
        const char *vs = p;
        while (p < end && *p != ',' && *p != '}' && *p != ']') {
            assert(*p != ' ' && *p != '\t' && *p != '\r' && *p != '\n');
            p++;
        }
        assert(p > vs);
        if ((vs[0] >= '0' && vs[0] <= '9') || vs[0] == '-') {
            assert(!(p - vs == 2 && vs[0] == '-' && vs[1] == '0'));
            for (const char *q = vs; q < p; q++) {
                assert(*q != '.' && *q != 'e' && *q != 'E');
            }
        }
        *pp = p;
    }
}

static json_t *parse_jcs_strict(const uint8_t *buf, size_t len) {
    json_error_t err;
    json_t *root;
    const char *p = (const char *)buf;
    const char *end = p + len;
    assert(buf && len > 0 && buf[len - 1] != '\n');
    for (size_t i = 0; i < len; i++) {
        assert(buf[i] >= 0x20);
    }
    assert_raw_jcs(&p, end);
    assert(p == end);
    root = json_loadb((const char *)buf, len, JSON_REJECT_DUPLICATES, &err);
    assert(root && json_is_object(root));
    return root;
}

static int has_finding_code(json_t *findings, const char *code, const char *outcome) {
    size_t n = json_array_size(findings);
    for (size_t i = 0; i < n; i++) {
        json_t *f = json_array_get(findings, i);
        const char *c = json_string_value(json_object_get(f, "code"));
        const char *o = json_string_value(json_object_get(f, "outcome"));
        if (c && !strcmp(c, code) && o && !strcmp(o, outcome)) return 1;
    }
    return 0;
}

static void assert_no_supported(json_t *findings) {
    size_t n = json_array_size(findings);
    for (size_t i = 0; i < n; i++) {
        json_t *f = json_array_get(findings, i);
        const char *o = json_string_value(json_object_get(f, "outcome"));
        assert(o && strcmp(o, "supported") != 0 && strcmp(o, "will-adapt") != 0);
    }
}

static void test_invalid_args(void) {
    eg_graph g;
    ea_report r;
    memset(&g, 0, sizeof g);
    init_ea(&r);
    assert(epr_project_to_ea_report(NULL, NULL, &r) == EG_INVALID);
    assert(epr_project_to_ea_report(&g, NULL, NULL) == EG_INVALID);
    g.nsource = 1; /* NULL source array */
    assert(epr_project_to_ea_report(&g, NULL, &r) == EG_INVALID);
    memset(&g, 0, sizeof g); g.nedge = 1;
    assert(epr_project_to_ea_report(&g, NULL, &r) == EG_INVALID);
    memset(&g, 0, sizeof g); g.ntarget = 1;
    assert(epr_project_to_ea_report(&g, NULL, &r) == EG_INVALID);
    memset(&g, 0, sizeof g); g.nunknown_root = 1;
    assert(epr_project_to_ea_report(&g, NULL, &r) == EG_INVALID);
    memset(&g, 0, sizeof g); g.norigin = 1;
    assert(epr_project_to_ea_report(&g, NULL, &r) == EG_INVALID);
    ea_free(&r);
}

static void test_roundtrip_and_fail_closed_projection(void) {
    ej_loaded js = loaded("require('./x');", EJ_SCRIPT);
    ej_source s = make_src(1, &js);
    ej_inventory inv;
    ep_payload p;
    eg_graph g;
    epl_summary sum;
    ea_report r;
    char *gjson = NULL;
    size_t glen = 0;
    uint8_t *jcs = NULL;
    size_t jlen = 0;
    json_error_t err;
    json_t *groot, *eroot, *findings, *notes;
    FILE *sink;

    memset(&inv, 0, sizeof inv); inv.source = &s; inv.n = 1;
    memset(&p, 0, sizeof p); p.main = 1; p.main_state = EP_OK;
    assert(eg_init(&g, &inv, &p) == EG_ACCEPT);
    assert(eg_add_unknown_root(&g, EG_ROOT_PAGE, ET_NONE, 0, 0, "unbounded page", "file:///p.html") == EG_ACCEPT);
    assert(eg_evaluate(&g) == EG_ACCEPT);

    memset(&sum, 0, sizeof sum);
    sum.files_indexed = 1;
    sum.js_processed = 2;
    sum.js_complete = 1;
    sum.js_failed = 1;
    sum.js_resource_limited = 1;
    sum.edges_resolve_load_mismatch = 1;
    sum.edges_url_only_unproven = 1;
    sum.pages_resolver_refused = 1;
    sum.resolver_quirks = ER_QUIRK_RESOLVE_PATHS_OPT_FAILS_REL;
    sum.graph_incomplete = 1;
    sum.outside = 1;

    init_ea(&r);
    assert(epr_emit_json(&g, &sum, &gjson, &glen) == EG_ACCEPT);
    assert(epr_project_to_ea_report(&g, &sum, &r) == EG_ACCEPT);
    assert(ea_json(&r, &jcs, &jlen) == 0);

    sink = tmpfile();
    assert(sink);
    ea_summary(&r, sink);
    {
        char sbuf[4096];
        size_t sn;
        assert(fseek(sink, 0, SEEK_SET) == 0);
        sn = fread(sbuf, 1, sizeof sbuf - 1, sink);
        sbuf[sn] = '\0';
        assert(strstr(sbuf, "No fix is known:") != NULL);
        assert(strstr(sbuf, "JavaScript graph incomplete (2 known sources).") != NULL);
        assert(strstr(sbuf, "2 MiB Oxc RSS budget") != NULL);
    }
    fclose(sink);

    groot = json_loadb(gjson, glen, JSON_REJECT_DUPLICATES, &err);
    assert(groot);
    eroot = parse_jcs_strict(jcs, jlen);
    findings = json_object_get(eroot, "findings");
    notes = json_object_get(eroot, "notes");
    assert(json_is_array(findings) && json_is_array(notes));
    assert_no_supported(findings);
    assert(json_integer_value(json_object_get(json_object_get(eroot, "unread"), "javascript")) ==
           json_integer_value(json_object_get(json_object_get(groot, "summary"), "js_processed")));
    assert(has_finding_code(findings, "piece3-graph-incomplete", "unresolved"));
    assert(has_finding_code(findings, "piece3-js-resource-limited", "unresolved"));
    assert(has_finding_code(findings, "piece3-resolve-load-mismatch", "unresolved"));
    assert(has_finding_code(findings, "piece3-url-only-unproven", "unresolved"));
    assert(has_finding_code(findings, "piece3-page-resolver-refused", "unresolved"));
    assert(has_finding_code(findings, "piece3-unknown-root", "unresolved"));
    assert(json_array_size(notes) == 1);
    assert(!strcmp(json_string_value(json_object_get(json_array_get(notes, 0), "code")),
                   "piece3-resolver-quirks"));
    assert(json_object_get(json_array_get(notes, 0), "outcome") == NULL);

    json_decref(eroot);
    json_decref(groot);
    free(jcs);
    free(gjson);
    ea_free(&r);
    eg_free(&g);
}

static void test_lying_flags_still_fail_closed(void) {
    /* Caller claims graph_incomplete == 0, roots_complete == 1, outside == 0,
     * but js_resource_limited == 1 OR source.edges_complete == 0 must still emit unresolved. */
    ej_loaded js = loaded("1;", EJ_SCRIPT);
    ej_source s = make_src(1, &js);
    ej_inventory inv;
    ep_payload p;
    eg_graph g;
    epl_summary sum;
    ea_report r;
    uint8_t *jcs = NULL;
    size_t jlen = 0;
    json_t *eroot, *findings;

    memset(&inv, 0, sizeof inv); inv.source = &s; inv.n = 1;
    memset(&p, 0, sizeof p); p.main = 1; p.main_state = EP_OK;
    assert(eg_init(&g, &inv, &p) == EG_ACCEPT);
    g.graph_incomplete = 0;
    g.roots_complete = 1;
    g.outside = 0;
    g.source[0].edges_complete = 1;
    memset(&sum, 0, sizeof sum);
    sum.js_resource_limited = 1;

    init_ea(&r);
    assert(epr_project_to_ea_report(&g, &sum, &r) == EG_ACCEPT);
    assert(ea_json(&r, &jcs, &jlen) == 0);
    eroot = parse_jcs_strict(jcs, jlen);
    findings = json_object_get(eroot, "findings");
    assert_no_supported(findings);
    assert(has_finding_code(findings, "piece3-graph-incomplete", "unresolved"));
    assert(has_finding_code(findings, "piece3-js-resource-limited", "unresolved"));
    json_decref(eroot); free(jcs); ea_free(&r);

    /* Now js_resource_limited == 0, but source.edges_complete == 0 alone. */
    sum.js_resource_limited = 0;
    g.source[0].edges_complete = 0;
    init_ea(&r);
    assert(epr_project_to_ea_report(&g, &sum, &r) == EG_ACCEPT);
    assert(ea_json(&r, &jcs, &jlen) == 0);
    eroot = parse_jcs_strict(jcs, jlen);
    findings = json_object_get(eroot, "findings");
    assert_no_supported(findings);
    assert(has_finding_code(findings, "piece3-graph-incomplete", "unresolved"));
    json_decref(eroot); free(jcs); ea_free(&r);

    /* Clean graph: zero unresolved AND still zero supported findings. */
    g.source[0].edges_complete = 1;
    init_ea(&r);
    assert(epr_project_to_ea_report(&g, &sum, &r) == EG_ACCEPT);
    assert(ea_json(&r, &jcs, &jlen) == 0);
    eroot = parse_jcs_strict(jcs, jlen);
    findings = json_object_get(eroot, "findings");
    assert(json_array_size(findings) == 0);
    assert_no_supported(findings);
    json_decref(eroot); free(jcs); ea_free(&r);

    /* Lying flags: summary->outside, summary->edges_missing, source.state != EJ_READY,
     * and summary == NULL with context view deduplication + preserving higher r->javascript. */
    sum.outside = 1;
    init_ea(&r);
    r.javascript = 9; /* must not be lowered */
    assert(epr_project_to_ea_report(&g, &sum, &r) == EG_ACCEPT);
    assert(r.javascript == 9);
    assert(ea_json(&r, &jcs, &jlen) == 0);
    eroot = parse_jcs_strict(jcs, jlen);
    assert(has_finding_code(json_object_get(eroot, "findings"), "piece3-graph-incomplete", "unresolved"));
    json_decref(eroot); free(jcs); ea_free(&r);

    sum.outside = 0; sum.edges_missing = 1;
    init_ea(&r);
    assert(epr_project_to_ea_report(&g, &sum, &r) == EG_ACCEPT);
    assert(ea_json(&r, &jcs, &jlen) == 0);
    eroot = parse_jcs_strict(jcs, jlen);
    assert(has_finding_code(json_object_get(eroot, "findings"), "piece3-graph-incomplete", "unresolved"));
    json_decref(eroot); free(jcs); ea_free(&r);

    sum.edges_missing = 0;
    g.source[0].state = EJ_UNREADABLE;
    init_ea(&r);
    assert(epr_project_to_ea_report(&g, NULL, &r) == EG_ACCEPT);
    assert(ea_json(&r, &jcs, &jlen) == 0);
    eroot = parse_jcs_strict(jcs, jlen);
    assert(has_finding_code(json_object_get(eroot, "findings"), "piece3-graph-incomplete", "unresolved"));
    json_decref(eroot); free(jcs); ea_free(&r);

    /* Context view over member 1 counts as 1 distinct JS source, not 2. */
    g.source[0].state = EJ_READY;
    {
        size_t cjs;
        assert(eg_add_context(&g, 1, EG_CTX_COMMONJS, NULL, &cjs) == EG_ACCEPT);
        g.source[cjs].edges_complete = 1;
        g.graph_incomplete = 0; g.roots_complete = 1; g.outside = 0;
        init_ea(&r);
        assert(epr_project_to_ea_report(&g, NULL, &r) == EG_ACCEPT);
        assert(r.javascript == 1);
        ea_free(&r);
    }

    eg_free(&g);
}

static void test_main_graph(void) {
    ea_report r;
    init_ea(&r);
    ej_loaded input = loaded("require('a')", EJ_SCRIPT);
    ej_source src = make_src(7, &input);
    src.origin = EJ_ORIGIN_MAIN;
    r.payload.main = 7;
    r.payload.chosen = r.payload.code = 3;
    r.payload.main_state = EP_OK;
    r.javascript_sources.n = 1;
    r.javascript_sources.source = &src;
    const char *wire = "{\"status\":\"complete\",\"sites\":[{\"kind\":\"require\","
                       "\"binding\":\"bound\",\"start\":8,\"end\":11}]}\n";
#define FRAME_CASE(frame, code, room, want, count) do { \
    json_t *obj = emg_ingest(&r, &src, &input, frame, strlen(frame), code, room); \
    assert(obj && !strcmp(json_string_value(json_object_get(obj,"status")), want)); \
    assert(json_is_false(json_object_get(obj,"coverage_closed"))); \
    assert(json_array_size(json_object_get(obj,"sites")) == count); \
    json_decref(obj); \
} while (0)
    FRAME_CASE(wire, 1, 1, "gate-error", 0);
    FRAME_CASE(wire, 0, 0, "budget", 0);
    FRAME_CASE("{\"status\":\"invalid\",\"sites\":[]}\n", 1, 1, "invalid", 0);
    FRAME_CASE("{\"status\":\"resource\",\"sites\":[]}\n", 2, 1, "resource", 0);
    FRAME_CASE("{\"status\":\"complete\",\"sites\":[]}", 0, 1, "gate-error", 0);
    FRAME_CASE("{\"status\":\"complete\",\"sites\":[],\"sites\":[]}\n", 0, 1, "gate-error", 0);
    FRAME_CASE("{\"status\":\"complete\",\"sites\":[{\"kind\":\"require\","
               "\"binding\":\"bound\",\"start\":8,\"end\":11},{\"kind\":\"import\","
               "\"binding\":\"bound\",\"start\":1,\"end\":3}]}\n", 0, 2, "gate-error", 0);
    FRAME_CASE("{\"status\":\"complete\",\"sites\":[{\"kind\":\"import\","
               "\"binding\":\"shadowed\",\"start\":1,\"end\":3}]}\n", 0, 1, "gate-error", 0);
    r.payload.unsure = 1;
    FRAME_CASE(wire, 0, 1, "unqualified", 0);
    r.payload.unsure = 0;
    r.payload.module = 1;
    FRAME_CASE(wire, 0, 1, "unqualified", 0);
    r.payload.module = 0;
    src.sha256[0] ^= 1;
    FRAME_CASE(wire, 0, 1, "unqualified", 0);
    src.sha256[0] ^= 1;
    assert(r.nf == 0);
    FRAME_CASE(wire, 0, 1, "observed", 1);
    assert(r.nf == 1 && !strcmp(r.f[0].code, "piece3-graph-incomplete"));
#undef FRAME_CASE
    r.javascript_sources.n = 0;
    r.javascript_sources.source = NULL;
    ea_free(&r);
}

static void test_strict(void) {
    ea_report r = {.tool = NULL};
    assert(!ea_strict_blocked(&r));
    assert(!ea_add(&r, EA_SUPPORTED, "known", "", NULL, "Known."));
    assert(!ea_add(&r, EA_NOTE, "window-class-unenforced", "", NULL, "Note."));
    assert(!ea_add(&r, EA_WILL_ADAPT, "minimum-system", "", NULL, "Will adapt."));
    assert(!ea_strict_blocked(&r));
    /* Deliberately inconsistent counters isolate the verdict from the
     * presentation layer. Real open scans emit javascript-not-read. */
    r.javascript = 7;
    r.static_analysis = json_pack("{s:b,s:i,s:i}", "coverage_closed", 0, "failed", 1, "omitted", 2);
    assert(r.static_analysis && !ea_strict_blocked(&r));
    assert(!ea_add(&r, EA_UNRESOLVED, "javascript-not-read", "", NULL, "Open."));
    assert(ea_strict_blocked(&r));
    r.f[3].outcome = EA_SUPPORTED;
    assert(!ea_strict_blocked(&r));
    r.f[1].outcome = EA_UNRESOLVED;
    assert(ea_strict_blocked(&r));
    r.f[1].outcome = EA_NOTE;
    r.f[0].outcome = EA_UNSUPPORTED;
    assert(ea_strict_blocked(&r));
    ea_free(&r);
}

int main(int argc, char **argv) {
    test_strict();
    const char *ref_dir = argc > 1 ? argv[1] : "reference/electron";
    char why[512];
    assert(ec_open(ref_dir, ec_digests, sizeof ec_digests / sizeof *ec_digests,
                   &g_content, why, sizeof why) == 0);
    test_invalid_args();
    test_main_graph();
    test_roundtrip_and_fail_closed_projection();
    test_lying_flags_still_fail_closed();
    ec_free(g_content);
    return 0;
}
