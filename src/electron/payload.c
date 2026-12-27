#include "electron/payload.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define APP "app"
#define ASAR "app.asar"

static int at_least(const char *version, const char *than) { return *version && ec_version_cmp(version, than) >= 0; }

/* --- a candidate --- */

typedef enum { ABSENT, PASSED_OVER, USABLE, UNCLEAR } usable;
typedef struct { size_t at, code; usable is; const char *what, *why; } candidate;

/* An ASAR's entry for a file beside it that isn't there. */
static int is_absent(const et_member *m) { return m->problem && !strcmp(m->problem, "unpacked file missing"); }

static int find_package(const et_tree *t, size_t dir, const et_package **out, const char **why) {
    size_t i;
    int rc = et_open(t, dir, "package.json", &i);
    *out = NULL;
    *why = NULL;
    if (rc < 0) return -1;
    if (rc == ET_FOUND && t->m[i].package) *out = t->m[i].package;
    else if (rc == ET_FOUND && (t->m[i].kind == MW_DIR || is_absent(&t->m[i]))) return 0;
    else if (rc != ET_MISSING) *why = "can't be read";
    return 0;
}

static int judge(const et_tree *t, size_t resources, const char *name, const char *version, ep_fuse only_asar,
                 candidate *c) {
    const et_package *k;
    const char *why;
    int rc;
    *c = (candidate){ET_NONE, ET_NONE, ABSENT, "it", NULL};
    if (et_child(t, resources, name, 1, &c->at)) return -1;
    if (c->at == ET_NONE) return 0;
    if ((rc = et_open(t, resources, name, &c->code)) < 0) return -1;
    c->is = PASSED_OVER;
    if (rc == ET_MISSING) return 0;
    c->is = UNCLEAR;
    if (rc != ET_FOUND) { c->why = "is a link that can't be followed"; return 0; }
    if (!strcmp(name, ASAR) && t->m[c->code].kind == MW_DIR) {
        /* spec: Electron passes over one that isn't an ASAR only with the fuse on, by 28.3.3 */
        if (only_asar == EP_FUSE_ON && at_least(version, "28.3.3")) c->is = PASSED_OVER;
        c->why = "is a folder, not an archive";
        return 0;
    }
    if (!strcmp(name, ASAR) ? t->m[c->code].kind != MW_ASAR || t->m[c->code].problem : t->m[c->code].kind != MW_DIR) {
        if (strcmp(name, ASAR)) c->is = PASSED_OVER;
        else c->why = "can't be read as an archive";
        return 0;
    }
    if (find_package(t, c->code, &k, &why)) return -1;
    c->what = "its package.json";
    if (!k && !why) c->is = PASSED_OVER;
    else if (!k) c->why = why;
    else if (k->state == ET_PKG_BAD || (k->state == ET_PKG_NOT_OBJECT && at_least(version, "45.0.0"))) c->is = PASSED_OVER;
    else if (k->state == ET_PKG_OBJECT) c->is = USABLE;
    else c->why = k->why ? k->why : "isn't a JSON object";
    return 0;
}

static int counts(const candidate *c) { return c->is == USABLE || c->is == UNCLEAR; }

static void unclear(ep_payload *p, const char *name, const candidate *c) {
    p->unsure = 1;
    snprintf(p->why, sizeof p->why, "It isn't certain that Electron loads %s: %s %s.", name, c->what, c->why);
}

/* A universal app's app.asar only loads the archive or folder for the Mac's processor beside it. */
static int beside(const et_tree *t, ep_payload *p) {
    static const char *const names[] = {"app-x64.asar", "app-x64"};
    size_t at[2], code[2];
    for (int i = 0; i < 2; i++) {
        int rc = et_open(t, p->resources, names[i], &code[i]);
        if (rc < 0 || et_child(t, p->resources, names[i], 0, &at[i])) return -1;
        if (rc != ET_FOUND || t->m[code[i]].kind != (i ? MW_DIR : MW_ASAR)) at[i] = ET_NONE;
    }
    if (at[0] == ET_NONE && at[1] == ET_NONE) return 0;
    if (at[0] != ET_NONE && at[1] != ET_NONE) {
        p->unsure = 1;
        snprintf(p->why, sizeof p->why, "There are both app-x64.asar and app-x64, and app.asar loads one of them.");
        p->chosen = p->code = ET_NONE;
        return 0;
    }
    p->universal = 1;
    p->chosen = at[at[0] == ET_NONE];
    p->code = code[at[0] == ET_NONE];
    return 0;
}

