/* Checks 6 and 7, loads and symbol: each image's load graph and imports against the 10.9 floor, resolved by name
 * within the input (lookup.h), each image in the context of the first root that reaches it. */
/* platform: strdup and mkdir under -std=c99 on glibc */
#define _XOPEN_SOURCE 700
#include "checks.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "lookup.h"
#include "recaulk.h"

#define MH_EXECUTE_ 0x2u
#define MH_BUNDLE_ 0x8u

/* Where a graph's @executable_path points: beside its own first image (SELF), nowhere known (UNKNOWN), beside the
 * host --executable (FILE, exec_mi VD_NONE), or beside member exec_mi, the root that reached it (FILE). */
typedef struct { int mode; size_t exec_mi; } vctx;

typedef struct {
    char *loader, *kind, *install, *path, *status, *via;
    size_t lmi, target;   /* the loader's member and h; the member a found or no-slice row ends at */
    int lh, folded;
} lrow;
typedef struct { lrow *r; size_t n, cap; int oom; } lrows;

typedef struct { char *install, *symbol, *status, *arch; int weak; } srow;
typedef struct { srow *r; size_t n, cap; int oom; } srows;

typedef struct {
    vd_ctx *c;
    vd_lookup *l;
    char *rootdir, *exec_confine;
    unsigned char *judged;   /* [2 * mi + h] */
    unsigned char *reached;  /* [mi] */
    vctx *ctx_of;            /* [2 * mi + h]: the context an image was judged in */
} st;

static char *dupz(const char *s) { return strdup(s ? s : "-"); }

static int grow(void **v, size_t *cap, size_t n, size_t each) {
    if (n < *cap) return 0;
    size_t c = *cap ? *cap * 2 : 16;
    void *p = realloc(*v, c * each);
    if (!p) return -1;
    *v = p;
    *cap = c;
    return 0;
}

static void lrow_cb(const mld_row *r, void *ctx) {
    lrows *x = ctx;
    if (x->oom || grow((void **)&x->r, &x->cap, x->n, sizeof *x->r)) { x->oom = 1; return; }
    lrow *o = &x->r[x->n];
    memset(o, 0, sizeof *o);
    o->loader = dupz(r->loader); o->kind = dupz(r->kind); o->install = dupz(r->install_name);
    o->path = dupz(r->path); o->status = dupz(r->status); o->via = dupz(r->via);
    o->lmi = o->target = VD_NONE;
    x->n++;
    if (!o->loader || !o->kind || !o->install || !o->path || !o->status || !o->via) x->oom = 1;
}

static void lrows_free(lrows *x) {
    for (size_t i = 0; i < x->n; i++) {
        lrow *o = &x->r[i];
        free(o->loader); free(o->kind); free(o->install); free(o->path); free(o->status); free(o->via);
    }
    free(x->r);
    memset(x, 0, sizeof *x);
}

static void srow_cb(const mld_sym_row *r, void *ctx) {
    srows *x = ctx;
    if (x->oom || grow((void **)&x->r, &x->cap, x->n, sizeof *x->r)) { x->oom = 1; return; }
    srow *o = &x->r[x->n++];
    o->install = dupz(r->install_name); o->symbol = dupz(r->symbol); o->status = dupz(r->status); o->arch = dupz(r->arch);
    o->weak = r->weak;
    if (!o->install || !o->symbol || !o->status || !o->arch) x->oom = 1;
}

static void srows_free(srows *x) {
    for (size_t i = 0; i < x->n; i++) { free(x->r[i].install); free(x->r[i].symbol); free(x->r[i].status); free(x->r[i].arch); }
    free(x->r);
    memset(x, 0, sizeof *x);
}

/* ---- what mld says on stderr, kept, and told without a host path ---- */

typedef struct { int fd, saved, ok; } capture;

