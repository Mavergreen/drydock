#include "electron/report.h"
#include "electron/content.h"
#include "verdict/jcs.h"

#include <jansson.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>

/* What to do about each code, where something can be done; and what it is if the app uses the part it is in. */
typedef struct { const char *code, *remedy; ea_outcome if_used; } rule;
static const rule RULES[] = {
    {"guest-class-unenforced", NULL, EA_UNSUPPORTED},
    {"remote-package", NULL, EA_UNSUPPORTED},
    {"window-class-unenforced", NULL, EA_UNSUPPORTED},
    {"window-defaults-missing", NULL, EA_UNSUPPORTED},
    {"app-name-taken", "Move it out of the app, if the app doesn't use it.", EA_NOTE},
    {"bundle-identifier", "In Contents/Info.plist, set CFBundleIdentifier to letters, digits, - and _, with dots between.", EA_NOTE},
    {"electron-release", "Try a newer Drydock, or a version of the app with another Electron.", EA_NOTE},
    {"main-missing", "Use a complete copy of the app.", EA_NOTE},
    {"minimum-system", "Conversion sets it for 10.9.", EA_NOTE},
    {"addon-rebuild", "Rebuild this addon for the converted app.", EA_UNSUPPORTED},
    {"addon-cxx-runtime", "Rebuild it against Mavergreen's C++ library.", EA_UNSUPPORTED},
    {"native-arch", "Supply an Intel or universal build of this file.", EA_UNSUPPORTED},
    {"name-not-openable", "Rename it, and change the app to use the new name.", EA_NOTE},
    {"names-collide", "Remove the one that the app doesn't use.", EA_NOTE},
    {"no-payload", "Use a complete copy of the app, for Intel or universal.", EA_NOTE},
    {"not-read", "Use a copy of the app whose files can all be read.", EA_NOTE},
    {"unpacked-differs", "Use a copy of the app that nobody has changed.", EA_NOTE},
    {"unpacked-missing", "If the app uses it, put it back from a complete copy of the app.", EA_UNSUPPORTED},
    {"unpacked-unlisted", "Remove it, if the app doesn't use it.", EA_NOTE},
};

static const rule *rule_of(const char *code) {
    static const rule none = {"", NULL, EA_NOTE};
    static const rule native = {"native-check", "Resolve the native finding before using this file.", EA_UNSUPPORTED};
    if (!strncmp(code, "native-", 7) && strcmp(code, "native-unplaced") && strcmp(code, "native-arch"))
        return &native;
    for (size_t i = 0; i < sizeof RULES / sizeof *RULES; i++)
        if (!strcmp(RULES[i].code, code)) return &RULES[i];
    return &none;
}

static const char *outcome_name(ea_outcome o) {
    static const char *const names[] = {"supported", "will-adapt", "unsupported", "unresolved"};
    return names[o];
}

int ea_add(ea_report *r, ea_outcome o, const char *code, const char *place, const char *id, const char *why, ...) {
    ea_finding *f;
    va_list a;
    int n;
    if (r->nf == r->cap_f) {
        size_t cap = r->cap_f ? 2 * r->cap_f : 32;
        if (!(f = realloc(r->f, cap * sizeof *f))) return -1;
        r->f = f;
        r->cap_f = cap;
    }
    f = &r->f[r->nf++];
    *f = (ea_finding){o, strdup(code), strdup(place), id ? strdup(id) : NULL, NULL};
    va_start(a, why);
    n = vsnprintf(NULL, 0, why, a);
    va_end(a);
    if (n < 0 || !f->code || !f->place || (id && !f->id) || !(f->why = malloc((size_t)n + 1))) return -1;
    va_start(a, why);
    vsnprintf(f->why, (size_t)n + 1, why, a);
    va_end(a);
    return 0;
}

static int by_place(const void *a, const void *b) {
    const ea_finding *x = a, *y = b;
    int r = strcmp(x->place, y->place);
    if (!r) r = strcmp(x->code, y->code);
    if (!r) r = strcmp(x->why, y->why);
    return r ? r : (int)x->outcome - (int)y->outcome;
}

static int by_code(const void *a, const void *b) {
    const ea_finding *const *x = a, *const *y = b;
    int r = strcmp((*x)->code, (*y)->code);
    return r ? r : by_place(*x, *y);
}

