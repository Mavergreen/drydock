/* reference.c -- load the SDK reference facts receiver closure consumes.
 *
 * Two inputs, both produced by tools/objc-sdk-inventory.c from one pinned SDK:
 *   - signatures_path: the --signature-output companion, schema 2 (its header line, then ten
 *     TAB-separated columns: record, owner, kind, selector, result kind, result class, source,
 *     container, gprs -- a count, or "-" when unclassified -- and variadic, 0 or 1). Only declared
 *     results are loaded; nothing is inferred from an ABI encoding. gprs and variadic are kept on
 *     each signature; the argument-register table below reads them from the catalogs itself.
 *   - facts_path: the eleven-column facts; only `class` rows are read, for each interface's
 *     declared superclass (column 5, "-" for a root).
 * Either may be absent; closure then leaves open whatever needed it. A present but unreadable,
 * malformed or truncated file is cannot-measure, never a partial load. The analyzer points both at
 * the versioned set (reference/objc), whose manifest main.m verifies first; the rest of that set
 * loads below (objc_load_reference_set).
 *
 * Stated limit, argument registers (the section of that name below). spec: the compiled-reader design's
 * "Argument registers at a dispatch call" -- the bound is closed-world: it assumes every call was
 * compiled against one of the known declarations: the SDK signature catalogs, the analyzed images'
 * own methods, or the floor function catalogs with their hand-written builtins.
 *   - A call compiled against some other declaration of a known colon selector -- from a private
 *     framework, or an embedded framework the analysis did not read -- could set more registers than
 *     the bound, and an entry point held in one of them would not count as an argument.
 *   - A method added at run time by class_addMethod brings its own type string at that call site;
 *     the reader does not note it as a declaration, so a send compiled against it is bounded by the
 *     known declarations of its selector only.
 *   - A selector without a colon is exact by Objective-C semantics, not by the catalogs: a method
 *     without parameters cannot read an argument register, so even a cast call that passes extra
 *     values hands them to nothing that reads them.
 * Method type encodings carry no variadic marker, so the analyzed images' own methods are taken as
 * not variadic. */
#include "report.h"
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define LINE_MAX_BYTES 65536

/* gprs: a decimal count with no leading zero, or "-" (-1). Returns 0, or -1 when malformed. */
static int parse_gprs(const char *s, int *out) {
    size_t i, n = strlen(s);
    if (!strcmp(s, "-")) { *out = -1; return 0; }
    if (!n || n > 3 || (s[0] == '0' && n > 1)) return -1;
    for (i = 0; i < n; i++) if (s[i] < '0' || s[i] > '9') return -1;
    *out = atoi(s);
    return 0;
}

/* Splits `line` in place on TABs into at most `max` fields; returns the count. */
static int split(char *line, char **f, int max) {
    int n = 0;
    char *p = line;
    while (n < max) {
        f[n++] = p;
        if (!(p = strchr(p, '\t'))) break;
        *p++ = 0;
    }
    return p ? max + 1 : n;
}

const char *const objc_overlay_file[OBJC_OVERLAY_FILES] = { "runtime.tsv", "public.tsv", "overlay-signatures.tsv" };

/* What is wrong with a row or a file: the reference set's own, or overlay OV's. */
static const char *malformed(const ObjcOverlay *ov) { return ov ? "malformed-overlay" : "malformed-reference"; }

/* The path of file NAME of the reference set, or of overlay OV, and what an error calls it (no host path: an
 * overlay's report is the same on every host). 0, or -1 when it does not fit. */
typedef struct { char path[4096], name[512]; } RefFile;
static int ref_file(const ObjcAnalysis *a, const ObjcOverlay *ov, const char *name, RefFile *f) {
    if (ov) snprintf(f->name, sizeof f->name, "overlay %s/%s", ov->name, name);
    else snprintf(f->name, sizeof f->name, "%s", name);
    return snprintf(f->path, sizeof f->path, "%s/%s", ov ? ov->dir : a->references_dir, name) < (int)sizeof f->path ? 0 : -1;
}

/* PATH's rows, which errors say are NAME's; OV, the overlay it is of, or NULL. */
static int load_file(ObjcAnalysis *a, const char *path, const char *name, int signatures, const ObjcOverlay *ov) {
    FILE *f;
    char *line;
    size_t lineno = 0;
    int status = OBJC_OK;
    if (!(f = fopen(path, "r")))
        return objc_fail(a, "unreadable-reference", NULL, 0, "%s: %s", name, strerror(errno));
    if (!(line = malloc(LINE_MAX_BYTES))) { fclose(f); return objc_fail(a, "out-of-memory", NULL, 0, "reference"); }
    while (status == OBJC_OK && fgets(line, LINE_MAX_BYTES, f)) {
        char *col[12];
        size_t len = strlen(line);
        int n;
        lineno++;
        if (!len || line[len - 1] != '\n') {
            status = objc_fail(a, malformed(ov), NULL, 0, "%s:%zu unterminated or too long", name, lineno);
            break;
        }
        line[len - 1] = 0;
        if (signatures && lineno == 1) {
            if (strcmp(line, "# objc-signatures 2"))
                status = objc_fail(a, malformed(ov), NULL, 0, "%s: missing schema-2 header", name);
            continue;
        }
        n = split(line, col, 11);
        if (signatures) {
            ObjcSignature s;
            if (n != 10 || (strcmp(col[2], "+") && strcmp(col[2], "-")) ||
                (strcmp(col[4], "class") && strcmp(col[4], "instancetype") && strcmp(col[4], "id") &&
                 strcmp(col[4], "other") && strcmp(col[4], "unknown")) ||
                (!strcmp(col[4], "class") == !strcmp(col[5], "-")) || parse_gprs(col[8], &s.gprs) ||
                (strcmp(col[9], "0") && strcmp(col[9], "1"))) {
                status = objc_fail(a, malformed(ov), NULL, 0, "%s:%zu not a schema-2 signature", name, lineno);
                break;
            }
            s.record = col[0]; s.owner = col[1]; s.method_kind = col[2]; s.selector = col[3];
            s.result_kind = col[4]; s.result_class = !strcmp(col[5], "-") ? NULL : col[5]; s.source = col[6];
            s.variadic = col[9][0] == '1'; s.overlay = ov != NULL;
            if (objc_add_signature(a, &s)) status = OBJC_CANNOT_MEASURE;
        } else {
            ObjcClassFact c;
            if (n != 11) {
                status = objc_fail(a, malformed(ov), NULL, 0, "%s:%zu not an eleven-column fact", name, lineno);
                break;
            }
            if (strcmp(col[0], "class")) continue;
            c.name = col[2]; c.super = !strcmp(col[4], "-") ? NULL : col[4];
            if (objc_add_class_fact(a, &c)) status = OBJC_CANNOT_MEASURE;
        }
    }
    if (status == OBJC_OK && ferror(f)) status = objc_fail(a, "unreadable-reference", NULL, 0, "%s: read error", name);
    if (status == OBJC_OK && signatures && lineno == 0)
        status = objc_fail(a, malformed(ov), NULL, 0, "%s: empty, not even a header", name);
    free(line);
    fclose(f);
    return status;
}

int objc_load_references(ObjcAnalysis *a) {
    int rc = OBJC_OK;
    size_t i;
    if (a->signatures_path && load_file(a, a->signatures_path, a->signatures_path, 1, NULL)) rc = OBJC_CANNOT_MEASURE;
    if (a->facts_path && load_file(a, a->facts_path, a->facts_path, 0, NULL)) rc = OBJC_CANNOT_MEASURE;
    for (i = 0; rc == OBJC_OK && i < a->n_overlays; i++) {
        const ObjcOverlay *ov = &a->overlays[i];
        RefFile f;
        if (ref_file(a, ov, objc_overlay_file[OBJC_OVERLAY_SIGNATURES], &f)) return objc_fail(a, "unreadable-reference", NULL, 0, "path too long");
        if (load_file(a, f.path, f.name, 1, ov)) rc = OBJC_CANNOT_MEASURE;
        if (ref_file(a, ov, objc_overlay_file[OBJC_OVERLAY_PUBLIC], &f)) return objc_fail(a, "unreadable-reference", NULL, 0, "path too long");
        if (load_file(a, f.path, f.name, 0, ov)) rc = OBJC_CANNOT_MEASURE;
    }
    a->references_loaded = rc == OBJC_OK;
    return rc;
}

/* ---- string map ---------------------------------------------------------------------------- */

struct ObjcMap { char **keys, **vals; size_t cap, n; };

ObjcMap *objc_map_create(void) {
    ObjcMap *m = calloc(1, sizeof *m);
    if (m && !(m->keys = calloc(m->cap = 1024, sizeof *m->keys))) { free(m); return NULL; }
    if (m && !(m->vals = calloc(m->cap, sizeof *m->vals))) { free(m->keys); free(m); return NULL; }
    return m;
}

void objc_map_destroy(ObjcMap *m) {
    size_t i;
    if (!m) return;
    for (i = 0; i < m->cap; i++) { free(m->keys[i]); free(m->vals[i]); }
    free(m->keys); free(m->vals); free(m);
}

static size_t map_hash(const char *k) {
    size_t h = 1469598103934665603ULL;
    while (*k) { h ^= (unsigned char)*k++; h *= 1099511628211ULL; }
    return h;
}

static size_t map_slot(const ObjcMap *m, const char *k) {
    size_t i = map_hash(k) & (m->cap - 1);
    while (m->keys[i] && strcmp(m->keys[i], k)) i = (i + 1) & (m->cap - 1);
    return i;
}

int objc_map_put(ObjcMap *m, const char *key, const char *value) {
    size_t i;
    if ((m->n + 1) * 2 > m->cap) {
        ObjcMap g;
        g.cap = m->cap * 2; g.n = m->n;
        if (g.cap < m->cap || !(g.keys = calloc(g.cap, sizeof *g.keys))) return -1;
        if (!(g.vals = calloc(g.cap, sizeof *g.vals))) { free(g.keys); return -1; }
        for (i = 0; i < m->cap; i++)
            if (m->keys[i]) { size_t j = map_slot(&g, m->keys[i]); g.keys[j] = m->keys[i]; g.vals[j] = m->vals[i]; }
        free(m->keys); free(m->vals);
        *m = g;
    }
    i = map_slot(m, key);
    if (m->keys[i]) return 1;
    if (!(m->keys[i] = strdup(key))) return -1;
    if (!(m->vals[i] = strdup(value ? value : ""))) { free(m->keys[i]); m->keys[i] = NULL; return -1; }
    m->n++;
    return 0;
}

const char *objc_map_get(const ObjcMap *m, const char *key) {
    size_t i;
    if (!m) return NULL;
    i = map_slot(m, key);
    return m->keys[i] ? m->vals[i] : NULL;
}

/* ---- the versioned reference set ------------------------------------------------------------
 *
 * floor-runtime.tsv (tools/objc-runtime-inventory.m header, schema 2, or 1 without image-dep rows)
 * gives what the floor host measured: class rows (superclass, root, image), method rows for the
 * required images, the R1 root-method witness and NSProxy behavior rows, image roles, overrides and
 * each image's dependencies. One class name may have a definition in several images, but only one
 * in each. Schema 2's witness rows name their definition by image (column 7), each definition its own
 * rows; schema 1's name only the class, so its definitions' rows must agree. Two rows for one key are
 * never merged. Its identity
 * rows must be the manifest's runtime identity; a capture that is not production, carries a
 * refusal, or whose witness does not cover every class for both kinds of every reviewed root
 * selector -- the manifest's root_selectors, exactly -- is cannot-measure, never a partial R1.
 * The witness's non-implementing classes must be the manifest's root_exceptions, exactly
 * (witness_exceptions below; the R1 amendment in the plan), and so must each root selector's own,
 * but for a selector the manifest's root_subset_exceptions records (the plan's R1 selector set:
 * retain, release, autorelease, +class): each of its reviewed kinds must measure exactly the
 * recorded set, which must be a strict subset of root_exceptions; a kind it does not list (-class)
 * is held to root_exceptions like every other root selector. Any other set, recorded or measured,
 * is cannot-measure.
 * NSProxy behavior rows are kept as
 * measured facts but no longer decide R1, which rests on existence alone.
 * An overlay (report.h ObjcOverlay) replaces floor images for one analysis: the rows of each image it replaces are
 * left out, then its runtime.tsv is read after the floor's rows, by the same rules and its own (overlay_row). A method it
 * defines beside another image's definition collides: no image answers it (objc_rt_collision). Its reviewed root
 * exceptions join the floor's; a floor exception only a replaced image defined leaves them (overlay_exceptions).
 * newer-sdk.tsv is the later-API catalog (declared introductions), floor-sdk.tsv the floor's
 * declarations. Lookups are keyed "CLASS<TAB>KIND<TAB>SELECTOR". */

static int map_replace(ObjcMap *m, const char *key, const char *value);

/* Appends VALUE to KEY's TAB-joined list in M. OBJC_OK or cannot-measure. */
static int map_append(ObjcAnalysis *a, ObjcMap *m, const char *key, const char *value) {
    const char *cur = objc_map_get(m, key);
    char *v;
    int r;
    if (!cur) return objc_map_put(m, key, value) < 0 ? objc_fail(a, "out-of-memory", NULL, 0, "reference map") : OBJC_OK;
    if (!(v = malloc(strlen(cur) + strlen(value) + 2))) return objc_fail(a, "out-of-memory", NULL, 0, "reference map");
    sprintf(v, "%s\t%s", cur, value);
    r = map_replace(m, key, v);
    free(v);
    return r ? objc_fail(a, "out-of-memory", NULL, 0, "reference map") : OBJC_OK;
}

static int map_put3(ObjcAnalysis *a, ObjcMap *m, const char *x, const char *y, const char *z, const char *v) {
    char key[1024];
    int r;
    if (snprintf(key, sizeof key, "%s\t%s\t%s", x, y, z) >= (int)sizeof key)
        return objc_fail(a, "malformed-reference", NULL, 0, "key too long: %s %s", x, z);
    r = objc_map_put(m, key, v);
    return r < 0 ? objc_fail(a, "out-of-memory", NULL, 0, "reference map") : OBJC_OK;
}

static int open_rows(ObjcAnalysis *a, const ObjcOverlay *ov, const char *name, RefFile *rf, FILE **f, char **line) {
    if (ref_file(a, ov, name, rf)) return objc_fail(a, "unreadable-reference", NULL, 0, "path too long");
    if (!(*f = fopen(rf->path, "r"))) return objc_fail(a, "unreadable-reference", NULL, 0, "%s: %s", ov ? rf->name : rf->path, strerror(errno));
    if (!(*line = malloc(LINE_MAX_BYTES))) { fclose(*f); return objc_fail(a, "out-of-memory", NULL, 0, "reference"); }
    return OBJC_OK;
}

static int by_bytes(const void *x, const void *y) { return strcmp(*(char *const *)x, *(char *const *)y); }
static void drop_strv(char **v, size_t n) { size_t i; for (i = 0; i < n; i++) free(v[i]); free(v); }