static void capture_begin(capture *k) {
    int p[2];
    k->ok = 0;
    fflush(stderr);
    if (pipe(p) != 0) return;
    if (fcntl(p[0], F_SETFL, O_NONBLOCK) != 0 || fcntl(p[1], F_SETFL, O_NONBLOCK) != 0 || (k->saved = dup(2)) < 0) {
        close(p[0]); close(p[1]);
        return;
    }
    if (dup2(p[1], 2) < 0) { close(p[0]); close(p[1]); close(k->saved); return; }
    close(p[1]);
    k->fd = p[0];
    k->ok = 1;
}

/* Ends the capture: what was said, in out[0..n). */
static void capture_end(capture *k, char *out, size_t n) {
    out[0] = '\0';
    if (!k->ok) return;
    fflush(stderr);
    dup2(k->saved, 2);
    close(k->saved);
    clearerr(stderr);
    ssize_t got = read(k->fd, out, n - 1);
    out[got > 0 ? got : 0] = '\0';
    close(k->fd);
}

/* RAW's lines joined by "; ", without the tools' "drydock-macho-rewrite VERB: " prefixes, each stage path STAGE/mN
 * (mNh) as its member's address and the rest of the stage as nothing: what a finding or stderr may say. */
static char *sanitize(const st *s, const char *raw) {
    const vd_inventory *inv = s->c->inv;
    size_t sl = strlen(inv->stage), cap = strlen(raw) * 4 + 64, w = 0;
    char *o = malloc(cap);
    if (!o) return NULL;
    for (const char *p = raw; *p;) {
        size_t l = strcspn(p, "\n");
        const char *e = p + l;
        if (!strncmp(p, "drydock-macho-rewrite ", 22)) {
            const char *colon = memchr(p, ':', l);
            if (colon && colon + 2 <= e) p = colon + 2;
        }
        if (p < e && w) { memcpy(o + w, "; ", 2); w += 2; }
        while (p < e) {
            if ((size_t)(e - p) > sl && !strncmp(p, inv->stage, sl) && p[sl] == '/') {
                const char *q = p + sl + 1;
                char buf[4096];
                const char *addr = NULL;
                if (*q == 'm') {
                    char *end;
                    unsigned long long mi = strtoull(q + 1, &end, 10);
                    int h = *end == 'h';
                    if (end > q + 1 && mi < inv->n && (h ? inv->m[mi].staged_h : inv->m[mi].staged))
                        addr = vd_image_address(inv, (size_t)mi, h, buf, sizeof buf);
                    if (addr) q = end + h;
                }
                if (!addr) addr = "";
                size_t al = strlen(addr);
                if (w + al + 8 > cap) { char *no = realloc(o, cap = cap * 2 + al); if (!no) { free(o); return NULL; } o = no; }
                memcpy(o + w, addr, al);
                w += al;
                p = q;
                continue;
            }
            if (w + 8 > cap) { char *no = realloc(o, cap *= 2); if (!no) { free(o); return NULL; } o = no; }
            o[w++] = *p++;
        }
        p = *e ? e + 1 : e;
    }
    o[w] = '\0';
    return o;
}

/* ---- findings ---- */

static const char NONE_KNOWN[] = "the member could not be examined";

static int is_swift(const char *n) { return !strncmp(n, "/usr/lib/swift/", 15); }

/* The image member MI (H) is not examined by CHECK, for what mld said in RAW. */
static int not_examined(st *s, size_t mi, int h, const char *check, const char *raw, int rc) {
    char addr[4096];
    char *why = sanitize(s, raw);
    if (!why) return 4;
    if (!*why) {
        free(why);
        why = strdup(rc == MLD_MALFORMED ? "it cannot be read as a Mach-O" : "an image it needs cannot be read");
        if (!why) return 4;
    }
    int r = vd_image_address(s->c->inv, mi, h, addr, sizeof addr) ? vd_not_examined(s->c, addr, check, why) : 4;
    free(why);
    return r;
}

static int loads_ev(vd_finding *f, const lrow *r) {
    return !f || vd_ev_str(f, "kind", r->kind) || vd_ev_str(f, "status", r->status) ||
           (strcmp(r->via, "-") && vd_ev_str(f, "via", r->via));
}

