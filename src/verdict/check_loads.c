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
    vd_resolve env;
    unsigned char *judged;   /* [2 * mi + h] */
    unsigned char *reached;  /* [mi] */
    vctx *ctx_of;            /* [2 * mi + h]: the context an image was judged in */
    unsigned char *rooted;   /* [2 * mi + h]: a graph was resolved from it */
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

void vd_quiet_begin(vd_quiet *k) {
    int fd;
    fflush(stderr);
    k->saved = dup(2);
    if (k->saved < 0) return;
    if ((fd = open("/dev/null", O_WRONLY)) < 0 || dup2(fd, 2) < 0) { if (fd >= 0) close(fd); close(k->saved); k->saved = -1; return; }
    close(fd);
}

void vd_quiet_end(vd_quiet *k) {
    if (k->saved < 0) return;
    fflush(stderr);
    dup2(k->saved, 2);
    close(k->saved);
    clearerr(stderr);
}

/* ---- findings ---- */

static const char NONE_KNOWN[] = "the member could not be examined";

static int is_swift(const char *n) { return !strncmp(n, "/usr/lib/swift/", 15); }

/* The image member MI (H) is not examined by CHECK, for mld's failure F: its fixed reason, after the address of the
 * member it failed at when that is another of the input. */
static int not_examined(st *s, size_t mi, int h, const char *check, const mld_failure *f) {
    char addr[4096], at[4096], why[4400];
    size_t lm;
    int folded;
    const char *text = mld_why_text(f->why);
    if (f->name && f->name[0] == '/' && vd_lookup_seen(s->l, f->name, &lm, &folded) && lm != VD_NONE && lm != mi &&
        vd_image_address(s->c->inv, lm, 0, at, sizeof at))
        snprintf(why, sizeof why, "%s: %s", at, text);
    else {
        at[0] = '\0';
        snprintf(why, sizeof why, "%s", text);
    }
    if (!vd_image_address(s->c->inv, mi, h, addr, sizeof addr)) return 4;
    return vd_not_examined_at(s->c, addr, check, why, at[0] ? at : NULL);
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
    const char **replaced = calloc(2 * (to - from) + 1, sizeof *replaced);   /* pairs: the library, its provider */
    size_t nrep = 0;
    if (!replaced) return 4;
#define return_(x) do { free(replaced); return (x); } while (0)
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
                return_(4);
            continue;
        }
        if (!strcmp(r->status, "cycle")) {
            if (r->path[0] != '/') {   /* in --executable's tree: context, as outside it is, but said as it is */
                f = vd_add(c->fs, addr, "loads", r->install, VD_SPECULATIVE);
                if (loads_ev(f, r) ||
                    vd_remedy(f, VD_R_NONE_KNOWN, "outside the input, its path runs through a link cycle or more than 32 links", 0))
                    return_(4);
                continue;
            }
            const char *problem = "more than 32 links";   /* the lookup's budget, or the walk's "too many links" */
            for (size_t k = 0; k < c->inv->n; k++)
                if (!strcmp(c->inv->m[k].address, r->path + 1)) {
                    if (c->inv->m[k].problem && !strcmp(c->inv->m[k].problem, "link cycle")) problem = "link cycle";
                    break;
                }
            size_t n = strlen(addr) + 16;
            char *subject = malloc(n);
            if (!subject) return_(4);
            snprintf(subject, n, "needed by %s", addr);
            int dup = 0;
            for (size_t k = 0; k < vd_findings_n(c->fs) && !dup; k++) {
                const vd_finding *g = vd_finding_at(c->fs, k);
                dup = !strcmp(g->address, r->path + 1) && !strcmp(g->check, "examined") && !strcmp(g->subject, subject);
            }
            f = dup ? NULL : vd_add(c->fs, r->path + 1, "examined", subject, VD_BLOCKER);
            free(subject);
            if (!dup && (!f || vd_ev_str(f, "problem", problem) || vd_ev_str(f, "load", r->install) ||
                         vd_ev_unreported(f, "why_at", addr) ||
                         vd_remedy(f, VD_R_NONE_KNOWN, NONE_KNOWN, 0)))
                return_(4);
            continue;
        }
        if (!strcmp(r->status, "unknown-context")) {
            f = vd_add(c->fs, addr, "loads", r->install, VD_SPECULATIVE);
            if (loads_ev(f, r) || vd_remedy(f, VD_R_TOOL, "the loading host is outside the input; name it with --executable", 0) ||
                vd_remedy_tool(f, "drydock-verdict"))
                return_(4);
            continue;
        }
        if (!strcmp(r->status, "no-slice")) {
            if (r->target != VD_NONE) {
                const vd_member *t = &c->inv->m[r->target];
                if (t->problem || t->img[0].unread_check || t->img[1].unread_check) continue;   /* its own blocker says why */
            }
            f = vd_add(c->fs, addr, "loads", r->install, weak ? VD_NOTE : VD_BLOCKER);
            if (loads_ev(f, r) || (!weak && vd_remedy(f, VD_R_REBUILD, "rebuild it for x86_64", 0))) return_(4);
            continue;
        }
        int system = mld_is_system(r->install);
        if (!strcmp(r->status, "outside") || (!system && r->install[0] == '/')) {
            f = vd_add(c->fs, addr, "loads", r->install, VD_SPECULATIVE);
            if (loads_ev(f, r) || (r->path[0] == '/' && vd_ev_str(f, "link", r->path + 1)) ||
                vd_remedy(f, VD_R_NONE_KNOWN, "depends on a file outside the input", 0))
                return_(4);
            continue;
        }
        /* missing or unresolved */
        if (weak) {
            f = vd_add(c->fs, addr, "loads", r->install, VD_NOTE);
            if (loads_ev(f, r)) return_(4);
            continue;
        }
        if (!system) {
            if (!shipped(r->install, mode)) continue;
            f = vd_add(c->fs, addr, "loads", r->install, VD_BLOCKER);
            int exec_tree = mode == MLD_EXEC_FILE && !strncmp(r->install, "@executable_path/", 17);
            if (loads_ev(f, r) || (exec_tree ? vd_remedy(f, VD_R_NONE_KNOWN, "the tree of --executable does not hold it", 0)
                                             : vd_remedy(f, VD_R_REBUILD, "the input does not ship it", 0)))
                return_(4);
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
        if (loads_ev(f, r)) return_(4);
        if (have_sy && !strong) {
            if (vd_remedy(f, VD_R_RECIPE, "load it weakly: nothing from it is bound strongly", 0) ||
                vd_remedy_line(f, "dylib retype %s weak", r->install))
                return_(4);
        } else if (have_sy && all_one && one) {
            if (vd_remedy(f, VD_R_RECIPE, "load Recaulk's library in its place: it exports every import from it", 0) ||
                vd_remedy_line(f, "dylib replace %s %s", r->install, one))
                return_(4);
            replaced[2 * nrep] = r->install;
            replaced[2 * nrep++ + 1] = one;
        } else if (vd_remedy(f, VD_R_RECIPE, "load it weakly; what is bound to it strongly still needs a remedy", 1) ||
                   vd_remedy_line(f, "dylib retype %s weak", r->install) ||
                   vd_remedy_alt(f, VD_R_BACKFILL, "back-fill the library", 0) || vd_remedy_provider(f, "recaulk")) {
            return_(4);
        }
    }
