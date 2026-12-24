/* platform: strdup under -std=c99 on glibc */
#define _XOPEN_SOURCE 700
#include "lookup.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "loads.h"
#include "walk.h"

typedef struct { char *name; size_t mi; } lk_ent;          /* name: the path inside the root, unescaped */
typedef struct { lk_ent *e; size_t n; int single; } lk_root; /* single: a single-file INPUT, alone in its root */
typedef struct { char *name; int outcome; size_t mi; int folded; char *stop; } lk_rec;

struct vd_lookup {
    const vd_inventory *inv;
    lk_root *roots;
    lk_rec *rec;          /* every name asked, open-addressed by hash */
    size_t nrec, caprec;
    size_t top_mi;
    int top_h;
    int graph;            /* vd_lookup_graph: an image staging could not lower is read as its graph copy */
};

static int ent_cmp(const void *a, const void *b) {
    const lk_ent *x = a, *y = b;
    int c = strcmp(x->name, y->name);
    return c ? c : (x->mi > y->mi) - (x->mi < y->mi);
}

/* S with each "!!" made "!": a member's path from its address. */
static char *unescape(const char *s) {
    char *o = malloc(strlen(s) + 1), *w = o;
    if (!o) return NULL;
    while (*s) {
        if (s[0] == '!' && s[1] == '!') s++;
        *w++ = *s++;
    }
    *w = '\0';
    return o;
}

/* The path of address A inside root R: NULL when A is not inside it (*oom set when out of memory). */
static char *rel_of(const vd_inventory *inv, size_t r, const char *a, int *oom) {
    const vd_root *rt = &inv->roots[r];
    if (!rt->address) return (*oom = !(a = unescape(a))) ? NULL : (char *)a;
    if (!strcmp(a, rt->address)) return (*oom = !(a = strdup(""))) ? NULL : (char *)a;
    size_t pl = strlen(rt->address_prefix);
    if (strncmp(a, rt->address_prefix, pl)) return NULL;
    char *u = unescape(a + pl);
    *oom = !u;
    return u;
}

static int in_a_root(const vd_inventory *inv, const vd_member *m) {
    if (m->parent != VD_NONE && inv->m[m->parent].kind != MW_ZIP && inv->m[m->parent].kind != MW_ASAR) return 0;
    const vd_root *rt = &inv->roots[m->root];
    if (!rt->address) return 1;
    return strcmp(m->address, rt->address) != 0;
}

int vd_lookup_new(const vd_inventory *inv, vd_lookup **out) {
    vd_lookup *l = calloc(1, sizeof *l);
    if (!l || !(l->roots = calloc(inv->nroots ? inv->nroots : 1, sizeof *l->roots))) { free(l); return -1; }
    l->inv = inv;
    l->top_mi = VD_NONE;
    *out = l;
    size_t *count = calloc(inv->nroots ? inv->nroots : 1, sizeof *count);
    if (!count) return -1;
    for (size_t i = 0; i < inv->n; i++)
        if (in_a_root(inv, &inv->m[i])) count[inv->m[i].root]++;
    for (size_t r = 0; r < inv->nroots; r++) {
        l->roots[r].single = inv->roots[r].address == NULL;
        if (!(l->roots[r].e = malloc((count[r] ? count[r] : 1) * sizeof *l->roots[r].e))) { free(count); return -1; }
    }
    free(count);
    for (size_t i = 0; i < inv->n; i++) {
        const vd_member *m = &inv->m[i];
        int oom = 0;
        if (!in_a_root(inv, m)) continue;
        char *rel = rel_of(inv, m->root, m->address, &oom);
        if (oom) return -1;
        if (!rel) continue;
        lk_root *rt = &l->roots[m->root];
        rt->e[rt->n].name = rel;
        rt->e[rt->n++].mi = i;
    }
    for (size_t r = 0; r < inv->nroots; r++)
        if (l->roots[r].n) qsort(l->roots[r].e, l->roots[r].n, sizeof *l->roots[r].e, ent_cmp);
    return 0;
}

void vd_lookup_free(vd_lookup *l) {
    if (!l) return;
    for (size_t r = 0; l->roots && r < l->inv->nroots; r++) {
        for (size_t i = 0; i < l->roots[r].n; i++) free(l->roots[r].e[i].name);
        free(l->roots[r].e);
    }
    for (size_t i = 0; i < l->caprec; i++) { free(l->rec[i].name); free(l->rec[i].stop); }
    free(l->rec);
    free(l->roots);
    free(l);
}

char *vd_lookup_name(const vd_lookup *l, size_t mi) {
    const vd_member *m = &l->inv->m[mi];
    int oom = 0;
    if (!in_a_root(l->inv, m)) return NULL;
    char *rel = rel_of(l->inv, m->root, m->address, &oom);
    if (!rel) return NULL;
    size_t n = strlen(rel) + 48;
    char *name = malloc(n);
    if (name) snprintf(name, n, "/%zu/%s", m->root, rel);
    free(rel);
    return name;
}

