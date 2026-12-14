#include "refusals.h"

#include <stdlib.h>
#include <string.h>

typedef struct {
    char *where, *root, *why;
    char **langs, **deps;
    size_t nlangs, ndeps;
} Line;

struct XRefusals {
    Line *lines;
    size_t n, cap;
};

static const char *const kLanguages[] = {"c", "objective-c", "c++", "objective-c++"};

static char *dup_n(const char *s, size_t n) {
    char *d = malloc(n + 1);
    if (d) { memcpy(d, s, n); d[n] = 0; }
    return d;
}

/* Adds S to the list *V of *N unless it is there: 0, or -1 out of memory. */
static int add_once(char ***v, size_t *n, const char *s) {
    size_t i;
    char **m, *d;
    for (i = 0; i < *n; i++)
        if (strcmp((*v)[i], s) == 0) return 0;
    if (!(d = dup_n(s, strlen(s)))) return -1;
    if (!(m = realloc(*v, (*n + 1) * sizeof *m))) { free(d); return -1; }
    *v = m;
    m[(*n)++] = d;
    return 0;
}

XRefusals *xr_new(void) { return calloc(1, sizeof(XRefusals)); }

void xr_free(XRefusals *x) {
    size_t i, j;
    if (!x) return;
    for (i = 0; i < x->n; i++) {
        Line *l = &x->lines[i];
        free(l->where);
        free(l->root);
        free(l->why);
        for (j = 0; j < l->nlangs; j++) free(l->langs[j]);
        for (j = 0; j < l->ndeps; j++) free(l->deps[j]);
        free(l->langs);
        free(l->deps);
    }
    free(x->lines);
    free(x);
}

int xr_add(XRefusals *x, const char *where, const char *root, const char *why) {
    const char *comma = strrchr(where, ','), *lang = NULL;
    size_t wn = strlen(where), i;
    Line *l;
    if (comma && comma[1] == ' ')
        for (i = 0; i < sizeof kLanguages / sizeof *kLanguages; i++)
            if (strcmp(comma + 2, kLanguages[i]) == 0) { lang = kLanguages[i]; wn = (size_t)(comma - where); }
    for (i = 0; i < x->n; i++) {
        l = &x->lines[i];
        if (strlen(l->where) == wn && strncmp(l->where, where, wn) == 0 && strcmp(l->root, root) == 0)
            return lang ? add_once(&l->langs, &l->nlangs, lang) : 0;
    }
    if (x->n == x->cap) {
        size_t nc = x->cap ? x->cap * 2 : 8;
        Line *m = realloc(x->lines, nc * sizeof *m);
        if (!m) return -1;
        x->lines = m;
        x->cap = nc;
    }
    l = &x->lines[x->n];
    memset(l, 0, sizeof *l);
    if (!(l->where = dup_n(where, wn)) || !(l->root = dup_n(root, strlen(root))) ||
        !(l->why = dup_n(why, strlen(why))) || (lang && add_once(&l->langs, &l->nlangs, lang))) {
        free(l->where);
        free(l->root);
        free(l->why);
        free(l->langs);
        return -1;
    }
    x->n++;
    return 0;
}

int xr_note_dependant(XRefusals *x, const char *root, const char *dependant) {
    size_t i;
    for (i = x->n; i-- > 0;)
        if (strcmp(x->lines[i].root, root) == 0) return add_once(&x->lines[i].deps, &x->lines[i].ndeps, dependant);
    return 0;
}

size_t xr_count(const XRefusals *x) { return x->n; }

int xr_print(const XRefusals *x, FILE *f) {
    size_t i, j;
    for (i = 0; i < x->n; i++) {
        const Line *l = &x->lines[i];
        if (fprintf(f, "drydock-xcode: %s", l->where) < 0) return -1;
        for (j = 0; j < l->nlangs; j++)
            if (fprintf(f, ", %s", l->langs[j]) < 0) return -1;
        if (fprintf(f, ": %s", l->why) < 0) return -1;
        for (j = 0; j < l->ndeps; j++)
            if (fprintf(f, "%s%s", j ? ", " : " (also refused through it: ", l->deps[j]) < 0) return -1;
        if (fprintf(f, "%s\n", l->ndeps ? ")" : "") < 0) return -1;
    }
    return fflush(f) || ferror(f) ? -1 : 0;
}