/* The manifest's root_subset_exceptions entry for SEL ("SEL\tKINDS\tCLASS ..."), or NULL. */
static const char *subset_of(const ObjcAnalysis *a, const char *sel) {
    size_t i, n = strlen(sel);
    for (i = 0; i < a->n_manifest_subsets; i++)
        if (!strncmp(a->manifest_subsets[i], sel, n) && a->manifest_subsets[i][n] == '\t') return a->manifest_subsets[i];
    return NULL;
}
static const char *subset_classes(const char *e) { return strchr(strchr(e, '\t') + 1, '\t') + 1; }
static int in_words(const char *words, const char *w) {
    size_t n = strlen(w);
    const char *p = words;
    while ((p = strstr(p, w))) {
        if ((p == words || p[-1] == ' ') && (p[n] == ' ' || !p[n])) return 1;
        p += n;
    }
    return 0;
}

/* Whether a recorded subset covers KIND ("+" or "-"), or both kinds when KIND is NULL. */
static int subset_covers(const char *e, const char *kind) {
    const char *k = strchr(e, '\t') + 1;
    if (!strncmp(k, "+-\t", 3)) return 1;
    return kind && k[0] == kind[0];
}

const char *objc_r1_subset_kinds(const ObjcAnalysis *a, const char *sel) {
    const char *e = subset_of(a, sel), *k;
    if (!e) return NULL;
    k = strchr(e, '\t') + 1;
    return !strncmp(k, "+-\t", 3) ? "+-" : k[0] == '+' ? "+" : "-";
}

int objc_r1_reviewed(const ObjcAnalysis *a, const char *kind, const char *sel) {
    size_t i;
    for (i = 0; i < a->n_root_selectors && strcmp(a->root_selectors[i], sel); i++) ;
    return i < a->n_root_selectors && kind && (kind[0] == '+' || kind[0] == '-') && !kind[1];
}

void objc_r1_selector_exceptions(const ObjcAnalysis *a, const char *kind, const char *sel, char *out, size_t outsz) {
    const char *e = subset_of(a, sel);
    size_t i, at = 0;
    if (e && subset_covers(e, kind)) { snprintf(out, outsz, "%s", subset_classes(e)); return; }
    out[0] = 0;
    for (i = 0; i < a->n_r1_exceptions && at + 2 < outsz; i++)
        at += (size_t)snprintf(out + at, outsz - at, "%s%s", i ? " " : "", a->r1_exceptions[i]);
}

/* The R1 amendment. The witness measures existence: a class is an exception when some witness row
 * (either kind, any reviewed root selector) does not resolve -- NSProxy-rooted classes resolve
 * them and are not exceptions. The measured set must be exactly the manifest's root_exceptions,
 * the reviewed residual risk; anything else (a new exception, one gone, no reviewed list) is
 * cannot-measure, never auto-accepted. It must also be that set for every root selector and kind
 * on its own: an exception that resolves one of them makes that selector's exception set another
 * one, which is a different residual risk, not the reviewed one. A selector with a recorded subset
 * is held, for each reviewed kind, to that subset instead, and the subset must be a strict one.
 * On success a->r1_exceptions holds the set, sorted. */
static int witness_resolves(const ObjcAnalysis *a, const ObjcRtClass *c, const char *kind, const char *sel) {
    const char *w = objc_rt_witness(a, c, kind, sel);
    return w && !(w[0] == '-' && w[1] == '\t');
}

static int witness_exceptions(ObjcAnalysis *a) {
    char **got = NULL, msg[2048], *excd;
    size_t ngot = 0, i, j, at = 0;
    int same;
    if (!(excd = calloc(a->n_rt_classes + 1, 1))) return objc_fail(a, "out-of-memory", NULL, 0, "witness");
    for (i = 0; i < a->n_rt_classes; i++) {   /* each definition on its own: a name is an exception when any of its definitions is */
        const char *cls = a->rt_classes[i].name;
        for (j = 0; j < a->n_root_selectors * 2 && !excd[i]; j++)
            excd[i] = !witness_resolves(a, &a->rt_classes[i], j & 1 ? "+" : "-", a->root_selectors[j / 2]);
        if (!excd[i]) continue;
        for (j = 0; j < ngot && strcmp(got[j], cls); j++) ;
        if (j == ngot && objc_strv_push(&got, &ngot, cls)) { free(excd); drop_strv(got, ngot); return objc_fail(a, "out-of-memory", NULL, 0, "witness"); }
    }
    if (ngot) qsort(got, ngot, sizeof *got, by_bytes);
    same = a->have_manifest_exceptions && ngot == a->n_manifest_exceptions;
    for (i = 0; same && i < ngot; i++) {
        for (j = 0; j < a->n_manifest_exceptions && strcmp(a->manifest_exceptions[j], got[i]); j++) ;
        same = j < a->n_manifest_exceptions;
    }
    if (!same) {
        msg[0] = 0;
        for (i = 0; i < ngot && at + 2 < sizeof msg; i++) at += (size_t)snprintf(msg + at, sizeof msg - at, "%s%s", i ? " " : "", got[i]);
        free(excd); drop_strv(got, ngot);
        if (!a->have_manifest_exceptions)
            return objc_fail(a, "witness-exceptions-mismatch", NULL, 0, "the witness's non-implementing classes (%s) have no reviewed root_exceptions in the manifest", msg);
        return objc_fail(a, "witness-exceptions-mismatch", NULL, 0, "the witness's non-implementing classes (%s) are not the reviewed root_exceptions (%zu classes)",
                         msg, a->n_manifest_exceptions);
    }
    /* Each recorded subset: one per root selector, of reviewed exceptions only, fewer than all of them. */
    for (i = 0; i < a->n_manifest_subsets; i++) {
        const char *e = a->manifest_subsets[i], *cls = subset_classes(e), *p;
        char sel[256];
        size_t n = 0, k;
        snprintf(sel, sizeof sel, "%.*s", (int)strcspn(e, "\t"), e);
        for (k = 0; k < a->n_root_selectors && strcmp(a->root_selectors[k], sel); k++) ;
        same = k < a->n_root_selectors && subset_of(a, sel) == e;
        for (p = cls; same && *p; n++) {
            char c[256];
            size_t len = strcspn(p, " ");
            snprintf(c, sizeof c, "%.*s", (int)len, p);
            for (k = 0; k < ngot && strcmp(got[k], c); k++) ;
            same = k < ngot && !in_words(p + len, c);
            p += len + (p[len] == ' ');
        }
        if (!same || !n || n >= ngot) {
            snprintf(msg, sizeof msg, "the recorded %s exceptions are not a strict subset of root_exceptions, for a root selector, once (%s)", sel, cls);
            free(excd); drop_strv(got, ngot);
            return objc_fail(a, "witness-exceptions-mismatch", NULL, 0, "%s", msg);
        }
    }
    /* Each root selector and kind on its own: the reviewed six, or a reviewed kind's recorded subset. */
    for (j = 0; j < a->n_root_selectors * 2; j++) {
        const char *sel = a->root_selectors[j / 2], *kind = j & 1 ? "+" : "-", *e = subset_of(a, sel);
        if (e && !subset_covers(e, kind)) e = NULL;   /* a kind its record does not list (-class): held to the six */
        for (i = 0; i < a->n_rt_classes; i++) {   /* each exception definition */
            const char *name = a->rt_classes[i].name;
            char measured[1024];
            int resolves;
            size_t k, mat = 0;
            if (!excd[i]) continue;
            resolves = witness_resolves(a, &a->rt_classes[i], kind, sel);
            if (resolves == (!e || in_words(subset_classes(e), name))) {
                if (!e) {
                    snprintf(msg, sizeof msg, "the witness resolves %s%s %s on reviewed exception %s: that selector's exception set is not the reviewed root_exceptions",
                             kind, name, sel, name);
                } else {
                    measured[0] = 0;
                    for (k = 0; k < a->n_rt_classes && mat + 2 < sizeof measured; k++)
                        if (excd[k] && !witness_resolves(a, &a->rt_classes[k], kind, sel) && !in_words(measured, a->rt_classes[k].name))
                            mat += (size_t)snprintf(measured + mat, sizeof measured - mat, "%s%s", mat ? " " : "", a->rt_classes[k].name);
                    snprintf(msg, sizeof msg, "the witness measures %s%s exceptions (%s), not the recorded (%s)", kind, sel, measured, subset_classes(e));
                }
                free(excd); drop_strv(got, ngot);
                return objc_fail(a, "witness-exceptions-mismatch", NULL, 0, "%s", msg);
            }
        }
    }
    free(excd);
    a->r1_exceptions = got; a->n_r1_exceptions = ngot;
    return OBJC_OK;
}

/* The capture's image ID for a dependency's install name: the image row with that path, or an override of
 * the framework of that name (objc_floor_role). NULL when the capture loaded nothing there. */
static const char *image_of_path(const ObjcAnalysis *a, const char *path) {
    const char *id = objc_map_get(a->rt_image_path, path), *base = strrchr(path, '/');
    char frag[300];
    if (id) return id;
    if (!base || !objc_map_get(a->rt_override, base + 1) || strncmp(path, "/System/Library/", 16)) return NULL;   /* never an @rpath copy */
    snprintf(frag, sizeof frag, "/%s.framework/", base + 1);
    return strstr(path, frag) ? base + 1 : NULL;
}

/* What load_runtime keeps of floor-runtime.tsv besides its rows: its checks, and with an overlay the floor images it
 * replaces (ID -> overlay name), those of them read (ID -> path), and the classes left out with them. */
typedef struct { int production, os, build, arch; ObjcMap *replaced, *gone, *gone_class; } RuntimeChecks;

const char *objc_overlay_of_image(const ObjcAnalysis *a, const char *image) {
    return image ? objc_map_get(a->ov_image, image) : NULL;
}

static int known_class_fact(const ObjcAnalysis *a, const char *name) {
    size_t i;
    for (i = 0; i < a->n_classes; i++) if (!strcmp(a->classes[i].name, name)) return 1;
    return 0;
}

/* Adds IMAGE to KEY's images in rt_method_collides, once, after every image an active row already gave it. */
static int note_collision(ObjcAnalysis *a, const char *key, const char *image) {
    const char *cur = objc_map_get(a->rt_method_collides, key), *active = cur ? "" : objc_map_get(a->rt_method, key), *p;
    size_t n = strlen(image), len;
    char *v;
    int r;
    if (!active) active = "";
    if (!cur) cur = "";
    for (p = cur; *p; p += strcspn(p, " "), p += strncmp(p, " and ", 5) ? *p == ' ' : 5)
        if (!strncmp(p, image, n) && (!p[n] || !strncmp(p + n, " and ", 5))) return OBJC_OK;
    if (!(v = malloc(strlen(cur) + 5 * (strlen(active) + 1) + n + 6))) return objc_fail(a, "out-of-memory", NULL, 0, "reference map");
    strcpy(v, cur);
    for (p = active; *p; p += len, p += *p == '\t') {
        len = strcspn(p, "\t");
        if (len != n || strncmp(p, image, n)) sprintf(v + strlen(v), "%s%.*s", *v ? " and " : "", (int)len, p);
    }
    sprintf(v + strlen(v), "%s%s", *v ? " and " : "", image);
    r = *cur ? map_replace(a->rt_method_collides, key, v) : objc_map_put(a->rt_method_collides, key, v);
    free(v);
    return r < 0 ? objc_fail(a, "out-of-memory", NULL, 0, "reference map") : OBJC_OK;
}

static const ObjcOverlayImage *overlay_image(const ObjcOverlay *ov, const char *id) {
    size_t i;
    for (i = 0; i < ov->n_images; i++) if (!strcmp(ov->images[i].id, id)) return &ov->images[i];
    return NULL;
}

static int among(char *const *v, size_t n, const char *s) {
    size_t i;
    for (i = 0; i < n; i++) if (!strcmp(v[i], s)) return 1;
    return 0;
}

/* An overlay row's own rules, before the ones it shares with the floor's (runtime_row): one of overlay-facts' five
 * records, of an image its manifest lists, an image row as the manifest has it. */
static int overlay_row(ObjcAnalysis *a, const ObjcOverlay *ov, char **c, const char *name, size_t lineno) {
    static const struct { const char *record; int image; } RECORDS[] = {
        { "class", 5 }, { "method", 5 }, { "witness", 6 }, { "image", 1 }, { "image-dep", 1 }
    };
    const ObjcOverlayImage *im;
    size_t i;
    for (i = 0; i < 5 && strcmp(c[0], RECORDS[i].record); i++) ;
    if (i == 5) return objc_fail(a, "malformed-overlay", NULL, 0, "%s:%zu a %s record is none of an overlay's", name, lineno, c[0]);
    if (!(im = overlay_image(ov, c[RECORDS[i].image])))
        return objc_fail(a, "malformed-overlay", NULL, 0, "%s:%zu image %s is not in its manifest", name, lineno, c[RECORDS[i].image]);
    if ((i == 1 || i == 2) && strcmp(c[2], "+") && strcmp(c[2], "-"))
        return objc_fail(a, "malformed-overlay", NULL, 0, "%s:%zu method kind %s", name, lineno, c[2]);
    if (i == 3) {
        if (strcmp(c[2], "-") || strcmp(c[3], im->install_name) || strcmp(c[4], im->uuid) || strcmp(c[5], "required") ||
            strcmp(c[6], im->floor_added ? "anchor-apple" : "unsigned"))
            return objc_fail(a, "malformed-overlay", NULL, 0, "%s:%zu image %s is not as its manifest has it", name, lineno, c[1]);
        if (objc_map_get(a->rt_image_role, c[1]) || objc_map_get(a->rt_image_path, c[3]))
            return objc_fail(a, "malformed-overlay", NULL, 0, "%s:%zu image %s (%s) is there already", name, lineno, c[1], c[3]);
    }
    if (i == 4 && strstr(c[4], "-absent") && (strcmp(c[4], "weak-absent") || !among(ov->weak_absent, ov->n_weak_absent, c[3])))
        return objc_fail(a, "malformed-overlay", NULL, 0, "%s:%zu %s, a %s dependency, is not in its manifest's weak_absent", name, lineno, c[3], c[4]);
    return OBJC_OK;
}

/* Whether the floor row C goes with an image an overlay replaces: 1 left out, 0 kept, OBJC_CANNOT_MEASURE after an error. */
static int replaced_row(ObjcAnalysis *a, char **c, size_t lineno, RuntimeChecks *k) {
    int col = !strcmp(c[0], "class") || !strcmp(c[0], "method") ? 5 : !strcmp(c[0], "witness") ? 6 :
              !strcmp(c[0], "image") || !strcmp(c[0], "image-dep") ? 1 : 0;
    const char *ov;
    if (!col) return 0;
    if (!objc_map_get(k->replaced, c[col])) {
        if (col == 6 && (ov = objc_map_get(k->replaced, c[5])))
            return objc_fail(a, "stale-overlay", NULL, 0, "overlay %s replaces %s, which floor-runtime.tsv:%zu says answers %s%s %s", ov, c[5], lineno, c[2], c[1], c[3]);
        return 0;
    }
    if ((!strcmp(c[0], "image") && objc_map_put(k->gone, c[1], c[3]) < 0) || (!strcmp(c[0], "class") && objc_map_put(k->gone_class, c[1], "1") < 0))
        return objc_fail(a, "out-of-memory", NULL, 0, "overlay");
    return 1;
}

