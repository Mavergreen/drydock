/* platform: strdup under -std=c99 on glibc */
#define _XOPEN_SOURCE 700
#include "finding.h"
#include "jcs.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

struct vd_findings {
    vd_finding **f;
    size_t n, cap;
};

vd_findings *vd_findings_new(void) { return calloc(1, sizeof(vd_findings)); }

static char *dup0(const char *s) { return s ? strdup(s) : NULL; }

static void free_remedy(vd_remedy_t *r) {
    free(r->text);
    free(r->tool);
    free(r->provider);
    for (size_t i = 0; i < r->nlines; i++) free(r->lines[i]);
    free(r->lines);
}

static void free_finding(vd_finding *f) {
    if (!f) return;
    free(f->address);
    free(f->check);
    free(f->subject);
    for (size_t i = 0; i < f->nev; i++) {
        free(f->ev[i].key);
        for (size_t k = 0; k < f->ev[i].n; k++) free(f->ev[i].values[k]);
        free(f->ev[i].values);
    }
    free(f->ev);
    for (size_t i = 0; i < f->nrem; i++) free_remedy(&f->rem[i]);
    free(f->rem);
    free(f);
}

void vd_findings_free(vd_findings *fs) {
    if (!fs) return;
    for (size_t i = 0; i < fs->n; i++) free_finding(fs->f[i]);
    free(fs->f);
    free(fs);
}

vd_finding *vd_add(vd_findings *fs, const char *address, const char *check, const char *subject, vd_severity s) {
    if (fs->n == fs->cap) {
        size_t cap = fs->cap ? fs->cap * 2 : 64;
        vd_finding **nf = realloc(fs->f, cap * sizeof *nf);
        if (!nf) return NULL;
        fs->f = nf;
        fs->cap = cap;
    }
    vd_finding *f = calloc(1, sizeof *f);
    if (!f) return NULL;
    f->address = dup0(address);
    f->check = dup0(check);
    f->subject = dup0(subject);
    if (!f->address || !f->check || !f->subject) { free_finding(f); return NULL; }
    f->severity = s;
    f->order = fs->n;
    fs->f[fs->n++] = f;
    return f;
}

static vd_evidence *new_ev(vd_finding *f, const char *key) {
    for (size_t i = 0; i < f->nev; i++)
        if (!strcmp(f->ev[i].key, key)) return NULL;
    vd_evidence *ne = realloc(f->ev, (f->nev + 1) * sizeof *ne);
    if (!ne) return NULL;
    f->ev = ne;
    vd_evidence *e = &f->ev[f->nev];
    memset(e, 0, sizeof *e);
    if (!(e->key = strdup(key))) return NULL;
    f->nev++;
    return e;
}

static int hex_of(const char *s, char **out) {
    size_t n = strlen(s);
    char *h = malloc(2 * n + 1);
    if (!h) return -1;
    for (size_t i = 0; i < n; i++) snprintf(h + 2 * i, 3, "%02x", (unsigned char)s[i]);
    h[2 * n] = '\0';
    *out = h;
    return 0;
}

int vd_ev_str(vd_finding *f, const char *key, const char *value) {
    if (!f || !key || !value) return -1;
    vd_evidence *e = new_ev(f, key);
    if (!e || !(e->values = malloc(sizeof *e->values)) || !(e->values[0] = strdup(value))) return -1;
    e->n = 1;
    if (!jcs_utf8_valid(value, strlen(value))) {
        size_t kl = strlen(key);
        char *hk = malloc(kl + 5), *hv;
        if (!hk) return -1;
        memcpy(hk, key, kl);
        memcpy(hk + kl, "_hex", 5);
        int rc = hex_of(value, &hv) ? -1 : vd_ev_str(f, hk, hv);
        if (rc == 0) free(hv);
        free(hk);
        return rc;
    }
    return 0;
}

int vd_ev_list(vd_finding *f, const char *key, const char *const *values, size_t n) {
    if (!f || !key) return -1;
    vd_evidence *e = new_ev(f, key);
    if (!e) return -1;
    e->list = 1;
    if (!(e->values = calloc(n ? n : 1, sizeof *e->values))) return -1;
    for (size_t i = 0; i < n; i++) {
        if (!(e->values[i] = strdup(values[i]))) return -1;
        e->n = i + 1;
    }
    return 0;
}

int vd_ev_unreported(vd_finding *f, const char *key, const char *value) {
    if (!f || !key || !value) return -1;
    vd_evidence *e = new_ev(f, key);
    if (!e || !(e->values = malloc(sizeof *e->values)) || !(e->values[0] = strdup(value))) return -1;
    e->n = 1;
    e->unreported = 1;
    return 0;
}

