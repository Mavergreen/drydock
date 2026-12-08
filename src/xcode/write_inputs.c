/* write_inputs.c -- see write_inputs.h. */

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "nsorder.h"
#include "write_inputs.h"

typedef struct { const char *name; uint32_t *cp; long n; size_t i; } Key;

static int key_cmp(const void *a, const void *b) {
    const Key *x = a, *y = b;
    return ns_cmp(x->cp, x->n, y->cp, y->n);
}

int inputs_order(const XProject *p, size_t *order, char *why, size_t whysz) {
    size_t n = xp_count(p), i;
    Key *keys;
    int rc = 0;
    if (n < 2) {
        if (n) order[0] = 0;
        return 0;
    }
    if (!(keys = calloc(n, sizeof *keys))) { snprintf(why, whysz, "out of memory"); return 1; }
    for (i = 0; i < n && !rc; i++) {
        const char *name = xp_target(p, i)->name;
        keys[i].name = name;
        keys[i].i = i;
        if (!(keys[i].cp = malloc((strlen(name) * 2 + 1) * sizeof *keys[i].cp))) {
            snprintf(why, whysz, "out of memory");
            rc = 1;
        } else if ((keys[i].n = ns_decompose(name, keys[i].cp)) < 0) {
            snprintf(why, whysz, "cannot order target %s as Foundation's compare: does: it holds a character "
                     "drydock does not decompose", name);
            rc = 1;
        }
    }
    if (!rc) {
        qsort(keys, n, sizeof *keys, key_cmp);
        for (i = 0; i < n; i++) {
            if (i && key_cmp(&keys[i - 1], &keys[i]) == 0) {
                snprintf(why, whysz, "cannot order targets %s and %s: Foundation's compare: calls them equal",
                         keys[i - 1].name, keys[i].name);
                rc = 1;
                break;
            }
            order[i] = keys[i].i;
        }
    }
    for (i = 0; i < n; i++) free(keys[i].cp);
    free(keys);
    return rc;
}

/* OUT, counted: once N would pass CAP nothing more is written and FULL is set. */
typedef struct { FILE *f; size_t n, cap; int full; } W;

static void put(W *w, const char *s, size_t n) {
    if (w->full || n > w->cap - w->n) { w->full = 1; return; }
    fwrite(s, 1, n, w->f);
    w->n += n;
}
static void puts_(W *w, const char *s) { put(w, s, strlen(s)); }

/* S as the .m's quote() writes it: " and \ escaped, a control character as \u00XX, everything else as it is. */
static void quote(W *w, const char *s) {
    char u[8];
    const char *run;
    put(w, "\"", 1);
    while (*s) {
        unsigned char c;
        for (run = s; *s && *s != '"' && *s != '\\' && (unsigned char)*s >= 0x20; s++) {}
        put(w, run, (size_t)(s - run));
        if (!*s) break;
        c = (unsigned char)*s++;
        if (c == '"' || c == '\\') u[0] = '\\', u[1] = (char)c, put(w, u, 2);
        else snprintf(u, sizeof u, "\\u%04x", c), put(w, u, 6);
    }
    put(w, "\"", 1);
}

static const char *kind_name(XKind k) {
    switch (k) {
    case XK_SOURCE: return "source";
    case XK_MODEL: return "model";
    case XK_NOT_COMPILED: return "not-compiled";
    case XK_HEADER: return "header";
    case XK_FILE: return "file";
    case XK_VARIANT: return "variant";
    case XK_PRODUCT: return "product";
    }
    return "?";
}

int write_inputs(const XProject *p, FILE *out, char *why, size_t whysz) {
    static const char *const phase_names[] = {"headers", "resources", "sources"};
    static const XPhase phases[] = {XP_HEADERS, XP_RESOURCES, XP_SOURCES};
    size_t n = xp_count(p), i, k, e, *order;
    int named = 0;
    W w;
    w.f = out, w.n = 0, w.cap = xp_output_cap(), w.full = 0;
    if (!(order = malloc((n ? n : 1) * sizeof *order))) return -2;
    if (inputs_order(p, order, why, whysz)) { free(order); return -3; }
    puts_(&w, "{\"schema\":1,\"targets\":{");
    for (i = 0; i < n && !w.full; i++) {
        const XTarget *t = xp_target(p, order[i]);
        puts_(&w, i ? ",\n" : "\n");
        quote(&w, t->name);
        puts_(&w, ":{");
        for (k = 0; k < 3; k++) {
            int first = 1;
            if (k) puts_(&w, ",");
            quote(&w, phase_names[k]);
            puts_(&w, ":[");
            for (e = 0; e < t->n && !w.full; e++) {
                const XEntry *x = &t->entries[e];
                if (x->phase != phases[k]) continue;
                puts_(&w, first ? "\n {\"kind\":" : ",\n {\"kind\":");
                first = 0;
                quote(&w, kind_name(x->kind));
                puts_(&w, ",\"path\":");
                quote(&w, x->path);
                if (x->type) { puts_(&w, ",\"type\":"); quote(&w, x->type); }
                puts_(&w, "}");
            }
            puts_(&w, "]");
        }
        puts_(&w, "}");
        if (w.full && !named++)
            snprintf(why, whysz, "target %s: the output would be longer than %lu bytes", t->name, (unsigned long)w.cap);
    }
    puts_(&w, "}}\n");
    if (w.full && !named)   /* passed in the closing braces: the last target written */
        snprintf(why, whysz, "target %s: the output would be longer than %lu bytes",
                 n ? xp_target(p, order[n - 1])->name : "(none)", (unsigned long)w.cap);
    free(order);
    if (w.full) return -4;
    return fflush(out) || ferror(out) ? -1 : 0;
}
