/* Argument 0 of a method the artifact compiles: an instance of its class or a subclass ("-"), or that class
 * object or a subclass's ("+").
 *
 * An implementation is typed when its type encoding is read and its result is not returned in memory (then argument
 * 0 is the result buffer), exactly one method list of the artifact (a class's, a metaclass's or a
 * category's) names it, and nothing else in the image refers into it: its method list entry's implementation
 * pointer is the one reference allowed, and a branch inside it to anywhere but its entry. A direct call, a jump
 * to it, a second pointer in data, bytes the reader could not decode that may encode one, or an exported symbol
 * inside it, which another image may call, leave it untyped, as does an image that is not position-independent
 * and an artifact with two x86_64 slices, whose references are measured in one. Its extent runs from its address to the next function start.
 *
 * A helper is typed the same way: a function whose every reference is a direct call or tail jump (OBJC_EV_SELF_CALL) from such
 * an implementation, or from a verified schema-2 group's member (objc_group_imp_at), passing the caller's own
 * argument 0 as its argument 0, every caller of one class and kind. A helper's own callees are not followed.
 *
 * classify.c uses the type only to close a send: a typed send whose verdict would not be floor-supported, guarded
 * or provided is judged as it was untyped. */
#include "report.h"
#include <mach-o/nlist.h>
#include <stdlib.h>
#include <string.h>

typedef struct { const ObjcAnalysis *a; ObjcSelfImp *imps; size_t n; } Refs;

/* The method list entry implementation pointer slot naming imp k, by the list's standard 24-byte entries. */
static int list_slot(const Refs *w, size_t k, uint64_t site) {
    const ObjcSelfImp *m = &w->imps[k];
    uint64_t off;
    size_t i, entries = 0;
    if (site < m->list + 8) return 0;
    off = site - m->list - 8;
    for (i = 0; i < w->a->n_evidence; i++) {
        const ObjcEvidence *e = &w->a->evidence[i];
        if (e->kind == OBJC_EV_METHOD_DEF && e->address == m->list && !strcmp(e->slice, m->slice)) entries++;
    }
    return off % 24 == 16 && off / 24 < entries;
}

/* Whether the call or jump at site to fn is an OBJC_EV_SELF_CALL. */
static int self_call(const ObjcAnalysis *a, const char *slice, uint64_t site, uint64_t fn) {
    size_t i;
    for (i = 0; i < a->n_evidence; i++) {
        const ObjcEvidence *e = &a->evidence[i];
        if (e->kind == OBJC_EV_SELF_CALL && e->address == site && e->target == fn && !strcmp(e->slice, slice)) return 1;
    }
    return 0;
}

static int imp_ref(void *ctx, uint64_t site, uint64_t target, int kind) {
    Refs *w = ctx;
    size_t k;
    for (k = 0; k < w->n; k++) {
        ObjcSelfImp *m = &w->imps[k];
        if (target < m->lo || target >= m->hi) continue;
        if (kind == OBJC_REF_BRANCH && site >= m->lo && site < m->hi && target != m->lo) continue;
        if (m->helper && kind == OBJC_REF_BRANCH && target == m->lo && self_call(w->a, m->slice, site, m->lo)) continue;
        if (kind == OBJC_REF_POINTER && target == m->lo && list_slot(w, k, site)) continue;
        m->untyped = 1;
    }
    return 0;
}

/* The class and kind argument 0 of the implementation containing site has, from v[0, nimps) or a verified group;
 * 0 when untyped. */
static int caller_type(const ObjcAnalysis *a, const ObjcSelfImp *v, size_t nimps, const char *slice, uint64_t site,
                       const char **owner, const char **kind) {
    const ObjcProvider *g;
    size_t i, k;
    for (i = 0; i < nimps; i++)
        if (!v[i].untyped && site >= v[i].lo && site < v[i].hi && !strcmp(v[i].slice, slice)) {
            *owner = v[i].owner; *kind = v[i].kind;
            return 1;
        }
    if ((g = objc_group_imp_at(a, site, &k))) { *owner = g->cls; *kind = g->methods[k].kind; return 1; }
    return 0;
}

