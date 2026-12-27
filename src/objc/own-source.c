/* own-source.c -- reads an own-source receipt, binds the .dSYM's compile units to the texts it was read from, and closes
 * the artifact's sends by its rows. */
#include <CommonCrypto/CommonDigest.h>
#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "own-source.h"

#ifndef OBJC_OWN_SOURCE_INVENTORY_SHA256
#error "OBJC_OWN_SOURCE_INVENTORY_SHA256 is computed by CMakeLists.txt"
#endif

#define OWN_RECEIPT_MAX ((size_t)256 << 20)
#define COLUMN_MAX 100000u
#define FLAGS_MAX ((size_t)256 << 10)
#define FLAGS_TOTAL_MAX ((size_t)64 << 20)   /* bytes judged for all units together; units can share a string */
#define SHOWN_MAX 200u           /* bytes of a name or word from the .dSYM that a message or the report repeats */
#define DW_LANG_OBJC 0x10u
#define PROTOCOL_ROWS_MAX 4096   /* read for one send; past them it stays open */

/* ---- the receipt ---- */

/* V with room for one more item of EACH bytes after N, or NULL. */
static void *room(void *v, size_t n, size_t *cap, size_t each) {
    void *g;
    size_t want = *cap ? *cap * 2 : 256;
    if (n < *cap) return v;
    if (want < *cap || want > SIZE_MAX / each || !(g = realloc(v, want * each))) return NULL;
    *cap = want;
    return g;
}
static int hex(const char *s, size_t n) { return strlen(s) == n && strspn(s, "0123456789abcdef") == n; }
static int digit(char c) { return c <= '9' ? c - '0' : c - 'a' + 10; }

/* S up to the byte END, a decimal number of at most MAX as printf writes it; the rest after END, or NULL. */
static char *number(char *s, char end, uint32_t max, uint32_t *out) {
    uint64_t v = 0;
    char *p = s;
    for (; *p >= '0' && *p <= '9' && v <= max; p++) v = v * 10 + (uint64_t)(*p - '0');
    if (p == s || *p != end || v > max || (*s == '0' && p - s > 1)) return NULL;
    *out = (uint32_t)v;
    return end ? p + 1 : p;
}
static int name_byte(unsigned char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '$' || c >= 0x80;
}
/* Whether S is one name or more, a byte of ALSO allowed in it. */
static int named(const char *s, const char *also) {
    if (!*s) return 0;
    for (; *s; s++) if (!name_byte((unsigned char)*s) && !strchr(also, *s)) return 0;
    return 1;
}
static int names(const char *s) {   /* names joined by commas */
    return named(s, ",") && *s != ',' && s[strlen(s) - 1] != ',' && !strstr(s, ",,");
}
/* The producer's label: a base name, and #N where another unit had it first. */
static int label_ok(const char *s) {
    size_t n = strspn(s, "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789._+-");
    if (!n) return 0;
    if (!s[n]) return 1;
    return s[n] == '#' && s[n + 1] && strspn(s + n + 1, "0123456789") == strlen(s + n + 1);
}

static int by_label(const void *x, const void *y) { return strcmp(((const ObjcOwnUnit *)x)->label, ((const ObjcOwnUnit *)y)->label); }
/* By MD5, then no ARC first, then label. */
static int by_text(const void *x, const void *y) {
    const ObjcOwnUnit *p = *(const ObjcOwnUnit *const *)x, *q = *(const ObjcOwnUnit *const *)y;
    int c = memcmp(p->md5, q->md5, 16);
    if (!c) c = p->arc - q->arc;
    return c ? c : by_label(p, q);
}
static int by_place(const ObjcOwnRow *r, size_t unit, uint32_t line, uint32_t col) {
    if (r->unit != unit) return r->unit < unit ? -1 : 1;
    if (r->line != line) return r->line < line ? -1 : 1;
    return (r->col > col) - (r->col < col);
}
/* Strings of one receipt stand in its order. */
static int rows_order(const void *x, const void *y) {
    const ObjcOwnRow *p = x, *q = y;
    int c = by_place(p, q->unit, q->line, q->col);
    return c ? c : (p->form > q->form) - (p->form < q->form);
}
static int members_order(const void *x, const void *y) {
    const ObjcOwnMember *p = x, *q = y;
    int c = (p->unit > q->unit) - (p->unit < q->unit);
    if (!c) c = strcmp(p->name, q->name);
    return c ? c : (p->name > q->name) - (p->name < q->name);
}

typedef struct { size_t units, rows, members, last; const char *path; size_t line; ObjcAnalysis *a; ObjcOwnSource *o; } Reader;

