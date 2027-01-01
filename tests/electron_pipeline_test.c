#include "electron/pipeline.h"

#include <CommonCrypto/CommonDigest.h>
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static void write_file(const char *path, const void *data, size_t n) {
    FILE *f = fopen(path, "wb");
    assert(f && (!n || fwrite(data, 1, n, f) == n) && fclose(f) == 0);
}
static void sha(const void *data, size_t n, unsigned char out[32]) {
    CC_SHA256(data, (CC_LONG)n, out);
}

static epg_candidate g_page_cands[2];
static int stub_page_cb(void *ctx, const ej_loaded *pb, const char *url,
                        epg_extraction *ex) {
    const char *html = (const char *)pb->bytes;
    (void)ctx; (void)url;
    memset(g_page_cands, 0, sizeof g_page_cands);
    g_page_cands[0].kind = EPG_CAND_EXTERNAL;
    g_page_cands[0].script_type = EPG_SCRIPT_CLASSIC;
    g_page_cands[0].tag_start = (size_t)(strstr(html, "<script src") - html);
    g_page_cands[0].tag_end = g_page_cands[0].tag_start + 7;
    g_page_cands[0].name_start = (size_t)(strstr(html, "src=") - html);
    g_page_cands[0].name_end = g_page_cands[0].name_start + 3;
    g_page_cands[0].value_start = (size_t)(strstr(html, "page.js") - html);
    g_page_cands[0].value_end = g_page_cands[0].value_start + 7;
    g_page_cands[1].kind = EPG_CAND_INLINE;
    g_page_cands[1].script_type = EPG_SCRIPT_CLASSIC;
    g_page_cands[1].tag_start = (size_t)(strstr(html, "<script>x") - html);
    g_page_cands[1].body_start = (size_t)(strstr(html, "x();") - html);
    g_page_cands[1].body_end = g_page_cands[1].body_start + 4;
    ex->bom = EPG_BOM_NONE;
    ex->charset_safe = 1;
    ex->ok = 1;
    ex->candidates = g_page_cands;
    ex->n = 2;
    return 0;
}

static eg_context_kind explicit_cjs_ctx(void *ctx, const ej_source *src) {
    (void)ctx;
    return src->member == 2 ? EG_CTX_COMMONJS : EG_CTX_UNKNOWN;
}

static eg_context_kind explicit_page_ctx(void *ctx, const ej_source *src) {
    (void)ctx;
    return src->member == 2 ? EG_CTX_PAGE_SCRIPT : EG_CTX_UNKNOWN;
}

static int g_js_cb_calls = 0;
static int stub_js_cb(void *ctx, const ej_source *src, const ej_loaded *bytes,
                      eg_context_kind context, char **out_json, size_t *out_len) {
    const char *j;
    (void)ctx; (void)src; (void)bytes;
    g_js_cb_calls++;
    assert(context == EG_CTX_COMMONJS);
    j = "{\"status\":\"complete\",\"sites\":[{\"kind\":\"require\",\"binding\":\"shadowed\",\"start\":37,\"end\":50}]}";
    *out_json = strdup(j);
    *out_len = strlen(j);
    return *out_json ? 0 : -1;
}

static int empty_js_cb(void *ctx, const ej_source *src, const ej_loaded *bytes,
                       eg_context_kind context, char **out_json, size_t *out_len) {
    const char *j = "{\"status\":\"complete\",\"sites\":[]}";
    (void)ctx; (void)src; (void)bytes; (void)context;
    g_js_cb_calls++;
    *out_json = strdup(j);
    *out_len = strlen(j);
    return *out_json ? 0 : -1;
}

