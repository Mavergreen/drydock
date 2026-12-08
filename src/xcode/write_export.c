/* write_export.c -- see write_export.h. Every rule here was read from mulle-xcode-to-cmake's output on the fixtures
 * under tests/xcode/fixtures (clean room: never its source); tests/xcode/export_test.sh holds them to it, and
 * anything they do not pin is refused. */

#include <stdarg.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "nsorder.h"
#include "write_export.h"

typedef struct { char *b; size_t n, cap; } Buf;

typedef struct {
    char *why;
    size_t whysz;
    int failed;
    size_t cap;          /* xp_output_cap() */
    const char *target;  /* the target being written */
    Buf out;
    const char **dirs;   /* INCLUDE_DIRS: every header's directory so far, across targets */
    size_t ndirs, capdirs;
    char **owned;        /* strings to free */
    size_t nowned, capowned;
} Ex;

static int fail(Ex *e, const char *fmt, ...) {
    va_list ap;
    if (!e->failed) {
        va_start(ap, fmt);
        vsnprintf(e->why, e->whysz, fmt, ap);
        va_end(ap);
        e->failed = 1;
    }
    return -1;
}

static int put(Ex *e, Buf *b, const char *s, size_t n) {
    if (n > e->cap - b->n)
        return fail(e, "target %s: the export would be longer than %lu bytes", e->target ? e->target : "(none)",
                    (unsigned long)e->cap);
    if (b->n + n + 1 > b->cap) {
        size_t c = b->cap ? b->cap : 4096;
        char *m;
        while (c < b->n + n + 1) c *= 2;
        if (c > e->cap + 1) c = e->cap + 1;
        if (!(m = realloc(b->b, c))) return fail(e, "out of memory");
        b->b = m;
        b->cap = c;
    }
    memcpy(b->b + b->n, s, n);
    b->n += n;
    b->b[b->n] = 0;
    return 0;
}
static int puts_(Ex *e, Buf *b, const char *s) { return put(e, b, s, strlen(s)); }

static char *own(Ex *e, char *s) {
    if (!s) { fail(e, "out of memory"); return NULL; }
    if (e->nowned == e->capowned) {
        size_t c = e->capowned ? 2 * e->capowned : 64;
        char **m = realloc(e->owned, c * sizeof *m);
        if (!m) { free(s); fail(e, "out of memory"); return NULL; }
        e->owned = m;
        e->capowned = c;
    }
    return e->owned[e->nowned++] = s;
}

static char *dup_n(const char *s, size_t n) {
    char *d = malloc(n + 1);
    if (d) { memcpy(d, s, n); d[n] = 0; }
    return d;
}

/* The code point at S and its length in bytes, or 0 for bytes that are not UTF-8. */
static size_t utf8(const unsigned char *s, uint32_t *c) {
    if (*s < 0x80) { *c = *s; return 1; }
    if ((*s & 0xE0) == 0xC0 && (s[1] & 0xC0) == 0x80) { *c = (uint32_t)(s[0] & 0x1F) << 6 | (s[1] & 0x3F); return 2; }
    if ((*s & 0xF0) == 0xE0 && (s[1] & 0xC0) == 0x80 && (s[2] & 0xC0) == 0x80) {
        *c = (uint32_t)(s[0] & 0x0F) << 12 | (uint32_t)(s[1] & 0x3F) << 6 | (s[2] & 0x3F);
        return 3;
    }
    if ((*s & 0xF8) == 0xF0 && (s[1] & 0xC0) == 0x80 && (s[2] & 0xC0) == 0x80 && (s[3] & 0xC0) == 0x80) {
        *c = (uint32_t)(s[0] & 0x07) << 18 | (uint32_t)(s[1] & 0x3F) << 12 | (uint32_t)(s[2] & 0x3F) << 6 |
             (s[3] & 0x3F);
        return 4;
    }
    return 0;
}

static int put_cp(Ex *e, Buf *b, uint32_t c) {
    char u[4];
    size_t n;
    if (c < 0x80) u[0] = (char)c, n = 1;
    else if (c < 0x800) u[0] = (char)(0xC0 | c >> 6), u[1] = (char)(0x80 | (c & 0x3F)), n = 2;
    else if (c < 0x10000)
        u[0] = (char)(0xE0 | c >> 12), u[1] = (char)(0x80 | (c >> 6 & 0x3F)), u[2] = (char)(0x80 | (c & 0x3F)), n = 3;
    else
        u[0] = (char)(0xF0 | c >> 18), u[1] = (char)(0x80 | (c >> 12 & 0x3F)), u[2] = (char)(0x80 | (c >> 6 & 0x3F)),
        u[3] = (char)(0x80 | (c & 0x3F)), n = 4;
    return put(e, b, u, n);
}

