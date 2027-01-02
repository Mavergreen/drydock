#include "electron/graph_internal.h"
#include <CommonCrypto/CommonDigest.h>
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef EG_TEST_HOOK
extern void *(*eg_eval_alloc)(size_t);
extern size_t eg_origin_adds;
extern size_t eg_loaded_hashes, eg_dedup_checks;
extern size_t eg_spread_scans;
static void *no_eval_memory(size_t n) { (void)n; return NULL; }
#endif

static ej_loaded loaded(const char *text) {
    ej_loaded x;
    memset(&x, 0, sizeof x);
    x.bytes = (uint8_t *)text;
    x.n = strlen(text);
    return x;
}
static ej_source file(size_t member, const ej_loaded *x, ej_state state) {
    ej_source s;
    memset(&s, 0, sizeof s);
    s.member = member;
    s.size = x->n;
    s.state = state;
    CC_SHA256(x->bytes, (CC_LONG)x->n, s.sha256);
    return s;
}
static void setup(eg_graph *g, ej_source *sources, size_t n, size_t main,
                  ep_main state) {
    ej_inventory v;
    ep_payload p;
    memset(&v, 0, sizeof v);
    memset(&p, 0, sizeof p);
    v.source = sources; v.n = n;
    p.main = main; p.main_state = state;
    assert(eg_init(g, &v, &p) == EG_ACCEPT);
}
static void cover(eg_graph *g, size_t member, const ej_loaded *x) {
    size_t i = eg_find_member(g, member);
    assert(i != ET_NONE);
    assert(eg_cover_source(g, i, x, 1) == EG_ACCEPT);
}
static void empty_and_roots(void) {
    eg_graph g;
    ej_loaded a = loaded("main"), b = loaded("other");
    ej_source s[2] = {file(11, &a, EJ_READY), file(12, &b, EJ_READY)};
    setup(&g, NULL, 0, ET_NONE, EP_MISSING);
    assert(eg_evaluate(&g) == EG_ACCEPT);
    assert(g.graph_incomplete && g.outside && g.nsource == 0);
    assert(g.norigin == 1 && g.origin[0].kind == EG_ORIGIN_MAIN &&
           g.origin[0].source == ET_NONE);
    eg_free(&g);

    setup(&g, s, 1, 11, EP_OK);
    cover(&g, 11, &a); eg_roots_qualified(&g);
    assert(eg_evaluate(&g) == EG_ACCEPT && !g.graph_incomplete && !g.outside);
    assert(eg_add_file(&g, &s[1], NULL) == EG_ACCEPT);
    assert(!g.roots_complete);
    assert(eg_evaluate(&g) == EG_ACCEPT && g.graph_incomplete && !g.outside);
    eg_free(&g);

    setup(&g, s, 2, 11, EP_OK);
    assert(g.source[eg_find_member(&g, 11)].root);
    assert(!g.source[eg_find_member(&g, 12)].root);
    assert(eg_evaluate(&g) == EG_ACCEPT);
    assert(g.source[eg_find_member(&g, 12)].may_reach && g.outside);
    cover(&g, 11, &a);
    eg_roots_qualified(&g);
    assert(eg_evaluate(&g) == EG_ACCEPT);
    assert(!g.source[eg_find_member(&g, 12)].may_reach);
    assert(!g.outside && !g.graph_incomplete && g.norigin == 0);
    eg_free(&g);

    setup(&g, s, 2, ET_NONE, EP_MISSING);
    cover(&g, 11, &a); cover(&g, 12, &b);
    eg_roots_qualified(&g);
    assert(eg_evaluate(&g) == EG_ACCEPT);
    assert(g.outside && g.graph_incomplete &&
           g.source[eg_find_member(&g, 12)].may_reach);
    eg_free(&g);

    s[0].size = ((uint64_t)64 << 20) + 1;
    s[0].state = EJ_TOO_LARGE;
    setup(&g, s, 1, 11, EP_OK);
    eg_roots_qualified(&g);
    assert(eg_evaluate(&g) == EG_ACCEPT && g.outside && g.graph_incomplete);
    assert(g.norigin == 1 && g.origin[0].kind == EG_ORIGIN_SOURCE);
    eg_free(&g);
}
static void identities_and_evidence(void) {
    eg_graph g;
    ej_loaded a = loaded("require('x')"), changed = loaded("require('y')");
    ej_loaded inline_bytes = loaded("x()"), bad_inline = loaded("y()"), page_bytes;
    uint8_t page_data[103], stale_data[103];
    ej_source main = file(3, &a, EJ_READY), extensionless = file(50, &a, EJ_READY), page;
    memset(page_data, ' ', sizeof page_data);
    memcpy(page_data + 100, "x()", 3);
    memset(&page_bytes, 0, sizeof page_bytes);
    page_bytes.bytes = page_data; page_bytes.n = sizeof page_data;
    page_bytes.mode = EJ_PAGE_BYTES;
    page = file(91, &page_bytes, EJ_READY);
    page.mode = EJ_PAGE_BYTES;
    size_t i, again, other;
    eg_candidate candidate = {"./other", 50, EG_BIND_MEMBER};
    eg_fact fact = {0, 12, EG_REQUIRE, &candidate, 1, EG_SUB_NONE};
    setup(&g, &main, 1, 3, EP_OK);
    eg_roots_qualified(&g);
    assert(eg_add_file(&g, &extensionless, &i) == EG_ACCEPT);
    assert(!g.roots_complete);
    assert(eg_find_member(&g, 50) == i);
    assert(eg_add_file(&g, &extensionless, &again) == EG_ACCEPT && i == again);
    extensionless.sha256[0] ^= 1;
    assert(eg_add_file(&g, &extensionless, NULL) == EG_INVALID);
    assert(eg_add_inline(&g, 91, 100, 103, "file:///page.html",
                         &page_bytes, &inline_bytes, &i) == EG_INVALID);
    assert(eg_add_file(&g, &page, NULL) == EG_ACCEPT);
    eg_roots_qualified(&g);
    assert(eg_add_inline(&g, 91, 100, 103, "file:///page.html",
                         &page_bytes, &inline_bytes, &i) == EG_ACCEPT);
    assert(!g.roots_complete);
    assert(eg_add_inline(&g, 91, 100, 103, "file:///page.html",
                         &page_bytes, &inline_bytes, &again) == EG_ACCEPT);
    assert(i == again && g.source[i].member == ET_NONE);
    assert(eg_add_inline(&g, 91, 100, 103, "file:///other.html",
                         &page_bytes, &inline_bytes, &other) == EG_ACCEPT);
    assert(i != other);
    eg_roots_qualified(&g);
    assert(eg_add_inline(&g, 91, 100, 103, "file:///page.html",
                         &page_bytes, &bad_inline, NULL) == EG_INVALID);
    assert(!g.roots_complete);
    assert(eg_add_inline(&g, 91, 99, 102, "file:///page.html",
                         &page_bytes, &inline_bytes, NULL) == EG_INVALID);
    {
        ej_loaded four_bytes = loaded("x()x");
        assert(eg_add_inline(&g, 91, 100, 104, "file:///page.html",
                             &page_bytes, &four_bytes, NULL) == EG_INVALID);
    }
    memcpy(stale_data, page_data, sizeof stale_data);
    stale_data[0] = '!';
    {
        ej_loaded stale_page = page_bytes;
        stale_page.bytes = stale_data;
        assert(eg_add_inline(&g, 91, 100, 103, "file:///page.html",
                             &stale_page, &inline_bytes, NULL) == EG_INVALID);
    }
    assert(eg_add_root(&g, i, EG_ROOT_PAGE, 0) == EG_INVALID);
    assert(eg_add_fact(&g, eg_find_member(&g, 3), &changed, &fact, 1) == EG_INVALID);
    fact.end = 13;
    assert(eg_add_fact(&g, eg_find_member(&g, 3), &a, &fact, 1) == EG_INVALID);
    fact.end = 12;
    assert(eg_add_fact(&g, eg_find_member(&g, 3), &a, &fact, 0) == EG_INVALID);
    assert(eg_add_fact(&g, eg_find_member(&g, 3), &a, &fact, 1) == EG_ACCEPT);
    assert(eg_cover_source(&g, eg_find_member(&g, 3), &changed, 1) == EG_INVALID);
    assert(eg_cover_source(&g, eg_find_member(&g, 3), &a, 0) == EG_INVALID);
    {
        ej_loaded wrong_mode = a;
        wrong_mode.mode = EJ_MODULE;
        assert(eg_cover_source(&g, eg_find_member(&g, 3), &wrong_mode, 1) == EG_INVALID);
    }
    eg_free(&g);
}
static void closure_and_unknown(void) {
    eg_graph g;
    ej_loaded a = loaded("A"), b = loaded("B"), c = loaded("C"), d = loaded("D");
    ej_source s[4] = {file(1, &a, EJ_READY), file(2, &b, EJ_READY),
                     file(3, &c, EJ_READY), file(4, &d, EJ_READY)};
    eg_candidate ab = {"./b", 2, EG_BIND_MEMBER}, bc = {"./c", 3, EG_BIND_MEMBER};
    eg_candidate cb = {"./b", 2, EG_BIND_MEMBER}, unknown = {"dynamic", ET_NONE, EG_BIND_UNKNOWN};
    eg_fact f = {0, 1, EG_REQUIRE, &ab, 1, EG_SUB_NONE};
    setup(&g, s, 4, 1, EP_OK);
    assert(eg_add_fact(&g, eg_find_member(&g, 1), &a, &f, 1) == EG_ACCEPT);
    f.candidate = &bc;
    assert(eg_add_fact(&g, eg_find_member(&g, 2), &b, &f, 1) == EG_ACCEPT);
    f.candidate = &cb;
    assert(eg_add_fact(&g, eg_find_member(&g, 3), &c, &f, 1) == EG_ACCEPT);
    cover(&g, 1, &a); cover(&g, 2, &b); cover(&g, 3, &c); cover(&g, 4, &d);
    eg_roots_qualified(&g);
    assert(eg_evaluate(&g) == EG_ACCEPT);
    assert(!g.graph_incomplete && !g.outside);
    assert(g.source[eg_find_member(&g, 3)].may_reach);
    assert(!g.source[eg_find_member(&g, 4)].may_reach);
    f.candidate = &unknown;
    assert(eg_add_fact(&g, eg_find_member(&g, 4), &d, &f, 1) == EG_ACCEPT);
    cover(&g, 4, &d);
    assert(eg_evaluate(&g) == EG_ACCEPT);
    assert(!g.outside && !g.source[eg_find_member(&g, 4)].may_reach);
    assert(eg_add_root(&g, eg_find_member(&g, 4), EG_ROOT_WORKER, 1) == EG_ACCEPT);
    assert(eg_evaluate(&g) == EG_ACCEPT);
    assert(g.outside && g.graph_incomplete);
    assert(g.norigin == 1 && g.origin[0].kind == EG_ORIGIN_EDGE &&
           g.origin[0].source == eg_find_member(&g, 4) &&
           g.origin[0].start == 0 && g.origin[0].end == 1);
    for (size_t i = 0; i < g.nsource; i++) assert(g.source[i].may_reach);
    eg_free(&g);
}
static void spread_once_per_evaluation(void) {
    enum { count = 64 };
    eg_graph g;
    ej_loaded x = loaded("x");
    ej_source s[count];
    eg_candidate unknown = {"dynamic", ET_NONE, EG_BIND_UNKNOWN};
    eg_fact f = {0, 1, EG_REQUIRE, &unknown, 1, EG_SUB_NONE};

    for (size_t i = 0; i < count; i++) s[i] = file(i, &x, EJ_READY);
    setup(&g, s, count, 0, EP_OK);
    for (size_t i = 0; i < count; i++) {
        assert(eg_add_fact(&g, i, &x, &f, 1) == EG_ACCEPT);
        if (i % 2 == 0) cover(&g, i, &x);
    }
    eg_roots_qualified(&g);
    /* Repeat with one root, then start with every source already queued. */
    for (int pass = 0; pass < 3; pass++) {
        if (pass == 2) {
            for (size_t i = 1; i < count; i++)
                assert(eg_add_root(&g, i, EG_ROOT_WORKER, 1) == EG_ACCEPT);
            eg_roots_qualified(&g);
        }
#ifdef EG_TEST_HOOK
        eg_spread_scans = 0;
#endif
        assert(eg_evaluate(&g) == EG_ACCEPT && g.outside && g.graph_incomplete);
        assert(g.norigin == count + count / 2);
        for (size_t i = 0; i < count / 2; i++)
            assert(g.origin[i].kind == EG_ORIGIN_SOURCE && g.origin[i].source == 2 * i + 1);
        for (size_t i = 0; i < count; i++) {
            assert(g.source[i].may_reach);
            assert(g.origin[count / 2 + i].kind == EG_ORIGIN_EDGE &&
                   g.origin[count / 2 + i].source == i);
        }
#ifdef EG_TEST_HOOK
        assert(eg_spread_scans == (pass == 2 ? 0u : 1u));
#endif
    }
    eg_free(&g);
}
static void missing_bound_target(void) {
    eg_graph g;
    ej_loaded a = loaded("A"), b = loaded("B");
    ej_source s[2] = {file(1, &a, EJ_READY), file(2, &b, EJ_READY)};
    eg_candidate missing = {"./missing", 999, EG_BIND_MEMBER};
    eg_fact f = {0, 1, EG_REQUIRE, &missing, 1, EG_SUB_NONE};
    setup(&g, s, 2, 1, EP_OK);
    assert(eg_add_fact(&g, eg_find_member(&g, 1), &a, &f, 1) == EG_ACCEPT);
    assert(g.ntarget == 1 && g.target[0].binding == EG_BIND_UNKNOWN);
    cover(&g, 1, &a); cover(&g, 2, &b); eg_roots_qualified(&g);
    assert(eg_evaluate(&g) == EG_ACCEPT && g.outside);
    assert(g.source[eg_find_member(&g, 2)].may_reach);
    eg_free(&g);
}
static void external_binding(void) {
    eg_graph g;
    ej_loaded a = loaded("A"), b = loaded("B");
    ej_source s[2] = {file(1, &a, EJ_READY), file(2, &b, EJ_READY)};
    eg_candidate builtin = {"node:fs", ET_NONE, EG_BIND_BUILTIN};
    eg_candidate outside = {"/tmp/unread.js", ET_NONE, EG_BIND_EXTERNAL_UNREAD};
    eg_fact f = {0, 1, EG_REQUIRE, &builtin, 1, EG_SUB_NONE};
    setup(&g, s, 2, 1, EP_OK);
    assert(eg_add_fact(&g, eg_find_member(&g, 1), &a, &f, 1) == EG_ACCEPT);
    cover(&g, 1, &a); eg_roots_qualified(&g);
    assert(eg_evaluate(&g) == EG_ACCEPT && !g.outside && !g.graph_incomplete);
    assert(!g.source[eg_find_member(&g, 2)].may_reach);
    eg_free(&g);

    setup(&g, s, 2, 1, EP_OK);
    f.candidate = &outside;
    assert(eg_add_fact(&g, eg_find_member(&g, 1), &a, &f, 1) == EG_ACCEPT);
    cover(&g, 1, &a); cover(&g, 2, &b); eg_roots_qualified(&g);
    assert(eg_evaluate(&g) == EG_ACCEPT && g.outside && g.graph_incomplete);
    assert(g.norigin == 1 && g.origin[0].kind == EG_ORIGIN_EDGE);
    assert(!strcmp(g.origin[0].reason, "External JavaScript is unreadable."));
    assert(g.source[eg_find_member(&g, 2)].may_reach);
    eg_free(&g);
}
static void unknown_page_root(void) {
    eg_graph g;
    ej_loaded a = loaded("A"), b = loaded("B");
    ej_source s[2] = {file(1, &a, EJ_READY), file(2, &b, EJ_READY)};
    char reason[] = "URL value cannot be bounded";
    char place[] = "loadURL(value)";
    setup(&g, s, 2, 1, EP_OK);
    cover(&g, 1, &a); cover(&g, 2, &b); eg_roots_qualified(&g);
    assert(eg_evaluate(&g) == EG_ACCEPT && !g.graph_incomplete);
    assert(!g.source[eg_find_member(&g, 2)].may_reach);
    assert(eg_add_unknown_root(&g, EG_ROOT_PAGE, ET_NONE, 0, 0,
                               reason, place) == EG_ACCEPT);
    reason[0] = '!'; place[0] = '!';
#ifdef EG_TEST_HOOK
    eg_eval_alloc = no_eval_memory;
    assert(eg_evaluate(&g) == EG_NOMEM && g.graph_incomplete && g.outside);
    assert(g.source[eg_find_member(&g, 2)].may_reach);
    eg_eval_alloc = malloc;
#endif
    assert(eg_evaluate(&g) == EG_ACCEPT && g.graph_incomplete && g.outside);
    assert(g.source[eg_find_member(&g, 2)].may_reach);
    assert(g.norigin == 1 && g.origin[0].kind == EG_ORIGIN_ROOT &&
           g.origin[0].root_kind == EG_ROOT_PAGE &&
           !strcmp(g.origin[0].reason, "URL value cannot be bounded") &&
           !strcmp(g.origin[0].place, "loadURL(value)"));
    eg_free(&g);

    setup(&g, s, 2, 1, EP_OK);
    cover(&g, 1, &a); cover(&g, 2, &b); eg_roots_qualified(&g);
    assert(eg_add_unknown_root(&g, EG_ROOT_PAGE, 99, 0, 1,
                               "invalid source", NULL) == EG_INVALID);
    assert(eg_evaluate(&g) == EG_ACCEPT && g.graph_incomplete && g.outside);
    assert(g.source[eg_find_member(&g, 2)].may_reach);
    eg_free(&g);
}
static void split(void) {
    eg_graph g;
    ej_loaded a = loaded("A"), b = loaded("B");
    ej_source s[2] = {file(1, &a, EJ_READY), file(2, &b, EJ_READY)};
    eg_candidate *c = calloc(4097, sizeof *c);
    char (*names)[24] = calloc(4097, sizeof *names);
    eg_fact f;
    assert(c && names);
    setup(&g, s, 2, 1, EP_OK);
    for (size_t i = 0; i < 4097; i++) {
        snprintf(names[i], sizeof names[i], "./candidate-%04lu", (unsigned long)i);
        c[i].specifier = names[i]; c[i].member = 2; c[i].binding = EG_BIND_MEMBER;
    }
    memset(&f, 0, sizeof f);
    f.start = 0; f.end = 1; f.call = EG_DYNAMIC_IMPORT;
    f.subtype = EG_SUB_DYNAMIC_IMPORT; f.candidate = c; f.n = 4097;
    assert(eg_add_fact(&g, eg_find_member(&g, 1), &a, &f, 1) == EG_ACCEPT);
    assert(g.nedge == 2 && g.ntarget == 4097);
    assert(g.edge[0].subtype == EG_SUB_DYNAMIC_IMPORT &&
           g.edge[1].subtype == EG_SUB_DYNAMIC_IMPORT);
    assert(eg_add_fact(&g, eg_find_member(&g, 1), &a, &f, 1) == EG_ACCEPT);
    assert(g.nedge == 2 && g.ntarget == 4097);
    assert(g.edge[0].n == 4096 && g.edge[1].n == 1);
    assert(!strcmp(g.target[0].specifier, "./candidate-0000"));
    assert(!strcmp(g.target[4096].specifier, "./candidate-4096"));
    cover(&g, 1, &a); cover(&g, 2, &b); eg_roots_qualified(&g);
    assert(eg_evaluate(&g) == EG_ACCEPT && !g.graph_incomplete);
    assert(g.source[eg_find_member(&g, 2)].may_reach);
    f.n = EG_MAX_CANDIDATES + 1;
    f.candidate = NULL;
    assert(eg_add_fact(&g, eg_find_member(&g, 1), &a, &f, 1) == EG_ACCEPT);
    assert(g.nedge == 3 && g.edge[2].unknown);
    cover(&g, 1, &a);
    assert(eg_evaluate(&g) == EG_ACCEPT && g.outside && g.graph_incomplete);
    assert(g.norigin == 1 && g.origin[0].kind == EG_ORIGIN_EDGE &&
           !strcmp(g.origin[0].reason, "Candidate enumeration exceeded the resource limit."));
    eg_free(&g);

    /* An earlier empty unresolved fact at the same span must not drop resource_limited. */
    setup(&g, s, 2, 1, EP_OK);
    f.start = 0; f.end = 1; f.call = EG_DYNAMIC_IMPORT; f.candidate = NULL; f.n = 0;
    assert(eg_add_fact(&g, eg_find_member(&g, 1), &a, &f, 1) == EG_ACCEPT);
    assert(g.nedge == 1 && !g.edge[0].resource_limited);
    f.n = EG_MAX_CANDIDATES + 1;
    assert(eg_add_fact(&g, eg_find_member(&g, 1), &a, &f, 1) == EG_ACCEPT);
    assert(g.nedge == 2 && g.edge[1].resource_limited);
    assert(eg_add_fact(&g, eg_find_member(&g, 1), &a, &f, 1) == EG_ACCEPT);
    assert(g.nedge == 2);
    cover(&g, 1, &a); cover(&g, 2, &b); eg_roots_qualified(&g);
    assert(eg_evaluate(&g) == EG_ACCEPT && g.outside && g.graph_incomplete);
    {
        int saw_resource = 0, saw_unresolved = 0;
        assert(g.norigin == 2);
        for (size_t i = 0; i < g.norigin; i++) {
            if (g.origin[i].kind == EG_ORIGIN_EDGE &&
                !strcmp(g.origin[i].reason, "Candidate enumeration exceeded the resource limit."))
                saw_resource = 1;
            if (g.origin[i].kind == EG_ORIGIN_EDGE &&
                !strcmp(g.origin[i].reason, "Loader target is unresolved."))
                saw_unresolved = 1;
        }
        assert(saw_resource && saw_unresolved);
    }
    eg_free(&g);

    /* Reverse order: resource_limited first, then empty unresolved at the same span. */
    setup(&g, s, 2, 1, EP_OK);
    f.start = 0; f.end = 1; f.call = EG_DYNAMIC_IMPORT; f.candidate = NULL;
    f.n = EG_MAX_CANDIDATES + 1;
    assert(eg_add_fact(&g, eg_find_member(&g, 1), &a, &f, 1) == EG_ACCEPT);
    assert(g.nedge == 1 && g.edge[0].resource_limited);
    f.n = 0;
    assert(eg_add_fact(&g, eg_find_member(&g, 1), &a, &f, 1) == EG_ACCEPT);
    assert(g.nedge == 2 && !g.edge[1].resource_limited);
    assert(eg_add_fact(&g, eg_find_member(&g, 1), &a, &f, 1) == EG_ACCEPT);
    assert(g.nedge == 2);
    cover(&g, 1, &a); cover(&g, 2, &b); eg_roots_qualified(&g);
    assert(eg_evaluate(&g) == EG_ACCEPT && g.outside && g.graph_incomplete);
    {
        int saw_resource = 0, saw_unresolved = 0;
        assert(g.norigin == 2);
        for (size_t i = 0; i < g.norigin; i++) {
            if (g.origin[i].kind == EG_ORIGIN_EDGE &&
                !strcmp(g.origin[i].reason, "Candidate enumeration exceeded the resource limit."))
                saw_resource = 1;
            if (g.origin[i].kind == EG_ORIGIN_EDGE &&
                !strcmp(g.origin[i].reason, "Loader target is unresolved."))
                saw_unresolved = 1;
        }
        assert(saw_resource && saw_unresolved);
    }
    eg_free(&g);
    free(c); free(names);
}
static void max_records_dedup(void) {
    eg_graph g;
    ej_loaded a = loaded("AB");
    ej_source s = file(1, &a, EJ_READY);
    eg_candidate same = {"./x", ET_NONE, EG_BIND_BUILTIN};
    eg_candidate other = {"./y", ET_NONE, EG_BIND_BUILTIN};
    eg_fact f = {0, 1, EG_REQUIRE, &same, 1, EG_SUB_NONE};
    size_t i0;
    setup(&g, &s, 1, 1, EP_OK);
    i0 = eg_find_member(&g, 1);
    assert(eg_add_fact(&g, i0, &a, &f, 1) == EG_ACCEPT);
    cover(&g, 1, &a);
    eg_roots_qualified(&g);
    /* Simulate a full edge table with one real edge on source 0. */
    g.nedge = EG_MAX_RECORDS;
    assert(eg_add_fact(&g, i0, &a, &f, 1) == EG_ACCEPT);
    assert(g.nedge == EG_MAX_RECORDS && g.source[i0].edges_complete);
    f.candidate = &other;
    assert(eg_add_fact(&g, i0, &a, &f, 1) == EG_INVALID);
    assert(g.nedge == EG_MAX_RECORDS && !g.source[i0].edges_complete &&
           g.graph_incomplete);
    g.nedge = 1;
    eg_free(&g);
}
static void multi_record_origin_dedup(void) {
    eg_graph g;
    ej_loaded a = loaded("A"), b = loaded("B");
    ej_source s[2] = {file(1, &a, EJ_READY), file(2, &b, EJ_READY)};
    eg_candidate *c = calloc(4097, sizeof *c);
    char (*names)[24] = calloc(4097, sizeof *names);
    eg_fact f;
    assert(c && names);
    setup(&g, s, 2, 1, EP_OK);
    snprintf(names[0], sizeof names[0], "./0000-ext");
    c[0].specifier = names[0]; c[0].member = ET_NONE;
    c[0].binding = EG_BIND_EXTERNAL_UNREAD;
    for (size_t i = 1; i < 4097; i++) {
        snprintf(names[i], sizeof names[i], "./candidate-%04lu", (unsigned long)i);
        c[i].specifier = names[i]; c[i].member = 2; c[i].binding = EG_BIND_MEMBER;
    }
    memset(&f, 0, sizeof f);
    f.start = 0; f.end = 1; f.call = EG_DYNAMIC_IMPORT; f.candidate = c; f.n = 4097;
    assert(eg_add_fact(&g, eg_find_member(&g, 1), &a, &f, 1) == EG_ACCEPT);
    assert(g.nedge == 2 && g.edge[0].unknown && g.edge[1].unknown);
    cover(&g, 1, &a); cover(&g, 2, &b); eg_roots_qualified(&g);
#ifdef EG_TEST_HOOK
    eg_origin_adds = 0;
#endif
    assert(eg_evaluate(&g) == EG_ACCEPT && g.outside && g.graph_incomplete);
    /* Single origin emitted across both records (member 2 is also reached via spread). */
    assert(g.norigin == 1 && g.origin[0].kind == EG_ORIGIN_EDGE &&
           !strcmp(g.origin[0].reason, "External JavaScript is unreadable."));
#ifdef EG_TEST_HOOK
    assert(eg_origin_adds == 1);
#endif
    eg_free(&g);
    free(c); free(names);
}
static void continuation_target_reachable(void) {
    eg_graph g;
    ej_loaded a = loaded("A"), b = loaded("B"), d = loaded("D");
    ej_source s[3] = {file(1, &a, EJ_READY), file(2, &b, EJ_READY),
                      file(3, &d, EJ_READY)};
    eg_candidate *c = calloc(4097, sizeof *c);
    char (*names)[24] = calloc(4097, sizeof *names);
    eg_fact f;
    size_t i3;
    assert(c && names);
    setup(&g, s, 3, 1, EP_OK);
    i3 = eg_find_member(&g, 3);
    for (size_t i = 0; i < 4096; i++) {
        snprintf(names[i], sizeof names[i], "./candidate-%04lu", (unsigned long)i);
        c[i].specifier = names[i]; c[i].member = 2; c[i].binding = EG_BIND_MEMBER;
    }
    snprintf(names[4096], sizeof names[4096], "./candidate-4096");
    c[4096].specifier = names[4096]; c[4096].member = 3;
    c[4096].binding = EG_BIND_MEMBER;
    memset(&f, 0, sizeof f);
    f.start = 0; f.end = 1; f.call = EG_DYNAMIC_IMPORT; f.candidate = c; f.n = 4097;
    assert(eg_add_fact(&g, eg_find_member(&g, 1), &a, &f, 1) == EG_ACCEPT);
    assert(g.nedge == 2 && g.edge[0].total == 4097 && g.edge[1].total == ET_NONE);
    assert(g.edge[1].n == 1 && g.target[g.edge[1].first_candidate].target == i3);
    cover(&g, 1, &a); cover(&g, 2, &b); cover(&g, 3, &d); eg_roots_qualified(&g);
    assert(eg_evaluate(&g) == EG_ACCEPT && !g.outside && !g.graph_incomplete);
    assert(g.source[eg_find_member(&g, 2)].may_reach);
    assert(g.source[i3].may_reach);
    eg_free(&g);
    free(c); free(names);
}
static void multi_context_member(void) {
    eg_graph g;
    ej_loaded a = loaded("main"), b = loaded("shared"), p = loaded("html");
    ej_source s[3];
    size_t i1, base2, cjs2, page2, other2, again, view;
    eg_candidate to_shared = {"./shared", 2, EG_BIND_MEMBER};
    eg_fact f = {0, 4, EG_REQUIRE, &to_shared, 1, EG_SUB_NONE};
    char long_key[4098];
    s[0] = file(1, &a, EJ_READY);
    s[1] = file(2, &b, EJ_READY);
    s[2] = file(3, &p, EJ_READY);
    s[2].mode = EJ_PAGE_BYTES;
    memset(long_key, 'k', 4097);
    long_key[4097] = 0;

    setup(&g, s, 3, 1, EP_OK);
    i1 = eg_find_member(&g, 1);
    base2 = eg_find_member(&g, 2);
    cover(&g, 1, &a);
    cover(&g, 2, &b);
    eg_roots_qualified(&g);

    /* Reject invalid context declarations. */
    assert(eg_add_context(&g, 2, EG_CTX_UNKNOWN, NULL, &view) == EG_INVALID);
    assert(eg_add_context(&g, 99, EG_CTX_COMMONJS, NULL, &view) == EG_INVALID);
    assert(eg_add_context(&g, 3, EG_CTX_COMMONJS, NULL, &view) == EG_INVALID);
    assert(eg_add_context(&g, 2, EG_CTX_PAGE_SCRIPT, long_key, &view) == EG_INVALID);
    assert(g.roots_complete);

    /* Separate views over member 2 share bytes but reopen root closure and base coverage. */
    assert(eg_add_context(&g, 2, EG_CTX_COMMONJS, NULL, &cjs2) == EG_ACCEPT);
    assert(!g.roots_complete && !g.source[base2].edges_complete);
    assert(eg_add_context(&g, 2, EG_CTX_COMMONJS, "", &again) == EG_ACCEPT && again == cjs2);
    assert(eg_add_context(&g, 2, EG_CTX_PAGE_SCRIPT, "file:///p.html", &page2) == EG_ACCEPT);
    assert(cjs2 != base2 && page2 != base2 && cjs2 != page2);
    assert(g.source[cjs2].member == 2 && g.source[page2].member == 2);
    assert(eg_find_context(&g, 2, EG_CTX_COMMONJS, NULL) == cjs2);
    assert(eg_find_context(&g, 2, EG_CTX_COMMONJS, "") == cjs2);
    assert(eg_find_context(&g, 2, EG_CTX_PAGE_SCRIPT, "file:///p.html") == page2);
    assert(eg_find_context(&g, 2, EG_CTX_PAGE_SCRIPT, "file:///missing.html") == ET_NONE);
    assert(eg_find_context(&g, 2, EG_CTX_PRELOAD, NULL) == ET_NONE);

    /* Ambiguous base view cannot be covered or rooted once context views exist. */
    assert(eg_cover_source(&g, base2, &b, 1) == EG_INVALID);
    assert(!g.source[base2].edges_complete);
    assert(eg_add_root(&g, base2, EG_ROOT_PAGE, 1) == EG_INVALID);

    /* Distinct context key gets a distinct view without disturbing earlier views. */
    assert(eg_cover_source(&g, cjs2, &b, 1) == EG_ACCEPT);
    assert(eg_cover_source(&g, page2, &b, 1) == EG_ACCEPT);
    eg_roots_qualified(&g);
    assert(eg_add_context(&g, 2, EG_CTX_PAGE_SCRIPT, "file:///other.html", &other2) == EG_ACCEPT);
    assert(other2 != page2 && !g.roots_complete);
    assert(g.source[page2].edges_complete && !g.source[other2].edges_complete);

    /* Only cjs2 reached (other2/page2 not roots): graph closes when cjs2 is covered. */
    assert(eg_add_context_fact(&g, i1, &a, &f, &cjs2, 1) == EG_ACCEPT);
    cover(&g, 1, &a);
    eg_roots_qualified(&g);
    assert(eg_evaluate(&g) == EG_ACCEPT && !g.outside && !g.graph_incomplete);
    assert(g.source[cjs2].may_reach && !g.source[page2].may_reach &&
           !g.source[other2].may_reach && !g.source[base2].may_reach);

    /* Adding other2 as a page root while uncovered opens coverage for other2 only. */
    assert(eg_add_root(&g, other2, EG_ROOT_PAGE, 1) == EG_ACCEPT);
    assert(eg_evaluate(&g) == EG_ACCEPT && g.outside && g.graph_incomplete);
    {
        int saw_other2 = 0, saw_cjs2 = 0, saw_page2 = 0;
        for (size_t i = 0; i < g.norigin; i++) {
            if (g.origin[i].kind != EG_ORIGIN_SOURCE) continue;
            if (g.origin[i].source == other2) saw_other2 = 1;
            if (g.origin[i].source == cjs2) saw_cjs2 = 1;
            if (g.origin[i].source == page2) saw_page2 = 1;
        }
        assert(saw_other2 && !saw_cjs2 && !saw_page2);
    }
    assert(eg_cover_source(&g, other2, &b, 1) == EG_ACCEPT);
    assert(eg_evaluate(&g) == EG_ACCEPT && !g.outside && !g.graph_incomplete);

    /* Wrong root realm on a covered context view refuses and reopens coverage. */
    assert(eg_add_root(&g, cjs2, EG_ROOT_PAGE, 1) == EG_INVALID);
    assert(!g.source[cjs2].edges_complete && g.graph_incomplete);
    assert(eg_evaluate(&g) == EG_ACCEPT && g.outside && g.graph_incomplete);
    assert(eg_cover_source(&g, cjs2, &b, 1) == EG_ACCEPT);
    assert(eg_evaluate(&g) == EG_ACCEPT && !g.outside && !g.graph_incomplete);

    /* Legacy unqualified EG_BIND_MEMBER hits the ambiguous base view -> incomplete. */
    {
        eg_fact legacy = {1, 4, EG_REQUIRE, &to_shared, 1, EG_SUB_NONE};
        assert(eg_add_fact(&g, i1, &a, &legacy, 1) == EG_ACCEPT);
        cover(&g, 1, &a);
        assert(eg_evaluate(&g) == EG_ACCEPT && g.outside && g.graph_incomplete);
        assert(g.source[base2].may_reach);
    }

    /* Mismatched target_sources becomes EG_BIND_UNKNOWN; NULL is rejected for non-empty fact. */
    {
        eg_fact bad = {2, 4, EG_REQUIRE, &to_shared, 1, EG_SUB_NONE};
        size_t oob = g.nsource, none = ET_NONE;
        assert(eg_add_context_fact(&g, i1, &a, &bad, NULL, 1) == EG_INVALID);
        assert(eg_add_context_fact(&g, i1, &a, &bad, &i1, 1) == EG_ACCEPT);
        assert(g.target[g.edge[g.nedge - 1].first_candidate].binding == EG_BIND_UNKNOWN);
        bad.start = 3; bad.end = 4;
        assert(eg_add_context_fact(&g, i1, &a, &bad, &oob, 1) == EG_ACCEPT);
        assert(g.target[g.edge[g.nedge - 1].first_candidate].binding == EG_BIND_UNKNOWN);
        bad.call = EG_STATIC_IMPORT;
        assert(eg_add_context_fact(&g, i1, &a, &bad, &none, 1) == EG_ACCEPT);
        assert(g.target[g.edge[g.nedge - 1].first_candidate].binding == EG_BIND_UNKNOWN);
    }

    /* Call/context mismatch downgrades to EG_BIND_UNKNOWN instead of silently closing. */
    {
        eg_fact wrong_call = {0, 2, EG_PAGE, &to_shared, 1, EG_SUB_NONE};
        assert(eg_add_context_fact(&g, i1, &a, &wrong_call, &cjs2, 1) == EG_ACCEPT);
        assert(g.target[g.edge[g.nedge - 1].first_candidate].binding == EG_BIND_UNKNOWN);
        wrong_call.call = EG_REQUIRE;
        assert(eg_add_context_fact(&g, i1, &a, &wrong_call, &page2, 1) == EG_ACCEPT);
        assert(g.target[g.edge[g.nedge - 1].first_candidate].binding == EG_BIND_UNKNOWN);
        /* Direct target_sources to ambiguous base2 stays incomplete (base2 cannot be covered). */
        wrong_call.start = 1; wrong_call.end = 3;
        assert(eg_add_context_fact(&g, i1, &a, &wrong_call, &base2, 1) == EG_ACCEPT);
        assert(g.target[g.edge[g.nedge - 1].first_candidate].binding == EG_BIND_MEMBER &&
               g.target[g.edge[g.nedge - 1].first_candidate].target == base2);
    }

    /* Same (source, start, end, call) targeting distinct context views does not dedup. */
    {
        size_t before = g.nedge;
        eg_fact same_span = {0, 1, EG_DYNAMIC_IMPORT, &to_shared, 1, EG_SUB_NONE};
        size_t mod2;
        assert(eg_add_context(&g, 2, EG_CTX_MODULE, NULL, &mod2) == EG_ACCEPT);
        assert(eg_add_context_fact(&g, i1, &a, &same_span, &cjs2, 1) == EG_ACCEPT);
        assert(eg_add_context_fact(&g, i1, &a, &same_span, &mod2, 1) == EG_ACCEPT);
        assert(g.nedge == before + 2);
        assert(eg_add_context_fact(&g, i1, &a, &same_span, &cjs2, 1) == EG_ACCEPT);
        assert(g.nedge == before + 2);
    }

    /* Inline script view index (member == ET_NONE) is rejected as EG_BIND_MEMBER. */
    {
        ej_loaded page_buf, inline_buf = loaded("hi");
        uint8_t raw[2] = {'h', 'i'};
        size_t inline_idx;
        eg_fact to_inline = {0, 1, EG_REQUIRE, &to_shared, 1, EG_SUB_NONE};
        memset(&page_buf, 0, sizeof page_buf);
        page_buf.bytes = raw; page_buf.n = 2; page_buf.mode = EJ_PAGE_BYTES;
        {
            ej_source p3 = file(3, &page_buf, EJ_READY);
            p3.mode = EJ_PAGE_BYTES;
            eg_graph g2;
            ej_source arr[3] = {s[0], s[1], p3};
            size_t m1;
            setup(&g2, arr, 3, 1, EP_OK);
            m1 = eg_find_member(&g2, 1);
            assert(eg_add_inline(&g2, 3, 0, 2, "file:///p.html",
                                 &page_buf, &inline_buf, &inline_idx) == EG_ACCEPT);
            assert(eg_add_context_fact(&g2, m1, &a, &to_inline, &inline_idx, 1) == EG_ACCEPT);
            assert(g2.target[g2.edge[g2.nedge - 1].first_candidate].binding == EG_BIND_UNKNOWN);
            eg_free(&g2);
        }
    }

    /* Changed member bytes poison base and every context view over that member. */
    {
        ej_source changed = s[1];
        changed.sha256[0] ^= 1;
        assert(eg_add_file(&g, &changed, NULL) == EG_INVALID);
        assert(g.source[base2].state == EJ_UNREADABLE && !g.source[base2].edges_complete);
        assert(g.source[cjs2].state == EJ_UNREADABLE && !g.source[cjs2].edges_complete);
        assert(g.source[page2].state == EJ_UNREADABLE && !g.source[page2].edges_complete);
        assert(g.source[other2].state == EJ_UNREADABLE && !g.source[other2].edges_complete);
        assert(!g.roots_complete && g.graph_incomplete);
    }
    eg_free(&g);

    /* State-only change propagates independent owned `why` strings to all views. */
    setup(&g, s, 2, 1, EP_OK);
    base2 = eg_find_member(&g, 2);
    assert(eg_add_context(&g, 2, EG_CTX_COMMONJS, NULL, &cjs2) == EG_ACCEPT);
    assert(eg_cover_source(&g, cjs2, &b, 1) == EG_ACCEPT);
    {
        ej_source unread = s[1];
        unread.state = EJ_UNREADABLE;
        unread.why = "Source vanished";
        assert(eg_add_file(&g, &unread, NULL) == EG_ACCEPT);
        assert(g.source[base2].state == EJ_UNREADABLE && !g.source[base2].edges_complete);
        assert(g.source[cjs2].state == EJ_UNREADABLE && !g.source[cjs2].edges_complete);
        assert(g.source[base2].why != g.source[cjs2].why);
        assert(!strcmp(g.source[base2].why, "Source vanished") &&
               !strcmp(g.source[cjs2].why, "Source vanished"));
    }
    /* Adding a context view on an already-unreadable member clones base.why cleanly. */
    {
        size_t page_unread;
        assert(eg_add_context(&g, 2, EG_CTX_PAGE_SCRIPT, "file:///p.html", &page_unread) == EG_ACCEPT);
        assert(g.source[page_unread].state == EJ_UNREADABLE);
        assert(g.source[page_unread].why != g.source[base2].why);
        assert(!strcmp(g.source[page_unread].why, "Source vanished"));
    }
    eg_free(&g);

    /* Dual-use main: fails closed until main's root is explicitly transferred. */
    {
        size_t main_base, main_cjs, main_page, other_cjs;
        setup(&g, s, 2, 1, EP_OK);
        main_base = eg_find_member(&g, 1);
        assert(eg_add_context(&g, 1, EG_CTX_COMMONJS, NULL, &main_cjs) == EG_ACCEPT);
        assert(eg_add_context(&g, 1, EG_CTX_PAGE_SCRIPT, "file:///m.html", &main_page) == EG_ACCEPT);
        assert(eg_add_context(&g, 2, EG_CTX_COMMONJS, NULL, &other_cjs) == EG_ACCEPT);
        assert(eg_add_root(&g, main_page, EG_ROOT_PAGE, 1) == EG_ACCEPT);
        assert(eg_cover_source(&g, main_cjs, &a, 1) == EG_ACCEPT);
        assert(eg_cover_source(&g, main_page, &a, 1) == EG_ACCEPT);
        eg_roots_qualified(&g);
        assert(eg_evaluate(&g) == EG_ACCEPT && g.outside && g.graph_incomplete);
        /* Wrong context kind or wrong member refused. */
        assert(eg_qualify_main(&g, main_page, 1) == EG_INVALID);
        assert(eg_qualify_main(&g, other_cjs, 1) == EG_INVALID);
        assert(eg_qualify_main(&g, main_cjs, 0) == EG_INVALID);
        /* Transfer succeeds once; base loses main's root, second transfer refused. */
        assert(eg_qualify_main(&g, main_cjs, 1) == EG_ACCEPT);
        assert(!g.source[main_base].root && g.source[main_cjs].root && !g.roots_complete);
        assert(eg_qualify_main(&g, main_cjs, 1) == EG_INVALID);
        eg_roots_qualified(&g);
        assert(eg_evaluate(&g) == EG_ACCEPT && !g.outside && !g.graph_incomplete);
        assert(g.source[main_cjs].may_reach && g.source[main_page].may_reach &&
               !g.source[main_base].may_reach);
        eg_free(&g);
    }
}
static void edge_subtype_dedup(void) {
    ej_loaded a = loaded("require('x');");
    ej_source s[1];
    eg_graph g;
    eg_candidate c;
    eg_fact f;

    s[0] = file(1, &a, EJ_READY);
    setup(&g, s, 1, 1, EP_OK);
    memset(&c, 0, sizeof c);
    c.specifier = "'x'";
    c.binding = EG_BIND_UNKNOWN;
    memset(&f, 0, sizeof f);
    f.start = 0; f.end = 12; f.call = EG_REQUIRE; f.candidate = &c; f.n = 1;

    f.subtype = EG_SUB_REQUIRE;
    assert(eg_add_fact(&g, 0, &a, &f, 1) == EG_ACCEPT);
    assert(g.nedge == 1 && g.edge[0].subtype == EG_SUB_REQUIRE);

    /* Identical subtype at same span deduplicates. */
    assert(eg_add_fact(&g, 0, &a, &f, 1) == EG_ACCEPT);
    assert(g.nedge == 1);

    /* Distinct subtypes at the exact same span must never silently collapse. */
    f.subtype = EG_SUB_REQUIRE_RESOLVE;
    assert(eg_add_fact(&g, 0, &a, &f, 1) == EG_ACCEPT);
    assert(g.nedge == 2 && g.edge[1].subtype == EG_SUB_REQUIRE_RESOLVE);

    f.subtype = EG_SUB_REQUIRE_RESOLVE_OPTS;
    assert(eg_add_fact(&g, 0, &a, &f, 1) == EG_ACCEPT);
    assert(g.nedge == 3 && g.edge[2].subtype == EG_SUB_REQUIRE_RESOLVE_OPTS);

    f.subtype = EG_SUB_EVAL;
    assert(eg_add_fact(&g, 0, &a, &f, 1) == EG_ACCEPT);
    assert(g.nedge == 4 && g.edge[3].subtype == EG_SUB_EVAL);

    f.subtype = EG_SUB_FUNCTION_CTOR;
    assert(eg_add_fact(&g, 0, &a, &f, 1) == EG_ACCEPT);
    assert(g.nedge == 5 && g.edge[4].subtype == EG_SUB_FUNCTION_CTOR);

    f.subtype = EG_SUB_WITH_STMT;
    assert(eg_add_fact(&g, 0, &a, &f, 1) == EG_ACCEPT);
    assert(g.nedge == 6 && g.edge[5].subtype == EG_SUB_WITH_STMT);

    f.subtype = EG_SUB_COMPUTED_REQUIRE;
    assert(eg_add_fact(&g, 0, &a, &f, 1) == EG_ACCEPT);
    assert(g.nedge == 7 && g.edge[6].subtype == EG_SUB_COMPUTED_REQUIRE);

    /* Out-of-range and negative subtypes rejected cleanly. */
    f.subtype = (eg_loader_subtype)(EG_SUB_COMPUTED_REQUIRE + 1);
    assert(eg_add_fact(&g, 0, &a, &f, 1) == EG_INVALID);
    f.subtype = (eg_loader_subtype)-1;
    assert(eg_add_fact(&g, 0, &a, &f, 1) == EG_INVALID);
    assert(!g.source[0].edges_complete && g.graph_incomplete);
    eg_free(&g);
}
static void checked_loader_batch(void) {
    eg_graph g;
    char text[] = "abc";
    ej_loaded x = loaded(text);
    ej_source s = file(1, &x, EJ_READY);
    size_t view, accepted;
    eg_loader_site sites[] = {
        {1, 2, EG_REQUIRE, EG_SUB_REQUIRE},
        {0, 1, EG_REQUIRE, EG_SUB_REQUIRE},
        {1, 2, EG_REQUIRE, EG_SUB_REQUIRE},
        {1, 2, EG_REQUIRE, EG_SUB_REQUIRE_RESOLVE},
    };
    setup(&g, &s, 1, 1, EP_OK);
    assert(eg_add_context(&g, 1, EG_CTX_COMMONJS, NULL, &view) == EG_ACCEPT);
    assert(eg_add_loader_sites(&g, 0, &x, sites, 4, &accepted) == EG_INVALID);
    assert(eg_add_loader_sites(&g, view, &x, sites, EG_MAX_LOADER_SITES + 1, &accepted) == EG_INVALID);
    assert(eg_add_loader_sites(&g, view, &x, NULL, 1, &accepted) == EG_INVALID);
    assert(eg_add_loader_sites(&g, view, &x, sites, 4, NULL) == EG_INVALID);
    x.mode = EJ_MODULE;
    assert(eg_add_loader_sites(&g, view, &x, sites, 4, &accepted) == EG_INVALID);
    x.mode = EJ_SCRIPT;
    sites[3].end = 4;
    assert(eg_add_loader_sites(&g, view, &x, sites, 4, &accepted) == EG_INVALID);
    sites[3].end = 2;
    sites[3].subtype = (eg_loader_subtype)-1;
    assert(eg_add_loader_sites(&g, view, &x, sites, 4, &accepted) == EG_INVALID);
    assert(!accepted && !g.nedge && !g.ntarget);
    sites[3].subtype = EG_SUB_REQUIRE_RESOLVE;
#ifdef EG_TEST_HOOK
    eg_loaded_hashes = eg_dedup_checks = 0;
#endif
    assert(eg_add_loader_sites(&g, view, &x, sites, 4, &accepted) == EG_ACCEPT);
    assert(accepted == 4 && g.nedge == 3 && g.ntarget == 3);
    assert(g.edge[0].start == 1 && g.edge[1].start == 0 &&
           g.edge[2].subtype == EG_SUB_REQUIRE_RESOLVE && !strcmp(g.target[2].specifier, "b"));
#ifdef EG_TEST_HOOK
    assert(eg_loaded_hashes == 1 && eg_dedup_checks > 0);
#endif
    /* Individual calls must verify each time and find the same facts. */
    for (size_t i = 0; i < 4; i++) {
        const eg_loader_site *site = &sites[i];
        eg_candidate c = {site->start ? "b" : "a", ET_NONE, EG_BIND_UNKNOWN};
        eg_fact fact = {site->start, site->end, site->call, &c, 1, site->subtype};
        size_t target = ET_NONE;
        assert(eg_add_context_fact(&g, view, &x, &fact, &target, 1) == EG_ACCEPT);
    }
    assert(g.nedge == 3 && g.ntarget == 3);
#ifdef EG_TEST_HOOK
    assert(eg_loaded_hashes == 5);
#endif
    assert(eg_cover_source(&g, view, &x, 1) == EG_ACCEPT);
    assert(eg_add_loader_sites(&g, view, &x, sites, 1, &accepted) == EG_ACCEPT);
    assert(accepted == 1 && g.nedge == 3 && !g.source[view].edges_complete);
    /* Same pointer and length, changed contents: no reusable verification. */
    text[2] = 'd';
    assert(eg_add_loader_sites(&g, view, &x, sites, 1, &accepted) == EG_INVALID);
    assert(!accepted && g.nedge == 3 && g.graph_incomplete);
    eg_free(&g);
}

