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

/* The line (WHERE, ROOT) is, made if need be; *skip when ROOT is a dependant of another line at WHERE. NULL out of
 * memory, or with *skip. */
static Line *line(XRefusals *x, const char *where, const char *root, const char *why, int *skip) {
    size_t i, j;
    Line *l;
    *skip = 0;
    for (i = 0; i < x->n; i++)
        if (strcmp(x->lines[i].where, where) == 0 && strcmp(x->lines[i].root, root) == 0) return &x->lines[i];
    for (i = 0; i < x->n; i++)
        for (j = 0; strcmp(x->lines[i].where, where) == 0 && j < x->lines[i].ndeps; j++)
            if (strcmp(x->lines[i].deps[j], root) == 0) { *skip = 1; return NULL; }
    if (x->n == x->cap) {
        size_t nc = x->cap ? x->cap * 2 : 8;
        Line *m = realloc(x->lines, nc * sizeof *m);
        if (!m) return NULL;
        x->lines = m;
        x->cap = nc;
    }
    l = &x->lines[x->n];
    memset(l, 0, sizeof *l);
    if (!(l->where = dup_n(where, strlen(where))) || !(l->root = dup_n(root, strlen(root))) ||
        !(l->why = dup_n(why, strlen(why)))) {
        free(l->where);
        free(l->root);
        free(l->why);
        return NULL;
    }
    x->n++;
    return l;
}

/* LANGUAGE joins L's languages, unless L names none and was made before: it blocks every compile already. */
static int join(Line *l, int made, const char *language) {
    if (!language || (!made && !l->nlangs)) return 0;
    return add_once(&l->langs, &l->nlangs, language);
}

int xr_add(XRefusals *x, const char *where, const char *language, const char *root, const char *why) {
    size_t n = x->n;
    int skip;
    Line *l = line(x, where, root, why, &skip);
    if (!l) return skip ? 0 : -1;
    return join(l, x->n > n, language);
}

int xr_add_all(XRefusals *to, const XRefusals *from, const char *language, const char *prefix) {
    size_t i, j, n;
    int skip;
    for (i = 0; i < from->n; i++) {
        const Line *f = &from->lines[i];
        char *why = malloc(strlen(prefix) + strlen(f->why) + 1);
        Line *l;
        if (!why) return -1;
        sprintf(why, "%s%s", prefix, f->why);
        n = to->n;
        l = line(to, f->where, f->root, why, &skip);
        free(why);
        if (!l) {
            if (skip) continue;
            return -1;
        }
        if (join(l, to->n > n, language)) return -1;
        for (j = 0; j < f->nlangs; j++)
            if (join(l, to->n > n, f->langs[j])) return -1;
        for (j = 0; j < f->ndeps; j++)
            if (add_once(&l->deps, &l->ndeps, f->deps[j])) return -1;
    }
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