#undef return_
    if (!have_sy) { free(replaced); return 0; }
    /* check 7, in the order of the draft: by subject */
    const srow **miss = malloc((sy->n ? sy->n : 1) * sizeof *miss);
    size_t nm = 0;
    if (!miss) { free(replaced); return 4; }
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
        if (!subject) { free(miss); free(replaced); return 4; }
        snprintf(subject, n, "%s from %s", y->symbol, y->install);
        vd_finding *f = vd_add(c->fs, addr, "symbol", subject, !strcmp(stt, "unknown") ? VD_SPECULATIVE : VD_NOTE);
        free(subject);
        if (!f || vd_ev_str(f, "arch", y->arch) || vd_ev_str(f, "status", stt)) { free(miss); free(replaced); return 4; }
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
        int gone = 0;
        for (size_t a = 0; a < nrep && !gone; a++) gone = !strcmp(replaced[2 * a], y->install);
        if (gone) {   /* the library's replacement exports it: its remedy is the loads finding's */
            if (vd_remedy(f, VD_R_RECIPE, "Recaulk's library, loaded in the library's place, exports it", 0)) rc = 4;
            continue;
        }
        if (p) {
            int seen = loads_already(s, rows, from, to, p);
            for (size_t a = 0; a < nrep && !seen; a++) seen = !strcmp(replaced[2 * a + 1], p);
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
    free(replaced);
    return rc;
}

void vd_deps_free(vd_deps *d) {
    for (size_t i = 0; i < d->n; i++) free(d->d[i].install);
    free(d->d);
    memset(d, 0, sizeof *d);
}

