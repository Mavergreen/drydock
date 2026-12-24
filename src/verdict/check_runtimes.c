/* Check 9: C++ and Swift runtimes, and weak-definition collisions, each image read through the lookup (lookup.h) in
 * the context the loads check judged it in. */
/* platform: strdup and mkdir under -std=c99 on glibc */
#define _XOPEN_SOURCE 700
#include "checks.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "lookup.h"
#include "weakdef.h"

#define MH_EXECUTE_ 0x2u
#define MH_DYLIB_ 0x6u
#define MH_BUNDLE_ 0x8u

typedef struct {
    vd_ctx *c;
    vd_lookup *l;
    char *rootdir, *exec_confine;
} rt;

typedef struct { char **v; size_t n, cap; int oom; } strs;

static void strs_add(strs *x, const char *s) {
    if (x->oom) return;
    for (size_t i = 0; i < x->n; i++)
        if (!strcmp(x->v[i], s)) return;
    if (x->n == x->cap) {
        size_t c = x->cap ? x->cap * 2 : 8;
        char **v = realloc(x->v, c * sizeof *v);
        if (!v) { x->oom = 1; return; }
        x->v = v;
        x->cap = c;
    }
    if (!(x->v[x->n] = strdup(s))) { x->oom = 1; return; }
    x->n++;
}

static int strp_cmp(const void *a, const void *b) { return strcmp(*(char *const *)a, *(char *const *)b); }

static void strs_sort(strs *x) { if (x->n) qsort(x->v, x->n, sizeof *x->v, strp_cmp); }

static void strs_free(strs *x) {
    for (size_t i = 0; i < x->n; i++) free(x->v[i]);
    free(x->v);
    memset(x, 0, sizeof *x);
}

/* X joined with SEP, malloc'd; NULL out of memory. */
static char *strs_join(const strs *x, const char *sep) {
    size_t n = 1;
    for (size_t i = 0; i < x->n; i++) n += strlen(x->v[i]) + strlen(sep);
    char *s = malloc(n), *w = s;
    if (!s) return NULL;
    *w = 0;
    for (size_t i = 0; i < x->n; i++) w += sprintf(w, "%s%s", i ? sep : "", x->v[i]);
    return s;
}

/* The member a lookup name, once asked, ended at, or VD_NONE. */
static size_t member_of(const rt *s, const char *name) {
    size_t mi;
    int folded;
    if (name[0] != '/' || !vd_lookup_seen(s->l, name, &mi, &folded)) return VD_NONE;
    return mi;
}

/* Member MI's address after its root's prefix: its path within the INPUT directory, zip, jar or ASAR holding it. */
static const char *input_relative(const vd_inventory *inv, size_t mi) {
    const vd_member *m = &inv->m[mi];
    const char *p = inv->roots[m->root].address_prefix;
    size_t pl = strlen(p);
    return !strncmp(m->address, p, pl) && m->address[pl] ? m->address + pl : m->address;
}

/* The image MI (H) is not examined by CHECK, for mld's failure F (why 0: FALLBACK), said as the loads check says it. */
static int not_examined(rt *s, size_t mi, int h, const char *check, const mld_failure *f, const char *fallback) {
    char addr[4096], at[4096], why[4400];
    size_t lm = f->name ? member_of(s, f->name) : VD_NONE;
    const char *text = f->why || !fallback ? mld_why_text(f->why ? f->why : MLD_WHY_OTHER) : fallback;
    if (lm != VD_NONE && lm != mi && vd_image_address(s->c->inv, lm, 0, at, sizeof at))
        snprintf(why, sizeof why, "%s: %s", at, text);
    else
        snprintf(why, sizeof why, "%s", text);
    return vd_image_address(s->c->inv, mi, h, addr, sizeof addr) ? vd_not_examined(s->c, addr, check, why) : 4;
}

/* The options the loads check resolved image MI (H) with. 0, or 4 out of memory. */
static int opts_for(const rt *s, size_t mi, int h, char **exec_name, mld_opts *o) {
    const vd_judged *j = &s->c->judged[2 * mi + h];
    memset(o, 0, sizeof *o);
    o->root = s->rootdir;
    o->exec_mode = j->mode;
    o->lookup = vd_lookup_fn;
    o->lookup_ctx = s->l;
    *exec_name = NULL;
    if (j->mode != MLD_EXEC_FILE) return 0;
    if (j->exec_mi == VD_NONE) {
        o->executable = s->c->executable;
        o->exec_confine = s->exec_confine;
        return 0;
    }
    if (!(o->executable = *exec_name = vd_lookup_name(s->l, j->exec_mi))) return 4;
    o->exec_in_input = 1;
    return 0;
}

/* ---- cxx-runtimes ---- */

typedef struct { const rt *s; strs names, where; } cxrows;

