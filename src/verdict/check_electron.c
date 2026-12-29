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
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "checks.h"
#include "lookup.h"

#define MH_EXECUTE_ 0x2u
#define LC_LOADFVMLIB_ 0x6u
#define LC_ID_DYLIB_ 0xdu
#define LC_PREBOUND_DYLIB_ 0x10u
#define LC_LAZY_LOAD_DYLIB_ 0x20u
#define LC_DYLD_ENVIRONMENT_ 0x27u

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

/* Why demotion is off in a bundle, the first reason found, and the member it was found at. */
typedef struct { const char *why; size_t at; } blind_t;
static void blind(blind_t *bd, const char *why, size_t at) {
    if (!bd->why) { bd->why = why; bd->at = at; }
}

/* INSTALL's last component, into NM. */
static void add_leaf(names *nm, const char *install) {
    const char *b = strrchr(install, '/');
    if (nm->oom) return;
    if (nm->n == nm->cap) {
        size_t cap = nm->cap ? 2 * nm->cap : 16;
        char **nv = realloc(nm->v, cap * sizeof *nv);
        if (!nv) { nm->oom = 1; return; }
        nm->v = nv;
        nm->cap = cap;
    }
    if (!(nm->v[nm->n] = strdup(b ? b + 1 : install))) { nm->oom = 1; return; }
    nm->n++;
}

/* Whether S holds a byte outside ASCII: the lookup and the pins fold ASCII case alone. */
static int non_ascii(const char *s) {
    for (; *s; s++)
        if ((unsigned char)*s >= 0x80) return 1;
    return 0;
}

typedef struct {
    const vd_inventory *inv; const vd_lookup *l; edges *x; size_t root; const char *root_name; names *leaf; blind_t *bd;
} graph_ctx;

/* An edge for each load found. A load from outside the runtime that the graph cannot place (not found, or outside
 * the input, which a path that leaves it and comes back can be, and not a system library) adds its install name's
 * last component to LEAF: whatever it could name ends at a file of that name, or at a link of it. BD when that
 * component holds a byte outside ASCII. */
static void row_cb(const mld_row *r, void *ctx) {
    graph_ctx *g = ctx;
    size_t lm = VD_NONE, tm = VD_NONE;
    int folded;
    if (r->depth <= 0) return;
    if (!strcmp(r->loader, g->root_name)) lm = g->root;
    else if (!vd_lookup_seen(g->l, r->loader, &lm, &folded)) lm = VD_NONE;
    if (!strcmp(r->status, "floor")) return;
    if (!strcmp(r->status, "found") && r->path[0] == '/' && vd_lookup_seen(g->l, r->path, &tm, &folded) &&
        lm != VD_NONE && tm != VD_NONE) {
        add_edge(g->x, lm, tm);
        return;
    }
    if ((lm != VD_NONE && g->inv->m[lm].electron) || mld_is_system(r->install_name)) return;
    add_leaf(g->leaf, r->install_name);
    if (!g->leaf->oom && non_ascii(g->leaf->v[g->leaf->n - 1])) blind(g->bd, "a load the graph cannot place names a file with a non-ASCII byte, which case folding does not cover", g->root);
}