/* One seven-column row of the floor's capture (OV NULL) or of an overlay's rows, NAME:LINENO. */
static int runtime_row(ObjcAnalysis *a, const ObjcOverlay *ov, char **c, const char *name, size_t lineno, RuntimeChecks *k) {
    char v[1024];
    int status = OBJC_OK;
    if (!strcmp(c[0], "class")) {
        ObjcRtClass cls;
        char idx[32];
        if (a->n_rt_classes == a->cap_rt_classes) {
            ObjcRtClass *g = realloc(a->rt_classes, (a->cap_rt_classes = a->cap_rt_classes ? a->cap_rt_classes * 2 : 4096) * sizeof *g);
            if (!g) return objc_fail(a, "out-of-memory", NULL, 0, "runtime classes");
            a->rt_classes = g;
        }
        memset(&cls, 0, sizeof cls);
        if (objc_set_string(&cls.name, c[1]) || objc_set_string(&cls.super, strcmp(c[3], "-") ? c[3] : NULL) ||
            objc_set_string(&cls.root, c[4]) || objc_set_string(&cls.image, c[5])) {
            free(cls.name); free(cls.super); free(cls.root); free(cls.image);
            return objc_fail(a, "out-of-memory", NULL, 0, "runtime class");
        }
        snprintf(idx, sizeof idx, "%zu", a->n_rt_classes);
        a->rt_classes[a->n_rt_classes++] = cls;
        {
            const char *cur = objc_map_get(a->rt_class, c[1]), *p;
            for (p = cur; p && *p; p += strcspn(p, "\t"), p += *p == '\t') {
                if (!strcmp(a->rt_classes[strtoul(p, NULL, 10)].image, c[5])) {
                    return objc_fail(a, malformed(ov), NULL, 0, "%s:%zu class %s twice in image %s", name, lineno, c[1], c[5]);
                }
            }
            if (!cur) a->n_rt_names++;
            if ((status = map_append(a, a->rt_class, c[1], idx))) return status;
        }
        if (ov && !known_class_fact(a, c[1])) {
            ObjcClassFact fact;
            fact.name = c[1]; fact.super = strcmp(c[3], "-") ? c[3] : NULL;
            if (objc_add_class_fact(a, &fact)) return OBJC_CANNOT_MEASURE;
        }
    } else if (!strcmp(c[0], "method")) {
        char key[1024];
        int collides = ov && !strcmp(c[6], "collides");
        if (strcmp(c[6], "active") && strcmp(c[6], "shadowed") && !collides) return objc_fail(a, malformed(ov), NULL, 0, "%s:%zu method neither active nor shadowed", name, lineno);
        if (snprintf(key, sizeof key, "%s\t%s\t%s", c[1], c[2], c[3]) >= (int)sizeof key) return objc_fail(a, malformed(ov), NULL, 0, "%s:%zu key too long: %s %s", name, lineno, c[1], c[3]);
        if (ov && !strcmp(c[6], "active")) collides = objc_map_get(a->rt_method, key) || objc_map_get(a->rt_method_collides, key);
        status = collides ? note_collision(a, key, c[5]) : map_append(a, !strcmp(c[6], "active") ? a->rt_method : a->rt_method_shadowed, key, c[5]);
        if (status == OBJC_OK) status = objc_note_selector_result(a, c[3], objc_encoding_memory_result(c[4]));
    } else if (!strcmp(c[0], "witness")) {
        /* Schema 2 keys a row by its definition (column 7 its image), schema 1 by class name: two rows for one
         * key are never merged, since which one the runtime would use is not recorded. */
        char key[1024];
        if (ov) {   /* a row the count below would find one too many, while its line is known */
            const char *p = objc_map_get(a->rt_class, c[1]);
            for (; p && *p && strcmp(a->rt_classes[strtoul(p, NULL, 10)].image, c[6]); p += strcspn(p, "\t"), p += *p == '\t') ;
            if (!p || !*p || !among(a->root_selectors, a->n_root_selectors, c[3]))
                return objc_fail(a, "witness-mismatch", NULL, 0, "%s:%zu a witness row for %s%s %s in %s, and no class row before it or no such root selector",
                                 name, lineno, c[2], c[1], c[3], c[6]);
        }
        snprintf(v, sizeof v, "%s\t%s\t%s", c[4], c[5], c[6]);
        if (a->rt_schema == 2) snprintf(key, sizeof key, "%s\t%s\t%s\t%s", c[1], c[2], c[3], c[6]);
        else snprintf(key, sizeof key, "%s\t%s\t%s", c[1], c[2], c[3]);
        if (objc_map_get(a->rt_witness, key)) {
            return objc_fail(a, malformed(ov), NULL, 0, a->rt_schema == 2 ? "%s:%zu a second witness row for %s%s %s in %s"
                               : "%s:%zu witness rows for %s%s %s differ, and a schema-1 capture does not say which definition each is%.0s",
                               name, lineno, c[2], c[1], c[3], c[6]);
        }
        if (objc_map_put(a->rt_witness, key, v) < 0) return objc_fail(a, "out-of-memory", NULL, 0, "witness");
        a->n_witness++;
    } else if (!strcmp(c[0], "image-dep")) {
        size_t kl = strlen(c[4]);
        const char *k = c[4];
        int absent = kl > 7 && !strcmp(k + kl - 7, "-absent");
        if (absent) kl -= 7;
        if (strcmp(c[2], "-") || strcmp(c[5], "-") || strcmp(c[6], "-") || !strcmp(c[1], "-") || (!absent && c[3][0] != '/') ||
            !((kl == 4 && !strncmp(k, "load", 4)) || (kl == 4 && !strncmp(k, "weak", 4)) ||
              (kl == 8 && !strncmp(k, "reexport", 8)) || (kl == 6 && !strncmp(k, "upward", 6)))) {
            return objc_fail(a, malformed(ov), NULL, 0, "%s:%zu not an image-dep row", name, lineno);
        }
        if (snprintf(v, sizeof v, "%s\t%s\t%s", c[1], c[3], c[4]) >= (int)sizeof v)
            return objc_fail(a, malformed(ov), NULL, 0, "%s:%zu too long", name, lineno);
        if (objc_strv_push(&a->rt_deps, &a->n_rt_deps, v)) status = objc_fail(a, "out-of-memory", NULL, 0, "image-dep");
    } else if (!strcmp(c[0], "behavior")) {
        status = map_put3(a, a->rt_behavior, c[1], c[2], c[3], c[4]);
    } else if (!strcmp(c[0], "image")) {
        if (objc_map_put(a->rt_image_role, c[1], c[5]) < 0) status = objc_fail(a, "out-of-memory", NULL, 0, "image");
        snprintf(v, sizeof v, "@%s", c[3]);
        if (strcmp(c[3], "-") && objc_map_put(a->rt_image_role, v, c[5]) < 0) status = objc_fail(a, "out-of-memory", NULL, 0, "image");
        if (strcmp(c[3], "-") && objc_map_put(a->rt_image_path, c[3], c[1]) < 0) status = objc_fail(a, "out-of-memory", NULL, 0, "image");
        if (!strcmp(c[5], "required") && objc_strv_push(&a->rt_required, &a->n_rt_required, c[1])) status = objc_fail(a, "out-of-memory", NULL, 0, "image");
    } else if (!strcmp(c[0], "override")) {
        if (objc_map_put(a->rt_override, c[1], c[3]) < 0) status = objc_fail(a, "out-of-memory", NULL, 0, "override");
    } else if (!strcmp(c[0], "identity")) {
        const char *want = !strcmp(c[1], "os") ? a->runtime_os : !strcmp(c[1], "build") ? a->runtime_build :
                           !strcmp(c[1], "arch") ? a->runtime_arch : NULL;
        if (want && strcmp(want, c[4]))
            status = objc_fail(a, "reference-identity-mismatch", NULL, 0, "floor runtime %s %s, manifest says %s", c[1], c[4], want);
        k->os |= !strcmp(c[1], "os"); k->build |= !strcmp(c[1], "build"); k->arch |= !strcmp(c[1], "arch");
    } else if (!strcmp(c[0], "check")) {
        if (!strcmp(c[1], "mode")) k->production = !strcmp(c[4], "production");
        else if (!strcmp(c[1], "refusal")) status = objc_fail(a, "unclean-floor-runtime", NULL, 0, "capture refusal: %s", c[4]);
        else if (!strcmp(c[1], "root-selector") && !strcmp(c[4], "reviewed") &&
                 objc_strv_push(&a->root_selectors, &a->n_root_selectors, c[3]))
            status = objc_fail(a, "out-of-memory", NULL, 0, "root selector");
    } else {
        status = objc_fail(a, malformed(ov), NULL, 0, "%s:%zu unknown record %s", name, lineno, c[0]);
    }
    return status;
}

/* NAME's rows: floor-runtime.tsv's, or overlay OV's runtime.tsv's. */
static int runtime_rows(ObjcAnalysis *a, const ObjcOverlay *ov, const char *file, RuntimeChecks *k) {
    FILE *f; char *line; size_t lineno = 0;
    RefFile rf;
    int status;
    if ((status = open_rows(a, ov, file, &rf, &f, &line))) return status;
    while (status == OBJC_OK && fgets(line, LINE_MAX_BYTES, f)) {
        char *c[8];
        size_t len = strlen(line);
        lineno++;
        if (!len || line[len - 1] != '\n') { status = objc_fail(a, malformed(ov), NULL, 0, "%s:%zu unterminated", rf.name, lineno); break; }
        line[len - 1] = 0;
        if (lineno == 1) {
            if (ov) {
                if (strcmp(line, "# objc-overlay-runtime 1")) status = objc_fail(a, "malformed-overlay", NULL, 0, "%s:1 not schema 1", rf.name);
            } else if (!strcmp(line, "# objc-runtime 2")) a->rt_schema = 2;
            else if (!strcmp(line, "# objc-runtime 1")) a->rt_schema = 1;
            else status = objc_fail(a, "malformed-reference", NULL, 0, "floor-runtime.tsv: not schema 1 or 2");
            if (!status && a->n_overlays && a->rt_schema != 2)
                status = objc_fail(a, "stale-overlay", NULL, 0, "an overlay needs a schema-2 floor capture, which records each image's dependencies");
            continue;
        }
        if (split(line, c, 7) != 7) { status = objc_fail(a, malformed(ov), NULL, 0, "%s:%zu not seven columns", rf.name, lineno); break; }
        if (ov) status = overlay_row(a, ov, c, rf.name, lineno);
        else if (a->n_overlays && (status = replaced_row(a, c, lineno, k)) == 1) { status = OBJC_OK; continue; }
        if (!status) status = runtime_row(a, ov, c, rf.name, lineno, k);
    }
    if (status == OBJC_OK && ferror(f)) status = objc_fail(a, "unreadable-reference", NULL, 0, "%s: read error", rf.name);
    free(line); fclose(f);
    return status;
}

/* WORDS, space-separated, without those in map DROP and with each of the N in ADD it lacks, in a new string. */
static char *edit_words(const char *words, const ObjcMap *drop, char *const *add, size_t n) {
    size_t len = strlen(words) + 1, i;
    char *out, w[1024];
    const char *p;
    for (i = 0; i < n; i++) len += strlen(add[i]) + 1;
    if (!(out = calloc(len, 1))) return NULL;
    for (p = words; *p; p += strcspn(p, " "), p += *p == ' ') {
        if (snprintf(w, sizeof w, "%.*s", (int)strcspn(p, " "), p) < (int)sizeof w && objc_map_get(drop, w)) continue;
        sprintf(out + strlen(out), "%s%.*s", *out ? " " : "", (int)strcspn(p, " "), p);
    }
    for (i = 0; i < n; i++) if (!in_words(out, add[i])) sprintf(out + strlen(out), "%s%s", *out ? " " : "", add[i]);
    return out;
}

/* The reviewed exceptions under the overlays: root_exceptions and each recorded subset lose a class only replaced images
 * defined, and gain each overlay's own. witness_exceptions then holds the rows to them as it holds the floor's. */
static int overlay_exceptions(ObjcAnalysis *a, const RuntimeChecks *k) {
    ObjcMap *drop = objc_map_create();
    char **kept = NULL;
    size_t nkept = 0, i, j, o;
    int rc = drop ? OBJC_OK : objc_fail(a, "out-of-memory", NULL, 0, "overlay");
    for (i = 0; !rc && i < a->n_manifest_exceptions; i++) {
        const char *x = a->manifest_exceptions[i];
        int gone = objc_map_get(k->gone_class, x) != NULL;
        for (j = 0; gone && j < a->n_rt_classes; j++)
            if (!strcmp(a->rt_classes[j].name, x) && !objc_overlay_of_image(a, a->rt_classes[j].image)) gone = 0;
        if (gone ? objc_map_put(drop, x, "1") < 0 : objc_strv_push(&kept, &nkept, x)) rc = objc_fail(a, "out-of-memory", NULL, 0, "overlay");
    }
    for (o = 0; !rc && o < a->n_overlays; o++) {
        const ObjcOverlay *ov = &a->overlays[o];
        for (i = 0; !rc && i < ov->n_root_exceptions; i++) {
            const char *x = ov->root_exceptions[i];
            for (j = 0; j < a->n_rt_classes && (strcmp(a->rt_classes[j].name, x) || !overlay_image(ov, a->rt_classes[j].image)); j++) ;
            if (j == a->n_rt_classes) rc = objc_fail(a, "malformed-overlay", NULL, 0, "overlay %s/manifest.json: root exception %s is none of its classes", ov->name, x);
            else if (!among(kept, nkept, x) && objc_strv_push(&kept, &nkept, x)) rc = objc_fail(a, "out-of-memory", NULL, 0, "overlay");
        }
    }
    for (i = 0; !rc && i < a->n_manifest_subsets; i++)
        for (o = 0; !rc && o < a->n_overlays; o++) {
            char *e = a->manifest_subsets[i], *w = edit_words(subset_classes(e), drop, a->overlays[o].root_exceptions, a->overlays[o].n_root_exceptions);
            size_t head = (size_t)(subset_classes(e) - e);
            char *n = w ? malloc(head + strlen(w) + 1) : NULL;
            if (!n) { free(w); rc = objc_fail(a, "out-of-memory", NULL, 0, "overlay"); break; }
            memcpy(n, e, head); strcpy(n + head, w);
            free(w); free(e);
            a->manifest_subsets[i] = n;
        }
    objc_map_destroy(drop);
    if (rc) { drop_strv(kept, nkept); return rc; }
    drop_strv(a->manifest_exceptions, a->n_manifest_exceptions);
    a->manifest_exceptions = kept; a->n_manifest_exceptions = nkept;
    return OBJC_OK;
}

/* Every overlay image against the floor's rows: one that replaces has the ID and the path of a floor image, and one that
 * does not has neither. */