/* A load the input should ship: one dyld looks for beside an image of it. */
static int shipped(const char *name, int mode) {
    if (!strncmp(name, "@executable_path/", 17)) return mode != MLD_EXEC_UNKNOWN;
    return name[0] != '/';
}

/* Whether the image (its rows ROWS) loads PROVIDER, or the Recaulk dylib it names. */
static int loads_already(const st *s, const lrows *rows, size_t from, size_t to, const char *provider) {
    const char *inst = vd_recaulk_install_name(s->c->recaulk, provider);
    for (size_t i = from; i < to; i++)
        if (!strcmp(rows->r[i].install, provider) || (inst && !strcmp(rows->r[i].install, inst))) return 1;
    return 0;
}

static int sub_cmp(const void *a, const void *b) {
    const srow *x = *(srow *const *)a, *y = *(srow *const *)b;
    int c = strcmp(x->symbol, y->symbol);
    return c ? c : strcmp(x->install, y->install);
}

/* The status of the load NAME of the image, as its graph resolved it, or NULL when its row carries another name
 * (a found image, named by its own install name). */
static const char *graph_status(const lrows *rows, size_t from, size_t to, const char *name) {
    for (size_t i = from; i < to; i++)
        if (!strcmp(rows->r[i].install, name)) return rows->r[i].status;
    return NULL;
}