static uint32_t le32_at(const uint8_t *p) {
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

/* The lc_str at offset 8 of the load command P, SIZE bytes, or NULL when it does not end within it. */
static const char *lc_name(const uint8_t *p, uint32_t size) {
    uint32_t o = size >= 12 ? le32_at(p + 8) : 0;
    if (o < 12 || o >= size || !memchr(p + o, 0, size - o)) return NULL;
    return (const char *)p + o;
}

/* Image M's load commands as the graph reads them (its staged x86_64 image, or its graph copy): *id its
 * LC_ID_DYLIB's name, malloc'd (NULL for none), and into LEAF, when not NULL, what each load command the graph does
 * not follow names (LC_LAZY_LOAD_DYLIB, LC_PREBOUND_DYLIB, LC_LOADFVMLIB), a system name aside; *env 1 when it
 * has an LC_DYLD_ENVIRONMENT, which can move where its loads resolve. 0, 1 when they cannot be read, or 4. */
static int scan_lcs(const vd_member *m, char **id, names *leaf, int *env) {
    const char *f = m->staged ? m->staged : m->img[0].graph_copy;
    uint8_t h[32], *buf = NULL;
    FILE *fp = f ? fopen(f, "rb") : NULL;
    int rc = 1;
    *id = NULL;
    *env = 0;
    if (!fp) return 1;
    if (fread(h, 1, sizeof h, fp) == sizeof h && le32_at(h) == 0xfeedfacfu) {
        uint32_t ncmds = le32_at(h + 16), sz = le32_at(h + 20), off = 0;
        if (!(buf = malloc(sz ? sz : 1))) rc = 4;
        else if (fread(buf, 1, sz, fp) == sz) rc = 0;
        for (uint32_t i = 0; i < ncmds && !rc; i++) {
            if (sz - off < 8) { rc = 1; break; }
            uint32_t cmd = le32_at(buf + off), cs = le32_at(buf + off + 4);
            if (cs < 8 || cs > sz - off) { rc = 1; break; }
            if (cmd == LC_DYLD_ENVIRONMENT_) *env = 1;
            if (cmd == LC_ID_DYLIB_ || cmd == LC_LAZY_LOAD_DYLIB_ || cmd == LC_PREBOUND_DYLIB_ || cmd == LC_LOADFVMLIB_) {
                const char *s = lc_name(buf + off, cs);
                if (!s) rc = 1;
                else if (cmd == LC_ID_DYLIB_) { if (!*id && !(*id = strdup(s))) rc = 4; }
                else if (leaf && !mld_is_system(s)) { add_leaf(leaf, s); if (leaf->oom) rc = 4; }
            }
            off += cs;
        }
    }
    fclose(fp);
    free(buf);
    if (rc) { free(*id); *id = NULL; }
    return rc;
}

/* The name of ADDRESS: what follows its last '/' or '!'. */
static const char *leaf_of(const char *address) {
    const char *b = address;
    for (const char *p = address; *p; p++)
        if (*p == '/' || *p == '!') b = p + 1;
    return b;
}

/* Whether M is a zip or static archive below B (length BL), or inside one: dyld never loads from them. */
static int in_archive_below(const vd_inventory *inv, const vd_member *m, size_t bl) {
    if (m->kind == MW_ZIP || m->kind == MW_AR || m->in_ar) return 1;
    for (size_t p = m->parent; p != VD_NONE; p = inv->m[p].parent)
        if (strlen(inv->m[p].address) > bl && (inv->m[p].kind == MW_ZIP || inv->m[p].kind == MW_AR))
            return 1;
    return 0;
}

/* PIN each member of B a load in LEAF could name: an image of that name, and the image a link of that name ends at;
 * BD when such a link's end cannot be placed. 0, or 4. */
static int pin_leaves(const vd_ctx *c, const char *b, size_t bl, vd_lookup *l, const names *leaf, char *pin, blind_t *bd) {
    const vd_inventory *inv = c->inv;
    for (size_t i = 0; i < inv->n; i++) {
        const vd_member *m = &inv->m[i];
        if (strncmp(m->address, b, bl) || m->address[bl] != '/' || in_archive_below(inv, m, bl)) continue;
        const char *nm = leaf_of(m->address);
        size_t k = 0;
        while (k < leaf->n && strcasecmp(leaf->v[k], nm)) k++;
        if (k == leaf->n) continue;
        if (m->kind != MW_LINK) { pin[i] = 1; continue; }
        char *name = vd_lookup_name(l, i), *file = NULL;
        size_t tm = VD_NONE;
        int folded;
        if (!name) { blind(bd, "a link a load could name cannot be placed", i); continue; }
        int r = vd_lookup_fn(l, name, &file);
        if (r < 0) { free(file); free(name); return 4; }
        if (vd_lookup_seen(l, name, &tm, &folded) && tm != VD_NONE) pin[tm] = 1;
        else blind(bd, "a link a load could name cannot be placed", i);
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

/* Whether member M, outside the runtime, is a file dyld could load whose bytes the walk left unread: not a link, not
 * a zip or static archive inside B (or anything inside one), and not an ASAR's unpacked entry the input lacks or holds
 * at its own address. */
static int unread_file(const vd_inventory *inv, const vd_member *m, size_t bl) {
    return m->problem && m->kind != MW_LINK && !m->electron && !vd_bundle_out_of_scope(m->address) &&
           !in_archive_below(inv, m, bl) &&
           strcmp(m->problem, "unpacked file missing") && strcmp(m->problem, "unpacked file not reachable");
}

/* Whether member M of B, outside the runtime, is an image the graph cannot read all of: one whose x86_64 load
 * commands staging could not read, or the x86_64h slice of one, which dyld picks on a Haswell Mac. */
static const char *ungraphed(const vd_inventory *inv, const vd_member *m) {
    if (vd_is_image(m) && m->img[0].unread_check && !m->img[0].graph_copy)
        return "an image's load commands cannot be read";
    if (m->kind == MW_SLICE && m->x86_64h && m->parent != VD_NONE && vd_is_image(&inv->m[m->parent]))
        return "an image has an x86_64h slice, whose loads are not graphed";
    return NULL;
}

/* Pins each image of B outside the runtime whose install id another image of the input has too, or that is a path
 * (a system library's, or a name the graph keys an image without one by), and each without an id when any image's
 * id is a path outside the system: the graph keeps one image of each id, so a load of the other gives no edge. Into LEAF, what the load commands of each image of B outside the runtime that the
 * graph does not follow name. BD when such an image's load commands cannot be read, or when it is an executable with
 * an LC_DYLD_ENVIRONMENT. 0, or 4. */
static int pin_ids(const vd_ctx *c, const char *b, size_t bl, names *leaf, char *pin, blind_t *bd) {
    const vd_inventory *inv = c->inv;
    char **ids = calloc(inv->n ? inv->n : 1, sizeof *ids);
    int rc = ids ? 0 : 4;
    for (size_t i = 0; i < inv->n && !rc; i++) {
        const vd_member *m = &inv->m[i];
        int ours = !strncmp(m->address, b, bl) && m->address[bl] == '/' && !m->electron && !in_archive_below(inv, m, bl);
        if (!graph_image(m)) continue;
        size_t n0 = leaf->n;
        int env, r = scan_lcs(m, &ids[i], ours ? leaf : NULL, &env);
        for (size_t k = n0; k < leaf->n && !r; k++)
            if (non_ascii(leaf->v[k])) blind(bd, "a load the graph cannot place names a file with a non-ASCII byte, which case folding does not cover", i);
        if (r == 4) rc = 4;
        else if (r && ours) blind(bd, "an image's load commands cannot be read", i);
        else if (env && ours && m->filetype == MH_EXECUTE_)
            blind(bd, "an executable has an LC_DYLD_ENVIRONMENT, which the graph does not model", i);
    }
    /* an image without an id is keyed by the name it was asked for, which no id reaches unless it is a path */
    int path_id = 0;
    for (size_t j = 0; j < inv->n && !rc; j++)
        if (ids[j] && ids[j][0] == '/' && !mld_is_system(ids[j])) path_id = 1;
    for (size_t i = 0; i < inv->n && !rc; i++) {
        const vd_member *m = &inv->m[i];
        if (m->electron || strncmp(m->address, b, bl) || m->address[bl] != '/' || in_archive_below(inv, m, bl)) continue;
        if (!ids[i] && path_id && graph_image(m)) pin[i] = 1;
        if (!ids[i]) continue;
        if (ids[i][0] == '/') pin[i] = 1;
        for (size_t j = 0; j < inv->n && !pin[i]; j++)
            if (j != i && ids[j] && !strcmp(ids[i], ids[j])) pin[i] = 1;
    }
    for (size_t i = 0; ids && i < inv->n; i++) free(ids[i]);
    free(ids);
    return rc;
}

/* Every image of B, the runtime's among them, resolved into X: an executable as itself, any other image with
 * @executable_path B's main executable's (unknown without one). BD as row_cb says, for a root outside the runtime
 * whose graph cannot be read, for an image of B the graph cannot read all of, or for a member of B the walk left
 * unread. 0, or 4. */
static int resolve_app(vd_ctx *c, const char *b, size_t bl, edges *x, char *pin, blind_t *bd) {
    const vd_inventory *inv = c->inv;
    vd_lookup *l = NULL;
    vd_resolve env;
    if (vd_lookup_new(inv, &l) != 0) return 4;
    vd_lookup_graph(l);
    size_t disagree;
    size_t mx = vd_bundle_main(c, l, b, bl, &disagree);
    if (disagree != VD_NONE) blind(bd, "Info.plist candidates name different executables", disagree);
    names leaf = { NULL, 0, 0, 0 };
    int rc = vd_resolve_open(c, &env);
    if (!rc) rc = pin_ids(c, b, bl, &leaf, pin, bd);
    for (size_t i = 0; i < inv->n && !rc; i++) {
        const vd_member *m = &inv->m[i];
        const char *why;
        if (strncmp(m->address, b, bl) || m->address[bl] != '/' || in_archive_below(inv, m, bl)) continue;
        if (unread_file(inv, m, bl)) blind(bd, "a member was not read", i);
        const char *base = leaf_of(m->address);
        size_t from;
        int p = base - m->address >= 10 && !strncmp(base - 10, "/Contents/", 10) ? vd_bundle_plist(inv, l, i, &from, &why) : 0;
        if (p < 0) { rc = 4; break; }
        int e = p == 1 ? vd_plist_dyld_env(&inv->m[from]) : p == 2 ? -1 : 0;
        if (e > 0) blind(bd, "an Info.plist's LSEnvironment sets a DYLD_ variable, which the graph does not model", i);
        else if (e < 0) blind(bd, "an Info.plist cannot be read for its LSEnvironment", i);
        if ((why = ungraphed(inv, m)) != NULL) blind(bd, why, i);
        if (!graph_image(m)) continue;
        char *name = vd_lookup_name(l, i), *exec_name = NULL;
        mld_opts o;
        int mode = m->filetype == MH_EXECUTE_ ? MLD_EXEC_SELF : mx != VD_NONE ? MLD_EXEC_FILE : MLD_EXEC_UNKNOWN;
        if (!name || vd_resolve_opts(c, &env, l, mode, mx, &exec_name, &o)) { free(name); rc = 4; break; }
        graph_ctx g = { inv, l, x, i, name, &leaf, bd };
        vd_quiet k;
        vd_lookup_top(l, i, 0);
        vd_quiet_begin(&k);
        if (mld_resolve_opts(name, c->floor, &o, row_cb, &g) != 0 && !m->electron)
            blind(bd, "an image's load graph cannot be read", i);
        vd_quiet_end(&k);
        free(name);
        free(exec_name);
        if (x->oom || leaf.oom) rc = 4;
    }
    if (!rc) rc = pin_leaves(c, b, bl, l, &leaf, pin, bd);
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
        in_app[i] = vd_is_image(m) && !strncmp(m->address, b, bl) && m->address[bl] == '/' && !in_archive_below(inv, m, bl);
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

/* Marks each member of B with its only_electron status: VD_EL_YES for the runtime, each dependent image, and every
 * member (including the framework's own directory when no kept image lies in it) of a dependent's framework that is
 * not a kept image or an ancestor directory of one (VD_EL_UNKNOWN when BD->why is set); else 0. 0, or 4. */
static int mark_members(vd_inventory *inv, const char *b, size_t bl, const char *dep, const char *kept,
                        const blind_t *bd) {
    typedef struct { const char *addr; size_t fl; int has_kept; } fw_pfx;
    fw_pfx *fw = NULL;
    const char **kept_in_fw = NULL;
    size_t nfw = 0, cap = 0, nkf = 0, cap_kf = 0;
    for (size_t d = 0; d < inv->n; d++) {
        size_t fl = dep[d] ? framework_dir(inv->m[d].address, bl) : 0;
        if (!fl) continue;
        size_t k = 0;
        while (k < nfw && (fw[k].fl != fl || strncmp(fw[k].addr, inv->m[d].address, fl))) k++;
        if (k < nfw) continue;
        if (nfw == cap) {
            size_t nc = cap ? cap * 2 : 16;
            fw_pfx *nf = realloc(fw, nc * sizeof *nf);
            if (!nf) { free(fw); return 4; }
            fw = nf;
            cap = nc;
        }
        fw[nfw++] = (fw_pfx){ inv->m[d].address, fl, 0 };
    }
    for (size_t d = 0; d < inv->n && nfw; d++) {
        if (!kept[d]) continue;
        for (size_t k = 0; k < nfw; k++) {
            if (strncmp(inv->m[d].address, fw[k].addr, fw[k].fl)) continue;
            fw[k].has_kept = 1;
            if (nkf == cap_kf) {
                size_t nc = cap_kf ? cap_kf * 2 : 16;
                const char **nk = realloc(kept_in_fw, nc * sizeof *nk);
                if (!nk) { free(kept_in_fw); free(fw); return 4; }
                kept_in_fw = nk;
                cap_kf = nc;
            }
            kept_in_fw[nkf++] = inv->m[d].address;
            break;
        }
    }
    int mark = bd->why ? VD_EL_UNKNOWN : VD_EL_YES;
    for (size_t i = 0; i < inv->n; i++) {
        vd_member *m = &inv->m[i];
        if (strncmp(m->address, b, bl) || m->address[bl] != '/') continue;
        if (m->electron == bl) { m->only_electron = VD_EL_YES; continue; }
        int is_kept = 0, is_dep = 0;
        for (size_t p = i; p != VD_NONE; p = inv->m[p].parent) {
            if (kept[p]) is_kept = 1;
            if (dep[p]) is_dep = 1;
        }
        if (!is_kept && !is_dep) {
            size_t ml = strlen(m->address);
            for (size_t k = 0; k < nfw; k++) {
                if (!strncmp(m->address, fw[k].addr, fw[k].fl) ||
                    (m->kind == MW_DIR && !fw[k].has_kept && ml == fw[k].fl - 1 &&
                     !strncmp(m->address, fw[k].addr, fw[k].fl - 1))) {
                    is_dep = 1;
                    break;
                }
            }
        }
        if (is_dep && !is_kept && m->kind == MW_DIR && nkf) {
            size_t ml = strlen(m->address);
            for (size_t k = 0; k < nkf; k++)
                if (!strncmp(kept_in_fw[k], m->address, ml) && kept_in_fw[k][ml] == '/') { is_kept = 1; break; }
        }
        if (is_dep && !is_kept && m->only_electron != VD_EL_YES) m->only_electron = mark;
    }
    free(kept_in_fw);
    free(fw);
    return 0;
}

typedef struct { char *bundle; size_t bl; blind_t bd; char *dep, *kept; } el_app;
typedef struct { el_app *a; size_t n; } el_state;

void vd_electron_free(vd_ctx *c) {
    el_state *st = c ? c->electron_state : NULL;
    if (!st) return;
    for (size_t i = 0; i < st->n; i++) {
        free(st->a[i].bundle);
        free(st->a[i].dep);
        free(st->a[i].kept);
    }
    free(st->a);
    free(st);
    c->electron_state = NULL;
}

/* Each blocker at a dependent of B, or in its framework and at no kept image of B, made speculative, citing B. 0, or 4. */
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

/* A note at B, the electron blocker's address, that no blocker in B was made speculative, and BD's reason. 0, or 4. */
static int not_applied(vd_ctx *c, const char *b, size_t bl, const blind_t *bd) {
    char *bundle = strndup(b, bl);
    vd_finding *f = bundle ? vd_add(c->fs, bundle, "electron", "no blocker made speculative", VD_NOTE) : NULL;
    int rc = !f || vd_ev_str(f, "reason", bd->why) ||
             (bd->at != VD_NONE && vd_ev_str(f, "member", c->inv->m[bd->at].address)) ? 4 : 0;
    free(bundle);
    return rc;
}

int vd_electron_mark(vd_ctx *c) {
    vd_inventory *inv = c->inv;
    size_t n = inv->n;
    vd_electron_free(c);
    for (size_t i = 0; i < n; i++) inv->m[i].only_electron = VD_EL_NO;
    el_state *st = calloc(1, sizeof *st);
    char *done = calloc(n ? n : 1, 1), *pin = calloc(n ? n : 1, 1);
    int rc = st && done && pin ? 0 : 4;
    for (size_t i = 0; i < n && !rc; i++) {
        size_t bl = inv->m[i].electron;
        if (!bl || done[i]) continue;
        const char *b = inv->m[i].address;
        for (size_t j = i; j < n; j++)
            if (inv->m[j].electron == bl && !strncmp(inv->m[j].address, b, bl)) done[j] = 1;
        char *dep = calloc(n ? n : 1, 1), *kept = calloc(n ? n : 1, 1);
        if (!dep || !kept) { free(dep); free(kept); rc = 4; break; }
        edges x = { NULL, 0, 0, 0 };
        for (size_t k = 0; k < c->deps.n; k++)
            if (!strcmp(c->deps.d[k].status, "found") && c->deps.d[k].target != VD_NONE)
                add_edge(&x, c->deps.d[k].loader, c->deps.d[k].target);
        blind_t bd = { NULL, VD_NONE };
        memset(pin, 0, n);
        rc = x.oom ? 4 : resolve_app(c, b, bl, &x, pin, &bd);
        if (!rc) rc = dependents(c, b, bl, &x, pin, dep, kept);
        if (!rc) rc = mark_members(inv, b, bl, dep, kept, &bd);
        if (!rc) {
            el_app *na = realloc(st->a, (st->n + 1) * sizeof *na);
            char *bn = na ? strndup(b, bl) : NULL;
            if (!na || !bn) { if (na) st->a = na; free(bn); free(dep); free(kept); rc = 4; }
            else {
                st->a = na;
                st->a[st->n++] = (el_app){ bn, bl, bd, dep, kept };
            }
        } else {
            free(dep);
            free(kept);
        }
        free(x.e);
    }
    free(done); free(pin);
    if (rc) {
        if (st) {
            for (size_t i = 0; i < st->n; i++) { free(st->a[i].bundle); free(st->a[i].dep); free(st->a[i].kept); }
            free(st->a);
            free(st);
        }
        return rc;
    }
    c->electron_state = st;
    return 0;
}

int vd_check_electron(vd_ctx *c) {
    int own = !c->electron_state;
    if (own) {
        int rc = vd_electron_mark(c);
        if (rc) return rc;
    }
    const el_state *st = c->electron_state;
    int rc = 0;
    for (size_t k = 0; k < st->n && !rc; k++) {
        const el_app *a = &st->a[k];
        rc = a->bd.why ? not_applied(c, a->bundle, a->bl, &a->bd)
                       : cite(c, a->bundle, a->bl, a->dep, a->kept);
    }
    if (own) vd_electron_free(c);
    return rc;
}