static int overlay_images(ObjcAnalysis *a, const RuntimeChecks *k) {
    size_t o, i;
    for (o = 0; o < a->n_overlays; o++)
        for (i = 0; i < a->overlays[o].n_images; i++) {
            const ObjcOverlayImage *im = &a->overlays[o].images[i];
            const char *path = im->replaces ? objc_map_get(k->gone, im->replaces) : NULL;
            if (im->replaces ? !path || strcmp(path, im->install_name)
                             : objc_map_get(a->rt_image_role, im->id) || objc_map_get(a->rt_image_path, im->install_name))
                return objc_fail(a, "malformed-overlay", NULL, 0, "overlay %s/manifest.json: %s is %s", a->overlays[o].name, im->install_name,
                                 im->replaces ? "not the floor image it says it replaces" : "a floor image, or has the ID of one, but replaces none");
        }
    return OBJC_OK;
}

/* What the rows must add up to: whole dependencies, a production capture of the manifest's identity, and a witness row
 * for every class. */
static int runtime_checks(ObjcAnalysis *a, const RuntimeChecks *k) {
    size_t i;
    /* Schema 2 records each image's dependencies, schema 1 none (objc_floor_closure: its closure is unknown). */
    if (a->rt_schema == 2 && !a->n_rt_deps)
        return objc_fail(a, "malformed-reference", NULL, 0, "floor-runtime.tsv: a schema-2 capture without image-dep rows; recapture");
    if (a->rt_schema == 1 && a->n_rt_deps)
        return objc_fail(a, "malformed-reference", NULL, 0, "floor-runtime.tsv: image-dep rows in a schema-1 capture");
    for (i = 0; i < a->n_rt_deps; i++) {
        char img[1024], dep[2048];
        const char *ov;
        const char *d = a->rt_deps[i], *t = strchr(d, '\t'), *u = strchr(t + 1, '\t');
        snprintf(img, sizeof img, "%.*s", (int)(t - d), d);
        snprintf(dep, sizeof dep, "%.*s", (int)(u - t - 1), t + 1);
        if (!objc_map_get(a->rt_image_role, img))
            return objc_fail(a, "malformed-reference", NULL, 0, "floor-runtime.tsv: image-dep of %s, which is not an image of the capture", img);
        ov = objc_overlay_of_image(a, img);
        if (ov && !strstr(u + 1, "-absent") == !image_of_path(a, dep))
            return objc_fail(a, "malformed-overlay", NULL, 0, "overlay %s/runtime.tsv: %s, a %s dependency of %s, is %s", ov, dep, u + 1, img,
                             strstr(u + 1, "-absent") ? "a floor image or an overlay's" : "no image of the floor or of an overlay");
        if (!strstr(u + 1, "-absent") && !image_of_path(a, dep))
            return objc_fail(a, "malformed-reference", NULL, 0, "floor-runtime.tsv: image-dep %s of %s is no image of the capture", dep, img);
    }
    if (!k->production) return objc_fail(a, "unclean-floor-runtime", NULL, 0, "floor runtime is not a production capture");
    if (!k->os || !k->build || !k->arch || !a->runtime_os)
        return objc_fail(a, "reference-identity-mismatch", NULL, 0, "floor runtime or manifest lacks an os/build/arch identity");
    /* R1's witness: every class, both kinds, every reviewed root selector -- the manifest's list. */
    if (a->n_root_selectors != a->n_manifest_roots)
        return objc_fail(a, "witness-mismatch", NULL, 0, "%zu reviewed root selectors, manifest lists %zu", a->n_root_selectors, a->n_manifest_roots);
    for (i = 0; i < a->n_root_selectors; i++) {
        size_t j;
        for (j = 0; j < a->n_manifest_roots && strcmp(a->manifest_roots[j], a->root_selectors[i]); j++) ;
        if (j == a->n_manifest_roots) return objc_fail(a, "witness-mismatch", NULL, 0, "root selector %s is not the manifest's", a->root_selectors[i]);
    }
    {   /* every definition (schema 2) or class name (schema 1), both kinds, every root selector: no more, no fewer */
        size_t want = a->rt_schema == 2 ? a->n_rt_classes : a->n_rt_names, i, j;
        for (i = 0; a->n_witness && i < a->n_rt_classes; i++) {
            const char *ov = objc_overlay_of_image(a, a->rt_classes[i].image);
            for (j = 0; ov && j < a->n_root_selectors * 2; j++)
                if (!objc_rt_witness(a, &a->rt_classes[i], j & 1 ? "+" : "-", a->root_selectors[j / 2]))
                    return objc_fail(a, "witness-mismatch", NULL, 0, "overlay %s/runtime.tsv: no witness row for %s%s %s in %s", ov, j & 1 ? "+" : "-",
                                     a->rt_classes[i].name, a->root_selectors[j / 2], a->rt_classes[i].image);
        }
        if (a->n_witness && a->n_witness != want * a->n_root_selectors * 2)
            return objc_fail(a, "witness-mismatch", NULL, 0, "%zu witness rows for %zu classes and %zu root selectors",
                             a->n_witness, want, a->n_root_selectors);
        for (i = 0; a->n_witness && i < a->n_rt_classes; i++)
            for (j = 0; j < a->n_root_selectors * 2; j++)
                if (!objc_rt_witness(a, &a->rt_classes[i], j & 1 ? "+" : "-", a->root_selectors[j / 2]))
                    return objc_fail(a, "witness-mismatch", NULL, 0, "no witness row for %s%s %s in %s", j & 1 ? "+" : "-",
                                     a->rt_classes[i].name, a->root_selectors[j / 2], a->rt_classes[i].image);
    }
    return a->n_witness ? witness_exceptions(a) : OBJC_OK;
}

/* Whether an image-dep row records PATH as weak and absent. */
static int weak_absent_row(const ObjcAnalysis *a, const char *path) {
    size_t i, n = strlen(path);
    for (i = 0; i < a->n_rt_deps; i++) {
        const char *p = strchr(a->rt_deps[i], '\t');
        if (p && !strncmp(p + 1, path, n) && !strcmp(p + 1 + n, "\tweak-absent")) return 1;
    }
    return 0;
}

static int load_runtime(ObjcAnalysis *a) {
    RuntimeChecks k;
    size_t i, o;
    int status = OBJC_OK;
    memset(&k, 0, sizeof k);
    if (a->n_overlays && (!(k.replaced = objc_map_create()) || !(k.gone = objc_map_create()) || !(k.gone_class = objc_map_create())))
        status = objc_fail(a, "out-of-memory", NULL, 0, "overlay");
    for (o = 0; !status && o < a->n_overlays; o++)
        for (i = 0; !status && i < a->overlays[o].n_images; i++) {
            const ObjcOverlayImage *im = &a->overlays[o].images[i];
            if (objc_map_put(a->ov_image, im->id, a->overlays[o].name) < 0 || (im->replaces && objc_map_put(k.replaced, im->replaces, a->overlays[o].name) < 0))
                status = objc_fail(a, "out-of-memory", NULL, 0, "overlay");
        }
    if (!status) status = runtime_rows(a, NULL, "floor-runtime.tsv", &k);
    if (!status) status = overlay_images(a, &k);
    for (o = 0; !status && o < a->n_overlays; o++) {
        const ObjcOverlay *ov = &a->overlays[o];
        status = runtime_rows(a, ov, objc_overlay_file[OBJC_OVERLAY_RUNTIME], &k);
        for (i = 0; !status && i < ov->n_images; i++)
            if (!objc_map_get(a->rt_image_role, ov->images[i].id))
                status = objc_fail(a, "malformed-overlay", NULL, 0, "overlay %s/runtime.tsv: no image row for %s", ov->name, ov->images[i].id);
        for (i = 0; !status && i < ov->n_weak_absent; i++)
            if (!weak_absent_row(a, ov->weak_absent[i]))
                status = objc_fail(a, "malformed-overlay", NULL, 0, "overlay %s/manifest.json: no image loads %s, which weak_absent names", ov->name,
                                   ov->weak_absent[i]);
    }
    if (!status && a->n_overlays) status = overlay_exceptions(a, &k);
    objc_map_destroy(k.replaced); objc_map_destroy(k.gone); objc_map_destroy(k.gone_class);
    return status ? status : runtime_checks(a, &k);
}

/* Whether a declared introduction ("10.10", "11.0") is later than the 10.9 floor. */
static int later_than_floor(const char *v) {
    long major, minor = 0;
    char *end;
    if (!strcmp(v, "-")) return 0;
    major = strtol(v, &end, 10);
    if (*end == '.') minor = strtol(end + 1, NULL, 10);
    return major > 10 || (major == 10 && minor > 9);
}

/* The protocols, classes and categories of F, eleven-column rows, that are unavailable, into M; F is then back at its
 * start. The producer marks such a container's own row and not its members'. A malformed row is the caller's to refuse, and
 * a name too long for a key is container_available's. */
static int unavailable_containers(ObjcAnalysis *a, FILE *f, const char *name, char *line, ObjcMap *m) {
    while (fgets(line, LINE_MAX_BYTES, f)) {
        char *c[12], key[1024];
        int cat;
        line[strcspn(line, "\n")] = 0;
        if (split(line, c, 11) != 11 || !strcmp(c[8], "0")) continue;
        cat = !strcmp(c[0], "category");
        if (!cat && strcmp(c[0], "protocol") && strcmp(c[0], "class")) continue;
        if (snprintf(key, sizeof key, "%s\t%s\t%s", c[0], c[2], cat ? c[4] : "-") < (int)sizeof key && objc_map_put(m, key, "1") < 0)
            return objc_fail(a, "out-of-memory", NULL, 0, "reference map");
    }
    if (ferror(f)) return objc_fail(a, "unreadable-reference", NULL, 0, "%s: read error", name);
    rewind(f);
    return OBJC_OK;
}

/* Whether GONE (unavailable_containers) lacks NAME of OWNER, a RECORD; 0 for one whose key is too long. */
static int container_available(const ObjcMap *gone, const char *record, const char *owner, const char *name) {
    char key[1024];
    return snprintf(key, sizeof key, "%s\t%s\t%s", record, owner, name) < (int)sizeof key && !objc_map_get(gone, key);
}
static int protocol_member(char **c) {
    return !strcmp(c[0], "protocol-method") || !strcmp(c[0], "protocol-property-get") || !strcmp(c[0], "protocol-property-set");
}

/* Eleven-column row C, NAME:LINENO of overlay OV or of the floor SDK (OV NULL), into the pub_ maps and lists (report.h). */
static int public_row(ObjcAnalysis *a, const ObjcOverlay *ov, const char *name, size_t lineno, char **c, const ObjcMap *gone) {
    int conforms = !strcmp(c[0], "conformance"), inherits = !strcmp(c[0], "protocol-inherits"), n, r, unavailable;
    ObjcMap *m = protocol_member(c) ? a->pub_proto : !strcmp(c[0], "class") ? a->pub_class :
                 !strcmp(c[0], "method") || !strcmp(c[0], "property-get") || !strcmp(c[0], "property-set") ? a->pub_method : NULL;
    char v[1024];
    if (conforms || inherits) n = snprintf(v, sizeof v, "%s\t%s", c[2], c[4]);
    else if (!m) return OBJC_OK;
    else if (m == a->pub_class) n = snprintf(v, sizeof v, "%s", c[2]);
    else n = snprintf(v, sizeof v, "%s\t%s\t%s", c[2], c[3], c[4]);
    if (n < 0 || n >= (int)sizeof v) return objc_fail(a, malformed(ov), NULL, 0, "%s:%zu too long", name, lineno);
    unavailable = strcmp(c[8], "0") || (!strncmp(c[10], "category:", 9) && !container_available(gone, "category", c[2], c[10] + 9)) ||
                  !container_available(gone, !strncmp(c[0], "protocol", 8) ? "protocol" : "class", c[2], "-");
    if (unavailable && m == a->pub_method) m = a->pub_unavailable;
    else if (unavailable) return OBJC_OK;
    r = m ? objc_map_put(m, v, "1") : conforms ? objc_strv_push(&a->pub_conforms, &a->n_pub_conforms, v)
                                               : objc_strv_push(&a->pub_inherits, &a->n_pub_inherits, v);
    return r < 0 ? objc_fail(a, "out-of-memory", NULL, 0, "public declarations") : OBJC_OK;
}

/* Overlay OV's public.tsv, what its images' own headers declare. */
static int load_public(ObjcAnalysis *a, const ObjcOverlay *ov) {
    static const char *const RECORDS[] = { "category", "class", "conformance", "method", "property-get", "property-set", "protocol",
                                           "protocol-inherits", "protocol-method", "protocol-property-get", "protocol-property-set" };
    FILE *f; char *line; size_t lineno = 0, i;
    RefFile rf;
    int status;
    ObjcMap *gone;
    if ((status = open_rows(a, ov, objc_overlay_file[OBJC_OVERLAY_PUBLIC], &rf, &f, &line))) return status;
    status = (gone = objc_map_create()) ? unavailable_containers(a, f, rf.name, line, gone) : objc_fail(a, "out-of-memory", NULL, 0, "overlay");
    while (status == OBJC_OK && fgets(line, LINE_MAX_BYTES, f)) {
        char *c[12];
        size_t len = strlen(line);
        lineno++;
        if (!len || line[len - 1] != '\n') { status = objc_fail(a, "malformed-overlay", NULL, 0, "%s:%zu unterminated", rf.name, lineno); break; }
        line[len - 1] = 0;
        if (split(line, c, 11) != 11) { status = objc_fail(a, "malformed-overlay", NULL, 0, "%s:%zu not eleven columns", rf.name, lineno); break; }
        for (i = 0; i < sizeof RECORDS / sizeof *RECORDS && strcmp(c[0], RECORDS[i]); i++) ;
        if (i == sizeof RECORDS / sizeof *RECORDS || (strcmp(c[8], "0") && strcmp(c[8], "1"))) {
            status = objc_fail(a, "malformed-overlay", NULL, 0, "%s:%zu not a declaration", rf.name, lineno);
            break;
        }
        if (!strcmp(c[0], "method") || !strcmp(c[0], "protocol-method")) status = objc_note_selector_result(a, c[4], objc_encoding_memory_result(c[5]));
        if (!status) status = public_row(a, ov, rf.name, lineno, c, gone);
    }
    if (status == OBJC_OK && ferror(f)) status = objc_fail(a, "unreadable-reference", NULL, 0, "%s: read error", rf.name);
    objc_map_destroy(gone); free(line); fclose(f);
    return status;
}