/* --- the main script, as Node finds it --- */

/* PATH below DIR with its dots taken out, or NULL with *OUT_OF 1 when it climbs above. */
static char *plain(const char *dir, const char *path, int *out_of) {
    size_t n = strlen(dir) + strlen(path) + 2, o = 0;
    char *in = malloc(n), *out = malloc(n);
    *out_of = 0;
    if (in && out) {
        snprintf(in, n, "%s/%s", dir, path);
        for (char *s = in; *s && !*out_of;) {
            size_t k = strcspn(s, "/");
            if (k == 2 && !memcmp(s, "..", 2)) {
                if (!o) *out_of = 1;
                while (o && out[--o] != '/') {}
            } else if (k && !(k == 1 && *s == '.')) {
                if (o) out[o++] = '/';
                memcpy(out + o, s, k);
                o += k;
            }
            s += k + (s[k] != 0);
        }
        out[o] = 0;
    }
    free(in);
    if (*out_of || !in) { free(out); return NULL; }
    return out;
}

typedef struct { const et_tree *t; ep_payload *p; } finder;

/* PATH and WITH as one file or, with a WITH of "" only, one folder. */
static int probe(finder *f, const char *path, const char *with, int *dir) {
    size_t n = strlen(path) + strlen(with) + 1, at;
    char *s = malloc(n);
    int rc;
    if (!s) return -1;
    snprintf(s, n, "%s%s", path, with);
    rc = et_open(f->t, f->p->code, s, &at);
    free(s);
    *dir = 0;
    if (rc != ET_FOUND) return rc < 0 ? -1 : rc == ET_MISSING ? EP_MISSING : rc == ET_OUTSIDE ? EP_OUTSIDE : EP_UNSURE;
    f->p->main = at;
    if (f->t->m[at].kind == MW_DIR || (f->t->m[at].kind == MW_ASAR && at == f->p->code)) { *dir = 1; return EP_MISSING; }
    return is_absent(&f->t->m[at]) ? EP_MISSING : EP_OK;
}

static int with_ending(finder *f, const char *path, const char *stem) {
    static const char *const endings[] = {".js", ".json", ".node"};
    int rc = EP_MISSING, dir;
    char end[16];
    for (int i = 0; i < 3 && rc == EP_MISSING; i++) {
        snprintf(end, sizeof end, "%s%s", stem, endings[i]);
        rc = probe(f, path, end, &dir);
    }
    return rc;
}

/* spec: Node's tryPackage. */
static int in_folder(finder *f, const char *path) {
    const et_package *k;
    const char *why;
    size_t at;
    int rc = et_open(f->t, f->p->code, path, &at), dir, out_of;
    if (rc < 0 || find_package(f->t, at, &k, &why)) return -1;
    if (why || (k && k->state == ET_PKG_UNKNOWN) || (k && k->main_kind == ET_MAIN_OTHER)) return EP_UNSURE;
    if (k && k->state == ET_PKG_BAD) return EP_MISSING;
    if (k && k->main_kind == ET_MAIN_TEXT) {
        char *main;
        if (k->main[0] == '/') return EP_OUTSIDE;
        main = plain(path, k->main, &out_of);
        if (!main) return out_of ? EP_OUTSIDE : -1;
        rc = probe(f, main, "", &dir);
        if (rc == EP_MISSING) rc = with_ending(f, main, "");
        if (rc == EP_MISSING && dir) rc = with_ending(f, main, "/index");
        free(main);
        if (rc != EP_MISSING) return rc;
    }
    return with_ending(f, path, *path ? "/index" : "index");
}

static int in_code(finder *f, const char *path, int folder_only) {
    int dir, rc = probe(f, path, "", &dir);
    if (rc == EP_OK && folder_only) return EP_MISSING;
    if (rc == EP_MISSING && !folder_only) rc = with_ending(f, path, "");
    return rc == EP_MISSING && dir ? in_folder(f, path) : rc;
}

