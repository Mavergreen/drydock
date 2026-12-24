/* platform: strdup under -std=c99 on glibc */
#define _XOPEN_SOURCE 700
#include "jcs.h"

#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { J_OBJ, J_ARR, J_STR, J_INT, J_BOOL, J_NULL };

struct jcs {
    int t;
    int64_t i;
    char *s;            /* J_STR's bytes */
    size_t n, cap;      /* J_STR: length; J_OBJ, J_ARR: members */
    char **keys;
    jcs **v;
};

static jcs *mk(int t) {
    jcs *j = calloc(1, sizeof *j);
    if (j) j->t = t;
    return j;
}

jcs *jcs_obj(void) { return mk(J_OBJ); }
jcs *jcs_arr(void) { return mk(J_ARR); }
jcs *jcs_null(void) { return mk(J_NULL); }
jcs *jcs_bool(int b) { jcs *j = mk(J_BOOL); if (j) j->i = b != 0; return j; }
jcs *jcs_int(int64_t v) { jcs *j = mk(J_INT); if (j) j->i = v; return j; }

jcs *jcs_str(const char *s, size_t n) {
    jcs *j = mk(J_STR);
    if (!j) return NULL;
    if (!(j->s = malloc(n + 1))) { free(j); return NULL; }
    if (n) memcpy(j->s, s, n);
    j->s[n] = '\0';
    j->n = n;
    return j;
}

void jcs_free(jcs *v) {
    if (!v) return;
    for (size_t k = 0; k < v->n && (v->t == J_OBJ || v->t == J_ARR); k++) {
        if (v->keys) free(v->keys[k]);
        jcs_free(v->v[k]);
    }
    free(v->keys);
    free(v->v);
    free(v->s);
    free(v);
}

static int grow(jcs *c) {
    if (c->n < c->cap) return 0;
    size_t cap = c->cap ? c->cap * 2 : 8;
    jcs **nv = realloc(c->v, cap * sizeof *nv);
    if (!nv) return -1;
    c->v = nv;
    if (c->t == J_OBJ) {
        char **nk = realloc(c->keys, cap * sizeof *nk);
        if (!nk) return -1;
        c->keys = nk;
    }
    c->cap = cap;
    return 0;
}

int jcs_push(jcs *arr, jcs *v) {
    if (!arr || !v || arr->t != J_ARR || grow(arr)) { jcs_free(v); return -1; }
    arr->v[arr->n++] = v;
    return 0;
}

int jcs_set(jcs *obj, const char *key, jcs *v) {
    if (!obj || !v || !key || obj->t != J_OBJ) { jcs_free(v); return -1; }
    for (const unsigned char *p = (const unsigned char *)key; *p; p++)
        if (*p >= 0x80) { jcs_free(v); return -1; }
    for (size_t k = 0; k < obj->n; k++)
        if (!strcmp(obj->keys[k], key)) { jcs_free(v); return -1; }
    char *kc = strdup(key);
    if (!kc || grow(obj)) { free(kc); jcs_free(v); return -1; }
    obj->keys[obj->n] = kc;
    obj->v[obj->n++] = v;
    return 0;
}

/* The length of the UTF-8 sequence at p (at most n bytes), or 0 when it is not one: RFC 3629, so no overlong form,
 * no surrogate and nothing past U+10FFFF. */
static size_t utf8_len(const unsigned char *p, size_t n) {
    unsigned c = p[0];
    if (c < 0x80) return 1;
    size_t len;
    unsigned lo = 0x80, hi = 0xbf;
    if (c >= 0xc2 && c <= 0xdf) len = 2;
    else if (c >= 0xe0 && c <= 0xef) { len = 3; if (c == 0xe0) lo = 0xa0; if (c == 0xed) hi = 0x9f; }
    else if (c >= 0xf0 && c <= 0xf4) { len = 4; if (c == 0xf0) lo = 0x90; if (c == 0xf4) hi = 0x8f; }
    else return 0;
    if (n < len || p[1] < lo || p[1] > hi) return 0;
    for (size_t k = 2; k < len; k++)
        if (p[k] < 0x80 || p[k] > 0xbf) return 0;
    return len;
}