int main(void) {
    char root[] = "/tmp/dd-epl-XXXXXX";
    char main_path[256], page_path[256];
    const char *main_js = "let o=require;{let require=o;require('__missing__');}";
    const char *page_html = "<!doctype html><script src=\"page.js\"></script><script>x();</script>";
    et_member m[3];
    et_tree t;
    struct stat root_stat;
    ej_source inv_src[1], page_src;
    ej_inventory inv;
    ep_payload payload;
    epl_page_input pin;
    epl_opts opts;
    eg_graph g;
    epl_summary sum;

    assert(mkdtemp(root));
    assert(stat(root, &root_stat) == 0);
    snprintf(main_path, sizeof main_path, "%s/main.js", root);
    snprintf(page_path, sizeof page_path, "%s/here.html", root);
    write_file(main_path, main_js, strlen(main_js));
    write_file(page_path, page_html, strlen(page_html));

    memset(m, 0, sizeof m);
    m[0].path = ""; m[0].raw = NULL; m[0].parent = ET_NONE; m[0].archive = ET_NONE;
    m[0].twin = ET_NONE; m[0].kind = MW_DIR;
    m[1].path = "here.html"; m[1].raw = "here.html"; m[1].parent = 0; m[1].archive = ET_NONE;
    m[1].twin = ET_NONE; m[1].kind = MW_OPAQUE; m[1].size = strlen(page_html);
    sha(page_html, strlen(page_html), m[1].sha256);
    m[2].path = "main.js"; m[2].raw = "main.js"; m[2].parent = 0; m[2].archive = ET_NONE;
    m[2].twin = ET_NONE; m[2].kind = MW_OPAQUE; m[2].size = strlen(main_js);
    sha(main_js, strlen(main_js), m[2].sha256);
    memset(&t, 0, sizeof t);
    t.host = root; t.m = m; t.n = 3;
    t.root_dev = root_stat.st_dev; t.root_ino = root_stat.st_ino; t.root_known = 1;

    memset(&inv_src[0], 0, sizeof inv_src[0]);
    inv_src[0].member = 2; inv_src[0].path = "main.js"; inv_src[0].size = m[2].size;
    memcpy(inv_src[0].sha256, m[2].sha256, 32);
    inv_src[0].mode = EJ_SCRIPT; inv_src[0].state = EJ_READY;
    memset(&inv, 0, sizeof inv); inv.source = inv_src; inv.n = 1; inv.graph_incomplete = 1;

    memset(&payload, 0, sizeof payload);
    payload.main = 2; payload.main_state = EP_OK;

    memset(&page_src, 0, sizeof page_src);
    page_src.member = 1; page_src.path = "here.html"; page_src.size = m[1].size;
    memcpy(page_src.sha256, m[1].sha256, 32);
    page_src.mode = EJ_PAGE_BYTES; page_src.origin = EJ_ORIGIN_PAGE; page_src.state = EJ_READY;
    pin.source = &page_src; pin.url = "file:///here.html";

    /* 1. Without context_cb, Decision 1 keeps JS unread (no silent EJ_SCRIPT -> CommonJS). */
    memset(&opts, 0, sizeof opts);
    opts.tree = &t; opts.payload = &payload; opts.inventory = &inv;
    opts.read_limit = (size_t)64 << 20;
    opts.pages = &pin; opts.npages = 1; opts.page_cb = stub_page_cb;
    opts.js_cb = stub_js_cb;
    assert(epl_run(&opts, &g, &sum) == EG_ACCEPT);
    assert(sum.pages_processed == 1 && sum.pages_fail_closed == 1);
    assert(sum.external_added == 1 && sum.inline_added == 1);
    assert(sum.js_unknown_context == 1 && sum.js_processed == 0);
    assert(sum.graph_incomplete && sum.outside && sum.norigin >= 1);
    eg_free(&g);

    /* 2. With explicit context_cb, JS runs through js_adapter and keeps shadowed require unknown. */
    opts.context_cb = explicit_cjs_ctx;
    assert(epl_run(&opts, &g, &sum) == EG_ACCEPT);
    assert(sum.pages_processed == 1 && sum.pages_fail_closed == 1);
    assert(sum.external_added == 1 && sum.inline_added == 1);
    assert(sum.js_processed == 1 && sum.js_complete == 1 && sum.js_failed == 0);
    assert(sum.shadowed_kept_unknown == 1);
    assert(sum.graph_incomplete && sum.outside);
    assert(eg_find_context(&g, 2, EG_CTX_COMMONJS, NULL) != ET_NONE);
    eg_free(&g);

    /* 3. Stale JS file on disk fails closed instead of trusting old digest. */
    write_file(main_path, "require('changed');", 19);
    assert(epl_run(&opts, &g, &sum) == EG_ACCEPT);
    assert(sum.js_processed == 1 && sum.js_failed == 1 && sum.js_complete == 0);
    assert(sum.graph_incomplete && sum.outside);
    eg_free(&g);

    /* 4. Overlong page URL fails closed cleanly without uninitialized summary reads. */
    {
        char long_url[4098];
        epl_page_input bad_pin = pin;
        memset(long_url, 'u', 4097);
        long_url[4097] = 0;
        bad_pin.url = long_url;
        opts.pages = &bad_pin;
        assert(epl_run(&opts, &g, &sum) == EG_ACCEPT);
        assert(sum.pages_processed == 1 && sum.pages_fail_closed == 1);
        assert(sum.inline_added == 0 && sum.external_added == 0);
        assert(sum.graph_incomplete && sum.outside && sum.norigin >= 1);
        eg_free(&g);
    }

    /* 5. Empirical 2 MiB JS RSS budget boundary in pipeline: 2 MiB invokes js_cb;
     * 2 MiB + 1 refuses fail-closed before invoking js_cb. */
    {
        size_t over_n = (size_t)EJA_MAX_JS_BYTES + 1;
        unsigned char *big = malloc(over_n);
        assert(big);
        memset(big, ' ', over_n);
        big[0] = '1'; big[1] = ';';

        /* Exact 2 MiB: js_cb is called and succeeds (still incomplete). */
        write_file(main_path, big, (size_t)EJA_MAX_JS_BYTES);
        m[2].size = (size_t)EJA_MAX_JS_BYTES;
        sha(big, (size_t)EJA_MAX_JS_BYTES, m[2].sha256);
        inv_src[0].size = m[2].size;
        memcpy(inv_src[0].sha256, m[2].sha256, 32);
        opts.pages = NULL; opts.npages = 0;
        opts.js_cb = empty_js_cb;
        g_js_cb_calls = 0;
        assert(epl_run(&opts, &g, &sum) == EG_ACCEPT);
        assert(g_js_cb_calls == 1 && sum.js_processed == 1 &&
               sum.js_complete == 1 && sum.js_failed == 0 &&
               sum.js_resource_limited == 0 && sum.graph_incomplete == 1);
        eg_free(&g);

        /* 2 MiB + 1: js_cb is NOT called, fails closed with js_resource_limited == 1. */
        write_file(main_path, big, over_n);
        m[2].size = over_n;
        sha(big, over_n, m[2].sha256);
        inv_src[0].size = m[2].size;
        memcpy(inv_src[0].sha256, m[2].sha256, 32);
        g_js_cb_calls = 0;
        assert(epl_run(&opts, &g, &sum) == EG_ACCEPT);
        assert(g_js_cb_calls == 0 && sum.js_processed == 1 &&
               sum.js_complete == 0 && sum.js_failed == 1 &&
               sum.js_resource_limited == 1 && sum.graph_incomplete == 1 &&
               sum.outside == 1);
        {
            size_t big_idx = eg_find_member(&g, 2);
            assert(big_idx != ET_NONE);
            assert(g.source[big_idx].state == EJ_UNREADABLE &&
                   g.source[big_idx].edges_complete == 0 &&
                   g.source[big_idx].why &&
                   strstr(g.source[big_idx].why, "2 MiB") != NULL);
        }
        eg_free(&g);
        /* Supply a page-script context directly, independent of URL resolution. */
        payload.main = ET_NONE;
        payload.main_state = EP_MISSING;
        opts.context_cb = explicit_page_ctx;
        assert(epl_run(&opts, &g, &sum) == EG_ACCEPT);
        assert(g_js_cb_calls == 0 && sum.js_processed == 1 &&
               sum.js_unknown_context == 0 && sum.js_resource_limited == 1 &&
               sum.js_failed == 1 && sum.js_complete == 0 && sum.graph_incomplete);
        {
            size_t idx = eg_find_member(&g, 2);
            assert(idx != ET_NONE && g.source[idx].state == EJ_UNREADABLE &&
                   !g.source[idx].edges_complete && g.source[idx].why &&
                   strcmp(g.source[idx].why, "JS source exceeds 2 MiB Oxc RSS budget.") == 0);
        }
        eg_free(&g);
        free(big);
    }

    assert(unlink(main_path) == 0 && unlink(page_path) == 0 && rmdir(root) == 0);
    return 0;
}