static int load_sdk(ObjcAnalysis *a, const char *name, ObjcMap *methods, ObjcMap *classes) {
    FILE *f; char *line; size_t lineno = 0;
    RefFile rf;
    int status;
    ObjcMap *gone = NULL;
    if ((status = open_rows(a, NULL, name, &rf, &f, &line))) return status;
    if (a->n_overlays && methods == a->fl_method)
        status = (gone = objc_map_create()) ? unavailable_containers(a, f, name, line, gone) : objc_fail(a, "out-of-memory", NULL, 0, "sdk");
    while (status == OBJC_OK && fgets(line, LINE_MAX_BYTES, f)) {
        char *c[12], v[1024];
        size_t len = strlen(line);
        lineno++;
        if (!len || line[len - 1] != '\n') { status = objc_fail(a, "malformed-reference", NULL, 0, "%s:%zu unterminated", name, lineno); break; }
        line[len - 1] = 0;
        if (split(line, c, 11) != 11) { status = objc_fail(a, "malformed-reference", NULL, 0, "%s:%zu not eleven columns", name, lineno); break; }
        /* value: introduced, framework, deprecated, unavailable */
        snprintf(v, sizeof v, "%s\t%s\t%s\t%s", c[6], c[1], c[7], c[8]);
        if ((!strcmp(c[0], "method") || !strcmp(c[0], "protocol-method")) &&
            (status = objc_note_selector_result(a, c[4], objc_encoding_memory_result(c[5]))))
            break;
        if (!strcmp(c[0], "method") || !strcmp(c[0], "property-get") || !strcmp(c[0], "property-set")) {
            status = map_put3(a, methods, c[2], c[3], c[4], v);
            if (status == OBJC_OK && methods == a->nw_method) status = map_put3(a, a->nw_encoding, c[2], c[3], c[4], c[5]);
            if (status == OBJC_OK && methods == a->nw_method && later_than_floor(c[6]) && objc_map_put(a->nw_later_sel, c[4], c[6]) < 0)
                status = objc_fail(a, "out-of-memory", NULL, 0, "later selector");
        } else if (!strcmp(c[0], "class")) {
            snprintf(v, sizeof v, "%s\t%s\t%s", c[4], c[6], c[1]);
            if (objc_map_put(classes, c[2], v) < 0) status = objc_fail(a, "out-of-memory", NULL, 0, "sdk class");
        } else if (!strcmp(c[0], "protocol-method")) {
            int nw = methods == a->nw_method;
            ObjcMap *m = !strcmp(c[10], "protocol:required") ? (nw ? a->nw_proto_encoding : a->fl_proto_required) :
                         !nw && !strcmp(c[10], "protocol:optional") ? a->fl_proto_optional : NULL;
            if (m) status = map_put3(a, m, c[2], c[3], c[4], c[5]);
        } else if (!strcmp(c[0], "conformance") || !strcmp(c[0], "protocol-inherits")) {
            int nw = methods == a->nw_method, conf = c[0][0] == 'c';
            snprintf(v, sizeof v, "%s\t%s", c[2], c[4]);
            if (objc_strv_push(conf ? (nw ? &a->nw_conforms : &a->fl_conforms) : (nw ? &a->nw_inherits : &a->fl_inherits),
                               conf ? (nw ? &a->n_nw_conforms : &a->n_fl_conforms) : (nw ? &a->n_nw_inherits : &a->n_fl_inherits), v))
                status = objc_fail(a, "out-of-memory", NULL, 0, "sdk conformance");
        }
        if (gone && !status) status = public_row(a, NULL, name, lineno, c, gone);
    }
    if (status == OBJC_OK && ferror(f)) status = objc_fail(a, "unreadable-reference", NULL, 0, "%s: read error", name);
    objc_map_destroy(gone); free(line); fclose(f);
    return status;
}

int objc_add_probe(ObjcAnalysis *a, const ObjcClusterProbe *src) {
    ObjcClusterProbe p, *g;
    size_t i, nowner = 0;
    memset(&p, 0, sizeof p);
    if (!(g = realloc(a->probes, (a->n_probes + 1) * sizeof *g))) return objc_fail(a, "out-of-memory", NULL, 0, "probe");
    a->probes = g;
    if (objc_set_string(&p.id, src->id) || objc_set_string(&p.cls, src->cls) ||
        objc_set_string(&p.construction, src->construction) || objc_set_string(&p.concrete, src->concrete))
        goto oom;
    for (i = 0; i < src->nchain; i++) if (objc_strv_push(&p.chain, &p.nchain, src->chain[i])) goto oom;
    for (i = 0; i < src->nbelow; i++)
        if (objc_strv_push(&p.below_owner, &nowner, src->below_owner[i]) || objc_strv_push(&p.below, &p.nbelow, src->below[i])) goto oom;
    a->probes[a->n_probes++] = p;
    return OBJC_OK;
oom:
    free(p.id); free(p.cls); free(p.construction); free(p.concrete);
    for (i = 0; i < p.nchain; i++) free(p.chain[i]);
    for (i = 0; i < p.nbelow; i++) free(p.below[i]);
    for (i = 0; i < nowner; i++) free(p.below_owner[i]);
    free(p.chain); free(p.below); free(p.below_owner);
    return objc_fail(a, "out-of-memory", NULL, 0, "probe");
}

/* ---- the artifact's floor closure ------------------------------------------------------------
 *
 * spec: tools/objc-runtime-inventory.m header, image-dep rows -- a class, method or category row credits
 * the artifact only when its image is one the artifact loads on the floor: the captured images its own
 * load commands (and its shipped images') name, then every dependency of theirs dyld loaded, followed
 * transitively, reexports and upward links included; a dependency dyld did not load (KIND -absent, a
 * weak one) adds nothing. An install name no captured image has gives nothing. Images opened at run time
 * (dlopen) are outside it: a stated limit, as the good-faith threat model allows. A schema-1 capture has
 * no image-dep rows, so its closure is unknown: the images the artifact names directly and the required
 * images, the only ones whose methods it recorded. A method credits only from those, which drops the
 * categories images loaded only as dependencies put on required classes; but nothing that makes a
 * class present may narrow with it, since a narrowing can create credit: an application class that any
 * captured class names collides (classify.c), and a provider member any captured image implements is
 * present on the floor (provider.c floor_answers). An install name names an override only as its
 * system path, never an @rpath copy. */

static int closure_add(ObjcAnalysis *a, const char *id, char ***todo, size_t *ntodo) {
    if (objc_map_get(a->fl_closure, id)) return OBJC_OK;
    if (objc_map_put(a->fl_closure, id, id) < 0 || objc_strv_push(todo, ntodo, id)) return objc_fail(a, "out-of-memory", NULL, 0, "floor closure");
    return OBJC_OK;
}

int objc_floor_closure(ObjcAnalysis *a) {
    char **todo = NULL;
    size_t ntodo = 0, i, k, at;
    int rc = OBJC_OK;
    if (!a->rt_image_path) return OBJC_OK;
    if (!a->fl_closure && !(a->fl_closure = objc_map_create())) return objc_fail(a, "out-of-memory", NULL, 0, "floor closure");
    for (k = 0; rc == OBJC_OK && k <= a->n_shipped; k++) {
        size_t n = k ? a->shipped[k - 1].n_dylibs : a->n_dylibs;
        for (i = 0; rc == OBJC_OK && i < n; i++) {
            const char *id = image_of_path(a, k ? a->shipped[k - 1].dylibs[i].path : a->dylibs[i].path);
            if (id) rc = closure_add(a, id, &todo, &ntodo);
        }
    }
    if (a->rt_schema == 1) {   /* closure unknown: what the artifact names, and the images the capture recorded methods for */
        size_t j;
        for (j = 0; rc == OBJC_OK && j < a->n_rt_required; j++) rc = closure_add(a, a->rt_required[j], &todo, &ntodo);
    }
    for (at = 0; rc == OBJC_OK && a->rt_schema == 2 && at < ntodo; at++) {
        size_t n = strlen(todo[at]);
        for (i = 0; rc == OBJC_OK && i < a->n_rt_deps; i++) {
            const char *d = a->rt_deps[i], *t, *u, *id;
            char dep[2048];
            if (strncmp(d, todo[at], n) || d[n] != '\t') continue;
            t = d + n; u = strchr(t + 1, '\t');
            if (strstr(u + 1, "-absent")) continue;
            snprintf(dep, sizeof dep, "%.*s", (int)(u - t - 1), t + 1);
            if ((id = image_of_path(a, dep))) rc = closure_add(a, id, &todo, &ntodo);
        }
    }
    drop_strv(todo, ntodo);
    return rc;
}

int objc_in_floor_closure(const ObjcAnalysis *a, const char *image) {
    return a->fl_closure && image && objc_map_get(a->fl_closure, image) != NULL;
}

/* The next captured definition in *P (a TAB-joined list of rt_classes indexes), or NULL at its end. */
static const ObjcRtClass *next_def(const ObjcAnalysis *a, const char **p) {
    const ObjcRtClass *c;
    if (!*p || !**p) return NULL;
    c = &a->rt_classes[strtoul(*p, NULL, 10)];
    *p += strcspn(*p, "\t");
    *p += **p == '\t';
    return c;
}
static const char *defs_of(const ObjcAnalysis *a, const char *name) {
    return name && a->rt_class ? objc_map_get(a->rt_class, name) : NULL;
}

/* The one way to look a floor class up by name (report.h). The artifact's own class of that name comes first,
 * as the runtime binds the artifact's references to it: any captured definition collides under an unknown closure
 * (schema 1), only one in the closure under a known one (schema 2). */
ObjcFloorStatus objc_floor_class(const ObjcAnalysis *a, const char *name, ObjcFloorClass *q) {
    const char *p = defs_of(a, name);
    const ObjcRtClass *c;
    size_t at = 0;
    memset(q, 0, sizeof *q);
    while ((c = next_def(a, &p))) {
        if (!q->first) q->first = c;
        q->captured++;
        if (!objc_in_floor_closure(a, c->image)) continue;
        if (!q->in_closure++) q->one = c;
        if (at < sizeof q->images) at += (size_t)snprintf(q->images + at, sizeof q->images - at, "%s%s", at ? " and " : "", c->image);
    }
    if (q->in_closure != 1) q->one = NULL;
    if (name && objc_app_class(a, name) && (q->in_closure || (a->rt_schema != 2 && q->captured))) {
        if (!q->in_closure) snprintf(q->images, sizeof q->images, "%s", q->first->image);
        q->one = NULL;
        return q->status = OBJC_FLOOR_COLLIDES;
    }
    return q->status = q->in_closure > 1 ? OBJC_FLOOR_SEVERAL : q->in_closure ? OBJC_FLOOR_ONE : q->captured ? OBJC_FLOOR_OUTSIDE : OBJC_FLOOR_NONE;
}

/* Whether IMAGE is reached from install name LIB through the capture's image-dep rows that dyld loaded: through
 * reexport rows alone (ALL 0), or through any (ALL 1). */
static int reached_from(const ObjcAnalysis *a, const char *lib, const char *image, int all) {
    const char *seen[512];
    size_t n = 0, at, i, j;
    if (!(seen[0] = image_of_path(a, lib))) return 0;
    for (n = 1, at = 0; at < n; at++) {
        size_t len = strlen(seen[at]);
        if (!strcmp(seen[at], image)) return 1;
        for (i = 0; i < a->n_rt_deps; i++) {
            const char *d = a->rt_deps[i], *u, *id;
            char dep[2048];
            if (strncmp(d, seen[at], len) || d[len] != '\t' || !(u = strchr(d + len + 1, '\t')) || strstr(u + 1, "-absent") ||
                (!all && strcmp(u + 1, "reexport")))
                continue;
            snprintf(dep, sizeof dep, "%.*s", (int)(u - d - len - 1), d + len + 1);
            if (!(id = image_of_path(a, dep))) continue;
            for (j = 0; j < n && strcmp(seen[j], id); j++) ;
            if (j == n && n < sizeof seen / sizeof *seen) seen[n++] = id;
        }
    }
    return 0;
}

/* The floor's class symbols an image re-exports one by one, from an image it loads: what the capture's image-dep rows
 * do not record. Measured from the 10.9.5 export tries; objc-classification-test.sh checks it there. */
static const struct { const char *image, *name, *from; } symbol_reexports[] = {
    { "CoreFoundation", "NSObject", "libobjc.A.dylib" },
};

static int symbol_reexported(const ObjcAnalysis *a, const char *lib, const char *name, const char *image) {
    const char *id = image_of_path(a, lib);
    size_t i;
    for (i = 0; id && i < sizeof symbol_reexports / sizeof *symbol_reexports; i++)
        if (!strcmp(id, symbol_reexports[i].image) && !strcmp(name, symbol_reexports[i].name) && !strcmp(image, symbol_reexports[i].from))
            return 1;
    return 0;
}

/* objc_floor_class for a class reference that binds LIB (report.h): only a definition in LIB or what it re-exports is
 * the class it names. */
ObjcFloorStatus objc_floor_class_bound(const ObjcAnalysis *a, const char *name, const char *lib, ObjcFloorClass *q) {
    ObjcFloorStatus st = objc_floor_class(a, name, q);
    const char *away;
    int maybe;
    if (!lib || st == OBJC_FLOOR_NONE || st == OBJC_FLOOR_SEVERAL || st == OBJC_FLOOR_COLLIDES) return st;
    if (st == OBJC_FLOOR_ONE && (reached_from(a, lib, q->one->image, 0) || symbol_reexported(a, lib, name, q->one->image))) return st;
    away = st == OBJC_FLOOR_ONE ? q->one->image : q->first->image;
    maybe = st == OBJC_FLOOR_ONE && reached_from(a, lib, away, 1);
    memset(q, 0, sizeof *q);
    q->bound_away = away; q->bound_maybe = maybe; q->bound_flat = !strcmp(lib, "(flat lookup)");
    return q->status = OBJC_FLOOR_NONE;
}

const char *objc_floor_collision(const ObjcFloorClass *q, const char *name, char *buf, size_t bufsz) {
    snprintf(buf, bufsz, q->in_closure ? "class %s is defined by the artifact and by %s, in the artifact's floor closure: which one the runtime uses is not measured"
             : "class %s is defined by the artifact and by %s, which the artifact may load (a schema-1 capture does not record the floor closure): which one the runtime uses is not measured",
             name, q->images);
    return buf;
}

const ObjcRtClass *objc_floor_class_at(const ObjcAnalysis *a, size_t i) {
    return i < a->n_rt_classes ? &a->rt_classes[i] : NULL;
}

/* The first image in TAB-joined LIST inside the closure, as the closure's own copy of its ID. */
static const char *closure_image_in(const ObjcAnalysis *a, const char *list) {
    char img[1024];
    const char *p;
    for (p = list; p && *p; p += strcspn(p, "\t"), p += *p == '\t') {
        const char *hit;
        snprintf(img, sizeof img, "%.*s", (int)strcspn(p, "\t"), p);
        if (a->fl_closure && (hit = objc_map_get(a->fl_closure, img))) return hit;
    }
    return NULL;
}

/* Only a class with one definition in the closure answers (objc_floor_class's ONE), never one the artifact defines too:
 * its image is then the only definition's image in the closure, rows of the others' images outside it. */
const char *objc_rt_method(const ObjcAnalysis *a, const ObjcRtClass *c, const char *kind, const char *sel) {
    char key[1024];
    const char *hit;
    ObjcFloorClass q;
    if (snprintf(key, sizeof key, "%s\t%s\t%s", c->name, kind, sel) >= (int)sizeof key) return NULL;
    if (objc_floor_class(a, c->name, &q) != OBJC_FLOOR_ONE) return NULL;   /* which definition answers is not known */
    if (objc_map_get(a->rt_method_collides, key)) return NULL;
    if ((hit = closure_image_in(a, objc_map_get(a->rt_method, key)))) return hit;
    return a->rt_method_shadowed ? closure_image_in(a, objc_map_get(a->rt_method_shadowed, key)) : NULL;
}

