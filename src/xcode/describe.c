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

static const char *const kKinds[][2] = {
    {"com.apple.product-type.application", "application"},
    {"com.apple.product-type.framework", "framework"},
    {"com.apple.product-type.library.static", "static-library"},
    {"com.apple.product-type.library.dynamic", "dynamic-library"},
    {"com.apple.product-type.bundle", "bundle"},
    {"com.apple.product-type.tool", "tool"},
    {"com.apple.product-type.bundle.unit-test", "unit-test"},
};

const char *xd_kind(const char *product_type) {
    size_t i;
    for (i = 0; product_type && i < sizeof kKinds / sizeof *kKinds; i++)
        if (strcmp(product_type, kKinds[i][0]) == 0) return kKinds[i][1];
    return NULL;
}

const char *xd_language(const char *file_type) {
    size_t i;
    for (i = 0; file_type && i < NLANG; i++)
        if (strcmp(file_type, kTypes[i]) == 0) return kLanguages[i];
    return NULL;
}

/* The document so far, at most MAX bytes; FAILED once why is set, or with a census, once nothing more can be added
 * (OOM: memory ran out). WHERE is "target T", the census's; MET, a refusal was met. */
typedef struct {
    char *b;
    size_t n, cap, max;
    const char *target;
    char *why;
    size_t whysz;
    int failed, oom, met;
    XRefusals *census;
    char *where;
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

static int oom(D *d) {
    if (!d->census) return fail(d, "out of memory");
    d->failed = d->oom = 1;
    return -1;
}

/* A refusal of the target, in LANGUAGE (NULL: none), "target T[, LANGUAGE]: WHY": -1, why set, or with a census, added
 * to it rooted at ROOT (NULL: the refusal itself), and 0, to go on (-1 out of memory). */
static int refuse(D *d, const char *language, const char *root, const char *fmt, ...) {
    va_list ap;
    char *msg;
    int k;
    if (d->failed) return -1;
    if (!d->census) {
        k = snprintf(d->why, d->whysz, "target %s%s%s: ", d->target, language ? ", " : "", language ? language : "");
        if (k >= 0 && (size_t)k < d->whysz) {
            va_start(ap, fmt);
            vsnprintf(d->why + k, d->whysz - (size_t)k, fmt, ap);
            va_end(ap);
        }
        d->failed = 1;
        return -1;
    }
    d->met = 1;
    if (!(msg = malloc(d->whysz ? d->whysz : 1))) return oom(d);
    va_start(ap, fmt);
    vsnprintf(msg, d->whysz ? d->whysz : 1, fmt, ap);
    va_end(ap);
    k = xr_add(d->census, d->where, language, root ? root : msg, msg);
    free(msg);
    return k ? oom(d) : 0;
}

static void put(D *d, const char *s, size_t n) {
    if (d->failed) return;
    if (n > d->max - d->n) {
        refuse(d, NULL, NULL, "its description would make more than %lu bytes of output", (unsigned long)d->max);
        d->failed = 1;   /* with a census too: the cap is the document's, so going on would only repeat it */
        return;
    }
    if (n > d->cap - d->n) {
        size_t c = d->cap ? d->cap : 1 << 16;
        char *m;
        while (c - d->n < n) c = c > d->max / 2 ? d->max : c * 2;
        if (!(m = realloc(d->b, c))) { oom(d); return; }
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
 * is; a string not UTF-8 is refused, WHAT and WHAT2 naming it (null in its place, with a census). */
static void str(D *d, const char *s, const char *what, const char *what2) {
    char u[8];
    const char *run;
    if (d->failed) return;
    if (!s) { put(d, "null", 4); return; }
    if (!utf8(s)) {
        if (!refuse(d, NULL, NULL, "%s%s is not UTF-8, which a JSON document cannot hold", what, what2))
            put(d, "null", 4);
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
    if (e->compiler_flags_why) {
        refuse(d, NULL, NULL, "source %s: its build file has %s", e->path, e->compiler_flags_why);
        return -1;
    }
    if (!e->compiler_flags) return 0;
    if (strchr(e->compiler_flags, '$')) {
        refuse(d, NULL, NULL, "source %s: COMPILER_FLAGS = %s: no golden pins how Xcode expands a reference to a "
               "setting there", e->path, e->compiler_flags);
        return -1;
    }
    if (!xf_split(e->compiler_flags, NULL, XF_SINGLE_WORDS, w, n, &bad)) return 0;
    if (strcmp(bad, "out of memory") == 0) return oom(d);
    refuse(d, NULL, NULL, "source %s: COMPILER_FLAGS = %s: no golden pins how Xcode splits a value with %s", e->path,
           e->compiler_flags, bad);
    return -1;
}

/* Which languages T's compiled sources use, as bits of kLanguages; -1 refused, naming the source. With a census, a
 * source refused is added to it, and the rest go on. */
static int languages(D *d, const XTarget *t) {
    size_t i, l;
    int used = 0;
    for (i = 0; i < t->n && !d->failed; i++) {
        const XEntry *e = &t->entries[i];
        const char *lang;
        if (e->phase != XP_SOURCES || e->kind != XK_SOURCE) continue;
        if (e->file_type_why) refuse(d, NULL, NULL, "source %s has %s", e->path, e->file_type_why);
        else if (!e->file_type)
            refuse(d, NULL, NULL, "source %s has no file type, and no golden pins a language by extension alone",
                   e->path);
        else if (!(lang = xd_language(e->file_type)))
            refuse(d, NULL, NULL, "source %s is of file type %s, which is no language describe knows (c, objective-c, "
                   "c++, objective-c++)", e->path, e->file_type);
        else
            for (l = 0; l < NLANG; l++)
                if (lang == kLanguages[l]) used |= (1 << l);
    }
    return d->failed ? -1 : used;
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

static void unresolved(D *d, const XSettings *s) {
    size_t i;
    const char *name, *reason;
    puts_(d, ",\n \"unresolved\":[");
    for (i = 0; !d->failed && xs_unresolved(s, i, &name, &reason); i++) {
        puts_(d, i ? ",\n  {\"name\":" : "\n  {\"name\":");
        str(d, name, "the name of unresolved setting ", name);
        puts_(d, ",\"reason\":");
        str(d, reason, "the reason for unresolved setting ", name);
        puts_(d, "}");
    }
    puts_(d, "]");
}

/* The arguments of each language USED: refused as drydock-xcode flags refuses the first that it refuses; with a
 * census, as flags --all-refusals lists them, a refusal of several languages on one line naming each. */
static void flags(D *d, const XProject *p, size_t target, const XSettings *s, int used) {
    char w[2048];
    size_t l, i, n;
    XArg *a;
    int first = 1;
    for (l = 0; l < NLANG && !(used & (1 << l)); l++) {}
    if (d->census && l < NLANG) {
        XRefusals *maps = xr_new();
        if (!maps) { oom(d); return; }
        if (xh_check_census(p, target, s, maps)) d->met = 1;
        for (; l < NLANG && !d->failed; l++)
            if ((used & (1 << l)) &&
                xr_add_all(d->census, maps, kLanguages[l], "flags needs the header maps hmap cannot write: "))
                oom(d);
        xr_free(maps);
    } else if (l < NLANG && xh_check(p, target, s, w, sizeof w)) {
        refuse(d, kLanguages[l], NULL, "flags needs the header maps hmap cannot write: %s", w);
        return;
    }
    puts_(d, ",\n \"flags\":{");
    for (l = 0; l < NLANG && !d->failed; l++) {
        if (!(used & (1 << l))) continue;
        if (d->census) {
            if (xf_flags_census(s, kLanguages[l], d->census, &a, &n)) { d->met = 1; continue; }
        } else if (xf_flags(s, kLanguages[l], &a, &n, w, sizeof w)) {
            refuse(d, kLanguages[l], NULL, "%s", w);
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
            if (per_file(d, e, &w, &n)) {
                if (d->failed) return;
                puts_(d, "]}");
                continue;
            }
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
    XSettingsOpts with = *o;
    char w[2048];
    size_t k;
    int used;
    const char *kind;
    char **words;
    size_t nw;
    d->target = t->name;
    if (d->census) {
        size_t before = xr_count(d->census);
        free(d->where);
        if (!(d->where = malloc(strlen(t->name) + 8))) { oom(d); return; }
        sprintf(d->where, "target %s", t->name);
        with.census = d->census;
        if (xs_resolve(p, i, &with, &s, w, sizeof w)) {
            d->met = 1;
            if (xr_count(d->census) == before) { xs_free(s); oom(d); return; }   /* one the census could not keep */
            if (!s) return;
        }
    } else if (xs_resolve(p, i, o, &s, w, sizeof w)) {
        fail(d, "target %s: %s", t->name, w);
        return;
    }
    if (!(kind = xd_kind(xs_product_type(s))) &&
        refuse(d, NULL, NULL, "it is a %s, which has no kind describe knows", xs_product_type(s))) {
        xs_free(s);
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
    puts_(d, ",\n \"kind\":");
    str(d, kind, "its kind", "");
    puts_(d, ",\n \"directory\":");
    str(d, xs_get(s, "PROJECT_DIR"), "PROJECT_DIR", "");
    settings(d, s);
    unresolved(d, s);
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
    d.census = o->census;
    *out = NULL;
    *n = 0;
    if (whysz) why[0] = 0;
    if (!o->arch) { snprintf(why, whysz, "describe needs an arch"); return 1; }
    if (!xp_count(p)) { snprintf(why, whysz, "describe needs a target"); return 1; }
    for (i = 0; i < xp_count(p) && !d.failed; i++) target(&d, p, i, o);
    puts_(&d, "]}\n");
    free(d.where);
    /* With a census, a refusal met that it could not keep is memory run out: refused all the same. */
    if (d.census && (d.oom || (d.met && !xr_count(d.census)))) snprintf(why, whysz, "out of memory");
    if (d.failed || d.met || (d.census && xr_count(d.census))) {
        free(d.b);
        return 1;
    }
    *out = d.b;
    *n = d.n;
    return 0;
}