static int damaged(const Reader *r, const char *what) {
    return objc_fail(r->a, "malformed-own-source-receipt", NULL, 0, "%s:%zu: %s", r->path, r->line, what);
}
/* The unit with LABEL, once the unit rows are sorted, or SIZE_MAX. */
static size_t labelled(Reader *r, const char *label) {
    ObjcOwnUnit key, *hit;
    if (r->last < r->o->nunits && !strcmp(r->o->units[r->last].label, label)) return r->last;
    key.label = label;
    if (!(hit = bsearch(&key, r->o->units, r->o->nunits, sizeof key, by_label))) return SIZE_MAX;
    return r->last = (size_t)(hit - r->o->units);
}
static int unit_row(Reader *r, char **col, int n) {
    ObjcOwnSource *o = r->o;
    ObjcOwnUnit *u;
    int i, arc = n == 5 && !strcmp(col[4], "arc");
    if (n != 5 || !label_ok(col[1]) || !hex(col[2], 64) || !hex(col[3], 32) || (!arc && strcmp(col[4], "noarc")))
        return damaged(r, "a malformed unit row");
    if (!(u = room(o->units, o->nunits, &r->units, sizeof *u))) return objc_fail(r->a, "out-of-memory", NULL, 0, "own-source receipt");
    o->units = u; u += o->nunits++;
    u->label = col[1]; u->sha256 = col[2]; u->arc = arc;
    for (i = 0; i < 16; i++) u->md5[i] = (uint8_t)(digit(col[3][2 * i]) << 4 | digit(col[3][2 * i + 1]));
    return OBJC_OK;
}
static int send_row(Reader *r, char **col, int n) {
    static const char *const FORMS[] = {"message", "super", "property-get", "property-set", "subscript-get", "subscript-set",
                                        "for-in", "literal", "runtime", "unmodelled", NULL};
    ObjcOwnSource *o = r->o;
    ObjcOwnRow *w, row;
    char *p;
    int k, ok = n == 9;
    memset(&row, 0, sizeof row);
    if (ok) {
        for (k = 0; FORMS[k] && strcmp(FORMS[k], col[3]); k++) ;
        ok = FORMS[k] && (p = number(col[2], ':', UINT32_MAX, &row.line)) && number(p, 0, COLUMN_MAX, &row.col) &&
             (named(col[5], ":") || !strcmp(col[5], "?")) && *col[8] && col[4][0] && !col[4][1];
        row.kind = col[4][0];
        if (!strcmp(col[7], "blocked")) { row.state = OBJC_OWN_BLOCKED; ok = ok && row.kind == '?' && !strcmp(col[6], "-"); }
        else {
            row.state = !strcmp(col[7], "typed") ? OBJC_OWN_TYPED : OBJC_OWN_PROTOCOL;
            ok = ok && (row.kind == '+' || row.kind == '-') && *col[5] != '?' &&
                 (row.state == OBJC_OWN_TYPED ? named(col[6], "") : !strcmp(col[7], "protocol") && names(col[6]));
        }
    }
    if (!ok) return damaged(r, "a malformed send row");
    if ((row.unit = labelled(r, col[1])) == SIZE_MAX) return damaged(r, "a row of no unit");
    row.form = col[3]; row.selector = col[5]; row.cls = col[6]; row.type = col[8];
    if (!(w = room(o->rows, o->nrows, &r->rows, sizeof *w))) return objc_fail(r->a, "out-of-memory", NULL, 0, "own-source receipt");
    o->rows = w; w[o->nrows++] = row;
    return OBJC_OK;
}
static int protocol_row(Reader *r, char **col, int n) {
    ObjcOwnSource *o = r->o;
    ObjcOwnMember *w, m;
    int inherits = n == 6 && !strcmp(col[5], "inherits");
    memset(&m, 0, sizeof m);
    if (n != 6 || !named(col[2], "") || (inherits ? strcmp(col[3], "-") || !named(col[4], "")
                                                  : (strcmp(col[3], "+") && strcmp(col[3], "-")) || !named(col[4], ":") ||
                                                    (strcmp(col[5], "required") && strcmp(col[5], "optional"))))
        return damaged(r, "a malformed protocol row");
    if ((m.unit = labelled(r, col[1])) == SIZE_MAX) return damaged(r, "a row of no unit");
    m.name = col[2]; m.member = col[4]; m.kind = inherits ? 0 : col[3][0]; m.required = !strcmp(col[5], "required");
    if (!(w = room(o->members, o->nmembers, &r->members, sizeof *w))) return objc_fail(r->a, "out-of-memory", NULL, 0, "own-source receipt");
    o->members = w; w[o->nmembers++] = m;
    return OBJC_OK;
}
/* The unit rows are all read: by label, no two alike, and one MD5 one text. */
static int units_read(Reader *r) {
    ObjcOwnSource *o = r->o;
    size_t i;
    if (!o->nunits) return damaged(r, "no units");
    qsort(o->units, o->nunits, sizeof *o->units, by_label);
    for (i = 1; i < o->nunits; i++) if (!by_label(&o->units[i - 1], &o->units[i])) return damaged(r, "two units of one label");
    if (!(o->texts = malloc(o->nunits * sizeof *o->texts))) return objc_fail(r->a, "out-of-memory", NULL, 0, "own-source receipt");
    for (i = 0; i < o->nunits; i++) o->texts[i] = &o->units[i];
    qsort(o->texts, o->nunits, sizeof *o->texts, by_text);
    for (i = 1; i < o->nunits; i++)
        if (!memcmp(o->texts[i - 1]->md5, o->texts[i]->md5, 16) && strcmp(o->texts[i - 1]->sha256, o->texts[i]->sha256))
            return damaged(r, "one MD5 of two texts");
    return OBJC_OK;
}
static int header_row(Reader *r, int at, char **col, int n) {
    static const char *const KEY[] = {"# objc-own-source-receipt 1", "libclang", "sdk", "tool"};
    if (n != (at ? 2 : 1) || strcmp(col[0], KEY[at]) || (at == 1 && !*col[1]) || (at > 1 && !hex(col[1], 64)))
        return damaged(r, "not the header of an own-source receipt, format 1");
    if (at == 3 && strcmp(col[1], OBJC_OWN_SOURCE_INVENTORY_SHA256))
        return objc_fail(r->a, "own-source-tool-mismatch", NULL, 0,
                         "%s was written by receipt tool %.16s..., not this drydock-objc's (%.16s...): run its own-receipt again",
                         r->path, col[1], OBJC_OWN_SOURCE_INVENTORY_SHA256);
    return OBJC_OK;
}
/* The line that ends a receipt; REST is what follows it. */
static int end_row(const Reader *r, char **col, int n, const char *rest) {
    uint32_t count;
    if (n != 2 || !number(col[1], 0, UINT32_MAX, &count)) return damaged(r, "a malformed end line");
    if (count != r->line - 1) return damaged(r, "an end line that counts other than the lines before it");
    return *rest ? damaged(r, "a line after the end line") : OBJC_OK;
}
static int read_rows(Reader *r, char *s) {
    static const struct { const char *name; int (*row)(Reader *, char **, int); } KIND[] = {
        {"unit", unit_row}, {"protocol", protocol_row}, {"send", send_row}};
    int at = 0, k, last = 0, rc;
    while (*s) {
        char *col[10], *end = strchr(s, '\n'), *p = s;
        int n = 0;
        *end = 0;
        r->line++;
        while (n < 10) { col[n++] = p; if (!(p = strchr(p, '\t'))) break; *p++ = 0; }
        s = end + 1;
        if (at < 4) { if ((rc = header_row(r, at++, col, n))) return rc; continue; }
        if (!strcmp(col[0], "end")) {
            if ((rc = end_row(r, col, n, s))) return rc;
            return last ? OBJC_OK : units_read(r);
        }
        for (k = 0; k < 3 && strcmp(col[0], KIND[k].name); k++) ;
        if (k == 3) return damaged(r, "an unknown row");
        if (k < last) return damaged(r, "a row out of place");
        if (k && !last && (rc = units_read(r))) return rc;
        last = k;
        if ((rc = KIND[k].row(r, col, n))) return rc;
    }
    return damaged(r, at < 4 ? "no complete header" : "no end line, so it is cut short");
}
/* FILE's bytes, NUL-terminated: 0, 1 past OWN_RECEIPT_MAX, or -1. */
static int slurp(FILE *f, char **buf, size_t *size) {
    size_t cap = (size_t)1 << 20, got;
    char *b = malloc(cap + 1), *g;
    *size = 0;
    while (b && (got = fread(b + *size, 1, cap - *size, f)) > 0) {
        *size += got;
        if (*size > OWN_RECEIPT_MAX) { free(b); return 1; }
        if (*size < cap) continue;
        cap *= 2;
        if (!(g = realloc(b, cap + 1))) { free(b); b = NULL; } else b = g;
    }
    if (!b || ferror(f)) { free(b); return -1; }
    b[*size] = 0;
    *buf = b;
    return 0;
}
int objc_load_own_receipt(ObjcAnalysis *a, const char *path) {
    unsigned char d[CC_SHA256_DIGEST_LENGTH];
    ObjcOwnSource *o = calloc(1, sizeof *o);
    FILE *f;
    Reader r;
    size_t size;
    int i, rc;
    if (!o) return objc_fail(a, "out-of-memory", NULL, 0, "own-source receipt");
    a->own = o;
    if (!(f = fopen(path, "rb"))) return objc_fail(a, "unreadable-input", NULL, 0, "own-source receipt %s: %s", path, strerror(errno));
    rc = slurp(f, &o->buf, &size);
    fclose(f);
    if (rc) return objc_fail(a, rc > 0 ? "oversized-input" : "unreadable-input", NULL, 0, "own-source receipt %s", path);
    CC_SHA256(o->buf, (CC_LONG)size, d);
    for (i = 0; i < CC_SHA256_DIGEST_LENGTH; i++) snprintf(o->sha256 + 2 * i, 3, "%02x", d[i]);
    memset(&r, 0, sizeof r);
    r.path = path; r.a = a; r.o = o; r.last = SIZE_MAX;
    if (!size || strlen(o->buf) != size || o->buf[size - 1] != '\n') return damaged(&r, "not newline-terminated text");
    if (!objc_utf8_ok((const unsigned char *)o->buf)) return damaged(&r, "not UTF-8");
    if ((rc = read_rows(&r, o->buf))) return rc;
    if (o->nrows) qsort(o->rows, o->nrows, sizeof *o->rows, rows_order);
    if (o->nmembers) qsort(o->members, o->nmembers, sizeof *o->members, members_order);
    return OBJC_OK;
}