/* The character classes of a target name, as mulle-target-name-* and mulle-target-names-* show them. */
enum { C_NONE, C_UPPER, C_LOWER, C_CASELESS, C_DIGIT, C_MARK, C_OTHER };

static int greek_title(uint32_t c) {   /* titlecase with ypogegrammeni: ᾈ */
    return (c >= 0x1F88 && c <= 0x1F8F) || (c >= 0x1F98 && c <= 0x1F9F) || (c >= 0x1FA8 && c <= 0x1FAF) ||
           c == 0x1FBC || c == 0x1FCC || c == 0x1FFC;
}

static int class_of(uint32_t c) {
    if ((c >= 'A' && c <= 'Z') || (c >= 0xC0 && c <= 0xDE && c != 0xD7)) return C_UPPER;
    if ((c >= 'a' && c <= 'z') || (c >= 0xDF && c <= 0xFF && c != 0xF7)) return C_LOWER;
    if (c >= '0' && c <= '9') return C_DIGIT;
    if (c == '\t' || (c >= 0x20 && c < 0x7F)) return C_OTHER;
    /* Latin-1's symbols and punctuation (not ª º µ ¹ ² ³ ¼ ½ ¾ or the soft hyphen), × and ÷: mulle-target-name-non-ascii-symbol */
    if ((c >= 0xA0 && c <= 0xBF && c != 0xAA && c != 0xAD && c != 0xB2 && c != 0xB3 && c != 0xB5 && c != 0xB9 &&
         c != 0xBA && c != 0xBC && c != 0xBD && c != 0xBE) || c == 0xD7 || c == 0xF7)
        return C_OTHER;
    if (c >= 0x300 && c < 0x370 && c != 0x340 && c != 0x341 && c != 0x343 && c != 0x344) return C_MARK;
    /* the DŽ digraphs, whose titlecase Dž counts as uppercase, and the Greek titlecase: mulle-target-name-titlecase-letter */
    if (c == 0x1C4 || c == 0x1C5 || c == 0x1C7 || c == 0x1C8 || c == 0x1CA || c == 0x1CB || c == 0x1F1 || c == 0x1F2 ||
        greek_title(c))
        return C_UPPER;
    if (c == 0x1C6 || c == 0x1C9 || c == 0x1CC || c == 0x1F3) return C_LOWER;
    if (c >= 0xFB00 && c <= 0xFB06) return C_LOWER;   /* ligatures: mulle-target-name-letter-that-uppercases-to-two */
    if ((c >= 0x5D0 && c <= 0x5EA) || (c >= 0x4E00 && c <= 0x9FFF)) return C_CASELESS;   /* -letter-without-case */
    if (c >= 0x660 && c <= 0x669) return C_DIGIT;                                          /* -non-ascii-digits */
    if ((c >= 0x2010 && c <= 0x2027) || (c >= 0x1F300 && c <= 0x1FAFF)) return C_OTHER;    /* -non-ascii-symbol */
    return C_NONE;
}

/* C uppercased as Foundation's uppercaseString does, onto B. */
static int put_upper(Ex *e, Buf *b, uint32_t c) {
    static const char *const kLig[] = {"FF", "FI", "FL", "FFI", "FFL", "ST", "ST"};
    if (c < 0x80) return put_cp(e, b, c >= 'a' && c <= 'z' ? c - 32 : c);
    if (c == 0xDF) return puts_(e, b, "SS");                     /* Straße: STRASSE */
    if (c == 0xFF) return put_cp(e, b, 0x178);
    if (c >= 0xE0 && c != 0xF7 && c < 0x100) return put_cp(e, b, c - 0x20);
    if (c >= 0x1C4 && c <= 0x1CC) return put_cp(e, b, 0x1C4 + (c - 0x1C4) / 3 * 3);
    if (c >= 0x1F1 && c <= 0x1F3) return put_cp(e, b, 0x1F1);
    if (c >= 0xFB00 && c <= 0xFB06) return puts_(e, b, kLig[c - 0xFB00]);
    if (greek_title(c)) {                                         /* ᾈ: ἈΙ */
        uint32_t base = c == 0x1FBC ? 0x391 : c == 0x1FCC ? 0x397 : c == 0x1FFC ? 0x3A9 : c - 0x80;
        return put_cp(e, b, base) || put_cp(e, b, 0x399);
    }
    return put_cp(e, b, c);
}