int jcs_utf8_valid(const char *s, size_t n) {
    const unsigned char *p = (const unsigned char *)s;
    for (size_t i = 0; i < n;) {
        size_t l = utf8_len(p + i, n - i);
        if (!l) return 0;
        i += l;
    }
    return 1;
}

typedef struct { uint8_t *b; size_t n, cap; int bad; } buf;

static void put(buf *o, const void *p, size_t n) {
    if (o->bad) return;
    if (o->cap - o->n < n) {
        size_t cap = o->cap ? o->cap : 256;
        while (cap - o->n < n) {
            if (cap > SIZE_MAX / 2) { o->bad = 1; return; }
            cap *= 2;
        }
        uint8_t *nb = realloc(o->b, cap);
        if (!nb) { o->bad = 1; return; }
        o->b = nb;
        o->cap = cap;
    }
    memcpy(o->b + o->n, p, n);
    o->n += n;
}
static void putc1(buf *o, char c) { put(o, &c, 1); }

static void put_string(buf *o, const char *s, size_t n) {
    const unsigned char *p = (const unsigned char *)s;
    putc1(o, '"');
    for (size_t i = 0; i < n;) {
        unsigned c = p[i];
        char e[8];
        if (c >= 0x80) {
            size_t l = utf8_len(p + i, n - i);
            if (l) put(o, p + i, l), i += l;
            else put(o, "\xef\xbf\xbd", 3), i++;
            continue;
        }
        i++;
        switch (c) {
        case '"': put(o, "\\\"", 2); break;
        case '\\': put(o, "\\\\", 2); break;
        case '\b': put(o, "\\b", 2); break;
        case '\f': put(o, "\\f", 2); break;
        case '\n': put(o, "\\n", 2); break;
        case '\r': put(o, "\\r", 2); break;
        case '\t': put(o, "\\t", 2); break;
        default:
            if (c < 0x20) { snprintf(e, sizeof e, "\\u%04x", c); put(o, e, 6); }
            else putc1(o, (char)c);
        }
    }
    putc1(o, '"');
}

static const char *const *sort_keys;
static int key_cmp(const void *a, const void *b) {
    return strcmp(sort_keys[*(const size_t *)a], sort_keys[*(const size_t *)b]);
}

static void put_value(buf *o, const jcs *v) {
    char num[32];
    switch (v->t) {
    case J_NULL: put(o, "null", 4); break;
    case J_BOOL: if (v->i) put(o, "true", 4); else put(o, "false", 5); break;
    case J_INT: put(o, num, (size_t)snprintf(num, sizeof num, "%" PRId64, v->i)); break;
    case J_STR: put_string(o, v->s, v->n); break;
    case J_ARR:
        putc1(o, '[');
        for (size_t k = 0; k < v->n; k++) {
            if (k) putc1(o, ',');
            put_value(o, v->v[k]);
        }
        putc1(o, ']');
        break;
    case J_OBJ: {
        size_t *ord = malloc((v->n ? v->n : 1) * sizeof *ord);
        if (!ord) { o->bad = 1; return; }
        for (size_t k = 0; k < v->n; k++) ord[k] = k;
        sort_keys = (const char *const *)v->keys;
        qsort(ord, v->n, sizeof *ord, key_cmp);
        putc1(o, '{');
        for (size_t k = 0; k < v->n; k++) {
            if (k) putc1(o, ',');
            put_string(o, v->keys[ord[k]], strlen(v->keys[ord[k]]));
            putc1(o, ':');
            put_value(o, v->v[ord[k]]);
        }
        putc1(o, '}');
        free(ord);
        break;
    }
    }
}

int jcs_write(const jcs *v, uint8_t **out, size_t *n) {
    buf o = { NULL, 0, 0, 0 };
    if (!v) return -1;
    put_value(&o, v);
    if (o.bad) { free(o.b); return -1; }
    *out = o.b;
    *n = o.n;
    return 0;
}