/* Checks 6 and 7 for one image, ADDR: its load rows [from, to) (sorted to be contiguous) and its symbol rows. */
static int judge(st *s, const char *addr, int mode, const lrows *rows, size_t from, size_t to, const srows *sy, int have_sy) {
    vd_ctx *c = s->c;
    const vd_recaulk *rk = c->recaulk;
    for (size_t i = from; i < to; i++) {
        const lrow *r = &rows->r[i];
        int weak = !strcmp(r->kind, "weak");
        vd_finding *f = NULL;
        if (is_swift(r->install)) continue;
        if (!strcmp(r->status, "found") || !strcmp(r->status, "floor")) {
            if (!r->folded || r->target == VD_NONE) continue;
            char buf[4096];
            f = vd_add(c->fs, addr, "loads", r->install, VD_NOTE);
            if (loads_ev(f, r) || vd_ev_str(f, "note", "resolved-case-insensitively") ||
                !vd_image_address(c->inv, r->target, 0, buf, sizeof buf) || vd_ev_str(f, "resolved_to", buf))
                return 4;
            continue;
        }
        if (!strcmp(r->status, "cycle")) {
            if (r->path[0] != '/') continue;
            size_t n = strlen(addr) + 16;
            char *subject = malloc(n);
            if (!subject) return 4;
            snprintf(subject, n, "needed by %s", addr);
            int dup = 0;
            for (size_t k = 0; k < vd_findings_n(c->fs) && !dup; k++) {
                const vd_finding *g = vd_finding_at(c->fs, k);
                dup = !strcmp(g->address, r->path + 1) && !strcmp(g->check, "examined") && !strcmp(g->subject, subject);
            }
            f = dup ? NULL : vd_add(c->fs, r->path + 1, "examined", subject, VD_BLOCKER);
            free(subject);
            if (!dup && (!f || vd_ev_str(f, "problem", "link cycle") || vd_ev_str(f, "load", r->install) ||
                         vd_remedy(f, VD_R_NONE_KNOWN, NONE_KNOWN, 0)))
                return 4;
            continue;
        }
        if (!strcmp(r->status, "unknown-context")) {
            f = vd_add(c->fs, addr, "loads", r->install, VD_SPECULATIVE);
            if (loads_ev(f, r) || vd_remedy(f, VD_R_TOOL, "the loading host is outside the input; name it with --executable", 0) ||
                vd_remedy_tool(f, "drydock-verdict"))
                return 4;
            continue;
        }
        if (!strcmp(r->status, "no-slice")) {
            if (r->target != VD_NONE) {
                const vd_member *t = &c->inv->m[r->target];
                if (t->problem || t->img[0].unread_check || t->img[1].unread_check) continue;   /* its own blocker says why */
            }
            f = vd_add(c->fs, addr, "loads", r->install, weak ? VD_NOTE : VD_BLOCKER);
            if (loads_ev(f, r) || (!weak && vd_remedy(f, VD_R_REBUILD, "rebuild it for x86_64", 0))) return 4;
            continue;
        }
        int system = mld_is_system(r->install);
        if (!strcmp(r->status, "outside") || (!system && r->install[0] == '/')) {
            f = vd_add(c->fs, addr, "loads", r->install, VD_SPECULATIVE);
            if (loads_ev(f, r) || (r->path[0] == '/' && vd_ev_str(f, "link", r->path + 1)) ||
                vd_remedy(f, VD_R_NONE_KNOWN, "depends on a file outside the input", 0))
                return 4;
            continue;
        }
        /* missing or unresolved */
        if (weak) {
            f = vd_add(c->fs, addr, "loads", r->install, VD_NOTE);
            if (loads_ev(f, r)) return 4;
            continue;
        }
        if (!system) {
            if (!shipped(r->install, mode)) continue;
            f = vd_add(c->fs, addr, "loads", r->install, VD_BLOCKER);
            if (loads_ev(f, r) || vd_remedy(f, VD_R_REBUILD, "the input does not ship it", 0)) return 4;
            continue;
        }
        /* a system library 10.9 lacks */
        size_t strong = 0;
        const char *one = NULL;
        int all_one = rk != NULL;
        for (size_t k = 0; have_sy && k < sy->n; k++) {
            if (strcmp(sy->r[k].install, r->install)) continue;
            strong += !sy->r[k].weak;
            const char *p = rk ? vd_recaulk_provider(rk, sy->r[k].symbol) : NULL;
            if (!p || (one && strcmp(one, p))) all_one = 0;
            else one = p;
        }
        f = vd_add(c->fs, addr, "loads", r->install, VD_BLOCKER);
        if (loads_ev(f, r)) return 4;
        if (have_sy && !strong) {
            if (vd_remedy(f, VD_R_RECIPE, "load it weakly: nothing from it is bound strongly", 0) ||
                vd_remedy_line(f, "dylib retype %s weak", r->install))
                return 4;
        } else if (have_sy && all_one && one) {
            if (vd_remedy(f, VD_R_RECIPE, "load Recaulk's library in its place: it exports every import from it", 0) ||
                vd_remedy_line(f, "dylib replace %s %s", r->install, one))
                return 4;
        } else if (vd_remedy(f, VD_R_RECIPE, "load it weakly; what is bound to it strongly still needs a remedy", 1) ||
                   vd_remedy_line(f, "dylib retype %s weak", r->install) ||
                   vd_remedy_alt(f, VD_R_BACKFILL, "back-fill the library", 0) || vd_remedy_provider(f, "recaulk")) {
            return 4;
        }
    }
    if (!have_sy) return 0;
    /* check 7, in the order of the draft: by subject */
    const srow **miss = malloc((sy->n ? sy->n : 1) * sizeof *miss);
    size_t nm = 0;
    if (!miss) return 4;
    for (size_t k = 0; k < sy->n; k++) {
        const srow *y = &sy->r[k];
        const char *stt = y->status;
        if (is_swift(y->install)) continue;
        if (!strcmp(stt, "unknown") || !strcmp(stt, "not-floor")) {
            const char *g = graph_status(rows, from, to, y->install);
            stt = g && (!strcmp(g, "unknown-context") || !strcmp(g, "outside")) ? "unknown" : NULL;
        }
        if (!stt) continue;
        if (!strcmp(stt, "missing")) { miss[nm++] = y; continue; }
        if (strcmp(stt, "weak-missing") && strcmp(stt, "unknown")) continue;
        size_t n = strlen(y->symbol) + strlen(y->install) + 8;
        char *subject = malloc(n);
        if (!subject) { free(miss); return 4; }
        snprintf(subject, n, "%s from %s", y->symbol, y->install);
        vd_finding *f = vd_add(c->fs, addr, "symbol", subject, !strcmp(stt, "unknown") ? VD_SPECULATIVE : VD_NOTE);
        free(subject);
        if (!f || vd_ev_str(f, "arch", y->arch) || vd_ev_str(f, "status", stt)) { free(miss); return 4; }
    }
    qsort(miss, nm, sizeof *miss, sub_cmp);
    char **appended = calloc(nm ? nm : 1, sizeof *appended);
    size_t na = 0;
    int rc = appended ? 0 : 4;
    for (size_t k = 0; k < nm && !rc; k++) {
        const srow *y = miss[k];
        size_t n = strlen(y->symbol) + strlen(y->install) + 8;
        char *subject = malloc(n);
        if (!subject) { rc = 4; break; }
        snprintf(subject, n, "%s from %s", y->symbol, y->install);
        vd_finding *f = vd_add(c->fs, addr, "symbol", subject, VD_BLOCKER);
        free(subject);
        if (!f || vd_ev_str(f, "arch", y->arch) || vd_ev_str(f, "status", "missing")) { rc = 4; break; }
        const char *p = rk ? vd_recaulk_provider(rk, y->symbol) : NULL;
        if (p) {
            int seen = loads_already(s, rows, from, to, p);
            for (size_t a = 0; a < na && !seen; a++) seen = !strcmp(appended[a], p);
            if (vd_remedy(f, VD_R_RECIPE, "redirect the import to Recaulk's export", 0) ||
                (!seen && (vd_remedy_line(f, "dylib append %s", p) || !(appended[na++] = (char *)p))) ||
                vd_remedy_line(f, "import redirect %s %s %s", y->symbol, y->install, p) ||
                vd_remedy_alt(f, VD_R_RECIPE, "weaken the import; the guard is UNVERIFIED statically", 1) ||
                vd_remedy_line(f, "import weaken %s %s", y->symbol, y->install))
                rc = 4;
        } else if (vd_remedy(f, VD_R_RECIPE, "weaken the import; the guard is UNVERIFIED statically", 1) ||
                   vd_remedy_line(f, "import weaken %s %s", y->symbol, y->install)) {
            rc = 4;
        }
        if (!rc && (vd_remedy_alt(f, VD_R_BACKFILL, "back-fill the symbol", 0) || vd_remedy_provider(f, "recaulk"))) rc = 4;
    }
    free(appended);
    free(miss);
    return rc;
}

