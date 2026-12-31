#include "electron/page.h"
#include <CommonCrypto/CommonDigest.h>
#include <assert.h>
#include <stdio.h>
#include <string.h>

static ej_loaded page_loaded(const char *s) {
    ej_loaded x;
    memset(&x, 0, sizeof x);
    x.bytes = (uint8_t *)s;
    x.n = strlen(s);
    x.mode = EJ_PAGE_BYTES;
    return x;
}
static ej_source page_src(size_t member, const ej_loaded *x) {
    ej_source s;
    memset(&s, 0, sizeof s);
    s.member = member;
    s.size = x->n;
    s.mode = x->mode;
    s.state = EJ_READY;
    CC_SHA256(x->bytes, (CC_LONG)x->n, s.sha256);
    return s;
}
static void setup_page(eg_graph *g, const ej_loaded *p) {
    ej_source s = page_src(10, p);
    ej_inventory v;
    ep_payload pl;
    memset(&v, 0, sizeof v);
    memset(&pl, 0, sizeof pl);
    v.source = &s; v.n = 1;
    pl.main = ET_NONE; pl.main_state = EP_MISSING;
    assert(eg_init(g, &v, &pl) == EG_ACCEPT);
}
static void test_inline_and_external(void) {
    const char *html = "<!-- \xc3\xa9 --><script src=\"page.js\"></script><script>x();</script>";
    ej_loaded p = page_loaded(html);
    eg_graph g;
    epg_candidate c[2];
    epg_extraction ex;
    epg_result res;
    size_t p_idx;
    memset(c, 0, sizeof c);
    memset(&ex, 0, sizeof ex);
    c[0].kind = EPG_CAND_EXTERNAL;
    c[0].script_type = EPG_SCRIPT_CLASSIC;
    c[0].tag_start = (size_t)(strstr(html, "<script src") - html);
    c[0].tag_end = c[0].tag_start + 7;
    c[0].name_start = (size_t)(strstr(html, "src=") - html);
    c[0].name_end = c[0].name_start + 3;
    c[0].value_start = (size_t)(strstr(html, "page.js") - html);
    c[0].value_end = c[0].value_start + 7;
    c[1].kind = EPG_CAND_INLINE;
    c[1].script_type = EPG_SCRIPT_CLASSIC;
    c[1].tag_start = (size_t)(strstr(html, "<script>x") - html);
    c[1].body_start = (size_t)(strstr(html, "x();") - html);
    c[1].body_end = c[1].body_start + 4;
    ex.bom = EPG_BOM_NONE; ex.charset_safe = 1; ex.ok = 1;
    ex.candidates = c; ex.n = 2;

    setup_page(&g, &p);
    p_idx = eg_find_member(&g, 10);
    assert(epg_ingest(&g, 10, "file:///here.html", &p, &ex, 1, &res) == EG_ACCEPT);
    assert(res.external_added == 1 && res.inline_added == 1 && res.fail_closed);
    assert(!g.source[p_idx].edges_complete && g.graph_incomplete);
    assert(g.nedge == 1 && g.target[0].binding == EG_BIND_UNKNOWN &&
           !strcmp(g.target[0].specifier, "page.js"));
    assert(g.nsource == 2 && g.source[1].member == ET_NONE &&
           g.source[1].page_start == c[1].body_start &&
           g.source[1].page_end == c[1].body_end &&
           !g.source[1].edges_complete);
    assert(eg_evaluate(&g) == EG_ACCEPT && g.outside && g.graph_incomplete);
    eg_free(&g);
}
static void test_stale_bytes_and_encoding(void) {
    ej_loaded p = page_loaded("<meta charset=\"utf-8\">");
    ej_loaded stale = page_loaded("<meta charset=\"utf-7\">");
    eg_graph g;
    epg_extraction ex;
    epg_result res;
    memset(&ex, 0, sizeof ex);
    ex.ok = 1; ex.charset_safe = 1;

    setup_page(&g, &p);
    assert(epg_ingest(&g, 10, "file:///p.html", &stale, &ex, 1, &res) == EG_INVALID);
    ex.bom = EPG_BOM_UTF16;
    assert(epg_ingest(&g, 10, "file:///p.html", &p, &ex, 1, &res) == EG_ACCEPT);
    assert(res.fail_closed && g.graph_incomplete && g.nunknown_root == 1);
    ex.bom = EPG_BOM_NONE; ex.charset_safe = 0;
    assert(epg_ingest(&g, 10, "file:///p.html", &p, &ex, 1, &res) == EG_ACCEPT);
    assert(res.fail_closed && g.nunknown_root == 2);
    eg_free(&g);

    /* Invalid UTF-8 bytes fail closed even if caller asserts charset_safe = 1. */
    {
        unsigned char raw[2] = {0xff, 0xfe};
        ej_loaded bad;
        memset(&bad, 0, sizeof bad);
        bad.bytes = raw; bad.n = 2; bad.mode = EJ_PAGE_BYTES;
        setup_page(&g, &bad);
        ex.bom = EPG_BOM_NONE; ex.charset_safe = 1; ex.ok = 1;
        assert(epg_ingest(&g, 10, "file:///bad.html", &bad, &ex, 1, &res) == EG_ACCEPT);
        assert(res.fail_closed && g.nunknown_root == 1);
        eg_free(&g);
    }
}
static void test_all_risk_flags_fail_closed(void) {
    ej_loaded p = page_loaded("<p>hi</p>");
    for (unsigned bit = 0; bit < 14; bit++) {
        eg_graph g;
        epg_extraction ex;
        epg_result res;
        size_t p_idx;
        memset(&ex, 0, sizeof ex);
        ex.ok = 1; ex.charset_safe = 1;
        ex.flags = 1u << bit;
        setup_page(&g, &p);
        p_idx = eg_find_member(&g, 10);
        assert(epg_ingest(&g, 10, "file:///r.html", &p, &ex, 1, &res) == EG_ACCEPT);
        assert(res.fail_closed && !g.source[p_idx].edges_complete &&
               g.graph_incomplete && g.nunknown_root == 1);
        eg_free(&g);
    }
}
static void test_clean_unqualified_vs_qualified(void) {
    ej_loaded p = page_loaded("<p>plain</p>");
    eg_graph g;
    epg_extraction ex;
    epg_result res;
    size_t p_idx;
    memset(&ex, 0, sizeof ex);
    ex.ok = 1; ex.charset_safe = 1;
    setup_page(&g, &p);
    p_idx = eg_find_member(&g, 10);
    assert(epg_ingest(&g, 10, "file:///ok.html", &p, &ex, 0, &res) == EG_ACCEPT);
    assert(!res.fail_closed && !g.source[p_idx].edges_complete && g.graph_incomplete);
    assert(epg_ingest(&g, 10, "file:///ok.html", &p, &ex, 1, &res) == EG_ACCEPT);
    assert(!res.fail_closed && g.source[p_idx].edges_complete);
    eg_free(&g);
}
static void test_bad_attr_and_unknown_type(void) {
    const char *html = "<script foo=\"a.js\"></script><script type=\"x\">y();</script>";
    ej_loaded p = page_loaded(html);
    eg_graph g;
    epg_candidate c;
    epg_extraction ex;
    epg_result res;
    memset(&c, 0, sizeof c);
    memset(&ex, 0, sizeof ex);
    c.kind = EPG_CAND_EXTERNAL;
    c.tag_start = 0; c.tag_end = 7;
    c.name_start = 8; c.name_end = 11; /* "foo", not "src" */
    c.value_start = 13; c.value_end = 17;
    ex.ok = 1; ex.charset_safe = 1; ex.candidates = &c; ex.n = 1;
    setup_page(&g, &p);
    assert(epg_ingest(&g, 10, "file:///b.html", &p, &ex, 1, &res) == EG_ACCEPT);
    assert(res.fail_closed && res.external_added == 0 && g.nunknown_root == 1);
    eg_free(&g);

    memset(&c, 0, sizeof c);
    c.kind = EPG_CAND_INLINE;
    c.script_type = EPG_SCRIPT_UNKNOWN;
    c.tag_start = (size_t)(strstr(html, "<script type") - html);
    c.body_start = (size_t)(strstr(html, "y();") - html);
    c.body_end = c.body_start + 4;
    setup_page(&g, &p);
    assert(epg_ingest(&g, 10, "file:///b.html", &p, &ex, 1, &res) == EG_ACCEPT);
    assert(res.fail_closed && res.inline_added == 0 && g.nunknown_root == 1);
    eg_free(&g);
}
static void test_review_regressions(void) {
    /* 1. Inline-only page with qualified=1 MUST stay fail-closed and incomplete. */
    {
        const char *html = "<script>x();</script>";
        ej_loaded p = page_loaded(html);
        eg_graph g;
        epg_candidate c;
        epg_extraction ex;
        epg_result res;
        size_t p_idx;
        memset(&c, 0, sizeof c);
        memset(&ex, 0, sizeof ex);
        c.kind = EPG_CAND_INLINE;
        c.script_type = EPG_SCRIPT_CLASSIC;
        c.tag_start = 0; c.body_start = 8; c.body_end = 12;
        ex.ok = 1; ex.charset_safe = 1; ex.candidates = &c; ex.n = 1;
        setup_page(&g, &p);
        p_idx = eg_find_member(&g, 10);
        assert(epg_ingest(&g, 10, "file:///inl.html", &p, &ex, 1, &res) == EG_ACCEPT);
        assert(res.fail_closed && res.inline_added == 1 && !g.source[p_idx].edges_complete);
        assert(eg_evaluate(&g) == EG_ACCEPT && g.outside && g.graph_incomplete);
        eg_free(&g);
    }
    /* 2. Empty inline script with unknown/invalid script_type must fail closed. */
    {
        const char *html = "<script type=\"bogus\"></script>";
        ej_loaded p = page_loaded(html);
        eg_graph g;
        epg_candidate c;
        epg_extraction ex;
        epg_result res;
        memset(&c, 0, sizeof c);
        memset(&ex, 0, sizeof ex);
        c.kind = EPG_CAND_INLINE;
        c.script_type = EPG_SCRIPT_UNKNOWN;
        c.tag_start = 0; c.body_start = 21; c.body_end = 21;
        ex.ok = 1; ex.charset_safe = 1; ex.candidates = &c; ex.n = 1;
        setup_page(&g, &p);
        assert(epg_ingest(&g, 10, "file:///empty.html", &p, &ex, 1, &res) == EG_ACCEPT);
        assert(res.fail_closed && g.nunknown_root == 1);
        eg_free(&g);
    }
    /* 3. Unknown flag bit >= 14, !ok, truncated, and embedded NUL fail closed. */
    {
        ej_loaded p = page_loaded("<p>hi</p>");
        eg_graph g;
        epg_extraction ex;
        epg_result res;
        memset(&ex, 0, sizeof ex);
        ex.ok = 1; ex.charset_safe = 1; ex.flags = 1u << 14;
        setup_page(&g, &p);
        assert(epg_ingest(&g, 10, "file:///f.html", &p, &ex, 1, &res) == EG_ACCEPT);
        assert(res.fail_closed && g.nunknown_root == 1);
        ex.flags = EPG_FLAG_FOREIGN_CONTENT;
        assert(epg_ingest(&g, 10, "file:///f.html", &p, &ex, 1, &res) == EG_ACCEPT);
        assert(res.fail_closed && g.nunknown_root == 2);
        ex.flags = EPG_FLAG_META_CONTENT_TYPE;
        assert(epg_ingest(&g, 10, "file:///f.html", &p, &ex, 1, &res) == EG_ACCEPT);
        assert(res.fail_closed && g.nunknown_root == 3);
        ex.flags = EPG_FLAG_DUPLICATE_SRC;
        assert(epg_ingest(&g, 10, "file:///f.html", &p, &ex, 1, &res) == EG_ACCEPT);
        assert(res.fail_closed && g.nunknown_root == 4);
        ex.flags = 0; ex.ok = 0;
        assert(epg_ingest(&g, 10, "file:///f.html", &p, &ex, 1, &res) == EG_ACCEPT);
        assert(res.fail_closed && g.nunknown_root == 5);
        ex.ok = 1; ex.truncated = 1;
        assert(epg_ingest(&g, 10, "file:///f.html", &p, &ex, 1, &res) == EG_ACCEPT);
        assert(res.fail_closed && g.nunknown_root == 6);
        eg_free(&g);

        unsigned char nul_html[4] = {'<', '\0', 'p', '>'};
        ej_loaded nul_p;
        memset(&nul_p, 0, sizeof nul_p);
        nul_p.bytes = nul_html; nul_p.n = 4; nul_p.mode = EJ_PAGE_BYTES;
        setup_page(&g, &nul_p);
        ex.ok = 1; ex.truncated = 0; ex.charset_safe = 1;
        assert(epg_ingest(&g, 10, "file:///nul.html", &nul_p, &ex, 1, &res) == EG_ACCEPT);
        assert(res.fail_closed && g.nunknown_root == 1);
        eg_free(&g);
    }
    /* 4. Out-of-order external candidate spans fail closed. */
    {
        const char *html = "src=\"x\"<script src=\"a.js\"></script>";
        ej_loaded p = page_loaded(html);
        eg_graph g;
        epg_candidate c;
        epg_extraction ex;
        epg_result res;
        memset(&c, 0, sizeof c);
        memset(&ex, 0, sizeof ex);
        c.kind = EPG_CAND_EXTERNAL;
        c.tag_start = 7; c.tag_end = 14;
        c.name_start = 0; c.name_end = 3; /* before tag_start! */
        c.value_start = 5; c.value_end = 6;
        ex.ok = 1; ex.charset_safe = 1; ex.candidates = &c; ex.n = 1;
        setup_page(&g, &p);
        assert(epg_ingest(&g, 10, "file:///o.html", &p, &ex, 1, &res) == EG_ACCEPT);
        assert(res.fail_closed && res.external_added == 0 && g.nunknown_root == 1);
        eg_free(&g);
    }
    /* 5. Entity-encoded external src triggers explicit character-reference refusal. */
    {
        const char *html = "<script src=\"a&#46;js\"></script>";
        ej_loaded p = page_loaded(html);
        eg_graph g;
        epg_candidate c;
        epg_extraction ex;
        epg_result res;
        memset(&c, 0, sizeof c);
        memset(&ex, 0, sizeof ex);
        c.kind = EPG_CAND_EXTERNAL;
        c.script_type = EPG_SCRIPT_CLASSIC;
        c.tag_start = 0; c.tag_end = 7;
        c.name_start = 8; c.name_end = 11;
        c.value_start = 13; c.value_end = 21;
        ex.ok = 1; ex.charset_safe = 1; ex.candidates = &c; ex.n = 1;
        setup_page(&g, &p);
        assert(epg_ingest(&g, 10, "file:///ent.html", &p, &ex, 1, &res) == EG_ACCEPT);
        assert(res.fail_closed && res.external_added == 1 && g.nunknown_root == 1);
        assert(g.target[0].binding == EG_BIND_UNKNOWN &&
               !g.source[eg_find_member(&g, 10)].edges_complete && g.graph_incomplete);
        assert(res.reason && strstr(res.reason, "character reference") != NULL);
        eg_free(&g);
    }
    /* 6. Multi-condition pages preserve the first fail-closed reason deterministically. */
    {
        const char *html = "<script type=\"bogus\" src=\"a&#46;js\"></script><script src=\"b.js\"></script>";
        ej_loaded p = page_loaded(html);
        eg_graph g;
        epg_candidate c[2];
        epg_extraction ex;
        epg_result res;
        memset(c, 0, sizeof c);
        memset(&ex, 0, sizeof ex);
        c[0].kind = EPG_CAND_EXTERNAL;
        c[0].script_type = EPG_SCRIPT_UNKNOWN;
        c[0].tag_start = 0; c[0].tag_end = 7;
        c[0].name_start = 21; c[0].name_end = 24;
        c[0].value_start = 26; c[0].value_end = 34;
        c[1].kind = EPG_CAND_EXTERNAL;
        c[1].script_type = EPG_SCRIPT_CLASSIC;
        c[1].tag_start = 45; c[1].tag_end = 52;
        c[1].name_start = 53; c[1].name_end = 56;
        c[1].value_start = 58; c[1].value_end = 62;
        ex.ok = 1; ex.charset_safe = 1; ex.flags = EPG_FLAG_FOREIGN_CONTENT;
        ex.candidates = c; ex.n = 2;
        setup_page(&g, &p);
        assert(epg_ingest(&g, 10, "file:///multi1.html", &p, &ex, 1, &res) == EG_ACCEPT);
        assert(res.fail_closed && res.external_added == 2 && g.nunknown_root == 1);
        assert(res.reason && strstr(res.reason, "unrecognized type") != NULL);
        assert(g.unknown_root[0].reason && strcmp(g.unknown_root[0].reason, res.reason) == 0);
        eg_free(&g);
    }
    {
        const char *html = "<script src=\"a&#46;js\"></script><script src=\"b.js\"></script>";
        ej_loaded p = page_loaded(html);
        eg_graph g;
        epg_candidate c[2];
        epg_extraction ex;
        epg_result res;
        memset(c, 0, sizeof c);
        memset(&ex, 0, sizeof ex);
        c[0].kind = EPG_CAND_EXTERNAL;
        c[0].script_type = EPG_SCRIPT_CLASSIC;
        c[0].tag_start = 0; c[0].tag_end = 7;
        c[0].name_start = 8; c[0].name_end = 11;
        c[0].value_start = 13; c[0].value_end = 21;
        c[1].kind = EPG_CAND_EXTERNAL;
        c[1].script_type = EPG_SCRIPT_CLASSIC;
        c[1].tag_start = 32; c[1].tag_end = 39;
        c[1].name_start = 40; c[1].name_end = 43;
        c[1].value_start = 45; c[1].value_end = 49;
        ex.ok = 1; ex.charset_safe = 1; ex.flags = EPG_FLAG_DUPLICATE_SRC;
        ex.candidates = c; ex.n = 2;
        setup_page(&g, &p);
        assert(epg_ingest(&g, 10, "file:///multi2.html", &p, &ex, 1, &res) == EG_ACCEPT);
        assert(res.fail_closed && res.external_added == 2 && g.nunknown_root == 1);
        assert(res.reason && strstr(res.reason, "character reference") != NULL);
        assert(g.unknown_root[0].reason && strcmp(g.unknown_root[0].reason, res.reason) == 0);
        eg_free(&g);
    }
    {
        const char *html = "<script type=\"bogus\">x();</script><script src=\"a&#46;js\"></script>";
        ej_loaded p = page_loaded(html);
        eg_graph g;
        epg_candidate c[2];
        epg_extraction ex;
        epg_result res;
        memset(c, 0, sizeof c);
        memset(&ex, 0, sizeof ex);
        c[0].kind = EPG_CAND_INLINE;
        c[0].script_type = EPG_SCRIPT_UNKNOWN;
        c[0].tag_start = 0; c[0].body_start = 21; c[0].body_end = 25;
        c[1].kind = EPG_CAND_EXTERNAL;
        c[1].script_type = EPG_SCRIPT_CLASSIC;
        c[1].tag_start = 34; c[1].tag_end = 41;
        c[1].name_start = 42; c[1].name_end = 45;
        c[1].value_start = 47; c[1].value_end = 55;
        ex.ok = 1; ex.charset_safe = 1; ex.flags = EPG_FLAG_META_CONTENT_TYPE;
        ex.candidates = c; ex.n = 2;
        setup_page(&g, &p);
        assert(epg_ingest(&g, 10, "file:///multi3.html", &p, &ex, 1, &res) == EG_ACCEPT);
        assert(res.fail_closed && res.external_added == 1 && res.inline_added == 0 &&
               g.nunknown_root == 1);
        assert(res.reason && strstr(res.reason, "Inline script has an unrecognized type") != NULL);
        assert(g.unknown_root[0].reason && strcmp(g.unknown_root[0].reason, res.reason) == 0);
        eg_free(&g);
    }
    /* Candidate 0 sets out->reason, candidate 1 triggers fail_page early return. */
    {
        const char *html = "<script type=\"bogus\" src=\"a.js\"></script><script foo=\"b.js\"></script>";
        ej_loaded p = page_loaded(html);
        eg_graph g;
        epg_candidate c[2];
        epg_extraction ex;
        epg_result res;
        memset(c, 0, sizeof c);
        memset(&ex, 0, sizeof ex);
        c[0].kind = EPG_CAND_EXTERNAL;
        c[0].script_type = EPG_SCRIPT_UNKNOWN;
        c[0].tag_start = 0; c[0].tag_end = 7;
        c[0].name_start = 21; c[0].name_end = 24;
        c[0].value_start = 26; c[0].value_end = 30;
        c[1].kind = EPG_CAND_EXTERNAL;
        c[1].script_type = EPG_SCRIPT_CLASSIC;
        c[1].tag_start = 41; c[1].tag_end = 48;
        c[1].name_start = 49; c[1].name_end = 52; /* "foo", not "src" */
        c[1].value_start = 54; c[1].value_end = 58;
        ex.ok = 1; ex.charset_safe = 1;
        ex.candidates = c; ex.n = 2;
        setup_page(&g, &p);
        assert(epg_ingest(&g, 10, "file:///multi4.html", &p, &ex, 1, &res) == EG_ACCEPT);
        assert(res.fail_closed && res.external_added == 1 && g.nunknown_root == 1);
        assert(res.reason && strstr(res.reason, "unrecognized type") != NULL);
        assert(g.unknown_root[0].reason && strcmp(g.unknown_root[0].reason, res.reason) == 0);
        eg_free(&g);
    }
}
int main(void) {
    test_inline_and_external();
    test_stale_bytes_and_encoding();
    test_all_risk_flags_fail_closed();
    test_clean_unqualified_vs_qualified();
    test_bad_attr_and_unknown_type();
    test_review_regressions();
    return 0;
}