static void sorted_loader_batch(void) {
    size_t n = EG_MAX_LOADER_SITES, view, accepted;
    eg_loader_site *sites = calloc(n, sizeof *sites);
    char *text = malloc(n + 1);
    assert(sites && text);
    memset(text, 'x', n);
    text[n] = 0;
    ej_loaded x = loaded(text);
    ej_source s = file(1, &x, EJ_READY);
    eg_graph g;
    setup(&g, &s, 1, 1, EP_OK);
    assert(eg_add_context(&g, 1, EG_CTX_COMMONJS, NULL, &view) == EG_ACCEPT);
    for (size_t i = 0; i < n; i++)
        sites[i] = (eg_loader_site){i, i + 1, EG_REQUIRE, EG_SUB_REQUIRE};
#ifdef EG_TEST_HOOK
    eg_loaded_hashes = eg_dedup_checks = 0;
#endif
    assert(eg_add_loader_sites(&g, view, &x, sites, n, &accepted) == EG_ACCEPT);
    assert(accepted == n && g.nedge == n && g.ntarget == n && g.graph_incomplete);
#ifdef EG_TEST_HOOK
    assert(eg_loaded_hashes == 1 && !eg_dedup_checks);
#endif
    for (size_t i = 0; i < n; i++) {
        assert(g.edge[i].source == view && g.edge[i].start == i && g.edge[i].end == i + 1);
        assert(g.edge[i].unknown && g.edge[i].first_candidate == i &&
               g.target[i].binding == EG_BIND_UNKNOWN && g.target[i].target == ET_NONE);
        assert(g.edge[i].next == (i ? i - 1 : ET_NONE));
    }
    /* A populated view must still compare even a sorted batch. */
    assert(eg_add_loader_sites(&g, view, &x, sites + n - 2, 2, &accepted) == EG_ACCEPT);
    assert(accepted == 2 && g.nedge == n);
#ifdef EG_TEST_HOOK
    assert(eg_loaded_hashes == 2 && eg_dedup_checks > 0);
#endif
    eg_free(&g);
    setup(&g, &s, 1, 1, EP_OK);
    assert(eg_add_context(&g, 1, EG_CTX_COMMONJS, NULL, &view) == EG_ACCEPT);
    for (size_t i = 0; i < n; i++) {
        sites[i].start = i / 4;
        sites[i].end = i / 4 + 1;
        sites[i].subtype = i % 2 ? EG_SUB_REQUIRE : EG_SUB_REQUIRE_RESOLVE;
    }
#ifdef EG_TEST_HOOK
    eg_loaded_hashes = eg_dedup_checks = 0;
#endif
    assert(eg_add_loader_sites(&g, view, &x, sites, n, &accepted) == EG_ACCEPT);
    assert(accepted == n && g.nedge == n / 2 && g.ntarget == n / 2);
#ifdef EG_TEST_HOOK
    assert(eg_loaded_hashes == 1 && !eg_dedup_checks);
#endif
    eg_free(&g);
    free(text);
    free(sites);
}

