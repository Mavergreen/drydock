/* Argument 0 of a method the artifact compiles: an instance of its class or a subclass ("-"), or that class
 * object or a subclass's ("+").
 *
 * An implementation is typed when exactly one method list of the artifact (a class's, a metaclass's or a
 * category's) names it, and nothing else in the image refers into it: its method list entry's implementation
 * pointer is the one reference allowed, and a branch inside it to anywhere but its entry. A direct call, a jump
 * to it, a second pointer in data, or bytes the reader could not decode that may encode one leave it untyped, as
 * does an image that is not position-independent. Its extent runs from its address to the next function start.
 *
 * classify.c uses the type only to close a send: a typed send whose verdict would not be floor-supported, guarded
 * or provided is judged as it was untyped. */
#include "report.h"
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

static int imp_ref(void *ctx, uint64_t site, uint64_t target, int kind) {
    Refs *w = ctx;
    size_t k;
    for (k = 0; k < w->n; k++) {
        ObjcSelfImp *m = &w->imps[k];
        if (target < m->lo || target >= m->hi) continue;
        if (kind == OBJC_REF_BRANCH && site >= m->lo && site < m->hi && target != m->lo) continue;
        if (kind == OBJC_REF_POINTER && target == m->lo && list_slot(w, k, site)) continue;
        m->untyped = 1;
    }
    return 0;
}

int objc_method_selves(ObjcAnalysis *a) {
    ObjcImage *im = NULL;
    ObjcSelfImp *v = NULL;
    uint64_t *ranges = NULL;
    size_t i, j, n = 0, nf, f;
    Refs w;
    int rc;
    for (i = 0; i < a->n_evidence; i++)
        if (a->evidence[i].kind == OBJC_EV_METHOD_DEF && !a->evidence[i].image && a->evidence[i].target) n++;
    if (!n) return OBJC_OK;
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
        for (f = 0; f < nf && objc_image_function(im, f) <= e->target; f++) ;
        if (!f || f == nf || objc_image_function(im, f - 1) != e->target) v[n].untyped = 1;   /* no extent measured */
        else v[n].hi = objc_image_function(im, f);
        ranges[2 * n] = v[n].lo; ranges[2 * n + 1] = v[n].hi ? v[n].hi : v[n].lo + 1;
        n++;
    }
    w.a = a; w.imps = v; w.n = n;
    if (objc_image_refs(im, ranges, n, imp_ref, &w) < 0)
        for (i = 0; i < n; i++) v[i].untyped = 1;
    objc_image_close(im);
    free(ranges);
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
