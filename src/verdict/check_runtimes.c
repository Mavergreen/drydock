/* Check 9: C++ and Swift runtimes, and weak-definition collisions, each image read through the lookup (lookup.h) in
 * the context the loads check judged it in. */
/* platform: strdup under -std=c99 on glibc */
#define _XOPEN_SOURCE 700
#include "checks.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "lookup.h"
#include "rewrite.h"
#include "weakdef.h"

#define MH_EXECUTE_ 0x2u
#define MH_DYLIB_ 0x6u
#define MH_BUNDLE_ 0x8u

typedef struct { char **v; size_t n, cap; int oom; } strs;

typedef struct {
    vd_ctx *c;
    vd_lookup *l;
    vd_resolve env;
    strs *floor_of;   /* [input]: the floor images its images were not compared with */
    size_t *floor_n;  /* [input]: how many of its images were */
} rt;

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

/* Why mld failed for image MI, said as the loads check says it: its fixed phrase (FALLBACK when it said none), after
 * the address of the member it failed at when that is another one, which is then in AT too; else AT is "". */
static void why_of(const rt *s, size_t mi, const mld_failure *f, const char *fallback, char *why, size_t n, char at[4096]) {
    size_t lm = f->name ? member_of(s, f->name) : VD_NONE;
    const char *text = f->why || !fallback ? mld_why_text(f->why ? f->why : MLD_WHY_OTHER) : fallback;
    if (lm != VD_NONE && lm != mi && vd_image_address(s->c->inv, lm, 0, at, 4096))
        snprintf(why, n, "%s: %s", at, text);
    else {
        at[0] = '\0';
        snprintf(why, n, "%s", text);
    }
}

/* Whether the loads check already blocks at ADDRESS: with an examined finding of its own (SUBJECT NULL), or with its
 * finding for the load SUBJECT. */
static int loads_blocks(const vd_ctx *c, const char *address, const char *subject) {
    for (size_t i = 0; i < vd_findings_n(c->fs); i++) {
        const vd_finding *f = vd_finding_at(c->fs, i);
        if (f->severity != VD_BLOCKER || strcmp(f->address, address)) continue;
        if (subject ? !strcmp(f->check, "loads") && !strcmp(f->subject, subject)
                    : !strcmp(f->check, "examined") && !strncmp(f->subject, "loads: ", 7))
            return 1;
    }
    return 0;
}

/* What CHECK could not judge at ADDRESS for a cause the loads blocker at each of AT already names: speculative, so one
 * cause is one blocker. 0, or 4. */
static int cite_loads(vd_ctx *c, const char *address, const char *check, const char *subject, const strs *at,
                      const char *why_at, const char *text) {
    vd_finding *f = vd_add(c->fs, address, check, subject, VD_SPECULATIVE);
    return !f || (why_at[0] && vd_ev_unreported(f, "why_at", why_at)) || vd_ev_list(f, "loads_finding_at", (const char *const *)at->v, at->n) || vd_remedy(f, VD_R_TOOL, text, 0) ||
           vd_remedy_tool(f, "drydock-verdict") ? 4 : 0;
}

static const char UNREAD_REMEDY[] = "the loads finding for each says how to supply it; drydock-verdict then compares it";
static const char FAILED_REMEDY[] = "the loads finding says why its loads cannot be read; drydock-verdict then reads them";

/* The graph of the image at ADDR could not be read, for WHY: speculative, LEAD and WHY, citing the loads check's own
 * examined blocker there; examined when there is none. 0, or 4. */
static int graph_failed(rt *s, const char *addr, const char *check, const char *lead, const char *why,
                        const char *why_at) {
    char subject[4500];
    if (!loads_blocks(s->c, addr, NULL)) return vd_not_examined_at(s->c, addr, check, why, why_at[0] ? why_at : NULL);
    strs at = { NULL, 0, 0, 0 };
    strs_add(&at, addr);
    snprintf(subject, sizeof subject, "%s: %s", lead, why);
    int rc = at.oom ? 4 : cite_loads(s->c, addr, check, subject, &at, why_at, FAILED_REMEDY);
    strs_free(&at);
    return rc;
}

