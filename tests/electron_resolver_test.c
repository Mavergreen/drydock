#include "electron/pipeline.h"
#include "electron/resolver.h"

#include <CommonCrypto/CommonDigest.h>
#include <assert.h>
#include <stdio.h>
#include <string.h>

static void init_member(et_member *m, const char *path, size_t parent,
                        mw_kind kind, const char *target) {
    memset(m, 0, sizeof *m);
    m->path = (char *)path;
    m->raw = (char *)path;
    m->target = (char *)target;
    m->parent = parent;
    m->archive = ET_NONE;
    m->twin = ET_NONE;
    m->source = ET_NONE;
    m->kind = kind;
}

static void test_rule_table(void) {
    size_t n = 0, verified = 0, unverified = 0;
    const er_rule_entry *tbl = er_rule_table(&n);
    assert(tbl && n >= 13);
    for (size_t i = 0; i < n; i++) {
        assert(tbl[i].id && tbl[i].scope && tbl[i].evidence && tbl[i].summary);
        if (tbl[i].verified) verified++;
        else unverified++;
    }
    assert(verified >= 7 && unverified >= 6);
}

static void test_loadfile_rules(const et_tree *t) {
    er_profile lin28 = { ER_VER_28, ER_CASE_SENSITIVE, 0, 0 };
    er_profile mac28 = { ER_VER_28, ER_CASE_INSENSITIVE, 0, 0 };
    er_profile xhost = { ER_VER_28, ER_CASE_UNKNOWN, 1, 0 };
    er_profile other = { ER_VER_OTHER, ER_CASE_SENSITIVE, 0, 0 };
    er_request req;
    er_result res;

    /* 1. Relative loadFile resolves against app_path, never process_cwd. */
    memset(&req, 0, sizeof req);
    req.kind = ER_LOAD_FILE;
    req.spec = "controls/pages/here.html";
    req.app_path = "app";
    req.process_cwd = "";
    assert(er_resolve(t, &lin28, &req, &res) == EG_ACCEPT);
    assert(res.status == ER_MISSING);
    assert(strcmp(res.declared_path, "app/controls/pages/here.html") == 0);

    /* Missing app_path fails closed. */
    req.app_path = "";
    assert(er_resolve(t, &lin28, &req, &res) == EG_ACCEPT);
    assert(res.status == ER_UNVERIFIED);

    /* ".." escaping app_path stays refused even when inside tree root. */
    req.app_path = "app";
    req.spec = "../controls/pages/here.html";
    assert(er_resolve(t, &lin28, &req, &res) == EG_ACCEPT);
    assert(res.status == ER_UNVERIFIED);

    /* Existing relative loadFile under app_path stays UNVERIFIED. */
    req.spec = "index.html";
    assert(er_resolve(t, &lin28, &req, &res) == EG_ACCEPT);
    assert(res.status == ER_UNVERIFIED);
    assert(strcmp(res.declared_path, "app/index.html") == 0);
    assert(strcmp(res.rule_id, "unverified-loadfile-rel-exists") == 0);

    /* 2. Single-hop symlink preserves declared URL path while following target bytes. */
    req.spec = "/controls/pages/alias.html";
    assert(er_resolve(t, &lin28, &req, &res) == EG_ACCEPT);
    assert(res.status == ER_RESOLVED);
    assert(res.followed_symlink == 1);
    assert(strcmp(res.declared_path, "controls/pages/alias.html") == 0);
    assert(res.bytes_member == 2);

    /* Intermediate directory symlink fails closed as UNVERIFIED. */
    req.spec = "/controls/pages/dirlink/here.html";
    assert(er_resolve(t, &lin28, &req, &res) == EG_ACCEPT);
    assert(res.status == ER_UNVERIFIED);

    /* Symlink target with case-colliding siblings stays AMBIGUOUS + quirk. */
    req.spec = "/controls/pages/to_collide.html";
    assert(er_resolve(t, &mac28, &req, &res) == EG_ACCEPT);
    assert(res.status == ER_AMBIGUOUS);
    assert(res.quirks & ER_QUIRK_CROSS_HOST_CASE_AMBIGUOUS);

    /* Case-only symlink target: Linux missing, cross-host ambiguous + quirk. */
    req.spec = "/controls/pages/to_case_lower.html";
    assert(er_resolve(t, &lin28, &req, &res) == EG_ACCEPT);
    assert(res.status == ER_MISSING);
    assert(er_resolve(t, &xhost, &req, &res) == EG_ACCEPT);
    assert(res.status == ER_AMBIGUOUS);
    assert(res.quirks & ER_QUIRK_CROSS_HOST_CASE_AMBIGUOUS);

    /* Dangling symlink into ASAR fails closed as UNVERIFIED. */
    req.spec = "/controls/pages/to_asar_missing.html";
    assert(er_resolve(t, &lin28, &req, &res) == EG_ACCEPT);
    assert(res.status == ER_UNVERIFIED);
    assert(strcmp(res.rule_id, "unverified-asar-unpacked") == 0);

    /* 3. Case-folding divergence: Linux misses, macOS single-host hits, cross-host ambiguous. */
    req.spec = "/controls/pages/case.html";
    assert(er_resolve(t, &lin28, &req, &res) == EG_ACCEPT);
    assert(res.status == ER_MISSING);

    assert(er_resolve(t, &mac28, &req, &res) == EG_ACCEPT);
    assert(res.status == ER_RESOLVED);
    assert(res.bytes_member == 4);

    assert(er_resolve(t, &xhost, &req, &res) == EG_ACCEPT);
    assert(res.status == ER_AMBIGUOUS);
    assert(res.quirks & ER_QUIRK_CROSS_HOST_CASE_AMBIGUOUS);

    mac28.cross_host = 1;
    assert(er_resolve(t, &mac28, &req, &res) == EG_ACCEPT);
    assert(res.status == ER_AMBIGUOUS);

    /* Case-insensitive ASAR segment is rejected before ER_MISSING. */
    mac28.cross_host = 0;
    req.spec = "/app.ASAR/missing.html";
    assert(er_resolve(t, &mac28, &req, &res) == EG_ACCEPT);
    assert(res.status == ER_UNVERIFIED);
    assert(strcmp(res.rule_id, "unverified-asar-unpacked") == 0);

    /* Unverified Electron version fails closed. */
    req.spec = "/controls/pages/here.html";
    assert(er_resolve(t, &other, &req, &res) == EG_ACCEPT);
    assert(res.status == ER_UNVERIFIED);
    assert(strcmp(res.rule_id, "unverified-other-versions") == 0);
}