/* The variable prefix of target NAME, without its trailing _. Observed rule (mulle-target-name-*,
 * mulle-target-names-*, export-target-words*): after replacing MulleObjC by MulleObjc, OSFoundation by OsFoundation
 * and BSDFoundation by BsdFoundation, an uppercase or titlecase letter at character index 2 or later that follows a
 * character that is not one gets a _ before it; letters and digits are uppercased (ß as SS, ﬁ as FI, ᾈ as ἈΙ),
 * caseless letters and digits kept, and every other character becomes one _. Refused: a character class_of does
 * not know, and a combining mark before an uppercase letter. */
static int target_var(Ex *e, const char *name, Buf *v) {
    static const char *const kWords[][2] = {{"MulleObjC", "MulleObjc"}, {"OSFoundation", "OsFoundation"},
                                            {"BSDFoundation", "BsdFoundation"}};
    char *s = dup_n(name, strlen(name)), *at;
    const unsigned char *c;
    uint32_t cp, prev = 0;
    size_t k, i = 0, len;
    int cl;
    if (!own(e, s)) return -1;
    for (k = 0; k < sizeof kWords / sizeof kWords[0]; k++)
        for (at = s; (at = strstr(at, kWords[k][0])) != NULL; at += strlen(kWords[k][0]))
            memcpy(at, kWords[k][1], strlen(kWords[k][1]));
    for (c = (const unsigned char *)s; *c; c += len, i++, prev = cp) {
        if (!(len = utf8(c, &cp)) || (cl = class_of(cp)) == C_NONE)
            return fail(e, "target %s: a character in its name whose variable no golden pins", name);
        if (i >= 2 && cl == C_UPPER && class_of(prev) != C_UPPER) {
            if (class_of(prev) == C_MARK)
                return fail(e, "target %s: a combining mark before an uppercase letter, whose variable no golden "
                            "pins", name);
            if (puts_(e, v, "_")) return -1;
        }
        if (cl == C_UPPER || cl == C_LOWER || cl == C_DIGIT) {
            if (put_upper(e, v, cp)) return -1;
        } else if (cl == C_MARK || cl == C_CASELESS) {
            if (put(e, v, (const char *)c, len)) return -1;
        } else if (puts_(e, v, "_")) return -1;
    }
    return 0;
}

/* Observed rule (mulle-*-punctuation-in-path, mulle-quote-dollar-backslash-in-path, mulle-tab-in-path,
 * mulle-space-in-path, names, mulle-non-ascii-path): a path holding a space, tab or one of "$\#&<>!{}^:,;=()|[]*`?~'
 * is written in double quotes, with ", $ and \ escaped by \; letters, digits, +@%-_./ and the non-ASCII characters
 * drydock can order are written as they are. Other characters are refused. */
static const char kQuoted[] = " \t\"$\\#&<>!{}^:,;=()|[]*`?~'";

static int check_path(Ex *e, const char *s, const char *what, const char *id) {
    const unsigned char *c;
    uint32_t *u;
    long n;
    for (c = (const unsigned char *)s; *c; c++)
        if ((*c < 0x20 && *c != '\t') || *c == 0x7F)
            return fail(e, "%s (%s): the path %s holds a control character, whose spelling no golden pins", what, id, s);
    if (!(u = malloc((2 * strlen(s) + 1) * sizeof *u))) return fail(e, "out of memory");
    n = ns_decompose(s, u);
    free(u);
    if (n < 0)
        return fail(e, "%s (%s): the path %s holds a character whose spelling and order no golden pins", what, id, s);
    return 0;
}

static int put_path(Ex *e, const char *s) {
    const char *c;
    int q = 0;
    for (c = s; *c; c++) q |= strchr(kQuoted, *c) != NULL;
    if (!q) return puts_(e, &e->out, s) || puts_(e, &e->out, "\n");
    if (puts_(e, &e->out, "\"")) return -1;
    for (c = s; *c; c++) {
        if ((*c == '"' || *c == '$' || *c == '\\') && puts_(e, &e->out, "\\")) return -1;
        if (put(e, &e->out, c, 1)) return -1;
    }
    return puts_(e, &e->out, "\"\n");
}