static void drop(ea_finding *f) { free(f->code); free(f->place); free(f->id); free(f->why); }

/* The launcher and the main script share folders, so one may be named twice. */
void ea_sort(ea_report *r) {
    size_t n = 0;
    if (!r->nf) return;
    qsort(r->f, r->nf, sizeof *r->f, by_place);
    for (size_t i = 1; i < r->nf; i++) {
        if (!strcmp(r->f[i].code, "name-not-openable") && !by_place(&r->f[n], &r->f[i])) drop(&r->f[i]);
        else r->f[++n] = r->f[i];
    }
    r->nf = n + 1;
}

void ea_free(ea_report *r) {
    for (size_t i = 0; i < r->nf; i++) drop(&r->f[i]);
    for (size_t i = 0; i < r->nevidence; i++) free(r->evidence[i].text);
    free(r->f);
    free(r->removed);
    for (size_t i = 0; i < r->nnative; i++) en_free(&r->native[i].addon);
    free(r->native);
    json_decref(r->static_analysis);
    free(r->name);
    free(r->identifier);
    free(r->version);
    free(r->executable);
    ej_free(&r->javascript_sources);
    ep_free(&r->payload);
    ef_free(&r->framework);
    et_free(&r->tree);
    memset(r, 0, sizeof *r);
}

/* --- JSON --- */

static jcs *text(const char *s) { return s && *s ? jcs_str(s, strlen(s)) : jcs_null(); }

static void set(jcs *o, const char *key, jcs *v, int *bad) { if (jcs_set(o, key, v)) *bad = 1; }
static void push(jcs *a, jcs *v, int *bad) { if (jcs_push(a, v)) *bad = 1; }

static jcs *pair(const char *k1, jcs *v1, const char *k2, jcs *v2, int *bad) {
    jcs *o = jcs_obj();
    set(o, k1, v1, bad);
    set(o, k2, v2, bad);
    return o;
}

static jcs *hex(const unsigned char *sha256) {
    static const char digit[] = "0123456789abcdef";
    char s[64];
    for (int i = 0; i < 64; i++) s[i] = digit[sha256[i / 2] >> (i % 2 ? 0 : 4) & 15];
    return jcs_str(s, sizeof s);
}

typedef struct { uint8_t *s; size_t n; jcs *v; } written;
static int by_text(const void *a, const void *b) {
    const written *x = a, *y = b;
    int r = memcmp(x->s, y->s, x->n < y->n ? x->n : y->n);
    return r ? r : (x->n > y->n) - (x->n < y->n);
}

/* An array of V's N values in the order of their JSON text; takes them. */
static jcs *sorted(jcs **v, size_t n, int *bad) {
    written *w = calloc(n + 1, sizeof *w);
    jcs *a = jcs_arr();
    if (!w) *bad = 1;
    for (size_t i = 0; i < n; i++) {
        if (!w) { jcs_free(v[i]); continue; }
        w[i].v = v[i];
        if (!v[i] || jcs_write(v[i], &w[i].s, &w[i].n)) *bad = 1;
    }
    if (w && !*bad) qsort(w, n, sizeof *w, by_text);
    for (size_t i = 0; w && i < n; i++) { push(a, w[i].v, bad); free(w[i].s); }
    free(w);
    return a;
}

static jcs *electron(const ea_report *r, int *bad) {
    jcs *o = jcs_obj(), *e[3] = {NULL};
    for (size_t i = 0; i < r->nevidence; i++)
        e[i] = pair("path", text(r->tree.m[r->evidence[i].member].path), "text", text(r->evidence[i].text), bad);
    set(o, "version", text(r->framework.v.electron), bad);
    set(o, "chrome", text(r->framework.v.chrome), bad);
    set(o, "node", text(r->framework.v.node), bad);
    set(o, "evidence", sorted(e, r->nevidence, bad), bad);
    return o;
}

static jcs *fuses(const ea_report *r, int *bad) {
    const ef_info *f = &r->framework;
    jcs **v, *a;
    if (!*f->v.electron || f->fuse_why) return jcs_null();
    if (!(v = calloc(f->nfuse + 1, sizeof *v))) { *bad = 1; return NULL; }
    for (size_t i = 0; i < f->nfuse; i++) {
        char s[160];
        snprintf(s, sizeof s, "%s=%s", f->fuse[i].name,
                 f->fuse[i].state == '1' ? "on" : f->fuse[i].state == '0' ? "off" : "removed");
        v[i] = text(s);
    }
    a = sorted(v, f->nfuse, bad);
    free(v);
    return a;
}