static void test_e4_and_esm_and_guards(const et_tree *t) {
    er_profile e4 = { ER_VER_4, ER_CASE_SENSITIVE, 0, 0 };
    er_profile e4_node = { ER_VER_4, ER_CASE_SENSITIVE, 0, 1 };
    er_profile e28_node = { ER_VER_28, ER_CASE_SENSITIVE, 0, 1 };
    er_profile e44_node = { ER_VER_44, ER_CASE_SENSITIVE, 0, 1 };
    er_profile e44_elec = { ER_VER_44, ER_CASE_SENSITIVE, 0, 0 };
    er_request req;
    er_result res;

    /* 4. Electron 4.0.0 / Node 10: require.resolve(rel, {paths}) fails while require() loads. */
    memset(&req, 0, sizeof req);
    req.kind = ER_CJS_RESOLVE_PATHS_OPT;
    req.spec = "./exact.cjs";
    req.base_dir = "controls/modules";
    assert(er_resolve(t, &e4, &req, &res) == EG_ACCEPT);
    assert(res.status == ER_RESOLVE_LOAD_MISMATCH);
    assert(res.bytes_member == 5);
    assert(res.quirks & ER_QUIRK_RESOLVE_PATHS_OPT_FAILS_REL);

    /* Extensionless ./noext updates declared_path to noext.js cleanly. */
    req.spec = "./noext";
    assert(er_resolve(t, &e4, &req, &res) == EG_ACCEPT);
    assert(res.status == ER_RESOLVE_LOAD_MISMATCH);
    assert(res.bytes_member == 6);
    assert(strcmp(res.declared_path, "controls/modules/noext.js") == 0);

    /* Missing under both resolve({paths}) and require(). */
    req.spec = "./missing.js";
    assert(er_resolve(t, &e4, &req, &res) == EG_ACCEPT);
    assert(res.status == ER_MISSING);
    assert(strcmp(res.rule_id, "e4-cjs-resolve-paths-opt") == 0);

    /* Non-JS/CJS targets (.json/.node/.mjs) and absolute CJS stay UNVERIFIED. */
    req.spec = "./exact.mjs";
    assert(er_resolve(t, &e4, &req, &res) == EG_ACCEPT);
    assert(res.status == ER_UNVERIFIED);
    req.spec = "./data.json";
    assert(er_resolve(t, &e4, &req, &res) == EG_ACCEPT);
    assert(res.status == ER_UNVERIFIED);
    req.spec = "/controls/modules/exact.cjs";
    assert(er_resolve(t, &e4, &req, &res) == EG_ACCEPT);
    assert(res.status == ER_UNVERIFIED);

    /* Missing base_dir fails closed. */
    req.kind = ER_CJS_REQUIRE;
    req.spec = "./noext";
    req.base_dir = NULL;
    assert(er_resolve(t, &e4, &req, &res) == EG_ACCEPT);
    assert(res.status == ER_UNVERIFIED);

    /* Direct CJS require works for extensionless .js. */
    req.base_dir = "controls/modules";
    assert(er_resolve(t, &e4, &req, &res) == EG_ACCEPT);
    assert(res.status == ER_RESOLVED && res.bytes_member == 6);

    /* Electron 4.0.0 preload quirks: existing, missing, and relative refusal. */
    req.kind = ER_PRELOAD;
    req.spec = "/controls/preloads/ok.js";
    assert(er_resolve(t, &e4, &req, &res) == EG_ACCEPT);
    assert(res.status == ER_RESOLVED && res.bytes_member == 13);
    assert((res.quirks & (ER_QUIRK_NO_GLOBALTHIS | ER_QUIRK_PRELOAD_ERROR_SILENT)) ==
           (ER_QUIRK_NO_GLOBALTHIS | ER_QUIRK_PRELOAD_ERROR_SILENT));

    req.spec = "/controls/preloads/missing.js";
    assert(er_resolve(t, &e4, &req, &res) == EG_ACCEPT);
    assert(res.status == ER_MISSING);
    assert(res.quirks & ER_QUIRK_PRELOAD_ERROR_SILENT);

    req.spec = "./ok.js";
    req.base_dir = "controls/preloads";
    assert(er_resolve(t, &e4, &req, &res) == EG_ACCEPT);
    assert(res.status == ER_UNVERIFIED);

    /* 5. ESM import.meta.resolve: non-run-as-node UNVERIFIED, 28 unavailable, 44 URL-only. */
    req.kind = ER_ESM_IMPORT_META_RESOLVE;
    req.spec = "./missing.js";
    req.base_dir = "controls/modules";
    assert(er_resolve(t, &e44_elec, &req, &res) == EG_ACCEPT);
    assert(res.status == ER_UNVERIFIED);
    assert(strcmp(res.rule_id, "unverified-non-node-esm") == 0);

    assert(er_resolve(t, &e4_node, &req, &res) == EG_ACCEPT);
    assert(res.status == ER_UNVERIFIED);

    assert(er_resolve(t, &e28_node, &req, &res) == EG_ACCEPT);
    assert(res.status == ER_UNVERIFIED);
    assert(res.quirks & ER_QUIRK_NO_IMPORT_META_RESOLVE);

    assert(er_resolve(t, &e44_node, &req, &res) == EG_ACCEPT);
    assert(res.status == ER_URL_ONLY_UNPROVEN && res.bytes_member == ET_NONE);
    assert(res.quirks & ER_QUIRK_IMPORT_META_RESOLVE_NONEXISTENT);

    req.spec = "lodash";
    assert(er_resolve(t, &e44_node, &req, &res) == EG_ACCEPT);
    assert(res.status == ER_UNVERIFIED);
    assert(strcmp(res.rule_id, "unverified-package-exports") == 0);

    /* ESM dynamic import: exact .mjs and file:/// load; malformed URLs, .cjs, ASAR+noext refused. */
    req.kind = ER_ESM_DYNAMIC_IMPORT;
    req.spec = "./exact.mjs";
    assert(er_resolve(t, &e44_elec, &req, &res) == EG_ACCEPT);
    assert(res.status == ER_UNVERIFIED);
    assert(strcmp(res.rule_id, "unverified-non-node-esm") == 0);
    assert(er_resolve(t, &e4_node, &req, &res) == EG_ACCEPT);
    assert(res.status == ER_UNVERIFIED);
    assert(strcmp(res.rule_id, "unverified-other-versions") == 0);
    assert(er_resolve(t, &e28_node, &req, &res) == EG_ACCEPT);
    assert(res.status == ER_RESOLVED && res.bytes_member == 7);
    assert(er_resolve(t, &e44_node, &req, &res) == EG_ACCEPT);
    assert(res.status == ER_RESOLVED && res.bytes_member == 7);

    /* Symlink ancestor checked BEFORE extension miss on dynamic import. */
    req.base_dir = "controls/pages/dirlink";
    req.spec = "./noext";
    assert(er_resolve(t, &e44_node, &req, &res) == EG_ACCEPT);
    assert(res.status == ER_UNVERIFIED);
    assert(strcmp(res.rule_id, "loadfile-symlink-url") == 0);
    req.base_dir = "controls/modules";

    /* Malformed file:// URLs rejected on import.meta.resolve as ER_UNVERIFIED. */
    req.kind = ER_ESM_IMPORT_META_RESOLVE;
    req.spec = "file:////controls/modules/exact.mjs";
    assert(er_resolve(t, &e44_node, &req, &res) == EG_ACCEPT);
    assert(res.status == ER_UNVERIFIED);
    req.spec = "file:///../x";
    assert(er_resolve(t, &e44_node, &req, &res) == EG_ACCEPT);
    assert(res.status == ER_UNVERIFIED);
    req.spec = "file:///";
    assert(er_resolve(t, &e44_node, &req, &res) == EG_ACCEPT);
    assert(res.status == ER_UNVERIFIED);
    req.kind = ER_ESM_DYNAMIC_IMPORT;

    req.spec = "file:///controls/modules/exact.mjs";
    assert(er_resolve(t, &e44_node, &req, &res) == EG_ACCEPT);
    assert(res.status == ER_RESOLVED && res.bytes_member == 7);

    req.spec = "file:////controls/modules/exact.mjs";
    assert(er_resolve(t, &e44_node, &req, &res) == EG_ACCEPT);
    assert(res.status == ER_UNVERIFIED);

    req.spec = "file://localhost/controls/modules/exact.mjs";
    assert(er_resolve(t, &e44_node, &req, &res) == EG_ACCEPT);
    assert(res.status == ER_UNVERIFIED);

    req.spec = "./exact.cjs";
    assert(er_resolve(t, &e44_node, &req, &res) == EG_ACCEPT);
    assert(res.status == ER_UNVERIFIED);

    req.spec = "./noext";
    assert(er_resolve(t, &e44_node, &req, &res) == EG_ACCEPT);
    assert(res.status == ER_MISSING);

    /* ASAR checked BEFORE extension miss. */
    req.base_dir = "app.asar";
    req.spec = "./noext";
    assert(er_resolve(t, &e44_node, &req, &res) == EG_ACCEPT);
    assert(res.status == ER_UNVERIFIED);
    assert(strcmp(res.rule_id, "unverified-asar-unpacked") == 0);

    /* Explicit unverified guards: ASAR, bare package export, query/fragment, multi-hop symlink. */
    req.kind = ER_LOAD_FILE;
    req.spec = "/app.asar/index.html";
    assert(er_resolve(t, &e44_node, &req, &res) == EG_ACCEPT);
    assert(res.status == ER_UNVERIFIED);

    req.spec = "/controls/pages/here.html?v=1";
    assert(er_resolve(t, &e44_node, &req, &res) == EG_ACCEPT);
    assert(res.status == ER_UNVERIFIED);

    req.spec = "/controls/pages/loop1.html";
    assert(er_resolve(t, &e44_node, &req, &res) == EG_ACCEPT);
    assert(res.status == ER_UNVERIFIED);

    req.spec = "/controls/pages/to_asar.html";
    assert(er_resolve(t, &e44_node, &req, &res) == EG_ACCEPT);
    assert(res.status == ER_UNVERIFIED);
}

