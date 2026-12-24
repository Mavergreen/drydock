/*
 * The walker's judgement of links inside a container (a zip, an ASAR): from
 * each link's lexical target, root-relative, whether following it leaves the
 * input, returns to a link already followed, leads back to a directory holding
 * it, or reaches nothing. Every search is by sorted name, and the work a walk
 * may spend on directory cycles is bounded by mwi_link_budget.
 */
#include <stdlib.h>
#include <string.h>

#include "walk_int.h"

enum { ZL_OK, ZL_LEAVES, ZL_NOMEM, ZL_CYCLE, ZL_TOO_MANY };

static size_t path_hash(const char *s) {
    size_t h = 1469598103934665603u;
    while (*s) h = (h ^ (unsigned char)*s++) * 1099511628211u;
    return h;
}

int mwi_pset_add(mwi_pset *s, const char *p) {
    if ((s->n + 1) * 2 > s->cap) {
        size_t nc = s->cap ? s->cap * 2 : 16;
        char **nv = calloc(nc, sizeof *nv);
        if (!nv) return -1;
        for (size_t i = 0; i < s->cap; i++) {
            if (!s->v[i]) continue;
            size_t j = path_hash(s->v[i]) & (nc - 1);
            while (nv[j]) j = (j + 1) & (nc - 1);
            nv[j] = s->v[i];
        }
        free(s->v);
        s->v = nv;
        s->cap = nc;
    }
    size_t j = path_hash(p) & (s->cap - 1);
    while (s->v[j]) {
        if (strcmp(s->v[j], p) == 0) return 0;
        j = (j + 1) & (s->cap - 1);
    }
    if (!(s->v[j] = strdup(p))) return -1;
    s->n++;
    return 1;
}

void mwi_pset_free(mwi_pset *s) {
    for (size_t i = 0; i < s->cap; i++) free(s->v[i]);
    free(s->v);
    memset(s, 0, sizeof *s);
}

typedef struct { const char *name; size_t i; } zname;

typedef struct {
    mw_child *kids;
    size_t k, nlinks;
    zname *by_name;         /* every kid, by name */
    zname *links;           /* the links that have a target, by name */
    char *const *target;
    uint64_t budget;
} zlinks;

static int zname_cmp(const void *a, const void *b) {
    const zname *x = a, *y = b;
    int c = strcmp(x->name, y->name);
    return c ? c : (x->i > y->i) - (x->i < y->i);
}

/* The first index in the sorted names that is not before the names starting with `prefix` (of plen bytes) then `sep`. */
static size_t lower_bound(const zname *v, size_t k, const char *prefix, size_t plen, int sep) {
    size_t lo = 0, hi = k;
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        const char *n = v[mid].name;
        int c = strncmp(n, prefix, plen);
        if (!c && sep) c = (unsigned char)n[plen] == '/' ? 0 : (unsigned char)n[plen] < '/' ? -1 : 1;
        if (!c && !sep) c = n[plen] ? 1 : 0;
        if (c < 0) lo = mid + 1; else hi = mid;
    }
    return lo;
}

static int has_dir_prefix(const char *n, const char *dir, size_t dl) {
    return strncmp(n, dir, dl) == 0 && n[dl] == '/';
}

/* The first kid named `name`, or -1. */
static long zfind(const zlinks *z, const char *name) {
    size_t lo = lower_bound(z->by_name, z->k, name, strlen(name), 0);
    return lo < z->k && strcmp(z->by_name[lo].name, name) == 0 ? (long)z->by_name[lo].i : -1;
}

/* Whether path names a directory: the root, a directory member, or a prefix of a member's name. */
static int zis_dir(const zlinks *z, const char *path) {
    if (!*path) return 1;
    long f = zfind(z, path);
    if (f >= 0 && z->kids[f].is_dir) return 1;
    size_t pl = strlen(path), lo = lower_bound(z->by_name, z->k, path, pl, 1);
    return lo < z->k && has_dir_prefix(z->by_name[lo].name, path, pl);
}

static int zholds(const char *dir, const char *name) {
    size_t dl = strlen(dir);
    return !dl || has_dir_prefix(name, dir, dl);
}

/* Follows the path through any links in it, at most MW_MAX_LINKS of them, none
 * twice, starting with link `origin`. *out is the path with those links
 * replaced by their targets. */
