#include "electron/javascript.h"

#include <stdlib.h>
#include <string.h>

static int ends(const char *path, const char *suffix) {
    size_t n = strlen(path), k = strlen(suffix);
    return n > k && !strcmp(path + n - k, suffix);
}

static int under_code(const et_tree *t, size_t at, size_t code) {
    for (size_t steps = 0; at != ET_NONE && steps < t->n; steps++) {
        if (at == code) return 1;
        at = t->m[at].parent;
    }
    return 0;
}

/* Cache the reader's package.json lookup so sources in one scope share it. */
#define EJ_UNCHECKED (ET_NONE - 1)
#define EJ_UNRESOLVED (ET_NONE - 2)

static int package_at(const et_tree *t, size_t dir, size_t *packages) {
    size_t at;
    int rc;
    if (packages[dir] != EJ_UNCHECKED) return 0;
    rc = et_open(t, dir, "package.json", &at);
    if (rc < 0) return -1;
    packages[dir] = rc == ET_FOUND ? at : rc == ET_MISSING ? ET_NONE : EJ_UNRESOLVED;
    return 0;
}

/* Use the nearest resolved package.json as the mode hint for .js and extensionless seeds. */
static int mode_of(const et_tree *t, size_t member, size_t code, size_t *packages,
                   ej_mode *mode, const char **why) {
    const et_member *m = &t->m[member];
    if (ends(m->path, ".mjs")) { *mode = EJ_MODULE; return 0; }
    if (ends(m->path, ".cjs")) { *mode = EJ_SCRIPT; return 0; }
    for (size_t dir = m->parent, steps = 0; dir != ET_NONE && steps < t->n; dir = t->m[dir].parent, steps++) {
        size_t at;
        const et_member *k;
        if (package_at(t, dir, packages)) return -1;
        at = packages[dir];
        if (at == EJ_UNRESOLVED) {
            *why = "The package.json cannot be opened.";
            *mode = EJ_UNKNOWN;
            return 0;
        }
        if (at != ET_NONE) {
            k = &t->m[at];
            if (!k->package || k->package->state != ET_PKG_OBJECT) {
                *why = k->package && k->package->why ? k->package->why :
                       k->problem ? k->problem : "The package.json does not establish a JavaScript mode.";
                *mode = EJ_UNKNOWN;
                return 0;
            }
            *mode = k->package->state == ET_PKG_OBJECT && k->package->module ? EJ_MODULE : EJ_SCRIPT;
            return 0;
        }
        if (dir == code) break;
    }
    *mode = EJ_SCRIPT;
    return 0;
}

void ej_free(ej_inventory *v) {
    for (size_t i = 0; i < v->n; i++) {
        free(v->source[i].path);
        free(v->source[i].why);
    }
    free(v->source);
    memset(v, 0, sizeof *v);
}

static int append(ej_inventory *v, size_t member, const char *path, const et_member *m,
                  ej_mode mode, unsigned origin, ej_state state, const char *why) {
    ej_source *s = realloc(v->source, (v->n + 1) * sizeof *s);
    if (!s) return -1;
    v->source = s;
    s = &v->source[v->n];
    memset(s, 0, sizeof *s);
    s->member = member;
    s->mode = mode;
    s->origin = origin;
    s->state = state;
    if (m) { s->size = m->size; memcpy(s->sha256, m->sha256, sizeof s->sha256); }
    s->path = path ? strdup(path) : NULL;
    s->why = strdup(why);
    if ((path && !s->path) || !s->why) {
        free(s->path); free(s->why);
        return -1;
    }
    v->n++;
    return 0;
}

int ej_collect(const et_tree *t, const ep_payload *p, ej_inventory *out) {
    size_t *packages;
    memset(out, 0, sizeof *out);
    out->graph_incomplete = 1;
    if (p->code == ET_NONE || p->code >= t->n) return 0;
    if (!(packages = malloc(t->n * sizeof *packages))) return -1;
    for (size_t i = 0; i < t->n; i++) packages[i] = EJ_UNCHECKED;
    for (size_t i = 0; i < t->n; i++) {
        const et_member *m = &t->m[i];
        unsigned origin = 0;
        ej_mode mode;
        ej_state state;
        const char *why, *mode_why = NULL;
        if (i == p->code || m->kind == MW_DIR || m->removed || m->twin != ET_NONE || !under_code(t, i, p->code))
            continue;
        if (ends(m->path, ".js") || ends(m->path, ".mjs") || ends(m->path, ".cjs")) origin |= EJ_ORIGIN_EXTENSION;
        if (m->node_shebang || (m->js && !origin)) origin |= EJ_ORIGIN_SHEBANG;
        if (i == p->main && p->main_state == EP_OK) origin |= EJ_ORIGIN_MAIN;
        if (!origin) continue;
        if (mode_of(t, i, p->code, packages, &mode, &mode_why)) goto oom;
        state = mode == EJ_UNKNOWN ? EJ_UNKNOWN_MODE : EJ_UNREADABLE;
        why = mode == EJ_UNKNOWN ? mode_why :
              m->problem ? m->problem : "Source bytes have not been read.";
        if (append(out, i, m->path, m, mode, origin, state, why)) goto oom;
    }
    if (p->main == ET_NONE && p->main_state != EP_OK) {
        const char *path = p->main_attempt;
        const char *why = p->main_state == EP_MISSING ? "The requested main is missing." :
                          p->main_state == EP_OUTSIDE ? "The requested main is outside the payload." :
                          "The requested main cannot be resolved.";
        if (append(out, ET_NONE, path, NULL, EJ_UNKNOWN, EJ_ORIGIN_MAIN, EJ_UNREADABLE,
                   *p->why ? p->why : why)) goto oom;
    }
    free(packages);
    return 0;
oom:
    free(packages);
    ej_free(out);
    return -1;
}