typedef struct { const char *s; uint32_t *u; long n; } Key;

static int key_cmp(const void *a, const void *b) {
    const Key *x = a, *y = b;
    return ns_cmp(x->u, x->n, y->u, y->n);
}

/* V sorted as compare: sorts it (observed: every list, mulle-source-order-case-and-punctuation,
 * mulle-unicode-normalization-order); refused where two strings differ but compare: calls them equal. */
static int sort_strings(Ex *e, const char **v, size_t n, const char *what) {
    Key *k;
    size_t i;
    int rc = 0;
    if (n < 2) return 0;
    if (!(k = calloc(n, sizeof *k))) return fail(e, "out of memory");
    for (i = 0; i < n && !rc; i++) {
        k[i].s = v[i];
        if (!(k[i].u = malloc((2 * strlen(v[i]) + 1) * sizeof *k[i].u))) rc = fail(e, "out of memory");
        else if ((k[i].n = ns_decompose(v[i], k[i].u)) < 0)
            rc = fail(e, "%s: cannot order %s as compare: does: it holds a character drydock does not decompose",
                      what, v[i]);
    }
    if (!rc) {
        qsort(k, n, sizeof *k, key_cmp);
        for (i = 0; i < n; i++) {
            if (i && key_cmp(&k[i - 1], &k[i]) == 0 && strcmp(k[i - 1].s, k[i].s) != 0) {
                rc = fail(e, "%s: cannot order %s and %s: compare: calls them equal", what, k[i - 1].s, k[i].s);
                break;
            }
            v[i] = k[i].s;
        }
    }
    for (i = 0; i < n; i++) free(k[i].u);
    free(k);
    return rc;
}

/* set( PREFIX_NAME, then V's n paths sorted, then ). */
static int block(Ex *e, const char *prefix, const char *name, const char **v, size_t n, const char *what) {
    size_t i;
    if (sort_strings(e, v, n, what)) return -1;
    if (puts_(e, &e->out, "\nset( ") || puts_(e, &e->out, prefix) || puts_(e, &e->out, name) ||
        puts_(e, &e->out, "\n"))
        return -1;
    for (i = 0; i < n; i++)
        if (put_path(e, v[i])) return -1;
    return puts_(e, &e->out, ")\n");
}

/* X's spelling, refused where none is pinned. */
static const char *spelled(Ex *e, const XTarget *t, const XEntry *x) {
    if (x->spelled) return x->spelled;
    fail(e, "target %s: %s (%s): %s, so its spelling in the export no golden pins", t->name, x->path, x->ref_id,
         x->spelled_why ? x->spelled_why : "no spelling");
    return NULL;
}

/* Observed rule (mulle-headers-share-directory, mulle-source-root-files): a header's include directory is its path
 * less the last component and any / before it, or . for a path without /. Refused: one that is then not plain. */
static int add_dir(Ex *e, const char *path, const char *id) {
    const char *sl = strrchr(path, '/'), *c;
    char *d;
    size_t n, i;
    if (!sl) d = ".";
    else {
        for (n = (size_t)(sl - path); n && path[n - 1] == '/'; n--) {}
        if (!(d = own(e, dup_n(path, n)))) return -1;
        for (c = d;; c++) {   /* each component non-empty and neither . nor .. */
            const char *s = c;
            while (*c && *c != '/') c++;
            if (c == s || (c - s == 1 && s[0] == '.') || (c - s == 2 && s[0] == '.' && s[1] == '.'))
                return fail(e, "header %s (%s): its directory %s, whose spelling no golden pins", path, id, d);
            if (!*c) break;
        }
    }
    for (i = 0; i < e->ndirs; i++)
        if (strcmp(e->dirs[i], d) == 0) return 0;
    if (e->ndirs == e->capdirs) {
        size_t cap = e->capdirs ? 2 * e->capdirs : 32;
        const char **m = realloc(e->dirs, cap * sizeof *m);
        if (!m) return fail(e, "out of memory");
        e->dirs = m;
        e->capdirs = cap;
    }
    e->dirs[e->ndirs++] = d;
    return 0;
}