void vd_lookup_top(vd_lookup *l, size_t mi, int h) {
    l->top_mi = mi;
    l->top_h = h;
}

/* The first entry not before names starting with P (plen bytes). */
static size_t lower(const lk_root *r, const char *p, size_t plen) {
    size_t lo = 0, hi = r->n;
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        if (strncmp(r->e[mid].name, p, plen) < 0) lo = mid + 1; else hi = mid;
    }
    return lo;
}

static long find(const lk_root *r, const char *name) {
    size_t lo = 0, hi = r->n;
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        if (strcmp(r->e[mid].name, name) < 0) lo = mid + 1; else hi = mid;
    }
    return lo < r->n && !strcmp(r->e[lo].name, name) ? (long)lo : -1;
}

/* Whether some member's path starts with DIR then '/': DIR is a directory, recorded or not. */
static int holds(const lk_root *r, const char *dir) {
    size_t dl = strlen(dir);
    for (size_t i = lower(r, dir, dl); i < r->n && !strncmp(r->e[i].name, dir, dl); i++)
        if (r->e[i].name[dl] == '/') return 1;
        else if ((unsigned char)r->e[i].name[dl] > '/') return 0;
    return 0;
}

static int ascii_eq_fold(const char *a, const char *b, size_t n) {
    for (size_t i = 0; i < n; i++) {
        unsigned char x = (unsigned char)a[i], y = (unsigned char)b[i];
        if (x >= 'A' && x <= 'Z') x = (unsigned char)(x - 'A' + 'a');
        if (y >= 'A' && y <= 'Z') y = (unsigned char)(y - 'A' + 'a');
        if (x != y) return 0;
    }
    return 1;
}

/* The one name in directory CUR ("" the root) that matches COMP (clen bytes) case-insensitively, as CUR/NAME,
 * malloc'd; NULL when none or more than one does (*oom set when out of memory). */
static char *fold_match(const lk_root *r, const char *cur, const char *comp, size_t clen, int *oom) {
    size_t pl = strlen(cur) + (*cur ? 1 : 0);
    char *p = malloc(pl + 1), *hit = NULL;
    if (!p) { *oom = 1; return NULL; }
    snprintf(p, pl + 1, "%s%s", cur, *cur ? "/" : "");
    size_t hl = 0;
    int many = 0;
    for (size_t i = lower(r, p, pl); i < r->n && !strncmp(r->e[i].name, p, pl) && !many; i++) {
        const char *x = r->e[i].name + pl;
        size_t xl = strcspn(x, "/");
        if (xl != clen || !ascii_eq_fold(x, comp, clen)) continue;
        if (hit && (hl != pl + xl || strncmp(hit, r->e[i].name, hl))) many = 1;
        else if (!hit) { hit = r->e[i].name; hl = pl + xl; }
    }
    free(p);
    if (!hit || many) return NULL;
    char *o = malloc(hl + 1);
    if (!o) { *oom = 1; return NULL; }
    memcpy(o, hit, hl);
    o[hl] = '\0';
    return o;
}

static size_t name_hash(const char *s) {
    size_t h = 1469598103934665603u;
    while (*s) h = (h ^ (unsigned char)*s++) * 1099511628211u;
    return h;
}

static lk_rec *rec_find(const vd_lookup *l, const char *name) {
    if (!l->caprec) return NULL;
    for (size_t j = name_hash(name) & (l->caprec - 1);; j = (j + 1) & (l->caprec - 1)) {
        if (!l->rec[j].name) return NULL;
        if (!strcmp(l->rec[j].name, name)) return &l->rec[j];
    }
}

static lk_rec *rec_add(vd_lookup *l, const char *name) {
    if ((l->nrec + 1) * 2 > l->caprec) {
        size_t nc = l->caprec ? l->caprec * 2 : 64;
        lk_rec *nr = calloc(nc, sizeof *nr);
        if (!nr) return NULL;
        for (size_t i = 0; i < l->caprec; i++) {
            if (!l->rec[i].name) continue;
            size_t j = name_hash(l->rec[i].name) & (nc - 1);
            while (nr[j].name) j = (j + 1) & (nc - 1);
            nr[j] = l->rec[i];
        }
        free(l->rec);
        l->rec = nr;
        l->caprec = nc;
    }
    size_t j = name_hash(name) & (l->caprec - 1);
    while (l->rec[j].name) j = (j + 1) & (l->caprec - 1);
    if (!(l->rec[j].name = strdup(name))) return NULL;
    l->nrec++;
    return &l->rec[j];
}