static void cx_row(const mld_cxx_row *r, void *ctx) {
    cxrows *x = ctx;
    if (strcmp(r->role, "libc++abi") || strcmp(r->machinery, "yes")) return;
    size_t mi = member_of(x->s, r->path);
    const char *where = mi != VD_NONE ? x->s->c->inv->m[mi].address : r->path;
    strs_add(&x->where, where);
    strs_add(&x->names, strcmp(r->install_name, "-") ? r->install_name : where);
}

static int cxx_root(rt *s, size_t mi, int h) {
    char addr[4096], *exec_name;
    mld_opts o;
    mld_failure why = { 0, NULL };
    cxrows x;
    vd_quiet k;
    memset(&x, 0, sizeof x);
    x.s = s;
    char *name = vd_lookup_name(s->l, mi);
    if (!name || opts_for(s, mi, h, &exec_name, &o)) { free(name); return 4; }
    vd_lookup_top(s->l, mi, h);
    o.failure = &why;
    vd_quiet_begin(&k);
    int rc = mld_cxx_runtimes_opts(name, s->c->floor, &o, cx_row, &x);
    vd_quiet_end(&k);
    free(name);
    free(exec_name);
    int out = 0;
    if (x.names.oom || x.where.oom) out = 4;
    else if (rc == MLD_MALFORMED || rc == MLD_UNREADABLE) out = not_examined(s, mi, h, "cxx-runtimes", &why, NULL);
    else if (x.where.n > 1) {   /* MLD_UNRESOLVED too: what it did reach; the loads check owns what it did not */
        strs_sort(&x.names);
        strs_sort(&x.where);
        char *subject = strs_join(&x.names, ", ");
        vd_finding *f = subject && vd_image_address(s->c->inv, mi, h, addr, sizeof addr)
                            ? vd_add(s->c->fs, addr, "cxx-runtimes", subject, VD_BLOCKER) : NULL;
        free(subject);
        if (!f || vd_ev_list(f, "runtimes", (const char *const *)x.where.v, x.where.n) ||
            vd_remedy(f, VD_R_REBUILD, "a process may load one C++ ABI runtime: rebuild against one", 0))
            out = 4;
    }
    mld_failure_clear(&why);
    strs_free(&x.names);
    strs_free(&x.where);
    return out;
}

/* ---- weak-defs ---- */

static int plural_subject(char *buf, size_t n, int count, const char *one, const char *many) {
    return snprintf(buf, n, "%d %s", count, count == 1 ? one : many) < (int)n ? 0 : 4;
}

static int collisions(rt *s, size_t mi, int h, const char *addr, const mwd_collisions *cols) {
    strs syms, libs, rel;
    int any = 0, rc = 0;
    memset(&syms, 0, sizeof syms);
    memset(&libs, 0, sizeof libs);
    memset(&rel, 0, sizeof rel);
    for (size_t i = 0; i < cols->n; i++) any |= !cols->v[i].announced;
    for (size_t i = 0; i < cols->n && any && !rc; i++) {
        size_t lm = member_of(s, cols->v[i].library);
        if (lm == VD_NONE) {   /* every library is one the lookup gave a file for */
            mld_failure none = { 0, NULL };
            rc = not_examined(s, mi, h, "weak-defs", &none, "a library it loads has no address");
            break;
        }
        if (!cols->v[i].announced) strs_add(&syms, cols->v[i].symbol);
        strs_add(&libs, s->c->inv->m[lm].address);
        char *q = mwd_quote(input_relative(s->c->inv, lm));
        if (!q) { rc = 4; break; }
        strs_add(&rel, q);
        free(q);
    }
    if (any && !rc) {
        rc = syms.oom || libs.oom || rel.oom ? 4 : 0;
        strs_sort(&syms);
        strs_sort(&libs);
        strs_sort(&rel);
        char *line = rc ? NULL : strs_join(&rel, " ");
        vd_finding *f = line ? vd_add(s->c->fs, addr, "weak-defs", "unannounced strong definitions", VD_BLOCKER) : NULL;
        if (!f || vd_ev_list(f, "libraries", (const char *const *)libs.v, libs.n) ||
            vd_ev_list(f, "symbols", (const char *const *)syms.v, syms.n) ||
            vd_remedy(f, VD_R_RECIPE, "announce the definitions a library also defines weakly", 0) ||
            vd_remedy_line(f, "weak-def announce-colliding %s", line))
            rc = 4;
        free(line);
    }
    strs_free(&syms);
    strs_free(&libs);
    strs_free(&rel);
    return rc;
}