static void equal_span_batch(void) {
    ej_loaded x = loaded("abc");
    ej_source s = file(1, &x, EJ_READY);
    size_t view, accepted;
    eg_graph g;
    eg_loader_site sites[] = {
        {0, 1, EG_REQUIRE, EG_SUB_REQUIRE},
        {0, 1, EG_DYNAMIC_IMPORT, EG_SUB_REQUIRE},
        {0, 1, EG_REQUIRE, EG_SUB_REQUIRE_RESOLVE},
        {0, 1, EG_REQUIRE, EG_SUB_REQUIRE},
        {0, 2, EG_REQUIRE, EG_SUB_REQUIRE},
        {1, 2, EG_REQUIRE, EG_SUB_REQUIRE},
    };
    setup(&g, &s, 1, 1, EP_OK);
    assert(eg_add_context(&g, 1, EG_CTX_COMMONJS, NULL, &view) == EG_ACCEPT);
#ifdef EG_TEST_HOOK
    eg_dedup_checks = 0;
#endif
    assert(eg_add_loader_sites(&g, view, &x, sites, 6, &accepted) == EG_ACCEPT);
    assert(accepted == 6 && g.nedge == 5 && g.ntarget == 5);
    assert(g.edge[1].call == EG_DYNAMIC_IMPORT && g.edge[2].subtype == EG_SUB_REQUIRE_RESOLVE);
    assert(!strcmp(g.target[3].specifier, "ab") && !strcmp(g.target[4].specifier, "b"));
#ifdef EG_TEST_HOOK
    assert(!eg_dedup_checks);
#endif
    eg_free(&g);

    /* Equal starts do not make decreasing end offsets ordered. */
    setup(&g, &s, 1, 1, EP_OK);
    assert(eg_add_context(&g, 1, EG_CTX_COMMONJS, NULL, &view) == EG_ACCEPT);
    eg_loader_site reversed[] = {sites[4], sites[0], sites[4]};
    assert(eg_add_loader_sites(&g, view, &x, reversed, 3, &accepted) == EG_ACCEPT);
    assert(accepted == 3 && g.nedge == 2 && g.ntarget == 2);
#ifdef EG_TEST_HOOK
    assert(eg_dedup_checks > 0);
#endif
    eg_free(&g);

    /* The first site consumes the last target. The next site must record
     * exhaustion even at the same span. Only the third is a duplicate. */
    setup(&g, &s, 1, 1, EP_OK);
    assert(eg_add_context(&g, 1, EG_CTX_COMMONJS, NULL, &view) == EG_ACCEPT);
    g.target = calloc(EG_MAX_TARGETS, sizeof *g.target);
    assert(g.target);
    g.ctarget = EG_MAX_TARGETS;
    g.ntarget = EG_MAX_TARGETS - 1;
    sites[1] = sites[2] = sites[0];
    assert(eg_add_loader_sites(&g, view, &x, sites, 3, &accepted) == EG_ACCEPT);
    assert(accepted == 3 && g.nedge == 2 && g.ntarget == EG_MAX_TARGETS);
    assert(g.edge[0].n == 1 && !g.edge[0].resource_limited);
    assert(g.edge[1].n == 0 && g.edge[1].resource_limited && g.edge[1].unknown);
    eg_free(&g);
}

int main(void) {
    equal_span_batch();
    checked_loader_batch();
    sorted_loader_batch();
    empty_and_roots();
    identities_and_evidence();
    closure_and_unknown();
    spread_once_per_evaluation();
    missing_bound_target();
    external_binding();
    unknown_page_root();
    split();
    max_records_dedup();
    multi_record_origin_dedup();
    continuation_target_reachable();
    multi_context_member();
    edge_subtype_dedup();
    return 0;
}
