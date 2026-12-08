/* asciiplist.c -- a recursive-descent reader for OpenStep ASCII property lists (see asciiplist.h). */

#include "asciiplist.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    const uint8_t *b;
    size_t n, i;
    char *why;
    size_t whysz;
    int failed;
    uint8_t *s;   /* the string or data being read */
    size_t sn, scap;
} P;

static int fail_at(P *p, size_t at, const char *fmt, ...) {
    unsigned long line = 1, col = 1;
    size_t k;
    char what[200];
    va_list ap;
    if (p->failed) return -1;
    p->failed = 1;
    for (k = 0; k < at && k < p->n; k++) {
        if (p->b[k] == '\n') { line++; col = 1; }
        else col++;
    }
    va_start(ap, fmt);
    vsnprintf(what, sizeof what, fmt, ap);
    va_end(ap);
    if (p->whysz) snprintf(p->why, p->whysz, "malformed-ascii-plist: %s at line %lu column %lu", what, line, col);
    return -1;
}

static int oom(P *p) {
    if (!p->failed && p->whysz) snprintf(p->why, p->whysz, "out of memory");
    p->failed = 1;
    return -1;
}

/* A byte as the refusals name it: 'c' when printable ASCII, else byte 0xNN. */
static const char *shown(uint8_t c, char out[16]) {
    if (c == '\'') snprintf(out, 16, "\"'\"");
    else if (c > 0x20 && c < 0x7f) snprintf(out, 16, "'%c'", c);
    else snprintf(out, 16, "byte 0x%02x", c);
    return out;
}

static int put(P *p, uint8_t c) {
    if (p->sn == p->scap) {
        size_t cap = p->scap ? p->scap * 2 : 256;
        uint8_t *m;
        if (cap < p->scap || !(m = realloc(p->s, cap))) return oom(p);
        p->s = m;
        p->scap = cap;
    }
    p->s[p->sn++] = c;
    return 0;
}

static int put_utf8(P *p, uint32_t c) {
    if (c < 0x80) return put(p, (uint8_t)c);
    if (c < 0x800) return put(p, (uint8_t)(0xc0 | c >> 6)) || put(p, (uint8_t)(0x80 | (c & 0x3f)));
    if (c < 0x10000)
        return put(p, (uint8_t)(0xe0 | c >> 12)) || put(p, (uint8_t)(0x80 | (c >> 6 & 0x3f))) ||
               put(p, (uint8_t)(0x80 | (c & 0x3f)));
    return put(p, (uint8_t)(0xf0 | c >> 18)) || put(p, (uint8_t)(0x80 | (c >> 12 & 0x3f))) ||
           put(p, (uint8_t)(0x80 | (c >> 6 & 0x3f))) || put(p, (uint8_t)(0x80 | (c & 0x3f)));
}