/* Row R's status as check 8's map says it, as the loads check judged it. */
static const char *dep_status(const vd_inventory *inv, const lrow *r) {
    if (!strcmp(r->status, "found"))
        return r->target != VD_NONE && (inv->m[r->target].staged || inv->m[r->target].staged_h) ? "found" : "outside";
    if (!strcmp(r->status, "unknown-context")) return "unknown-context";
    if (!strcmp(r->status, "missing") || !strcmp(r->status, "unresolved"))
        return r->install[0] == '/' && !mld_is_system(r->install) ? "outside" : "missing";
    return "outside";
}

/* The image H of member MI's load rows [from, to), recorded for check 8. 0, or 4 out of memory. */
static int record_deps(st *s, size_t mi, int h, const lrows *rows, size_t from, size_t to) {
    vd_deps *d = &s->c->deps;
    for (size_t i = from; i < to; i++) {
        const lrow *r = &rows->r[i];
        if (grow((void **)&d->d, &d->cap, d->n, sizeof *d->d)) return 4;
        vd_dep *x = &d->d[d->n];
        if (!(x->install = strdup(r->install))) return 4;
        x->loader = mi; x->h = h; x->status = dep_status(s->c->inv, r); x->target = r->target;
        d->n++;
    }
    return 0;
}

/* ---- contexts and graphs ---- */

int vd_resolve_opts(const vd_ctx *c, const vd_resolve *r, struct vd_lookup *l, int mode, size_t exec_mi, char **exec_name,
                    mld_opts *o) {
    memset(o, 0, sizeof *o);
    o->root = r->rootdir;
    o->exec_mode = mode;
    o->lookup = vd_lookup_fn;
    o->lookup_ctx = l;
    *exec_name = NULL;
    if (mode != MLD_EXEC_FILE) return 0;
    if (exec_mi == VD_NONE) {
        o->executable = c->executable;
        o->exec_confine = r->exec_confine;
        return 0;
    }
    if (!(o->executable = *exec_name = vd_lookup_name(l, exec_mi))) return 4;
    o->exec_in_input = 1;
    return 0;
}

int vd_resolve_open(const vd_ctx *c, vd_resolve *r) {
    size_t sl = strlen(c->inv->stage) + sizeof "/root";
    memset(r, 0, sizeof *r);
    if (!(r->rootdir = malloc(sl))) return 4;
    snprintf(r->rootdir, sl, "%s/root", c->inv->stage);
    if (mkdir(r->rootdir, 0700) != 0) {
        fprintf(stderr, "drydock-verdict: cannot write the stage: %s\n", strerror(errno));
        free(r->rootdir);
        r->rootdir = NULL;
        return 4;
    }
    if (c->executable) {   /* --executable FILE: read within FILE's directory's parent */
        const char *slash = strrchr(c->executable, '/');
        size_t dl = slash ? (size_t)(slash - c->executable) : 1;
        if (!(r->exec_confine = malloc(dl + 4))) return 4;
        snprintf(r->exec_confine, dl + 4, "%.*s/..", (int)dl, slash ? c->executable : ".");
    }
    return 0;
}

void vd_resolve_close(vd_resolve *r) {
    if (r->rootdir) { rmdir(r->rootdir); free(r->rootdir); }
    free(r->exec_confine);
    memset(r, 0, sizeof *r);
}