/* ---- contexts and graphs ---- */

static void opts_for(const st *s, vctx v, char **exec_name, mld_opts *o) {
    memset(o, 0, sizeof *o);
    o->root = s->rootdir;
    o->exec_mode = v.mode;
    o->lookup = vd_lookup_fn;
    o->lookup_ctx = s->l;
    *exec_name = NULL;
    if (v.mode != MLD_EXEC_FILE) return;
    if (v.exec_mi == VD_NONE) {
        o->executable = s->c->executable;
        o->exec_confine = s->exec_confine;
    } else {
        o->executable = *exec_name = vd_lookup_name(s->l, v.exec_mi);
        o->exec_in_input = 1;
    }
}

/* The image H of member MI: its symbols, then both checks over its load rows. */
static int judge_image(st *s, size_t mi, int h, vctx v, lrows *rows, size_t from, size_t to) {
    char addr[4096], raw[4096], *exec_name;
    mld_opts o;
    srows sy;
    capture k;
    memset(&sy, 0, sizeof sy);
    s->judged[2 * mi + h] = 1;
    s->ctx_of[2 * mi + h] = v;
    if (!vd_image_address(s->c->inv, mi, h, addr, sizeof addr)) return 4;
    char *name = vd_lookup_name(s->l, mi);
    if (!name) return 4;
    opts_for(s, v, &exec_name, &o);
    vd_lookup_top(s->l, mi, h);
    capture_begin(&k);
    int rc = mld_symbols_opts(name, s->c->floor, s->c->ex, &o, srow_cb, &sy);
    capture_end(&k, raw, sizeof raw);
    free(name);
    free(exec_name);
    int out = 0;
    if (sy.oom) out = 4;
    else if (rc != MLD_OK) out = not_examined(s, mi, h, "symbol", raw, rc);
    if (!out) out = judge(s, addr, v.mode == MLD_EXEC_FILE && v.exec_mi != VD_NONE ? MLD_EXEC_SELF : v.mode, rows, from, to,
                          &sy, rc == MLD_OK);
    srows_free(&sy);
    return out;
}