const char *objc_rt_collision(const ObjcAnalysis *a, const ObjcRtClass *c, const char *kind, const char *sel) {
    char key[1024];
    if (!a->rt_method_collides || snprintf(key, sizeof key, "%s\t%s\t%s", c->name, kind, sel) >= (int)sizeof key) return NULL;
    return objc_map_get(a->rt_method_collides, key);
}

const char *objc_rt_witness(const ObjcAnalysis *a, const ObjcRtClass *c, const char *kind, const char *sel) {
    char key[1024];
    if (a->rt_schema == 2) snprintf(key, sizeof key, "%s\t%s\t%s\t%s", c->name, kind, sel, c->image);
    else snprintf(key, sizeof key, "%s\t%s\t%s", c->name, kind, sel);
    return objc_map_get(a->rt_witness, key);
}

const char *objc_rt_method_anywhere(const ObjcAnalysis *a, const ObjcRtClass *c, const char *kind, const char *sel) {
    static char img[1024];
    char key[1024];
    const char *v;
    ObjcFloorClass q;
    if (objc_floor_class(a, c->name, &q) == OBJC_FLOOR_COLLIDES) return NULL;   /* the artifact's class may be the one asked */
    if (snprintf(key, sizeof key, "%s\t%s\t%s", c->name, kind, sel) >= (int)sizeof key) return NULL;
    if ((v = objc_map_get(a->rt_method_collides, key))) return v;
    if (!(v = objc_map_get(a->rt_method, key)) && !(v = a->rt_method_shadowed ? objc_map_get(a->rt_method_shadowed, key) : NULL)) return NULL;
    snprintf(img, sizeof img, "%.*s", (int)strcspn(v, "\t"), v);
    return img;
}

int objc_rt_method_beside(const ObjcAnalysis *a, const char *cls, const char *kind, const char *sel, const ObjcMap *except,
                          char *out, size_t outsz) {
    char key[1024];
    const char *p;
    if (snprintf(key, sizeof key, "%s\t%s\t%s", cls, kind, sel) >= (int)sizeof key) return 0;
    for (p = objc_map_get(a->rt_method, key); p && *p; p += strcspn(p, "\t"), p += *p == '\t') {
        snprintf(out, outsz, "%.*s", (int)strcspn(p, "\t"), p);
        if (!objc_map_get(except, out)) return 1;
    }
    return 0;
}

/* ---- the map's coverage --------------------------------------------------------------------
 *
 * spec: scripts/objc-reference-set.sh header, coverage.tsv -- each unit a side parsed or excluded. A unit is covered
 * when some side lists it and no side unit-excludes it; an out-of-scope row names no unit. */

/* PATH (no leading /) with each X.framework/Versions/V/ as X.framework/, into OUT (*LEN its length). -1 for an empty,
 * . or .. component, or one too long. */
static int bundle_path(const char *path, char *out, size_t outsz, size_t *len) {
    const char *p;
    size_t at = 0, n;
    int framework = 0;
    for (p = path; ; p += n + 1) {
        n = strcspn(p, "/");
        if (!n || (n == 1 && p[0] == '.') || (n == 2 && p[0] == '.' && p[1] == '.')) return -1;
        if (framework && n == 8 && !strncmp(p, "Versions", 8) && p[n] == '/') {
            size_t m = strcspn(p + n + 1, "/");
            const char *v = p + n + 1;
            if (!m || (m == 1 && v[0] == '.') || (m == 2 && v[0] == '.' && v[1] == '.') || v[m] != '/') return -1;
            p += n + 1; n = m; framework = 0;
            continue;
        }
        if (at + n + 2 > outsz) return -1;
        if (at) out[at++] = '/';
        memcpy(out + at, p, n); at += n; out[at] = 0;
        framework = n > 10 && !strncmp(p + n - 10, ".framework", 10);
        if (!p[n]) break;
    }
    *len = at;
    return 0;
}

/* Records UNIT's own image (unit_images: image -> unit). A dylib unit is its image. A framework's is NAME beside its
 * Headers, realpath'd as HEADER is: the first "DIR/Headers/" prefix of HEADER where DIR/NAME is UNIT/NAME once
 * Versions/V is set aside. 0, or -1 out of memory. */
static int note_unit_image(ObjcAnalysis *a, const char *unit, const char *header) {
    char img[4096], want[4096], norm[4096];
    const char *name = strrchr(unit, '/'), *h;
    size_t nl, len;
    name = name ? name + 1 : unit;
    nl = strlen(name);
    if (nl <= 10 || strcmp(name + nl - 10, ".framework"))
        return objc_map_get(a->unit_images, unit) || objc_map_put(a->unit_images, unit, unit) >= 0 ? 0 : -1;
    if (snprintf(want, sizeof want, "%s/%.*s", unit, (int)(nl - 10), name) >= (int)sizeof want) return 0;
    for (h = header; (h = strstr(h, "/Headers/")); h++) {
        if (snprintf(img, sizeof img, "%.*s/%.*s", (int)(h - header), header, (int)(nl - 10), name) >= (int)sizeof img) return 0;
        if (bundle_path(img, norm, sizeof norm, &len) || strcmp(norm, want)) continue;
        return objc_map_get(a->unit_images, img) || objc_map_put(a->unit_images, img, unit) >= 0 ? 0 : -1;
    }
    return 0;
}

static int load_coverage(ObjcAnalysis *a) {
    FILE *f; char *line, path[4096]; size_t lineno = 0;
    int status = OBJC_OK;
    if (snprintf(path, sizeof path, "%s/coverage.tsv", a->references_dir) >= (int)sizeof path)
        return objc_fail(a, "unreadable-reference", NULL, 0, "path too long");
    if (!(f = fopen(path, "r")))
        return errno == ENOENT ? OBJC_OK : objc_fail(a, "unreadable-reference", NULL, 0, "%s: %s", path, strerror(errno));
    if (!(line = malloc(LINE_MAX_BYTES))) { fclose(f); return objc_fail(a, "out-of-memory", NULL, 0, "reference"); }
    while (status == OBJC_OK && fgets(line, LINE_MAX_BYTES, f)) {
        char *c[6];
        size_t len = strlen(line);
        int r = 0;
        lineno++;
        if (!len || line[len - 1] != '\n') { status = objc_fail(a, "malformed-reference", NULL, 0, "coverage.tsv:%zu unterminated", lineno); break; }
        line[len - 1] = 0;
        if (lineno == 1) {
            if (strcmp(line, "# objc-coverage 1")) status = objc_fail(a, "malformed-reference", NULL, 0, "coverage.tsv: not schema 1");
            continue;
        }
        if (split(line, c, 5) != 5 || (strcmp(c[0], "floor") && strcmp(c[0], "newer")) || !*c[1] ||
            (strcmp(c[3], "reached") && strcmp(c[3], "excluded") && strcmp(c[3], "unit-excluded") && strcmp(c[3], "out-of-scope")) ||
            !strcmp(c[1], "-") != !strcmp(c[3], "out-of-scope")) {
            status = objc_fail(a, "malformed-reference", NULL, 0, "coverage.tsv:%zu not a coverage row", lineno);
            break;
        }
        if (!strcmp(c[1], "-")) continue;
        if (!strcmp(c[3], "unit-excluded")) r = objc_map_get(a->coverage, c[1]) ? map_replace(a->coverage, c[1], "excluded") : objc_map_put(a->coverage, c[1], "excluded");
        else if (!objc_map_get(a->coverage, c[1])) r = objc_map_put(a->coverage, c[1], "covered");
        if (r >= 0 && strcmp(c[2], "-")) r = note_unit_image(a, c[1], c[2]);
        if (r >= 0 && !strcmp(c[0], "floor") && !objc_map_get(a->floor_units, c[1])) r = objc_map_put(a->floor_units, c[1], c[1]);
        if (r < 0) status = objc_fail(a, "out-of-memory", NULL, 0, "coverage");
    }
    if (status == OBJC_OK && ferror(f)) status = objc_fail(a, "unreadable-reference", NULL, 0, "coverage.tsv: read error");
    if (status == OBJC_OK && !lineno) status = objc_fail(a, "malformed-reference", NULL, 0, "coverage.tsv: empty, not even a header");
    free(line); fclose(f);
    return status;
}

int objc_image_covered(const ObjcAnalysis *a, const char *path) {
    char norm[4096];
    const char *u, *v;
    size_t at, end;
    if (!a->coverage || !path || path[0] != '/' || bundle_path(path + 1, norm, sizeof norm, &at)) return 0;
    for (end = at; end; ) {   /* a unit-excluded unit encloses it: never covered, captured or not */
        char save = norm[end];
        norm[end] = 0;
        v = objc_map_get(a->coverage, norm);
        norm[end] = save;
        if (v) { if (strcmp(v, "covered")) return 0; break; }
        while (end && norm[--end] != '/') ;
    }
    if ((u = objc_map_get(a->unit_images, path + 1)) && (v = objc_map_get(a->coverage, u)) && !strcmp(v, "covered") &&
        !objc_map_get(a->floor_units, u))
        return 1;   /* a unit only the newer SDK has: nothing of it is on the floor to measure */
    return image_of_path(a, path) != NULL;   /* the capture recorded its runtime contribution, none included */
}

/* Appends to *PS each protocol CLS adopts by ROWS, "class\tprotocol". 0, or -1 out of memory. */
static int adopted(char *const *rows, size_t n, const char *cls, char ***ps, size_t *np) {
    size_t i, len = strlen(cls);
    for (i = 0; i < n; i++)
        if (!strncmp(rows[i], cls, len) && rows[i][len] == '\t' && objc_strv_push(ps, np, rows[i] + len + 1)) return -1;
    return 0;
}

/* The protocols reachable from those already in *PS through ROWS, "protocol\tprotocol it inherits", each once. */
static int protocol_closure(char *const *rows, size_t n_rows, char ***ps, size_t *np) {
    size_t j, i, k;
    for (j = 0; j < *np; j++)
        for (i = 0; i < n_rows; i++) {
            const char *r = rows[i], *up;
            size_t n = strcspn(r, "\t");
            if (strlen((*ps)[j]) != n || strncmp(r, (*ps)[j], n)) continue;
            up = r + n + 1;
            for (k = 0; k < *np && strcmp((*ps)[k], up); k++) ;
            if (k == *np && objc_strv_push(ps, np, up)) return -1;
        }
    return 0;
}

int objc_floor_sdk_conforms(const ObjcAnalysis *a, const char *cls, const char *protocol) {
    char **ps = NULL, sup[256], cur[256];
    size_t np = 0, i, depth;
    int hit = 0;
    if (!cls || !protocol || !a->fl_class) return 0;
    snprintf(cur, sizeof cur, "%s", cls);
    for (depth = 0; depth < 64; depth++) {
        const char *c;
        if (adopted(a->fl_conforms, a->n_fl_conforms, cur, &ps, &np)) goto done;
        if (!(c = objc_map_get(a->fl_class, cur))) break;
        snprintf(sup, sizeof sup, "%.*s", (int)strcspn(c, "\t"), c);
        if (!strcmp(sup, "-")) break;
        snprintf(cur, sizeof cur, "%s", sup);
    }
    if (protocol_closure(a->fl_inherits, a->n_fl_inherits, &ps, &np)) goto done;
    for (i = 0; i < np && !hit; i++) hit = !strcmp(ps[i], protocol);
done:
    drop_strv(ps, np);
    return hit;
}

static int declared(const ObjcMap *m, const char *protocol, const char *kind, const char *sel) {
    char key[1024];
    return snprintf(key, sizeof key, "%s\t%s\t%s", protocol, kind, sel) < (int)sizeof key && objc_map_get(m, key) != NULL;
}
int objc_floor_protocol_declares(const ObjcAnalysis *a, const char *protocol, const char *kind, const char *sel) {
    return declared(a->fl_proto_required, protocol, kind, sel) || declared(a->fl_proto_optional, protocol, kind, sel);
}
int objc_floor_protocol_requires(const ObjcAnalysis *a, const char *protocol, const char *kind, const char *sel, char *by, size_t bysz) {
    char **ps = NULL;
    size_t np = 0, i, hit = SIZE_MAX;
    int whole = !objc_strv_push(&ps, &np, protocol) && !protocol_closure(a->fl_inherits, a->n_fl_inherits, &ps, &np);
    for (i = 0; whole && i < np; i++) {
        if (declared(a->fl_proto_optional, ps[i], kind, sel)) whole = 0;
        else if (hit == SIZE_MAX && declared(a->fl_proto_required, ps[i], kind, sel)) hit = i;
    }
    whole = whole && hit != SIZE_MAX && snprintf(by, bysz, "%s", ps[hit]) < (int)bysz;
    drop_strv(ps, np);
    return whole;
}
int objc_newer_protocol_inherits(const ObjcAnalysis *a, const char *protocol, const char *from) {
    char **ps = NULL;
    size_t np = 0, i;
    int hit = 0;
    if (!objc_strv_push(&ps, &np, protocol) && !protocol_closure(a->nw_inherits, a->n_nw_inherits, &ps, &np))
        for (i = 0; i < np && !hit; i++) hit = !strcmp(ps[i], from);
    drop_strv(ps, np);
    return hit;
}

/* Whether CLS itself, or a protocol it adopts, declares KIND SEL publicly: 1, 0 when neither does, or -1 when CLS or a
 * category of it declares it unavailable or, being unavailable, declares it at all, whatever else does. */
static int declares_public(const ObjcAnalysis *a, const char *cls, const char *kind, const char *sel) {
    char key[1024], **ps = NULL;
    size_t np = 0, i;
    int hit = 0;
    if (snprintf(key, sizeof key, "%s\t%s\t%s", cls, kind, sel) < (int)sizeof key) {
        if (objc_map_get(a->pub_unavailable, key)) return -1;
        if (objc_map_get(a->pub_method, key)) return 1;
    }
    if (!adopted(a->pub_conforms, a->n_pub_conforms, cls, &ps, &np) && !protocol_closure(a->pub_inherits, a->n_pub_inherits, &ps, &np))
        for (i = 0; i < np && !hit; i++)
            hit = snprintf(key, sizeof key, "%s\t%s\t%s", ps[i], kind, sel) < (int)sizeof key && objc_map_get(a->pub_proto, key);
    drop_strv(ps, np);
    return hit;
}

int objc_overlay_public(const ObjcAnalysis *a, const char *cls, const char *kind, const char *sel, const char **unavailable) {
    int depth;
    *unavailable = NULL;
    for (depth = 0; cls && depth < OBJC_CHAIN_MAX; depth++) {
        ObjcFloorClass q;
        int is;
        if (objc_floor_class(a, cls, &q) != OBJC_FLOOR_ONE) return 0;
        if ((is = declares_public(a, cls, kind, sel)) < 0) *unavailable = cls;
        if (is) return is > 0;
        cls = q.one->super;
    }
    return 0;
}

int objc_overlay_public_class(const ObjcAnalysis *a, const char *cls) {
    ObjcFloorClass q;
    if (!cls) return 0;
    if (objc_map_get(a->pub_class, cls)) return 1;
    if (objc_floor_class(a, cls, &q) == OBJC_FLOOR_NONE) return 1;
    return q.one && !objc_overlay_of_image(a, q.one->image);
}

