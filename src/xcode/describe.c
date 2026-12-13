/* describe.c -- see describe.h. */

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "describe.h"
#include "flags.h"
#include "hmap.h"

static const char *const kLanguages[] = {"c", "objective-c", "c++", "objective-c++"};
static const char *const kTypes[] = {"sourcecode.c.c", "sourcecode.c.objc", "sourcecode.cpp.cpp",
                                     "sourcecode.cpp.objcpp"};
#define NLANG 4

const char *xd_language(const char *file_type) {
    size_t i;
    for (i = 0; file_type && i < NLANG; i++)
        if (strcmp(file_type, kTypes[i]) == 0) return kLanguages[i];
    return NULL;
}

/* The document so far, at most MAX bytes; FAILED once why is set. */
typedef struct {
    char *b;
    size_t n, cap, max;
    const char *target;
    char *why;
    size_t whysz;
    int failed;
} D;

static int fail(D *d, const char *fmt, ...) {
    va_list ap;
    if (!d->failed) {
        va_start(ap, fmt);
        vsnprintf(d->why, d->whysz, fmt, ap);
        va_end(ap);
        d->failed = 1;
    }
    return -1;
}

static void put(D *d, const char *s, size_t n) {
    if (d->failed) return;
    if (n > d->max - d->n) {
        fail(d, "target %s: its description would make more than %lu bytes of output", d->target,
             (unsigned long)d->max);
        return;
    }
    if (n > d->cap - d->n) {
        size_t c = d->cap ? d->cap : 1 << 16;
        char *m;
        while (c - d->n < n) c = c > d->max / 2 ? d->max : c * 2;
        if (!(m = realloc(d->b, c))) { fail(d, "out of memory"); return; }
        d->b = m;
        d->cap = c;
    }
    memcpy(d->b + d->n, s, n);
    d->n += n;
}
static void puts_(D *d, const char *s) { put(d, s, strlen(s)); }

/* 1 when S is UTF-8: no overlong form, surrogate or code point past U+10FFFF. */
static int utf8(const char *str) {
    const unsigned char *s = (const unsigned char *)str;
    while (*s) {
        unsigned long cp, min;
        size_t n, i;
        if (*s < 0x80) { s++; continue; }
        if (*s >= 0xc2 && *s <= 0xdf) n = 1, cp = *s & 0x1f, min = 0x80;
        else if (*s >= 0xe0 && *s <= 0xef) n = 2, cp = *s & 0x0f, min = 0x800;
        else if (*s >= 0xf0 && *s <= 0xf4) n = 3, cp = *s & 0x07, min = 0x10000;
        else return 0;
        for (i = 1; i <= n; i++) {
            if ((s[i] & 0xc0) != 0x80) return 0;
            cp = cp << 6 | (s[i] & 0x3f);
        }
        if (cp < min || cp > 0x10ffff || (cp >= 0xd800 && cp <= 0xdfff)) return 0;
        s += n + 1;
    }
    return 1;
}

/* S as a JSON string, as write_inputs quotes one: " and \ escaped, a control character as \u00xx, the rest as it
 * is; a string not UTF-8 is refused, WHAT and WHAT2 naming it. */
static void str(D *d, const char *s, const char *what, const char *what2) {
    char u[8];
    const char *run;
    if (d->failed) return;
    if (!s) { put(d, "null", 4); return; }
    if (!utf8(s)) {
        fail(d, "target %s: %s%s is not UTF-8, which a JSON document cannot hold", d->target, what, what2);
        return;
    }
    put(d, "\"", 1);
    while (*s) {
        unsigned char c;
        for (run = s; *s && *s != '"' && *s != '\\' && (unsigned char)*s >= 0x20; s++) {}
        put(d, run, (size_t)(s - run));
        if (!*s) break;
        c = (unsigned char)*s++;
        if (c == '"' || c == '\\') u[0] = '\\', u[1] = (char)c, put(d, u, 2);
        else snprintf(u, sizeof u, "\\u%04x", c), put(d, u, 6);
    }
    put(d, "\"", 1);
}