size_t objc_own_rows(const ObjcOwnSource *o, size_t unit, uint32_t line, uint32_t col, const ObjcOwnRow **rows) {
    size_t lo = 0, hi = o->nrows, end;
    *rows = NULL;
    if (!line || !col) return 0;
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        if (by_place(&o->rows[mid], unit, line, col) < 0) lo = mid + 1; else hi = mid;
    }
    for (end = lo, hi = o->nrows; end < hi;) {
        size_t mid = end + (hi - end) / 2;
        if (by_place(&o->rows[mid], unit, line, col) <= 0) end = mid + 1; else hi = mid;
    }
    if (end > lo) *rows = &o->rows[lo];
    return end - lo;
}

/* The first of O's protocol rows of NAME in UNIT; the others follow it. */
static size_t members_of(const ObjcOwnSource *o, size_t unit, const char *name) {
    size_t lo = 0, hi = o->nmembers;
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        const ObjcOwnMember *m = &o->members[mid];
        if (m->unit < unit || (m->unit == unit && strcmp(m->name, name) < 0)) lo = mid + 1; else hi = mid;
    }
    return lo;
}

/* ---- the units ---- */

/* The first SHOWN_MAX bytes of S as a new string that a report can carry, or NULL when out of memory. */
static char *legible(const char *s) {
    size_t n = strnlen(s, SHOWN_MAX + 1), i;
    int cut = n > SHOWN_MAX, plain = 1;
    char *t = malloc(4 * (size_t)SHOWN_MAX + 4), *p = t;
    if (!t) return NULL;
    if (cut) for (n = SHOWN_MAX - 1; n && ((unsigned char)s[n] & 0xc0) == 0x80; n--) ;
    memcpy(t, s, n); t[n] = 0;
    for (i = 0; i < n; i++) plain &= (unsigned char)t[i] >= 0x20 && t[i] != 0x7f;
    if (plain && objc_utf8_ok((const unsigned char *)t)) p += n;
    else for (i = 0; i < n; i++) p += sprintf(p, s[i] < 0x20 || s[i] > 0x7e ? "\\x%02x" : "%c", (unsigned char)s[i]);
    strcpy(p, cut ? "..." : "");
    return t;
}
static int why_not(char *why, size_t whysz, const char *fmt, ...) __attribute__((format(printf, 3, 4)));
static int why_not(char *why, size_t whysz, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(why, whysz, fmt, ap);
    va_end(ap);
    return -1;
}