int objc_load_declarations(ObjcAnalysis *a) {
    size_t i;
    int rc;
    if (!a->references_dir) return objc_fail(a, "no-references", NULL, 0, "no reference set");
    if ((!a->nw_method && !(a->nw_method = objc_map_create())) || (!a->nw_class && !(a->nw_class = objc_map_create())) ||
        (!a->fl_method && !(a->fl_method = objc_map_create())) || (!a->fl_class && !(a->fl_class = objc_map_create())) ||
        (!a->nw_later_sel && !(a->nw_later_sel = objc_map_create())) || (!a->nw_encoding && !(a->nw_encoding = objc_map_create())) ||
        (!a->nw_proto_encoding && !(a->nw_proto_encoding = objc_map_create())) ||
        (!a->fl_proto_required && !(a->fl_proto_required = objc_map_create())) ||
        (!a->fl_proto_optional && !(a->fl_proto_optional = objc_map_create())) || (!a->coverage && !(a->coverage = objc_map_create())) ||
        (!a->unit_images && !(a->unit_images = objc_map_create())) || (!a->floor_units && !(a->floor_units = objc_map_create())))
        return objc_fail(a, "out-of-memory", NULL, 0, "reference maps");
    if (a->n_overlays && (!(a->pub_method = objc_map_create()) || !(a->pub_unavailable = objc_map_create()) || !(a->pub_class = objc_map_create()) ||
                          !(a->pub_proto = objc_map_create())))
        return objc_fail(a, "out-of-memory", NULL, 0, "overlay");
    if ((rc = load_sdk(a, "newer-sdk.tsv", a->nw_method, a->nw_class))) return rc;
    if ((rc = load_sdk(a, "floor-sdk.tsv", a->fl_method, a->fl_class))) return rc;
    for (i = 0; i < a->n_overlays; i++) if ((rc = load_public(a, &a->overlays[i]))) return rc;
    a->have_sel_result = 1;
    return load_coverage(a);
}

int objc_load_reference_set(ObjcAnalysis *a) {
    int rc;
    if (!a->references_dir) return objc_fail(a, "no-references", NULL, 0, "no reference set");
    if (!(a->rt_class = objc_map_create()) || !(a->rt_method = objc_map_create()) ||
        !(a->rt_witness = objc_map_create()) || !(a->rt_behavior = objc_map_create()) ||
        !(a->rt_image_role = objc_map_create()) || !(a->rt_override = objc_map_create()) ||
        !(a->rt_image_path = objc_map_create()) || !(a->rt_method_shadowed = objc_map_create()))
        return objc_fail(a, "out-of-memory", NULL, 0, "reference maps");
    if (a->n_overlays && (!(a->ov_image = objc_map_create()) || !(a->rt_method_collides = objc_map_create())))
        return objc_fail(a, "out-of-memory", NULL, 0, "overlay");
    if ((rc = load_runtime(a))) return rc;
    if ((rc = objc_load_declarations(a))) return rc;
    return objc_load_gprs_catalogs(a);
}


/* ---- argument registers ----------------------------------------------------------------------
 *
 * spec: the compiled-reader design's "Argument registers" goals. How many SysV x86_64 integer
 * argument registers (rdi, rsi, rdx, rcx, r8, r9) a call may use, so the reader can tell an argument
 * from a register that merely holds something. A count is a bound only when every declaration that
 * could be called is known and classified; anything else is -1, unbounded, the reader's old rule.
 *   - A send: self and _cmd, the _stret entry point's hidden result pointer, and the most parameter
 *     GPRs over every declaration of the selector -- any class, either kind, both signature catalogs
 *     and every method list the analysis read (objc_add_evidence notes each). The receiver is unknown
 *     here, so the maximum is the only sound bound. A selector without a colon has no parameters.
 *   - A C call: the floor function catalog and the hand-written builtin one beside it (the runtime
 *     calls the compiler emits, which no header declares); a count includes a hidden result pointer.
 *   - Every value is range-checked: a total over six is unbounded, never clamped down.
 * The table is a map built as the catalogs load and the reader records methods, merged by maximum
 * with "-" absorbing, so the order of those never matters to the table; a query the reader made before a
 * later declaration was noted is guarded by objc_rely_selector_gprs. */

#define GPR_ARGS 6

/* Replaces present KEY's value in M. 0, or -1 out of memory. */
static int map_replace(ObjcMap *m, const char *key, const char *value) {
    size_t i = map_slot(m, key);
    char *d = strdup(value);
    if (!d) return -1;
    free(m->vals[i]);
    m->vals[i] = d;
    return 0;
}

/* Stores PARAMS (-1 "-") as KEY's value in M when it raises it; "-" stays. 0, or -1 out of memory. */
static int merge_max(ObjcMap **m, const char *key, int params) {
    const char *cur;
    char v[16];
    if (!*m && !(*m = objc_map_create())) return -1;
    if (params > GPR_ARGS) params = -1;
    if (params < 0) snprintf(v, sizeof v, "-"); else snprintf(v, sizeof v, "%d", params);
    if (!(cur = objc_map_get(*m, key))) return objc_map_put(*m, key, v) < 0 ? -1 : 0;
    if (!strcmp(cur, "-") || (params >= 0 && params <= atoi(cur))) return 0;
    return map_replace(*m, key, v);
}

static void recheck_reliance(ObjcAnalysis *a, const char *sel);

/* Remembers that a declaration of SEL takes more than six parameter GPRs (objc_selector_unbounded_why). 0, or -1 out of memory. */
static int note_oversix(ObjcAnalysis *a, const char *sel) {
    if (!a->sel_oversix && !(a->sel_oversix = objc_map_create())) return -1;
    return objc_map_get(a->sel_oversix, sel) || objc_map_put(a->sel_oversix, sel, "1") >= 0 ? 0 : -1;
}

int objc_note_selector_gprs(ObjcAnalysis *a, const char *sel, int params) {
    if ((params > GPR_ARGS && note_oversix(a, sel)) || merge_max(&a->sel_gprs, sel, params))
        return objc_fail(a, "out-of-memory", NULL, 0, "selector registers");
    recheck_reliance(a, sel);
    return OBJC_OK;
}

/* Where a catalogued C function lives, as the install-name prefix of the system library that defines
 * it, from its row's source column. spec: tools/objc-sdk-inventory.c -- a declared function's source is
 * its floor SDK header, "PATH:LINE": usr/include/... is a /usr/lib/ library's (libSystem, libobjc ...),
 * and System/Library/Frameworks/X.framework/... (a sub-framework's too) is X.framework's. A builtin row's
 * source is prose that names the dylib exporting it; one naming /usr/lib/ lives there. Anything else has
 * no home. "" when unknown, or when two rows disagree. */
static int note_home(ObjcMap **m, const char *fn, const char *source, int builtin) {
    char home[512] = "";
    const char *cur;
    if (builtin) { if (strstr(source, " /usr/lib/")) snprintf(home, sizeof home, "/usr/lib/"); }
    else if (!strncmp(source, "usr/", 4)) snprintf(home, sizeof home, "/usr/lib/");
    else if (!strncmp(source, "System/Library/Frameworks/", 26)) {
        const char *e = strstr(source + 26, ".framework/");
        if (e && (size_t)(e - source) + 12 < sizeof home) snprintf(home, sizeof home, "/%.*s", (int)(e - source + 11), source);
    }
    if (!*m && !(*m = objc_map_create())) return -1;
    if (!(cur = objc_map_get(*m, fn))) return objc_map_put(*m, fn, home) < 0 ? -1 : 0;
    return strcmp(cur, home) ? map_replace(*m, fn, "") : 0;
}

/* Reads one catalog under references_dir, or overlay OV's, into the table: a schema-2 signature file (SIGNATURES), or a
 * function catalog; with BUILTIN, the hand-written one, whose names must be new to the table.
 * *loaded says it was there; absent is not an error. */
static int load_gprs_file(ObjcAnalysis *a, const ObjcOverlay *ov, const char *name, int signatures, int builtin, int *loaded) {
    char *line;
    RefFile rf;
    FILE *f;
    size_t lineno = 0;
    int status = OBJC_OK;
    *loaded = 0;
    if (ref_file(a, ov, name, &rf))
        return objc_fail(a, "unreadable-reference", NULL, 0, "path too long");
    if (!(f = fopen(rf.path, "r"))) {
        if (errno == ENOENT && !ov) return OBJC_OK;
        return objc_fail(a, "unreadable-reference", NULL, 0, "%s: %s", ov ? rf.name : rf.path, strerror(errno));
    }
    if (!(line = malloc(LINE_MAX_BYTES))) { fclose(f); return objc_fail(a, "out-of-memory", NULL, 0, "reference"); }
    while (status == OBJC_OK && fgets(line, LINE_MAX_BYTES, f)) {
        char *c[12];
        size_t len = strlen(line);
        int n, gprs;
        lineno++;
        if (!len || line[len - 1] != '\n') { status = objc_fail(a, malformed(ov), NULL, 0, "%s:%zu unterminated", rf.name, lineno); break; }
        line[len - 1] = 0;
        if (lineno == 1) {
            if (strcmp(line, signatures ? "# objc-signatures 2" : "# objc-functions 1"))
                status = objc_fail(a, malformed(ov), NULL, 0, "%s: not its schema", rf.name);
            continue;
        }
        n = split(line, c, 11);
        /* spec: tools/objc-sdk-inventory.c -- signatures: selector column 4, gprs 9, variadic 10;
         * functions: name, gprs, variadic, noreturn, source. */
        if (signatures ? (n != 10 || parse_gprs(c[8], &gprs) || (strcmp(c[9], "0") && strcmp(c[9], "1")) || !c[3][0])
                       : (n != 5 || parse_gprs(c[1], &gprs) || (strcmp(c[2], "0") && strcmp(c[2], "1")) ||
                          (strcmp(c[3], "0") && strcmp(c[3], "1")) || !c[0][0])) {
            status = objc_fail(a, malformed(ov), NULL, 0, "%s:%zu not a %s row", rf.name, lineno, signatures ? "signature" : "function");
            break;
        }
        if ((signatures ? c[9] : c[2])[0] == '1') {
            gprs = -1;
            if (signatures && ((!a->sel_variadic && !(a->sel_variadic = objc_map_create())) ||
                               (!objc_map_get(a->sel_variadic, c[3]) && objc_map_put(a->sel_variadic, c[3], "1") < 0))) {
                status = objc_fail(a, "out-of-memory", NULL, 0, "argument registers");
                break;
            }
        }
        /* spec: scripts/objc-reference-set.sh header -- a builtin row never restates a declared function. */
        if (builtin && objc_map_get(a->fn_gprs, c[0])) {
            status = objc_fail(a, malformed(ov), NULL, 0, "%s:%zu %s is already catalogued", rf.name, lineno, c[0]);
            break;
        }
        if (signatures && gprs > GPR_ARGS && note_oversix(a, c[3])) {
            status = objc_fail(a, "out-of-memory", NULL, 0, "argument registers");
            break;
        }
        if (merge_max(signatures ? &a->sel_gprs : &a->fn_gprs, signatures ? c[3] : c[0], gprs) ||
            (!signatures && note_home(&a->fn_home, c[0], c[4], builtin)))
            status = objc_fail(a, "out-of-memory", NULL, 0, "argument registers");
    }
    if (status == OBJC_OK && ferror(f)) status = objc_fail(a, "unreadable-reference", NULL, 0, "%s: read error", rf.name);
    if (status == OBJC_OK && lineno == 0) status = objc_fail(a, malformed(ov), NULL, 0, "%s: empty, not even a header", rf.name);
    free(line); fclose(f);
    *loaded = status == OBJC_OK;
    return status;
}

int objc_load_gprs_catalogs(ObjcAnalysis *a) {
    size_t i;
    int rc, builtin, loaded;
    if (!a->references_dir) return OBJC_OK;
    if ((rc = load_gprs_file(a, NULL, "floor-signatures.tsv", 1, 0, &a->have_floor_sel_gprs))) return rc;
    if ((rc = load_gprs_file(a, NULL, "newer-signatures.tsv", 1, 0, &a->have_newer_sel_gprs))) return rc;
    if ((rc = load_gprs_file(a, NULL, "floor-functions.tsv", 0, 0, &a->have_fn_gprs))) return rc;
    for (i = 0; i < a->n_overlays; i++)
        if ((rc = load_gprs_file(a, &a->overlays[i], objc_overlay_file[OBJC_OVERLAY_SIGNATURES], 1, 0, &loaded))) return rc;
    /* An absent builtin catalog only leaves its functions uncatalogued, unbounded. */
    return load_gprs_file(a, NULL, "floor-functions-builtin.tsv", 0, 1, &builtin);
}

/* A stored count, or -1 for "-", absent, or out of range. */
static int stored_gprs(const ObjcMap *m, const char *key) {
    const char *v = m ? objc_map_get(m, key) : NULL;
    int n;
    if (!v || !strcmp(v, "-")) return -1;
    n = atoi(v);
    return n >= 0 && n <= GPR_ARGS ? n : -1;
}

int objc_selector_gprs(const ObjcAnalysis *a, const char *sel, int stret) {
    int params, total;
    stret = stret != 0;
    if (!sel) return -1;
    if (!strchr(sel, ':')) return 2 + stret;
    if (!a->have_floor_sel_gprs || !a->have_newer_sel_gprs || (params = stored_gprs(a->sel_gprs, sel)) < 0) return -1;
    total = 2 + stret + params;
    return total <= GPR_ARGS ? total : -1;
}

const char *objc_selector_unbounded_why(const ObjcAnalysis *a, const char *sel) {
    if (!sel || !strchr(sel, ':') || !a->have_floor_sel_gprs || !a->have_newer_sel_gprs || objc_selector_gprs(a, sel, 0) >= 0)
        return NULL;
    if (a->sel_variadic && objc_map_get(a->sel_variadic, sel)) return "variadic";
    if (!a->sel_gprs || !objc_map_get(a->sel_gprs, sel)) return "undeclared";
    if ((a->sel_oversix && objc_map_get(a->sel_oversix, sel)) || stored_gprs(a->sel_gprs, sel) >= 0) return "oversix";
    return "uncounted";
}

int objc_import_gprs(const ObjcAnalysis *a, const char *sym, const char *lib) {
    char name[1024];
    const char *home;
    size_t n;
    if (!sym || sym[0] != '_' || !lib || lib[0] != '/') return -1;
    n = strcspn(sym + 1, "$");
    if (!n || n >= sizeof name) return -1;
    memcpy(name, sym + 1, n); name[n] = 0;
    if (!(home = a->fn_home ? objc_map_get(a->fn_home, name) : NULL) || !*home || strncmp(lib, home, strlen(home))) return -1;
    return objc_function_gprs(a, sym);
}

/* The reader asks objc_selector_gprs while it reads the artifact's code, but a shipped image's methods
 * (main.m "The shipped closure") are noted after that, and one may raise a selector's count. So each
 * send the bound cleared of an entry point is remembered, as the most parameter GPRs the selector may
 * have while that holds; a later declaration over it is cannot-measure at the earliest such send.
 * A sel_relied value: "LIMIT\tREG\tSITE\tSLICE", LIMIT -1 once reported. */