/* E's COMPILER_FLAGS split into words: 0 with *w and *n (none: NULL and 0), or -1 refused, naming the source. */
static int per_file(D *d, const XEntry *e, char ***w, size_t *n) {
    const char *bad;
    *w = NULL;
    *n = 0;
    if (e->compiler_flags_why)
        return fail(d, "target %s: source %s: its build file has %s", d->target, e->path, e->compiler_flags_why);
    if (!e->compiler_flags) return 0;
    if (strchr(e->compiler_flags, '$'))
        return fail(d, "target %s: source %s: COMPILER_FLAGS = %s: no golden pins how Xcode expands a reference to a "
                    "setting there", d->target, e->path, e->compiler_flags);
    if (!xf_split(e->compiler_flags, 1, w, n, &bad)) return 0;
    if (strcmp(bad, "out of memory") == 0) return fail(d, "out of memory");
    return fail(d, "target %s: source %s: COMPILER_FLAGS = %s: no golden pins how Xcode splits a value with %s",
                d->target, e->path, e->compiler_flags, bad);
}

/* Which languages T's compiled sources use, as bits of kLanguages; -1 refused, naming the source. */
static int languages(D *d, const XTarget *t) {
    size_t i, l;
    int used = 0;
    for (i = 0; i < t->n; i++) {
        const XEntry *e = &t->entries[i];
        const char *lang;
        if (e->phase != XP_SOURCES || e->kind != XK_SOURCE) continue;
        if (e->file_type_why)
            return fail(d, "target %s: source %s has %s", d->target, e->path, e->file_type_why);
        if (!e->file_type)
            return fail(d, "target %s: source %s has no file type, and no golden pins a language by extension alone",
                        d->target, e->path);
        if (!(lang = xd_language(e->file_type)))
            return fail(d, "target %s: source %s is of file type %s, which is no language describe knows (c, "
                        "objective-c, c++, objective-c++)", d->target, e->path, e->file_type);
        for (l = 0; l < NLANG; l++)
            if (lang == kLanguages[l]) used |= (1 << l);
    }
    return used;
}

static void settings(D *d, const XSettings *s) {
    size_t i;
    int first = 1;
    puts_(d, ",\n \"settings\":{");
    for (i = 0; i < xs_count(s) && !d->failed; i++) {
        if (!*xs_value(s, i)) continue;   /* as drydock-xcode settings, which prints no empty value */
        puts_(d, first ? "\n  " : ",\n  ");
        first = 0;
        str(d, xs_name(s, i), "the name of setting ", xs_name(s, i));
        puts_(d, ":{\"value\":");
        str(d, xs_value(s, i), "the value of setting ", xs_name(s, i));
        puts_(d, ",\"origin\":");
        str(d, xs_origin(s, i), "the origin of setting ", xs_name(s, i));
        puts_(d, "}");
    }
    puts_(d, "}");
}

/* The arguments of each language USED: refused as drydock-xcode flags refuses the first that it refuses. */
static void flags(D *d, const XProject *p, size_t target, const XSettings *s, int used) {
    char w[2048];
    size_t l, i, n;
    XArg *a;
    int first = 1;
    for (l = 0; l < NLANG && !(used & (1 << l)); l++) {}
    if (l < NLANG && xh_check(p, target, s, w, sizeof w)) {
        fail(d, "target %s, %s: flags needs the header maps hmap cannot write: %s", d->target, kLanguages[l], w);
        return;
    }
    puts_(d, ",\n \"flags\":{");
    for (l = 0; l < NLANG && !d->failed; l++) {
        if (!(used & (1 << l))) continue;
        if (xf_flags(s, kLanguages[l], &a, &n, w, sizeof w)) {
            fail(d, "target %s, %s: %s", d->target, kLanguages[l], w);
            return;
        }
        puts_(d, first ? "\n  \"" : ",\n  \"");
        first = 0;
        puts_(d, kLanguages[l]);
        puts_(d, "\":[");
        for (i = 0; i < n && !d->failed; i++) {
            puts_(d, i ? ",\n   {\"arg\":" : "\n   {\"arg\":");
            str(d, a[i].arg, "an argument from ", a[i].setting);
            puts_(d, ",\"setting\":");
            str(d, a[i].setting, "the name of setting ", a[i].setting);
            puts_(d, "}");
        }
        puts_(d, "]");
        xf_free(a, n);
    }
    puts_(d, "}");
}