/* Resolves NAME into rec: its outcome, the member it ended at, and for a link it stopped at, that link. */
static int resolve(const vd_lookup *l, const char *name, lk_rec *rec) {
    const vd_inventory *inv = l->inv;
    rec->mi = VD_NONE;
    rec->outcome = MLD_LOOKUP_OUTSIDE;
    char *end;
    if (name[0] != '/' || name[1] < '0' || name[1] > '9') return 0;
    unsigned long long r = strtoull(name + 1, &end, 10);
    if (*end != '/' || r >= inv->nroots) return 0;
    const lk_root *rt = &l->roots[r];
    char *todo = strdup(end + 1), *cur = calloc(1, 1);
    size_t hops = 0;
    int rc = 0;
    const char *p = todo;
    if (!todo || !cur) { free(todo); free(cur); return -1; }
    rec->outcome = MLD_LOOKUP_MISSING;
    for (;;) {
        while (*p == '/') p++;
        if (!*p) break;   /* it names a directory, or the root: no file */
        size_t clen = strcspn(p, "/");
        const char *comp = p;
        p += clen;
        if (clen == 1 && comp[0] == '.') continue;
        if (clen == 2 && comp[0] == '.' && comp[1] == '.') {
            char *s = strrchr(cur, '/');
            if (!*cur) { rec->outcome = MLD_LOOKUP_OUTSIDE; break; }
            if (s) *s = '\0'; else *cur = '\0';
            continue;
        }
        size_t cl = strlen(cur);
        char *cand = malloc(cl + clen + 2);
        if (!cand) { rc = -1; break; }
        snprintf(cand, cl + clen + 2, "%s%s%.*s", cur, cl ? "/" : "", (int)clen, comp);
        long i = find(rt, cand);
        if (i < 0 && !holds(rt, cand)) {
            int oom = 0;
            char *f = fold_match(rt, cur, comp, clen, &oom);
            if (oom) { free(cand); rc = -1; break; }
            if (f) { free(cand); cand = f; rec->folded = 1; i = find(rt, cand); }
            else {
                free(cand);
                rec->outcome = rt->single && !*cur ? MLD_LOOKUP_OUTSIDE : MLD_LOOKUP_MISSING;
                break;
            }
        }
        if (i < 0) { free(cur); cur = cand; continue; }   /* a directory the container does not record */
        size_t mi = rt->e[i].mi;
        const vd_member *m = &inv->m[mi];
        if (m->kind == MW_LINK) {
            free(cand);
            int oom = 0;
            char *t = NULL;
            if ((hops += m->link_hops ? m->link_hops : 1) > MW_MAX_LINKS || (m->problem && (!strcmp(m->problem, "link cycle") || !strcmp(m->problem, "too many links"))))
                rec->outcome = MLD_LOOKUP_CYCLE;
            else if (!m->link_target || !(t = rel_of(inv, (size_t)r, m->link_target, &oom)))
                rec->outcome = oom ? MLD_LOOKUP_MISSING : MLD_LOOKUP_OUTSIDE;
            if (oom) { rc = -1; break; }
            if (!t) {
                size_t sl = strlen(m->address) + 2;
                if (!(rec->stop = malloc(sl))) { rc = -1; break; }
                snprintf(rec->stop, sl, "/%s", m->address);
                break;
            }
            size_t tl = strlen(t), pl = strlen(p);
            char *nt = malloc(tl + pl + 2);
            if (!nt) { free(t); rc = -1; break; }
            snprintf(nt, tl + pl + 2, "%s/%s", t, p);
            free(t);
            free(todo);
            todo = nt;
            p = todo;
            *cur = '\0';
            continue;
        }
        if (m->kind == MW_DIR) { free(cur); cur = cand; continue; }
        free(cand);
        while (*p == '/') p++;
        if (*p) break;   /* a path through a file: missing */
        rec->mi = mi;
        rec->outcome = MLD_LOOKUP_FOUND;
        break;
    }
    free(todo);
    free(cur);
    return rc;
}

/* The host file member MI is read from, or NULL when it has no x86_64 copy. */
static const char *file_of(const vd_lookup *l, size_t mi) {
    const vd_member *m = &l->inv->m[mi];
    int h = mi == l->top_mi && l->top_h;
    const char *f = h ? m->staged_h : m->staged;
    return f || !l->graph ? f : m->img[h].graph_copy;
}

void vd_lookup_graph(vd_lookup *l) { l->graph = 1; }

int vd_lookup_fn(void *ctx, const char *name, char **file) {
    vd_lookup *l = ctx;
    *file = NULL;
    lk_rec *rec = rec_find(l, name);
    if (!rec) {
        if (!(rec = rec_add(l, name))) return -1;
        if (resolve(l, name, rec) != 0) return -1;
    }
    if (rec->outcome == MLD_LOOKUP_FOUND) {
        const char *f = file_of(l, rec->mi);
        if (!f) return MLD_LOOKUP_NOSLICE;
        return (*file = strdup(f)) ? MLD_LOOKUP_FOUND : -1;
    }
    if (rec->stop && !(*file = strdup(rec->stop))) return -1;
    return rec->outcome;
}

int vd_lookup_seen(const vd_lookup *l, const char *name, size_t *mi, int *folded) {
    const lk_rec *rec = rec_find(l, name);
    if (!rec) return 0;
    *mi = rec->mi;
    *folded = rec->folded;
    return 1;
}
