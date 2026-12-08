/* plist_dump.c -- see plist_dump.h. */

#include "plist_dump.h"

#include <stdlib.h>
#include <string.h>

typedef struct {
    char *p;
    size_t n, cap;
} Path;

typedef struct {
    const uint8_t *k;
    size_t n, i;
} Key;

static int path_put(Path *pa, char c) {
    if (pa->n == pa->cap) {
        size_t cap = pa->cap ? pa->cap * 2 : 256;
        char *m;
        if (cap < pa->cap || !(m = realloc(pa->p, cap))) return -2;
        pa->p = m;
        pa->cap = cap;
    }
    pa->p[pa->n++] = c;
    return 0;
}

static const char *escaped(uint8_t c) {
    switch (c) {
    case '%': return "%25";
    case '/': return "%2F";
    case '\t': return "%09";
    case '\n': return "%0A";
    default: return NULL;
    }
}

static int path_esc(Path *pa, const uint8_t *s, size_t n) {
    size_t i;
    const char *e;
    for (i = 0; i < n; i++) {
        if ((e = escaped(s[i]))) {
            if (path_put(pa, e[0]) || path_put(pa, e[1]) || path_put(pa, e[2])) return -2;
        } else if (path_put(pa, (char)s[i]))
            return -2;
    }
    return 0;
}

static void out_esc(FILE *out, const uint8_t *s, size_t n) {
    size_t i;
    const char *e;
    for (i = 0; i < n; i++) {
        if ((e = escaped(s[i]))) fputs(e, out);
        else putc(s[i], out);
    }
}

static void line(FILE *out, const Path *pa, const char *type) {
    fwrite(pa->p, 1, pa->n, out);
    putc('\t', out);
    fputs(type, out);
    putc('\t', out);
}

static int by_bytes(const void *a, const void *b) {
    const Key *x = a, *y = b;
    size_t n = x->n < y->n ? x->n : y->n;
    int c = n ? memcmp(x->k, y->k, n) : 0;
    if (c) return c;
    if (x->n != y->n) return x->n < y->n ? -1 : 1;
    return x->i < y->i ? -1 : x->i > y->i;
}

static int dump(const BpNode *v, Path *pa, int deep, FILE *out) {
    size_t i, n, save = pa->n;
    const uint8_t *s;
    Key *keys;
    char ix[32];
    int rc = 0;
    switch (bp_type(v)) {
    case BP_STRING:
        s = bp_bytes(v, &n);
        line(out, pa, "string");
        out_esc(out, s, n);
        putc('\n', out);
        return 0;
    case BP_DATA:
        s = bp_bytes(v, &n);
        line(out, pa, "data");
        for (i = 0; i < n; i++) fprintf(out, "%02x", s[i]);
        putc('\n', out);
        return 0;
    case BP_ARRAY:
        if (!(n = bp_count(v))) { line(out, pa, "empty-array"); putc('\n', out); return 0; }
        for (i = 0; i < n && !rc; i++) {
            snprintf(ix, sizeof ix, "%lu", (unsigned long)i);
            if ((deep && path_put(pa, '/')) || path_esc(pa, (const uint8_t *)ix, strlen(ix))) rc = -2;
            else rc = dump(bp_at(v, i), pa, 1, out);
            pa->n = save;
        }
        return rc;
    case BP_DICT:
        if (!(n = bp_count(v))) { line(out, pa, "empty-dict"); putc('\n', out); return 0; }
        if (n > (size_t)-1 / sizeof *keys || !(keys = malloc(n * sizeof *keys))) return -2;
        for (i = 0; i < n; i++) {
            keys[i].k = bp_bytes(bp_key_at(v, i), &keys[i].n);
            keys[i].i = i;
        }
        qsort(keys, n, sizeof *keys, by_bytes);
        for (i = 0; i < n && !rc; i++) {
            if ((deep && path_put(pa, '/')) || path_esc(pa, keys[i].k, keys[i].n)) rc = -2;
            else rc = dump(bp_value_at(v, keys[i].i), pa, 1, out);
            pa->n = save;
        }
        free(keys);
        return rc;
    default:
        return -1;
    }
}

int plist_dump(const BpNode *root, FILE *out) {
    Path pa = { NULL, 0, 0 };
    int rc = root ? dump(root, &pa, 0, out) : -1;
    free(pa.p);
    if (fflush(out) || ferror(out)) return rc == -2 ? -2 : -1;
    return rc;
}