static int is_ws(uint8_t c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f' || c == '\v'; }

static int is_unquoted(uint8_t c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '$' ||
           c == '+' || c == '/' || c == ':' || c == '.' || c == '-';
}

static int hexval(uint8_t c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

/* The offset of the first byte that does not start a valid UTF-8 sequence (shortest form, no surrogate, at most
 * U+10FFFF), or n. */
static size_t utf8_bad(const uint8_t *b, size_t n) {
    size_t i = 0, len, k;
    uint32_t c, min;
    while (i < n) {
        c = b[i];
        if (c < 0x80) { i++; continue; }
        if (c >= 0xc2 && c <= 0xdf) { len = 2; c &= 0x1f; min = 0x80; }
        else if (c >= 0xe0 && c <= 0xef) { len = 3; c &= 0x0f; min = 0x800; }
        else if (c >= 0xf0 && c <= 0xf4) { len = 4; c &= 0x07; min = 0x10000; }
        else return i;
        if (len > n - i) return i;
        for (k = 1; k < len; k++) {
            if ((b[i + k] & 0xc0) != 0x80) return i;
            c = c << 6 | (b[i + k] & 0x3f);
        }
        if (c < min || c > 0x10ffff || (c >= 0xd800 && c <= 0xdfff)) return i;
        i += len;
    }
    return n;
}

/* Whitespace and comments. */
static int skip(P *p) {
    while (p->i < p->n) {
        uint8_t c = p->b[p->i];
        if (is_ws(c)) p->i++;
        else if (c == '/' && p->i + 1 < p->n && p->b[p->i + 1] == '/') {
            while (p->i < p->n && p->b[p->i] != '\n') p->i++;
        } else if (c == '/' && p->i + 1 < p->n && p->b[p->i + 1] == '*') {
            size_t at = p->i;
            p->i += 2;
            for (;;) {
                if (p->i + 1 >= p->n) return fail_at(p, at, "unterminated comment");
                if (p->b[p->i] == '*' && p->b[p->i + 1] == '/') { p->i += 2; break; }
                p->i++;
            }
        } else
            break;
    }
    return 0;
}

static int at_end(P *p) {
    if (p->i < p->n) return 0;
    fail_at(p, p->i, "unexpected end of input");
    return 1;
}

static long hex4(const P *p, size_t at) {
    long v = 0;
    int k, h;
    if (p->n - at < 4 || at > p->n) return -1;
    for (k = 0; k < 4; k++) {
        if ((h = hexval(p->b[at + k])) < 0) return -1;
        v = v << 4 | h;
    }
    return v;
}

/* A "quoted" string into p->s. */
static int quoted(P *p) {
    size_t at = p->i, esc;
    uint8_t c;
    long u, lo;
    int v, k;
    p->i++;
    p->sn = 0;
    for (;;) {
        if (p->i >= p->n) return fail_at(p, at, "unterminated string");
        c = p->b[p->i];
        if (c == '"') { p->i++; return 0; }
        if (c != '\\') {
            if (put(p, c)) return -1;
            p->i++;
            continue;
        }
        esc = p->i++;
        if (p->i >= p->n) return fail_at(p, at, "unterminated string");
        c = p->b[p->i++];
        switch (c) {
        case '\\': case '"': v = c; break;
        case 'n': v = '\n'; break;
        case 't': v = '\t'; break;
        case 'r': v = '\r'; break;
        case 'a': v = '\a'; break;
        case 'b': v = '\b'; break;
        case 'f': v = '\f'; break;
        case 'v': v = '\v'; break;
        case 'U':
            if ((u = hex4(p, p->i)) < 0) return fail_at(p, esc, "\\U needs four hex digits");
            p->i += 4;
            if (u >= 0xdc00 && u <= 0xdfff) return fail_at(p, esc, "unpaired surrogate \\U%.4s", p->b + esc + 2);
            if (u >= 0xd800 && u <= 0xdbff) {
                if (p->n - p->i < 6 || p->b[p->i] != '\\' || p->b[p->i + 1] != 'U' ||
                    (lo = hex4(p, p->i + 2)) < 0xdc00 || lo > 0xdfff)
                    return fail_at(p, esc, "unpaired surrogate \\U%.4s", p->b + esc + 2);
                p->i += 6;
                u = 0x10000 + ((u - 0xd800) << 10) + (lo - 0xdc00);
            }
            if (put_utf8(p, (uint32_t)u)) return -1;
            continue;
        default:
            if (c >= '0' && c <= '7') {
                v = c - '0';
                for (k = 0; k < 2 && p->i < p->n && p->b[p->i] >= '0' && p->b[p->i] <= '7'; k++)
                    v = v * 8 + (p->b[p->i++] - '0');
                if (v > 0177) return fail_at(p, esc, "octal escape above \\177");
                break;
            }
            if (c > 0x20 && c < 0x7f) return fail_at(p, esc, "bad escape '\\%c'", c);
            return fail_at(p, esc, "bad escape: a backslash before byte 0x%02x", c);
        }
        if (put(p, (uint8_t)v)) return -1;
    }
}

static void unquoted(P *p) {
    p->sn = 0;
    while (p->i < p->n && is_unquoted(p->b[p->i])) {
        if (put(p, p->b[p->i])) return;
        p->i++;
    }
}

static BpNode *data(P *p) {
    size_t at = p->i;
    int hi, lo;
    char sh[16];
    BpNode *v;
    p->i++;
    p->sn = 0;
    for (;;) {
        while (p->i < p->n && is_ws(p->b[p->i])) p->i++;
        if (p->i >= p->n) { fail_at(p, at, "unterminated data"); return NULL; }
        if (p->b[p->i] == '>') { p->i++; break; }
        if ((hi = hexval(p->b[p->i])) < 0) { fail_at(p, p->i, "unexpected %s in data", shown(p->b[p->i], sh)); return NULL; }
        if (p->i + 1 >= p->n) { fail_at(p, at, "unterminated data"); return NULL; }
        if ((lo = hexval(p->b[p->i + 1])) < 0) {
            if (p->b[p->i + 1] == '>' || is_ws(p->b[p->i + 1])) fail_at(p, p->i, "odd number of hex digits in data");
            else fail_at(p, p->i + 1, "unexpected %s in data", shown(p->b[p->i + 1], sh));
            return NULL;
        }
        if (put(p, (uint8_t)(hi << 4 | lo))) return NULL;
        p->i += 2;
    }
    if (!(v = bp_data(p->s, p->sn))) oom(p);
    return v;
}

/* The keys a dictionary being read holds so far, as indices into it, hashed. */
typedef struct {
    size_t *slot;   /* index + 1, or 0 for empty */
    size_t cap, n;
} KeySet;

static size_t hash(const uint8_t *k, size_t n) {
    size_t h = 2166136261u, i;
    for (i = 0; i < n; i++) h = (h ^ k[i]) * 16777619u;
    return h;
}

static int ks_has(const KeySet *ks, const BpNode *d, const uint8_t *k, size_t n) {
    size_t h, kn;
    const uint8_t *kb;
    if (!ks->cap) return 0;
    for (h = hash(k, n) & (ks->cap - 1); ks->slot[h]; h = (h + 1) & (ks->cap - 1)) {
        kb = bp_bytes(bp_key_at(d, ks->slot[h] - 1), &kn);
        if (kn == n && !memcmp(kb, k, n)) return 1;
    }
    return 0;
}

static void ks_put(KeySet *ks, const BpNode *d, size_t idx) {
    size_t h, kn;
    const uint8_t *kb = bp_bytes(bp_key_at(d, idx), &kn);
    for (h = hash(kb, kn) & (ks->cap - 1); ks->slot[h]; h = (h + 1) & (ks->cap - 1)) {}
    ks->slot[h] = idx + 1;
    ks->n++;
}

static int ks_add(KeySet *ks, const BpNode *d, size_t idx) {
    if ((ks->n + 1) * 2 > ks->cap) {
        size_t cap = ks->cap ? ks->cap * 2 : 16, i;
        KeySet bigger;
        if (cap > (size_t)-1 / sizeof *bigger.slot || !(bigger.slot = calloc(cap, sizeof *bigger.slot))) return -1;
        bigger.cap = cap;
        bigger.n = 0;
        for (i = 0; i < ks->cap; i++)
            if (ks->slot[i]) ks_put(&bigger, d, ks->slot[i] - 1);
        free(ks->slot);
        *ks = bigger;
    }
    ks_put(ks, d, idx);
    return 0;
}

static BpNode *value(P *p, unsigned depth);

static BpNode *dict(P *p, unsigned depth) {
    BpNode *d = bp_dict(), *v;
    KeySet ks = { NULL, 0, 0 };
    char *key = NULL, sh[16];
    size_t kat, kn, k;
    if (!d) { oom(p); return NULL; }
    p->i++;
    for (;;) {
        if (skip(p) || at_end(p)) goto bad;
        if (p->b[p->i] == '}') { p->i++; break; }
        kat = p->i;
        if (p->b[p->i] == '"') {
            if (quoted(p)) goto bad;
        } else if (is_unquoted(p->b[p->i])) {
            unquoted(p);
            if (p->failed) goto bad;
        } else {
            fail_at(p, kat, "expected a key, not %s", shown(p->b[kat], sh));
            goto bad;
        }
        if (memchr(p->s, 0, p->sn)) { fail_at(p, kat, "a key holds a NUL"); goto bad; }
        if (ks_has(&ks, d, p->s, p->sn)) {
            char k64[80];
            kn = p->sn > 64 ? 64 : p->sn;
            while (kn < p->sn && kn > 0 && (p->s[kn] & 0xc0) == 0x80) kn--;
            for (k = 0; k < kn; k++) k64[k] = p->s[k] < 0x20 || p->s[k] == 0x7f ? '?' : (char)p->s[k];
            strcpy(k64 + kn, kn < p->sn ? "..." : "");
            fail_at(p, kat, "duplicate key \"%s\"", k64);
            goto bad;
        }
        if (!(key = malloc(p->sn + 1))) { oom(p); goto bad; }
        memcpy(key, p->s, p->sn);
        key[p->sn] = 0;
        if (skip(p) || at_end(p)) goto bad;
        if (p->b[p->i] != '=') { fail_at(p, p->i, "expected '='"); goto bad; }
        p->i++;
        if (!(v = value(p, depth + 1))) goto bad;
        if (bp_set(d, key, v) || ks_add(&ks, d, bp_count(d) - 1)) { oom(p); goto bad; }
        free(key);
        key = NULL;
        if (skip(p) || at_end(p)) goto bad;
        if (p->b[p->i] != ';') { fail_at(p, p->i, "expected ';'"); goto bad; }
        p->i++;
    }
    free(ks.slot);
    return d;
bad:
    free(key);
    free(ks.slot);
    bp_free(d);
    return NULL;
}

static BpNode *array(P *p, unsigned depth) {
    BpNode *a = bp_array(), *v;
    if (!a) { oom(p); return NULL; }
    p->i++;
    for (;;) {
        if (skip(p) || at_end(p)) goto bad;
        if (p->b[p->i] == ')') { p->i++; break; }
        if (!(v = value(p, depth + 1))) goto bad;
        if (bp_push(a, v)) { oom(p); goto bad; }
        if (skip(p) || at_end(p)) goto bad;
        if (p->b[p->i] == ',') p->i++;
        else if (p->b[p->i] == ')') { p->i++; break; }
        else { fail_at(p, p->i, "expected ',' or ')'"); goto bad; }
    }
    return a;
bad:
    bp_free(a);
    return NULL;
}

static BpNode *value(P *p, unsigned depth) {
    BpNode *v;
    uint8_t c;
    char sh[16];
    if (skip(p) || at_end(p)) return NULL;
    c = p->b[p->i];
    if (c == '{' || c == '(') {
        if (depth >= BP_MAX_DEPTH) { fail_at(p, p->i, "nesting deeper than %d", BP_MAX_DEPTH); return NULL; }
        return c == '{' ? dict(p, depth) : array(p, depth);
    }
    if (c == '<') return data(p);
    if (c == '"') {
        if (quoted(p)) return NULL;
    } else if (is_unquoted(c)) {
        unquoted(p);
        if (p->failed) return NULL;
    } else {
        fail_at(p, p->i, "unexpected %s", shown(c, sh));
        return NULL;
    }
    if (!(v = bp_string((const char *)p->s, p->sn))) oom(p);
    return v;
}

int ap_read(const uint8_t *buf, size_t n, BpNode **root, char *why, size_t whysz) {
    P p;
    BpNode *v = NULL;
    size_t k = 0, bad;
    char sh[16];
    *root = NULL;
    memset(&p, 0, sizeof p);
    p.b = buf;
    p.n = n;
    p.why = why;
    p.whysz = whysz;
    if (whysz) why[0] = 0;
    while (k < n && is_ws(buf[k])) k++;
    if (n - k >= 6 && !memcmp(buf + k, "bplist", 6)) {
        if (whysz) snprintf(why, whysz, "not an ASCII plist: binary");
        return 4;
    }
    if (n - k >= 2 && buf[k] == '<' &&
        (buf[k + 1] == '?' || buf[k + 1] == '!' || (n - k >= 6 && !memcmp(buf + k + 1, "plist", 5)))) {
        if (whysz) snprintf(why, whysz, "not an ASCII plist: XML");
        return 4;
    }
    if ((bad = utf8_bad(buf, n)) < n) {
        fail_at(&p, bad, "invalid UTF-8");
        return 4;
    }
    if (!(v = value(&p, 0)) || skip(&p)) goto fail;
    if (p.i < n) {
        fail_at(&p, p.i, "unexpected %s after the top-level value", shown(buf[p.i], sh));
        goto fail;
    }
    free(p.s);
    *root = v;
    return 0;
fail:
    bp_free(v);
    free(p.s);
    if (!p.failed) oom(&p);
    return 4;
}
