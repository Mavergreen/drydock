#include "electron/hfsname.h"

#include <jansson.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Below 5, so that a unit from two bytes of UTF-8 stays within units_of's three for each byte. */
enum { MAX_PARTS = 4 };

struct hn_tables {
    uint16_t fold[0x10000];             /* itself where nothing folds; 0 is a unit that isn't compared */
    uint8_t cls[0x10000], combining[0x10000];
    uint8_t nparts[0x10000];
    uint16_t parts[0x10000][MAX_PARTS];
};

/* Four uppercase hex digits at *S, moved past; -1 for anything else. */
static long hex4(const char **s) {
    long v = 0;
    for (int i = 0; i < 4; i++, (*s)++) {
        char c = **s;
        if (c >= '0' && c <= '9') v = v * 16 + (c - '0');
        else if (c >= 'A' && c <= 'F') v = v * 16 + (c - 'A' + 10);
        else return -1;
    }
    return v;
}

/* A whole key: a unit above ASCII's NUL, or -1. */
static long unit_key(const char *s) {
    long u = hex4(&s);
    return *s || u <= 0 ? -1 : u;
}

static int fill(hn_tables *t, const json_t *json) {
    json_t *fold = json_object_get(json, "fold"), *decompose = json_object_get(json, "decompose");
    json_t *cls = json_object_get(json, "class"), *combining = json_object_get(json, "combining"), *v;
    const char *k;
    size_t i;
    if (json_integer_value(json_object_get(json, "schema")) != 1 || !json_is_object(fold) || !json_is_object(decompose)
        || !json_is_object(cls) || !json_is_array(combining))
        return 1;
    for (long u = 0; u < 0x10000; u++) t->fold[u] = (uint16_t)u;
    json_object_foreach(fold, k, v) {
        long u = unit_key(k), to = 0;
        const char *s = json_string_value(v);
        if (u < 0 || !s || (*s && ((to = hex4(&s)) <= 0 || *s))) return 1;
        t->fold[u] = (uint16_t)to;
    }
    json_object_foreach(decompose, k, v) {
        long u = unit_key(k);
        const char *s = json_string_value(v);
        int n = 0;
        if (u < 0x80 || !s) return 1;
        for (;; s++) {
            long p = hex4(&s);
            if (p <= 0 || n == MAX_PARTS) return 1;
            t->parts[u][n++] = (uint16_t)p;
            if (*s != ' ') break;
        }
        if (*s) return 1;
        t->nparts[u] = (uint8_t)n;
    }
    json_object_foreach(cls, k, v) {
        long u = unit_key(k);
        json_int_t n = json_integer_value(v);
        if (u < 0 || n < 1 || n > 255) return 1;
        t->cls[u] = (uint8_t)n;
    }
    json_array_foreach(combining, i, v) {
        const char *s = json_string_value(v);
        long lo, hi;
        if (!s || (lo = hex4(&s)) <= 0) return 1;
        hi = lo;
        if (*s == '-') { s++; hi = hex4(&s); }
        if (*s || hi < lo) return 1;
        memset(t->combining + lo, 1, (size_t)(hi - lo + 1));
    }
    return 0;
}

int hn_tables_new(const struct json_t *json, hn_tables **out) {
    hn_tables *t = calloc(1, sizeof *t);
    if (!t) return -1;
    if (fill(t, json)) { free(t); return 1; }
    *out = t;
    return 0;
}

void hn_tables_free(hn_tables *t) { free(t); }

/* The length of the character at S, stored in *U, or 0: overlong forms, surrogates and U+FFFE and U+FFFF are none. */
static size_t character(const unsigned char *s, uint32_t *u) {
    size_t n = s[0] < 0x80 ? 1 : s[0] >= 0xC2 && s[0] < 0xE0 ? 2 : (s[0] & 0xF0) == 0xE0 ? 3
        : s[0] >= 0xF0 && s[0] < 0xF5 ? 4 : 0;
    static const uint32_t least[] = {0, 0, 0x80, 0x800, 0x10000};
    if (n < 2) { *u = s[0]; return n; }
    *u = s[0] & (0x7F >> n);
    for (size_t i = 1; i < n; i++) {
        if ((s[i] & 0xC0) != 0x80) return 0;
        *u = *u << 6 | (s[i] & 0x3F);
    }
    if (*u < least[n] || *u > 0x10FFFF || (*u >= 0xD800 && *u < 0xE000) || *u == 0xFFFE || *u == 0xFFFF) return 0;
    return n;
}