static int ends(const char *s, const char *with) {
    size_t n = strlen(s), k = strlen(with);
    return n >= k && !strcmp(s + n - k, with);
}

static int find_main(const et_tree *t, const char *version, ep_payload *p) {
    finder f = {t, p};
    const et_package *k;
    const char *why, *main = "index.js", *root = t->m[p->code].path;
    char *path;
    int rc, out_of, dir;
    size_t n = strlen(root);
    if (find_package(t, p->code, &k, &why)) return -1;
    if (why || (k && k->state == ET_PKG_UNKNOWN)) {
        p->main_state = EP_UNSURE;
        snprintf(p->why, sizeof p->why, "The app's package.json %s.", why ? why : k->why);
        return 0;
    }
    if (k && k->main_kind == ET_MAIN_TEXT) main = k->main;
    if (k && k->main_kind == ET_MAIN_OTHER && (p->universal || !at_least(version, "45.0.0"))) {
        p->main_state = EP_UNSURE;
        snprintf(p->why, sizeof p->why, "The main script in package.json isn't text, and this Electron may not start with it.");
        return 0;
    }
    p->module = ends(main, ".mjs") || (k && k->module && !ends(main, ".cjs"));
    if (!(path = plain("", main, &out_of)) && !out_of) return -1;
    if (!path) rc = EP_OUTSIDE;
    else if (p->module) rc = probe(&f, path, "", &dir);
    else if (p->universal) rc = in_folder(&f, "");
    else rc = in_code(&f, path, !*path || ends(main, "/") || ends(main, "/.") || ends(main, "/.."));
    free(path);
    if (rc < 0) return -1;
    if (rc == EP_OK && (strncmp(t->m[p->main].path, root, n) || t->m[p->main].path[n] != '/')) rc = EP_OUTSIDE;
    p->main_state = (ep_main)rc;
    if (rc == EP_OK) { p->main_path = t->m[p->main].path + n + 1; return 0; }
    p->main = ET_NONE;
    snprintf(p->why, sizeof p->why, rc == EP_MISSING ? "The app starts with %.300s, which isn't there."
             : rc == EP_OUTSIDE ? "The app starts with %.300s, which is outside the app's own code."
             : "The app starts with %.300s, and a link or a file on the way to it can't be read.", main);
    return 0;
}

/* --- which --- */

int ep_choose(const et_tree *t, const char *version, ep_fuse only_asar, ep_payload *p) {
    candidate app, packed;
    const candidate *first, *second, *c;
    int known = *version && (at_least(version, "15.0.0") || !at_least(version, "14.2.10-0")), rc;
    memset(p, 0, sizeof *p);
    p->resources = p->root = p->chosen = p->code = p->main = ET_NONE;
    if ((rc = et_open(t, 0, "Contents/Resources", &p->resources)) < 0) return -1;
    if (rc != ET_FOUND) { p->resources = ET_NONE; return 0; }
    if (judge(t, p->resources, APP, version, only_asar, &app) || judge(t, p->resources, ASAR, version, only_asar, &packed))
        return -1;
    if (only_asar == EP_FUSE_ON && app.is != ABSENT) app.is = PASSED_OVER;
    if (counts(&app) && counts(&packed) && (!known || only_asar == EP_FUSE_UNKNOWN)) {
        p->unsure = 1;
        if (*version && !known)
            snprintf(p->why, sizeof p->why, "There are both app and app.asar, and it isn't known which one Electron %s loads.", version);
        else
            snprintf(p->why, sizeof p->why, "There are both app and app.asar, and which one loads depends on Electron's %s known.",
                     known ? "fuses, which aren't" : "version, which isn't");
        return 0;
    }
    first = at_least(version, "15.0.0") ? &packed : &app;
    second = first == &app ? &packed : &app;
    c = counts(first) ? first : second;
    if (!counts(c)) return 0;
    if (c->is == UNCLEAR) { unclear(p, c == &app ? APP : ASAR, c); return 0; }
    p->root = p->chosen = c->at;
    p->code = c->code;
    if (c == &packed && beside(t, p)) return -1;
    return p->chosen == ET_NONE ? 0 : find_main(t, version, p);
}
