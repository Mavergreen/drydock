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
#include <strings.h>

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

typedef struct { char **v; size_t n, cap; int oom; } names;

typedef struct { const vd_inventory *inv; const vd_lookup *l; edges *x; size_t root; const char *root_name; names *leaf; }
    graph_ctx;

/* An edge for each load found. A load from outside the runtime that the graph cannot place (not found, and not a
 * system library or outside the input) adds its install name's last component to LEAF: whatever it could name ends
 * at a file of that name, or at a link of it. */
static void row_cb(const mld_row *r, void *ctx) {
    graph_ctx *g = ctx;
    size_t lm = VD_NONE, tm = VD_NONE;
    int folded;
    if (r->depth <= 0) return;
    if (!strcmp(r->loader, g->root_name)) lm = g->root;
    else if (!vd_lookup_seen(g->l, r->loader, &lm, &folded)) lm = VD_NONE;
    if (!strcmp(r->status, "floor") || !strcmp(r->status, "outside")) return;
    if (!strcmp(r->status, "found") && r->path[0] == '/' && vd_lookup_seen(g->l, r->path, &tm, &folded) &&
        lm != VD_NONE && tm != VD_NONE) {
        add_edge(g->x, lm, tm);
        return;
    }
    if ((lm != VD_NONE && g->inv->m[lm].electron) || mld_is_system(r->install_name)) return;
    const char *b = strrchr(r->install_name, '/');
    names *nm = g->leaf;
    if (nm->oom) return;
    if (nm->n == nm->cap) {
        size_t cap = nm->cap ? 2 * nm->cap : 16;
        char **nv = realloc(nm->v, cap * sizeof *nv);
        if (!nv) { nm->oom = 1; return; }
        nm->v = nv;
        nm->cap = cap;
    }
    if (!(nm->v[nm->n] = strdup(b ? b + 1 : r->install_name))) { nm->oom = 1; return; }
    nm->n++;
}

/* The name of ADDRESS: what follows its last '/' or '!'. */
static const char *leaf_of(const char *address) {
    const char *b = address;
    for (const char *p = address; *p; p++)
        if (*p == '/' || *p == '!') b = p + 1;
    return b;
}

/* PIN each member of B a load in LEAF could name: an image of that name, and the image a link of that name ends at;
 * *blind when such a link's end cannot be placed. 0, or 4. */
static int pin_leaves(const vd_ctx *c, const char *b, size_t bl, vd_lookup *l, const names *leaf, char *pin, int *blind) {
    const vd_inventory *inv = c->inv;
    for (size_t i = 0; i < inv->n; i++) {
        const vd_member *m = &inv->m[i];
        if (strncmp(m->address, b, bl) || m->address[bl] != '/') continue;
        const char *nm = leaf_of(m->address);
        size_t k = 0;
        while (k < leaf->n && strcasecmp(leaf->v[k], nm)) k++;
        if (k == leaf->n) continue;
        if (m->kind != MW_LINK) { pin[i] = 1; continue; }
        char *name = vd_lookup_name(l, i), *file = NULL;
        size_t tm = VD_NONE;
        int folded;
        if (!name) { *blind = 1; continue; }
        int r = vd_lookup_fn(l, name, &file);
        if (r < 0) { free(name); return 4; }
        if (vd_lookup_seen(l, name, &tm, &folded) && tm != VD_NONE) pin[tm] = 1;
        else *blind = 1;
        free(file);
        free(name);
    }
    return 0;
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

/* Whether member M, outside the runtime, is a file dyld could load whose bytes the walk left unread: not a link, and
 * not an ASAR's unpacked entry the input lacks or holds at its own address. */
static int unread_file(const vd_member *m) {
    return m->problem && m->kind != MW_LINK && !m->electron && !vd_bundle_out_of_scope(m->address) &&
           strcmp(m->problem, "unpacked file missing") && strcmp(m->problem, "unpacked file not reachable");
}

/* Every image of B, the runtime's among them, resolved into X: an executable as itself, any other image with
 * @executable_path B's main executable's (unknown without one). *blind as row_cb says, for a root outside the
 * runtime whose graph cannot be read, or for a member of B the walk left unread. 0, or 4. */
static int resolve_app(vd_ctx *c, const char *b, size_t bl, edges *x, char *pin, int *blind) {
    const vd_inventory *inv = c->inv;
    vd_lookup *l = NULL;
    vd_resolve env;
    if (vd_lookup_new(inv, &l) != 0) return 4;
    vd_lookup_graph(l);
    size_t mx = vd_bundle_main(c, b, bl);
    names leaf = { NULL, 0, 0, 0 };
    int rc = vd_resolve_open(c, &env);
    for (size_t i = 0; i < inv->n && !rc; i++) {
        const vd_member *m = &inv->m[i];
        if (strncmp(m->address, b, bl) || m->address[bl] != '/') continue;
        if (unread_file(m)) *blind = 1;
        if (!graph_image(m)) continue;
        char *name = vd_lookup_name(l, i), *exec_name = NULL;
        mld_opts o;
        int mode = m->filetype == MH_EXECUTE_ ? MLD_EXEC_SELF : mx != VD_NONE ? MLD_EXEC_FILE : MLD_EXEC_UNKNOWN;
        if (!name || vd_resolve_opts(c, &env, l, mode, mx, &exec_name, &o)) { free(name); rc = 4; break; }
        graph_ctx g = { inv, l, x, i, name, &leaf };
        vd_quiet k;
        vd_lookup_top(l, i, 0);
        vd_quiet_begin(&k);
        if (mld_resolve_opts(name, c->floor, &o, row_cb, &g) != 0 && !m->electron) *blind = 1;
        vd_quiet_end(&k);
        free(name);
        free(exec_name);
        if (x->oom || leaf.oom) rc = 4;
    }
    if (!rc) rc = pin_leaves(c, b, bl, l, &leaf, pin, blind);
    for (size_t k = 0; k < leaf.n; k++) free(leaf.v[k]);
    free(leaf.v);
    if (env.rootdir) vd_resolve_close(&env);
    vd_lookup_free(l);
    return rc;
}

/* B's runtime-only images in DEP, the rest of its images and what they reach in KEPT, each image in PIN among the
 * rest. 0, or 4. */
static int dependents(const vd_ctx *c, const char *b, size_t bl, const edges *x, const char *pin, char *dep, char *kept) {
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
    for (size_t i = 0; i < n && !rc; i++) seed[i] = in_app[i] && (!from_rt[i] || pin[i]);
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
            if (!seed[s] || pin[s]) continue;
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
    char *pin = calloc(n ? n : 1, 1);
    if (!done || !dep || !kept || !pin) rc = 4;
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
        int blind = 0;
        memset(pin, 0, n);
        rc = x.oom ? 4 : resolve_app(c, b, bl, &x, pin, &blind);
        if (!rc) rc = dependents(c, b, bl, &x, pin, dep, kept);
        if (!rc && !blind) rc = cite(c, b, bl, dep, kept);
        free(x.e);
    }
    free(done); free(dep); free(kept); free(pin);
    return rc;
}