/* The word itself; anything that starts with it; it and a version, digits and dots; it and a next word; no such start. */
enum { ALONE, JOINED, VERSIONED, VALUE, REFUSED };
typedef struct { const char *word; int how; const char *value[2]; } OwnFlag;
/* What own-receipt's own parse makes no difference of: the text includes nothing and has no directive but #pragma. */
static const OwnFlag OWN_FLAGS[] = {
    {"-Wp,", REFUSED, {0}}, {"-Wa,", REFUSED, {0}}, {"-ObjC", REFUSED, {0}}, {"-Wwrite-strings", REFUSED, {0}},
    {"-W", JOINED, {0}}, {"-O", JOINED, {0}},
    /* Not every -g: -gno-inline-line-tables gives an inlined send its caller's place. */
    {"-g", ALONE, {0}}, {"-gdwarf-5", ALONE, {0}}, {"-gline-tables-only", ALONE, {0}}, {"-grecord-command-line", ALONE, {0}},
    /* Not the strict ones, which read trigraphs, nor C89 and C23, whose literals have other types. */
    {"-std=gnu99", ALONE, {0}}, {"-std=gnu9x", ALONE, {0}}, {"-std=gnu11", ALONE, {0}}, {"-std=gnu1x", ALONE, {0}},
    {"-std=gnu17", ALONE, {0}}, {"-std=gnu18", ALONE, {0}},
    {"-c", ALONE, {0}}, {"-w", ALONE, {0}}, {"-pipe", ALONE, {0}}, {"-m64", ALONE, {0}},
    {"-mmacos-version-min=", JOINED, {0}}, {"-mmacosx-version-min=", JOINED, {0}}, {"-mlinker-version=", JOINED, {0}},
    {"--target=x86_64-apple-macos", VERSIONED, {0}}, {"--target=x86_64-apple-macosx", VERSIONED, {0}}, {"--target=x86_64-apple-darwin", VERSIONED, {0}},
    {"-arch", VALUE, {0}},
    {"-fobjc-arc", ALONE, {0}}, {"-fno-objc-arc", ALONE, {0}}, {"-fblocks", ALONE, {0}}, {"-fPIC", ALONE, {0}}, {"-fno-common", ALONE, {0}},
    {"-fvisibility=", JOINED, {0}}, {"-fstack-protector", JOINED, {0}}, {"-fno-omit-frame-pointer", ALONE, {0}},
    {"-fno-cxx-modules", ALONE, {0}}, {"-ffile-prefix-map=", JOINED, {0}}, {"-fdebug-prefix-map=", JOINED, {0}}, {"-flto", JOINED, {0}},
    {"--mavergreen-own-libcxx", ALONE, {0}}, {"-fuse-ld=", JOINED, {0}}, {"--ld-path=", JOINED, {0}},
    {"-I", VALUE, {0}}, {"-I", JOINED, {0}}, {"-F", JOINED, {0}}, {"-isystem", VALUE, {0}}, {"-iframework", VALUE, {0}}, {"-idirafter", VALUE, {0}},
    {"-isysroot", VALUE, {0}}, {"-resource-dir", VALUE, {0}}, {"-o", VALUE, {0}},
    {"-x", VALUE, {"objective-c"}}, {"-mllvm", VALUE, {"-enable-tail-merge=0", "-sink-common-insts=0"}},
};

/* The next word of *S into W, as clang writes DW_AT_APPLE_flags: words split by one space, a space or backslash in a word
 * after a backslash. 1; 0 at the end; -1 where clang can't have written it. */