static int row_loader_cmp(const void *a, const void *b) {
    const lrow *x = a, *y = b;
    if (x->lmi != y->lmi) return x->lmi < y->lmi ? -1 : 1;
    return x->lh - y->lh;
}

/* One root's graph: the image H of member MI, and every image it reaches not judged before, in context V. */
static int run_graph(st *s, size_t mi, int h, vctx v) {
    char raw[4096], *exec_name;
    mld_opts o;
    lrows rows;
    capture k;
    memset(&rows, 0, sizeof rows);
    char *name = vd_lookup_name(s->l, mi);
    if (!name) return 4;
    opts_for(s, v, &exec_name, &o);
    vd_lookup_top(s->l, mi, h);
    capture_begin(&k);
    int rc = mld_resolve_opts(name, s->c->floor, &o, lrow_cb, &rows);
    capture_end(&k, raw, sizeof raw);
    free(exec_name);
    if (rows.oom) { free(name); lrows_free(&rows); return 4; }
    if (rc != MLD_OK) {
        free(name);
        lrows_free(&rows);
        s->judged[2 * mi + h] = 1;
        s->ctx_of[2 * mi + h] = v;
        return not_examined(s, mi, h, "loads", raw, rc);
    }
    if (*raw) {   /* mld's notes on --executable */
        char *t = sanitize(s, raw);
        if (t && *t) fprintf(stderr, "drydock-verdict: %s\n", t);
        free(t);
    }
    /* Each row's loader, and the member a found row ends at. */
    for (size_t i = 0; i < rows.n; i++) {
        lrow *r = &rows.r[i];
        size_t lm;
        int folded;
        if (!strcmp(r->loader, name)) { r->lmi = mi; r->lh = h; }
        else if (vd_lookup_seen(s->l, r->loader, &lm, &folded) && lm != VD_NONE) { r->lmi = lm; r->lh = 0; }
        if (r->path[0] == '/' && vd_lookup_seen(s->l, r->path, &lm, &folded)) { r->target = lm; r->folded = folded; }
        if (r->target != VD_NONE && !strcmp(r->status, "found")) s->reached[r->target] = 1;
    }
    free(name);
    qsort(rows.r, rows.n, sizeof *rows.r, row_loader_cmp);
    int out = 0;
    /* The root first, then each image reached, by member: the images of this graph not judged before. */
    vctx reached_v = v;
    if (v.mode == MLD_EXEC_SELF) { reached_v.mode = MLD_EXEC_FILE; reached_v.exec_mi = mi; }
    if (!s->judged[2 * mi + h]) {
        size_t a = 0, b;
        while (a < rows.n && (rows.r[a].lmi != mi || rows.r[a].lh != h)) a++;
        for (b = a; b < rows.n && rows.r[b].lmi == mi && rows.r[b].lh == h; b++) ;
        out = judge_image(s, mi, h, v, &rows, a, b);
    }
    char *in_graph = calloc(s->c->inv->n ? s->c->inv->n : 1, 1);
    if (!in_graph) out = 4;
    for (size_t i = 0; i < rows.n && !out; i++)
        if (rows.r[i].target != VD_NONE && !strcmp(rows.r[i].status, "found")) in_graph[rows.r[i].target] = 1;
    for (size_t t = 0; t < s->c->inv->n && !out; t++) {
        if (!in_graph[t] || s->judged[2 * t] || (t == mi && h == 0)) continue;
        size_t a = 0, b;
        while (a < rows.n && (rows.r[a].lmi != t || rows.r[a].lh != 0)) a++;
        for (b = a; b < rows.n && rows.r[b].lmi == t && rows.r[b].lh == 0; b++) ;
        out = judge_image(s, t, 0, reached_v, &rows, a, b);
    }
    free(in_graph);
    lrows_free(&rows);
    return out;
}

