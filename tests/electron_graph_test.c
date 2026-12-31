#include "electron/graph.h"
#include <CommonCrypto/CommonDigest.h>
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef EG_TEST_HOOK
extern void *(*eg_eval_alloc)(size_t);
extern size_t eg_origin_adds;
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
    eg_fact fact = {0, 12, EG_REQUIRE, &candidate, 1};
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
    eg_fact f = {0, 1, EG_REQUIRE, &ab, 1};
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
static void missing_bound_target(void) {
    eg_graph g;
    ej_loaded a = loaded("A"), b = loaded("B");
    ej_source s[2] = {file(1, &a, EJ_READY), file(2, &b, EJ_READY)};
    eg_candidate missing = {"./missing", 999, EG_BIND_MEMBER};
    eg_fact f = {0, 1, EG_REQUIRE, &missing, 1};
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
    eg_fact f = {0, 1, EG_REQUIRE, &builtin, 1};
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
    f.start = 0; f.end = 1; f.call = EG_DYNAMIC_IMPORT; f.candidate = c; f.n = 4097;
    assert(eg_add_fact(&g, eg_find_member(&g, 1), &a, &f, 1) == EG_ACCEPT);
    assert(g.nedge == 2 && g.ntarget == 4097);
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
    eg_fact f = {0, 1, EG_REQUIRE, &same, 1};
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
int main(void) {
    empty_and_roots();
    identities_and_evidence();
    closure_and_unknown();
    missing_bound_target();
    external_binding();
    unknown_page_root();
    split();
    max_records_dedup();
    multi_record_origin_dedup();
    continuation_target_reachable();
    return 0;
}