static int next_word(const char **s, char *w) {
    const char *p = *s;
    if (!p) return 0;
    for (; *p && *p != ' '; p++) {
        if (*p == '\\' && *++p != '\\' && *p != ' ') return -1;
        *w++ = *p;
    }
    *w = 0;
    *s = *p ? p + 1 : NULL;
    return 1;
}
/* The entry of OWN_FLAGS that lists the word W, or NULL. */
static const OwnFlag *listed(const char *w) {
    size_t k, n;
    for (k = 0; k < sizeof OWN_FLAGS / sizeof *OWN_FLAGS; k++) {
        const OwnFlag *f = &OWN_FLAGS[k];
        n = strlen(f->word);
        if (!strncmp(w, f->word, n) && (!w[n] || f->how == JOINED || f->how == REFUSED || (f->how == VERSIONED && !w[n + strspn(w + n, "0123456789.")])))
            return f->how == REFUSED ? NULL : f;
    }
    return NULL;
}
/* W holds the longest word of S. *INPUT, NULL at first, is the caller's to free. */
static int judge_flags(const char *s, char *w, char **input, int *arc, char *why, size_t whysz) {
    int got = next_word(&s, w);
    *arc = 0;
    if (got == 1 && (!*w || *w == '-')) return why_not(why, whysz, "its recorded command line names no compiler");
    while (got == 1 && (got = next_word(&s, w)) == 1) {
        const OwnFlag *f = *w == '-' ? listed(w) : NULL;
        char *shown;
        if (f && f->how == VALUE) {
            if (!(got = next_word(&s, w))) return why_not(why, whysz, "its recorded command line ends at %s", f->word);
            if (got < 0 || !f->value[0] || !strcmp(w, f->value[0]) || (f->value[1] && !strcmp(w, f->value[1]))) continue;
        } else if (f) {
            if (!strcmp(w, "-fobjc-arc")) *arc = 1;
            if (!strcmp(w, "-fno-objc-arc")) *arc = 0;
            continue;
        }
        if (!(shown = legible(w))) return why_not(why, whysz, "out of memory");
        if (!f && *w && *w != '-' && !*input) { *input = shown; continue; }
        if (!f && *w && *w != '-') why_not(why, whysz, "its recorded command line names two input files, %s and %s", *input, shown);
        else why_not(why, whysz, "compiled with %s%s%s", f ? f->word : "", f ? " " : "", shown);
        free(shown);
        return -1;
    }
    if (got < 0) return why_not(why, whysz, "its recorded command line can't be split into words");
    return *input ? 0 : why_not(why, whysz, "its recorded command line names no input file");
}
int objc_own_flags(const char *flags, int *arc, char *why, size_t whysz) {
    size_t n = strnlen(flags, FLAGS_MAX + 1);
    char *w, *input = NULL;
    int rc;
    if (n > FLAGS_MAX) return why_not(why, whysz, "its recorded command line is over 256 KiB");
    if (!(w = malloc(n + 1))) return why_not(why, whysz, "out of memory");
    rc = judge_flags(flags, w, &input, arc, why, whysz);
    free(w); free(input);
    return rc;
}

/* The first of O's units, by_text, with MD5 and at least ARC, or SIZE_MAX. */
static size_t text_of(const ObjcOwnSource *o, const uint8_t md5[16], int arc) {
    size_t lo = 0, hi = o->nunits;
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        int c = memcmp(o->texts[mid]->md5, md5, 16);
        if (c < 0 || (!c && o->texts[mid]->arc < arc)) lo = mid + 1; else hi = mid;
    }
    return lo < o->nunits && !memcmp(o->texts[lo]->md5, md5, 16) ? lo : SIZE_MAX;
}
/* The receipt unit U was compiled from, in *TO: 0, -1 with why set, or 1 when its command line has more than the *LEFT bytes. */
static int bind_unit(const ObjcOwnSource *o, const ObjcDsymUnit *u, size_t *left, size_t *to, char *why, size_t whysz) {
    char md5[33];
    size_t t, n;
    int arc, i;
    if (u->line_version && u->line_version != 5)
        return why_not(why, whysz, "its line table is DWARF %u, not 5: compile it with -gdwarf-5", (unsigned)u->line_version);
    if (!u->nfiles) return why_not(why, whysz, "it has no line table that names a file");
    if (u->nfiles > 1)
        return why_not(why, whysz, "its line table names %zu files, not one: compile the output of clang -E -P, in a .m file, and not the original",
                       u->nfiles);
    if (!u->has_md5) return why_not(why, whysz, "its line table gives no MD5 of its file");
    if (u->language != DW_LANG_OBJC) return why_not(why, whysz, "its language is not Objective-C");
    if (text_of(o, u->md5, 0) == SIZE_MAX) {
        for (i = 0; i < 16; i++) snprintf(md5 + 2 * i, 3, "%02x", u->md5[i]);
        return why_not(why, whysz, "no text of the receipt has its MD5, %s: compile the very file, an output of clang -E -P, that own-receipt read", md5);
    }
    if (!u->flags) return why_not(why, whysz, "it records no command line: compile it with -grecord-command-line");
    if ((n = strnlen(u->flags, FLAGS_MAX + 1)) > *left) return 1;
    *left -= n;
    if (objc_own_flags(u->flags, &arc, why, whysz)) return -1;
    if ((t = text_of(o, u->md5, arc)) != SIZE_MAX && o->texts[t]->arc == arc) { *to = (size_t)(o->texts[t] - o->units); return 0; }
    return why_not(why, whysz, arc ? "compiled with ARC, but the receipt read it without: give own-receipt --arc for it"
                                   : "compiled without ARC, but the receipt read it with --arc");
}