/* Observed rule (mulle-lproj-*, export-lproj-*): a resource's group is the name before .lproj of the first
 * component of its path that ends in .lproj and has one (case kept; .LPROJ is not one), else 00_Global. Groups
 * are ordered by that name as compare: orders it, and each one's variable is the name less a leading 00_,
 * uppercased, then _RESOURCES. Refused: a name holding a character other than letters, digits, space, _ and -. */
static int lproj_key(Ex *e, const char *path, const char *id, const char **key) {
    const char *c = path, *end, *k;
    *key = "00_Global";
    for (;; c = end + 1) {
        size_t n;
        end = strchr(c, '/');
        n = end ? (size_t)(end - c) : strlen(c);
        if (n > 6 && memcmp(c + n - 6, ".lproj", 6) == 0) {
            char *s = own(e, dup_n(c, n - 6));
            if (!s) return -1;
            for (k = s; *k; k++)
                if (!((*k >= 'a' && *k <= 'z') || (*k >= 'A' && *k <= 'Z') || (*k >= '0' && *k <= '9') || *k == ' ' ||
                      *k == '_' || *k == '-'))
                    return fail(e, "resource %s (%s): its .lproj name %s, whose variable no golden pins", path, id, s);
            *key = s;
            return 0;
        }
        if (!end) return 0;
    }
}

static int lang_var(Ex *e, const char *key, Buf *v) {
    const char *k = strncmp(key, "00_", 3) == 0 ? key + 3 : key;
    for (; *k; k++)
        if (put_upper(e, v, (unsigned char)*k)) return -1;
    return puts_(e, v, "_RESOURCES");
}

static int resources(Ex *e, const XTarget *t, const char *prefix, const char **v, const char **keys, size_t n) {
    const char **gk = NULL;
    size_t ng = 0, g, i, m;
    const char **gv = NULL;
    Buf var = {0, 0, 0}, refs = {0, 0, 0};
    int rc = -1;
    if (!n) return block(e, prefix, "RESOURCES", NULL, 0, t->name);
    if (!(gk = malloc(n * sizeof *gk)) || !(gv = malloc(n * sizeof *gv))) { fail(e, "out of memory"); goto out; }
    for (i = 0; i < n; i++) {
        for (g = 0; g < ng && strcmp(gk[g], keys[i]); g++) {}
        if (g == ng) gk[ng++] = keys[i];
    }
    if (sort_strings(e, gk, ng, t->name)) goto out;
    for (g = 0; g < ng; g++) {
        var.n = 0;
        if (lang_var(e, gk[g], &var)) goto out;
        for (i = m = 0; i < n; i++)
            if (strcmp(keys[i], gk[g]) == 0) gv[m++] = v[i];
        if (block(e, prefix, var.b, gv, m, t->name)) goto out;
        if (puts_(e, &refs, "   ${") || puts_(e, &refs, prefix) || puts_(e, &refs, var.b) || puts_(e, &refs, "}\n"))
            goto out;
    }
    if (puts_(e, &e->out, "\nset( ") || puts_(e, &e->out, prefix) || puts_(e, &e->out, "RESOURCES\n") ||
        puts_(e, &e->out, refs.b) || puts_(e, &e->out, ")\n"))
        goto out;
    rc = 0;
out:
    free(gk);
    free(gv);
    free(var.b);
    free(refs.b);
    return rc;
}

static int eq_vis(const char *a, const char *b) { return a && strcmp(a, b) == 0; }

/* One phase of T: observed rule (mulle-phase-order-and-repeats, mulle-empty-phases): each Sources, Headers and
 * Resources phase is written where the target lists it, an empty one too. Sources: SOURCES. Headers: INCLUDE_DIRS
 * (every header directory so far, of this target and those before it: mulle-two-targets), then PUBLIC_HEADERS,
 * PROJECT_HEADERS and PRIVATE_HEADERS. Resources: a block per .lproj group, then RESOURCES naming them; an empty
 * phase only RESOURCES. Duplicates are kept (mulle-duplicate-source-file). */
