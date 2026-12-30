#include "electron/javascript.h"
#include <assert.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

/* A small tree lookup double: the production inventory calls et_open for each package scope. */
int et_open(const et_tree *t, size_t from, const char *rel, size_t *out) {
    for (size_t i = 0; i < t->n; i++) {
        const char *name = strrchr(t->m[i].path, '/');
        name = name ? name + 1 : t->m[i].path;
        if (t->m[i].parent == from && !strcasecmp(name, rel) && !t->m[i].removed) {
            *out = i;
            return ET_FOUND;
        }
    }
    *out = ET_NONE;
    return ET_MISSING;
}

static void member(et_member *m, const char *path, size_t parent, mw_kind kind) {
    memset(m, 0, sizeof *m);
    m->path = (char *)path;
    m->parent = parent;
    m->twin = ET_NONE;
    m->kind = kind;
}
static void payload(ep_payload *p) {
    memset(p, 0, sizeof *p);
    p->code = 1;
    p->main = ET_NONE;
}
static void check(const et_tree *t, const ep_payload *p, size_t count) {
    ej_inventory v;
    memset(&v, 0, sizeof v);
    assert(ej_collect(t, p, &v) == 0);
    assert(v.n == count && v.graph_incomplete);
    ej_free(&v);
}
int main(void) {
    et_member m[12];
    et_tree t;
    ep_payload p;
    ej_inventory v;
    et_package pkg, bad;
    char longpath[400];
    memset(&t, 0, sizeof t);
    memset(&v, 0, sizeof v);
    memset(&pkg, 0, sizeof pkg);
    memset(&bad, 0, sizeof bad);
    t.m = m; t.n = 12;
    member(&m[0], "", ET_NONE, MW_DIR);
    member(&m[1], "Contents/Resources/app", 0, MW_DIR);
    member(&m[2], "Contents/Resources/app/broken.js", 1, MW_OPAQUE);
    m[2].problem = "unreadable"; m[2].js = 0;
    member(&m[3], "Contents/Resources/app/start", 1, MW_OPAQUE);
    member(&m[4], "Contents/Resources/app/runner", 1, MW_OPAQUE); m[4].js = 1;
    member(&m[5], "Contents/Resources/app/esm.mjs", 1, MW_OPAQUE); m[5].node_shebang = 1;
    member(&m[6], "Contents/Resources/app/common.cjs", 1, MW_OPAQUE);
    member(&m[7], "Contents/Resources/app/package.json", 1, MW_OPAQUE);
    member(&m[8], "Contents/Resources/app/sub", 1, MW_DIR);
    member(&m[9], "Contents/Resources/app/sub/unknown.js", 8, MW_OPAQUE);
    member(&m[10], "Contents/Resources/app/sub/Package.json", 8, MW_OPAQUE);
    member(&m[11], "Contents/Resources/other.asar/other.js", 0, MW_OPAQUE); m[11].removed = 1;
    pkg.state = ET_PKG_OBJECT; pkg.module = 1; m[7].package = &pkg;
    bad.state = ET_PKG_UNKNOWN; bad.why = "can't be read"; m[10].package = &bad;
    payload(&p); p.main = 3; p.main_state = EP_OK; p.module = 1;
    assert(ej_collect(&t, &p, &v) == 0);
    assert(v.n == 6 && v.graph_incomplete);
    assert(v.source[0].member == 2 && v.source[0].origin == EJ_ORIGIN_EXTENSION);
    assert(v.source[0].state == EJ_UNREADABLE);
    assert(v.source[1].member == 3 && v.source[1].origin == EJ_ORIGIN_MAIN && v.source[1].mode == EJ_MODULE);
    assert(v.source[2].member == 4 && v.source[2].origin == EJ_ORIGIN_SHEBANG);
    assert(v.source[3].member == 5 && v.source[3].mode == EJ_MODULE
           && v.source[3].origin == (EJ_ORIGIN_EXTENSION | EJ_ORIGIN_SHEBANG));
    assert(v.source[4].member == 6 && v.source[4].mode == EJ_SCRIPT);
    assert(v.source[5].member == 9 && v.source[5].mode == EJ_UNKNOWN && v.source[5].state == EJ_UNKNOWN_MODE);
    assert(!strcmp(v.source[5].why, "can't be read"));
    ej_free(&v);
    bad.state = ET_PKG_BAD;
    assert(ej_collect(&t, &p, &v) == 0);
    assert(v.source[5].mode == EJ_UNKNOWN && v.source[5].state == EJ_UNKNOWN_MODE);
    ej_free(&v);
    bad.state = ET_PKG_UNKNOWN;
    m[11].path = "Contents/Resources/preload.js";
    m[11].removed = 0;
    assert(ej_collect(&t, &p, &v) == 0);
    assert(v.n == 7 && v.source[6].member == 11);
    assert(!strcmp(v.source[6].path, "Contents/Resources/preload.js"));
    ej_free(&v);
    m[11].path = "Contents/Frameworks/Electron Framework.framework/runtime.js";
    m[11].removed = 1;
    check(&t, &p, 6);
    p.main = 2; p.module = 0;
    assert(ej_collect(&t, &p, &v) == 0);
    assert(v.n == 5 && v.source[0].origin == (EJ_ORIGIN_EXTENSION | EJ_ORIGIN_MAIN));
    ej_free(&v);
    memset(longpath, 'x', sizeof longpath - 1); longpath[sizeof longpath - 1] = 0;
    p.main = ET_NONE; p.main_state = EP_MISSING; p.main_attempt = longpath;
    assert(ej_collect(&t, &p, &v) == 0);
    assert(v.n == 6 && v.source[5].member == ET_NONE);
    assert(!strcmp(v.source[5].path, longpath));
    ej_free(&v);
    p.main_attempt = NULL; p.main_state = EP_UNSURE;
    assert(ej_collect(&t, &p, &v) == 0);
    assert(v.n == 6 && v.source[5].path == NULL && v.source[5].origin == EJ_ORIGIN_MAIN);
    ej_free(&v);
    for (size_t i = 2; i < 12; i++) m[i].removed = 1;
    p.main_state = EP_OK;
    check(&t, &p, 0);
    p.code = ET_NONE;
    check(&t, &p, 0);
    et_member probe[3];
    member(&probe[0], "", ET_NONE, MW_DIR);
    member(&probe[1], "Contents/Resources/app.asar", 0, MW_ASAR);
    member(&probe[2], "Contents/Resources/preload.js", 0, MW_OPAQUE);
    t.m = probe; t.n = 3;
    payload(&p); p.main_state = EP_OK;
    assert(ej_collect(&t, &p, &v) == 0);
    assert(v.n == 1 && v.source[0].member == 2);
    assert(!strcmp(v.source[0].path, "Contents/Resources/preload.js"));
    ej_free(&v);
    return 0;
}