static jcs *payload(const ea_report *r, int *bad) {
    const ep_payload *p = &r->payload;
    const et_tree *t = &r->tree;
    int found = p->chosen != ET_NONE, started = found && p->main_state == EP_OK;
    jcs *o = jcs_obj();
    set(o, "root", text(p->root != ET_NONE ? t->m[p->root].path : NULL), bad);
    set(o, "chosen", text(found ? t->m[p->chosen].path : NULL), bad);
    set(o, "by", text(!found ? NULL : p->universal ? "name" : "order"), bad);
    set(o, "main", text(started ? p->main_path : NULL), bad);
    set(o, "module", text(!started ? NULL : p->module ? "module" : "commonjs"), bad);
    set(o, "link_app", text(found && p->universal ? et_name(&t->m[p->chosen]) : NULL), bad);
    return o;
}

static jcs *slices(const ea_report *r, int *bad) {
    const et_tree *t = &r->tree;
    jcs **v = calloc(t->nslice + 1, sizeof *v), *a;
    if (!v) { *bad = 1; return NULL; }
    for (size_t i = 0; i < t->nslice; i++) {
        v[i] = pair("path", text(t->m[t->slice[i].member].path), "arch", text(t->slice[i].arch), bad);
        set(v[i], "sha256", hex(t->slice[i].sha256), bad);
    }
    a = sorted(v, t->nslice, bad);
    free(v);
    return a;
}

static jcs *archives(const ea_report *r, int *bad) {
    const et_tree *t = &r->tree;
    jcs *a = jcs_arr();
    for (size_t i = 0; i < t->n; i++) {
        const et_member *m = &t->m[t->by_path[i]];
        if (m->kind == MW_ASAR && m->twin == ET_NONE)
            push(a, pair("path", text(m->path), "sha256", hex(m->sha256), bad), bad);
    }
    return a;
}

static const char *cxx_name(en_cxx c) {
    static const char *const names[] = {"none", "system", "libcxx22", "static", "several"};
    return c <= EN_CXX_SEVERAL ? names[c] : "unknown";
}

static jcs *native(const ea_report *r, int *bad) {
    jcs *a = jcs_arr();
    for (size_t i = 0; i < r->nnative; i++) {
        const ea_native *n = &r->native[i];
        const et_member *m = &r->tree.m[n->member];
        jcs *o = jcs_obj(), *sl = jcs_arr(), *refused = jcs_arr();
        set(o, "path", text(m->path), bad);
        set(o, "kind", text(n->kind), bad);
        set(o, "sha256", hex(m->sha256), bad);
        set(o, "outcome", text(outcome_name(n->outcome)), bad);
        for (size_t k = 0; k < r->tree.nslice; k++)
            if (r->tree.slice[k].member == n->member) push(sl, text(r->tree.slice[k].arch), bad);
        set(o, "slices", sl, bad);
        set(o, "napi", n->addon.kind == EN_NAPI ? jcs_int(n->addon.napi) : jcs_null(), bad);
        set(o, "modules", n->addon.kind == EN_MODULES ? jcs_int(n->addon.modules) : jcs_null(), bad);
        set(o, "cxx", text(cxx_name(n->addon.cxx)), bad);
        set(o, "imports_dlopen", jcs_bool(n->addon.imports_dlopen), bad);
        set(o, "imports_keychain", jcs_bool(n->addon.imports_keychain), bad);
        for (size_t k = 0; k < n->addon.nrefused; k++) push(refused, text(n->addon.refused[k]), bad);
        set(o, "refused", refused, bad);
        set(o, "why", text(n->addon.why), bad);
        push(a, o, bad);
    }
    return a;
}