static void entries(D *d, const XTarget *t, XPhase ph) {
    static const char *const names[] = {"sources", "headers", "resources"};
    size_t i, k, n;
    int first = 1;
    char **w;
    puts_(d, ",\n \"");
    puts_(d, names[ph]);
    puts_(d, "\":[");
    for (i = 0; i < t->n && !d->failed; i++) {
        const XEntry *e = &t->entries[i];
        if (e->phase != ph) continue;
        puts_(d, first ? "\n  {\"path\":" : ",\n  {\"path\":");
        first = 0;
        str(d, e->path, "the path of ", e->path);
        if (ph == XP_SOURCES) {
            puts_(d, ",\"language\":");
            if (e->kind == XK_SOURCE) str(d, xd_language(e->file_type), "", "");
            else puts_(d, "null");
            puts_(d, ",\"flags\":[");
            if (per_file(d, e, &w, &n)) return;
            for (k = 0; k < n; k++) {
                if (k) puts_(d, ",");
                str(d, w[k], "a COMPILER_FLAGS argument of ", e->path);
            }
            xf_free_words(w, n);
            puts_(d, "]");
        } else if (ph == XP_HEADERS) {
            puts_(d, ",\"visibility\":");
            str(d, e->visibility, "", "");
        } else {
            puts_(d, ",\"variant\":");
            if (e->variant) str(d, e->variant, "the variant of ", e->path);
            else puts_(d, "null");
        }
        puts_(d, "}");
    }
    puts_(d, "]");
}

static void target(D *d, const XProject *p, size_t i, const XSettingsOpts *o) {
    const XTarget *t = xp_target(p, i);
    XSettings *s;
    char w[2048];
    size_t k;
    int used;
    char **words;
    size_t nw;
    d->target = t->name;
    if (xs_resolve(p, i, o, &s, w, sizeof w)) {
        fail(d, "target %s: %s", t->name, w);
        return;
    }
    /* Each source's language and COMPILER_FLAGS, then the arguments of the languages used. */
    if ((used = languages(d, t)) < 0) { xs_free(s); return; }
    for (k = 0; k < t->n && !d->failed; k++)
        if (t->entries[k].phase == XP_SOURCES && !per_file(d, &t->entries[k], &words, &nw))
            xf_free_words(words, nw);
    if (d->failed) { xs_free(s); return; }
    if (i == 0) {
        const char *config = xs_get(s, "CONFIGURATION");
        puts_(d, "{\"schema\":1,\"xcode\":");
        str(d, xs_xcode(s), "the Xcode version", "");
        puts_(d, ",\"configuration\":");
        str(d, config ? config : "", "the configuration", "");
        puts_(d, ",\"sdk\":");
        str(d, o->sdk ? o->sdk : "macosx", "the SDK", "");
        puts_(d, ",\"arch\":");
        str(d, o->arch, "the arch", "");
        puts_(d, ",\"targets\":[\n");
    } else puts_(d, ",\n");
    puts_(d, "{\"name\":");
    str(d, t->name, "its name", "");
    puts_(d, ",\n \"directory\":");
    str(d, xs_get(s, "PROJECT_DIR"), "PROJECT_DIR", "");
    settings(d, s);
    flags(d, p, i, s, used);
    xs_free(s);
    entries(d, t, XP_SOURCES);
    entries(d, t, XP_HEADERS);
    entries(d, t, XP_RESOURCES);
    puts_(d, "}");
}

int xd_describe(const XProject *p, const XSettingsOpts *o, char **out, size_t *n, char *why, size_t whysz) {
    D d;
    size_t i;
    memset(&d, 0, sizeof d);
    d.max = xp_output_cap();
    d.why = why;
    d.whysz = whysz;
    d.target = "(none)";
    *out = NULL;
    *n = 0;
    if (!o->arch) { snprintf(why, whysz, "describe needs an arch"); return 1; }
    if (!xp_count(p)) { snprintf(why, whysz, "describe needs a target"); return 1; }
    for (i = 0; i < xp_count(p) && !d.failed; i++) target(&d, p, i, o);
    puts_(&d, "]}\n");
    if (d.failed) {
        free(d.b);
        return 1;
    }
    *out = d.b;
    *n = d.n;
    return 0;
}