static int zchase(const zlinks *z, size_t origin, const char *path, char **out) {
    size_t chain[MW_MAX_LINKS + 1];
    int hops = 0;
    char *cur = strdup(path);
    if (!cur) return ZL_NOMEM;
    chain[hops++] = origin;
    for (;;) {
        size_t e, cl = strlen(cur);
        long hit = -1;
        for (e = 1; e <= cl && hit < 0; e++) {
            if (e < cl && cur[e] != '/') continue;
            char save = cur[e];
            cur[e] = '\0';
            long j = zfind(z, cur);
            cur[e] = save;
            if (j >= 0 && z->kids[j].is_link) hit = j;
        }
        if (hit < 0) break;
        e--;
        for (int i = 0; i < hops; i++) if (chain[i] == (size_t)hit) { free(cur); return ZL_CYCLE; }
        if (hops >= MW_MAX_LINKS) { free(cur); return ZL_TOO_MANY; }   /* origin counts */
        if (!z->target[hit]) { free(cur); return ZL_LEAVES; }
        chain[hops++] = (size_t)hit;
        size_t tl = strlen(z->target[hit]), rl = cl - e;
        char *n = malloc(tl + rl + 1);
        if (!n) { free(cur); return ZL_NOMEM; }
        memcpy(n, z->target[hit], tl);
        memcpy(n + tl, cur + e, rl + 1);
        free(cur);
        cur = n;
    }
    *out = cur;
    return ZL_OK;
}

/* Whether the directories reached from `dir` through the links inside it
 * include one that holds `origin`. 1, 0, or -1 when out of memory. */
static int zreach(zlinks *z, const char *origin, const char *dir, mwi_pset *seen, unsigned depth) {
    if (depth > 64) return 0;
    size_t dl = strlen(dir), j = dl ? lower_bound(z->links, z->nlinks, dir, dl, 1) : 0;
    for (; j < z->nlinks && (!dl || has_dir_prefix(z->links[j].name, dir, dl)); j++) {
        if (z->budget == 0) return 0;
        z->budget--;
        mwi_scan_steps++;
        size_t li = z->links[j].i;
        char *f = NULL;
        int r = zchase(z, li, z->target[li], &f);
        if (r == ZL_NOMEM) return -1;
        if (r != ZL_OK) continue;
        int hit = 0;
        if (zis_dir(z, f)) {
            if (zholds(f, origin)) hit = 1;
            else {
                int added = mwi_pset_add(seen, f);
                hit = added < 0 ? -1 : added ? zreach(z, origin, f, seen, depth + 1) : 0;
            }
        }
        free(f);
        if (hit) return hit;
    }
    return 0;
}

int mwi_judge_links(mw_child *kids, size_t k, char *const *target) {
    zlinks z;
    int rc = 0;
    memset(&z, 0, sizeof z);
    z.kids = kids;
    z.k = k;
    z.target = target;
    z.budget = mwi_link_budget;
    z.by_name = malloc((k ? k : 1) * sizeof *z.by_name);
    z.links = malloc((k ? k : 1) * sizeof *z.links);
    if (!z.by_name || !z.links) rc = MW_NOMEM;
    for (size_t i = 0; i < k && rc == 0; i++) {
        z.by_name[i].name = kids[i].name;
        z.by_name[i].i = i;
        if (kids[i].is_link && target[i]) { z.links[z.nlinks].name = kids[i].name; z.links[z.nlinks++].i = i; }
    }
    if (rc == 0) {
        qsort(z.by_name, k, sizeof *z.by_name, zname_cmp);
        qsort(z.links, z.nlinks, sizeof *z.links, zname_cmp);
    }
    for (size_t i = 0; i < k && rc == 0; i++) {
        if (!kids[i].is_link || kids[i].problem || !target[i]) continue;
        char *f = NULL;
        int r = zchase(&z, i, target[i], &f);
        if (r == ZL_NOMEM) { rc = MW_NOMEM; break; }
        if (r == ZL_CYCLE) kids[i].problem = "link cycle";
        else if (r == ZL_LEAVES) kids[i].problem = "link leaves the input";
        else if (r == ZL_TOO_MANY) kids[i].problem = "too many links";
        else if (zis_dir(&z, f)) {
            if (zholds(f, kids[i].name)) kids[i].problem = "link cycle";
            else {
                mwi_pset seen;
                memset(&seen, 0, sizeof seen);
                int added = mwi_pset_add(&seen, f);
                int hit = added < 0 ? -1 : zreach(&z, kids[i].name, f, &seen, 0);
                mwi_pset_free(&seen);
                if (hit < 0) rc = MW_NOMEM;
                else if (hit) kids[i].problem = "link cycle";
            }
        } else if (zfind(&z, f) < 0) {
            kids[i].problem = "link target is missing";
        }
        free(f);
    }
    free(z.by_name);
    free(z.links);
    return rc;
}