static jcs *finding(const ea_finding *f, int *bad) {
    const rule *k = rule_of(f->code);
    jcs *o = jcs_obj();
    set(o, "code", text(f->code), bad);
    set(o, "place", jcs_str(f->place, strlen(f->place)), bad);
    set(o, "id", text(f->id), bad);
    set(o, "why", text(f->why), bad);
    if (f->outcome == EA_NOTE) return o;
    set(o, "outcome", text(outcome_name(f->outcome)), bad);
    set(o, "remedy", text(k->remedy), bad);
    set(o, "if_used", text(k->if_used == EA_NOTE ? NULL : outcome_name(k->if_used)), bad);
    return o;
}

/* Only validated syntax records and our own inventory answers enter here.
 * Source text occurs in values, never in JSON object keys. */
static jcs *static_json(const json_t *v, int *bad) {
    if (json_is_string(v)) return jcs_str(json_string_value(v), json_string_length(v));
    if (json_is_integer(v)) return jcs_int(json_integer_value(v));
    if (json_is_null(v)) return jcs_null();
    if (json_is_boolean(v)) return jcs_bool(json_is_true(v));
    json_t *child;
    if (json_is_array(v)) {
        jcs *a = jcs_arr();
        size_t i;
        json_array_foreach(v, i, child) push(a, static_json(child, bad), bad);
        return a;
    }
    if (json_is_object(v)) {
        jcs *o = jcs_obj();
        const char *key;
        json_object_foreach((json_t *)v, key, child) set(o, key, static_json(child, bad), bad);
        return o;
    }
    *bad = 1;
    return NULL;
}

int ea_json(const ea_report *r, uint8_t **out, size_t *n) {
    ec_about about = ec_describe(r->tree.content);
    int bad = 0, rc;
    jcs *o = jcs_obj(), *content = jcs_obj(), *bundle = jcs_obj(), *removed = jcs_arr(), *findings = jcs_arr(), *notes = jcs_arr();
    jcs *unread = jcs_obj();
    set(content, "interface", jcs_int(about.interface), &bad);
    set(content, "content", jcs_int(about.content), &bad);
    set(content, "sha256", text(about.sha256), &bad);
    set(bundle, "identifier", text(r->identifier), &bad);
    set(bundle, "version", text(r->version), &bad);
    set(bundle, "executable", text(r->executable), &bad);
    set(unread, "javascript", jcs_int((int64_t)r->javascript), &bad);
    for (size_t i = 0; i < r->nremoved; i++)
        push(removed, pair("path", text(r->tree.m[r->removed[i].member].path), "reason", text(r->removed[i].reason), &bad), &bad);
    for (size_t i = 0; i < r->nf; i++) push(r->f[i].outcome == EA_NOTE ? notes : findings, finding(&r->f[i], &bad), &bad);
    set(o, "tool", text(r->tool), &bad);
    set(o, "format", jcs_int(1), &bad);
    set(o, "content", content, &bad);
    set(o, "bundle", bundle, &bad);
    set(o, "electron", electron(r, &bad), &bad);
    set(o, "fuses", fuses(r, &bad), &bad);
    set(o, "payload", payload(r, &bad), &bad);
    set(o, "slices", slices(r, &bad), &bad);
    set(o, "archives", archives(r, &bad), &bad);
    set(o, "native", native(r, &bad), &bad);
    jcs *replaced = jcs_arr();
    for (size_t i = 0; i < r->nreplaced; i++) {
        const mw_replacement *v = &r->replaced[i];
        const char *base = strrchr(v->file, '/');
        jcs *item = jcs_obj();
        set(item, "path", text(v->address), &bad);
        set(item, "file", text(base ? base + 1 : v->file), &bad);
        set(item, "original_sha256", v->original_present ? hex(v->original_sha256) : jcs_null(), &bad);
        set(item, "replacement_sha256", hex(v->replacement_sha256), &bad);
        push(replaced, item, &bad);
    }
    set(o, "replaced", replaced, &bad);
    set(o, "removed", removed, &bad);
    set(o, "unread", unread, &bad);
    if (r->static_analysis) set(o, "static_analysis", static_json(r->static_analysis, &bad), &bad);
    set(o, "findings", findings, &bad);
    set(o, "notes", notes, &bad);
    rc = bad ? -1 : jcs_write(o, out, n);
    jcs_free(o);
    return rc;
}

/* --- the summary --- */

#define SHOWN 5