int objc_bind_own_source(ObjcAnalysis *a) {
    ObjcOwnSource *o = a->own;
    size_t i, j, k, cap = 0, left = FLAGS_TOTAL_MAX;
    int any = 0, rc;
    if (!o) return OBJC_OK;
    if (!(o->bound = calloc(a->dsym->nslices ? a->dsym->nslices : 1, sizeof *o->bound))) return objc_fail(a, "out-of-memory", NULL, 0, "compile units");
    o->nbounds = a->dsym->nslices;
    for (i = 0; i < a->dsym->nslices; i++) {
        const ObjcDsymSlice *s = &a->dsym->slices[i];
        for (k = 0; k < a->n_slice_uuids && strcmp(a->slice_uuids[k].arch, s->arch); k++) ;
        if (k == a->n_slice_uuids || strncmp(s->arch, "x86_64", 6)) continue;
        if (!(o->bound[i] = malloc((s->nunits ? s->nunits : 1) * sizeof **o->bound))) return objc_fail(a, "out-of-memory", NULL, 0, "compile units");
        for (j = 0; j < s->nunits; j++) {
            char why[1024];
            ObjcOwnUnbound *w;
            any = 1;
            o->bound[i][j] = SIZE_MAX;
            if (!(rc = bind_unit(o, &s->units[j], &left, &o->bound[i][j], why, sizeof why))) { o->nbound++; continue; }
            if (rc > 0) return objc_fail(a, "oversized-input", NULL, 0, "the command lines that the .dSYM records for the receipt's units come to over 64 MiB");
            if (!(w = room(o->unbound, o->nunbound, &cap, sizeof *w))) return objc_fail(a, "out-of-memory", NULL, 0, "compile units");
            o->unbound = w; w += o->nunbound++;
            w->name = s->units[j].name ? legible(s->units[j].name) : NULL;
            if (!(w->reason = strdup(why)) || (s->units[j].name && !w->name)) return objc_fail(a, "out-of-memory", NULL, 0, "compile units");
        }
    }
    o->measured = 1;
    if (o->nbound) return OBJC_OK;
    for (i = 0; i < o->nunbound; i++)
        objc_fail(a, "own-source-unbound", NULL, 0, "%s: %s", o->unbound[i].name ? o->unbound[i].name : "a unit without a name", o->unbound[i].reason);
    return any ? OBJC_CANNOT_MEASURE : objc_fail(a, "own-source-unbound", NULL, 0, "the .dSYM's x86_64 slice has no compile unit");
}
size_t objc_own_unit(const ObjcAnalysis *a, size_t slice, const ObjcDsymUnit *u) {
    const ObjcOwnSource *o = a->own;
    if (!o || !o->bound || slice >= o->nbounds || !o->bound[slice]) return SIZE_MAX;
    return o->bound[slice][u - a->dsym->slices[slice].units];
}

/* ---- the sends ---- */

/* The outermost function holding VA, as its DIE, or UINT64_MAX for none, or more than one. */
static uint64_t outermost(const ObjcInlineMap *m, uint64_t va) {
    uint32_t node;
    size_t n = objc_inline_chain(m, va, &node, 1);
    return n && n != OBJC_INLINE_AMBIGUOUS ? m->nodes[node].die : UINT64_MAX;
}
/* How many symbols the function holding E has: 0 too where the nearest one before E isn't at the function's start. */
static size_t symbols_of(const ObjcDsymSlice *d, const ObjcEvidence *e) {
    size_t lo = 0, hi = d->nfunctions, n = 0;
    uint64_t at;
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        if (d->functions[mid] <= e->address) lo = mid + 1; else hi = mid;
    }
    if (!lo) return 0;
    at = d->functions[lo - 1];
    if (outermost(&d->map, at) != e->chain_die[0] || (at && outermost(&d->map, at - 1) == e->chain_die[0])) return 0;
    while (n < lo && d->functions[lo - 1 - n] == at) n++;
    return n;
}
/* The protocol of an id<...> that a send can rest on, and it or the one it inherits that requires the method in 10.9. */
typedef struct { char listed[256], by[256]; } Protocol;

/* Whether the source's protocol NAME, with what it inherits in UNIT, requires KIND SEL and declares nothing that the 10.9
 * protocol of the same name doesn't. *LEFT rows can still be read. */
static int source_requires(const ObjcAnalysis *a, size_t unit, const char *name, const char *kind, const char *sel, size_t *left) {
    const ObjcOwnSource *o = a->own;
    const char *names[OBJC_CHAIN_MAX];
    size_t n = 1, i, j, k;
    int required = 0;
    names[0] = name;
    for (i = 0; i < n; i++)
        for (j = members_of(o, unit, names[i]); j < o->nmembers && o->members[j].unit == unit && !strcmp(o->members[j].name, names[i]); j++) {
            const ObjcOwnMember *m = &o->members[j];
            char is[2] = {m->kind, 0};
            if (!*left) return 0;
            --*left;
            if (!m->kind) {
                for (k = 0; k < n && strcmp(names[k], m->member); k++) ;
                if (k == OBJC_CHAIN_MAX) return 0;
                if (k == n) names[n++] = m->member;
            } else if (!objc_floor_protocol_declares(a, m->name, is, m->member)) return 0;
            else if (!strcmp(is, kind) && !strcmp(m->member, sel)) {
                if (!m->required) return 0;
                required = 1;
            }
        }
    return required;
}
/* Whether a protocol of R's id<...> requires R's method, in 10.9 and in the source. */
static int protocol_requires(const ObjcAnalysis *a, const ObjcOwnRow *r, Protocol *p) {
    const char *s = r->cls, kind[2] = {r->kind, 0};
    size_t n, left = PROTOCOL_ROWS_MAX;
    for (; *s && left; s += n, s += *s == ',', left--) {
        if ((n = strcspn(s, ",")) >= sizeof p->listed) continue;
        memcpy(p->listed, s, n); p->listed[n] = 0;
        if (objc_floor_protocol_requires(a, p->listed, kind, r->selector, p->by, sizeof p->by) &&
            source_requires(a, r->unit, p->listed, kind, r->selector, &left)) return 1;
        if (!left) return 0;
    }
    return 0;
}

/* The one row that the receipt has for S and that names its receiver's class, or protocol, then in *P; else NULL with why
 * set. *SELECTOR is the binary's, or else the one that the source gives, or NULL. */