static void recheck_reliance(ObjcAnalysis *a, const char *sel) {
    const char *v = a->sel_relied ? objc_map_get(a->sel_relied, sel) : NULL;
    char reg[8], slice[64];
    unsigned long long site;
    int limit, now;
    if (!v || sscanf(v, "%d\t%7[^\t]\t%llx\t%63[^\n]", &limit, reg, &site, slice) != 4 || limit < 0) return;
    if ((now = stored_gprs(a->sel_gprs, sel)) >= 0 && now <= limit) return;
    objc_fail(a, "indirect-objc-entry", slice, (uint64_t)site,
              "objc entry point in %s is passed as an argument: a declaration of %s read after this send takes more argument registers",
              reg, sel);
    map_replace(a->sel_relied, sel, "-1\t-\t0\t-");
}

int objc_rely_selector_gprs(ObjcAnalysis *a, const char *sel, int stret, int reg_index, const char *reg,
                            const char *slice, uint64_t site) {
    char v[160];
    const char *cur;
    int limit = reg_index - 2 - (stret != 0), have = 0;
    if (!sel || !strchr(sel, ':')) return OBJC_OK;   /* exact by Objective-C semantics, not by the table */
    if (!a->sel_relied && !(a->sel_relied = objc_map_create())) return objc_fail(a, "out-of-memory", NULL, 0, "selector registers");
    cur = objc_map_get(a->sel_relied, sel);
    if (cur && (have = atoi(cur)) >= 0 && have <= limit) return OBJC_OK;
    if (cur && have < 0) return OBJC_OK;
    snprintf(v, sizeof v, "%d\t%s\t%llx\t%s", limit, reg, (unsigned long long)site, slice ? slice : "-");
    if (cur ? map_replace(a->sel_relied, sel, v) : objc_map_put(a->sel_relied, sel, v))
        return objc_fail(a, "out-of-memory", NULL, 0, "selector registers");
    return OBJC_OK;
}

int objc_function_gprs(const ObjcAnalysis *a, const char *sym) {
    char name[1024];
    size_t n;
    /* spec: Mach-O C symbols carry a leading "_"; an asm label appends "$UNIX2003", "$INODE64"... */
    if (!sym || sym[0] != '_' || !a->have_fn_gprs) return -1;
    n = strcspn(sym + 1, "$");
    if (!n || n >= sizeof name) return -1;
    memcpy(name, sym + 1, n); name[n] = 0;
    return stored_gprs(a->fn_gprs, name);
}

/* ---- method type encodings ----
 *
 * spec: the Objective-C runtime's type encodings, as clang writes method_list_t types: the result type,
 * the argument frame size, then each argument's type and frame offset, self ("@") and _cmd (":") first.
 * clang widens only a scalar (an enum encodes as its integer) under 4 bytes to 4 in the frame; a small
 * struct keeps its own size. A C array parameter is passed as a pointer. Parameters classify by the
 * SysV x86_64 ABI: an integer or pointer takes a GPR, float and double none, an aggregate over 16
 * bytes none (memory), and one of 16 bytes or less one GPR per eightbyte that holds any integer or
 * pointer member, its members laid out at their natural alignment. A union, bitfield, long double,
 * complex, vector or anything else unrecognised is -1. Offsets are all or none (objc_encoding_gprs),
 * and a struct or array argument needs them: its layout is otherwise a guess. spec: packed and aligned
 * attributes do not appear in an encoding, so a natural layout is assumed; the offsets catch any
 * change of size, and a same-size relayout only moves members between eightbytes, which can over-count
 * GPRs but never under-count them. */

enum { EB_NONE, EB_SSE, EB_INT };

/* Past any type qualifiers: const, in, inout, out, bycopy, byref, oneway, atomic. */
static const char *skip_qualifiers(const char *p) {
    while (*p && strchr("rnNoORVA", *p)) p++;
    return p;
}

/* Skips one type without classifying it (a pointee, a result). NULL when malformed. */
static const char *skip_type(const char *p, int depth) {
    char open, close;
    int level = 0;
    p = skip_qualifiers(p);
    if (depth > 32 || !*p) return NULL;
    if (*p == '^') return skip_type(p + 1, depth + 1);
    if (*p == '@') {
        p++;
        if (*p == '?') { p++; if (*p == '<') { while (*p && *p != '>') p++; if (!*p) return NULL; p++; } }
        else if (*p == '"') { p = strchr(p + 1, '"'); if (!p) return NULL; p++; }
        return p;
    }
    if (*p == 'b') { p++; while (*p >= '0' && *p <= '9') p++; return p; }
    if (*p != '{' && *p != '(' && *p != '[') return p + 1;
    open = *p; close = open == '{' ? '}' : open == '(' ? ')' : ']';
    for (; *p; p++) {
        if (*p == '"') { if (!(p = strchr(p + 1, '"'))) return NULL; continue; }
        if (*p == open) level++;
        else if (*p == close && !--level) return p + 1;
    }
    return NULL;
}

/* A type's natural alignment: its widest scalar, 8 for a pointer; 0 when malformed. layout() rejects
 * whatever this passes over that it cannot classify. */
static size_t align_of(const char *p, int depth) {
    const char *end = skip_type(p, depth);
    size_t a = 1, w;
    if (!end) return 0;
    while (p && p < end) {
        switch (*p) {
        case '^': case '@': p = skip_type(p, depth + 1); w = 8; break;
        case '"': p = strchr(p + 1, '"'); if (p) p++; continue;
        case '{': case '(': p += strcspn(p, "=}"); continue;
        case 'c': case 'C': case 'B': w = 1; p++; break;
        case 's': case 'S': w = 2; p++; break;
        case 'i': case 'I': case 'l': case 'L': case 'f': w = 4; p++; break;
        case 'q': case 'Q': case 'd': case '*': case '#': case ':': w = 8; p++; break;
        default: p++; continue;   /* digits, closers, qualifiers */
        }
        if (w > a) a = w;
    }
    return p ? a : 0;
}

/* Parses one type at byte offset OFF of the outermost aggregate, marking eightbytes 0 and 1 in EB, and
 * gives its size and alignment. Returns the rest, or NULL when it is not classifiable. */
static const char *layout(const char *p, size_t off, int eb[2], size_t *size, size_t *align, int depth) {
    int cls = EB_INT;
    p = skip_qualifiers(p);
    if (depth > 32) return NULL;
    switch (*p) {
    case 'c': case 'C': case 'B': *size = 1; break;
    case 's': case 'S': *size = 2; break;
    case 'i': case 'I': case 'l': case 'L': *size = 4; break;
    case 'q': case 'Q': *size = 8; break;
    case 'f': *size = 4; cls = EB_SSE; break;
    case 'd': *size = 8; cls = EB_SSE; break;
    case '*': case '#': case ':': *size = 8; break;
    case '@': case '^':
        if (!(p = skip_type(p, depth))) return NULL;
        *size = *align = 8;
        if (off / 8 < 2) eb[off / 8] = EB_INT;
        return p;
    case '[': {
        char *end;
        unsigned long n = strtoul(p + 1, &end, 10), k;
        const char *elem = end, *rest;
        size_t esize, ealign;
        if (end == p + 1 || !n || n > 4096 || !(rest = layout(elem, off, eb, &esize, &ealign, depth + 1))) return NULL;
        for (k = 1; k < n && off + k * esize < 16; k++)
            if (!layout(elem, off + k * esize, eb, &esize, &ealign, depth + 1)) return NULL;
        if (*rest != ']') return NULL;
        *size = n * esize; *align = ealign;
        return rest + 1;
    }
    case '{': {
        size_t at = 0, msize, malign, maxalign = 1;
        p++;
        while (*p && *p != '=' && *p != '}') p++;
        if (*p != '=' || p[1] == '}') return NULL;   /* "{Name}" is incomplete, "{Name=}" empty */
        p++;
        while (*p != '}') {
            if (*p == '"') { if (!(p = strchr(p + 1, '"'))) return NULL; p++; }   /* a member name */
            if (!*p || !(malign = align_of(p, depth + 1))) return NULL;
            at = (at + malign - 1) / malign * malign;
            if (!(p = layout(p, off + at, eb, &msize, &malign, depth + 1))) return NULL;
            at += msize;
            if (malign > maxalign) maxalign = malign;
        }
        *size = (at + maxalign - 1) / maxalign * maxalign; *align = maxalign;
        return p + 1;
    }
    default: return NULL;   /* union, bitfield, long double, complex, vector, '?', 'v' ... */
    }
    *align = *size;
    if (off / 8 < 2 && (eb[off / 8] == EB_NONE || cls == EB_INT)) eb[off / 8] = cls;
    return p + 1;
}

/* One argument: its GPRs; *size the bytes clang's frame gives it; *aggregate whether it is a struct
 * or array. -1 when not classifiable. */
static int param_gprs(const char **pp, size_t *size, int *aggregate) {
    const char *p = skip_qualifiers(*pp);
    int eb[2] = { EB_NONE, EB_NONE }, n = 0, k;
    size_t align;
    *aggregate = *p == '{' || *p == '[';
    if (*p == '[') {   /* a C array parameter is a pointer */
        if (!(*pp = layout(p, 0, eb, size, &align, 0))) return -1;
        *size = 8;
        return 1;
    }
    if (!(*pp = layout(p, 0, eb, size, &align, 0))) return -1;
    if (*size > 16) return 0;   /* MEMORY: on the stack */
    for (k = 0; k < 2; k++) n += eb[k] == EB_INT;
    /* spec: clang's getObjCEncodingTypeSize widens a scalar (an enum encodes as its integer) under 4
     * bytes to 4; a small struct keeps its size (v26@0:8{?=s}16@18, measured with clang 22). */
    if (!*aggregate && *size < 4) *size = 4;
    return n;
}

/* An unsigned decimal at *pp: 1 and *v when present, 0 when absent. */
static int frame_offset(const char **pp, unsigned long *v) {
    char *end;
    if (**pp < '0' || **pp > '9') return 0;
    *v = strtoul(*pp, &end, 10);
    *pp = end;
    return 1;
}

/* Offsets are all or nothing: the frame size and every argument's offset, self's 0 first, each the
 * end of the one before; or none at all. Without them a struct's layout is a guess, so an aggregate
 * argument is -1; scalars, pointers and objects still count. */
int objc_encoding_gprs(const char *types) {
    const char *p = types;
    unsigned long frame = 0, off = 0, end = 0;
    size_t size;
    int offsets, args = 0, total = 0, g, aggregate;
    if (!p || !(p = skip_type(p, 0))) return -1;
    offsets = frame_offset(&p, &frame);
    while (*p) {
        const char *t = skip_qualifiers(p);
        if (args == 0 && *t != '@') return -1;
        if (args == 1 && *t != ':') return -1;
        if ((g = param_gprs(&p, &size, &aggregate)) < 0) return -1;
        if (frame_offset(&p, &off) != offsets) return -1;
        if (offsets) {
            if (off != end) return -1;
            end = off + size;
        } else if (aggregate) return -1;
        if (args++ >= 2) total += g;
    }
    if (args < 2 || (offsets && frame != end)) return -1;
    return total <= GPR_ARGS ? total : -1;
}

/* ---- what a struct-returning send writes ---------------------------------------------------------
 *
 * spec: SysV x86_64 ABI 3.2.3 -- an aggregate over 16 bytes is MEMORY class: the caller passes the
 * result address as a hidden first argument, and objc_msgSend_stret's callee writes the result there.
 * A send's write is bounded only when every declaration and implementation of its selector returns in
 * memory: one returning in registers would take the address as self, the receiver as _cmd, and could
 * write anything. So a->sel_result holds the largest memory result, "-" once any declaration returns
 * otherwise, from both SDKs' method and protocol-method rows, the floor runtime's method rows, and
 * every method list the analysis read. A size is the encoding's natural layout: an over-aligned
 * aggregate's padding is not in its encoding, a stated limit. */

long objc_encoding_memory_result(const char *types) {
    int eb[2] = { EB_NONE, EB_NONE };
    size_t size, align;
    const char *p;
    if (!types) return -1;
    p = skip_qualifiers(types);
    if ((*p != '{' && *p != '[') || !layout(p, 0, eb, &size, &align, 0) || size <= 16) return -1;
    return (long)size;
}

static void recheck_result_reliance(ObjcAnalysis *a, const char *sel);

int objc_note_selector_result(ObjcAnalysis *a, const char *sel, long size) {
    const char *cur;
    char v[32];
    if (!sel) return OBJC_OK;
    if (!a->sel_result && !(a->sel_result = objc_map_create())) goto oom;
    if (size < 0) snprintf(v, sizeof v, "-"); else snprintf(v, sizeof v, "%ld", size);
    if (!(cur = objc_map_get(a->sel_result, sel))) { if (objc_map_put(a->sel_result, sel, v) < 0) goto oom; }
    else if (strcmp(cur, "-") && (size < 0 || size > atol(cur)) && map_replace(a->sel_result, sel, v)) goto oom;
    recheck_result_reliance(a, sel);
    return OBJC_OK;
oom:
    return objc_fail(a, "out-of-memory", NULL, 0, "selector results");
}

long objc_selector_result_bound(const ObjcAnalysis *a, const char *sel) {
    const char *v;
    if (!sel || !a->have_sel_result || !a->sel_result || !(v = objc_map_get(a->sel_result, sel)) || !strcmp(v, "-")) return -1;
    return atol(v);
}

/* As recheck_reliance: a sel_result_relied value is "LIMIT\tSITE\tSLICE", LIMIT -1 once reported. */
static void recheck_result_reliance(ObjcAnalysis *a, const char *sel) {
    const char *v = a->sel_result_relied ? objc_map_get(a->sel_result_relied, sel) : NULL;
    char slice[64];
    unsigned long long site;
    long limit, now;
    if (!v || sscanf(v, "%ld\t%llx\t%63[^\n]", &limit, &site, slice) != 3 || limit < 0) return;
    if ((now = objc_selector_result_bound(a, sel)) >= 0 && now <= limit) return;
    objc_fail(a, "struct-result-unbounded", slice, (uint64_t)site,
              "struct-returning send of %s: a method read after this send returns more, or not in memory", sel);
    map_replace(a->sel_result_relied, sel, "-1\t0\t-");
}

int objc_rely_selector_result(ObjcAnalysis *a, const char *sel, long limit, const char *slice, uint64_t site) {
    char v[160];
    const char *cur;
    long have;
    if (!a->sel_result_relied && !(a->sel_result_relied = objc_map_create())) goto oom;
    if ((cur = objc_map_get(a->sel_result_relied, sel)) && ((have = atol(cur)) < 0 || have <= limit)) return OBJC_OK;
    snprintf(v, sizeof v, "%ld\t%llx\t%s", limit, (unsigned long long)site, slice ? slice : "-");
    if (cur ? map_replace(a->sel_result_relied, sel, v) : objc_map_put(a->sel_result_relied, sel, v) < 0) goto oom;
    return OBJC_OK;
oom:
    return objc_fail(a, "out-of-memory", NULL, 0, "selector results");
}
