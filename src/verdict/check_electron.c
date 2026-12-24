/* check_electron.c -- one cause, one blocker: an image the unconverted Electron runtime alone loads.
 *
 * In an Electron app B, the images reachable in the load graph only through the runtime (Electron Framework.framework
 * and the Helper apps, vd_member.electron) would not be loaded at all once B is converted, so what blocks them is the
 * electron blocker at B: each of their blockers becomes speculative, citing it. The graph is every image of B,
 * resolved (vd_lookup_graph reads an image staging could not lower by its load commands, so a refused one is a root
 * too), plus every load the loads check found. An image any image outside that set reaches, without passing through the
 * runtime, is judged as usual. So is every member of a framework one of them lives in, unless such an image reaches
 * it: that framework's helpers (Squirrel's ShipIt) go with it. */
/* platform: strndup under -std=c99: _XOPEN_SOURCE on glibc, _DARWIN_C_SOURCE keeps the rest visible on a Mac */
#define _XOPEN_SOURCE 700
#define _DARWIN_C_SOURCE
#include <stdlib.h>
#include <string.h>

#include "checks.h"
#include "lookup.h"

#define MH_EXECUTE_ 0x2u

typedef struct { size_t from, to; } edge;
typedef struct { edge *e; size_t n, cap; int oom; } edges;

static void add_edge(edges *x, size_t from, size_t to) {
    if (x->oom) return;
    if (x->n == x->cap) {
        size_t cap = x->cap ? 2 * x->cap : 64;
        edge *ne = realloc(x->e, cap * sizeof *ne);
        if (!ne) { x->oom = 1; return; }
        x->e = ne;
        x->cap = cap;
    }
    x->e[x->n].from = from;
    x->e[x->n++].to = to;
}

typedef struct { const vd_lookup *l; edges *x; size_t root; const char *root_name; } graph_ctx;

static void row_cb(const mld_row *r, void *ctx) {
    graph_ctx *g = ctx;
    size_t lm = VD_NONE, tm = VD_NONE;
    int folded;
    if (r->depth <= 0 || strcmp(r->status, "found") || r->path[0] != '/') return;
    if (!strcmp(r->loader, g->root_name)) lm = g->root;
    else if (!vd_lookup_seen(g->l, r->loader, &lm, &folded)) return;
    if (!vd_lookup_seen(g->l, r->path, &tm, &folded) || lm == VD_NONE || tm == VD_NONE) return;
    add_edge(g->x, lm, tm);
}

/* The length of ADDRESS's innermost "*.framework/" directory below B (length BL), its '/' included; 0 for none. */
static size_t framework_dir(const char *address, size_t bl) {
    size_t best = 0;
    for (const char *p = address + bl; (p = strstr(p, ".framework/")) != NULL; p++)
        best = (size_t)(p - address) + sizeof ".framework/" - 1;
    return best;
}

/* Whether ADDRESS is member MI's own address, or one of its slices'. */
static int at_member(const char *address, const char *member) {
    size_t l = strlen(member);
    return !strncmp(address, member, l) && (!address[l] || address[l] == '!');
}

/* Whether member M is an image the load graph can read: staged, or with a graph copy of its load commands. */
static int graph_image(const vd_member *m) {
    if (m->problem || (m->kind != MW_MACHO && m->kind != MW_FAT) || m->in_ar || vd_bundle_out_of_scope(m->address))
        return 0;
    if (m->filetype == 0x1 || m->filetype == 0xa || m->filetype == 0xb) return 0;
    return m->staged || m->img[0].graph_copy;
}

/* Every image of B, the runtime's among them, resolved into X: an executable as itself, any other image with
 * @executable_path unknown. 0, or 4. */
static int resolve_app(vd_ctx *c, const char *b, size_t bl, edges *x) {
    const vd_inventory *inv = c->inv;
    vd_lookup *l = NULL;
    vd_resolve env;
    if (vd_lookup_new(inv, &l) != 0) return 4;
    vd_lookup_graph(l);
    int rc = vd_resolve_open(c, &env);
    for (size_t i = 0; i < inv->n && !rc; i++) {
        const vd_member *m = &inv->m[i];
        if (!graph_image(m) || strncmp(m->address, b, bl) || m->address[bl] != '/') continue;
        char *name = vd_lookup_name(l, i), *exec_name = NULL;
        mld_opts o;
        int mode = m->filetype == MH_EXECUTE_ ? MLD_EXEC_SELF : MLD_EXEC_UNKNOWN;
        if (!name || vd_resolve_opts(c, &env, l, mode, VD_NONE, &exec_name, &o)) { free(name); rc = 4; break; }
        graph_ctx g = { l, x, i, name };
        vd_quiet k;
        vd_lookup_top(l, i, 0);
        vd_quiet_begin(&k);
        (void)mld_resolve_opts(name, c->floor, &o, row_cb, &g);   /* a graph it cannot read adds no edge */
        vd_quiet_end(&k);
        free(name);
        free(exec_name);
        if (x->oom) rc = 4;
    }
    if (env.rootdir) vd_resolve_close(&env);
    vd_lookup_free(l);
    return rc;
}