static int add_remedy(vd_finding *f, vd_remedy_kind k, const char *text, int speculative) {
    vd_remedy_t *nr = realloc(f->rem, (f->nrem + 1) * sizeof *nr);
    if (!nr) return -1;
    f->rem = nr;
    vd_remedy_t *r = &f->rem[f->nrem];
    memset(r, 0, sizeof *r);
    r->kind = k;
    r->speculative = speculative != 0;
    if (!(r->text = strdup(text ? text : ""))) return -1;
    f->nrem++;
    return 0;
}

int vd_remedy(vd_finding *f, vd_remedy_kind k, const char *text, int speculative) {
    if (!f || f->nrem) return -1;
    return add_remedy(f, k, text, speculative);
}

int vd_remedy_alt(vd_finding *f, vd_remedy_kind k, const char *text, int speculative) {
    if (!f || !f->nrem) return -1;
    return add_remedy(f, k, text, speculative);
}

int vd_remedy_line(vd_finding *f, const char *fmt, ...) {
    if (!f || !f->nrem) return -1;
    vd_remedy_t *r = &f->rem[f->nrem - 1];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(NULL, 0, fmt, ap);
    va_end(ap);
    if (n < 0) return -1;
    char *s = malloc((size_t)n + 1);
    if (!s) return -1;
    va_start(ap, fmt);
    vsnprintf(s, (size_t)n + 1, fmt, ap);
    va_end(ap);
    char **nl = realloc(r->lines, (r->nlines + 1) * sizeof *nl);
    if (!nl) { free(s); return -1; }
    r->lines = nl;
    r->lines[r->nlines++] = s;
    return 0;
}

static int set_field(vd_finding *f, int which, const char *v) {
    if (!f || !f->nrem || !v) return -1;
    vd_remedy_t *r = &f->rem[f->nrem - 1];
    char **slot = which ? &r->provider : &r->tool;
    char *c = strdup(v);
    if (!c) return -1;
    free(*slot);
    *slot = c;
    return 0;
}
int vd_remedy_tool(vd_finding *f, const char *tool) { return set_field(f, 0, tool); }
int vd_remedy_provider(vd_finding *f, const char *p) { return set_field(f, 1, p); }

void vd_lowered(vd_finding *f) { if (f) f->lowered = 1; }

void vd_lowered_at(vd_findings *fs, const char *address) {
    for (size_t i = 0; i < fs->n; i++)
        if (!strcmp(fs->f[i]->address, address)) fs->f[i]->lowered = 1;
}

size_t vd_count(const vd_findings *fs, vd_severity s) {
    size_t c = 0;
    for (size_t i = 0; i < fs->n; i++) c += fs->f[i]->severity == s;
    return c;
}

size_t vd_findings_n(const vd_findings *fs) { return fs->n; }
const vd_finding *vd_finding_at(const vd_findings *fs, size_t i) { return i < fs->n ? fs->f[i] : NULL; }
vd_finding *vd_finding_edit(vd_findings *fs, size_t i) { return i < fs->n ? fs->f[i] : NULL; }

static int key_cmp(const void *a, const void *b) {
    const vd_finding *x = *(vd_finding *const *)a, *y = *(vd_finding *const *)b;
    int c = strcmp(x->address, y->address);
    if (!c) c = strcmp(x->check, y->check);
    if (!c) c = strcmp(x->subject, y->subject);
    return c ? c : (x->order > y->order) - (x->order < y->order);
}

static int same_key(const vd_finding *x, const vd_finding *y) {
    return !strcmp(x->address, y->address) && !strcmp(x->check, y->check) && !strcmp(x->subject, y->subject);
}

int vd_findings_sort(vd_findings *fs) {
    for (;;) {
        qsort(fs->f, fs->n, sizeof *fs->f, key_cmp);
        int renamed = 0;
        for (size_t i = 0; i < fs->n;) {
            size_t j = i + 1;
            while (j < fs->n && same_key(fs->f[i], fs->f[j])) j++;
            for (size_t k = i + 1; k < j; k++) {
                const char *s = fs->f[k]->subject;
                size_t l = strlen(s);
                char *ns = malloc(l + 24);
                if (!ns) return -1;
                snprintf(ns, l + 24, "%s #%zu", s, k - i + 1);
                free(fs->f[k]->subject);
                fs->f[k]->subject = ns;
                renamed = 1;
            }
            i = j;
        }
        if (!renamed) return 0;
    }
}

const char *vd_severity_name(vd_severity s) {
    return s == VD_BLOCKER ? "blocker" : s == VD_SPECULATIVE ? "speculative" : "note";
}

const char *vd_remedy_name(vd_remedy_kind k) {
    static const char *const n[] = { "none", "retarget", "recipe", "tool", "back-fill", "rebuild", "none-known" };
    return (unsigned)k <= VD_R_NONE_KNOWN ? n[k] : "none";
}