/* The image H of member MI: its symbols, then both checks over its load rows. */
static int judge_image(st *s, size_t mi, int h, vctx v, lrows *rows, size_t from, size_t to) {
    char addr[4096], *exec_name;
    mld_opts o;
    mld_failure why = { 0, NULL };
    srows sy;
    vd_quiet k;
    memset(&sy, 0, sizeof sy);
    s->judged[2 * mi + h] = 1;
    s->ctx_of[2 * mi + h] = v;
    if (!vd_image_address(s->c->inv, mi, h, addr, sizeof addr)) return 4;
    char *name = vd_lookup_name(s->l, mi);
    if (!name) return 4;
    if (vd_resolve_opts(s->c, &s->env, s->l, v.mode, v.exec_mi, &exec_name, &o)) { free(name); return 4; }
    vd_lookup_top(s->l, mi, h);
    o.failure = &why;
    vd_quiet_begin(&k);
    int rc = mld_symbols_opts(name, s->c->floor, s->c->ex, &o, srow_cb, &sy);
    vd_quiet_end(&k);
    free(name);
    free(exec_name);
    int out = 0;
    if (sy.oom) out = 4;
    else if (rc != MLD_OK) out = not_examined(s, mi, h, "symbol", &why);
    mld_failure_clear(&why);
    if (!out) out = judge(s, addr, v.mode == MLD_EXEC_FILE && v.exec_mi != VD_NONE ? MLD_EXEC_SELF : v.mode, rows, from, to,
                          &sy, rc == MLD_OK);
    if (!out) out = record_deps(s, mi, h, rows, from, to);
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
    char *exec_name;
    mld_opts o;
    mld_failure why = { 0, NULL };
    lrows rows;
    vd_quiet k;
    memset(&rows, 0, sizeof rows);
    s->rooted[2 * mi + h] = 1;
    char *name = vd_lookup_name(s->l, mi);
    if (!name) return 4;
    if (vd_resolve_opts(s->c, &s->env, s->l, v.mode, v.exec_mi, &exec_name, &o)) { free(name); return 4; }
    vd_lookup_top(s->l, mi, h);
    o.failure = &why;
    vd_quiet_begin(&k);
    int rc = mld_resolve_opts(name, s->c->floor, &o, lrow_cb, &rows);
    vd_quiet_end(&k);
    free(exec_name);
    if (rows.oom) { free(name); lrows_free(&rows); mld_failure_clear(&why); return 4; }
    if (rc != MLD_OK) {
        free(name);
        lrows_free(&rows);
        s->judged[2 * mi + h] = 1;
        s->ctx_of[2 * mi + h] = v;
        int r = not_examined(s, mi, h, "loads", &why);
        mld_failure_clear(&why);
        return r;
    }
    mld_failure_clear(&why);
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
        if (!in_graph[t] || s->judged[2 * t] || (t == mi && h == 0) || !vd_is_image(&s->c->inv->m[t])) continue;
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
        !(s.rooted = calloc(2 * n, 1)) || vd_lookup_new(inv, &s.l) != 0)
        rc = 4;
    if (!rc) rc = vd_resolve_open(c, &s.env);
    if (!rc && c->executable) {   /* said on stderr: what the user named, nothing of the stage */
        mld_opts xo;
        memset(&xo, 0, sizeof xo);
        xo.exec_mode = MLD_EXEC_FILE;
        xo.executable = c->executable;
        xo.exec_confine = s.env.exec_confine;
        vd_quiet k;
        vd_quiet_begin(&k);
        int x = mld_executable_check(&xo);
        vd_quiet_end(&k);
        if (x == MLD_XC_OUTSIDE)
            fprintf(stderr, "drydock-verdict: --executable %s: it resolves outside its directory's parent, so it is not read "
                            "and its LC_RPATHs are not searched\n", c->executable);
        else if (x != MLD_XC_READ)
            fprintf(stderr, "drydock-verdict: --executable %s: %s; its LC_RPATHs are not searched\n", c->executable,
                    x == MLD_XC_NO_SLICE ? "it has no x86_64 slice" : "it cannot be read as a Mach-O");
    }
    vctx loose = { c->executable ? MLD_EXEC_FILE : MLD_EXEC_UNKNOWN, VD_NONE };
    /* Roots as cxx-runtimes chooses them: each executable, then each bundle, then each image none of them reaches;
     * executables first, so an image one reaches is judged with it as the executable, wherever a bundle sorts. */
    for (int pass = 0; pass < 3 && !rc; pass++)
        for (size_t i = 0; i < inv->n && !rc; i++) {
            const vd_member *m = &inv->m[i];
            int kind = m->filetype == MH_EXECUTE_ ? 0 : m->filetype == MH_BUNDLE_ ? 1 : 2;
            if (!is_root_image(m) || !m->staged || s.judged[2 * i] || kind != pass) continue;
            if (pass == 2 && s.reached[i]) continue;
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
    free(c->judged);
    c->judged = NULL;
    if (!rc && !(c->judged = malloc(2 * n * sizeof *c->judged))) rc = 4;
    for (size_t i = 0; i < 2 * n && !rc; i++) {
        c->judged[i].mode = s.judged[i] ? s.ctx_of[i].mode : -1;
        c->judged[i].exec_mi = s.ctx_of[i].exec_mi;
        c->judged[i].root = s.rooted[i];
    }
    vd_resolve_close(&s.env);
    vd_lookup_free(s.l);
    free(s.rooted);
    free(s.judged);
    free(s.reached);
    free(s.ctx_of);
    return rc;
}