/* The options the loads check resolved image MI (H) with. 0, or 4 out of memory. */
static int opts_for(const rt *s, size_t mi, int h, char **exec_name, mld_opts *o) {
    const vd_judged *j = &s->c->judged[2 * mi + h];
    return vd_resolve_opts(s->c, &s->env, s->l, j->mode, j->exec_mi, exec_name, o);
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
    else if (rc == MLD_MALFORMED || rc == MLD_UNREADABLE) {
        char text[4400], at[4096];
        why_of(s, mi, &why, NULL, text, sizeof text, at);
        out = vd_image_address(s->c->inv, mi, h, addr, sizeof addr)
                  ? graph_failed(s, addr, "cxx-runtimes", "not counted", text, at) : 4;
    }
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

static int collisions(rt *s, const char *addr, const mwd_collisions *cols) {
    strs syms, libs, rel;
    int any = 0, rc = 0;
    memset(&syms, 0, sizeof syms);
    memset(&libs, 0, sizeof libs);
    memset(&rel, 0, sizeof rel);
    for (size_t i = 0; i < cols->n; i++) any |= !cols->v[i].announced;
    for (size_t i = 0; i < cols->n && any && !rc; i++) {
        size_t lm = member_of(s, cols->v[i].library);
        if (lm == VD_NONE) {   /* every library is one the lookup gave a file for */
            rc = vd_not_examined(s->c, addr, "weak-defs", "a library it loads has no address");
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

/* What one image's scan saw: the floor images, and the loader and install name of each load that failed the call. */
typedef struct { strs floor, loaders, installs; } seen;

static void seen_row(const mld_row *r, int needed, void *ctx) {
    seen *x = ctx;
    if (!needed) { strs_add(&x->floor, r->path); return; }
    strs_add(&x->loaders, r->loader);
    strs_add(&x->installs, r->install_name);
}

/* The loads that failed the call at the image at ADDR (member MI): when the loads check blocks each at its loader,
 * speculative citing those; else examined. 0, or 4. */
static int unread_needed(rt *s, size_t mi, const char *addr, const mwd_scan_info *info, const seen *x) {
    char subject[64], at[4096];
    strs where = { NULL, 0, 0, 0 };
    int cited = 1, rc;
    if (plural_subject(subject, sizeof subject, info->unread_needed, "load not read, so not compared",
                       "loads not read, so not compared"))
        return 4;
    for (size_t i = 0; i < x->loaders.n && cited; i++) {
        size_t lm = member_of(s, x->loaders.v[i]);
        const char *la = lm == mi ? addr : lm != VD_NONE && vd_image_address(s->c->inv, lm, 0, at, sizeof at) ? at : NULL;
        int found = 0;
        for (size_t k = 0; la && k < x->installs.n && !found; k++) found = loads_blocks(s->c, la, x->installs.v[k]);
        if ((cited = found)) strs_add(&where, la);
    }
    if (where.oom) rc = 4;
    else if (cited && where.n) {
        strs_sort(&where);
        rc = cite_loads(s->c, addr, "weak-defs", subject, &where, "", UNREAD_REMEDY);
    } else rc = vd_not_examined(s->c, addr, "weak-defs", subject);
    strs_free(&where);
    return rc;
}

static int weak_defs(rt *s, size_t mi, int h) {
    char addr[4096], subject[64], *exec_name;
    mld_opts o;
    mld_failure why = { 0, NULL };
    mwd_collisions cols;
    mwd_scan_info info;
    seen x;
    vd_quiet k;
    memset(&cols, 0, sizeof cols);
    memset(&info, 0, sizeof info);
    memset(&x, 0, sizeof x);
    info.row = seen_row;
    info.row_ctx = &x;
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
    if (x.floor.oom || x.loaders.oom || x.installs.oom || rc == MR_FAIL) {
        out = 4;   /* out of memory: the run's failure, which the driver says, never the image's */
    } else if (rc && info.graph_failed) {
        char text[4400], at[4096];
        why_of(s, mi, &why, NULL, text, sizeof text, at);
        out = graph_failed(s, addr, "weak-defs", "not compared", text, at);
    } else if (rc && info.unread_needed) {
        out = unread_needed(s, mi, addr, &info, &x);
    } else if (rc) {
        out = vd_not_examined(s->c, addr, "weak-defs", "its exports or weak-bind stream cannot be read");
    } else {
        int unsure = info.unread_loads - info.unread_system;
        vd_finding *f;
        out = collisions(s, addr, &cols);
        if (!out && unsure > 0) {
            out = plural_subject(subject, sizeof subject, unsure, "load not read, so not compared",
                                 "loads not read, so not compared");
            if (!out && (!(f = vd_add(s->c->fs, addr, "weak-defs", subject, VD_SPECULATIVE)) ||
                         vd_remedy(f, VD_R_NONE_KNOWN,
                                   "its definitions could not be compared; the loads check says why it was not read", 0)))
                out = 4;
        }
        if (!out && x.floor.n) {   /* said once for each INPUT, after every image */
            size_t in = s->c->inv->m[mi].input;
            for (size_t i = 0; i < x.floor.n; i++) strs_add(&s->floor_of[in], x.floor.v[i]);
            s->floor_n[in]++;
            if (s->floor_of[in].oom) out = 4;
        }
    }
    mld_failure_clear(&why);
    mwd_collisions_free(&cols);
    strs_free(&x.floor);
    strs_free(&x.loaders);
    strs_free(&x.installs);
    return out;
}

/* One note for each INPUT: how many floor images its images were not compared with, and how many images. */
static int floor_notes(rt *s) {
    const vd_inventory *inv = s->c->inv;
    char subject[64], count[32];
    for (size_t k = 0; k < inv->ninputs; k++) {
        vd_finding *f;
        if (!s->floor_n[k]) continue;
        snprintf(count, sizeof count, "%zu", s->floor_n[k]);
        if (plural_subject(subject, sizeof subject, (int)s->floor_of[k].n, "floor image not compared",
                           "floor images not compared") ||
            !(f = vd_add(s->c->fs, inv->m[inv->inputs[k]].address, "weak-defs", subject, VD_NOTE)) ||
            vd_ev_str(f, "images", count))
            return 4;
    }
    return 0;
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
    size_t ni = inv->ninputs ? inv->ninputs : 1;
    if (!(s.floor_of = calloc(ni, sizeof *s.floor_of)) || !(s.floor_n = calloc(ni, sizeof *s.floor_n)) ||
        vd_lookup_new(inv, &s.l) != 0)
        rc = 4;
    if (!rc) rc = vd_resolve_open(c, &s.env);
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
    if (!rc) rc = floor_notes(&s);
    if (!rc) rc = swift(c);
    vd_resolve_close(&s.env);
    vd_lookup_free(s.l);
    for (size_t k = 0; s.floor_of && k < ni; k++) strs_free(&s.floor_of[k]);
    free(s.floor_of);
    free(s.floor_n);
    return rc;
}