static const ObjcOwnRow *row_of(const ObjcAnalysis *a, const ObjcSend *s, const char **selector, Protocol *p, char *why, size_t whysz) {
    const ObjcEvidence *e = &a->evidence[s->evidence];
    const ObjcOwnSource *o = a->own;
    const ObjcDsymSlice *d;
    const ObjcDsymUnit *u;
    const ObjcDwarfRow *at;
    const ObjcOwnRow *rows, *hit = NULL;
    size_t slice, unit, i, n, count = 0, symbols;
    uint64_t die;
    int found;
    char type[80];   /* ASCII, as a proof cuts a long reason anywhere */
    *selector = s->selector;
    for (slice = 0; slice < a->dsym->nslices && strcmp(a->dsym->slices[slice].arch, e->slice); slice++) ;
    if (slice == a->dsym->nslices) { why_not(why, whysz, "the .dSYM lacks its slice"); return NULL; }
    d = &a->dsym->slices[slice];
    if (e->chain_ambiguous) { why_not(why, whysz, "the .dSYM has two functions, or two inlined copies, at its address"); return NULL; }
    if (!e->function) { why_not(why, whysz, "the artifact has no symbol at its function's start, as after strip -x: analyze it before it is stripped"); return NULL; }
    if (!e->nchain) { why_not(why, whysz, "the .dSYM has no function at its address"); return NULL; }
    if (!d->has_locals) { why_not(why, whysz, "the .dSYM has no local symbols, so two functions could be folded into this one"); return NULL; }
    if ((symbols = symbols_of(d, e)) != 1) {
        why_not(why, whysz, symbols ? "two functions are folded into this one" : "the .dSYM has no symbol for its function, so another could be folded into it");
        return NULL;
    }
    if ((found = objc_dsym_line(d, e->address, &u, &at)) != 1) {
        why_not(why, whysz, found ? "the .dSYM has two line tables, or two parts of one, at its address" : "the .dSYM has no line for it");
        return NULL;
    }
    die = e->chain_die[e->nchain - 1];
    if (die < u->lo || die >= u->hi) { why_not(why, whysz, "the .dSYM has its function in one unit and its line in another"); return NULL; }
    if ((unit = objc_own_unit(a, slice, u)) == SIZE_MAX) { why_not(why, whysz, "its compile unit isn't bound to the receipt"); return NULL; }
    if (!at->line || !at->col) { why_not(why, whysz, "the compiler gives it no line and column, as it does a call merged from two"); return NULL; }
    n = objc_own_rows(o, unit, at->line, at->col, &rows);
    if (!*selector) {
        if (n != 1 || !strcmp(rows->selector, "?")) {
            if (n == 1) why_not(why, whysz, "neither the binary nor the receipt, at %s:%u:%u, gives its selector", o->units[unit].label, (unsigned)at->line, (unsigned)at->col);
            else why_not(why, whysz, "the binary gives no selector, and the receipt has %zu rows at %s:%u:%u, not one", n, o->units[unit].label, (unsigned)at->line, (unsigned)at->col);
            return NULL;
        }
        *selector = rows->selector;
    }
    for (i = 0; i < n; i++) if (!strcmp(rows[i].selector, *selector) || !strcmp(rows[i].selector, "?")) { hit = &rows[i]; count++; }
    if (count == 1 && (hit->state == OBJC_OWN_TYPED || (hit->state == OBJC_OWN_PROTOCOL && protocol_requires(a, hit, p)))) return hit;
    if (count != 1)
        why_not(why, whysz, "the receipt has %zu rows for it at %s:%u:%u, not one", count, o->units[unit].label, (unsigned)at->line, (unsigned)at->col);
    else {
        for (i = 0; i + 1 < sizeof type && hit->type[i]; i++) type[i] = hit->type[i] < 0x20 || hit->type[i] > 0x7e ? '?' : hit->type[i];
        type[i] = 0;
        why_not(why, whysz, "at %s:%u:%u the source gives its receiver no class%s: %s", o->units[unit].label, (unsigned)at->line, (unsigned)at->col,
                hit->state == OBJC_OWN_PROTOCOL ? ", and no protocol that requires its method in 10.9 as there" : "", type);
    }
    return NULL;
}

/* CLS and its superclasses, the first by the reference to LIB where not NULL, to a root: how many, or 0 where one isn't known. */
static size_t ancestry(const ObjcAnalysis *a, const char *cls, const char *lib, const char *chain[OBJC_CHAIN_MAX]) {
    size_t n;
    for (n = 0; n < OBJC_CHAIN_MAX; n++) {
        ObjcFloorClass q;
        const ObjcEvidence *c;
        ObjcFloorStatus st = objc_floor_class_bound(a, cls, lib, &q);
        chain[n] = cls;
        if (st == OBJC_FLOOR_ONE) {
            if (!q.one->super) return n + 1;
            cls = q.one->super; lib = NULL;
        } else {
            if (st == OBJC_FLOOR_COLLIDES || st == OBJC_FLOOR_SEVERAL || q.bound_maybe || !(c = objc_app_class(a, cls))) return 0;
            if (c->symbol && !strcmp(c->symbol, "root")) return n + 1;
            if (!c->owner) return 0;
            cls = c->owner; lib = c->bound;
        }
    }
    return 0;
}
/* Whether R's receiver contradicts what the binary measured of S's: another kind, or a class that is neither one's ancestor.
 * Not where a chain isn't known, nor for two legal casts: to a class of another root, as of an NSProxy that stands in for
 * one, and of a class object to its root class, whose instance it is. */