/* B's runtime-only images in DEP, the rest of its images and what they reach in KEPT. 0, or 4. */
static int dependents(const vd_ctx *c, const char *b, size_t bl, const edges *x, char *dep, char *kept) {
    const vd_inventory *inv = c->inv;
    size_t n = inv->n;
    char *in_app = calloc(n ? n : 1, 1), *seed = calloc(n ? n : 1, 1), *from_rt = calloc(n ? n : 1, 1);
    size_t *stack = malloc((n ? n : 1) * sizeof *stack);
    int rc = in_app && seed && from_rt && stack ? 0 : 4;
    for (size_t i = 0; i < n && !rc; i++) {
        const vd_member *m = &inv->m[i];
        in_app[i] = vd_is_image(m) && !strncmp(m->address, b, bl) && m->address[bl] == '/';
    }
    /* what the runtime reaches, through anything */
    size_t sp = 0;
    for (size_t i = 0; i < n && !rc; i++)
        if (inv->m[i].electron == bl && !strncmp(inv->m[i].address, b, bl)) { from_rt[i] = 1; stack[sp++] = i; }
    while (sp && !rc) {
        size_t v = stack[--sp];
        for (size_t k = 0; k < x->n; k++)
            if (x->e[k].from == v && !from_rt[x->e[k].to]) { from_rt[x->e[k].to] = 1; stack[sp++] = x->e[k].to; }
    }
    for (size_t i = 0; i < n && !rc; i++) seed[i] = in_app[i] && !from_rt[i];
    for (int changed = 1; changed && !rc;) {
        changed = 0;
        memset(kept, 0, n);
        sp = 0;
        for (size_t i = 0; i < n; i++)
            if (seed[i]) { kept[i] = 1; stack[sp++] = i; }
        while (sp) {
            size_t v = stack[--sp];
            for (size_t k = 0; k < x->n; k++) {
                size_t t = x->e[k].to;
                if (x->e[k].from == v && !kept[t] && !inv->m[t].electron) { kept[t] = 1; stack[sp++] = t; }
            }
        }
        for (size_t i = 0; i < n; i++) dep[i] = in_app[i] && from_rt[i] && !kept[i];
        /* a seed inside a dependent's framework goes with it */
        for (size_t s = 0; s < n; s++) {
            if (!seed[s]) continue;
            for (size_t d = 0; d < n && seed[s]; d++) {
                size_t fl = dep[d] ? framework_dir(inv->m[d].address, bl) : 0;
                if (fl && !strncmp(inv->m[s].address, inv->m[d].address, fl)) { seed[s] = 0; changed = 1; }
            }
        }
    }
    free(in_app); free(seed); free(from_rt); free(stack);
    return rc;
}

/* Each blocker at a dependent, or in its framework and at no kept image, made speculative, citing B. 0, or 4. */
static int cite(vd_ctx *c, const char *b, size_t bl, const char *dep, const char *kept) {
    const vd_inventory *inv = c->inv;
    char *bundle = strndup(b, bl);
    if (!bundle) return 4;
    int rc = 0;
    for (size_t i = 0; i < vd_findings_n(c->fs) && !rc; i++) {
        vd_finding *f = vd_finding_edit(c->fs, i);
        if (f->severity != VD_BLOCKER || !strcmp(f->check, "electron") || strncmp(f->address, b, bl) || f->address[bl] != '/')
            continue;
        int is_dep = 0, is_kept = 0;
        for (size_t d = 0; d < inv->n; d++) {
            if (kept[d] && at_member(f->address, inv->m[d].address)) is_kept = 1;
            if (!dep[d]) continue;
            size_t fl = framework_dir(inv->m[d].address, bl);
            if (at_member(f->address, inv->m[d].address) || (fl && !strncmp(f->address, inv->m[d].address, fl))) is_dep = 1;
        }
        if (!is_dep || is_kept) continue;
        f->severity = VD_SPECULATIVE;
        if (vd_ev_str(f, "electron_finding_at", bundle)) rc = 4;
    }
    free(bundle);
    return rc;
}

int vd_check_electron(vd_ctx *c) {
    const vd_inventory *inv = c->inv;
    size_t n = inv->n;
    int rc = 0;
    char *done = calloc(n ? n : 1, 1), *dep = calloc(n ? n : 1, 1), *kept = calloc(n ? n : 1, 1);
    if (!done || !dep || !kept) rc = 4;
    for (size_t i = 0; i < n && !rc; i++) {
        size_t bl = inv->m[i].electron;
        if (!bl || done[i]) continue;
        const char *b = inv->m[i].address;
        for (size_t j = i; j < n; j++)
            if (inv->m[j].electron == bl && !strncmp(inv->m[j].address, b, bl)) done[j] = 1;
        edges x = { NULL, 0, 0, 0 };
        for (size_t k = 0; k < c->deps.n; k++)
            if (!strcmp(c->deps.d[k].status, "found") && c->deps.d[k].target != VD_NONE)
                add_edge(&x, c->deps.d[k].loader, c->deps.d[k].target);
        rc = x.oom ? 4 : resolve_app(c, b, bl, &x);
        if (!rc) rc = dependents(c, b, bl, &x, dep, kept);
        if (!rc) rc = cite(c, b, bl, dep, kept);
        free(x.e);
    }
    free(done); free(dep); free(kept);
    return rc;
}
