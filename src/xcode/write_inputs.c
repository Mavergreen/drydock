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
        } else if ((keys[i].n = ns_decompose(name, keys[i].cp, 0)) < 0) {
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

/* S as the .m's quote() writes it: " and \ escaped, a control character as \u00XX, everything else as it is. */
static void quote(const char *s, FILE *out) {
    putc('"', out);
    for (; *s; s++) {
        unsigned char c = (unsigned char)*s;
        if (c == '"' || c == '\\') { putc('\\', out); putc(c, out); }
        else if (c < 0x20) fprintf(out, "\\u%04x", c);
        else putc(c, out);
    }
    putc('"', out);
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

int write_inputs(const XProject *p, FILE *out) {
    static const char *const phase_names[] = {"headers", "resources", "sources"};
    static const XPhase phases[] = {XP_HEADERS, XP_RESOURCES, XP_SOURCES};
    size_t n = xp_count(p), i, k, e, *order;
    char why[256];
    if (!(order = malloc((n ? n : 1) * sizeof *order))) return -2;
    if (inputs_order(p, order, why, sizeof why)) { free(order); return -3; }
    fputs("{\"schema\":1,\"targets\":{", out);
    for (i = 0; i < n; i++) {
        const XTarget *t = xp_target(p, order[i]);
        fputs(i ? ",\n" : "\n", out);
        quote(t->name, out);
        fputs(":{", out);
        for (k = 0; k < 3; k++) {
            int first = 1;
            if (k) putc(',', out);
            quote(phase_names[k], out);
            fputs(":[", out);
            for (e = 0; e < t->n; e++) {
                const XEntry *x = &t->entries[e];
                if (x->phase != phases[k]) continue;
                fputs(first ? "\n {\"kind\":" : ",\n {\"kind\":", out);
                first = 0;
                quote(kind_name(x->kind), out);
                fputs(",\"path\":", out);
                quote(x->path, out);
                if (x->type) { fputs(",\"type\":", out); quote(x->type, out); }
                putc('}', out);
            }
            putc(']', out);
        }
        putc('}', out);
    }
    fputs("}}\n", out);
    free(order);
    return fflush(out) || ferror(out) ? -1 : 0;
}