static void test_graph_and_pipeline_integration(const et_tree *t) {
    er_profile xhost = { ER_VER_44, ER_CASE_UNKNOWN, 1, 1 };
    er_profile mac44 = { ER_VER_44, ER_CASE_INSENSITIVE, 0, 1 };
    er_request req;
    er_result res;
    ej_source s[1], page_s;
    ej_inventory inv;
    ep_payload payload;
    ej_loaded loaded;
    eg_graph g;
    epl_opts opts;
    epl_page_input pin;
    epl_summary sum;
    static unsigned char body[] = "import('./exact.mjs');";
    char long_url[4104];

    memset(s, 0, sizeof s);
    s[0].member = 7; s[0].path = "controls/modules/exact.mjs";
    s[0].size = sizeof body - 1; s[0].mode = EJ_MODULE; s[0].state = EJ_READY;
    CC_SHA256(body, (CC_LONG)(sizeof body - 1), s[0].sha256);
    memset(&inv, 0, sizeof inv); inv.source = s; inv.n = 1; inv.graph_incomplete = 1;
    memset(&payload, 0, sizeof payload); payload.main = 7; payload.main_state = EP_OK;
    memset(&loaded, 0, sizeof loaded);
    loaded.bytes = body; loaded.n = sizeof body - 1; loaded.mode = EJ_MODULE;

    /* er_record_fact: URL-only stays unknown even with qualified=1; RESOLVED respects qualified. */
    assert(eg_init(&g, &inv, &payload) == EG_ACCEPT);
    memset(&req, 0, sizeof req);
    req.kind = ER_ESM_IMPORT_META_RESOLVE;
    req.spec = "./missing.js";
    req.base_dir = "controls/modules";
    assert(er_resolve(t, &xhost, &req, &res) == EG_ACCEPT);
    assert(res.status == ER_URL_ONLY_UNPROVEN);
    assert(er_record_fact(&g, 0, &loaded, 0, 22, EG_DYNAMIC_IMPORT,
                          "./missing.js", &res, 1) == EG_ACCEPT);
    assert(g.nedge == 1 && g.edge[0].unknown == 1 && g.target[0].binding == EG_BIND_UNKNOWN);
    eg_free(&g);

    assert(eg_init(&g, &inv, &payload) == EG_ACCEPT);
    req.kind = ER_ESM_DYNAMIC_IMPORT;
    req.spec = "./exact.mjs";
    assert(er_resolve(t, &xhost, &req, &res) == EG_ACCEPT);
    assert(res.status == ER_RESOLVED && res.bytes_member == 7);
    assert(er_record_fact(&g, 0, &loaded, 0, 22, EG_DYNAMIC_IMPORT,
                          "./exact.mjs", &res, 0) == EG_ACCEPT);
    assert(g.target[0].binding == EG_BIND_UNKNOWN);
    assert(er_record_fact(&g, 0, &loaded, 0, 22, EG_DYNAMIC_IMPORT,
                          "./exact.mjs", &res, 1) == EG_ACCEPT);
    assert(g.target[0].binding == EG_BIND_MEMBER || g.target[1].binding == EG_BIND_MEMBER);
    eg_free(&g);

    /* Pipeline: cross-host case-ambiguous URL refused. */
    memset(&pin, 0, sizeof pin);
    pin.url = "file:///controls/pages/case.html";
    memset(&opts, 0, sizeof opts);
    opts.tree = t; opts.payload = &payload; opts.inventory = &inv;
    opts.read_limit = (size_t)64 << 20;
    opts.pages = &pin; opts.npages = 1;
    opts.resolver_profile = &xhost;
    opts.app_path = "app";
    assert(epl_run(&opts, &g, &sum) == EG_ACCEPT);
    assert(sum.pages_resolver_refused == 1 && sum.pages_fail_closed == 1);
    assert(sum.resolver_quirks & ER_QUIRK_CROSS_HOST_CASE_AMBIGUOUS);
    eg_free(&g);

    /* Pipeline: file://localhost and FILE:/// and overlong file:/// fail closed. */
    pin.url = "file://localhost/controls/pages/here.html";
    assert(epl_run(&opts, &g, &sum) == EG_ACCEPT);
    assert(sum.pages_resolver_refused == 1);
    eg_free(&g);

    pin.url = "FILE:///controls/pages/here.html";
    assert(epl_run(&opts, &g, &sum) == EG_ACCEPT);
    assert(sum.pages_resolver_refused == 1);
    eg_free(&g);

    memcpy(long_url, "file:///", 8);
    memset(long_url + 8, 'a', 4092);
    long_url[4100] = '\0';
    pin.url = long_url;
    assert(epl_run(&opts, &g, &sum) == EG_ACCEPT);
    assert(sum.pages_resolver_refused == 1);
    eg_free(&g);

    /* Pipeline: rres.quirks propagates on ER_CASE_INSENSITIVE collision. */
    opts.resolver_profile = &mac44;
    pin.url = "file:///controls/pages/Dup.html";
    assert(epl_run(&opts, &g, &sum) == EG_ACCEPT);
    assert(sum.pages_resolver_refused == 1);
    assert(sum.resolver_quirks & ER_QUIRK_CROSS_HOST_CASE_AMBIGUOUS);
    eg_free(&g);

    /* Pipeline: mismatched bytes_member vs in->source->member fails closed. */
    memset(&page_s, 0, sizeof page_s);
    page_s.member = 99;
    page_s.mode = EJ_PAGE_BYTES;
    page_s.origin = EJ_ORIGIN_PAGE;
    pin.source = &page_s;
    pin.url = "file:///controls/pages/here.html";
    assert(epl_run(&opts, &g, &sum) == EG_ACCEPT);
    assert(sum.pages_resolver_refused == 1);
    eg_free(&g);
}