/* The last RUN of the N units by class, keeping the order of equals; a unit without a class keeps its place and
 * nothing passes it. SPARE has room for them. */
static void order_run(const hn_tables *t, uint16_t *units, size_t n, size_t run, uint16_t *spare) {
    size_t end;
    for (size_t i = n - run; i < n; i = end + 1) {
        int sorted = 1;
        size_t m = 0;
        for (end = i; end < n && t->cls[units[end]]; end++)
            if (end > i && t->cls[units[end - 1]] > t->cls[units[end]]) sorted = 0;
        if (sorted) continue;
        for (int c = 1; c < 256; c++)
            for (size_t j = i; j < end; j++)
                if (t->cls[units[j]] == c) spare[m++] = units[j];
        memcpy(units + i, spare, m * sizeof *units);
    }
}

/* NAME's stored UTF-16 units, malloc'd, and their number. */
static uint16_t *units_of(const hn_tables *t, const char *name, size_t *count) {
    size_t len = strlen(name), n = 0, run = 0;
    uint16_t *units, *spare;
    if (len > SIZE_MAX / 32 || !(units = malloc((len * 3 + 1) * 2 * sizeof *units))) return NULL;
    spare = units + len * 3 + 1;
    for (const unsigned char *s = (const unsigned char *)name; *s;) {
        uint32_t u;
        size_t used = character(s, &u);
        if (!used) {
            order_run(t, units, n, run, spare);
            run = 0;
            units[n++] = '%';
            units[n++] = (uint16_t)"0123456789ABCDEF"[*s >> 4];
            units[n++] = (uint16_t)"0123456789ABCDEF"[*s & 15];
            s++;
            continue;
        }
        s += used;
        if (u > 0xFFFF) {
            /* spec: hfsnames.py -- the kernel doesn't end the run here, so its count then reaches back too few units */
            units[n++] = (uint16_t)(0xD800 + ((u - 0x10000) >> 10));
            units[n++] = (uint16_t)(0xDC00 + ((u - 0x10000) & 0x3FF));
        } else if (u >= 0xAC00 && u < 0xD7A4) {
            uint32_t h = u - 0xAC00;
            order_run(t, units, n, run, spare);
            units[n++] = (uint16_t)(0x1100 + h / 588);
            units[n++] = (uint16_t)(0x1161 + h % 588 / 28);
            if (h % 28) units[n++] = (uint16_t)(0x11A7 + h % 28);
            run = h % 28 ? 2 : 1;
        } else if (t->nparts[u]) {
            order_run(t, units, n, run, spare);
            memcpy(units + n, t->parts[u], t->nparts[u] * sizeof *units);
            n += t->nparts[u];
            run = t->nparts[u] - 1u;
        } else {
            if (t->combining[u]) run++;
            else { order_run(t, units, n, run, spare); run = 0; }
            units[n++] = (uint16_t)u;
        }
    }
    order_run(t, units, n, run, spare);
    *count = n;
    return units;
}

static char *text_of(const uint16_t *units, size_t n) {
    char *text = malloc(n * 3 + 1), *o = text;
    if (!text) return NULL;
    for (size_t i = 0; i < n; i++) {
        uint32_t u = units[i];
        if (u >= 0xD800 && u < 0xDC00 && i + 1 < n && units[i + 1] >= 0xDC00 && units[i + 1] < 0xE000)
            u = 0x10000 + ((u - 0xD800) << 10) + (units[++i] - 0xDC00u);
        if (u < 0x80) *o++ = (char)u;
        else {
            int more = u < 0x800 ? 1 : u < 0x10000 ? 2 : 3;
            *o++ = (char)((0xFF80u >> more & 0xFF) | u >> 6 * more);
            while (more--) *o++ = (char)(0x80 | (u >> 6 * more & 0x3F));
        }
    }
    *o = 0;
    return text;
}

static char *convert(const ec_content *c, const char *name, int fold) {
    const hn_tables *t = ec_names(c);
    size_t n;
    uint16_t *units = units_of(t, name, &n);
    char *text;
    if (!units) return NULL;
    if (fold) {
        size_t kept = 0;
        for (size_t i = 0; i < n; i++)
            if (t->fold[units[i]]) units[kept++] = t->fold[units[i]];
        n = kept;
    }
    text = text_of(units, n);
    free(units);
    return text;
}

char *hn_stored(const ec_content *c, const char *name) { return convert(c, name, 0); }
char *hn_fold(const ec_content *c, const char *nfc) { return convert(c, nfc, 1); }