static int contradicts(const ObjcAnalysis *a, const ObjcSend *s, const ObjcOwnRow *r) {
    const char *p[OBJC_CHAIN_MAX], *q[OBJC_CHAIN_MAX];
    size_t np = ancestry(a, s->receiver, s->bound, p), nq = ancestry(a, r->cls, NULL, q), i;
    if (!np || !nq || strcmp(p[np - 1], q[nq - 1])) return 0;
    if (s->method_kind[0] == '+' && r->kind == '-' && nq == 1) return 0;
    if (s->method_kind[0] != r->kind) return 1;
    for (i = 0; i < np; i++) if (!strcmp(p[i], r->cls)) return 0;
    for (i = 0; i < nq; i++) if (!strcmp(q[i], s->receiver)) return 0;
    return 1;
}

static int in_provider(const ObjcAnalysis *a, uint64_t va) {
    size_t i, k;
    for (i = 0; i < a->n_providers; i++)
        for (k = 0; k < a->providers[i].n_ranges; k++)
            if (va >= a->providers[i].ranges[2 * k] && va < a->providers[i].ranges[2 * k + 1]) return 1;
    return 0;
}
/* A new string, or NULL when out of memory. */
static char *text(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static char *text(const char *fmt, ...) {
    va_list ap;
    char *s;
    int n;
    va_start(ap, fmt); n = vsnprintf(NULL, 0, fmt, ap); va_end(ap);
    if (n < 0 || !(s = malloc((size_t)n + 1))) return NULL;
    va_start(ap, fmt); vsnprintf(s, (size_t)n + 1, fmt, ap); va_end(ap);
    return s;
}
/* What the basis and the reason of a send say of a selector that the binary doesn't give. */
#define SOURCES_SELECTOR "the selector is the source's"
static int close_send(ObjcAnalysis *a, ObjcSend *s, const ObjcOwnRow *r, const Protocol *p) {
    const ObjcOwnUnit *u = &a->own->units[r->unit];
    const char *function = a->evidence[s->evidence].function;
    char kind[2] = {r->kind, 0};
    const int by_protocol = r->state == OBJC_OWN_PROTOCOL;
    char *basis = text("own-source receipt %.16s: %s %s at %s:%u:%u in %s, static type %s%s", a->own->sha256, r->form, r->selector,
                       u->label, (unsigned)r->line, (unsigned)r->col, function ? function : "-", r->type, s->selector ? "" : "; " SOURCES_SELECTOR);
    char *receiver = by_protocol ? text("id<%s>", p->listed) : NULL;
    int bad = !basis || (by_protocol && !receiver) || objc_set_string(&s->receiver, by_protocol ? receiver : r->cls) ||
              objc_set_string(&s->protocol, by_protocol ? p->by : NULL) || objc_set_string(&s->selector, r->selector) || objc_set_string(&s->method_kind, kind) ||
              objc_set_string(&s->basis, basis) || objc_set_string(&s->reason, NULL);
    free(basis); free(receiver);
    if (bad) return objc_fail(a, "out-of-memory", NULL, 0, "own source");
    s->origin = OBJC_ORIGIN_OWN_SOURCE; s->exact = 0; s->allocated = 0;
    a->own->closed++;
    return OBJC_OK;
}
static int leave_open(ObjcAnalysis *a, ObjcSend *s, const char *selector, const char *why) {
    char *reason = text("%s; own source: %s%s", s->reason ? s->reason : "-", selector && !s->selector ? SOURCES_SELECTOR ", but " : "", why);
    int bad = !reason || objc_set_string(&s->reason, reason) || (!s->selector && objc_set_string(&s->selector, selector));
    free(reason);
    return bad ? objc_fail(a, "out-of-memory", NULL, 0, "own source") : OBJC_OK;
}
int objc_apply_own_source(ObjcAnalysis *a) {
    size_t i;
    int status = OBJC_OK;
    if (!a->own) return OBJC_OK;
    for (i = 0; i < a->n_sends; i++) {
        ObjcSend *s = &a->sends[i];
        const ObjcEvidence *e = &a->evidence[s->evidence];
        const ObjcOwnRow *r;
        const char *selector;
        Protocol p;
        char why[400];
        if (e->incoming || e->image || in_provider(a, e->address)) continue;
        r = row_of(a, s, &selector, &p, why, sizeof why);
        if (s->origin == OBJC_ORIGIN_OPEN) {
            if (r ? close_send(a, s, r, &p) : leave_open(a, s, selector, why)) return OBJC_CANNOT_MEASURE;
        } else if (r && r->state == OBJC_OWN_TYPED && s->origin == OBJC_ORIGIN_MEASURED && contradicts(a, s, r))
            status = objc_fail(a, "own-source-disagreement", e->slice, e->address, "%s: the artifact measures the receiver %s%s; the receipt at %s:%u:%u says %c%s",
                               s->selector, s->method_kind, s->receiver, a->own->units[r->unit].label, (unsigned)r->line, (unsigned)r->col, r->kind, r->cls);
    }
    return status;
}

void objc_own_free(ObjcOwnSource *o) {
    size_t i;
    if (!o) return;
    for (i = 0; o->bound && i < o->nbounds; i++) free(o->bound[i]);
    for (i = 0; i < o->nunbound; i++) { free(o->unbound[i].name); free(o->unbound[i].reason); }
    free(o->bound); free(o->unbound); free(o->units); free(o->texts); free(o->rows); free(o->members); free(o->buf);
    free(o);
}