int objc_method_selves(ObjcAnalysis *a) {
    ObjcImage *im = NULL;
    ObjcSelfImp *v = NULL;
    uint64_t *ranges = NULL;
    size_t i, j, n = 0, nimps, nf, f;
    Refs w;
    int rc;
    for (i = 0; i < a->n_evidence; i++)
        if ((a->evidence[i].kind == OBJC_EV_METHOD_DEF && !a->evidence[i].image && a->evidence[i].target) ||
            a->evidence[i].kind == OBJC_EV_SELF_CALL)
            n++;
    if (!n) return OBJC_OK;
    {
        const char *one = NULL;
        for (i = 0; i < a->n_evidence; i++) {
            const ObjcEvidence *e = &a->evidence[i];
            if ((e->kind != OBJC_EV_METHOD_DEF && e->kind != OBJC_EV_SELF_CALL) || e->image) continue;
            if (!one) one = e->slice;
            else if (strcmp(one, e->slice)) return OBJC_OK;
        }
    }
    if ((rc = objc_image_open(a, a->artifact_path, &im))) return rc;
    if (!(v = calloc(n, sizeof *v)) || !(ranges = calloc(2 * n, sizeof *ranges))) {
        free(v); objc_image_close(im);
        return objc_fail(a, "out-of-memory", NULL, 0, "method selves");
    }
    n = 0;
    nf = objc_image_nfunctions(im);
    for (i = 0; i < a->n_evidence; i++) {
        const ObjcEvidence *e = &a->evidence[i];
        if (e->kind != OBJC_EV_METHOD_DEF || e->image || !e->target || !e->owner || !e->method_kind) continue;
        for (j = 0; j < n && v[j].lo != e->target; j++) ;
        if (j < n) { v[j].untyped = 1; continue; }   /* named by a second method list */
        v[n].lo = e->target; v[n].list = e->address; v[n].slice = e->slice;
        v[n].owner = e->owner; v[n].kind = e->method_kind;
        if (!e->types || objc_encoding_memory_result(e->types) >= 0) v[n].untyped = 1;   /* argument 0 may be a result buffer */
        for (f = 0; f < nf && objc_image_function(im, f) <= e->target; f++) ;
        if (!f || f == nf || objc_image_function(im, f - 1) != e->target) v[n].untyped = 1;   /* no extent measured */
        else v[n].hi = objc_image_function(im, f);
        ranges[2 * n] = v[n].lo; ranges[2 * n + 1] = v[n].hi ? v[n].hi : v[n].lo + 1;
        n++;
    }
    nimps = n;
    for (i = 0; i < a->n_evidence; i++) {   /* helpers: each function a self call reaches that is no implementation */
        const ObjcEvidence *e = &a->evidence[i];
        if (e->kind != OBJC_EV_SELF_CALL) continue;
        for (j = 0; j < n && !(v[j].lo == e->target && !strcmp(v[j].slice, e->slice)); j++) ;
        if (j < n) continue;
        v[n].lo = e->target; v[n].slice = e->slice; v[n].helper = 1;
        for (f = 0; f < nf && objc_image_function(im, f) <= e->target; f++) ;
        if (!f || f == nf || objc_image_function(im, f - 1) != e->target) v[n].untyped = 1;
        else v[n].hi = objc_image_function(im, f);
        ranges[2 * n] = v[n].lo; ranges[2 * n + 1] = v[n].hi ? v[n].hi : v[n].lo + 1;
        n++;
    }
    {
        uint8_t t;
        uint64_t val;
        for (i = 0; objc_image_nlist(im, i, &t, &val); i++)
            if (!(t & N_STAB) && (t & N_TYPE) == N_SECT && (t & N_EXT) && !(t & N_PEXT))
                for (j = 0; j < n; j++)
                    if (val >= v[j].lo && val < (v[j].hi ? v[j].hi : v[j].lo + 1)) v[j].untyped = 1;
    }
    w.a = a; w.imps = v; w.n = n;
    if (objc_image_refs(im, ranges, n, imp_ref, &w) < 0)
        for (i = 0; i < n; i++) v[i].untyped = 1;
    objc_image_close(im);
    free(ranges);
    for (j = nimps; j < n; j++) {   /* every caller agrees on its argument 0's class and kind */
        const char *owner = NULL, *kind = NULL, *o = NULL, *k = NULL;
        for (i = 0; i < a->n_evidence && !v[j].untyped; i++) {
            const ObjcEvidence *e = &a->evidence[i];
            if (e->kind != OBJC_EV_SELF_CALL || e->target != v[j].lo || strcmp(e->slice, v[j].slice)) continue;
            if (!caller_type(a, v, nimps, e->slice, e->address, &o, &k) || (owner && (strcmp(owner, o) || strcmp(kind, k))))
                v[j].untyped = 1;
            owner = o; kind = k;
        }
        if (!owner) v[j].untyped = 1;
        v[j].owner = owner; v[j].kind = kind;
    }
    a->self_imps = v; a->n_self_imps = n;
    return OBJC_OK;
}

const ObjcSelfImp *objc_self_imp_at(const ObjcAnalysis *a, const char *slice, uint64_t va) {
    size_t i;
    for (i = 0; i < a->n_self_imps; i++) {
        const ObjcSelfImp *m = &a->self_imps[i];
        if (!m->untyped && va >= m->lo && va < m->hi && !strcmp(m->slice, slice)) return m;
    }
    return NULL;
}