static int is_root_image(const vd_member *m) { return !m->problem && vd_is_image(m); }

int vd_check_loads(vd_ctx *c) {
    const vd_inventory *inv = c->inv;
    st s;
    memset(&s, 0, sizeof s);
    s.c = c;
    size_t n = inv->n ? inv->n : 1;
    int rc = 0;
    if (!(s.judged = calloc(2 * n, 1)) || !(s.reached = calloc(n, 1)) || !(s.ctx_of = calloc(2 * n, sizeof *s.ctx_of)) ||
        vd_lookup_new(inv, &s.l) != 0)
        rc = 4;
    size_t sl = strlen(inv->stage) + sizeof "/root";
    if (!rc && !(s.rootdir = malloc(sl))) rc = 4;
    if (!rc) {
        snprintf(s.rootdir, sl, "%s/root", inv->stage);
        if (mkdir(s.rootdir, 0700) != 0) {
            fprintf(stderr, "drydock-verdict: cannot write the stage: %s\n", strerror(errno));
            free(s.rootdir);
            s.rootdir = NULL;
            rc = 4;
        }
    }
    if (!rc && c->executable) {   /* --executable FILE: read within FILE's directory's parent */
        const char *slash = strrchr(c->executable, '/');
        size_t dl = slash ? (size_t)(slash - c->executable) : 1;
        if (!(s.exec_confine = malloc(dl + 4))) rc = 4;
        else snprintf(s.exec_confine, dl + 4, "%.*s/..", (int)dl, slash ? c->executable : ".");
    }
    vctx loose = { c->executable ? MLD_EXEC_FILE : MLD_EXEC_UNKNOWN, VD_NONE };
    /* Roots as cxx-runtimes chooses them: each executable and bundle, then each image none of them reaches. */
    for (int pass = 0; pass < 2 && !rc; pass++)
        for (size_t i = 0; i < inv->n && !rc; i++) {
            const vd_member *m = &inv->m[i];
            int exe_or_bundle = m->filetype == MH_EXECUTE_ || m->filetype == MH_BUNDLE_;
            if (!is_root_image(m) || !m->staged || s.judged[2 * i] || exe_or_bundle != (pass == 0)) continue;
            if (pass == 1 && s.reached[i]) continue;
            vctx v = loose;
            if (m->filetype == MH_EXECUTE_) v.mode = MLD_EXEC_SELF;
            rc = run_graph(&s, i, 0, v);
        }
    /* An image reached but never judged (its root's graph failed after it), and each x86_64h copy, in the context
     * its member's x86_64 copy was judged in. */
    for (size_t i = 0; i < inv->n && !rc; i++) {
        const vd_member *m = &inv->m[i];
        if (!is_root_image(m)) continue;
        for (int h = 0; h < 2 && !rc; h++) {
            if (!(h ? m->staged_h : m->staged) || s.judged[2 * i + h]) continue;
            vctx v = s.judged[2 * i] ? s.ctx_of[2 * i] : loose;
            if (!s.judged[2 * i] && m->filetype == MH_EXECUTE_) v.mode = MLD_EXEC_SELF;
            rc = run_graph(&s, i, h, v);
        }
    }
    if (s.rootdir) { rmdir(s.rootdir); free(s.rootdir); }
    free(s.exec_confine);
    vd_lookup_free(s.l);
    free(s.judged);
    free(s.reached);
    free(s.ctx_of);
    return rc;
}