/* A stranger's text: a control character, or a byte that isn't UTF-8, as \xNN. */
static void say(FILE *out, const char *s) {
    size_t n = strlen(s), k;
    for (size_t i = 0; i < n; i += k) {
        unsigned char c = (unsigned char)s[i];
        for (k = 1; k < 4 && i + k < n && ((unsigned char)s[i + k] & 0xc0) == 0x80; k++) {}
        if (c >= 0x80 && !jcs_utf8_valid(s + i, k)) k = 1;
        /* U+0080 to U+009F are control characters too */
        if (c < 0x20 || c == 0x7f || (c >= 0x80 && k == 1) || (c == 0xc2 && (unsigned char)s[i + 1] < 0xa0))
            for (size_t j = 0; j < k; j++) fprintf(out, "\\x%02x", (unsigned char)s[i + j]);
        else fwrite(s + i, 1, k, out);
    }
}

static int in_group(const ea_finding *f, int group) {
    if (f->outcome == EA_NOTE) return group == 3;
    if (!strcmp(f->code, "javascript-not-read") || f->outcome == EA_SUPPORTED) return 0;
    if (f->outcome == EA_WILL_ADAPT) return group == 2;
    return group == (rule_of(f->code)->remedy ? 0 : 1);
}

static int counted(const ea_finding *f) { return in_group(f, 0) + in_group(f, 1) == 1 && strcmp(f->code, "javascript-not-read"); }

static void put_group(const ea_finding **f, size_t n, int group, const char *title, FILE *out) {
    int titled = 0;
    for (size_t i = 0, j; i < n; i = j) {
        const rule *k = rule_of(f[i]->code);
        size_t shown = 0, all = 0;
        for (j = i; j < n && !strcmp(f[j]->code, f[i]->code); j++) {
            if (!in_group(f[j], group)) continue;
            if (!titled) fprintf(out, "\n%s\n", title);
            titled = 1;
            if (++all > SHOWN) continue;
            shown++;
            fputs("  ", out);
            if (*f[j]->place) { say(out, f[j]->place); fputs(": ", out); }
            say(out, f[j]->why);
            fputc('\n', out);
        }
        if (all > shown) fprintf(out, "  ... and %zu more like that\n", all - shown);
        if (all && k->remedy && group != 3)
            fprintf(out, "    %s%s\n", group ? "" : "To fix: ", k->remedy);
    }
}

int ea_strict_blocked(const ea_report *r) {
    for (size_t i = 0; i < r->nf; i++)
        if (r->f[i].outcome == EA_UNRESOLVED || r->f[i].outcome == EA_UNSUPPORTED)
            return 1;
    return 0;
}

void ea_summary(const ea_report *r, FILE *out) {
    static const char *const titles[] = {"Can be fixed:", "No fix is known:", "Conversion changes:", "Notes:"};
    const ea_finding **f = malloc((r->nf + 1) * sizeof *f);
    size_t certain = 0, used = 0;
    for (size_t i = 0; i < r->nf; i++) {
        if (f) f[i] = &r->f[i];
        if (!counted(&r->f[i])) continue;
        if (rule_of(r->f[i].code)->if_used == EA_NOTE) certain++;
        else used++;
    }
    say(out, r->name);
    if (*r->framework.v.electron) fprintf(out, ": Electron %s. ", r->framework.v.electron);
    else fputs(": Electron, of a version that isn't known. ", out);
    fprintf(out, "%zu problem%s", certain, certain == 1 ? "" : "s");
    if (used) fprintf(out, ", %zu more if the app uses the parts they are in", used);
    fprintf(out, ". JavaScript graph incomplete (%zu known source%s).\n",
            r->javascript, r->javascript == 1 ? "" : "s");
    if (r->static_analysis)
        fprintf(out, "Static analysis found %zu use records in %zu parsed sources. %zu failed, %zu omitted. Coverage is incomplete.\n",
                (size_t)json_integer_value(json_object_get(r->static_analysis, "use_count")),
                (size_t)json_integer_value(json_object_get(r->static_analysis, "parsed")),
                (size_t)json_integer_value(json_object_get(r->static_analysis, "failed")),
                (size_t)json_integer_value(json_object_get(r->static_analysis, "omitted")));
    if (!f) return;
    qsort(f, r->nf, sizeof *f, by_code);
    for (int g = 0; g < 4; g++) put_group(f, r->nf, g, titles[g], out);
    free(f);
}