static int phase(Ex *e, const XTarget *t, size_t ph, const char *prefix) {
    const char **v = NULL, **keys = NULL, **vis[3];
    size_t n = 0, nv[3] = {0, 0, 0}, i;
    int rc = -1;
    vis[0] = vis[1] = vis[2] = NULL;
    if (!(v = malloc((t->n + 1) * sizeof *v)) || !(keys = malloc((t->n + 1) * sizeof *keys))) {
        fail(e, "out of memory");
        goto out;
    }
    for (i = 0; i < 3; i++)
        if (!(vis[i] = malloc((t->n + 1) * sizeof *vis[i]))) { fail(e, "out of memory"); goto out; }
    for (i = 0; i < t->n; i++) {
        const XEntry *x = &t->entries[i];
        const char *s;
        if (x->phase_no != ph) continue;
        if (!(s = spelled(e, t, x)) || check_path(e, s, t->name, x->ref_id)) goto out;
        if (t->phases[ph] == XP_HEADERS) {
            if (add_dir(e, s, x->ref_id)) goto out;
            if (eq_vis(x->visibility, "public")) vis[0][nv[0]++] = s;
            else if (eq_vis(x->visibility, "project")) vis[1][nv[1]++] = s;
            else vis[2][nv[2]++] = s;
        } else if (t->phases[ph] == XP_RESOURCES) {
            if (x->kind == XK_MODEL) {
                fail(e, "target %s: the data model %s (%s) in a Resources phase, which no golden pins", t->name, s,
                     x->ref_id);
                goto out;
            }
            if (x->kind == XK_VARIANT && !x->variant) {
                fail(e, "target %s: the variant %s (%s) is not directly in a NAME.lproj, which no golden pins",
                     t->name, s, x->ref_id);
                goto out;
            }
            if (lproj_key(e, s, x->ref_id, &keys[n])) goto out;
            v[n++] = s;
        } else {
            v[n++] = s;
        }
    }
    if (t->phases[ph] == XP_SOURCES) rc = block(e, prefix, "SOURCES", v, n, t->name);
    else if (t->phases[ph] == XP_RESOURCES) rc = resources(e, t, prefix, v, keys, n);
    else {
        const char **dirs = malloc((e->ndirs + 1) * sizeof *dirs);
        if (!dirs) { fail(e, "out of memory"); goto out; }
        memcpy(dirs, e->dirs, e->ndirs * sizeof *dirs);
        rc = block(e, prefix, "INCLUDE_DIRS", dirs, e->ndirs, t->name) ||
                     block(e, prefix, "PUBLIC_HEADERS", vis[0], nv[0], t->name) ||
                     block(e, prefix, "PROJECT_HEADERS", vis[1], nv[1], t->name) ||
                     block(e, prefix, "PRIVATE_HEADERS", vis[2], nv[2], t->name)
                 ? -1
                 : 0;
        free(dirs);
    }
out:
    free(v);
    free(keys);
    for (i = 0; i < 3; i++) free(vis[i]);
    return rc;
}

int write_export(const XProject *p, FILE *out, char *why, size_t whysz) {
    Ex e;
    size_t n = xp_count(p), i, ph;
    Buf prefix = {0, 0, 0};
    int rc = 1;
    memset(&e, 0, sizeof e);
    e.why = why;
    e.whysz = whysz;
    e.cap = xp_output_cap();
    for (i = 0; i < n; i++) {
        const XTarget *t = xp_target(p, i);
        const char *c;
        e.target = t->name;
        for (c = t->name; *c; c++)
            if (((unsigned char)*c < 0x20 && *c != '\t') || *c == 0x7F) {
                fail(&e, "target %s: a control character in its name, which no golden pins", t->name);
                goto out;
            }
        /* Observed rule (mulle-two-targets-same-name, colorpicker-3.2.9, mulle-same-target-twice): with one -t the
         * variables have no prefix; with more, each target's. */
        prefix.n = 0;
        if (puts_(&e, &prefix, "")) goto out;
        if (n > 1 && (target_var(&e, t->name, &prefix) || puts_(&e, &prefix, "_"))) goto out;
        if (puts_(&e, &e.out, "\n\n##\n## ") || puts_(&e, &e.out, t->name) || puts_(&e, &e.out, " Files\n##\n"))
            goto out;
        for (ph = 0; ph < t->nphases; ph++)
            if (phase(&e, t, ph, prefix.b)) goto out;
    }
    if (e.out.n && fwrite(e.out.b, 1, e.out.n, out) != e.out.n) { fail(&e, "cannot write the export"); goto out; }
    if (fflush(out) || ferror(out)) { fail(&e, "cannot write the export"); goto out; }
    rc = 0;
out:
    for (i = 0; i < e.nowned; i++) free(e.owned[i]);
    free(e.owned);
    free(e.dirs);
    free(e.out.b);
    free(prefix.b);
    return rc;
}