int main(void) {
    et_member m[20];
    et_tree t;

    init_member(&m[0], "", ET_NONE, MW_DIR, NULL);
    init_member(&m[1], "app/index.html", 0, MW_OPAQUE, NULL);
    init_member(&m[2], "controls/pages/here.html", 0, MW_OPAQUE, NULL);
    init_member(&m[3], "controls/pages/alias.html", 0, MW_LINK, "controls/pages/here.html");
    init_member(&m[4], "controls/pages/Case.html", 0, MW_OPAQUE, NULL);
    init_member(&m[5], "controls/modules/exact.cjs", 0, MW_OPAQUE, NULL);
    init_member(&m[6], "controls/modules/noext.js", 0, MW_OPAQUE, NULL);
    init_member(&m[7], "controls/modules/exact.mjs", 0, MW_OPAQUE, NULL);
    init_member(&m[8], "app.asar/index.html", 0, MW_OPAQUE, NULL);
    m[8].archive = 0;
    init_member(&m[9], "controls/pages/loop1.html", 0, MW_LINK, "controls/pages/loop2.html");
    init_member(&m[10], "controls/pages/loop2.html", 0, MW_LINK, "controls/pages/loop1.html");
    init_member(&m[11], "controls/pages/to_asar.html", 0, MW_LINK, "app.asar/index.html");
    init_member(&m[12], "controls/pages/dir", 0, MW_DIR, NULL);
    init_member(&m[13], "controls/preloads/ok.js", 0, MW_OPAQUE, NULL);
    init_member(&m[14], "controls/pages/dirlink", 0, MW_LINK, "controls/pages/dir");
    init_member(&m[15], "controls/pages/Dup.html", 0, MW_OPAQUE, NULL);
    init_member(&m[16], "controls/pages/dup.html", 0, MW_OPAQUE, NULL);
    init_member(&m[17], "controls/pages/to_collide.html", 0, MW_LINK, "controls/pages/Dup.html");
    init_member(&m[18], "controls/pages/to_case_lower.html", 0, MW_LINK, "controls/pages/case.html");
    init_member(&m[19], "controls/pages/to_asar_missing.html", 0, MW_LINK, "app.asar/missing.html");

    memset(&t, 0, sizeof t);
    t.m = m;
    t.n = sizeof m / sizeof m[0];

    test_rule_table();
    test_loadfile_rules(&t);
    test_e4_and_esm_and_guards(&t);
    test_graph_and_pipeline_integration(&t);
    return 0;
}