static int weak_defs(rt *s, size_t mi, int h) {
    char addr[4096], subject[64], *exec_name;
    mld_opts o;
    mld_failure why = { 0, NULL };
    mwd_collisions cols;
    mwd_scan_info info;
    vd_quiet k;
    memset(&cols, 0, sizeof cols);
    if (!vd_image_address(s->c->inv, mi, h, addr, sizeof addr)) return 4;
    char *name = vd_lookup_name(s->l, mi);
    if (!name || opts_for(s, mi, h, &exec_name, &o)) { free(name); return 4; }
    vd_lookup_top(s->l, mi, h);
    o.failure = &why;
    vd_quiet_begin(&k);
    int rc = mwd_scan(name, s->c->floor, &o, NULL, 0, &cols, &info);
    vd_quiet_end(&k);
    free(name);
    free(exec_name);
    int out = 0;
    if (rc && info.unread_needed) {
        mld_failure none = { 0, NULL };
        out = plural_subject(subject, sizeof subject, info.unread_loads, "load not read, so not compared",
                             "loads not read, so not compared");
        if (!out) out = not_examined(s, mi, h, "weak-defs", &none, subject);
    } else if (rc) {
        out = not_examined(s, mi, h, "weak-defs", &why, "its exports or weak-bind stream cannot be read");
    } else {
        int unsure = info.unread_loads - info.unread_system;
        vd_finding *f;
        out = collisions(s, mi, h, addr, &cols);
        if (!out && unsure > 0) {
            out = plural_subject(subject, sizeof subject, unsure, "load not read, so not compared",
                                 "loads not read, so not compared");
            if (!out && (!(f = vd_add(s->c->fs, addr, "weak-defs", subject, VD_SPECULATIVE)) ||
                         vd_remedy(f, VD_R_NONE_KNOWN,
                                   "its definitions could not be compared; the loads check says why it was not read", 0)))
                out = 4;
        }
        if (!out && info.floor_skipped > 0) {
            out = plural_subject(subject, sizeof subject, info.floor_skipped, "floor image not compared",
                                 "floor images not compared");
            if (!out && !vd_add(s->c->fs, addr, "weak-defs", subject, VD_NOTE)) out = 4;
        }
    }
    mld_failure_clear(&why);
    mwd_collisions_free(&cols);
    return out;
}

/* ---- swift-runtime ---- */

static int swift(vd_ctx *c) {
    char addr[4096];
    for (size_t i = 0; i < c->deps.n; i++) {
        const vd_dep *d = &c->deps.d[i];
        const char *slash = strrchr(d->install, '/'), *base = slash ? slash + 1 : d->install;
        vd_finding *f;
        if (!strncmp(d->install, "/usr/lib/swift/", 15)) {
            if (!vd_image_address(c->inv, d->loader, d->h, addr, sizeof addr) ||
                !(f = vd_add(c->fs, addr, "swift-runtime", d->install, VD_BLOCKER)) || vd_ev_str(f, "status", d->status) ||
                vd_remedy(f, VD_R_BACKFILL, "needs Mavergreen's swift-runtime", 0) || vd_remedy_provider(f, "swift-runtime"))
                return 4;
        } else if (!strcmp(base, "libswiftCore.dylib") && !strcmp(d->status, "found") && d->target != VD_NONE) {
            if (!vd_image_address(c->inv, d->loader, d->h, addr, sizeof addr) ||
                !(f = vd_add(c->fs, addr, "swift-runtime", d->install, VD_NOTE)) ||
                vd_ev_str(f, "resolved_to", c->inv->m[d->target].address))
                return 4;
        }
    }
    return 0;
}

int vd_check_runtimes(vd_ctx *c) {
    const vd_inventory *inv = c->inv;
    rt s;
    int rc = 0;
    memset(&s, 0, sizeof s);
    s.c = c;
    if (!c->judged) return 0;   /* the loads check did not run */
    if (vd_lookup_new(inv, &s.l) != 0) return 4;
    size_t sl = strlen(inv->stage) + sizeof "/root";
    if (!(s.rootdir = malloc(sl))) rc = 4;
    if (!rc) {
        snprintf(s.rootdir, sl, "%s/root", inv->stage);
        if (mkdir(s.rootdir, 0700) != 0) {
            fprintf(stderr, "drydock-verdict: cannot write the stage: %s\n", strerror(errno));
            free(s.rootdir);
            s.rootdir = NULL;
            rc = VD_SAID;
        }
    }
    if (!rc && c->executable) {   /* as the loads check reads --executable */
        const char *slash = strrchr(c->executable, '/');
        size_t dl = slash ? (size_t)(slash - c->executable) : 1;
        if (!(s.exec_confine = malloc(dl + 4))) rc = 4;
        else snprintf(s.exec_confine, dl + 4, "%.*s/..", (int)dl, slash ? c->executable : ".");
    }
    for (size_t i = 0; i < inv->n && !rc; i++) {
        const vd_member *m = &inv->m[i];
        uint32_t ft = m->filetype;
        for (int h = 0; h < 2 && !rc; h++) {
            const vd_judged *j = &c->judged[2 * i + h];
            if (!(h ? m->staged_h : m->staged) || j->mode < 0) continue;
            if (j->root) rc = cxx_root(&s, i, h);
            if (!rc && (ft == MH_EXECUTE_ || ft == MH_DYLIB_ || ft == MH_BUNDLE_)) rc = weak_defs(&s, i, h);
        }
    }
    if (!rc) rc = swift(c);
    if (s.rootdir) { rmdir(s.rootdir); free(s.rootdir); }
    free(s.exec_confine);
    vd_lookup_free(s.l);
    return rc;
}
