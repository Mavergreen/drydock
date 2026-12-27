/* main.c -- the objc-compat analyzer front end: arguments, JSON inputs, the stage pipeline and
 * the schema-1 report. JSON inputs (manifest, cluster witnesses, build evidence) are read strictly
 * through json.c; the report is written by hand so its bytes are canonical on every host. It names no
 * absolute path (the artifact is named relative to the root; references and evidence by hash) and
 * identifies the analyzer by its sources (--analyzer-id), so the same inputs give the same bytes on a
 * Mavericks and an arm64 host.
 *
 *   objc-compat --artifact FILE --root SHIPPED_ROOT --references REF_DIR --report NEW_FILE
 *               [--build-evidence FILE] [--provider-prefix DIR [--source-receipt FILE]] [--mode inventory|strict]
 *               [--exceptions FILE] [--analyzer-id ID] [--source-root DIR] [--crate-sources DIR] [--sdk-root DIR]
 *               [--root-kind tree|volume] [--link-map FILE [--object-dir DIR]...] [--dsym DSYM [--own-source-receipt FILE]] [--overlay DIR]...
 *   objc-compat provider-link-args --prefix DIR --link-map FILE           (scripts/objc-provider-link-args.sh)
 *   objc-compat emit-build-evidence --artifact FILE --prestrip FILE --source-root DIR [--link-map FILE
 *               [--provider-prefix DIR]] --references REF_DIR [--overlay DIR]... --output NEW_FILE
 *               (scripts/objc-build-evidence.sh)
 *   objc-compat resolve --artifact FILE --reviewed FILE --output NEW_FILE [--dsym DSYM]   (resolve_main)
 *   objc-compat refresh --reviewed OLD --lock Cargo.lock --crate-sources DIR ... --output NEW   (refresh_main)
 *   objc-compat overlay-facts --references REF_DIR --image FILE... --output NEW_DIR   (overlay_facts_main)
 *
 * --source-root, --crate-sources and --sdk-root are where schema-2 build evidence's cites resolve;
 * the analyzer hashes every cited file itself (source-hash.c). --dsym names the link-time .dSYM (bundle or its DWARF
 * file), bound to every 64-bit artifact slice by LC_UUID (source-evidence.c objc_dsym_bind).
 * --provider-prefix loads a provider declaration (load_provider_prefix); its build-evidence record
 * and provider.c decide whether it is active. --source-receipt names the provider body's source receipt
 * (tools/objc-source-inventory.c); source-evidence.c maps it into verified provider code only. --own-source-receipt
 * names the receipt of the artifact's own preprocessed units (tools/objc-own-source-inventory.c); own-source.c binds the
 * .dSYM's compile units to it. Every run recomputes the artifact, reference,
 * evidence, declaration and archive hashes; an earlier report, however clean, is never an input.
 *
 * --overlay names a directory of facts (load_overlay) of images that replace the floor's of the same install names, or
 * join them, for this run alone; the report's inputs and limits name it, and build evidence must name the same ones.
 *
 * Exit 0: measured, and in strict mode no blocking finding. 1: strict, and some finding is
 * unsupported, unresolved or spi. 2: misuse -- a missing/unknown/repeated option, an artifact outside
 * the shipped root, or a report destination that already exists in any form (file, symlink,
 * hard link) or whose directory does not. 4: cannot measure -- unreadable or unverifiable
 * inputs, an unsupported reader shape, stale or malformed evidence, a non-system dependency that
 * is not one shipped image inside the root ("The shipped closure" below), malformed UTF-8 anywhere
 * the report would carry it. 4 wins over 1. Strict mode
 * also names each blocking finding on stderr, "objc-compat: blocking: ID VERDICT: PROOF".
 * --exceptions names reviewed objc-api deviation records (the "objc-api scoped deviations" section
 * below): a blocking finding one of them names exactly is marked, reported and no longer blocks.
 *
 * A report is written for 0, 1 and 4 (with complete_within_boundary false and the errors), never
 * for 2 and never in part: it is built in memory, written to a temporary in the destination's
 * directory, flushed to disk and only then hard-linked to the destination name, which fails
 * rather than replace anything that appeared meanwhile. A killed run leaves at most the hidden
 * temporary, never a report. Inputs are bounded: JSON inputs at 16 MiB, the manifest at 1 MiB.
 *
 * Every report whose reference set carries a reviewed R1 witness lists, in accepted_residual_risk,
 * the measured non-implementing floor classes (the R1 amendment: a receiver that R1 closes could be
 * one of them), the reviewed root selectors, per_selector each one's kinds and own measured
 * non-implementing classes (the six, or the strict subset the manifest records for those kinds; a
 * one-kind record gives its selector one entry per kind), and the witness identity -- floor OS, build, arch, the
 * floor-runtime.tsv SHA-256 and the capture tool source -- whether or not R1 closed anything. Next to it,
 * closure_class_roots records the measured fact R1 on receivers of unknown class rests on: how many
 * classes the artifact defines and their roots, run-time class creation sites, dependencies the floor
 * capture did not load, each class or dependency that keeps R1 off, and whether R1 applies. The artifact's
 * uncovered_units lists the images it links that the API map does not cover (classify.c, the coverage gate), or is
 * null when classification never ran. */
#include <CommonCrypto/CommonDigest.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <fnmatch.h>
#include <limits.h>
#include <mach-o/loader.h>
#include <mach-o/nlist.h>
#include <mach-o/stab.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include "report.h"
#include "linkmap.h"
#include "attest.h"
#include "json.h"
#include "refresh.h"
#include "overlay.h"
#include "own-source.h"

#define JSON_MAX (16u << 20)
#define MANIFEST_MAX (1u << 20)

static int usage(const char *why) {
    fprintf(stderr, "objc-compat: %s\nusage: objc-compat --artifact FILE --root SHIPPED_ROOT --references REF_DIR "
                    "--report NEW_FILE [--build-evidence FILE [--source-root DIR] [--crate-sources DIR] [--sdk-root DIR] [--link-map FILE [--object-dir DIR]...]] "
                    "[--provider-prefix DIR [--source-receipt FILE]] [--mode inventory|strict] [--exceptions FILE] [--root-kind tree|volume] [--dsym DSYM [--own-source-receipt FILE]] [--dependency-map FILE] [--overlay DIR]...\n", why);
    return 2;
}

/* ---- JSON input --------------------------------------------------------------------------- */

static json_t *read_json(ObjcAnalysis *a, const char *path, unsigned max, const char *what) {
    return objc_read_json(a, path, max, what);
}

static const char *str(const json_t *d, const char *k) { return objc_jstr(d, k); }
static json_t *arr(const json_t *d, const char *k) { return objc_jarr(d, k); }
static json_t *obj(const json_t *d, const char *k) { return objc_jobj(d, k); }
/* D's member K, present (of any type, null included) or NULL. */
static json_t *member(const json_t *d, const char *k) { return json_is_object(d) ? json_object_get(d, k) : NULL; }
/* D's member K is the string WANT. */
static int is(const json_t *d, const char *k, const char *want) { const char *s = str(d, k); return s && !strcmp(s, want); }
/* A key list for only_keys, only_keys_as and exact_keys: the keys, then how many. */
#define KEYS(...) (const char *const[]){ __VA_ARGS__ }, sizeof((const char *const[]){ __VA_ARGS__ }) / sizeof(const char *)

/* Working sets: strings in the order they were added. */
typedef struct { char **v; size_t n; } Strv;
static int strv_has(const Strv *s, const char *x) {
    size_t i;
    for (i = 0; i < s->n; i++) if (!strcmp(s->v[i], x)) return 1;
    return 0;
}
static int strv_add(Strv *s, const char *x) { return objc_strv_push(&s->v, &s->n, x); }
static void strv_free(Strv *s) {
    size_t i;
    for (i = 0; i < s->n; i++) free(s->v[i]);
    free(s->v);
    s->v = NULL; s->n = 0;
}
/* S's strings joined by SEP, in a new string (NULL when out of memory). */
static char *strv_join(const Strv *s, const char *sep) {
    size_t i, len = 1;
    char *j;
    for (i = 0; i < s->n; i++) len += strlen(s->v[i]) + (i ? strlen(sep) : 0);
    if (!(j = malloc(len))) return NULL;
    *j = 0;
    for (i = 0; i < s->n; i++) { if (i) strcat(j, sep); strcat(j, s->v[i]); }
    return j;
}
static int str_cmp(const void *x, const void *y) { return strcmp(*(char *const *)x, *(char *const *)y); }

/* Only these keys may appear; anything else is a newer or mistaken schema, not ignored. */
static int only_keys_as(ObjcAnalysis *a, const char *code, const json_t *d, const char *where, const char *const *allowed, size_t n) {
    const char *k = objc_jfirst_unknown(d, allowed, n);
    if (k) return objc_fail(a, code, NULL, 0, "%s: unknown key %s", where, k);
    return OBJC_OK;
}
static int only_keys(ObjcAnalysis *a, const json_t *d, const char *where, const char *const *allowed, size_t n) {
    return only_keys_as(a, "malformed-build-evidence", d, where, allowed, n);
}

/* The reference files a run used, in the manifest's order: their names and SHA-256s. */
typedef struct { Strv name, sha256; } RefInputs;

/* Unicode white space and line breaks (Z*, U+0009-U+000D, U+0085, and U+180E, which the 10.9 floor's Unicode
 * still counted as a space): a reviewed exception name holds none of them. */
static int has_space(const char *s) {
    const unsigned char *p = (const unsigned char *)s;
    while (*p) {
        unsigned c = *p, cp, n, i;
        if (c < 0x80) { n = 0; cp = c; }
        else if (c >= 0xC0 && c <= 0xDF) { n = 1; cp = c & 0x1F; }
        else if (c >= 0xE0 && c <= 0xEF) { n = 2; cp = c & 0x0F; }
        else { n = 3; cp = c & 0x07; }
        for (i = 1; i <= n && p[i]; i++) cp = (cp << 6) | (p[i] & 0x3F);
        if ((cp >= 0x09 && cp <= 0x0D) || cp == 0x20 || cp == 0x85 || cp == 0xA0 || cp == 0x1680 || cp == 0x180E ||
            (cp >= 0x2000 && cp <= 0x200A) || cp == 0x2028 || cp == 0x2029 || cp == 0x202F || cp == 0x205F || cp == 0x3000)
            return 1;
        p += i;
    }
    return 0;
}

/* DIR, which errors call LABEL, holds nothing but manifest.json and the LISTED files. */
static int unlisted_file(ObjcAnalysis *a, const char *code, const char *dir, const char *label, const Strv *listed) {
    DIR *dd;
    struct dirent *de;
    char *least = NULL;
    int rc = 0;
    if (!(dd = opendir(dir))) return objc_fail(a, "unreadable-reference", NULL, 0, "%s: cannot list", label);
    while ((de = readdir(dd)))
        if (strcmp(de->d_name, ".") && strcmp(de->d_name, "..") && strcmp(de->d_name, "manifest.json") && !strv_has(listed, de->d_name) &&
            (!least || strcmp(de->d_name, least) < 0)) {
            free(least);
            if (!(least = strdup(de->d_name))) { rc = -1; break; }
        }
    closedir(dd);
    if (rc) return objc_fail(a, "out-of-memory", NULL, 0, "manifest");
    if (least) rc = objc_fail(a, code, NULL, 0, "%s/%s is not in the manifest", label, least);
    free(least);
    return rc;
}

/* The versioned reference set: manifest schema 1, every listed file present (not a symlink) with
 * its SHA-256, nothing unlisted, a captured floor runtime. */
static int manifest_from(ObjcAnalysis *a, const char *dir, char *path, const json_t *m, Strv *listed, RefInputs *ref_inputs, char manifest_sha[65]) {
    const json_t *rt, *files, *f, *r, *e;
    size_t fi, ri;
    int rc;
    static const char *const NEED[] = { "floor-sdk.tsv", "floor-signatures.tsv", "newer-sdk.tsv", "floor-runtime.tsv", "cluster-witnesses.json", "coverage.tsv" };
    if (objc_file_sha256(path, manifest_sha)) return objc_fail(a, "unreadable-reference", NULL, 0, "%s", path);
    if (!objc_jis_int(member(m, "schema"), 1) || !(files = arr(m, "files")))
        return objc_fail(a, "malformed-reference", NULL, 0, "%s: not a schema-1 manifest", path);
    json_array_foreach(files, fi, f) {
        const char *name, *want;
        char fp[PATH_MAX], got[65];
        struct stat st;
        if (!json_is_object(f) || !(name = str(f, "name")) || !(want = str(f, "sha256")) ||
            strchr(name, '/') || *name == '.')
            return objc_fail(a, "malformed-reference", NULL, 0, "%s: bad file entry", path);
        snprintf(fp, sizeof fp, "%s/%s", dir, name);
        if (lstat(fp, &st) != 0 || !S_ISREG(st.st_mode)) return objc_fail(a, "unreadable-reference", NULL, 0, "%s missing or not a regular file", fp);
        if (objc_file_sha256(fp, got) || strcmp(got, want)) return objc_fail(a, "reference-hash-mismatch", NULL, 0, "%s does not match the manifest", fp);
        if (strv_add(listed, name) || strv_add(&ref_inputs->name, name) || strv_add(&ref_inputs->sha256, want))
            return objc_fail(a, "out-of-memory", NULL, 0, "manifest");
    }
    if ((rc = unlisted_file(a, "malformed-reference", dir, dir, listed))) return rc;
    for (fi = 0; fi < sizeof NEED / sizeof *NEED; fi++)
        if (!strv_has(listed, NEED[fi])) return objc_fail(a, "incomplete-reference", NULL, 0, "%s lacks %s", dir, NEED[fi]);
    if (!is(m, "runtime_status", "captured") || !(rt = obj(m, "runtime")))
        return objc_fail(a, "incomplete-reference", NULL, 0, "%s: the floor runtime is not captured", dir);
    if (objc_set_string(&a->runtime_os, str(rt, "os")) || objc_set_string(&a->runtime_build, str(rt, "build")) ||
        objc_set_string(&a->runtime_arch, str(rt, "arch")))
        return objc_fail(a, "out-of-memory", NULL, 0, "manifest");
    json_array_foreach(arr(rt, "root_selectors"), ri, r)
        if (!json_is_string(r) || objc_strv_push(&a->manifest_roots, &a->n_manifest_roots, json_string_value(r)))
            return objc_fail(a, "malformed-reference", NULL, 0, "manifest root_selectors");
    /* The R1 amendment's reviewed residual risk; reference.c holds the witness to it exactly. */
    if ((a->have_manifest_exceptions = arr(rt, "root_exceptions") != NULL))
        json_array_foreach(arr(rt, "root_exceptions"), ri, r)
            if (!json_is_string(r) || objc_strv_push(&a->manifest_exceptions, &a->n_manifest_exceptions, json_string_value(r)))
                return objc_fail(a, "malformed-reference", NULL, 0, "manifest root_exceptions");
    /* The R1 selector set's per-selector records: a selector whose measured exception set is a strict
     * subset of root_exceptions, its reviewed kinds and that set; reference.c holds each kind to it. */
    if ((a->have_manifest_subsets = arr(rt, "root_subset_exceptions") != NULL))
        json_array_foreach(arr(rt, "root_subset_exceptions"), ri, e) {
            const char *sel = json_is_object(e) && json_object_size(e) == 3 ? str(e, "selector") : NULL;
            const json_t *kinds = sel ? arr(e, "kinds") : NULL, *exc = kinds ? arr(e, "exceptions") : NULL, *x;
            char k[3] = "";
            Strv row = { NULL, 0 };
            char *joined;
            size_t xi, kl = 0;
            int rc;
            if (!exc || strchr(sel, '\t'))
                return objc_fail(a, "malformed-reference", NULL, 0, "manifest root_subset_exceptions");
            json_array_foreach(kinds, xi, x)
                if (!json_is_string(x)) return objc_fail(a, "malformed-reference", NULL, 0, "manifest root_subset_exceptions kinds");
                else if (kl + strlen(json_string_value(x)) < sizeof k) { strcpy(k + kl, json_string_value(x)); kl += strlen(json_string_value(x)); }
                else kl = sizeof k;
            if (kl == sizeof k || (strcmp(k, "+-") && strcmp(k, "+") && strcmp(k, "-")))
                return objc_fail(a, "malformed-reference", NULL, 0, "manifest root_subset_exceptions kinds for %s", sel);
            json_array_foreach(exc, xi, x)
                if (!json_is_string(x) || !*json_string_value(x) || has_space(json_string_value(x))) {
                    strv_free(&row);
                    return objc_fail(a, "malformed-reference", NULL, 0, "manifest root_subset_exceptions for %s", sel);
                } else if (strv_add(&row, json_string_value(x))) { strv_free(&row); return objc_fail(a, "out-of-memory", NULL, 0, "manifest"); }
            joined = strv_join(&row, " ");
            strv_free(&row);
            if (!joined) return objc_fail(a, "out-of-memory", NULL, 0, "manifest");
            {
                char *line = malloc(strlen(sel) + strlen(k) + strlen(joined) + 3);
                rc = !line;
                if (line) { sprintf(line, "%s\t%s\t%s", sel, k, joined); rc = objc_strv_push(&a->manifest_subsets, &a->n_manifest_subsets, line); }
                free(line);
            }
            free(joined);
            if (rc) return objc_fail(a, "out-of-memory", NULL, 0, "manifest");
        }
    if (str(rt, "tool_source_sha256") && objc_set_string(&a->runtime_tool_sha256, str(rt, "tool_source_sha256")))
        return objc_fail(a, "out-of-memory", NULL, 0, "manifest");
    if (str(obj(m, "floor_sdk"), "header_tree_sha256") &&
        objc_set_string(&a->floor_sdk_header_tree_sha256, str(obj(m, "floor_sdk"), "header_tree_sha256")))
        return objc_fail(a, "out-of-memory", NULL, 0, "manifest");
    snprintf(path, PATH_MAX, "%s/floor-sdk.tsv", dir);
    if (objc_set_string(&a->facts_path, path)) return OBJC_CANNOT_MEASURE;
    snprintf(path, PATH_MAX, "%s/floor-signatures.tsv", dir);
    if (objc_set_string(&a->signatures_path, path) || objc_set_string(&a->references_dir, dir)) return OBJC_CANNOT_MEASURE;
    return OBJC_OK;
}
static int load_manifest(ObjcAnalysis *a, const char *dir, RefInputs *ref_inputs, char manifest_sha[65]) {
    char path[PATH_MAX];
    json_t *m;
    Strv listed = { NULL, 0 };
    int rc;
    snprintf(path, sizeof path, "%s/manifest.json", dir);
    if (!(m = read_json(a, path, MANIFEST_MAX, "manifest"))) return OBJC_CANNOT_MEASURE;
    rc = manifest_from(a, dir, path, m, &listed, ref_inputs, manifest_sha);
    strv_free(&listed);
    json_decref(m);
    return rc;
}

static int clusters_from(ObjcAnalysis *a, const char *path, const json_t *c) {
    const json_t *p;
    size_t pi;
    if (!objc_jis_int(member(c, "schema"), 1) || !arr(c, "probes")) return objc_fail(a, "malformed-reference", NULL, 0, "%s: not schema 1", path);
    json_array_foreach(arr(c, "probes"), pi, p) {
        ObjcClusterProbe q;
        char *chain[64], *below[4096], *owner[4096];
        const json_t *steps, *x;
        Strv words = { NULL, 0 };
        size_t i = 0, xi;
        int rc;
        memset(&q, 0, sizeof q);
        if (!json_is_object(p) || !str(p, "id") || !str(p, "class") || !str(p, "concrete") ||
            !(steps = arr(p, "construction")) || !arr(p, "chain") || !arr(p, "below"))
            return objc_fail(a, "malformed-reference", NULL, 0, "%s: bad probe", path);
        q.id = (char *)str(p, "id"); q.cls = (char *)str(p, "class"); q.concrete = (char *)str(p, "concrete");
        /* A step that is not a string can never make the construction "+alloc", the one classify.c matches. */
        json_array_foreach(steps, xi, x)
            if (strv_add(&words, json_is_string(x) ? json_string_value(x) : "?")) { strv_free(&words); return objc_fail(a, "out-of-memory", NULL, 0, "probe"); }
        q.construction = strv_join(&words, " ");
        strv_free(&words);
        if (!q.construction) return objc_fail(a, "out-of-memory", NULL, 0, "probe");
        json_array_foreach(arr(p, "chain"), xi, x) {
            if (i == 64 || !json_is_string(x)) { free(q.construction); return objc_fail(a, "malformed-reference", NULL, 0, "%s: chain", path); }
            chain[i++] = (char *)json_string_value(x);
        }
        q.chain = chain; q.nchain = i; i = 0;
        json_array_foreach(arr(p, "below"), xi, x) {
            if (i == 4096 || !json_is_object(x) || !str(x, "selector") || !str(x, "owner")) { free(q.construction); return objc_fail(a, "malformed-reference", NULL, 0, "%s: below", path); }
            owner[i] = (char *)str(x, "owner");
            below[i++] = (char *)str(x, "selector");
        }
        q.below = below; q.below_owner = owner; q.nbelow = i;
        rc = objc_add_probe(a, &q);
        free(q.construction);
        if (rc) return rc;
    }
    return OBJC_OK;
}
static int load_clusters(ObjcAnalysis *a, const char *dir) {
    char path[PATH_MAX];
    json_t *c;
    int rc;
    snprintf(path, sizeof path, "%s/cluster-witnesses.json", dir);
    if (!(c = read_json(a, path, JSON_MAX, "cluster witnesses"))) return OBJC_CANNOT_MEASURE;
    rc = clusters_from(a, path, c);
    json_decref(c);
    return rc;
}

#define S(d, k) str(d, k)
static int load_evidence_providers(ObjcAnalysis *a, const json_t *list);
static int hex64(const char *s);
static int exact_keys(const json_t *d, const char *const *keys, size_t n);

/* ---- build evidence schema 2: the parts schema 1 lacks (source-evidence.c header) -------------- */
#define MBE "malformed-build-evidence"
static int json_count(const json_t *x, uint64_t *out) { return objc_jcount(x, out); }
static int has_text(const json_t *d, const char *k) { const char *s = str(d, k); return s && *s; }
static int string_or_absent(const json_t *d, const char *k) { return !member(d, k) || str(d, k); }
/* tree:PATH, crate:NAME-VERSION/PATH or sdk:PATH. */
static int cite_form(const char *c) {
    const char *p, *slash, *dash;
    if (!strncmp(c, "tree:", 5)) p = c + 5;
    else if (!strncmp(c, "sdk:", 4)) p = c + 4;
    else if (!strncmp(c, "crate:", 6)) {
        c += 6;
        if (!(slash = strchr(c, '/'))) return 0;
        for (dash = c + 1; dash < slash && !(dash[-1] == '-' && *dash >= '0' && *dash <= '9'); dash++) ;
        if (dash - c < 2 || dash == slash) return 0;
        p = slash + 1;
    } else return 0;
    return *p && *p != '/';
}
static int parse_cites(ObjcAnalysis *a, const json_t *c, const char *where, ObjcCite **out, size_t *n) {
    const json_t *l = arr(c, "sources"), *e;
    size_t ei;
    if (!json_array_size(l)) return objc_fail(a, MBE, NULL, 0, "%s: sources is missing or empty", where);
    json_array_foreach(l, ei, e) {
        ObjcCite *v;
        if (!exact_keys(e, KEYS("cite", "sha256")) || !has_text(e, "cite") || !hex64(S(e, "sha256")))
            return objc_fail(a, MBE, NULL, 0, "%s: a source is not exactly {cite, sha256} with a SHA-256", where);
        if (!cite_form(S(e, "cite")))
            return objc_fail(a, MBE, NULL, 0, "%s: citation %s is not tree:PATH, crate:NAME-VERSION/PATH or sdk:PATH", where, S(e, "cite"));
        if (!(v = realloc(*out, (*n + 1) * sizeof *v))) return objc_fail(a, "out-of-memory", NULL, 0, "sources");
        *out = v; v = &v[(*n)++]; memset(v, 0, sizeof *v);
        if (objc_set_string(&v->cite, S(e, "cite")) || objc_set_string(&v->sha256, S(e, "sha256")))
            return objc_fail(a, "out-of-memory", NULL, 0, "sources");
    }
    return OBJC_OK;
}
/* A resolved function: `symbol`, or `symbols` for the copies of one generic instance; neither until resolved. */
static int parse_symbols(ObjcAnalysis *a, const json_t *c, const char *where, char **symbol, char ***symbols, size_t *n) {
    const json_t *one = member(c, "symbol"), *many = member(c, "symbols"), *x;
    size_t xi;
    if (one && many) return objc_fail(a, MBE, NULL, 0, "%s: symbol and symbols are exclusive", where);
    if (one && (!has_text(c, "symbol") || objc_set_string(symbol, S(c, "symbol"))))
        return objc_fail(a, MBE, NULL, 0, "%s: symbol is not a non-empty string", where);
    if (many && !json_array_size(arr(c, "symbols"))) return objc_fail(a, MBE, NULL, 0, "%s: symbols is not a non-empty list", where);
    json_array_foreach(many ? arr(c, "symbols") : NULL, xi, x)
        if (!json_is_string(x) || !*json_string_value(x) || objc_strv_push(symbols, n, json_string_value(x)))
            return objc_fail(a, MBE, NULL, 0, "%s: symbols is not a list of non-empty strings", where);
    return OBJC_OK;
}
/* resolve --dsym's record of a row's inlined copies, each chain ending at the row's path. */
static int parse_inlined(ObjcAnalysis *a, const json_t *c, const char *where, const char *path, ObjcInlinedPath **out, size_t *n) {
    const json_t *e, *x;
    size_t ei, xi;
    if (!member(c, "inlined_path")) return OBJC_OK;
    if (!json_array_size(arr(c, "inlined_path"))) return objc_fail(a, MBE, NULL, 0, "%s: inlined_path is not a non-empty list", where);
    json_array_foreach(arr(c, "inlined_path"), ei, e) {
        ObjcInlinedPath *v;
        if (!exact_keys(e, KEYS("symbol", "chain")) || !has_text(e, "symbol") || json_array_size(arr(e, "chain")) < 2)
            return objc_fail(a, MBE, NULL, 0, "%s: an inlined_path entry is not exactly {symbol, chain} with two or more paths", where);
        if (!(v = realloc(*out, (*n + 1) * sizeof *v))) return objc_fail(a, "out-of-memory", NULL, 0, "inlined_path");
        *out = v; v = &v[(*n)++]; memset(v, 0, sizeof *v);
        if (objc_set_string(&v->symbol, S(e, "symbol"))) return objc_fail(a, "out-of-memory", NULL, 0, "inlined_path");
        json_array_foreach(arr(e, "chain"), xi, x)
            if (!json_is_string(x) || !*json_string_value(x) || objc_strv_push(&v->chain, &v->nchain, json_string_value(x)))
                return objc_fail(a, MBE, NULL, 0, "%s: an inlined_path chain is not a list of non-empty strings", where);
        if (strcmp(v->chain[v->nchain - 1], path))
            return objc_fail(a, MBE, NULL, 0, "%s: an inlined_path chain ends at %s, not the record's path %s", where,
                             v->chain[v->nchain - 1], path);
    }
    return OBJC_OK;
}
static int parse_guard2(ObjcAnalysis *a, const json_t *c, size_t i, ObjcGuardRecord *g) {
    const json_t *pv = obj(c, "provenance"), *rv = obj(c, "review");
    const json_t *cv = arr(c, "covers"), *e;
    size_t ei;
    char where[256];
    if (has_text(c, "id")) snprintf(where, sizeof where, "guard %.200s", S(c, "id"));
    else snprintf(where, sizeof where, "guard #%zu", i + 1);
    if (only_keys(a, c, where, KEYS("id", "path", "symbol", "symbols", "inlined_path", "selector", "guard", "fallback", "sources", "covers", "provenance", "review")) ||
        (pv && only_keys(a, pv, where, KEYS("revision", "patches_sha256", "features"))) ||
        (rv && only_keys(a, rv, where, KEYS("status", "reviewer", "reason"))))
        return OBJC_CANNOT_MEASURE;
    if (!has_text(c, "id") || !has_text(c, "path") || !has_text(c, "selector") || !has_text(c, "guard") || !has_text(c, "fallback"))
        return objc_fail(a, MBE, NULL, 0, "%s: id, path, selector, guard or fallback is missing", where);
    if (!pv || !str(pv, "revision") || !str(pv, "patches_sha256") || !str(pv, "features"))
        return objc_fail(a, MBE, NULL, 0, "%s: provenance is not {revision, patches_sha256, features}", where);
    if (!rv || !has_text(rv, "status") || !string_or_absent(rv, "reviewer") || !string_or_absent(rv, "reason"))
        return objc_fail(a, MBE, NULL, 0, "%s: review has no status", where);
    if (!json_array_size(cv)) return objc_fail(a, MBE, NULL, 0, "%s: covers is missing or empty", where);
    if (objc_set_string(&g->id, S(c, "id")) || objc_set_string(&g->path, S(c, "path")) ||
        objc_set_string(&g->selector, S(c, "selector")) || objc_set_string(&g->guard_selector, S(c, "guard")) ||
        objc_set_string(&g->fallback, S(c, "fallback")) || objc_set_string(&g->source_revision, S(pv, "revision")) ||
        objc_set_string(&g->patches_sha256, S(pv, "patches_sha256")) || objc_set_string(&g->features, S(pv, "features")) ||
        objc_set_string(&g->review_status, S(rv, "status")) || objc_set_string(&g->reviewer, S(rv, "reviewer")) ||
        objc_set_string(&g->review_reason, S(rv, "reason")))
        return objc_fail(a, "out-of-memory", NULL, 0, "guard");
    if (parse_symbols(a, c, where, &g->symbol, &g->symbols, &g->nsymbols) || parse_cites(a, c, where, &g->sources, &g->nsources) ||
        parse_inlined(a, c, where, g->path, &g->inlined, &g->ninlined))
        return OBJC_CANNOT_MEASURE;
    json_array_foreach(cv, ei, e) {
        ObjcCover *v;
        uint64_t count;
        if (!exact_keys(e, KEYS("selector", "count")) || !has_text(e, "selector") || !json_count(member(e, "count"), &count))
            return objc_fail(a, MBE, NULL, 0, "%s: a cover is not exactly {selector, count} with a positive count", where);
        if (!(v = realloc(g->covers, (g->ncovers + 1) * sizeof *v))) return objc_fail(a, "out-of-memory", NULL, 0, "covers");
        g->covers = v; v = &v[g->ncovers++]; memset(v, 0, sizeof *v);
        v->count = count;
        if (objc_set_string(&v->selector, S(e, "selector"))) return objc_fail(a, "out-of-memory", NULL, 0, "covers");
    }
    return OBJC_OK;
}
static int parse_position2(ObjcAnalysis *a, const json_t *c, size_t i, ObjcPositionEvidence *g) {
    const json_t *pos = obj(c, "position"), *s;
    size_t si;
    char where[256];
    if (has_text(c, "id")) snprintf(where, sizeof where, "position evidence %.200s", S(c, "id"));
    else snprintf(where, sizeof where, "position evidence #%zu", i + 1);
    if (only_keys(a, c, where, KEYS("id", "path", "symbol", "symbols", "inlined_path", "selectors", "kind", "class", "position", "sources", "note")) ||
        (pos && only_keys(a, pos, where, KEYS("form", "selector", "rust_type", "field"))))
        return OBJC_CANNOT_MEASURE;
    if (!has_text(c, "id") || !has_text(c, "path") || !has_text(c, "kind") || !has_text(c, "class") || !pos ||
        !json_array_size(arr(c, "selectors")) || !string_or_absent(c, "note"))
        return objc_fail(a, MBE, NULL, 0, "%s: id, path, selectors, kind, class or position is missing", where);
    if (objc_set_string(&g->id, S(c, "id")) || objc_set_string(&g->path, S(c, "path")) ||
        objc_set_string(&g->kind, S(c, "kind")) || objc_set_string(&g->cls, S(c, "class")) ||
        objc_set_string(&g->note, S(c, "note")) ||
        objc_set_string(&g->form, S(pos, "form")) || objc_set_string(&g->position_selector, S(pos, "selector")) ||
        objc_set_string(&g->rust_type, S(pos, "rust_type")) || objc_set_string(&g->field, S(pos, "field")))
        return objc_fail(a, "out-of-memory", NULL, 0, "position evidence");
    json_array_foreach(arr(c, "selectors"), si, s)
        if (!json_is_string(s) || objc_strv_push(&g->selectors, &g->nselectors, json_string_value(s)))
            return objc_fail(a, MBE, NULL, 0, "%s: selectors", where);
    if (parse_symbols(a, c, where, &g->symbol, &g->symbols, &g->nsymbols) || parse_cites(a, c, where, &g->sources, &g->nsources) ||
        parse_inlined(a, c, where, g->path, &g->inlined, &g->ninlined))
        return OBJC_CANNOT_MEASURE;
    return OBJC_OK;
}

static int parse_type2(ObjcAnalysis *a, const json_t *c, size_t i, ObjcTypeEvidence *g) {
    const json_t *s;
    size_t si;
    char where[256];
    if (has_text(c, "id")) snprintf(where, sizeof where, "type evidence %.200s", S(c, "id"));
    else snprintf(where, sizeof where, "type evidence #%zu", i + 1);
    if (only_keys(a, c, where, KEYS("id", "path", "symbol", "symbols", "inlined_path", "rust_type", "position", "kind", "selectors", "sources", "note")))
        return OBJC_CANNOT_MEASURE;
    if (!has_text(c, "id") || !has_text(c, "path") || !has_text(c, "rust_type") || !has_text(c, "position") ||
        !has_text(c, "kind") || !json_array_size(arr(c, "selectors")) || !string_or_absent(c, "note"))
        return objc_fail(a, MBE, NULL, 0, "%s: id, path, rust_type, position, kind or selectors is missing", where);
    if (objc_set_string(&g->id, S(c, "id")) || objc_set_string(&g->path, S(c, "path")) ||
        objc_set_string(&g->rust_type, S(c, "rust_type")) || objc_set_string(&g->position, S(c, "position")) ||
        objc_set_string(&g->kind, S(c, "kind")) || objc_set_string(&g->note, S(c, "note")))
        return objc_fail(a, "out-of-memory", NULL, 0, "type evidence");
    json_array_foreach(arr(c, "selectors"), si, s)
        if (!json_is_string(s) || !*json_string_value(s) || objc_strv_push(&g->selectors, &g->nselectors, json_string_value(s)))
            return objc_fail(a, MBE, NULL, 0, "%s: selectors", where);
    if (parse_symbols(a, c, where, &g->symbol, &g->symbols, &g->nsymbols) || parse_cites(a, c, where, &g->sources, &g->nsources) ||
        parse_inlined(a, c, where, g->path, &g->inlined, &g->ninlined))
        return OBJC_CANNOT_MEASURE;
    return OBJC_OK;
}

/* The evidence's overlays, none when the key is absent, are exactly the run's --overlay set, by name and manifest. */
static int evidence_overlays(ObjcAnalysis *a, const char *path, const json_t *b) {
    const json_t *l = member(b, "overlays"), *e;
    size_t ei;
    if (l && !json_is_array(l)) return objc_fail(a, MBE, NULL, 0, "%s: overlays is not a list", path);
    json_array_foreach(l, ei, e)
        if (!exact_keys(e, KEYS("name", "manifest_sha256")) || !has_text(e, "name") || !hex64(S(e, "manifest_sha256")) ||
            (ei && strcmp(S(json_array_get(l, ei - 1), "name"), S(e, "name")) >= 0))
            return objc_fail(a, MBE, NULL, 0, "%s: overlays is not a list of {name, manifest_sha256}, each name once, sorted", path);
    json_array_foreach(l, ei, e)
        if (ei >= a->n_overlays || strcmp(S(e, "name"), a->overlays[ei].name) || strcmp(S(e, "manifest_sha256"), a->overlays[ei].manifest_sha256))
            return objc_fail(a, "stale-build-evidence", NULL, 0, "%s was made with overlay %s (manifest %s), which is not the --overlay in use",
                             path, S(e, "name"), S(e, "manifest_sha256"));
    if (json_array_size(l) < a->n_overlays)
        return objc_fail(a, "stale-build-evidence", NULL, 0, "%s was made without overlay %s", path, a->overlays[json_array_size(l)].name);
    return OBJC_OK;
}

/* Build evidence, schema 1 or 2: hand-reviewed (binding receipt, R2, guards) or written by
 * scripts/objc-build-evidence.sh (prestrip, link map, references, providers), or both. A recorded
 * reference manifest must be the one in use; provider records attach to --provider-prefix's
 * declarations (load them first). */
static int build_evidence_from(ObjcAnalysis *a, const char *path, const char *manifest_sha, const json_t *b) {
    const json_t *art, *src, *refs, *c, *s;
    size_t i, ci, si;
    uint64_t schema = 0;
    int two;
    if (only_keys(a, b, "build evidence", KEYS("schema", "kind", "artifact", "source", "crates", "type_map", "type_evidence", "position_evidence", "binding_receipt", "guards", "prestrip", "link_map", "references", "providers", "overlays")))
        return OBJC_CANNOT_MEASURE;
    two = json_count(member(b, "schema"), &schema) && schema == 2;
    if ((!two && !objc_jis_int(member(b, "schema"), 1)) || !is(b, "kind", "objc-build-evidence") ||
        !(art = obj(b, "artifact")) || !str(art, "sha256") || !(src = obj(b, "source")))
        return objc_fail(a, "malformed-build-evidence", NULL, 0, "%s: not schema-1 or schema-2 objc build evidence", path);
    if (two && (only_keys(a, src, "build evidence source", KEYS("tree_sha256", "revision", "patches_sha256", "features")) ||
                !string_or_absent(src, "revision") || !string_or_absent(src, "patches_sha256") || !string_or_absent(src, "features")))
        return a->n_errors ? OBJC_CANNOT_MEASURE : objc_fail(a, MBE, NULL, 0, "%s: source provenance is not strings", path);
    if (two && (!hex64(S(src, "tree_sha256")) || objc_set_string(&a->be_tree_sha256, S(src, "tree_sha256"))))
        return objc_fail(a, MBE, NULL, 0, "%s: source.tree_sha256 is not a SHA-256", path);
    a->be_schema = two ? 2 : 1;
    a->have_build_evidence = 1;
    if ((refs = obj(b, "references")) && (!S(refs, "manifest_sha256") || strcmp(S(refs, "manifest_sha256"), manifest_sha)))
        return objc_fail(a, "stale-build-evidence", NULL, 0, "%s was made against reference manifest %s, not %s", path,
                         S(refs, "manifest_sha256") ? S(refs, "manifest_sha256") : "(none)", manifest_sha);
    if (evidence_overlays(a, path, b)) return OBJC_CANNOT_MEASURE;
    if (obj(b, "link_map") && hex64(S(obj(b, "link_map"), "sha256")) &&
        objc_set_string(&a->be_link_map_sha256, S(obj(b, "link_map"), "sha256")))
        return objc_fail(a, "out-of-memory", NULL, 0, "evidence");
    if (member(b, "providers") && (!arr(b, "providers") || load_evidence_providers(a, arr(b, "providers"))))
        return a->n_errors ? OBJC_CANNOT_MEASURE : objc_fail(a, "malformed-build-evidence", NULL, 0, "%s: providers is not a list", path);
    if (objc_set_string(&a->be_artifact_sha256, S(art, "sha256")) || objc_set_string(&a->be_source_revision, S(src, "revision")) ||
        objc_set_string(&a->be_patches_sha256, S(src, "patches_sha256")) || objc_set_string(&a->be_features, S(src, "features")))
        return objc_fail(a, "out-of-memory", NULL, 0, "evidence");
    i = 0;
    json_array_foreach(arr(b, "crates"), ci, c) {
        ObjcCrate *g;
        if (!json_is_object(c) || !(g = realloc(a->crates, (a->n_crates + 1) * sizeof *g)))
            return objc_fail(a, "malformed-build-evidence", NULL, 0, "crate %zu", i + 1);
        a->crates = g;
        if (two && (only_keys(a, c, "crate", KEYS("name", "version", "checksum", "disambiguator")) ||
                    !has_text(c, "name") || !has_text(c, "version") || (member(c, "checksum") && !has_text(c, "checksum")) ||
                    !string_or_absent(c, "disambiguator")))
            return a->n_errors ? OBJC_CANNOT_MEASURE : objc_fail(a, MBE, NULL, 0, "crate %zu lacks name or version, or has an empty checksum", i + 1);
        memset(&g[a->n_crates], 0, sizeof *g); g = &g[a->n_crates++];
        if (objc_set_string(&g->name, S(c, "name")) || objc_set_string(&g->version, S(c, "version")) ||
            objc_set_string(&g->checksum, S(c, "checksum")) || objc_set_string(&g->disambiguator, S(c, "disambiguator")))
            return objc_fail(a, "out-of-memory", NULL, 0, "crate");
        i++;
    }
    json_array_foreach(arr(b, "type_map"), ci, c) {
        ObjcTypeMap *g;
        if (!json_is_object(c) || !(g = realloc(a->typemap, (a->n_typemap + 1) * sizeof *g)))
            return objc_fail(a, "malformed-build-evidence", NULL, 0, "type map");
        a->typemap = g; memset(&g[a->n_typemap], 0, sizeof *g); g = &g[a->n_typemap++];
        if (objc_set_string(&g->rust_type, S(c, "rust_type")) || objc_set_string(&g->cls, S(c, "class")) ||
            objc_set_string(&g->source, S(c, "source")))
            return objc_fail(a, "out-of-memory", NULL, 0, "type map");
    }
    json_array_foreach(arr(b, "type_evidence"), ci, c) {
        ObjcTypeEvidence *g;
        if (!json_is_object(c) || !(g = realloc(a->types, (a->n_types + 1) * sizeof *g)))
            return objc_fail(a, "malformed-build-evidence", NULL, 0, "type evidence");
        a->types = g; memset(&g[a->n_types], 0, sizeof *g); g = &g[a->n_types++];
        if (two) {
            if (parse_type2(a, c, a->n_types - 1, g)) return OBJC_CANNOT_MEASURE;
            continue;
        }
        if (objc_set_string(&g->id, S(c, "id")) || objc_set_string(&g->symbol, S(c, "symbol")) ||
            objc_set_string(&g->rust_type, S(c, "rust_type")) || objc_set_string(&g->position, S(c, "position")) ||
            objc_set_string(&g->kind, S(c, "kind")) || objc_set_string(&g->source, S(c, "source")))
            return objc_fail(a, "out-of-memory", NULL, 0, "type evidence");
        json_array_foreach(arr(c, "selectors"), si, s)
            if (!json_is_string(s) || objc_strv_push(&g->selectors, &g->nselectors, json_string_value(s)))
                return objc_fail(a, "malformed-build-evidence", NULL, 0, "type evidence selectors");
    }
    json_array_foreach(arr(b, "position_evidence"), ci, c) {
        ObjcPositionEvidence *g;
        const json_t *pos;
        if (!json_is_object(c) || !(g = realloc(a->positions, (a->n_positions + 1) * sizeof *g)))
            return objc_fail(a, "malformed-build-evidence", NULL, 0, "position evidence");
        a->positions = g; memset(&g[a->n_positions], 0, sizeof *g); g = &g[a->n_positions++];
        if (two) {
            if (parse_position2(a, c, a->n_positions - 1, g)) return OBJC_CANNOT_MEASURE;
            continue;
        }
        pos = obj(c, "position");
        if (objc_set_string(&g->id, S(c, "id")) || objc_set_string(&g->symbol, S(c, "symbol")) ||
            objc_set_string(&g->kind, S(c, "kind")) || objc_set_string(&g->cls, S(c, "class")) ||
            objc_set_string(&g->source, S(c, "source")) ||
            (pos && (objc_set_string(&g->form, S(pos, "form")) || objc_set_string(&g->position_selector, S(pos, "selector")) ||
                     objc_set_string(&g->rust_type, S(pos, "rust_type")) || objc_set_string(&g->field, S(pos, "field")))))
            return objc_fail(a, "out-of-memory", NULL, 0, "position evidence");
        json_array_foreach(arr(c, "selectors"), si, s)
            if (!json_is_string(s) || objc_strv_push(&g->selectors, &g->nselectors, json_string_value(s)))
                return objc_fail(a, "malformed-build-evidence", NULL, 0, "position evidence selectors");
    }
    json_array_foreach(arr(b, "binding_receipt"), ci, c) {
        ObjcReceiptRow *g;
        if (!json_is_object(c) || !(g = realloc(a->receipt, (a->n_receipt + 1) * sizeof *g)))
            return objc_fail(a, "malformed-build-evidence", NULL, 0, "receipt");
        a->receipt = g; memset(&g[a->n_receipt], 0, sizeof *g); g = &g[a->n_receipt++];
        if (objc_set_string(&g->demangled, S(c, "cache")) || objc_set_string(&g->selector, S(c, "selector")) ||
            objc_set_string(&g->receiver, S(c, "receiver")) || objc_set_string(&g->kind, S(c, "kind")) ||
            objc_set_string(&g->provenance, S(c, "source")))
            return objc_fail(a, "out-of-memory", NULL, 0, "receipt");
    }
    json_array_foreach(arr(b, "guards"), ci, c) {
        ObjcGuardRecord *g;
        const json_t *gs, *rv, *line;
        if (!json_is_object(c) || !(g = realloc(a->guards, (a->n_guards + 1) * sizeof *g)))
            return objc_fail(a, "malformed-build-evidence", NULL, 0, "guard");
        a->guards = g; memset(&g[a->n_guards], 0, sizeof *g); g = &g[a->n_guards++];
        if (two) {
            if (parse_guard2(a, c, a->n_guards - 1, g)) return OBJC_CANNOT_MEASURE;
            continue;
        }
        gs = obj(c, "source"); rv = obj(c, "review");
        line = member(gs, "line");
        if (json_is_real(line) || json_is_boolean(line))
            return objc_fail(a, MBE, NULL, 0, "guard %zu: its source line is not an integer", a->n_guards);
        g->source_line = json_is_integer(line) && json_integer_value(line) > 0 ? (uint64_t)json_integer_value(line) : 0;
        if (objc_set_string(&g->id, S(c, "id")) || objc_set_string(&g->symbol, S(c, "function")) ||
            objc_set_string(&g->selector, S(c, "selector")) || objc_set_string(&g->guard_selector, S(c, "guard")) ||
            objc_set_string(&g->fallback, S(c, "fallback")) || objc_set_string(&g->source_file, S(gs, "file")) ||
            objc_set_string(&g->source_sha256, S(gs, "sha256")) || objc_set_string(&g->source_revision, S(gs, "revision")) ||
            objc_set_string(&g->patches_sha256, S(gs, "patches_sha256")) || objc_set_string(&g->features, S(gs, "features")) ||
            objc_set_string(&g->review_status, S(rv, "status")) || objc_set_string(&g->reviewer, S(rv, "reviewer")) ||
            objc_set_string(&g->review_reason, S(rv, "reason")))
            return objc_fail(a, "out-of-memory", NULL, 0, "guard");
    }
    return OBJC_OK;
}
static int load_build_evidence(ObjcAnalysis *a, const char *path, const char *manifest_sha) {
    json_t *b;
    int rc;
    if (!(b = read_json(a, path, JSON_MAX, "build evidence"))) return OBJC_CANNOT_MEASURE;
    rc = build_evidence_from(a, path, manifest_sha, b);
    json_decref(b);
    return rc;
}

/* ---- provider declarations (provider.c header) ------------------------------------------------- */

static int charset(const char *s, size_t max, int (*first)(int), int (*rest)(int)) {
    size_t i;
    if (!s || !*s || strlen(s) > max || !first((unsigned char)s[0])) return 0;
    for (i = 1; s[i]; i++) if (!rest((unsigned char)s[i])) return 0;
    return 1;
}
static int c_first(int c) { return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || c == '_'; }
static int c_rest(int c) { return c_first(c) || (c >= '0' && c <= '9'); }
static int sel_rest(int c) { return c_rest(c) || c == ':'; }
static int id_first(int c) { return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9'); }
static int id_rest(int c) { return id_first(c) || c == '.' || c == '-' || c == '_'; }
static int fw_first(int c) { return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z'); }
static int enc_char(int c) { return c > 0x20 && c < 0x7f && c != '"' && c != '\\'; }
static int file_char(int c) { return c_rest(c) || c == '.' || c == '-'; }
static int hex64(const char *s) {
    size_t i;
    if (!s || strlen(s) != 64) return 0;
    for (i = 0; i < 64; i++) if (!((s[i] >= '0' && s[i] <= '9') || (s[i] >= 'a' && s[i] <= 'f'))) return 0;
    return 1;
}
static int json_int(const json_t *x, int n) { return objc_jis_int(x, n); }
static int exact_keys(const json_t *d, const char *const *keys, size_t n) { return objc_jexact_keys(d, keys, n); }

/* PREFIX/share/recaulk/objc-providers.json, schema 1 as Recaulk's build/objc-provider-manifest.m
 * writes it, or schema 2: `providers` are groups (one activation root, a non-empty list of methods,
 * and a guard: absent-only, naming one class, or own-absent, naming none, its classes the literal
 * classes the app calls the root with, its members instance methods returning no struct or union, with an optional class_table
 * data symbol and optional super_fallbacks; or adds-nothing, naming no class and an empty list of methods) and an optional `legacy_providers` carries
 * schema-1-shaped entries, each verified by schema 1's rules; no (class, kind, selector) is claimed
 * twice in a schema-2 file, an own-absent member's class being "(own-absent)". One ObjcProvider per entry or group, so build evidence records a group once.
 * Schema 1: every key known, every identifier a plain identifier (nothing a linker or shell could
 * read as more), a strong framework policy, a shipping x86_64 archive whose bytes hash to the
 * declared digest and a source receipt that hashes to its digest. */
typedef struct {
    const char *decl, *archive, *ash, *dsha, *receipt;
    const json_t *build;
    Strv *claimed;   /* schema 2: "class\tkind\tselector" of every method so far, sorted by strcmp */
} LoadCtx;

static int claim(ObjcAnalysis *a, const LoadCtx *c, const char *cls, const char *kind, const char *sel) {
    char *k, **g;
    size_t lo = 0, hi;
    if (!c->claimed) return OBJC_OK;
    if (!(k = malloc(strlen(cls) + strlen(kind) + strlen(sel) + 3))) return objc_fail(a, "out-of-memory", NULL, 0, "provider");
    sprintf(k, "%s\t%s\t%s", cls, kind, sel);
    if (bsearch(&k, c->claimed->v, c->claimed->n, sizeof *c->claimed->v, str_cmp)) {
        free(k);
        return objc_fail(a, "malformed-provider", NULL, 0, "%s: %s%s %s is declared twice", c->decl, kind, cls, sel);
    }
    for (hi = c->claimed->n; lo < hi; ) {
        size_t mid = lo + (hi - lo) / 2;
        if (strcmp(c->claimed->v[mid], k) < 0) lo = mid + 1; else hi = mid;
    }
    if (!(g = realloc(c->claimed->v, (c->claimed->n + 1) * sizeof *g))) { free(k); return objc_fail(a, "out-of-memory", NULL, 0, "provider"); }
    memmove(g + lo + 1, g + lo, (c->claimed->n - lo) * sizeof *g);
    g[lo] = k;
    c->claimed->v = g; c->claimed->n++;
    return OBJC_OK;
}

/* The fields every entry or group shares: frameworks, build record, measured digests. */
static int fill_common(ObjcAnalysis *a, ObjcProvider *p, const LoadCtx *c, const json_t *q, const json_t *fws) {
    const json_t *f;
    size_t fi;
    json_array_foreach(fws, fi, f)
        if (!json_is_string(f) || !charset(json_string_value(f), 100, fw_first, c_rest) || objc_strv_push(&p->frameworks, &p->nframeworks, json_string_value(f)))
            return objc_fail(a, "malformed-provider", NULL, 0, "%s: required_frameworks holds a non-identifier", c->decl);
    if (objc_set_string(&p->provider_id, S(q, "provider_id")) || objc_set_string(&p->cls, S(q, "class")) ||
        objc_set_string(&p->root_symbol, S(q, "activation_root")) || objc_set_string(&p->archive, c->archive) ||
        objc_set_string(&p->archive_sha256, c->ash) || objc_set_string(&p->declaration_sha256, c->dsha) ||
        objc_set_string(&p->sdk_settings_sha256, S(c->build, "sdk_settings_sha256")) || objc_set_string(&p->source_inputs, c->receipt))
        return objc_fail(a, "out-of-memory", NULL, 0, "provider");
    return OBJC_OK;
}

static int method_ok(const json_t *q, const char **kind) {
    return (*kind = S(q, "method_kind")) && !(strcmp(*kind, "-") && strcmp(*kind, "+")) &&
           charset(S(q, "selector"), 400, c_first, sel_rest) && charset(S(q, "encoding"), 200, enc_char, enc_char) &&
           charset(S(q, "implementation_symbol"), 200, c_first, c_rest);
}

/* A schema-1-shaped entry (a schema-1 file's, or a schema-2 file's legacy_providers). */
static int load_entry(ObjcAnalysis *a, const LoadCtx *c, const json_t *q, int schema) {
    ObjcProvider *p;
    const json_t *fws;
    const char *kind;
    int rc;
    if (!exact_keys(q, KEYS("provider_id", "class", "method_kind", "selector", "encoding", "implementation_symbol", "activation_root", "required_frameworks", "framework_policy")) ||
        !charset(S(q, "provider_id"), 200, id_first, id_rest) || !charset(S(q, "class"), 200, c_first, c_rest) ||
        !method_ok(q, &kind) || !charset(S(q, "activation_root"), 200, c_first, c_rest) ||
        !is(q, "framework_policy", "strong-linked-before-root") ||
        !(fws = arr(q, "required_frameworks")) || !json_array_size(fws))
        return objc_fail(a, "malformed-provider", NULL, 0, "%s: a provider entry is not a valid declaration", c->decl);
    if ((rc = claim(a, c, S(q, "class"), kind, S(q, "selector")))) return rc;
    if (objc_add_provider(a, &p)) return OBJC_CANNOT_MEASURE;
    p->schema = schema; p->legacy = 1;
    if ((rc = fill_common(a, p, c, q, fws))) return rc;
    if (objc_set_string(&p->method_kind, kind) || objc_set_string(&p->selector, S(q, "selector")) ||
        objc_set_string(&p->encoding, S(q, "encoding")) || objc_set_string(&p->impl_symbol, S(q, "implementation_symbol")))
        return objc_fail(a, "out-of-memory", NULL, 0, "provider");
    return OBJC_OK;
}

/* A group's super_fallbacks: each record names exactly one member's IMP, and that member's selector. */
static int load_fallbacks(ObjcAnalysis *a, const LoadCtx *c, ObjcProvider *p, const json_t *fs) {
    const json_t *f;
    size_t fi, mi, owner, n;
    json_array_foreach(fs, fi, f) {
        const char *imp = S(f, "implementation_symbol"), *sel = S(f, "selector");
        ObjcSuperFallback *g;
        if (!exact_keys(f, KEYS("implementation_symbol", "selector")) || !charset(imp, 200, c_first, c_rest) || !charset(sel, 400, c_first, sel_rest))
            return objc_fail(a, "malformed-provider", NULL, 0, "%s: a super_fallbacks record of group %s is not a valid declaration", c->decl, p->provider_id);
        for (mi = n = owner = 0; mi < p->n_methods; mi++)
            if (!strcmp(p->methods[mi].impl_symbol, imp)) { owner = mi; n++; }
        if (n != 1 || strcmp(p->methods[owner].selector, sel))
            return objc_fail(a, "malformed-provider", NULL, 0, "%s: group %s's super_fallbacks record %s %s does not name one member's IMP and its selector",
                             c->decl, p->provider_id, imp, sel);
        for (mi = 0; mi < p->n_fallbacks; mi++)
            if (!strcmp(p->fallbacks[mi].impl_symbol, imp))
                return objc_fail(a, "malformed-provider", NULL, 0, "%s: group %s's super_fallbacks record %s %s is declared twice",
                                 c->decl, p->provider_id, imp, sel);
        if (!(g = realloc(p->fallbacks, (p->n_fallbacks + 1) * sizeof *g))) return objc_fail(a, "out-of-memory", NULL, 0, "provider");
        p->fallbacks = g; g = &g[p->n_fallbacks++]; memset(g, 0, sizeof *g);
        if (objc_set_string(&g->impl_symbol, imp) || objc_set_string(&g->selector, sel)) return objc_fail(a, "out-of-memory", NULL, 0, "provider");
    }
    return OBJC_OK;
}

/* A schema-2 group: one root, a non-empty list of methods, and an absent-only guard with one class or an own-absent
 * guard with none, its members instance methods, and optionally a class_table and super_fallbacks; or an adds-nothing
 * guard with no class and an empty list. */
static int load_group(ObjcAnalysis *a, const LoadCtx *c, const json_t *q) {
    ObjcProvider *p;
    const json_t *fws, *ms, *m, *fs = member(q, "super_fallbacks");
    const char *keys[9] = { "provider_id", "guard", "activation_root", "required_frameworks", "framework_policy", "methods" };
    size_t mi, nk = 6;
    int own = is(q, "guard", "own-absent"), none = is(q, "guard", "adds-nothing"), rc;
    if (!own && !none) keys[nk++] = "class";
    else if (own) {
        if (member(q, "class_table")) keys[nk++] = "class_table";
        if (fs) keys[nk++] = "super_fallbacks";
    }
    if (!exact_keys(q, keys, nk) ||
        !charset(S(q, "provider_id"), 200, id_first, id_rest) || (!own && !none && !charset(S(q, "class"), 200, c_first, c_rest)) ||
        !(own || none || is(q, "guard", "absent-only")) || !charset(S(q, "activation_root"), 200, c_first, c_rest) ||
        (member(q, "class_table") && !charset(S(q, "class_table"), 200, c_first, c_rest)) ||
        (fs && (!json_is_array(fs) || !json_array_size(fs))) ||
        !is(q, "framework_policy", "strong-linked-before-root") ||
        !(fws = arr(q, "required_frameworks")) || !json_array_size(fws) || !(ms = arr(q, "methods")) || (none ? json_array_size(ms) != 0 : !json_array_size(ms)))
        return objc_fail(a, "malformed-provider", NULL, 0, "%s: a provider group is not a valid declaration", c->decl);
    json_array_foreach(ms, mi, m) {
        const char *kind;
        if (!exact_keys(m, KEYS("kind", "selector", "encoding", "implementation_symbol")) ||
            !(kind = S(m, "kind")) || (strcmp(kind, "-") && (own || strcmp(kind, "+"))) ||
            !charset(S(m, "selector"), 400, c_first, sel_rest) || !charset(S(m, "encoding"), 200, enc_char, enc_char) ||
            !charset(S(m, "implementation_symbol"), 200, c_first, c_rest))
            return objc_fail(a, "malformed-provider", NULL, 0, "%s: a method of group %s is not a valid declaration", c->decl, S(q, "provider_id"));
        if (own && (S(m, "encoding")[strspn(S(m, "encoding"), "rnNoORV")] == '{' || S(m, "encoding")[strspn(S(m, "encoding"), "rnNoORV")] == '('))
            return objc_fail(a, "malformed-provider", NULL, 0, "%s: own-absent member %s of group %s returns a struct or union, so its argument 0 "
                             "may be a return buffer, not self", c->decl, S(m, "selector"), S(q, "provider_id"));
        if ((rc = claim(a, c, own ? "(own-absent)" : S(q, "class"), kind, S(m, "selector")))) return rc;
    }
    if (objc_add_provider(a, &p)) return OBJC_CANNOT_MEASURE;
    p->schema = 2; p->legacy = 0; p->own_absent = own; p->adds_nothing = none;
    if ((rc = fill_common(a, p, c, q, fws)) || objc_set_string(&p->guard, S(q, "guard")) || objc_set_string(&p->class_table, S(q, "class_table")))
        return rc ? rc : objc_fail(a, "out-of-memory", NULL, 0, "provider");
    json_array_foreach(ms, mi, m) {
        ObjcProviderMethod *g = realloc(p->methods, (p->n_methods + 1) * sizeof *g);
        if (!g) return objc_fail(a, "out-of-memory", NULL, 0, "provider");
        p->methods = g; g = &g[p->n_methods++]; memset(g, 0, sizeof *g);
        if (objc_set_string(&g->kind, S(m, "kind")) || objc_set_string(&g->selector, S(m, "selector")) ||
            objc_set_string(&g->encoding, S(m, "encoding")) || objc_set_string(&g->impl_symbol, S(m, "implementation_symbol")))
            return objc_fail(a, "out-of-memory", NULL, 0, "provider");
    }
    return fs ? load_fallbacks(a, c, p, fs) : OBJC_OK;
}

static int provider_prefix_from(ObjcAnalysis *a, const char *rp, const char *decl, const json_t *d, Strv *claimed) {
    char dsha[65], ash[65], archive[PATH_MAX];
    const json_t *b, *q;
    const json_t *ps, *legacy = NULL;
    struct stat st;
    unsigned char rd[CC_SHA256_DIGEST_LENGTH];
    char rsha[65];
    const char *receipt, *ap;
    size_t qi;
    int i, j, schema, rc;
    LoadCtx c;
    if (objc_file_sha256(decl, dsha)) return objc_fail(a, "unreadable-provider", NULL, 0, "%s", decl);
    schema = json_is_object(d) ? json_int(member(d, "schema"), 1) ? 1 : json_int(member(d, "schema"), 2) ? 2 : 0 : 0;
    if (schema == 2 && member(d, "legacy_providers") &&
        (!(legacy = arr(d, "legacy_providers")) || !json_array_size(legacy)))
        return objc_fail(a, "malformed-provider", NULL, 0, "%s: legacy_providers is not a non-empty list", decl);
    if (!schema || !(schema == 2 && legacy ? exact_keys(d, KEYS("schema", "providers", "build", "legacy_providers"))
                                            : exact_keys(d, KEYS("schema", "providers", "build"))) ||
        !(ps = arr(d, "providers")) || (!json_array_size(ps) && !legacy) || !(b = obj(d, "build")) ||
        !exact_keys(b, KEYS("archive_path", "archive_sha256", "architecture", "artifact_role", "minimum_macos", "sdk_settings_sha256", "compiler_identity", "source_inputs_receipt", "source_inputs_sha256")))
        return objc_fail(a, "malformed-provider", NULL, 0, "%s: not a schema-1 or schema-2 provider declaration with exactly the known keys", decl);
    ap = S(b, "archive_path");
    if (!ap || strncmp(ap, "lib/", 4) || !charset(ap + 4, 200, file_char, file_char) || strstr(ap, "..") ||
        strlen(ap) < 7 || strcmp(ap + strlen(ap) - 2, ".a") || !is(b, "architecture", "x86_64") ||
        !is(b, "artifact_role", "shipping") || !is(b, "minimum_macos", "10.9") ||
        !hex64(S(b, "archive_sha256")) || !hex64(S(b, "sdk_settings_sha256")) || !hex64(S(b, "source_inputs_sha256")) ||
        !has_text(b, "compiler_identity") || !(receipt = S(b, "source_inputs_receipt")) || !*receipt)
        return objc_fail(a, "malformed-provider", NULL, 0, "%s: build is not a shipping x86_64 10.9 archive record", decl);
    CC_SHA256(receipt, (CC_LONG)strlen(receipt), rd);
    for (i = 0; i < CC_SHA256_DIGEST_LENGTH; i++) snprintf(rsha + 2 * i, 3, "%02x", rd[i]);
    if (strcmp(rsha, S(b, "source_inputs_sha256")))
        return objc_fail(a, "malformed-provider", NULL, 0, "%s: the source receipt does not hash to source_inputs_sha256", decl);
    snprintf(archive, sizeof archive, "%s/%s", rp, ap);
    if (lstat(archive, &st) != 0 || !S_ISREG(st.st_mode) || objc_file_sha256(archive, ash))
        return objc_fail(a, "unreadable-provider", NULL, 0, "%s is missing or not a regular file", archive);
    if (strcmp(ash, S(b, "archive_sha256")))
        return objc_fail(a, "stale-provider-archive", NULL, 0, "%s is %s; the declaration says %s", archive, ash, S(b, "archive_sha256"));
    memset(&c, 0, sizeof c);
    c.decl = decl; c.archive = archive; c.ash = ash; c.dsha = dsha; c.receipt = receipt; c.build = b;
    if (schema == 2) c.claimed = claimed;
    json_array_foreach(ps, qi, q)
        if ((rc = schema == 2 ? load_group(a, &c, q) : load_entry(a, &c, q, 1))) return rc;
    json_array_foreach(legacy, qi, q)
        if ((rc = load_entry(a, &c, q, 2))) return rc;
    if (schema == 2)
        for (i = 0; i < (int)a->n_providers; i++)
            for (j = 0; j < i; j++)
                if (!strcmp(a->providers[j].provider_id, a->providers[i].provider_id))
                    return objc_fail(a, "malformed-provider", NULL, 0, "%s: provider_id %s is declared twice", decl, a->providers[i].provider_id);
    return OBJC_OK;
}
static int load_provider_prefix(ObjcAnalysis *a, const char *prefix) {
    char rp[PATH_MAX], decl[PATH_MAX];
    json_t *d;
    Strv claimed = { NULL, 0 };
    int rc;
    if (!realpath(prefix, rp)) return objc_fail(a, "unreadable-provider", NULL, 0, "%s: %s", prefix, strerror(errno));
    snprintf(decl, sizeof decl, "%s/share/recaulk/objc-providers.json", rp);
    if (!(d = read_json(a, decl, MANIFEST_MAX, "provider declaration"))) return OBJC_CANNOT_MEASURE;
    rc = provider_prefix_from(a, rp, decl, d, &claimed);
    strv_free(&claimed);
    json_decref(d);
    return rc;
}

/* The build evidence's provider records, attached to the declarations of the same id. */
static int load_evidence_providers(ObjcAnalysis *a, const json_t *list) {
    const json_t *c, *m;
    size_t ci, mi;
    json_array_foreach(list, ci, c) {
        ObjcProvider *p = NULL;
        size_t i;
        if (!(exact_keys(c, KEYS("provider_id", "declaration_sha256", "archive_sha256", "members", "atoms")) ||
              (exact_keys(c, KEYS("provider_id", "declaration_sha256", "archive_sha256", "members", "atoms", "definitions")) &&
               arr(c, "definitions") && json_array_size(arr(c, "definitions")))) ||
            !arr(c, "members") || !arr(c, "atoms"))
            return objc_fail(a, "malformed-build-evidence", NULL, 0, "a provider record lacks or adds keys");
        for (i = 0; i < a->n_providers; i++) if (S(c, "provider_id") && !strcmp(a->providers[i].provider_id, S(c, "provider_id"))) p = &a->providers[i];
        if (!p) continue;   /* no --provider-prefix declares it: nothing to verify against */
        if (p->have_evidence) return objc_fail(a, "malformed-build-evidence", NULL, 0, "provider %s recorded twice", p->provider_id);
        p->have_evidence = 1;
        if (!hex64(S(c, "declaration_sha256")) || !hex64(S(c, "archive_sha256")) ||
            objc_set_string(&p->ev_declaration_sha256, S(c, "declaration_sha256")) || objc_set_string(&p->ev_archive_sha256, S(c, "archive_sha256")))
            return objc_fail(a, "malformed-build-evidence", NULL, 0, "provider %s digests", p->provider_id);
        json_array_foreach(arr(c, "members"), mi, m) {
            ObjcProviderMember *g;
            if (!exact_keys(m, KEYS("name", "sha256")) || !str(m, "name") || !hex64(S(m, "sha256")) ||
                !(g = realloc(p->members, (p->n_members + 1) * sizeof *g)))
                return objc_fail(a, "malformed-build-evidence", NULL, 0, "provider %s member", p->provider_id);
            p->members = g; g = &g[p->n_members++]; memset(g, 0, sizeof *g);
            if (objc_set_string(&g->name, S(m, "name")) || objc_set_string(&g->sha256, S(m, "sha256"))) return objc_fail(a, "out-of-memory", NULL, 0, "member");
        }
        json_array_foreach(arr(c, "atoms"), mi, m) {
            ObjcProviderAtom *g;
            uint64_t size = 0;
            const char *addr = S(m, "address");
            char *end = NULL;
            unsigned long long va = addr && !strncmp(addr, "0x", 2) ? strtoull(addr + 2, &end, 16) : 0;
            if (!exact_keys(m, KEYS("member", "symbol", "address", "size")) || !str(m, "member") || !str(m, "symbol") ||
                !end || *end || !json_count(member(m, "size"), &size) ||
                !(g = realloc(p->atoms, (p->n_atoms + 1) * sizeof *g)))
                return objc_fail(a, "malformed-build-evidence", NULL, 0, "provider %s atom", p->provider_id);
            p->atoms = g; g = &g[p->n_atoms++]; memset(g, 0, sizeof *g);
            g->address = va; g->size = size;
            if (objc_set_string(&g->member, S(m, "member")) || objc_set_string(&g->symbol, S(m, "symbol"))) return objc_fail(a, "out-of-memory", NULL, 0, "atom");
        }
        json_array_foreach(arr(c, "definitions"), mi, m) {
            ObjcProviderDefinition *g;
            uint64_t size = 0;
            size_t q;
            const char *addr = S(m, "address");
            char *end = NULL;
            unsigned long long va = addr && !strncmp(addr, "0x", 2) ? strtoull(addr + 2, &end, 16) : 0;
            if (!exact_keys(m, KEYS("symbol", "file", "address", "size")) || !str(m, "symbol") || !str(m, "file") ||
                !end || *end || !json_count(member(m, "size"), &size))
                return objc_fail(a, "malformed-build-evidence", NULL, 0, "provider %s definition", p->provider_id);
            for (q = 0; q < p->n_definitions && strcmp(p->definitions[q].symbol, S(m, "symbol")); q++) ;
            if (q < p->n_definitions) return objc_fail(a, "malformed-build-evidence", NULL, 0, "provider %s defines %s twice", p->provider_id, S(m, "symbol"));
            if (!(g = realloc(p->definitions, (p->n_definitions + 1) * sizeof *g))) return objc_fail(a, "out-of-memory", NULL, 0, "definition");
            p->definitions = g; g = &g[p->n_definitions++]; memset(g, 0, sizeof *g);
            g->address = va; g->size = size;
            if (objc_set_string(&g->symbol, S(m, "symbol")) || objc_set_string(&g->file, S(m, "file"))) return objc_fail(a, "out-of-memory", NULL, 0, "definition");
        }
    }
    return OBJC_OK;
}

/* ---- the shipped closure --------------------------------------------------------------------
 * The approved design (plan, "Decisions (2026-11-06)", option B): a non-system image the artifact
 * loads is measured by its interface. Each dylib load command whose path is not under /usr/lib/ or
 * /System/Library/ is resolved as dyld would, but inside --root only: @rpath/ through the LC_RPATHs
 * of the loading image and of every image that loaded it, back to the artifact; @loader_path/ from
 * the loading image's directory; @executable_path/ from the artifact's. A run path that is not
 * @loader_path/ or @executable_path/ (an absolute or relative one) could find something outside
 * the shipped root first, and a path that resolves outside the root, through a symlink or `..`,
 * escapes it: both are cannot-measure (escaping-dependency). So is an image found nowhere
 * (missing-dependency), found as two different files (ambiguous-dependency), or loaded weak, lazy or
 * upward (unsupported-dependency): dyld might not load it, or load it late. Each image is hashed,
 * read for its Objective-C metadata, dylib loads and run paths only (metadata_only: its code is
 * never read), and its own non-system loads are resolved in turn. Its class, category and method
 * definitions join the artifact's, tagged with the image, so the artifact's sends into it close
 * against its own implementations and R1 counts its classes (classify.c); its system loads must be
 * in the floor capture like the artifact's. A class defined twice in the closure is cannot-measure
 * (ambiguous-class): which one the runtime uses is not measured. Its own code keeps the exemption
 * its pinned bytes give it, and the report lists each image's SHA-256 as a stated limit.
 * With --root-kind volume, --root is a staged volume as installed at /: an absolute non-system load
 * path, and every candidate, resolve inside it (rooted_resolve), so an absolute symlink restarts at
 * the root and the host's own files are never consulted. */

#define SHIPPED_MAX 64

static int system_path(const char *p) { return !strncmp(p, "/usr/lib/", 9) || !strncmp(p, "/System/Library/", 16); }

static char g_dep_sha[65];   /* the --dependency-map's SHA-256, empty without one */
static const char *shown(const char *path);
static const char *image_abs(ObjcAnalysis *a, size_t k) { return k ? a->shipped[k - 1].abs : a->artifact_path; }
static size_t image_ndylibs(ObjcAnalysis *a, size_t k) { return k ? a->shipped[k - 1].n_dylibs : a->n_dylibs; }
static ObjcDylib *image_dylib(ObjcAnalysis *a, size_t k, size_t i) { return k ? &a->shipped[k - 1].dylibs[i] : &a->dylibs[i]; }

static void dir_of(const char *path, char *out, size_t outsz) {
    const char *slash = strrchr(path, '/');
    snprintf(out, outsz, "%.*s", slash ? (int)(slash - path) : 0, path);
}

/* dir/rest into out; 0, or -1 when it does not fit. */
static int under(char *out, size_t outsz, const char *dir, const char *rest) {
    return snprintf(out, outsz, "%s/%s", dir, rest) < (int)outsz ? 0 : -1;
}

/* The path of an image under rroot as installed at /: "" for rroot itself. */
static const char *installed(const char *rroot, const char *abs) { return strcmp(rroot, "/") ? abs + strlen(rroot) : abs; }

/* `path`, absolute as installed at /, resolved inside rroot following every symlink there: 0 with
 * the host path in out; ENOENT, ELOOP past 32 links, EXDEV when `..` climbs above the root,
 * ENAMETOOLONG. */
static int rooted_resolve(const char *rroot, const char *path, char *out, size_t outsz) {
    char rest[PATH_MAX], cur[PATH_MAX] = "", host[PATH_MAX], link[PATH_MAX], next[PATH_MAX];
    const char *base = strcmp(rroot, "/") ? rroot : "";
    int links = 0;
    if (snprintf(rest, sizeof rest, "%s", path) >= (int)sizeof rest) return ENAMETOOLONG;
    for (;;) {
        char *c = rest, *e;
        struct stat st;
        ssize_t len;
        size_t nc;
        while (*c == '/') c++;
        if (!*c) break;
        for (e = c; *e && *e != '/'; e++) ;
        nc = (size_t)(e - c);
        if (nc == 1 && *c == '.') { memmove(rest, e, strlen(e) + 1); continue; }
        if (nc == 2 && c[0] == '.' && c[1] == '.') {
            char *slash = strrchr(cur, '/');
            if (!slash) return EXDEV;
            *slash = 0; memmove(rest, e, strlen(e) + 1); continue;
        }
        if (snprintf(host, sizeof host, "%s%s/%.*s", base, cur, (int)nc, c) >= (int)sizeof host) return ENAMETOOLONG;
        if (lstat(host, &st) != 0) return errno == ENOTDIR ? ENOENT : errno;
        if (S_ISLNK(st.st_mode)) {
            if (++links > 32) return ELOOP;
            if ((len = readlink(host, link, sizeof link - 1)) < 0) return errno;
            link[len] = 0;
            if (*link == '/') *cur = 0;
            if (snprintf(next, sizeof next, "%s%s", link, e) >= (int)sizeof next) return ENAMETOOLONG;
            memcpy(rest, next, sizeof rest);
            continue;
        }
        if (e[strspn(e, "/")] && !S_ISDIR(st.st_mode)) return ENOENT;
        if (snprintf(next, sizeof next, "%s/%.*s", cur, (int)nc, c) >= (int)sizeof next) return ENAMETOOLONG;
        memcpy(cur, next, sizeof cur);
        memmove(rest, e, strlen(e) + 1);
    }
    return snprintf(out, outsz, "%s%s", base, *base || *cur ? cur : "/") < (int)outsz ? 0 : ENAMETOOLONG;
}

/* Every path dyld would try for load path `p` of image k, into cands; 0, or 4 with an error. A
 * volume's (vroot) candidates are paths as installed at /. */
static int candidates(ObjcAnalysis *a, size_t k, const char *p, char (*cands)[PATH_MAX], size_t *nc, size_t max, const char *vroot) {
    char dir[PATH_MAX], exe[PATH_MAX];
    dir_of(vroot ? installed(vroot, image_abs(a, k)) : image_abs(a, k), dir, sizeof dir);
    dir_of(vroot ? installed(vroot, a->artifact_path) : a->artifact_path, exe, sizeof exe);
    *nc = 0;
    if (vroot && *p == '/') { if (snprintf(cands[(*nc)++], PATH_MAX, "%s", p) >= PATH_MAX) return objc_fail(a, "escaping-dependency", NULL, 0, "%s: too long", p); }
    else if (!strncmp(p, "@loader_path/", 13)) { if (under(cands[(*nc)++], PATH_MAX, dir, p + 13)) return objc_fail(a, "escaping-dependency", NULL, 0, "%s: too long", p); }
    else if (!strncmp(p, "@executable_path/", 17)) { if (under(cands[(*nc)++], PATH_MAX, exe, p + 17)) return objc_fail(a, "escaping-dependency", NULL, 0, "%s: too long", p); }
    else if (!strncmp(p, "@rpath/", 7)) {
        size_t j = k;
        for (;;) {   /* the run paths of the loading image, then of each image that loaded it */
            char **rp = j ? a->shipped[j - 1].rpaths : a->rpaths;
            size_t nrp = j ? a->shipped[j - 1].n_rpaths : a->n_rpaths, i;
            char jdir[PATH_MAX];
            dir_of(vroot ? installed(vroot, image_abs(a, j)) : image_abs(a, j), jdir, sizeof jdir);
            for (i = 0; i < nrp; i++) {
                char base[PATH_MAX];
                if (*nc == max) return objc_fail(a, "escaping-dependency", NULL, 0, "%s: more than %zu run paths", p, max);
                if (!strncmp(rp[i], "@loader_path/", 13) || !strcmp(rp[i], "@loader_path")) {
                    if (snprintf(base, sizeof base, "%s%s", jdir, rp[i] + 12) >= (int)sizeof base) return objc_fail(a, "escaping-dependency", NULL, 0, "%s: too long", rp[i]);
                } else if (!strncmp(rp[i], "@executable_path/", 17) || !strcmp(rp[i], "@executable_path")) {
                    if (snprintf(base, sizeof base, "%s%s", exe, rp[i] + 16) >= (int)sizeof base) return objc_fail(a, "escaping-dependency", NULL, 0, "%s: too long", rp[i]);
                } else
                    return objc_fail(a, "escaping-dependency", NULL, 0,
                                     "%s: run path %s of %s is not inside the shipped root, so dyld could find the image elsewhere first",
                                     p, rp[i], shown(j ? a->shipped[j - 1].path : a->image_paths[0]));
                if (under(cands[(*nc)++], PATH_MAX, base, p + 7)) return objc_fail(a, "escaping-dependency", NULL, 0, "%s: too long", p);
            }
            if (!j) break;
            j = a->shipped[j - 1].loader;
        }
    } else
        return objc_fail(a, "escaping-dependency", NULL, 0, "%s: a non-system path outside the shipped root", p);
    return OBJC_OK;
}

static int add_shipped(ObjcAnalysis *a, size_t loader, const ObjcDylib *d, const char *found, const char *rroot) {
    ObjcAnalysis *sub;
    ObjcShipped *g, *im;
    char h[65];
    size_t i, k = strlen(rroot), idx;
    int rc;
    if (a->n_shipped == SHIPPED_MAX) return objc_fail(a, "unsupported-dependency", NULL, 0, "more than %d shipped images", SHIPPED_MAX);
    if (!(g = realloc(a->shipped, (a->n_shipped + 1) * sizeof *g))) return objc_fail(a, "out-of-memory", NULL, 0, "shipped image");
    a->shipped = g; im = &g[a->n_shipped]; memset(im, 0, sizeof *im);
    im->loader = loader;
    if (objc_file_sha256(found, h))
        return objc_fail(a, "unreadable-dependency", NULL, 0, "%s: %s", g_dep_sha[0] ? shown(found + k + (strcmp(rroot, "/") ? 1 : 0)) : found, strerror(errno));
    if (objc_set_string(&im->abs, found) || objc_set_string(&im->path, found + k + (strcmp(rroot, "/") ? 1 : 0)) ||
        objc_set_string(&im->sha256, h) || objc_set_string(&im->install, d->path) || objc_set_string(&im->how, d->how) ||
        objc_strv_push(&a->image_paths, &a->n_image_paths, im->path))
        return objc_fail(a, "out-of-memory", NULL, 0, "shipped image");
    a->n_shipped++;
    idx = a->n_shipped;
    if (!objc_utf8_ok((const unsigned char *)im->path)) return objc_fail(a, "malformed-input", NULL, 0, "a shipped image path is not UTF-8");
    if (!(sub = objc_analysis_create()) || objc_set_string(&sub->artifact_path, found) ||
        (g_dep_sha[0] && objc_set_string(&sub->artifact_name, shown(im->path)))) { objc_analysis_destroy(sub); return objc_fail(a, "out-of-memory", NULL, 0, "shipped image"); }
    sub->metadata_only = 1;
    rc = objc_collect_artifacts(sub);
    for (i = 0; i < sub->n_errors; i++)
        objc_fail(a, sub->errors[i].code, sub->errors[i].slice, sub->errors[i].address, "shipped image %s: %s", shown(im->path),
                  sub->errors[i].detail ? sub->errors[i].detail : "");
    if (!rc && !sub->n_evidence && !sub->n_dylibs) rc = objc_fail(a, "no-x86_64-slice", NULL, 0, "shipped image %s has no x86_64 slice", shown(im->path));
    for (i = 0; !rc && i < sub->n_evidence; i++) {
        ObjcEvidence e = sub->evidence[i];
        if (e.kind != OBJC_EV_CLASS_DEF && e.kind != OBJC_EV_CATEGORY_DEF && e.kind != OBJC_EV_METHOD_DEF) continue;
        e.image = idx;
        if (objc_add_evidence(a, &e)) rc = OBJC_CANNOT_MEASURE;
        if (e.kind == OBJC_EV_CLASS_DEF) im->classes++;
    }
    for (i = 0; !rc && i < sub->n_dylibs; i++) {
        ObjcDylib *dd = realloc(im->dylibs, (im->n_dylibs + 1) * sizeof *dd);
        if (!dd) { rc = objc_fail(a, "out-of-memory", NULL, 0, "shipped image"); break; }
        im->dylibs = dd; dd = &dd[im->n_dylibs++]; memset(dd, 0, sizeof *dd);
        if (objc_set_string(&dd->slice, sub->dylibs[i].slice) || objc_set_string(&dd->path, sub->dylibs[i].path) ||
            objc_set_string(&dd->how, sub->dylibs[i].how))
            rc = objc_fail(a, "out-of-memory", NULL, 0, "shipped image");
    }
    for (i = 0; !rc && i < sub->n_rpaths; i++)
        if (objc_strv_push(&im->rpaths, &im->n_rpaths, sub->rpaths[i])) rc = objc_fail(a, "out-of-memory", NULL, 0, "shipped image");
    objc_analysis_destroy(sub);
    return rc ? OBJC_CANNOT_MEASURE : OBJC_OK;
}

/* --dependency-map FILE: where each non-system load resolves, decided by the caller instead of candidates(), and what
 * each image is called. Its first line is "drydock-objc dependency map 1"; each other line is one of
 *   image TAB FILE TAB NAME
 *   load TAB LOADER TAB INSTALL TAB STATUS TAB FILE
 * FILE and LOADER paths relative to --root, NAME what every message and report field calls that image, INSTALL the
 * load command's path as written, STATUS found, missing, outside (resolved outside the root) or unknown-context (it
 * depends on a loading context the caller does not know), FILE "-" unless found. Every field non-empty, no control
 * byte; no image twice, no load key twice, and every image a load names, and the artifact, named. */
typedef struct { char *loader, *install, *status, *file; size_t line; } DepRec;
typedef struct { char *file, *name; } DepName;
static DepRec *g_dep;
static size_t g_ndep;
static DepName *g_name;
static size_t g_nname;
#define DEP_MAP_MAX ((size_t)64 << 20)
#define DEP_MAP_HEAD "drydock-objc dependency map 1\n"

static int dep_field_ok(const char *f) {
    if (!*f) return 0;
    for (; *f; f++)
        if ((unsigned char)*f < 0x20 || *f == 0x7f) return 0;
    return 1;
}

static const char *dep_name(const char *file) {
    size_t i;
    for (i = 0; i < g_nname; i++)
        if (!strcmp(g_name[i].file, file)) return g_name[i].name;
    return NULL;
}

/* What messages and the report call the image at PATH, relative to the root: its map name, or PATH. */
static const char *shown(const char *path) {
    const char *n = g_dep_sha[0] ? dep_name(path) : NULL;
    return n ? n : path;
}

static int load_dependency_map(ObjcAnalysis *a, const char *path, const char *rel) {
    struct stat st;
    FILE *f;
    char *buf, *line, *next;
    size_t n, ln = 1, i;
#define BAD(...) do { free(buf); return objc_fail(a, "malformed-dependency-map", NULL, 0, __VA_ARGS__); } while (0)
    if (objc_file_sha256(path, g_dep_sha) || stat(path, &st) != 0 || !S_ISREG(st.st_mode)) {
        g_dep_sha[0] = 0;
        return objc_fail(a, "unreadable-input", NULL, 0, "dependency map %s", path);
    }
    if ((unsigned long long)st.st_size > DEP_MAP_MAX) return objc_fail(a, "malformed-dependency-map", NULL, 0, "over %zu bytes", DEP_MAP_MAX);
    n = (size_t)st.st_size;
    if (!(buf = malloc(n + 1))) return objc_fail(a, "out-of-memory", NULL, 0, "dependency map");
    if (!(f = fopen(path, "rb")) || fread(buf, 1, n + 1, f) != n) { if (f) fclose(f); free(buf); return objc_fail(a, "unreadable-input", NULL, 0, "dependency map %s", path); }
    fclose(f);
    buf[n] = 0;
    if (strlen(buf) != n || !objc_utf8_ok((const unsigned char *)buf)) BAD("not UTF-8 text");
    if (strncmp(buf, DEP_MAP_HEAD, sizeof DEP_MAP_HEAD - 1)) BAD("line 1: not \"drydock-objc dependency map 1\"");
    for (line = buf + sizeof DEP_MAP_HEAD - 1; *line; line = next) {
        char *nl = strchr(line, '\n'), *fld[6];
        int k = 1, want;
        ln++;
        if (!nl) BAD("line %zu: no line end", ln);
        *nl = 0; next = nl + 1;
        fld[0] = line;
        for (;;) {
            char *t = strchr(fld[k - 1], '\t');
            if (!t) break;
            *t = 0;
            if (k == 6) { k = 7; break; }
            fld[k++] = t + 1;
        }
        want = !strcmp(fld[0], "image") ? 3 : !strcmp(fld[0], "load") ? 5 : 0;
        if (!want) BAD("line %zu: neither an image nor a load line", ln);
        if (k != want) BAD("line %zu: %s line is not %d fields", ln, want == 3 ? "an image" : "a load", want);
        for (i = 1; i < (size_t)want; i++)
            if (!dep_field_ok(fld[i])) BAD("line %zu: an empty field, or one with a control byte", ln);
        if (want == 3) {
            DepName *g, r;
            if (fld[1][0] == '/') BAD("line %zu: an image names a file relative to the root", ln);
            if (dep_name(fld[1])) BAD("line %zu: the same image twice", ln);
            r.file = strdup(fld[1]); r.name = strdup(fld[2]);
            if (!r.file || !r.name || !(g = realloc(g_name, (g_nname + 1) * sizeof *g))) {
                free(r.file); free(r.name); free(buf);
                return objc_fail(a, "out-of-memory", NULL, 0, "dependency map");
            }
            g_name = g; g_name[g_nname++] = r;
        } else {
            DepRec *g, r;
            if (strcmp(fld[3], "found") && strcmp(fld[3], "missing") && strcmp(fld[3], "outside") && strcmp(fld[3], "unknown-context"))
                BAD("line %zu: status is not found, missing, outside or unknown-context", ln);
            if (!strcmp(fld[3], "found") == !strcmp(fld[4], "-") || fld[1][0] == '/' || (strcmp(fld[4], "-") && fld[4][0] == '/'))
                BAD("line %zu: a found load names a file relative to the root, any other \"-\"", ln);
            for (i = 0; i < g_ndep; i++)
                if (!strcmp(g_dep[i].loader, fld[1]) && !strcmp(g_dep[i].install, fld[2])) BAD("line %zu: the same loader and install name twice", ln);
            r.loader = strdup(fld[1]); r.install = strdup(fld[2]); r.status = strdup(fld[3]); r.file = strdup(fld[4]); r.line = ln;
            if (!r.loader || !r.install || !r.status || !r.file || !(g = realloc(g_dep, (g_ndep + 1) * sizeof *g))) {
                free(r.loader); free(r.install); free(r.status); free(r.file); free(buf);
                return objc_fail(a, "out-of-memory", NULL, 0, "dependency map");
            }
            g_dep = g; g_dep[g_ndep++] = r;
        }
    }
    for (i = 0; i < g_ndep; i++)
        if (!dep_name(g_dep[i].loader) || (strcmp(g_dep[i].file, "-") && !dep_name(g_dep[i].file)))
            BAD("line %zu: an image it names has no image line", g_dep[i].line);
    if (!dep_name(rel)) BAD("the artifact has no image line");
    free(buf);
#undef BAD
    if (objc_set_string(&a->artifact_name, dep_name(rel))) return objc_fail(a, "out-of-memory", NULL, 0, "dependency map");
    return OBJC_OK;
}

/* Image K's load D by the dependency map: 1 with FOUND set, 0 when it is recorded as an error or, weak and missing,
 * is nothing dyld needs (the closure goes on without it), or OBJC_CANNOT_MEASURE. */
static int mapped_dependency(ObjcAnalysis *a, size_t k, const ObjcDylib *d, const char *rroot, const char *rel, char found[PATH_MAX]) {
    const char *loader = k ? a->shipped[k - 1].path : rel, *code = NULL, *why = NULL;
    char joined[PATH_MAX], real[PATH_MAX];
    struct stat st;
    size_t i, nroot = strlen(rroot);
    for (i = 0; i < g_ndep && (strcmp(g_dep[i].loader, loader) || strcmp(g_dep[i].install, d->path)); i++) ;
    if (i == g_ndep) { code = "unmapped-dependency"; why = "not in the dependency map"; }
    else if (!strcmp(g_dep[i].status, "missing")) {
        if (!strcmp(d->how, "weak")) return 0;
        code = "missing-dependency"; why = "missing, by the dependency map";
    }
    else if (!strcmp(g_dep[i].status, "outside")) { code = "outside-dependency"; why = "resolved outside the shipped root, by the dependency map; not read"; }
    else if (!strcmp(g_dep[i].status, "unknown-context")) { code = "unknown-context-dependency"; why = "it depends on a loading context the dependency map does not know; not read"; }
    if (code) {
        objc_fail(a, code, d->slice, 0, "%s: %s", d->path, why);
        if (a->n_errors && (objc_set_string(&a->errors[a->n_errors - 1].dependency, d->path) ||
                            objc_set_string(&a->errors[a->n_errors - 1].loader, shown(loader))))
            return OBJC_CANNOT_MEASURE;
        return 0;
    }
    if (snprintf(joined, sizeof joined, "%s/%s", rroot, g_dep[i].file) >= (int)sizeof joined || !realpath(joined, real) ||
        strncmp(real, rroot, nroot) || (real[nroot] != '/' && strcmp(rroot, "/")) || stat(real, &st) != 0 || !S_ISREG(st.st_mode))
        return objc_fail(a, "malformed-dependency-map", d->slice, 0, "%s: its file is not a regular file inside the shipped root", d->path);
    snprintf(found, PATH_MAX, "%s", real);
    return 1;
}

static int shipped_closure(ObjcAnalysis *a, const char *rroot, const char *rel, int volume) {
    size_t k, i, j, nroot = strlen(rroot);
    int status = OBJC_OK;
    if (objc_strv_push(&a->image_paths, &a->n_image_paths, rel)) return objc_fail(a, "out-of-memory", NULL, 0, "image paths");
    for (k = 0; k <= a->n_shipped; k++) {   /* a->n_shipped grows as images are found */
        for (i = 0; i < image_ndylibs(a, k); i++) {
            ObjcDylib *d = image_dylib(a, k, i);
            char cands[32][PATH_MAX], found[PATH_MAX], real[PATH_MAX];
            size_t nc, c, nfound = 0;
            if (!*d->path) { status = objc_fail(a, "unsupported-dependency", d->slice, 0, "(malformed) (%s)", d->how); continue; }
            if (system_path(d->path)) continue;
            if (strcmp(d->how, "load") && strcmp(d->how, "reexport") && (!g_dep_sha[0] || strcmp(d->how, "weak"))) {
                status = objc_fail(a, "unsupported-dependency", d->slice, 0, "%s (%s): a shipped image loaded %s may not be loaded, or loaded late",
                                   d->path, d->how, d->how);
                continue;
            }
            if (g_dep_sha[0]) {
                int m = mapped_dependency(a, k, d, rroot, rel, found);
                if (m == OBJC_CANNOT_MEASURE) { status = OBJC_CANNOT_MEASURE; continue; }
                if (m == 0) continue;
                if (!strcmp(found, a->artifact_path)) continue;
                for (j = 0; j < a->n_shipped && strcmp(a->shipped[j].abs, found); j++) ;
                if (j < a->n_shipped) continue;
                if (add_shipped(a, k, d, found, rroot)) status = OBJC_CANNOT_MEASURE;
                if (status && a->n_shipped == SHIPPED_MAX) return status;
                continue;
            }
            if (candidates(a, k, d->path, cands, &nc, 32, volume ? rroot : NULL)) { status = OBJC_CANNOT_MEASURE; continue; }
            for (c = 0; c < nc; c++) {
                struct stat st;
                if (volume) {
                    int e = rooted_resolve(rroot, cands[c], real, sizeof real);
                    if (e == ENOENT) continue;
                    if (e) {
                        if (e == EXDEV) status = objc_fail(a, "escaping-dependency", d->slice, 0, "%s: %s climbs above the root", d->path, cands[c]);
                        else if (e == ELOOP) status = objc_fail(a, "escaping-dependency", d->slice, 0, "%s: %s passes through more than 32 symbolic links", d->path, cands[c]);
                        else status = objc_fail(a, "escaping-dependency", d->slice, 0, "%s: %s does not resolve inside the volume root: %s", d->path, cands[c], strerror(e));
                        nfound = (size_t)-1;
                        break;
                    }
                } else {
                    if (lstat(cands[c], &st) != 0 || !realpath(cands[c], real)) continue;
                    if (strncmp(real, rroot, nroot) || (real[nroot] != '/' && strcmp(rroot, "/"))) {
                        status = objc_fail(a, "escaping-dependency", d->slice, 0, "%s: %s is outside the shipped root", d->path, cands[c]);
                        nfound = (size_t)-1;
                        break;
                    }
                }
                if (stat(real, &st) != 0 || !S_ISREG(st.st_mode)) continue;
                if (nfound && strcmp(found, real)) {
                    status = objc_fail(a, "ambiguous-dependency", d->slice, 0, "%s: found as %s and as %s", d->path, found, real);
                    nfound = (size_t)-1;
                    break;
                }
                snprintf(found, sizeof found, "%s", real); nfound = 1;
            }
            if (nfound == (size_t)-1) continue;
            if (!nfound) { status = objc_fail(a, "missing-dependency", d->slice, 0, "%s: not found inside the shipped root", d->path); continue; }
            if (!strcmp(found, a->artifact_path)) continue;
            for (j = 0; j < a->n_shipped && strcmp(a->shipped[j].abs, found); j++) ;
            if (j < a->n_shipped) continue;
            if (add_shipped(a, k, d, found, rroot)) status = OBJC_CANNOT_MEASURE;
            if (status && a->n_shipped == SHIPPED_MAX) return status;
        }
    }
    /* One class, one definition: which of two the runtime uses is not measured. */
    for (i = 0; i < a->n_evidence; i++) {
        const ObjcEvidence *x = &a->evidence[i];
        if (x->kind != OBJC_EV_CLASS_DEF || !x->name || !a->n_shipped) continue;
        for (j = i + 1; j < a->n_evidence; j++) {
            const ObjcEvidence *y = &a->evidence[j];
            if (y->kind == OBJC_EV_CLASS_DEF && y->name && !strcmp(x->name, y->name))
                status = objc_fail(a, "ambiguous-class", NULL, 0, "class %s is defined by both %s and %s", x->name,
                                   shown(a->image_paths[x->image]), shown(a->image_paths[y->image]));
        }
    }
    return status;
}

/* ---- canonical JSON output ------------------------------------------------------------------ */

typedef struct { char *b; size_t n, cap; int bad; char why[256]; } Out;

static void put(Out *o, const char *s, size_t k) {
    if (o->bad) return;
    if (o->n + k + 1 > o->cap) {
        size_t c = o->cap ? o->cap : 1 << 16;
        char *g;
        while (c < o->n + k + 1) c *= 2;
        if (!(g = realloc(o->b, c))) { o->bad = 1; snprintf(o->why, sizeof o->why, "out of memory"); return; }
        o->b = g; o->cap = c;
    }
    memcpy(o->b + o->n, s, k); o->n += k; o->b[o->n] = 0;
}
static void raw(Out *o, const char *s) { put(o, s, strlen(s)); }
static void fmt(Out *o, const char *f, ...) __attribute__((format(printf, 2, 3)));
static void fmt(Out *o, const char *f, ...) {
    char buf[512];
    va_list ap;
    int k;
    va_start(ap, f); k = vsnprintf(buf, sizeof buf, f, ap); va_end(ap);
    if (k < 0 || k >= (int)sizeof buf) { o->bad = 1; snprintf(o->why, sizeof o->why, "format overflow"); return; }
    put(o, buf, (size_t)k);
}

static void jstr(Out *o, const char *s) {
    const unsigned char *p;
    if (!s) { raw(o, "null"); return; }
    if (!objc_utf8_ok((const unsigned char *)s)) {
        o->bad = 1; snprintf(o->why, sizeof o->why, "malformed UTF-8 in a reported string");
        return;
    }
    raw(o, "\"");
    for (p = (const unsigned char *)s; *p; p++) {
        if (*p == '"') raw(o, "\\\"");
        else if (*p == '\\') raw(o, "\\\\");
        else if (*p == '\n') raw(o, "\\n");
        else if (*p == '\t') raw(o, "\\t");
        else if (*p < 0x20) fmt(o, "\\u%04x", *p);
        else put(o, (const char *)p, 1);
    }
    raw(o, "\"");
}
static void key(Out *o, const char *k, int first) { if (!first) raw(o, ", "); jstr(o, k); raw(o, ": "); }
static void kstr(Out *o, const char *k, const char *v, int first) { key(o, k, first); jstr(o, v); }
static void kaddr(Out *o, const char *k, uint64_t v, int first) { char b[32]; snprintf(b, sizeof b, "0x%llx", (unsigned long long)v); kstr(o, k, b, first); }

static const char *BOUNDARY =
    "The x86_64 slice of the artifact, read as bytes: conventional Objective-C metadata; objc2 0.6 "
    "CACHED_SEL/CACHED_CLASS statics and their fetch sites; literal sel_registerName/sel_getUid/"
    "NSSelectorFromString/objc_getClass-family producers; every call or jump to objc_msgSend, its _stret/"
    "_fpret/Super forms, objc_alloc and the objc_opt entry points, with receiver/selector/argument operands "
    "and BOOL path conditions from per-function value propagation over direct branches. Receivers close "
    "by measurement, the reviewed binding receipt, R2 type evidence, R3 positional evidence, a provider body's source receipt or downcast "
    "refinement; availability "
    "is the floor runtime capture (10.9.5) with the R1 root-method witness and cluster witnesses; guards "
    "need a measured respondsToSelector: and a reviewed build-bound record.";

#define LIMIT_ALONE "the shipped closure is the artifact alone: a non-system dependency is cannot-measure"
static const char *LIMITS[] = {
    "switch arms reached only through a jump table start with every value unknown",
    "a call a compiler merged from several paths' sends is read once per incoming path only when its block is entered "
    "by direct edges alone and every path names its selector and receiver; its result closes only when every path's does, alike",
    "code holding a frame address is assumed never to write below it",
    "a selector spilled to the frame is followed across a for-in loop's calls on the NSFastEnumeration contract: "
    "countByEnumeratingWithState:objects:count: writes only the state and buffer it is given",
    "a struct-returning send writes only its result, at most the largest every declaration and implementation of its "
    "selector returns in memory, as its encoding lays out",
    "no interprocedural tracking: results of out-of-line wrappers are unknown",
    "a super send closes only when its objc_super names a reference slot of a class the artifact defines",
    "classes made or reparented at run time (objc_allocateClassPair and its family) are refused by the reader, not modelled",
    "R1 on a receiver of unknown class counts the classes the artifact defines and those its captured dependencies bring; "
    "classes loaded later (bundles, plug-ins, input methods) are not measured",
    "dynamic method resolution and message forwarding on the floor are not modelled",
    "only the x86_64 slice is read; i386 is refused",
    "a send closed by R2, R3 or downcast does not close the sends that use its result; R3 closes only the sends a row names",
    "a send closed by a source receipt rests on the compiler's line-table attribution of its call instruction",
    LIMIT_ALONE,
    "a provider's registration is attested from its archive member's bytes, relocation targets and strings; "
    "its add-only runtime behaviour is the provider's own tested claim, not re-derived here",
    "a function's bytes after its last reachable terminator are data when no way in is found, as drydock-objc(1) "
    "describes under Proven tails; ways in it does not model are not known to be compiler-generated",
};

/* ---- objc-api scoped deviations ------------------------------------------------------------
 * --exceptions FILE lists, one per line, "EVIDENCE<TAB>RECORD_ID<TAB>REVIEW_REASON": the reviewed
 * exception records that INGREDIENTS.md "- objc-api:<glob>: evidence=<file>#<id> <reason>"
 * declarations name for this artifact (scripts/assert_binary_compatible.sh resolves and scopes them
 * through the common deviation parser and matcher). EVIDENCE is schema 1, {"schema": 1, "kind":
 * "objc-exceptions", "records": [...]}, and the record with RECORD_ID has exactly these keys:
 *   id, artifact_glob             the record's own artifact scope, an fnmatch(3) glob that must
 *                                 also match the artifact path relative to --root and may not be
 *                                 wildcards alone
 *   class, kind, selector         the API: receiver class or null, "+"/"-" or null, selector; no
 *                                 wildcard characters
 *   finding {id, site, function}  the finding's deterministic id, site and function (or null)
 *   evidence {artifact_sha256, build_evidence_sha256, source_revision, patches_sha256}
 *                                 this artifact's digest, and the build evidence's digest and
 *                                 source identity, or null where this run has none
 *   basis {kind, proof}           kind guard, fallback, false-positive, or spi for an spi finding alone, with its proof
 *   reviewer, review_reason, retire_when   non-empty; review_reason is the declared reason
 * Anything else -- a missing, unknown or empty key, a wildcard, another basis, a reason that is not
 * the declared one, an absent record -- is cannot-measure. A record applies only to a blocking
 * (unsupported, unresolved or spi) finding that matches every field; nothing else inherits it. The
 * finding keeps its verdict and is marked with the record id; strict mode no longer counts it as
 * blocking; the report lists every declared record with what it applied to, and stderr says so.
 *
 * A record with "record": "tail-excuse" is a tail excuse instead (report.h ObjcTailExcuse), with exactly
 *   record, id                    as above
 *   artifact_glob                 one literal path: no wildcard characters and no backslash
 *   symbol                        the one non-debug symbol naming the function F; no wildcard characters
 *   function_sha256               the lowercase hex SHA-256 of F's bytes [F, end), end F's next function start
 *   basis {kind, proof}           kind prover-limit, with its proof
 *   reviewer, review_reason, retire_when   as above
 *   unreached_other {count, statement}   optional: the count (above 0) of F's prefix code no path reaches that is
 *                                 not padding, and its reviewer's judgement of that code
 * and two such records naming one symbol for one artifact are cannot-measure. It
 * waives the lea-taint walk for F's tail alone (macho-reader.c tail_excuses), and only while the unreached other code
 * is exactly the declared count (0 without one); the report and stderr say what it applied to, the walk's refusal it
 * waived, with the prefix code no path reaches and the other tails it keeps proven (a list that may over-attribute but
 * never under-attributes: retiring any one excuse a tail names re-blocks it), or why not.
 *
 * A record with "record": "spi-method" excuses every spi send of one method in one artifact, with exactly
 *   record, id                    as above
 *   artifact_glob                 one literal path, as a tail excuse's
 *   class, kind, selector         the class that implements the method, or, where a class is itself undeclared, that class
 *                                 (ObjcFinding.spi_owner); the kind sent, "+" or "-"; the selector; no wildcard characters
 *   overlay {name, manifest_sha256}   the overlay whose facts made the finding
 *   basis {kind, proof}           kind spi, with its proof
 *   reviewer, review_reason, retire_when   as above
 * It names no site and no artifact digest, so it holds across rebuilds, until the overlay's manifest changes. It applies to
 * no finding that several classes' methods answer. Any other "record" value is cannot-measure. */
typedef struct {
    char *evidence, *id, *reason, *glob, *cls, *kind, *sel, *fid, *site, *fn, *asha, *besha, *srcrev, *patches;
    char *basis, *proof, *reviewer, *retire, sha[65];
    char **applied; size_t n_applied;
    char *symbol, *fsha;           /* a tail excuse's; NULL for an objc-api record */
    int other; char *other_stmt;   /* a tail excuse's declared unreached other code: its count, why its reviewer judged it */
    ObjcTailExcuse *tail;          /* its entry in the analysis, or NULL when its artifact_glob does not match */
    char *overlay, *pin;           /* an spi-method record's overlay and its manifest's SHA-256; NULL for the others */
} ObjcException;
static ObjcException *g_exc;
static size_t g_nexc;
static int g_have_exceptions;

static char *dup_or_null(const char *s) { return s ? strdup(s) : NULL; }
static int has_wildcard(const char *s) { return strpbrk(s, "*?[") != NULL; }
static int nonempty(const json_t *d, const char *k) { const char *s = str(d, k); return s && *s; }
/* A JSON string, or null when null_ok: 1 when well-formed, the value in *out (NULL for null). */
static int str_or_null(const json_t *d, const char *k, int null_ok, const char **out) {
    const json_t *v = member(d, k);
    *out = NULL;
    if (json_is_string(v) && *json_string_value(v)) { *out = json_string_value(v); return 1; }
    return null_ok && json_is_null(v);
}
static int same(const char *x, const char *y) { return (!x && !y) || (x && y && !strcmp(x, y)); }

static int hex_sha256(const char *h) { return strlen(h) == 64 && strspn(h, "0123456789abcdef") == 64; }

static int load_tail_excuse(ObjcAnalysis *a, ObjcException *e, const json_t *r) {
    const json_t *ba, *uo;
    const char *g, *h;
    if (only_keys_as(a, "malformed-exception", r, "tail excuse record", KEYS("record", "id", "artifact_glob", "symbol", "function_sha256", "basis", "reviewer", "review_reason", "retire_when", "unreached_other")))
        return OBJC_CANNOT_MEASURE;
    if ((uo = member(r, "unreached_other"))) {
        const json_t *n = member(uo, "count");
        if (only_keys_as(a, "malformed-exception", uo, "tail excuse unreached_other", KEYS("count", "statement"))) return OBJC_CANNOT_MEASURE;
        if (!json_is_integer(n) || json_integer_value(n) < 1 || json_integer_value(n) > INT_MAX || !nonempty(uo, "statement"))
            return objc_fail(a, "malformed-exception", NULL, 0, "%s#%s: unreached_other declares a count above 0 and a statement", e->evidence, e->id);
        e->other = (int)json_integer_value(n);
        if (!(e->other_stmt = strdup(S(uo, "statement")))) return objc_fail(a, "out-of-memory", NULL, 0, "exceptions");
    }
    if (!nonempty(r, "artifact_glob") || !nonempty(r, "symbol") || !nonempty(r, "function_sha256") || !nonempty(r, "reviewer") ||
        !nonempty(r, "review_reason") || !nonempty(r, "retire_when") || !(ba = obj(r, "basis")))
        return objc_fail(a, "malformed-exception", NULL, 0, "%s#%s: a required field is missing, empty or of the wrong type", e->evidence, e->id);
    if (only_keys_as(a, "malformed-exception", ba, "tail excuse basis", KEYS("kind", "proof"))) return OBJC_CANNOT_MEASURE;
    if (!nonempty(ba, "kind") || !nonempty(ba, "proof") || strcmp(S(ba, "kind"), "prover-limit"))
        return objc_fail(a, "malformed-exception", NULL, 0, "%s#%s: a tail excuse's basis is prover-limit, with its proof", e->evidence, e->id);
    h = S(r, "function_sha256");
    if (!hex_sha256(h))
        return objc_fail(a, "malformed-exception", NULL, 0, "%s#%s: function_sha256 is not a lowercase hex SHA-256", e->evidence, e->id);
    g = S(r, "artifact_glob");
    if (has_wildcard(g) || strchr(g, '\\') || has_wildcard(S(r, "symbol")))
        return objc_fail(a, "malformed-exception", NULL, 0, "%s#%s: a wildcard scope or symbol; a tail excuse names one artifact and one function", e->evidence, e->id);
    if (strcmp(S(r, "review_reason"), e->reason))
        return objc_fail(a, "malformed-exception", NULL, 0, "%s#%s: its review_reason is not the declared reason \"%s\"", e->evidence, e->id, e->reason);
    e->glob = strdup(g); e->symbol = strdup(S(r, "symbol")); e->fsha = strdup(h);
    e->basis = dup_or_null(S(ba, "kind")); e->proof = dup_or_null(S(ba, "proof"));
    e->reviewer = dup_or_null(str(r, "reviewer")); e->retire = dup_or_null(str(r, "retire_when"));
    if (!e->glob || !e->symbol || !e->fsha || !e->basis || !e->proof || !e->reviewer || !e->retire)
        return objc_fail(a, "out-of-memory", NULL, 0, "exceptions");
    return OBJC_OK;
}

static int load_spi_method(ObjcAnalysis *a, ObjcException *e, const json_t *r) {
    const json_t *ba, *ov;
    const char *g, *kind;
    if (only_keys_as(a, "malformed-exception", r, "spi-method record", KEYS("record", "id", "artifact_glob", "class", "kind", "selector", "overlay", "basis", "reviewer", "review_reason", "retire_when")))
        return OBJC_CANNOT_MEASURE;
    if (!nonempty(r, "artifact_glob") || !nonempty(r, "class") || !nonempty(r, "kind") || !nonempty(r, "selector") || !nonempty(r, "reviewer") ||
        !nonempty(r, "review_reason") || !nonempty(r, "retire_when") || !(ov = obj(r, "overlay")) || !(ba = obj(r, "basis")))
        return objc_fail(a, "malformed-exception", NULL, 0, "%s#%s: a required field is missing, empty or of the wrong type", e->evidence, e->id);
    if (only_keys_as(a, "malformed-exception", ov, "spi-method overlay", KEYS("name", "manifest_sha256")) ||
        only_keys_as(a, "malformed-exception", ba, "spi-method basis", KEYS("kind", "proof")))
        return OBJC_CANNOT_MEASURE;
    if (!nonempty(ov, "name") || !nonempty(ov, "manifest_sha256") || !hex_sha256(S(ov, "manifest_sha256")))
        return objc_fail(a, "malformed-exception", NULL, 0, "%s#%s: its overlay is not a name and a lowercase hex SHA-256", e->evidence, e->id);
    if (!is(ba, "kind", "spi") || !nonempty(ba, "proof"))
        return objc_fail(a, "malformed-exception", NULL, 0, "%s#%s: an spi-method record's basis is spi, with its proof", e->evidence, e->id);
    kind = S(r, "kind");
    if (strcmp(kind, "+") && strcmp(kind, "-"))
        return objc_fail(a, "malformed-exception", NULL, 0, "%s#%s: kind %s is not + or -", e->evidence, e->id, kind);
    g = S(r, "artifact_glob");
    if (has_wildcard(g) || strchr(g, '\\') || has_wildcard(S(r, "class")) || has_wildcard(S(r, "selector")))
        return objc_fail(a, "malformed-exception", NULL, 0, "%s#%s: a wildcard scope or API; an spi-method record names one artifact and one method", e->evidence, e->id);
    if (strcmp(S(r, "review_reason"), e->reason))
        return objc_fail(a, "malformed-exception", NULL, 0, "%s#%s: its review_reason is not the declared reason \"%s\"", e->evidence, e->id, e->reason);
    e->glob = strdup(g); e->cls = strdup(S(r, "class")); e->kind = strdup(kind); e->sel = strdup(S(r, "selector"));
    e->overlay = strdup(S(ov, "name")); e->pin = strdup(S(ov, "manifest_sha256")); e->basis = strdup(S(ba, "kind"));
    e->proof = strdup(S(ba, "proof")); e->reviewer = strdup(S(r, "reviewer")); e->retire = strdup(S(r, "retire_when"));
    if (!e->glob || !e->cls || !e->kind || !e->sel || !e->overlay || !e->pin || !e->basis || !e->proof || !e->reviewer || !e->retire)
        return objc_fail(a, "out-of-memory", NULL, 0, "exceptions");
    return OBJC_OK;
}

static int load_exception(ObjcAnalysis *a, ObjcException *e, const json_t *r) {
    const json_t *fd, *ev, *ba;
    const char *cls, *kind, *fn, *besha, *srcrev, *patches;
    const char *g;
    if (member(r, "record")) {
        if (is(r, "record", "spi-method")) return load_spi_method(a, e, r);
        if (!is(r, "record", "tail-excuse"))
            return objc_fail(a, "malformed-exception", NULL, 0, "%s#%s: record is neither tail-excuse nor spi-method", e->evidence, e->id);
        return load_tail_excuse(a, e, r);
    }
    if (only_keys_as(a, "malformed-exception", r, "objc-api exception record", KEYS("id", "artifact_glob", "class", "kind", "selector", "finding", "evidence", "basis", "reviewer", "review_reason", "retire_when")))
        return OBJC_CANNOT_MEASURE;
    if (!nonempty(r, "artifact_glob") || !nonempty(r, "selector") || !nonempty(r, "reviewer") || !nonempty(r, "review_reason") ||
        !nonempty(r, "retire_when") || !str_or_null(r, "class", 1, &cls) || !str_or_null(r, "kind", 1, &kind) ||
        !(fd = obj(r, "finding")) || !(ev = obj(r, "evidence")) || !(ba = obj(r, "basis")))
        return objc_fail(a, "malformed-exception", NULL, 0, "%s#%s: a required field is missing, empty or of the wrong type", e->evidence, e->id);
    if (only_keys_as(a, "malformed-exception", fd, "objc-api exception finding", KEYS("id", "site", "function")) ||
        only_keys_as(a, "malformed-exception", ev, "objc-api exception evidence", KEYS("artifact_sha256", "build_evidence_sha256", "source_revision", "patches_sha256")) ||
        only_keys_as(a, "malformed-exception", ba, "objc-api exception basis", KEYS("kind", "proof")))
        return OBJC_CANNOT_MEASURE;
    if (!nonempty(fd, "id") || !nonempty(fd, "site") || !str_or_null(fd, "function", 1, &fn) || !nonempty(ev, "artifact_sha256") ||
        !str_or_null(ev, "build_evidence_sha256", 1, &besha) || !str_or_null(ev, "source_revision", 1, &srcrev) ||
        !str_or_null(ev, "patches_sha256", 1, &patches) || !nonempty(ba, "kind") || !nonempty(ba, "proof"))
        return objc_fail(a, "malformed-exception", NULL, 0, "%s#%s: its finding, evidence or basis is incomplete", e->evidence, e->id);
    if (strcmp(S(ba, "kind"), "guard") && strcmp(S(ba, "kind"), "fallback") && strcmp(S(ba, "kind"), "false-positive") &&
        strcmp(S(ba, "kind"), "spi"))
        return objc_fail(a, "malformed-exception", NULL, 0, "%s#%s: basis %s is not guard, fallback, false-positive or spi", e->evidence, e->id, S(ba, "kind"));
    if (kind && strcmp(kind, "+") && strcmp(kind, "-"))
        return objc_fail(a, "malformed-exception", NULL, 0, "%s#%s: kind %s is not + or -", e->evidence, e->id, kind);
    g = S(r, "artifact_glob");
    if (strspn(g, "*?[]/") == strlen(g) || has_wildcard(S(r, "selector")) || (cls && has_wildcard(cls)))
        return objc_fail(a, "malformed-exception", NULL, 0, "%s#%s: a wildcard scope or API; a record names one artifact and one finding", e->evidence, e->id);
    if (strcmp(S(r, "review_reason"), e->reason))
        return objc_fail(a, "malformed-exception", NULL, 0, "%s#%s: its review_reason is not the declared reason \"%s\"", e->evidence, e->id, e->reason);
    e->glob = strdup(g); e->cls = dup_or_null(cls); e->kind = dup_or_null(kind); e->sel = dup_or_null(str(r, "selector"));
    e->fid = dup_or_null(str(fd, "id")); e->site = dup_or_null(str(fd, "site")); e->fn = dup_or_null(fn);
    e->asha = dup_or_null(str(ev, "artifact_sha256")); e->besha = dup_or_null(besha); e->srcrev = dup_or_null(srcrev);
    e->patches = dup_or_null(patches); e->basis = dup_or_null(str(ba, "kind")); e->proof = dup_or_null(str(ba, "proof"));
    e->reviewer = dup_or_null(str(r, "reviewer")); e->retire = dup_or_null(str(r, "retire_when"));
    if (!e->glob || (cls && !e->cls) || (kind && !e->kind) || !e->sel || !e->fid || !e->site || (fn && !e->fn) || !e->asha ||
        (besha && !e->besha) || (srcrev && !e->srcrev) || (patches && !e->patches) || !e->basis || !e->proof || !e->reviewer ||
        !e->retire)
        return objc_fail(a, "out-of-memory", NULL, 0, "exceptions");
    return OBJC_OK;
}

/* E's record, from the evidence document DOC its line names. */
static int exception_from(ObjcAnalysis *a, ObjcException *e, const json_t *doc) {
    const json_t *r, *rec = NULL;
    size_t ri;
    if (objc_file_sha256(e->evidence, e->sha)) return objc_fail(a, "unreadable-input", NULL, 0, "objc-api evidence %s", e->evidence);
    if (only_keys_as(a, "malformed-exception", doc, "objc-api evidence", KEYS("schema", "kind", "records"))) return OBJC_CANNOT_MEASURE;
    if (!objc_jis_int(member(doc, "schema"), 1) || !is(doc, "kind", "objc-exceptions") || !arr(doc, "records"))
        return objc_fail(a, "malformed-exception", NULL, 0, "%s: not schema-1 objc-exceptions", e->evidence);
    json_array_foreach(arr(doc, "records"), ri, r) {
        if (!json_is_object(r) || !str(r, "id")) return objc_fail(a, "malformed-exception", NULL, 0, "%s: a record without an id", e->evidence);
        if (!strcmp(S(r, "id"), e->id)) {
            if (rec) return objc_fail(a, "malformed-exception", NULL, 0, "%s: record %s appears twice", e->evidence, e->id);
            rec = r;
        }
    }
    if (!rec) return objc_fail(a, "malformed-exception", NULL, 0, "%s has no record %s", e->evidence, e->id);
    if (load_exception(a, e, rec)) return OBJC_CANNOT_MEASURE;
    return OBJC_OK;
}

static int load_exceptions(ObjcAnalysis *a, const char *list) {
    FILE *f = fopen(list, "r");
    char line[8192];
    if (!f) return objc_fail(a, "unreadable-input", NULL, 0, "exceptions %s: %s", list, strerror(errno));
    g_have_exceptions = 1;
    while (fgets(line, sizeof line, f)) {
        char *t1, *t2, *nl;
        ObjcException *e;
        json_t *doc;
        int rc;
        size_t n = strlen(line);
        if (!n || line[n - 1] != '\n' || !(t1 = strchr(line, '\t')) || !(t2 = strchr(t1 + 1, '\t')) || strchr(t2 + 1, '\t')) {
            fclose(f); return objc_fail(a, "malformed-input", NULL, 0, "exceptions %s: a line is not EVIDENCE<TAB>ID<TAB>REASON", list);
        }
        nl = line + n - 1; *nl = 0; *t1 = 0; *t2 = 0;
        if (!*line || !t1[1] || !t2[1] || !objc_utf8_ok((const unsigned char *)line) || !objc_utf8_ok((const unsigned char *)t2 + 1)) {
            fclose(f); return objc_fail(a, "malformed-input", NULL, 0, "exceptions %s: an empty or malformed field", list);
        }
        if (!(g_exc = realloc(g_exc, (g_nexc + 1) * sizeof *g_exc))) { fclose(f); return objc_fail(a, "out-of-memory", NULL, 0, "exceptions"); }
        e = &g_exc[g_nexc++];
        memset(e, 0, sizeof *e);
        e->evidence = strdup(line); e->id = strdup(t1 + 1); e->reason = strdup(t2 + 1);
        if (!e->evidence || !e->id || !e->reason) { fclose(f); return objc_fail(a, "out-of-memory", NULL, 0, "exceptions"); }
        if (!(doc = read_json(a, e->evidence, JSON_MAX, "objc-api evidence"))) { fclose(f); return OBJC_CANNOT_MEASURE; }
        rc = exception_from(a, e, doc);
        json_decref(doc);
        if (rc) { fclose(f); return rc; }
    }
    if (ferror(f)) { fclose(f); return objc_fail(a, "unreadable-input", NULL, 0, "exceptions %s", list); }
    fclose(f);
    return OBJC_OK;
}

/* The tail excuses whose artifact_glob matches the artifact, for the reader, before any image is read. */
static ObjcTailExcuse *g_tx;
static int g_tx_scoped;   /* every tail excuse was scoped; else one without a tail was never evaluated */
static int scope_tail_excuses(ObjcAnalysis *a, const char *rel) {
    size_t k, n = 0;
    for (k = 0; k < g_nexc; k++) if (g_exc[k].symbol) n++;
    if (!n) { g_tx_scoped = 1; return OBJC_OK; }
    if (!(g_tx = calloc(n, sizeof *g_tx))) return objc_fail(a, "out-of-memory", NULL, 0, "exceptions");
    for (k = 0; k < g_nexc; k++) {
        ObjcException *e = &g_exc[k];
        size_t j;
        if (!e->symbol || fnmatch(e->glob, rel, 0)) continue;
        for (j = 0; j < a->n_tail_excuses; j++)
            if (!strcmp(g_tx[j].symbol, e->symbol))
                return objc_fail(a, "malformed-exception", NULL, 0, "%s#%s: two tail excuses, %s and %s, name %s for this artifact",
                                 e->evidence, e->id, g_tx[j].id, e->id, e->symbol);
        e->tail = &g_tx[a->n_tail_excuses++];
        e->tail->id = e->id; e->tail->symbol = e->symbol; e->tail->sha256 = e->fsha; e->tail->declared_other = e->other;
    }
    a->tail_excuses = g_tx;
    g_tx_scoped = 1;
    return OBJC_OK;
}

static void say_tail_excuse(const ObjcException *e) {
    const ObjcTailExcuse *t = e->tail;
    if (t && t->applied) {
        fprintf(stderr, "objc-compat: deviation: %s applies to the tail of %s at 0x%llx (0x%llx, %s, reviewed by %s): %s; "
                        "it waives the walk's %s at 0x%llx; its prefix leaves unreached ", e->id, e->symbol, (unsigned long long)t->fn,
                (unsigned long long)t->start, e->basis, e->reviewer, e->reason, t->rule, (unsigned long long)t->sink);
        if (t->other) fprintf(stderr, "padding %d, other %d, the first at 0x%llx, as the record declares: %s", t->padding, t->other,
                              (unsigned long long)t->first_other, e->other_stmt);
        else fprintf(stderr, "padding %d, other 0", t->padding);
        fprintf(stderr, "; it also proves %zu other tail%s\n", t->n_also, t->n_also == 1 ? "" : "s");
    } else if (t && t->why_not && !strcmp(t->why_not, "unreached-other")) {
        fprintf(stderr, "objc-compat: deviation: %s applies to no tail (unreached-other: ", e->id);
        if (t->other < 0) fprintf(stderr, "undecidable");
        else fprintf(stderr, "%d, the first at 0x%llx", t->other, (unsigned long long)t->first_other);
        fprintf(stderr, ", where the record declares %d)\n", t->declared_other);
    } else
        fprintf(stderr, "objc-compat: deviation: %s applies to no tail (%s%s%s)\n", e->id,
                !t ? (g_tx_scoped ? "its artifact_glob does not match this artifact" : "not-evaluated") : t->why_not ? t->why_not : "not-evaluated",
                t && *t->disprovers ? ": " : "", t ? t->disprovers : "");
}

static int blocks(const ObjcFinding *f) {
    return !f->deviation && (f->verdict == OBJC_UNSUPPORTED || f->verdict == OBJC_UNRESOLVED || f->verdict == OBJC_SPI);
}

static int excuse(ObjcAnalysis *a, ObjcException *e, ObjcFinding *f) {
    if (objc_set_string(&f->deviation, e->id) || objc_strv_push(&e->applied, &e->n_applied, f->id))
        return objc_fail(a, "out-of-memory", NULL, 0, "exceptions");
    fprintf(stderr, "objc-compat: deviation: %s applies to %s (%s, %s, reviewed by %s): %s\n", e->id, f->id,
            objc_verdict_name(f->verdict), e->basis, e->reviewer, e->reason);
    return OBJC_OK;
}

/* Whether spi-method record E names the method, or the message to an undeclared class, that finding F is for. */
static int names_spi(const ObjcException *e, const ObjcFinding *f) {
    return f->verdict == OBJC_SPI && same(f->spi_owner, e->cls) && same(f->spi_kind, e->kind) && same(f->spi_selector, e->sel) &&
           same(f->spi_overlay, e->overlay);
}

static int apply_spi_method(ObjcAnalysis *a, ObjcException *e, const char *rel) {
    int scoped = fnmatch(e->glob, rel, 0) == 0, pinned = 0, named = 0;
    size_t i;
    for (i = 0; i < a->n_overlays; i++)
        if (!strcmp(a->overlays[i].name, e->overlay) && !strcmp(a->overlays[i].manifest_sha256, e->pin)) pinned = 1;
    for (i = 0; scoped && pinned && i < a->n_findings; i++) {
        ObjcFinding *f = &a->findings[i];
        if (!names_spi(e, f)) continue;
        named = 1;
        if (blocks(f) && excuse(a, e, f)) return OBJC_CANNOT_MEASURE;
    }
    if (!e->n_applied)
        fprintf(stderr, "objc-compat: deviation: %s applies to no blocking finding (%s)\n", e->id,
                !scoped ? "its artifact_glob does not match this artifact" : !pinned ? "its overlay pin is not this run's" :
                named ? "another record already covers the method it names" : "no spi finding is the method it names");
    return OBJC_OK;
}

/* Mark each blocking finding that a record names exactly; say what applied. */
static int apply_exceptions(ObjcAnalysis *a, const char *rel, const char *be_sha) {
    size_t i, k;
    for (k = 0; k < g_nexc; k++) {
        ObjcException *e = &g_exc[k];
        int scoped = fnmatch(e->glob, rel, 0) == 0;
        if (e->symbol) continue;
        if (e->overlay) { if (apply_spi_method(a, e, rel)) return OBJC_CANNOT_MEASURE; continue; }
        int digest = same(e->asha, a->artifact_sha256) && same(e->besha, be_sha) && same(e->srcrev, a->be_source_revision) &&
                     same(e->patches, a->be_patches_sha256);
        for (i = 0; scoped && digest && i < a->n_findings; i++) {
            ObjcFinding *f = &a->findings[i];
            const ObjcSend *s = &a->sends[f->send];
            const ObjcEvidence *ev = &a->evidence[s->evidence];
            char site[32];
            if (!blocks(f) || (!strcmp(e->basis, "spi") && f->verdict != OBJC_SPI)) continue;
            snprintf(site, sizeof site, "0x%llx", (unsigned long long)ev->address);
            if (strcmp(f->id, e->fid) || strcmp(site, e->site) || !same(ev->function, e->fn) || !same(s->selector, e->sel) ||
                !same(s->receiver, e->cls) || !same(s->method_kind, e->kind))
                continue;
            if (excuse(a, e, f)) return OBJC_CANNOT_MEASURE;
        }
        if (!e->n_applied)
            fprintf(stderr, "objc-compat: deviation: %s applies to no blocking finding (%s)\n", e->id,
                    !scoped ? "its artifact_glob does not match this artifact" : !digest ? "its evidence digests are not this build's"
                                                                                       : "no blocking finding is the one it names");
    }
    return OBJC_OK;
}

static void write_deviations(Out *o) {
    size_t k, i;
    key(o, "deviations", 0); raw(o, "[");
    for (k = 0; k < g_nexc; k++) {
        const ObjcException *e = &g_exc[k];
        raw(o, k ? ",\n  " : "\n  ");
        if (e->symbol) {
            const ObjcTailExcuse *t = e->tail;
            char buf[64];
            raw(o, "{"); kstr(o, "id", e->id, 1); kstr(o, "record", "tail-excuse", 0); kstr(o, "evidence_sha256", e->sha, 0);
            kstr(o, "artifact_glob", e->glob, 0); kstr(o, "symbol", e->symbol, 0); kstr(o, "function_sha256", e->fsha, 0);
            kstr(o, "basis", e->basis, 0); kstr(o, "proof", e->proof, 0); kstr(o, "reviewer", e->reviewer, 0);
            kstr(o, "review_reason", e->reason, 0); kstr(o, "retire_when", e->retire, 0);
            kstr(o, "outcome", t && t->applied ? "applied" : "not-applied", 0);
            if (t && t->applied) {
                key(o, "tail", 0); raw(o, "{");
                snprintf(buf, sizeof buf, "0x%llx", (unsigned long long)t->fn); kstr(o, "function", buf, 1);
                snprintf(buf, sizeof buf, "0x%llx", (unsigned long long)t->start); kstr(o, "start", buf, 0);
                kstr(o, "waived_rule", t->rule, 0);
                snprintf(buf, sizeof buf, "0x%llx", (unsigned long long)t->sink); kstr(o, "waived_sink", buf, 0);
                key(o, "unreached_padding", 0); fmt(o, "%d", t->padding);
                key(o, "unreached_other", 0); fmt(o, "%d", t->other);
                snprintf(buf, sizeof buf, "0x%llx", (unsigned long long)t->first_other);
                kstr(o, "first_unreached_other", t->other > 0 ? buf : NULL, 0);
                kstr(o, "unreached_other_statement", e->other_stmt, 0);
                key(o, "also_proves_count", 0); fmt(o, "%zu", t->n_also);
                key(o, "also_proves", 0); raw(o, "[");
                for (i = 0; i < t->n_also; i++) {
                    raw(o, i ? ", {" : "{");
                    snprintf(buf, sizeof buf, "0x%llx", (unsigned long long)t->also[i][0]); kstr(o, "function", buf, 1);
                    snprintf(buf, sizeof buf, "0x%llx", (unsigned long long)t->also[i][1]); kstr(o, "start", buf, 0);
                    raw(o, "}");
                }
                raw(o, "]}");
            } else {
                kstr(o, "reason", !t ? (g_tx_scoped ? "artifact-glob-mismatch" : "not-evaluated") : t->why_not ? t->why_not : "not-evaluated", 0);
                if (t && *t->disprovers) kstr(o, "disprovers", t->disprovers, 0);
                if (t && t->why_not && !strcmp(t->why_not, "unreached-other")) {
                    key(o, "unreached_other", 0); if (t->other < 0) raw(o, "null"); else fmt(o, "%d", t->other);
                    snprintf(buf, sizeof buf, "0x%llx", (unsigned long long)t->first_other);
                    kstr(o, "first_unreached_other", t->other > 0 ? buf : NULL, 0);
                    key(o, "declared_unreached_other", 0); fmt(o, "%d", t->declared_other);
                }
            }
            raw(o, "}");
            continue;
        }
        raw(o, "{"); kstr(o, "id", e->id, 1);
        if (e->overlay) kstr(o, "record", "spi-method", 0);
        kstr(o, "evidence_sha256", e->sha, 0); kstr(o, "artifact_glob", e->glob, 0);
        if (e->overlay) {
            kstr(o, "class", e->cls, 0); kstr(o, "kind", e->kind, 0); kstr(o, "selector", e->sel, 0);
            key(o, "overlay", 0); raw(o, "{"); kstr(o, "name", e->overlay, 1); kstr(o, "manifest_sha256", e->pin, 0); raw(o, "}");
        }
        kstr(o, "basis", e->basis, 0); kstr(o, "proof", e->proof, 0); kstr(o, "reviewer", e->reviewer, 0);
        kstr(o, "review_reason", e->reason, 0); kstr(o, "retire_when", e->retire, 0);
        key(o, "applied_to", 0); raw(o, "[");
        for (i = 0; i < e->n_applied; i++) { if (i) raw(o, ", "); jstr(o, e->applied[i]); }
        raw(o, "]}");
    }
    raw(o, "]");
}

#define R1_RISK "R1 closes a reviewed root-selector send on a receiver of unknown class from the witness's measured " \
    "method existence, only when every class the artifact defines has an NSObject or NSProxy root and every dependency " \
    "is in the floor capture (closure_class_roots); that receiver could be an instance of one of these floor classes, " \
    "which do not resolve the root selectors"

static void write_report(Out *o, ObjcAnalysis *a, const char *mode, const char *artifact_rel,
                         const char *manifest_sha, const RefInputs *ref_inputs, const char *be_path,
                         const char *be_sha, const char *analyzer_id, int complete, int volume) {
    size_t i, j;
    size_t closed[OBJC_ORIGINS] = {0}, verdicts[6] = {0}, r1 = 0;
    raw(o, "{"); key(o, "schema", 1); raw(o, "1");
    kstr(o, "mode", mode, 0);
    key(o, "complete_within_boundary", 0); raw(o, complete ? "true" : "false");
    if (volume) kstr(o, "root_kind", "volume", 0);
    kstr(o, "observation_boundary", BOUNDARY, 0);
    key(o, "limits", 0); raw(o, "[");
    for (i = 0; i < sizeof LIMITS / sizeof *LIMITS; i++) {
        if (i) raw(o, ", ");
        /* A report of one image keeps its bytes; a shipped closure says what it is and what it exempts. */
        if (a->n_shipped && !strcmp(LIMITS[i], LIMIT_ALONE)) {
            if (g_dep_sha[0])
                jstr(o, "the shipped closure is the artifact and the non-system images it loads, where the dependency map "
                        "resolves them; one the map does not find inside the root, or loaded lazy or upward, is cannot-measure, "
                        "and a weak load the map finds missing is no load");
            else
                jstr(o, "the shipped closure is the artifact and the non-system images it loads, found inside the shipped root "
                        "through @rpath, @loader_path and @executable_path; one missing, outside the root, found twice, or loaded "
                        "weak, lazy or upward is cannot-measure");
            if (volume) { raw(o, ", "); jstr(o, "absolute paths were resolved inside the root as installed at /"); }
            for (j = 0; j < a->n_shipped; j++) {
                char buf[4096];
                snprintf(buf, sizeof buf, "shipped image %s (sha256 %s) is measured by its interface: its classes, categories, "
                         "methods and loads close the artifact's sends into it; its own code is not read, exempt by these pinned bytes",
                         shown(a->shipped[j].path), a->shipped[j].sha256);
                raw(o, ", "); jstr(o, buf);
            }
        } else jstr(o, LIMITS[i]);
    }
    if (a->own) {
        raw(o, ", "); jstr(o, "a send closed by the artifact's own source has the static type that source gives its receiver: a wrong type or cast there is believed, as is an object passed as id<P> that lacks a method P requires");
        raw(o, ", "); jstr(o, "the own source is taken from the object files that the .dSYM was made from: where one was rebuilt after the link, its types are another build's, and nothing here shows it");
        raw(o, ", "); jstr(o, "both sends of d[x][y] stay open: they share one place, and the own source can't tell them apart");
    }
    if (a->map) {
        raw(o, ", ");
        jstr(o, "undecoded bytes are cleared only where their object file shows the assembler fixed them and they name "
                "nothing outside that object's section");
    }
    for (i = 0; i < a->n_overlays; i++) {
        char buf[1024];
        snprintf(buf, sizeof buf, "overlay %s: methods added at run time are not in its facts, classes only the images it replaces defined are not "
                 "supported, and a method is public only when its own Headers, the 10.9 SDK or a protocol they adopt declares it on the receiver's "
                 "class or an ancestor", a->overlays[i].name);
        raw(o, ", "); jstr(o, buf);
    }
    raw(o, "]");
    /* The R1 amendment's accepted residual risk, present whenever a reviewed witness loaded. */
    key(o, "accepted_residual_risk", 0); raw(o, "[");
    if (a->n_r1_exceptions) {
        const char *frs = NULL;
        for (i = 0; i < ref_inputs->name.n; i++)
            if (!strcmp(ref_inputs->name.v[i], "floor-runtime.tsv"))
                frs = ref_inputs->sha256.v[i];
        raw(o, "{"); kstr(o, "kind", "r1-root-method-witness", 1);
        key(o, "witness", 0); raw(o, "{");
        kstr(o, "os", a->runtime_os, 1); kstr(o, "build", a->runtime_build, 0); kstr(o, "arch", a->runtime_arch, 0);
        kstr(o, "floor_runtime_sha256", frs, 0); kstr(o, "tool_source_sha256", a->runtime_tool_sha256, 0);
        raw(o, "}");
        key(o, "root_selectors", 0); raw(o, "[");
        for (i = 0; i < a->n_manifest_roots; i++) { if (i) raw(o, ", "); jstr(o, a->manifest_roots[i]); }
        raw(o, "]");
        key(o, "non_implementing_floor_classes", 0); raw(o, "[");
        for (i = 0; i < a->n_r1_exceptions; i++) { if (i) raw(o, ", "); jstr(o, a->r1_exceptions[i]); }
        raw(o, "]");
        key(o, "per_selector", 0); raw(o, "[");
        /* One entry per selector and set: a one-kind record (+class) splits its selector in two, the
         * recorded kind with its subset and the other kind with the six. */
        for (i = 0, j = 0; i < a->n_manifest_roots; i++) {
            const char *rec = objc_r1_subset_kinds(a, a->manifest_roots[i]), *p;
            const char *groups[2];
            size_t g, ng = 0;
            if (!rec || !strcmp(rec, "+-")) groups[ng++] = "+-";
            else { groups[ng++] = "+"; groups[ng++] = "-"; }
            for (g = 0; g < ng; g++) {
                char set[2048];
                if (j++) raw(o, ", ");
                raw(o, "{"); kstr(o, "selector", a->manifest_roots[i], 1);
                key(o, "kinds", 0); raw(o, "[");
                for (p = groups[g]; *p; p++) { char one[2] = {*p, 0}; if (p != groups[g]) raw(o, ", "); jstr(o, one); }
                raw(o, "]");
                key(o, "non_implementing_floor_classes", 0); raw(o, "[");
                objc_r1_selector_exceptions(a, groups[g][1] ? NULL : groups[g], a->manifest_roots[i], set, sizeof set);
                for (p = set; *p; ) {
                    size_t len = strcspn(p, " ");
                    char c[256];
                    snprintf(c, sizeof c, "%.*s", (int)len, p);
                    if (p != set) raw(o, ", ");
                    jstr(o, c);
                    p += len + (p[len] == ' ');
                }
                raw(o, "]}");
            }
        }
        raw(o, "]");
        if (a->n_overlays) {
            key(o, "derived_from_overlays", 0); raw(o, "[");
            for (i = 0; i < a->n_overlays; i++) {
                if (i) raw(o, ", ");
                raw(o, "{"); kstr(o, "overlay", a->overlays[i].name, 1);
                key(o, "non_implementing_classes", 0); raw(o, "[");
                for (j = 0; j < a->overlays[i].n_root_exceptions; j++) { if (j) raw(o, ", "); jstr(o, a->overlays[i].root_exceptions[j]); }
                raw(o, "]}");
            }
            raw(o, "]");
        }
        kstr(o, "risk", a->n_overlays ? R1_RISK "; an overlay's classes and the ones listed under it are derived from its images' metadata, not "
             "measured on the floor" : R1_RISK, 0);
        raw(o, "}");
    }
    raw(o, "]");
    /* The measured fact R1 (b) rests on: the closure's own classes and their roots (classify.c). */
    key(o, "closure_class_roots", 0); raw(o, "{");
    for (i = 0, j = 0; i < a->n_evidence; i++) if (a->evidence[i].kind == OBJC_EV_CLASS_DEF) j++;
    key(o, "defined_classes", 1); fmt(o, "%zu", j);
    key(o, "roots", 0); raw(o, "{");
    for (i = 0; i < 2; i++) {
        const char *r = i ? "NSProxy" : "NSObject";
        size_t k, n = 0;
        for (k = 0; k < a->n_class_roots; k++) if (!strcmp(strchr(a->class_roots[k], '\t') + 1, r)) n++;
        key(o, r, !i); fmt(o, "%zu", n);
    }
    raw(o, "}");
    for (i = 0, j = 0; i < a->n_errors; i++) if (a->errors[i].code && !strcmp(a->errors[i].code, "runtime-class-creation")) j++;
    key(o, "runtime_class_creation_sites", 0); fmt(o, "%zu", j);
    key(o, "uncaptured_dependencies", 0); raw(o, "[");
    for (i = 0; i < a->n_uncaptured_deps; i++) { if (i) raw(o, ", "); jstr(o, a->uncaptured_deps[i]); }
    raw(o, "]");
    key(o, "blocking", 0); raw(o, "[");
    for (i = 0; i < a->n_roots_blocking; i++) { if (i) raw(o, ", "); jstr(o, a->roots_blocking[i]); }
    raw(o, "]");
    key(o, "r1_unknown_receivers", 0); raw(o, a->r1_unknown ? "true" : "false");
    raw(o, "}");
    key(o, "inputs", 0); raw(o, "{");
    key(o, "artifact", 1); raw(o, "{"); kstr(o, "path", artifact_rel, 1); kstr(o, "sha256", a->artifact_sha256, 0); raw(o, "}");
    if (a->n_shipped) {
        key(o, "shipped_images", 0); raw(o, "[");
        for (i = 0; i < a->n_shipped; i++) {
            if (i) raw(o, ", ");
            raw(o, "{"); kstr(o, "path", shown(a->shipped[i].path), 1); kstr(o, "sha256", a->shipped[i].sha256, 0); raw(o, "}");
        }
        raw(o, "]");
    }
    /* No absolute path: the root, reference directory and evidence location differ between hosts
     * and clones, while the artifact path relative to the root and every hash do not. */
    key(o, "references", 0); raw(o, "{"); kstr(o, "manifest_sha256", manifest_sha[0] ? manifest_sha : NULL, 1);
    key(o, "files", 0); raw(o, "[");
    for (i = 0; i < ref_inputs->name.n; i++) {
        if (i) raw(o, ", ");
        raw(o, "{"); kstr(o, "name", ref_inputs->name.v[i], 1); kstr(o, "sha256", ref_inputs->sha256.v[i], 0); raw(o, "}");
    }
    raw(o, "]}");
    if (a->n_overlays) {
        key(o, "overlays", 0); raw(o, "[");
        for (i = 0; i < a->n_overlays; i++) {
            if (i) raw(o, ", ");
            raw(o, "{"); kstr(o, "name", a->overlays[i].name, 1); kstr(o, "manifest_sha256", a->overlays[i].manifest_sha256, 0);
            key(o, "files", 0); raw(o, "[");
            for (j = 0; j < OBJC_OVERLAY_FILES; j++) {
                if (j) raw(o, ", ");
                raw(o, "{"); kstr(o, "name", objc_overlay_file[j], 1); kstr(o, "sha256", a->overlays[i].file_sha256[j], 0); raw(o, "}");
            }
            raw(o, "]}");
        }
        raw(o, "]");
    }
    key(o, "build_evidence", 0);
    if (be_path) { raw(o, "{"); kstr(o, "sha256", be_sha, 1);
                   kstr(o, "source_revision", a->be_source_revision, 0); kstr(o, "patches_sha256", a->be_patches_sha256, 0);
                   kstr(o, "features", a->be_features, 0); raw(o, "}"); }
    else raw(o, "null");
    if (a->src_sha256) { key(o, "source_receipt", 0); raw(o, "{"); kstr(o, "sha256", a->src_sha256, 1); raw(o, "}"); }
    if (a->map) { key(o, "link_map", 0); raw(o, "{"); kstr(o, "sha256", a->link_map_sha256, 1); raw(o, "}"); }
    if (a->dsym) { key(o, "dsym", 0); raw(o, "{"); kstr(o, "sha256", a->dsym->sha256, 1); raw(o, "}"); }
    if (a->own && a->own->sha256[0]) {
        const ObjcOwnSource *own = a->own;
        key(o, "own_source_receipt", 0); raw(o, "{"); kstr(o, "sha256", own->sha256, 1);
        key(o, "bound", 0); if (own->measured) fmt(o, "%zu", own->nbound); else raw(o, "null");
        key(o, "unbound", 0);
        if (own->measured) {
            raw(o, "[");
            for (i = 0; i < own->nunbound; i++) {
                if (i) raw(o, ", ");
                raw(o, "{"); kstr(o, "name", own->unbound[i].name, 1); kstr(o, "reason", own->unbound[i].reason, 0); raw(o, "}");
            }
            raw(o, "]");
        } else raw(o, "null");
        key(o, "closed", 0); fmt(o, "%zu", own->closed); raw(o, "}");
    }
    if (g_dep_sha[0]) { key(o, "dependency_map", 0); raw(o, "{"); kstr(o, "sha256", g_dep_sha, 1); raw(o, "}"); }
    kstr(o, "analyzer", analyzer_id, 0);
    kstr(o, "reader_profile", "objc2-0.6 caches; objc_msgSend family; x86_64", 0);
    key(o, "providers", 0); raw(o, "[");
    for (i = 0; i < a->n_providers; i++) {
        const ObjcProvider *p = &a->providers[i];
        if (i) raw(o, ", ");
        raw(o, "{"); kstr(o, "provider_id", p->provider_id, 1); kstr(o, "declaration_sha256", p->declaration_sha256, 0);
        kstr(o, "archive_sha256", p->archive_sha256, 0); raw(o, "}");
    }
    raw(o, "]");
    raw(o, "}");
    /* Artifacts: the one measured artifact, its dependencies, raw observations and the tallies. */
    for (i = 0; i < a->n_findings; i++) {
        const ObjcFinding *f = &a->findings[i];
        verdicts[f->verdict]++;
        closed[a->sends[f->send].origin]++;
        r1 += f->r1;
    }
    key(o, "artifacts", 0); raw(o, "[{");
    kstr(o, "path", artifact_rel, 1); kstr(o, "sha256", a->artifact_sha256, 0);
    key(o, "slices", 0); raw(o, a->n_evidence || a->n_dylibs ? "[\"x86_64\"]" : "[]");
    key(o, "dependencies", 0); raw(o, "[");
    for (i = 0; i < a->n_dylibs; i++) {
        const char *role = a->rt_image_role ? objc_floor_role(a, a->dylibs[i].path) : NULL;
        if (!role && a->n_shipped && !system_path(a->dylibs[i].path)) role = "shipped";
        raw(o, i ? ",\n    " : "\n    ");
        raw(o, "{"); kstr(o, "path", a->dylibs[i].path, 1); kstr(o, "load", a->dylibs[i].how, 0);
        kstr(o, "floor_runtime", role ? role : "not-captured", 0); raw(o, "}");
    }
    raw(o, "]");
    key(o, "uncovered_units", 0);
    if (a->uncovered_measured) {
        raw(o, "[");
        for (i = 0; i < a->n_uncovered_units; i++) { if (i) raw(o, ", "); jstr(o, a->uncovered_units[i]); }
        raw(o, "]");
    } else raw(o, "null");
    key(o, "providers", 0); raw(o, "[");
    for (i = 0; i < a->n_providers; i++) {
        const ObjcProvider *p = &a->providers[i];
        raw(o, i ? ",\n    " : "\n    ");
        raw(o, "{"); kstr(o, "provider_id", p->provider_id, 1); kstr(o, "status", p->active ? "active" : "inactive", 0);
        if (p->constructor) kaddr(o, "constructor", p->constructor, 0); else kstr(o, "constructor", NULL, 0);
        key(o, "verified_atoms", 0); fmt(o, "%zu", p->verified);
        kstr(o, "reason", p->reason, 0); raw(o, "}");
    }
    raw(o, "]");
    key(o, "observations", 0); raw(o, "[");
    for (i = 0, j = 0; i < a->n_evidence; i++) {
        const ObjcEvidence *e = &a->evidence[i];
        const char *sel = NULL, *kind = NULL;
        size_t sends = 0, k;
        if (e->kind == OBJC_EV_SEL_CACHE) { sel = e->selector; kind = "sel-cache"; }
        else if (e->kind == OBJC_EV_SEL_REGISTER) { sel = e->selector; kind = "sel-register"; }
        else if (e->kind == OBJC_EV_SELREF) { sel = e->selector; kind = "selref"; }
        else if (e->kind == OBJC_EV_DISPATCH_CALL && e->arg.form == OBJC_VAL_SEL_NSSTRING && e->arg.text) { sel = e->arg.text; kind = "selector-argument"; }
        if (!sel) continue;
        for (k = 0; k < a->n_sends; k++) if (a->sends[k].selector && !strcmp(a->sends[k].selector, sel)) sends++;
        raw(o, j++ ? ",\n    " : "\n    ");
        raw(o, "{"); kaddr(o, "address", e->address, 1); kstr(o, "kind", kind, 0); kstr(o, "selector", sel, 0);
        key(o, "sends_with_selector", 0); fmt(o, "%zu", sends);
        kstr(o, "later_in_newer_sdk", a->nw_later_sel ? objc_map_get(a->nw_later_sel, sel) : NULL, 0);
        raw(o, "}");
    }
    raw(o, "]");
    key(o, "summary", 0); raw(o, "{");
    key(o, "sends", 1); fmt(o, "%zu", a->n_sends);
    key(o, "verdicts", 0); raw(o, "{");
    for (i = 0; i < (a->n_overlays ? 6 : 5); i++) { key(o, objc_verdict_name((ObjcVerdict)i), !i); fmt(o, "%zu", verdicts[i]); }
    raw(o, "}");
    key(o, "receiver_closure", 0); raw(o, "{");
    key(o, "open", 1); fmt(o, "%zu", closed[OBJC_ORIGIN_OPEN]);
    key(o, "measured", 0); fmt(o, "%zu", closed[OBJC_ORIGIN_MEASURED]);
    key(o, "receipt", 0); fmt(o, "%zu", closed[OBJC_ORIGIN_RECEIPT]);
    key(o, "R2", 0); fmt(o, "%zu", closed[OBJC_ORIGIN_R2]);
    key(o, "downcast", 0); fmt(o, "%zu", closed[OBJC_ORIGIN_DOWNCAST]);
    key(o, "source", 0); fmt(o, "%zu", closed[OBJC_ORIGIN_SOURCE]);
    key(o, "R3", 0); fmt(o, "%zu", closed[OBJC_ORIGIN_R3]);
    if (a->own) { key(o, "own-source", 0); fmt(o, "%zu", closed[OBJC_ORIGIN_OWN_SOURCE]); }
    raw(o, "}");
    key(o, "R1", 0); fmt(o, "%zu", r1);
    key(o, "unused_type_evidence", 0); raw(o, "[");
    for (i = 0, j = 0; i < a->n_types; i++) if (!a->types[i].used) { if (j++) raw(o, ", "); jstr(o, a->types[i].id); }
    raw(o, "]");
    key(o, "unused_position_evidence", 0); raw(o, "[");
    for (i = 0, j = 0; i < a->n_positions; i++) if (!a->positions[i].used) { if (j++) raw(o, ", "); jstr(o, a->positions[i].id); }
    raw(o, "]");
    key(o, "unused_guard_records", 0); raw(o, "[");
    for (i = 0, j = 0; i < a->n_guards; i++) if (!a->guards[i].used) { if (j++) raw(o, ", "); jstr(o, a->guards[i].id); }
    raw(o, "]");
    for (i = 0, j = 0; i < a->n_providers; i++) j |= a->providers[i].own_absent;
    if (j) {
        key(o, "unused_super_fallbacks", 0); raw(o, "[");
        for (i = 0, j = 0; i < a->n_providers; i++) {
            const ObjcProvider *p = &a->providers[i];
            size_t k;
            for (k = 0; k < p->n_fallbacks; k++) {
                char buf[1024];
                if (p->fallbacks[k].used) continue;
                if (j++) raw(o, ", ");
                snprintf(buf, sizeof buf, "%s:%s", p->fallbacks[k].impl_symbol, p->fallbacks[k].selector);
                jstr(o, buf);
            }
        }
        raw(o, "]");
    }
    key(o, "undecoded_code_bytes", 0); fmt(o, "%llu", (unsigned long long)a->limit_undecoded_bytes);
    if (a->map) { key(o, "undecoded_code_bytes_attested", 0); fmt(o, "%llu", (unsigned long long)a->limit_undecoded_attested); }
    raw(o, "}}");
    /* Each shipped image: what loads it and how, its own loads, and its classes; its code is not read. */
    for (i = 0; i < a->n_shipped; i++) {
        const ObjcShipped *d = &a->shipped[i];
        raw(o, ",\n  {"); kstr(o, "path", shown(d->path), 1); kstr(o, "sha256", d->sha256, 0);
        key(o, "slices", 0); raw(o, "[\"x86_64\"]");
        kstr(o, "loaded_by", shown(a->image_paths[d->loader]), 0); kstr(o, "load", d->how, 0); kstr(o, "install_name", d->install, 0);
        key(o, "dependencies", 0); raw(o, "[");
        for (j = 0; j < d->n_dylibs; j++) {
            const char *role = a->rt_image_role ? objc_floor_role(a, d->dylibs[j].path) : NULL;
            if (!role && !system_path(d->dylibs[j].path)) role = "shipped";
            raw(o, j ? ",\n    " : "\n    ");
            raw(o, "{"); kstr(o, "path", d->dylibs[j].path, 1); kstr(o, "load", d->dylibs[j].how, 0);
            kstr(o, "floor_runtime", role ? role : "not-captured", 0); raw(o, "}");
        }
        raw(o, "]");
        key(o, "defined_classes", 0); fmt(o, "%zu", d->classes);
        kstr(o, "own_code", "not read: exempt by its pinned bytes", 0);
        raw(o, "}");
    }
    raw(o, "]");
    key(o, "findings", 0); raw(o, "[");
    for (i = 0; i < a->n_findings; i++) {
        const ObjcFinding *f = &a->findings[i];
        const ObjcSend *s = &a->sends[f->send];
        const ObjcEvidence *e = &a->evidence[s->evidence];
        raw(o, i ? ",\n  " : "\n  ");
        raw(o, "{"); kstr(o, "id", f->id, 1); kstr(o, "path", artifact_rel, 0);
        if (a->n_shipped) kstr(o, "image", f->image ? shown(a->image_paths[f->image - 1]) : NULL, 0);
        kstr(o, "slice", e->slice, 0);
        kaddr(o, "site", e->address, 0);
        if (e->incoming) kaddr(o, "incoming", e->incoming, 0); else kstr(o, "incoming", NULL, 0);
        kstr(o, "function", e->function, 0);
        kstr(o, "evidence_kind", e->name, 0);
        kstr(o, "receiver", s->receiver, 0);
        key(o, "alternatives", 0);
        if (f->alternatives) {
            char *t = strdup(f->alternatives), *w, *save = NULL;
            int first = 1;
            raw(o, "[");
            for (w = t ? strtok_r(t, " ", &save) : NULL; w; w = strtok_r(NULL, " ", &save)) { if (!first) raw(o, ", "); jstr(o, w); first = 0; }
            raw(o, "]");
            free(t);
        } else raw(o, "[]");
        kstr(o, "method_kind", s->method_kind, 0); kstr(o, "selector", s->selector, 0);
        kstr(o, "framework", f->framework, 0);
        kstr(o, "source_provenance", s->provenance, 0);
        kstr(o, "receiver_closure", f->closure, 0);
        kstr(o, "receiver_basis", s->basis, 0);
        key(o, "r1", 0); raw(o, f->r1 ? "true" : "false");
        kstr(o, "verdict", objc_verdict_name(f->verdict), 0);
        kstr(o, "proof", f->proof, 0);
        if (f->deviation) kstr(o, "deviation", f->deviation, 0);
        raw(o, "}");
    }
    raw(o, "]");
    if (g_have_exceptions) write_deviations(o);
    key(o, "errors", 0); raw(o, "[");
    for (i = 0; i < a->n_errors; i++) {
        raw(o, i ? ",\n  " : "\n  ");
        raw(o, "{"); kstr(o, "code", a->errors[i].code, 1); kstr(o, "slice", a->errors[i].slice, 0);
        kaddr(o, "address", a->errors[i].address, 0); kstr(o, "detail", a->errors[i].detail, 0);
        if (a->errors[i].dependency) { kstr(o, "dependency", a->errors[i].dependency, 0); kstr(o, "loader", a->errors[i].loader, 0); }
        raw(o, "}");
    }
    raw(o, "]}\n");
}

/* Exclusive, atomic, durable: a temporary beside the destination, then link(2). */
static int publish(const char *dest, const Out *o) {
    char dir[PATH_MAX], tmp[PATH_MAX];
    const char *slash = strrchr(dest, '/'), *base = slash ? slash + 1 : dest;
    int fd;
    size_t off = 0;
    if (slash) snprintf(dir, sizeof dir, "%.*s", (int)(slash - dest), dest); else snprintf(dir, sizeof dir, ".");
    if (!*dir) snprintf(dir, sizeof dir, "/");
    if (snprintf(tmp, sizeof tmp, "%s/.%s.tmp.XXXXXX", dir, base) >= (int)sizeof tmp) return -1;
    if ((fd = mkstemp(tmp)) < 0) { fprintf(stderr, "objc-compat: cannot create a temporary in %s: %s\n", dir, strerror(errno)); return -1; }
    while (off < o->n) {
        ssize_t w = write(fd, o->b + off, o->n - off);
        if (w < 0 && errno == EINTR) continue;
        if (w <= 0) { fprintf(stderr, "objc-compat: writing %s: %s\n", tmp, strerror(errno)); close(fd); unlink(tmp); return -1; }
        off += (size_t)w;
    }
    if (fsync(fd) != 0 || close(fd) != 0) { fprintf(stderr, "objc-compat: flushing %s: %s\n", tmp, strerror(errno)); unlink(tmp); return -1; }
    if (link(tmp, dest) != 0) { fprintf(stderr, "objc-compat: %s: %s (not replaced)\n", dest, strerror(errno)); unlink(tmp); return -1; }
    unlink(tmp);
    return 0;
}

/* ---- subcommands ---------------------------------------------------------------------------------- */

/* Parse "--name value" pairs into vals (in the order of names); 2 on misuse. */
static int pairs(int argc, char **argv, const char **names, size_t n, const char **vals, const char *what) {
    int i;
    size_t k;
    for (k = 0; k < n; k++) vals[k] = NULL;
    for (i = 1; i < argc; i += 2) {
        for (k = 0; k < n && strcmp(argv[i], names[k]); k++) ;
        if (k == n || i + 1 >= argc || !*argv[i + 1] || vals[k]) { fprintf(stderr, "objc-compat %s: unknown, repeated or empty option %s\n", what, argv[i]); return 2; }
        vals[k] = argv[i + 1];
    }
    return 0;
}

static void say_errors(const ObjcAnalysis *a) {
    size_t k;
    for (k = 0; k < a->n_errors; k++)
        fprintf(stderr, "objc-compat: %s: %s\n", a->errors[k].code, a->errors[k].detail ? a->errors[k].detail : "");
}

static int control_free(const char *s) {
    for (; *s; s++) if ((unsigned char)*s < 0x20 || *s == 0x7f) return 0;
    return 1;
}

/* ---- overlays (report.h ObjcOverlay) ------------------------------------------------------------- */

#define MOV "malformed-overlay"
static int overlay_keys(ObjcAnalysis *a, const json_t *d, const char *where, const char *const *keys, size_t n) {
    size_t i;
    if (!json_is_object(d)) return objc_fail(a, MOV, NULL, 0, "%s is not an object", where);
    if (only_keys_as(a, MOV, d, where, keys, n)) return OBJC_CANNOT_MEASURE;
    for (i = 0; i < n; i++) if (!member(d, keys[i])) return objc_fail(a, MOV, NULL, 0, "%s: no %s", where, keys[i]);
    return OBJC_OK;
}
/* D's K: a list of non-empty strings, each once and in byte order when SORTED, into V and N unless V is NULL. */
static int overlay_strings(ObjcAnalysis *a, const json_t *d, const char *where, const char *k, int sorted, char ***v, size_t *n) {
    const json_t *l = arr(d, k), *x;
    const char *last = NULL;
    size_t i;
    if (!l) return objc_fail(a, MOV, NULL, 0, "%s: %s is not a list", where, k);
    json_array_foreach(l, i, x) {
        const char *s = json_string_value(x);
        if (!s || !*s || (sorted && last && strcmp(last, s) >= 0))
            return objc_fail(a, MOV, NULL, 0, "%s: %s is not a list of non-empty strings%s", where, k, sorted ? ", each once, sorted" : "");
        if (v && objc_strv_push(v, n, s)) return objc_fail(a, "out-of-memory", NULL, 0, "overlay");
        last = s;
    }
    return OBJC_OK;
}
static int overlay_image(ObjcAnalysis *a, const json_t *e, const char *where, ObjcOverlay *ov) {
    static const char *const IMAGE[] = { "id", "install_name", "uuid", "x86_64_sha256", "replaces", "origin", "file_sha256" };
    int added = is(e, "origin", "floor-added");
    ObjcOverlayImage *g;
    size_t i;
    if (overlay_keys(a, e, where, IMAGE, added ? 7 : 6)) return OBJC_CANNOT_MEASURE;
    if (!has_text(e, "id") || !has_text(e, "install_name") || S(e, "install_name")[0] != '/' || !has_text(e, "uuid") ||
        !hex64(S(e, "x86_64_sha256")) || (!added && !is(e, "origin", "payload")) || (added && !hex64(S(e, "file_sha256"))) ||
        !(json_is_null(member(e, "replaces")) || (!added && is(e, "replaces", S(e, "id")))))
        return objc_fail(a, MOV, NULL, 0, "%s: %s is not {id, install_name, uuid, x86_64_sha256, replaces, origin}, with the file_sha256 of a floor-added "
                         "image and its own id or null in replaces", where, S(e, "install_name") ? S(e, "install_name") : "an image");
    for (i = 0; i < ov->n_images; i++)
        if (!strcmp(ov->images[i].id, S(e, "id")) || !strcmp(ov->images[i].install_name, S(e, "install_name")))
            return objc_fail(a, MOV, NULL, 0, "%s: image %s (%s) is listed twice", where, S(e, "id"), S(e, "install_name"));
    if (!(g = realloc(ov->images, (ov->n_images + 1) * sizeof *g))) return objc_fail(a, "out-of-memory", NULL, 0, "overlay");
    ov->images = g; g = &g[ov->n_images++]; memset(g, 0, sizeof *g);
    g->floor_added = added;
    if (objc_set_string(&g->id, S(e, "id")) || objc_set_string(&g->install_name, S(e, "install_name")) || objc_set_string(&g->uuid, S(e, "uuid")) ||
        objc_set_string(&g->replaces, S(e, "replaces")))
        return objc_fail(a, "out-of-memory", NULL, 0, "overlay");
    return OBJC_OK;
}
/* PATH's lines, a first one starting with # aside; -1 when it cannot be read or its last line has no end. */
static long long overlay_rows(const char *path) {
    FILE *f = fopen(path, "rb");
    long long n = 0;
    int c, last = '\n', first = f ? getc(f) : EOF;
    if (!f) return -1;
    for (c = first; c != EOF; c = getc(f)) { n += c == '\n'; last = c; }
    if (ferror(f) || last != '\n') n = -1;
    fclose(f);
    return n > 0 && first == '#' ? n - 1 : n;
}
/* The number of PATH's first line that is not UTF-8, or 0. */
static long long overlay_bad_line(const char *path) {
    FILE *f = fopen(path, "rb");
    char *line = NULL;
    size_t cap = 0;
    long long n = 0, bad = 0;
    while (f && !bad && getline(&line, &cap, f) > 0) { n++; if (!objc_utf8_ok((const unsigned char *)line)) bad = n; }
    free(line);
    if (f) fclose(f);
    return bad;
}
static int overlay_files(ObjcAnalysis *a, const json_t *m, const char *where, ObjcOverlay *ov) {
    const json_t *l = arr(m, "files"), *e;
    Strv listed = { NULL, 0 };
    size_t ei, k;
    int rc = OBJC_OK;
    if (json_array_size(l) != OBJC_OVERLAY_FILES) return objc_fail(a, MOV, NULL, 0, "%s: files does not list three files", where);
    json_array_foreach(l, ei, e) {
        const json_t *rows;
        char fp[PATH_MAX], got[65];
        struct stat st;
        long long n;
        if (overlay_keys(a, e, where, KEYS("name", "sha256", "rows"))) { rc = OBJC_CANNOT_MEASURE; break; }
        rows = member(e, "rows");
        for (k = 0; k < OBJC_OVERLAY_FILES && !is(e, "name", objc_overlay_file[k]); k++) ;
        if (k == OBJC_OVERLAY_FILES || ov->file_sha256[k] || !hex64(S(e, "sha256")) || !json_is_integer(rows)) {
            rc = objc_fail(a, MOV, NULL, 0, "%s: files is not one {name, sha256, rows} each for %s, %s and %s", where, objc_overlay_file[0],
                           objc_overlay_file[1], objc_overlay_file[2]);
            break;
        }
        if (snprintf(fp, sizeof fp, "%s/%s", ov->dir, objc_overlay_file[k]) >= (int)sizeof fp || lstat(fp, &st) != 0 || !S_ISREG(st.st_mode))
            rc = objc_fail(a, MOV, NULL, 0, "overlay %s/%s is missing or not a regular file", ov->name, objc_overlay_file[k]);
        else if (objc_file_sha256(fp, got) || strcmp(got, S(e, "sha256")))
            rc = objc_fail(a, "overlay-hash-mismatch", NULL, 0, "overlay %s/%s does not match its manifest", ov->name, objc_overlay_file[k]);
        else if ((n = overlay_rows(fp)) < 0)
            rc = objc_fail(a, MOV, NULL, 0, "overlay %s/%s: its last line is unterminated", ov->name, objc_overlay_file[k]);
        else if (n != json_integer_value(rows))
            rc = objc_fail(a, MOV, NULL, 0, "overlay %s/%s has %lld rows, its manifest says %lld", ov->name, objc_overlay_file[k], n,
                           (long long)json_integer_value(rows));
        else if ((n = overlay_bad_line(fp)))
            rc = objc_fail(a, MOV, NULL, 0, "overlay %s/%s:%lld not UTF-8", ov->name, objc_overlay_file[k], n);
        else if (objc_set_string(&ov->file_sha256[k], got) || strv_add(&listed, objc_overlay_file[k])) rc = objc_fail(a, "out-of-memory", NULL, 0, "overlay");
        if (rc) break;
    }
    if (!rc) {
        char label[PATH_MAX];
        snprintf(label, sizeof label, "overlay %s", ov->name);
        rc = unlisted_file(a, MOV, ov->dir, label, &listed);
    }
    strv_free(&listed);
    return rc;
}
static int overlay_from(ObjcAnalysis *a, const json_t *m, const char *where, const char *floor_sha, ObjcOverlay *ov) {
    static const char *const HEX[] = { "sdk_archive_sha256", "header_tree_sha256", "producer_sha256", "wrapper_sha256" };
    static const char *const TEXT[] = { "sdk_archive", "parsed_target", "clang_package" };
    const json_t *src, *hp, *pre, *mac, *e;
    uint64_t bytes;
    size_t i;
    if (overlay_keys(a, m, where, KEYS("schema", "kind", "name", "floor_manifest_sha256", "source", "images", "weak_absent", "root_exceptions", "omitted",
                                       "header_parse", "witness", "files")))
        return OBJC_CANNOT_MEASURE;
    if (!objc_jis_int(member(m, "schema"), 1) || !is(m, "kind", "objc-overlay") || !is(m, "witness", "derived"))
        return objc_fail(a, MOV, NULL, 0, "%s: not a schema-1 objc-overlay with a derived witness", where);
    if (!is(m, "name", ov->name)) return objc_fail(a, MOV, NULL, 0, "%s: its name is not its directory's", where);
    if (!hex64(S(m, "floor_manifest_sha256"))) return objc_fail(a, MOV, NULL, 0, "%s: floor_manifest_sha256 is not a SHA-256", where);
    if (strcmp(S(m, "floor_manifest_sha256"), floor_sha))
        return objc_fail(a, "stale-overlay", NULL, 0, "%s was made against reference manifest %s, not %s", where, S(m, "floor_manifest_sha256"), floor_sha);
    src = member(m, "source"); hp = member(m, "header_parse");
    if (overlay_keys(a, src, where, KEYS("input", "url", "sha256", "bytes", "packages")) ||
        overlay_keys(a, hp, where, KEYS("sdk_archive", "sdk_archive_sha256", "header_tree_sha256", "parsed_target", "producer_sha256", "wrapper_sha256",
                                        "clang_package", "headers", "prelude", "unavailable_macro")) ||
        overlay_strings(a, src, where, "packages", 0, NULL, NULL) || overlay_strings(a, hp, where, "headers", 0, NULL, NULL) ||
        overlay_strings(a, m, where, "weak_absent", 1, &ov->weak_absent, &ov->n_weak_absent) ||
        overlay_strings(a, m, where, "root_exceptions", 1, &ov->root_exceptions, &ov->n_root_exceptions) ||
        overlay_strings(a, m, where, "omitted", 1, NULL, NULL))
        return OBJC_CANNOT_MEASURE;
    if (!has_text(src, "input") || !has_text(src, "url") || !hex64(S(src, "sha256")) || !json_count(member(src, "bytes"), &bytes))
        return objc_fail(a, MOV, NULL, 0, "%s: source is not {input, url, sha256, bytes, packages}", where);
    for (i = 0; i < sizeof HEX / sizeof *HEX; i++) if (!hex64(S(hp, HEX[i]))) return objc_fail(a, MOV, NULL, 0, "%s: header_parse.%s is not a SHA-256", where, HEX[i]);
    for (i = 0; i < sizeof TEXT / sizeof *TEXT; i++) if (!has_text(hp, TEXT[i])) return objc_fail(a, MOV, NULL, 0, "%s: header_parse.%s is not text", where, TEXT[i]);
    pre = member(hp, "prelude");
    if (!json_is_null(pre) && (!exact_keys(pre, KEYS("name", "sha256")) || !has_text(pre, "name") || !hex64(S(pre, "sha256"))))
        return objc_fail(a, MOV, NULL, 0, "%s: header_parse.prelude is neither null nor {name, sha256}", where);
    mac = member(hp, "unavailable_macro");
    if (!json_is_null(mac) && (!exact_keys(mac, KEYS("header", "macro")) || !has_text(mac, "header") || !has_text(mac, "macro")))
        return objc_fail(a, MOV, NULL, 0, "%s: header_parse.unavailable_macro is neither null nor {header, macro}", where);
    if (!json_array_size(arr(m, "images"))) return objc_fail(a, MOV, NULL, 0, "%s: images is not a non-empty list", where);
    json_array_foreach(arr(m, "images"), i, e) if (overlay_image(a, e, where, ov)) return OBJC_CANNOT_MEASURE;
    return overlay_files(a, m, where, ov);
}
/* The overlay in directory DIR, made for the reference set whose manifest hashes to FLOOR_SHA, into OV: manifest.json
 * (schema 1), and the three files it lists with their SHA-256s and row counts, nothing else. reference.c reads the rows. */
static int load_overlay(ObjcAnalysis *a, const char *dir, const char *floor_sha, ObjcOverlay *ov) {
    char path[PATH_MAX], where[PATH_MAX], sha[65];
    json_t *m;
    struct stat st;
    int rc;
    memset(ov, 0, sizeof *ov);
    if (objc_set_string(&ov->dir, dir) || objc_set_string(&ov->name, strrchr(dir, '/') + 1)) return objc_fail(a, "out-of-memory", NULL, 0, "overlay");
    snprintf(where, sizeof where, "overlay %s/manifest.json", ov->name);
    if (snprintf(path, sizeof path, "%s/manifest.json", dir) >= (int)sizeof path || lstat(path, &st) != 0 || !S_ISREG(st.st_mode))
        return objc_fail(a, MOV, NULL, 0, "%s is missing or not a regular file", where);
    if (objc_file_sha256(path, sha) || objc_set_string(&ov->manifest_sha256, sha)) return objc_fail(a, "unreadable-reference", NULL, 0, "%s", where);
    if (!(m = objc_read_json_named(a, path, MANIFEST_MAX, where, MOV))) return OBJC_CANNOT_MEASURE;
    rc = overlay_from(a, m, where, floor_sha, ov);
    json_decref(m);
    return rc;
}
static int overlay_cmp(const void *x, const void *y) { return strcmp(((const ObjcOverlay *)x)->name, ((const ObjcOverlay *)y)->name); }
/* Every overlay of DIRS (absolute), sorted by name; no two share a name or an image. */
static int load_overlays(ObjcAnalysis *a, const Strv *dirs, const char *floor_sha) {
    size_t d, o, i, j;
    for (d = 0; d < dirs->n; d++) {
        ObjcOverlay ov, *g;
        int rc = load_overlay(a, dirs->v[d], floor_sha, &ov);
        for (o = 0; !rc && o < a->n_overlays; o++) {
            const ObjcOverlay *x = &a->overlays[o];
            if (!strcmp(x->name, ov.name)) rc = objc_fail(a, "malformed-input", NULL, 0, "overlay %s is given twice", ov.name);
            for (i = 0; !rc && i < x->n_images; i++)
                for (j = 0; !rc && j < ov.n_images; j++)
                    if (!strcmp(x->images[i].id, ov.images[j].id) || !strcmp(x->images[i].install_name, ov.images[j].install_name))
                        rc = objc_fail(a, "malformed-input", NULL, 0, "overlays %s and %s both have image %s (%s)", x->name, ov.name, ov.images[j].id,
                                       ov.images[j].install_name);
        }
        if (!rc && !(g = realloc(a->overlays, (a->n_overlays + 1) * sizeof *g))) rc = objc_fail(a, "out-of-memory", NULL, 0, "overlay");
        if (rc) { objc_overlay_free(&ov); return rc; }
        a->overlays = g; g[a->n_overlays++] = ov;
    }
    if (a->n_overlays) qsort(a->overlays, a->n_overlays, sizeof *a->overlays, overlay_cmp);
    return OBJC_OK;
}
/* --overlay's value, a directory the report can name, into DIRS as an absolute path; 0, or -1 after saying why. */
static int overlay_dir(const char *arg, Strv *dirs) {
    char real[PATH_MAX];
    struct stat st;
    const char *base;
    if (!realpath(arg, real) || stat(real, &st) != 0 || !S_ISDIR(st.st_mode)) { fprintf(stderr, "objc-compat: --overlay %s is not a directory\n", arg); return -1; }
    base = strrchr(real, '/') + 1;
    if (!*base || !control_free(base) || !objc_utf8_ok((const unsigned char *)base)) { fprintf(stderr, "objc-compat: --overlay %s has no name a report can carry\n", arg); return -1; }
    if (strv_add(dirs, real)) { fprintf(stderr, "objc-compat: out of memory\n"); return -1; }
    return 0;
}

static void print_errors(ObjcAnalysis *a) {
    size_t k;
    for (k = 0; k < a->n_errors; k++) fprintf(stderr, "objc-compat: %s: %s\n", a->errors[k].code, a->errors[k].detail ? a->errors[k].detail : "");
}

/* provider-link-args --prefix PREFIX --link-map FILE [--provider ID]... (scripts/objc-provider-link-args.sh). */
static int link_args_main(int argc, char **argv) {
    static const char *NAMES[] = { "--prefix", "--link-map" };
    static const char USAGE[] = "usage: objc-compat provider-link-args --prefix PREFIX --link-map FILE [--provider ID]...\n";
    const char *v[2];
    char **rest = calloc((size_t)argc + 1, sizeof *rest);
    int nrest = 0, i0, rc = 4;
    ObjcAnalysis *a = NULL;
    Strv out = { NULL, 0 }, want = { NULL, 0 }, fws = { NULL, 0 }, declared = { NULL, 0 };
    unsigned char *sel = NULL;
    size_t i, j;
    if (!rest) return 4;
    rest[nrest++] = argv[0];
    for (i0 = 1; i0 < argc; i0++) {
        if (!strcmp(argv[i0], "--provider")) {
            const char *id = i0 + 1 < argc ? argv[i0 + 1] : NULL;
            if (!id || !*id || !control_free(id) || !objc_utf8_ok((const unsigned char *)id)) {
                fprintf(stderr, "objc-compat provider-link-args: --provider takes a non-empty provider ID without control characters\n%s", USAGE);
                free(rest);
                strv_free(&want);
                return 2;
            }
            if (!strv_has(&want, id) && strv_add(&want, id)) { free(rest); strv_free(&want); return 4; }
            i0++;
        } else {
            rest[nrest++] = argv[i0];
            if (i0 + 1 < argc) rest[nrest++] = argv[++i0];
        }
    }
    if (pairs(nrest, rest, NAMES, 2, v, "provider-link-args") || !v[0] || !v[1]) {
        fputs(USAGE, stderr);
        free(rest);
        strv_free(&want);
        return 2;
    }
    free(rest);
    if (!control_free(v[0]) || !control_free(v[1]) || !objc_utf8_ok((const unsigned char *)v[0]) || !objc_utf8_ok((const unsigned char *)v[1])) {
        fprintf(stderr, "objc-compat provider-link-args: a path with a control character (CR, LF, ...) or bad UTF-8 cannot be one argument per line\n");
        strv_free(&want);
        return 2;
    }
    if (!(a = objc_analysis_create())) { strv_free(&want); return 4; }
    if (load_provider_prefix(a, v[0]) || !a->n_providers) {
        print_errors(a);
        if (!a->n_errors) fprintf(stderr, "objc-compat provider-link-args: %s declares no provider\n", v[0]);
        goto done;
    }
    if (!(sel = calloc(a->n_providers, sizeof *sel))) goto done;
    {
        int missing = 0;
        char *list;
        for (i = 0; i < a->n_providers; i++) if (strv_add(&declared, a->providers[i].provider_id)) goto done;
        if (!(list = strv_join(&declared, ", "))) goto done;
        for (i = 0; i < want.n; i++)
            if (!strv_has(&declared, want.v[i])) {
                fprintf(stderr, "objc-compat provider-link-args: %s declares no provider ID %s; it declares: %s\n", v[0], want.v[i], list);
                missing = 1;
            }
        free(list);
        if (missing) { rc = 2; goto done; }
        for (i = 0; i < a->n_providers; i++) sel[i] = !want.n || strv_has(&want, declared.v[i]);
    }
    for (i = 0; i < a->n_providers; i++) {
        const char *x = a->providers[i].archive;
        if (!control_free(x)) { rc = 2; goto done; }
        if (!strv_has(&out, x) && strv_add(&out, x)) goto done;
    }
    for (i = 0; i < a->n_providers; i++) {
        char *x = malloc(strlen(a->providers[i].root_symbol) + 9);
        int bad;
        if (!x) goto done;
        sprintf(x, "-Wl,-u,_%s", a->providers[i].root_symbol);
        bad = sel[i] && !a->providers[i].own_absent && !strv_has(&out, x) && strv_add(&out, x);
        free(x);
        if (bad) goto done;
    }
    for (i = 0; i < a->n_providers; i++)
        for (j = 0; sel[i] && j < a->providers[i].nframeworks; j++) {
            const char *f = a->providers[i].frameworks[j];
            if (!strv_has(&fws, f) && (strv_add(&fws, f) || strv_add(&out, "-framework") || strv_add(&out, f))) goto done;
        }
    if (strv_add(&out, "-Xlinker") || strv_add(&out, "-map") || strv_add(&out, "-Xlinker") || strv_add(&out, v[1])) goto done;
    for (i = 0; i < out.n; i++) printf("%s\n", out.v[i]);
    rc = fflush(stdout) || ferror(stdout) ? 4 : 0;
done:
    free(sel);
    strv_free(&out); strv_free(&want); strv_free(&fws); strv_free(&declared);
    objc_analysis_destroy(a);
    return rc;
}

/* emit-build-evidence (scripts/objc-build-evidence.sh): schema-1 evidence of what was linked. It
 * records identities, a link map it checked is this link's, and the provider link mapping it
 * checked; it approves nothing -- the analyzer re-verifies all of it against the artifact's bytes. */
static int build_evidence_main(int argc, char **argv) {
    static const char *NAMES[] = { "--artifact", "--prestrip", "--source-root", "--link-map", "--provider-prefix", "--references", "--output" };
    const char *v[7];
    char fsha[65], psha[65], msha[65], tsha[65], manifest_sha[65], dir[PATH_MAX];
    const char *slash;
    struct stat st;
    ObjcAnalysis *a;
    RefInputs ref_inputs = { { NULL, 0 }, { NULL, 0 } };
    Out o;
    size_t i, j;
    int rc = OBJC_OK, k, n = 1;
    char **rest = calloc((size_t)argc + 1, sizeof *rest);
    Strv overlays = { NULL, 0 };
    if (!rest) return 4;
    rest[0] = argv[0];
    for (k = 1; k < argc && !rc; k++) {
        if (!strcmp(argv[k], "--overlay") && k + 1 < argc) { if (overlay_dir(argv[++k], &overlays)) rc = 2; continue; }
        rest[n++] = argv[k];
        if (k + 1 < argc) rest[n++] = argv[++k];
    }
    if (!rc) rc = pairs(n, rest, NAMES, 7, v, "emit-build-evidence");
    free(rest);
    if (rc) { strv_free(&overlays); return 2; }
    for (i = 0; i < 7; i++)
        if (!v[i] && i != 3 && i != 4) { fprintf(stderr, "objc-compat emit-build-evidence: %s is required\n", NAMES[i]); return 2; }
    if (v[4] && !v[3]) { fprintf(stderr, "objc-compat emit-build-evidence: --provider-prefix needs --link-map\n"); return 2; }
    if (lstat(v[6], &st) == 0 || errno != ENOENT) { fprintf(stderr, "objc-compat emit-build-evidence: %s exists; it is never replaced\n", v[6]); return 2; }
    slash = strrchr(v[6], '/');
    if (slash) snprintf(dir, sizeof dir, "%.*s", (int)(slash - v[6]), v[6]); else snprintf(dir, sizeof dir, ".");
    if (!*dir) snprintf(dir, sizeof dir, "/");
    if (stat(dir, &st) != 0 || !S_ISDIR(st.st_mode)) { fprintf(stderr, "objc-compat emit-build-evidence: %s is not a directory\n", dir); return 2; }
    if (!(a = objc_analysis_create())) return 4;
    if (objc_file_sha256(v[0], fsha)) rc = objc_fail(a, "unreadable-input", NULL, 0, "artifact %s", v[0]);
    else if (objc_file_sha256(v[1], psha)) rc = objc_fail(a, "unreadable-input", NULL, 0, "prestrip %s", v[1]);
    else if (v[3] && objc_file_sha256(v[3], msha)) rc = objc_fail(a, "unreadable-input", NULL, 0, "link map %s: %s", v[3], strerror(errno));
    if (!rc) rc = load_manifest(a, v[5], &ref_inputs, manifest_sha);
    strv_free(&ref_inputs.name); strv_free(&ref_inputs.sha256);
    if (!rc) rc = load_overlays(a, &overlays, manifest_sha);
    strv_free(&overlays);
    if (!rc && objc_tree_digest(v[2], tsha)) rc = objc_fail(a, "unreadable-input", NULL, 0, "source root %s", v[2]);
    if (!rc && v[4]) rc = load_provider_prefix(a, v[4]);
    if (!rc && v[4]) rc = objc_map_provider_link(a, v[0], v[1], v[3]);
    if (!rc && v[3] && !v[4]) {
        ObjcLinkMap map;
        if (!(rc = objc_linkmap_read(a, v[3], &map))) { rc = objc_linkmap_check_image(a, &map, v[0], v[1]); objc_linkmap_free(&map); }
    }
    if (rc || a->n_errors) { print_errors(a); objc_analysis_destroy(a); return 4; }
    memset(&o, 0, sizeof o);
    raw(&o, "{"); key(&o, "schema", 1); raw(&o, "1"); kstr(&o, "kind", "objc-build-evidence", 0);
    key(&o, "artifact", 0); raw(&o, "{"); kstr(&o, "sha256", fsha, 1); raw(&o, "}");
    key(&o, "prestrip", 0); raw(&o, "{"); kstr(&o, "sha256", psha, 1); raw(&o, "}");
    if (v[3]) { key(&o, "link_map", 0); raw(&o, "{"); kstr(&o, "sha256", msha, 1); raw(&o, "}"); }
    key(&o, "references", 0); raw(&o, "{"); kstr(&o, "manifest_sha256", manifest_sha, 1); raw(&o, "}");
    if (a->n_overlays) {
        key(&o, "overlays", 0); raw(&o, "[");
        for (i = 0; i < a->n_overlays; i++) {
            if (i) raw(&o, ", ");
            raw(&o, "{"); kstr(&o, "name", a->overlays[i].name, 1); kstr(&o, "manifest_sha256", a->overlays[i].manifest_sha256, 0); raw(&o, "}");
        }
        raw(&o, "]");
    }
    key(&o, "source", 0); raw(&o, "{"); kstr(&o, "tree_sha256", tsha, 1); kstr(&o, "revision", NULL, 0);
    kstr(&o, "patches_sha256", NULL, 0); kstr(&o, "features", NULL, 0); raw(&o, "}");
    key(&o, "providers", 0); raw(&o, "[");
    for (i = 0; i < a->n_providers; i++) {
        const ObjcProvider *p = &a->providers[i];
        raw(&o, i ? ",\n " : "\n ");
        raw(&o, "{"); kstr(&o, "provider_id", p->provider_id, 1); kstr(&o, "declaration_sha256", p->declaration_sha256, 0);
        kstr(&o, "archive_sha256", p->archive_sha256, 0);
        key(&o, "members", 0); raw(&o, "[");
        for (j = 0; j < p->n_members; j++) {
            if (j) raw(&o, ", ");
            raw(&o, "{"); kstr(&o, "name", p->members[j].name, 1); kstr(&o, "sha256", p->members[j].sha256, 0); raw(&o, "}");
        }
        raw(&o, "]"); key(&o, "atoms", 0); raw(&o, "[");
        for (j = 0; j < p->n_atoms; j++) {
            raw(&o, j ? ",\n  " : "\n  ");
            raw(&o, "{"); kstr(&o, "member", p->atoms[j].member, 1); kstr(&o, "symbol", p->atoms[j].symbol, 0);
            kaddr(&o, "address", p->atoms[j].address, 0); key(&o, "size", 0); fmt(&o, "%llu", (unsigned long long)p->atoms[j].size);
            raw(&o, "}");
        }
        raw(&o, "]");
        if (p->n_definitions) {
            key(&o, "definitions", 0); raw(&o, "[");
            for (j = 0; j < p->n_definitions; j++) {
                raw(&o, j ? ",\n  " : "\n  ");
                raw(&o, "{"); kstr(&o, "symbol", p->definitions[j].symbol, 1); kstr(&o, "file", p->definitions[j].file, 0);
                kaddr(&o, "address", p->definitions[j].address, 0); key(&o, "size", 0); fmt(&o, "%llu", (unsigned long long)p->definitions[j].size);
                raw(&o, "}");
            }
            raw(&o, "]");
        }
        raw(&o, "}");
    }
    raw(&o, "]}\n");
    objc_analysis_destroy(a);
    if (o.bad) { fprintf(stderr, "objc-compat emit-build-evidence: %s\n", o.why); free(o.b); return 4; }
    rc = publish(v[6], &o) ? 4 : 0;
    free(o.b);
    return rc;
}

/* ---- resolve ----------------------------------------------------------------------------------- */

/* Each reviewed path becomes the artifact's one function, or the copies of one generic instance,
 * outside other versions of pinned crates; each crate's disambiguator comes from the symbols, tied
 * to its version by the debug map when there are several. */

typedef struct { char *name; ObjcV0Function f; } RvFunction;
typedef struct { char *crate, *dis, *where; } RvPlace;

static int rv_component(const char *path, const char *name, const char *version, int any) {
    size_t n = strlen(name), v = strlen(version);
    const char *c = path, *e;
    for (; *c; c = *e ? e + 1 : e) {
        size_t i;
        e = c + strcspn(c, "/");
        if ((size_t)(e - c) <= n + 1 || c[n] != '-') continue;
        for (i = 0; i < n && (c[i] == name[i] || (strchr("-_", c[i]) && strchr("-_", name[i]))); i++) ;
        if (i < n) continue;
        if (any ? c[n + 1] >= '0' && c[n + 1] <= '9' && ((size_t)(e - c) != n + 1 + v || strncmp(c + n + 1, version, v))
                : (size_t)(e - c) == n + 1 + v && !strncmp(c + n + 1, version, v))
            return 1;
    }
    return 0;
}

static int rv_sort(const void *x, const void *y) { return strcmp(*(char *const *)x, *(char *const *)y); }

static int rv_add_roots(Strv *roots, const char *names) {
    for (; *names; names += strlen(names) + 1)
        if (!strv_has(roots, names) && strv_add(roots, names)) return -1;
    return 0;
}

static void jvalue(Out *o, const json_t *v, int depth);
static void jnl(Out *o, int depth) { int i; raw(o, "\n"); for (i = 0; i < depth; i++) raw(o, "  "); }
static void jvalue(Out *o, const json_t *v, int depth) {
    size_t i = 0;
    if (json_is_object(v)) {
        size_t n = json_object_size(v), k;
        const char **keys = malloc((n ? n : 1) * sizeof *keys);
        void *it;
        if (!keys) { o->bad = 1; snprintf(o->why, sizeof o->why, "out of memory"); return; }
        for (k = 0, it = json_object_iter((json_t *)v); it && k < n; it = json_object_iter_next((json_t *)v, it)) keys[k++] = json_object_iter_key(it);
        qsort(keys, k, sizeof *keys, rv_sort);
        raw(o, "{");
        for (n = k, k = 0; k < n; k++) { raw(o, i++ ? "," : ""); jnl(o, depth + 1); jstr(o, keys[k]); raw(o, ": "); jvalue(o, json_object_get(v, keys[k]), depth + 1); }
        if (i) jnl(o, depth);
        raw(o, "}");
        free(keys);
    } else if (json_is_array(v)) {
        const json_t *x;
        size_t xi;
        raw(o, "[");
        json_array_foreach(v, xi, x) { raw(o, i++ ? "," : ""); jnl(o, depth + 1); jvalue(o, x, depth + 1); }
        if (i) jnl(o, depth);
        raw(o, "]");
    } else if (json_is_string(v)) jstr(o, json_string_value(v));
    else if (json_is_null(v)) raw(o, "null");
    else if (json_is_boolean(v)) raw(o, json_is_true(v) ? "true" : "false");
    else if (json_is_integer(v)) fmt(o, "%lld", (long long)json_integer_value(v));
    else { o->bad = 1; snprintf(o->why, sizeof o->why, "a number that is not an integer"); }
}

/* A crate's pinned disambiguators, one (name, disambiguator) pair per entry. */
typedef struct { Strv name, dis; } RvPins;
static int rv_pinned(const RvPins *p, const char *name, size_t len) {
    size_t i;
    for (i = 0; i < p->name.n; i++) if (strlen(p->name.v[i]) == len && !strncmp(p->name.v[i], name, len)) return 1;
    return 0;
}
static int rv_pins(const RvPins *p, const char *name, size_t len, const char *dis) {
    size_t i;
    for (i = 0; i < p->name.n; i++)
        if (strlen(p->name.v[i]) == len && !strncmp(p->name.v[i], name, len) && !strcmp(p->dis.v[i], dis)) return 1;
    return 0;
}

/* --dsym: the link-time .dSYM, opened; objc_dsym_bind binds it once the artifact's slices are read. */
static int load_dsym(ObjcAnalysis *a, const char *path, int units) {
    char why[1024];
    struct stat st;
    if (stat(path, &st) != 0) return objc_fail(a, "unreadable-input", NULL, 0, ".dSYM %s: %s", path, strerror(errno));
    if (!(a->dsym = calloc(1, sizeof *a->dsym))) return objc_fail(a, "out-of-memory", NULL, 0, "%s", ".dSYM");
    if (objc_dsym_open(path, a->dsym, units, why, sizeof why)) {
        free(a->dsym); a->dsym = NULL;
        return objc_fail(a, "malformed-input", NULL, 0, ".dSYM %s", why);
    }
    return OBJC_OK;
}

/* Whether a function's crate roots name a pinned crate under another disambiguator: another version's function. */
static int rv_other(const RvPins *p, const char *roots) {
    const char *x, *eq;
    for (x = roots; *x; x += strlen(x) + 1)
        if ((eq = strchr(x, '=')) && rv_pinned(p, x, (size_t)(eq - x)) && !rv_pins(p, x, (size_t)(eq - x), eq + 1)) return 1;
    return 0;
}
static int rv_inlined_sort(const void *x, const void *y) {
    const ObjcInlinedPath *p = x, *q = y;
    size_t k;
    int c = strcmp(p->symbol, q->symbol);
    for (k = 0; !c && k < p->nchain && k < q->nchain; k++) c = strcmp(p->chain[k], q->chain[k]);
    return c ? c : (p->nchain > q->nchain) - (p->nchain < q->nchain);
}
/* resolve --dsym: each copy of path a bound slice of the .dSYM holds inlined, once per artifact symbol of its outermost
 * function, sorted and unique; a copy from another version of a pinned crate is not path's. Every copy recorded must be
 * a copy of one instance with own0 (the row's own function's mangled path, *own0_ok its suffix one copies may differ
 * by), or with the first copy when own0 is NULL: else *copies is 0. *leaves gets each recorded copy's linkage name. */
static int rv_inlined(ObjcAnalysis *a, const RvFunction *fns, size_t nfns, const RvPins *pins, const char *path,
                      const char *own0, int own0_ok, int *copies, Strv *leaves, ObjcInlinedPath **out, size_t *n) {
    size_t s, j, k, f, ncp, w;
    char why[200], *own = own0 ? strdup(own0) : NULL;
    if (own0 && !own) return objc_fail(a, "out-of-memory", NULL, 0, "resolve");
    for (s = 0; s < a->dsym->nslices; s++) {
        const ObjcInlineMap *m = &a->dsym->slices[s].map;
        ObjcInlinedPath *cp;
        uint32_t *lf;
        int oom = 0;
        if (!a->dsym_paths[s]) continue;
        if (objc_inline_copies(m, a->dsym_paths[s], path, &cp, &lf, &ncp)) return objc_fail(a, "out-of-memory", NULL, 0, "resolve");
        for (j = 0; j < ncp && !oom; j++) {
            ObjcV0Function v;
            const char *leaf = m->nodes[lf[j]].linkage;
            size_t was = *n;
            if (objc_v0_function(leaf, &v, why, sizeof why)) continue;
            for (f = 0; f < nfns && !rv_other(pins, v.roots) && !oom; f++) {
                ObjcInlinedPath *e;
                if (!objc_symbol_names_linkage(fns[f].name, cp[j].symbol)) continue;
                if (!(e = realloc(*out, (*n + 1) * sizeof *e))) { oom = 1; break; }
                *out = e; e = &e[(*n)++];
                e->symbol = strdup(fns[f].name); e->chain = NULL; e->nchain = 0;
                oom = !e->symbol || !(e->chain = calloc(cp[j].nchain, sizeof *e->chain));
                for (k = 0; !oom && k < cp[j].nchain; k++) oom = !(e->chain[e->nchain++] = strdup(cp[j].chain[k]));
            }
            if (!oom && *n > was) {
                if (!own) { oom = !(own = strdup(v.own)); own0_ok = objc_v0_copy_suffix(v.suffix); }
                else *copies &= !strcmp(own, v.own) && own0_ok && objc_v0_copy_suffix(v.suffix);
                if (!oom && !strv_has(leaves, leaf)) oom = strv_add(leaves, leaf) != 0;
            }
            objc_v0_function_free(&v);
        }
        objc_inlined_free(cp, ncp); free(lf);
        if (oom) { free(own); return objc_fail(a, "out-of-memory", NULL, 0, "resolve"); }
    }
    free(own);
    if (*n) qsort(*out, *n, sizeof **out, rv_inlined_sort);
    for (j = w = 0; j < *n; j++) {
        ObjcInlinedPath *e = &(*out)[j];
        if (!w || rv_inlined_sort(&(*out)[w - 1], e)) { (*out)[w++] = *e; continue; }
        for (k = 0; k < e->nchain; k++) free(e->chain[k]);
        free(e->chain); free(e->symbol);
    }
    *n = w;
    return OBJC_OK;
}

/* Without --dsym, no row may rest on inlined_path. */
static int rows_without_inlining(ObjcAnalysis *a) {
    size_t k;
    for (k = 0; k < a->n_guards; k++) if (a->guards[k].ninlined) return objc_inlined_need_dsym(a, a->guards[k].id);
    for (k = 0; k < a->n_positions; k++) if (a->positions[k].ninlined) return objc_inlined_need_dsym(a, a->positions[k].id);
    for (k = 0; k < a->n_types; k++) if (a->types[k].ninlined) return objc_inlined_need_dsym(a, a->types[k].id);
    return OBJC_OK;
}

/* For an unbound row, selector absence over the measured slice is sufficient.
 * An unknown selector or a possible match still needs a symbol or a proven inline copy. */
static int rv_selector_possible(const ObjcAnalysis *a, const json_t *row, int guard) {
    const json_t *selectors = arr(row, "selectors"), *sel;
    const char *selector;
    size_t i;
    if (guard) return !has_text(row, "selector") || objc_review_selector_possible(a, str(row, "selector"));
    if (!json_array_size(selectors)) return 1;
    json_array_foreach(selectors, i, sel) {
        selector = json_string_value(sel);
        if (!selector || !*selector || objc_review_selector_possible(a, selector)) return 1;
    }
    return 0;
}

static void rv_clear_binding(json_t *row) {
    json_object_del(row, "symbol");
    json_object_del(row, "symbols");
    json_object_del(row, "inlined_path");
}

/* A type map entry for an omitted crate cannot contribute to a proof. Live rows
 * still require their pins, mapped types and source citations in analyze. */
static void rv_drop_unpinned_types(json_t *b, const Strv *absent) {
    json_t *types = arr(b, "type_map");
    size_t i, j;
    for (i = json_array_size(types); i--;) {
        const char *type = str(json_array_get(types, i), "rust_type");
        const char *end = type ? strstr(type, "::") : NULL;
        for (j = 0; end && j < absent->n; j++) {
            const char *name = absent->v[j];
            if ((size_t)(end - type) == strlen(name) && !strncmp(type, name, end - type)) {
                json_array_remove(types, i);
                break;
            }
        }
    }
}

static int rv_measure(ObjcAnalysis *a, const ObjcImage *im, const char *path) {
    if (objc_set_string(&a->artifact_path, path)) return objc_fail(a, "out-of-memory", NULL, 0, "resolve");
    a->findings_mode = 1;
    /* Analyze can attest computed registrations through a provider. A dispatch
     * using an unknown selector still prevents an absence decision here. */
    a->defer_computed_selectors = 1;
    if (objc_image_collect(a, im) || objc_dsym_bind(a)) return OBJC_CANNOT_MEASURE;
    return objc_close_sends(a);
}

/* A crate can survive only as inlined code. Use the linkage on a measured
 * send's confirmed chain so unused DWARF and unmeasured slices cannot pin it. */
static int rv_inline_roots(ObjcAnalysis *a, Strv *roots, const ObjcDsymSlice *slice) {
    const ObjcInlineMap *map = &slice->map;
    size_t i, j;
    for (i = 0; i < a->n_sends; i++) {
        const ObjcEvidence *e = &a->evidence[a->sends[i].evidence];
        uint32_t *nodes;
        if (e->nchain < 2 || !e->chain[0] || strcmp(e->slice, slice->arch)) continue;
        if (!(nodes = malloc(e->nchain * sizeof *nodes)))
            return objc_fail(a, "out-of-memory", e->slice, e->address, "inline crate roots");
        objc_inline_chain(map, e->address, nodes, e->nchain);
        for (j = 1; j < e->nchain; j++) {
            ObjcV0Function f;
            char why[200];
            int oom;
            if (!e->chain[j] || objc_v0_function(map->nodes[nodes[j]].linkage, &f, why, sizeof why)) continue;
            oom = rv_add_roots(roots, f.roots);
            objc_v0_function_free(&f);
            if (oom) {
                free(nodes);
                return objc_fail(a, "out-of-memory", e->slice, e->address, "inline crate roots");
            }
        }
        free(nodes);
    }
    return OBJC_OK;
}

/* PATH's directory into DIR, "." for none; returns its last component. */
static const char *path_dir(const char *path, char dir[PATH_MAX]) {
    const char *slash = strrchr(path, '/');
    if (slash) snprintf(dir, PATH_MAX, "%.*s", (int)(slash - path), path); else snprintf(dir, PATH_MAX, ".");
    if (!*dir) snprintf(dir, PATH_MAX, "/");
    return slash ? slash + 1 : path;
}

static int fresh_output(const char *verb, const char *out) {
    char dir[PATH_MAX];
    struct stat st;
    if (lstat(out, &st) == 0 || errno != ENOENT) { fprintf(stderr, "drydock-objc %s: %s exists; it is never replaced\n", verb, out); return 2; }
    path_dir(out, dir);
    if (stat(dir, &st) != 0 || !S_ISDIR(st.st_mode)) { fprintf(stderr, "drydock-objc %s: %s is not a directory\n", verb, dir); return 2; }
    return 0;
}

/* X and Y, neither yet existing, name one file: the same resolved directory and last component. */
static int same_new_file(const char *x, const char *y) {
    char dx[PATH_MAX], dy[PATH_MAX], rx[PATH_MAX], ry[PATH_MAX];
    const char *bx = path_dir(x, dx), *by = path_dir(y, dy);
    return !strcmp(x, y) || (!strcmp(bx, by) && realpath(dx, rx) && realpath(dy, ry) && !strcmp(rx, ry));
}

static int schema2(ObjcAnalysis *a, const json_t *b, const char *path) {
    uint64_t schema = 0;
    if (!json_count(member(b, "schema"), &schema) || schema != 2 || !is(b, "kind", "objc-build-evidence"))
        return objc_fail(a, MBE, NULL, 0, "%s: not schema-2 objc build evidence", path);
    return OBJC_OK;
}

static int write_document(const char *verb, const json_t *b, const char *out) {
    Out o;
    int rc;
    memset(&o, 0, sizeof o);
    jvalue(&o, b, 0);
    raw(&o, "\n");
    if (o.bad) { fprintf(stderr, "drydock-objc %s: %s\n", verb, o.why); free(o.b); return 4; }
    rc = publish(out, &o) ? 4 : 0;
    free(o.b);
    return rc;
}

/* B's rows bound to ARTIFACT's functions and its crates to their disambiguators, in place; nonzero after objc_fail. */
static int resolve_document(ObjcAnalysis *a, json_t *b, const char *artifact, const char *dsym) {
    static const char *const LISTS[] = { "guards", "position_evidence", "type_evidence" };
    const char *nm;
    char why[200], where[300];
    ObjcImage *im = NULL;
    RvPins pins = { { NULL, 0 }, { NULL, 0 } };    /* crate name -> its pinned disambiguators */
    Strv chosen = { NULL, 0 }, chosen_version = { NULL, 0 };   /* "name=dis" -> the version that chose it */
    Strv absent = { NULL, 0 };                       /* crate pins with neither symbol nor debug linkage */
    RvFunction *fns = NULL;
    RvPlace *places = NULL;
    Strv roots = { NULL, 0 };                        /* "name=dis" of every v0 symbol's own path */
    size_t nfns = 0, nplaces = 0, i, j, li, ci;
    uint64_t value;
    uint8_t type;
    char group[4 * PATH_MAX] = "";
    int last_so = 0, rc = 0, measured = 0;
    if (objc_image_open(a, artifact, &im)) goto done;
    if (dsym) {
        if (load_dsym(a, dsym, 0) || (rc = rv_measure(a, im, artifact))) goto done;
        measured = 1;
    }
    if (a->dsym && !(a->dsym_paths = calloc(a->dsym->nslices + 1, sizeof *a->dsym_paths))) { objc_fail(a, "out-of-memory", NULL, 0, "resolve"); goto done; }
    for (i = 0; a->dsym && i < a->dsym->nslices; i++) {
        const ObjcInlineMap *map = &a->dsym->slices[i].map;
        for (j = 0; j < a->n_slice_uuids && strcmp(a->slice_uuids[j].arch, a->dsym->slices[i].arch); j++) ;
        if (j == a->n_slice_uuids) continue;
        if (!(a->dsym_paths[i] = objc_inline_node_paths(map))) {
            objc_fail(a, "out-of-memory", NULL, 0, "resolve"); goto done;
        }
        if ((rc = rv_inline_roots(a, &roots, &a->dsym->slices[i]))) goto done;
    }
    for (i = 0; (nm = objc_image_nlist(im, i, &type, &value)); i++) {
        ObjcV0Function f;
        uint32_t flags = 0;
        if (type == N_SO) {
            if (!*nm) group[0] = 0;
            else if (strlen(group) + strlen(nm) < sizeof group) { if (!last_so) group[0] = 0; strcat(group, nm); }
            last_so = *nm != 0;
            continue;
        }
        last_so = 0;
        if (type == N_FUN && *nm && *group && !objc_v0_function(nm, &f, why, sizeof why)) {
            RvPlace *g;
            if (!f.instantiated) {
                if (!(g = realloc(places, (nplaces + 1) * sizeof *g)) || !(places = g, g[nplaces].where = strdup(group))) {
                    objc_v0_function_free(&f); objc_fail(a, "out-of-memory", NULL, 0, "debug map"); goto done;
                }
                g[nplaces].crate = f.crate; g[nplaces].dis = f.crate_dis;
                f.crate = f.crate_dis = NULL;
                nplaces++;
            }
            objc_v0_function_free(&f);
            continue;
        }
        if ((type & N_STAB) || (type & N_TYPE) != N_SECT || objc_v0_function(nm, &f, why, sizeof why)) continue;
        if (rv_add_roots(&roots, f.roots)) {
            objc_v0_function_free(&f); objc_fail(a, "out-of-memory", NULL, 0, "functions"); goto done;
        }
        if (objc_image_section_of(im, value, NULL, NULL, &flags) && (flags & (S_ATTR_PURE_INSTRUCTIONS | S_ATTR_SOME_INSTRUCTIONS))) {
            RvFunction *g = realloc(fns, (nfns + 1) * sizeof *g);
            if (!g) { objc_v0_function_free(&f); objc_fail(a, "out-of-memory", NULL, 0, "functions"); goto done; }
            fns = g; fns[nfns].name = strdup(nm); fns[nfns].f = f; nfns++;
        } else objc_v0_function_free(&f);
    }
    /* Rewrite the reviewed evidence with the bindings this artifact supports. */
    {
        json_t *crates = arr(b, "crates");
        for (ci = 0; ci < json_array_size(crates);) {
            json_t *c0 = json_array_get(crates, ci++);
            Strv dis = { NULL, 0 }, ties = { NULL, 0 };
            const char *name, *version;
            if (!json_is_object(c0) || !has_text(c0, "name") || !has_text(c0, "version")) {
                objc_fail(a, MBE, NULL, 0, "crate %zu lacks name or version", ci);
                continue;
            }
            name = str(c0, "name"); version = str(c0, "version");
            for (j = 0; j < roots.n; j++) {
                const char *eq = strchr(roots.v[j], '=');
                if (eq && (size_t)(eq - roots.v[j]) == strlen(name) && !strncmp(roots.v[j], name, strlen(name)) && strv_add(&dis, eq + 1)) {
                    objc_fail(a, "out-of-memory", NULL, 0, "resolve"); goto done;
                }
            }
            for (li = 0; li < dis.n; li++) {
                const char *d = dis.v[li];
                int mine = 0, other = 0;
                for (j = 0; j < nplaces; j++) {
                    if (strcmp(places[j].crate, name) || strcmp(places[j].dis, d)) continue;
                    mine |= rv_component(places[j].where, name, version, 0);
                    other |= rv_component(places[j].where, name, version, 1);
                }
                if (mine && !other && strv_add(&ties, d)) { objc_fail(a, "out-of-memory", NULL, 0, "resolve"); goto done; }
            }
            if (!dis.n) {
                if (!measured && (rc = rv_measure(a, im, artifact))) goto done;
                measured = 1;
                if ((rc = objc_check_retired_crate(a, name, version))) goto done;
                if (!strv_has(&absent, name) && strv_add(&absent, name)) {
                    objc_fail(a, "out-of-memory", NULL, 0, "resolve"); goto done;
                }
                json_array_remove(crates, --ci);
            } else if (dis.n > 1 && ties.n != 1) {
                char *dl = strv_join(&dis, ", "), *tl = strv_join(&ties, " and ");
                objc_fail(a, "resolve-ambiguous", "crates", ci, "crate %s %s: %s names it with disambiguators %s, and its debug map ties %s to version %s",
                          name, version, artifact, dl ? dl : "", ties.n ? (tl ? tl : "") : "none of them", version);
                free(dl); free(tl);
            } else {
                const char *d = dis.n == 1 ? dis.v[0] : ties.v[0];
                char *k = malloc(strlen(name) + strlen(d) + 2);
                size_t ki;
                if (!k) { objc_fail(a, "out-of-memory", NULL, 0, "resolve"); goto done; }
                sprintf(k, "%s=%s", name, d);
                for (ki = 0; ki < chosen.n && strcmp(chosen.v[ki], k); ki++) ;
                if (ki < chosen.n) {
                    objc_fail(a, "resolve-ambiguous", "crates", ci, "crate %s: versions %s and %s both resolve to disambiguator %s", name,
                              chosen_version.v[ki], version, d);
                    free(chosen_version.v[ki]);
                    chosen_version.v[ki] = strdup(version);
                } else if (strv_add(&chosen, k) || strv_add(&chosen_version, version)) { free(k); objc_fail(a, "out-of-memory", NULL, 0, "resolve"); goto done; }
                free(k);
                if (strv_add(&pins.name, name) || strv_add(&pins.dis, d) ||
                    json_object_set_new(c0, "disambiguator", json_string_nocheck(d))) {
                    objc_fail(a, "out-of-memory", NULL, 0, "resolve"); goto done;
                }
            }
            strv_free(&dis); strv_free(&ties);
        }
        if (member(b, "crates") && !arr(b, "crates")) json_object_set_new(b, "crates", json_array());
        rv_drop_unpinned_types(b, &absent);
    }
    for (li = 0; li < sizeof LISTS / sizeof *LISTS; li++) {
        const char *list = LISTS[li];
        json_t *r0;
        i = 0;
        json_array_foreach(arr(b, list), ci, r0) {
            const char *path;
            char **hit = NULL;
            const char *own = NULL;
            ObjcInlinedPath *ent = NULL;
            Strv leaves = { NULL, 0 };
            size_t nhit = 0, nent = 0, k;
            int copies = 1, inl_copies = 1, own_ok = 1;
            i++;
            if (!json_is_object(r0)) { objc_fail(a, MBE, NULL, 0, "%s %zu is not an object", list, i); continue; }
            if (has_text(r0, "id")) snprintf(where, sizeof where, "%.200s", S(r0, "id")); else snprintf(where, sizeof where, "%s #%zu", list, i);
            if (!has_text(r0, "path")) { objc_fail(a, MBE, NULL, 0, "%s: no path", where); continue; }
            path = str(r0, "path");
            for (j = 0; j < nfns; j++) {
                if (strcmp(fns[j].f.path, path) || rv_other(&pins, fns[j].f.roots)) continue;
                for (k = 0; k < nhit && strcmp(hit[k], fns[j].name); k++) ;
                if (k < nhit) continue;
                if (objc_strv_push(&hit, &nhit, fns[j].name)) { objc_fail(a, "out-of-memory", NULL, 0, "resolve"); goto done; }
                if (!own) { own = fns[j].f.own; own_ok = objc_v0_copy_suffix(fns[j].f.suffix); }
                copies &= !strcmp(own, fns[j].f.own) && objc_v0_copy_suffix(fns[j].f.suffix);
            }
            qsort(hit, nhit, sizeof *hit, rv_sort);
            if (a->dsym && rv_inlined(a, fns, nfns, &pins, path, own, own_ok, &inl_copies, &leaves, &ent, &nent)) goto row_done;
            if (!nhit && !nent) {
                if (!measured && (rc = rv_measure(a, im, artifact))) goto row_done;
                measured = 1;
                if (rv_selector_possible(a, r0, !strcmp(list, "guards")))
                    objc_fail(a, "stale-build-evidence", list, i, "%s: no function of %s has path %s, and a measured send could match; "
                              "supply matching --dsym for inlined code", where, artifact, path);
                else rv_clear_binding(r0);
            } else if (nhit > 1 && !copies) {
                Strv names = { hit, nhit };
                char *nl = strv_join(&names, ", ");
                objc_fail(a, "resolve-ambiguous", list, i, "%s: path %s names %zu functions of %s that are not copies of one instance: %s",
                          where, path, nhit, artifact, nl ? nl : "");
                free(nl);
            } else if (!inl_copies) {
                Strv names = { hit, nhit };
                char *nl = strv_join(&names, ", "), *ll = strv_join(&leaves, ", ");
                objc_fail(a, "resolve-ambiguous", list, i, "%s: path %s names functions of %s, out of line (%s) and inlined (%s), that are "
                          "not copies of one instance", where, path, artifact, nl && *nl ? nl : "none", ll ? ll : "");
                free(nl); free(ll);
            } else {
                json_t *names, *ip = nent ? json_array() : NULL;
                for (k = 0; k < nent; k++)
                    if (objc_strv_push(&hit, &nhit, ent[k].symbol)) { objc_fail(a, "out-of-memory", NULL, 0, "resolve"); goto row_done; }
                qsort(hit, nhit, sizeof *hit, rv_sort);
                for (j = k = 0; k < nhit; k++) if (!j || strcmp(hit[j - 1], hit[k])) hit[j++] = hit[k]; else free(hit[k]);
                nhit = j;
                names = nhit == 1 ? json_string_nocheck(hit[0]) : json_array();
                for (k = 0; nhit > 1 && names && k < nhit; k++)
                    if (json_array_append_new(names, json_string_nocheck(hit[k]))) { json_decref(names); names = NULL; }
                for (k = 0; ip && k < nent; k++) {
                    json_t *e = json_object(), *ch = json_array();
                    size_t x;
                    int bad = 0;
                    if (!e || !ch) { json_decref(e); json_decref(ch); bad = 1; }
                    else if (json_array_append_new(ip, e)) { json_decref(ch); bad = 1; }
                    else bad = json_object_set_new(e, "chain", ch) || json_object_set_new(e, "symbol", json_string_nocheck(ent[k].symbol));
                    for (x = 0; !bad && x < ent[k].nchain; x++) bad = json_array_append_new(ch, json_string_nocheck(ent[k].chain[x]));
                    if (bad) { json_decref(ip); ip = NULL; }
                }
                rv_clear_binding(r0);
                if (!names || json_object_set_new(r0, nhit == 1 ? "symbol" : "symbols", names) || (nent && !ip) ||
                    (ip && json_object_set_new(r0, "inlined_path", ip)))
                    objc_fail(a, "out-of-memory", NULL, 0, "resolve");
            }
        row_done:
            objc_inlined_free(ent, nent);
            strv_free(&leaves);
            for (k = 0; k < nhit; k++) free(hit[k]);
            free(hit);
            if (rc) goto done;
        }
        if (member(b, list) && !arr(b, list)) json_object_set_new(b, list, json_array());
    }
done:
    if (im) objc_image_close(im);
    for (i = 0; i < nfns; i++) { free(fns[i].name); objc_v0_function_free(&fns[i].f); }
    for (i = 0; i < nplaces; i++) { free(places[i].crate); free(places[i].dis); free(places[i].where); }
    free(fns); free(places);
    strv_free(&roots); strv_free(&chosen); strv_free(&chosen_version); strv_free(&pins.name); strv_free(&pins.dis); strv_free(&absent);
    return rc ? rc : a->n_errors ? OBJC_CANNOT_MEASURE : OBJC_OK;
}

static void print_verb_errors(const char *verb, const ObjcAnalysis *a) {
    size_t i;
    for (i = 0; i < a->n_errors; i++)
        fprintf(stderr, "drydock-objc %s: %s: %s\n", verb, a->errors[i].code, a->errors[i].detail ? a->errors[i].detail : "");
}

/* resolve's --link-map FILE: the map checked against the artifact (its Arch and Sections), then the undecoded-bytes
 * sweep attests its windows from the objects --object-dir finds, as analyze's does (attest.c). */
static int resolve_link_map(ObjcAnalysis *a, const char *path, const char *artifact) {
    if (!(a->map = calloc(1, sizeof *a->map))) return objc_fail(a, "out-of-memory", NULL, 0, "%s", "link map");
    if (objc_linkmap_read(a, path, a->map)) { free(a->map); a->map = NULL; return OBJC_CANNOT_MEASURE; }
    if (objc_file_sha256(path, a->link_map_sha256)) return objc_fail(a, "unreadable-input", NULL, 0, "link map %s: %s", path, strerror(errno));
    return objc_linkmap_check_image(a, a->map, artifact, artifact);
}

static int resolve_main(int argc, char **argv) {
    static const char *NAMES[] = { "--artifact", "--reviewed", "--output", "--dsym", "--link-map" };
    const char *v[5];
    char **dirs = NULL, **rest = NULL;
    size_t ndirs = 0, nrest = 0, k;
    ObjcAnalysis *a;
    json_t *b;
    int rc = 0, i;
    struct stat st;
    /* --object-dir DIR repeats; every other option is once. */
    if (objc_strv_push(&rest, &nrest, argv[0])) rc = 4;
    for (i = 1; i < argc && !rc; i++) {
        if (strcmp(argv[i], "--object-dir")) { if (objc_strv_push(&rest, &nrest, argv[i])) rc = 4; continue; }
        if (i + 1 >= argc || stat(argv[i + 1], &st) != 0 || !S_ISDIR(st.st_mode)) {
            fprintf(stderr, "objc-compat resolve: --object-dir is not a directory\n"); rc = 2; break;
        }
        if (objc_strv_push(&dirs, &ndirs, argv[++i])) rc = 4;
    }
    if (!rc && (pairs((int)nrest, rest, NAMES, 5, v, "resolve") || !v[0] || !v[1] || !v[2] || (ndirs && !v[4]))) {
        fprintf(stderr, "usage: drydock-objc resolve --artifact FILE --reviewed FILE --output NEW_FILE [--dsym DSYM] [--link-map FILE [--object-dir DIR]...]\n");
        rc = 2;
    }
    if (!rc) rc = fresh_output("resolve", v[2]);
    if (rc || !(a = objc_analysis_create())) {
        for (k = 0; k < ndirs; k++) free(dirs[k]);
        for (k = 0; k < nrest; k++) free(rest[k]);
        free(dirs); free(rest);
        return rc ? rc : 4;
    }
    a->object_dirs = dirs; a->n_object_dirs = ndirs;
    rc = v[4] ? resolve_link_map(a, v[4], v[0]) : OBJC_OK;
    b = rc ? NULL : read_json(a, v[1], JSON_MAX, "reviewed evidence");
    rc = b && !schema2(a, b, v[1]) ? resolve_document(a, b, v[0], v[3]) : OBJC_CANNOT_MEASURE;
    if (rc || a->n_errors) {
        print_verb_errors("resolve", a);
        rc = 4;
    }
    objc_analysis_destroy(a);
    if (!rc) rc = write_document("resolve", b, v[2]);
    json_decref(b);
    for (k = 0; k < nrest; k++) free(rest[k]);
    free(rest);
    return rc;
}

static int rv_bound(const json_t *row) { return member(row, "symbol") || member(row, "symbols") || member(row, "inlined_path"); }

static void print_finding(const ObjcRefreshFinding *x) {
    if (!strcmp(x->kind, "lock") || !strcmp(x->kind, "unbound"))
        fprintf(stderr, "drydock-objc refresh: %s: %s%s%s\n", x->kind, x->row, !x->why ? "" : strcmp(x->kind, "lock") ? " " : ": ", x->why ? x->why : "");
    else
        fprintf(stderr, "drydock-objc refresh: %s: %s %s -> %s (%s -> %s)\n", x->kind, x->row, x->cite_old, x->cite_new, x->sha_old,
                x->sha_new ? x->sha_new : "missing");
}

/* resolve tags a refusal of one row with its list and 1-based position, and a crate's ambiguity with "crates" and
 * the crate's: each becomes a finding (unbound, lock) in place of an error. Any other error stays, exit 4. */
static void refresh_refusals(ObjcAnalysis *a, json_t *b, size_t from, ObjcRefreshFindings *f) {
    static const char *const LISTS[] = { "guards", "position_evidence", "type_evidence" };
    size_t i, k = from, li;
    for (i = from; i < a->n_errors; i++) {
        ObjcError *e = &a->errors[i];
        const char *kind = NULL;
        const json_t *r;
        char where[300];
        if (e->code && e->slice && e->address &&
            (!strcmp(e->code, "stale-build-evidence") || !strcmp(e->code, "resolve-ambiguous"))) {
            if (!strcmp(e->code, "resolve-ambiguous") && !strcmp(e->slice, "crates") &&
                (r = json_array_get(arr(b, "crates"), e->address - 1)) && has_text(r, "name")) {
                snprintf(where, sizeof where, "crate %.250s", str(r, "name"));
                kind = "lock";
            }
            for (li = 0; !kind && li < sizeof LISTS / sizeof *LISTS; li++)
                if (!strcmp(e->slice, LISTS[li]) && (r = json_array_get(arr(b, LISTS[li]), e->address - 1))) {
                    objc_refresh_row_name(where, sizeof where, r, LISTS[li], e->address - 1);
                    kind = "unbound";
                }
        }
        if (kind && e->detail && !strncmp(e->detail, where, strlen(where)) && !strncmp(e->detail + strlen(where), ": ", 2))
            memmove(e->detail, e->detail + strlen(where) + 2, strlen(e->detail + strlen(where) + 2) + 1);
        if (!kind || objc_refresh_add(f, kind, where, NULL, NULL, NULL, NULL, e->detail)) { a->errors[k++] = *e; continue; }
        free(e->code); free(e->slice); free(e->detail);
    }
    a->n_errors = k;
}

static json_t *nullable(const char *s) { return s ? json_string(s) : json_null(); }

/* The refresh report for CI: what moved and what needs review, as JSON; NULL when out of memory. */
static json_t *refresh_report(const ObjcRefreshFindings *f, const ObjcRefreshRepins *rp) {
    json_t *d = json_object(), *pins = json_array(), *fs = json_array();
    size_t k;
    if (!d || !pins || !fs) { json_decref(d); json_decref(pins); json_decref(fs); return NULL; }
    for (k = 0; k < rp->n; k++)
        json_array_append_new(pins, json_pack("{s:s, s:s, s:s}", "name", rp->v[k].name, "from", rp->v[k].from, "to", rp->v[k].to));
    for (k = 0; k < f->n; k++) {
        const ObjcRefreshFinding *x = &f->v[k];
        json_t *e = json_object();
        if (!e || json_array_append_new(fs, e) || json_object_set_new(e, "kind", json_string(x->kind)) ||
            json_object_set_new(e, "row", json_string(x->row)) || json_object_set_new(e, "cite_old", nullable(x->cite_old)) ||
            json_object_set_new(e, "cite_new", nullable(x->cite_new)) || json_object_set_new(e, "sha256_old", nullable(x->sha_old)) ||
            json_object_set_new(e, "sha256_new", nullable(x->sha_new)) || json_object_set_new(e, "why", nullable(x->why)))
            break;
    }
    if (json_array_size(pins) != rp->n || k != f->n) { json_decref(d); json_decref(pins); json_decref(fs); return NULL; }
    if (json_object_set_new(d, "repinned", pins)) { json_decref(d); json_decref(fs); return NULL; }
    if (json_object_set_new(d, "findings", fs) || json_object_set_new(d, "schema", json_integer(1)) ||
        json_object_set_new(d, "kind", json_string("objc-refresh-report")) ||
        json_object_set_new(d, "result", json_string(f->n ? "needs-review" : "carried"))) {
        json_decref(d);
        return NULL;
    }
    return d;
}

/* refresh: reviewed evidence re-pinned from a Cargo.lock (refresh.c), then bound as resolve binds it. NEW is written
 * only when every cited file is byte-identical and every bound row stays bound; otherwise each change is named. */
static int refresh_main(int argc, char **argv) {
    static const char *NAMES[] = { "--reviewed", "--lock", "--crate-sources", "--source-root", "--sdk-root", "--artifact", "--dsym", "--output", "--report" };
    static const char *const LISTS[] = { "guards", "position_evidence", "type_evidence" };
    const char *v[9];
    ObjcAnalysis *a;
    ObjcLock lock = { NULL, 0 };
    ObjcRefreshFindings f = { NULL, 0 };
    ObjcRefreshRepins rp = { NULL, 0 };
    json_t *b, *r, *rep;
    unsigned char *bound = NULL;
    size_t li, ri, k, nrows = 0;
    int rc;
    if (pairs(argc, argv, NAMES, 9, v, "refresh") || !v[0] || !v[1] || !v[2] || !v[5] || !v[7]) {
        fprintf(stderr, "usage: drydock-objc refresh --reviewed OLD --lock Cargo.lock --crate-sources DIR [--source-root DIR] [--sdk-root DIR] "
                        "--artifact FILE [--dsym DSYM] --output NEW [--report FILE]\n");
        return 2;
    }
    if ((rc = fresh_output("refresh", v[7]))) return rc;
    if (v[8] && (rc = fresh_output("refresh", v[8]))) return rc;
    if (v[8] && same_new_file(v[7], v[8])) { fprintf(stderr, "drydock-objc refresh: --report and --output name the same file\n"); return 2; }
    if (!(a = objc_analysis_create())) { fprintf(stderr, "drydock-objc refresh: out of memory\n"); return 4; }
    if (objc_set_string(&a->crate_sources, v[2]) || objc_set_string(&a->source_root, v[3]) || objc_set_string(&a->sdk_root, v[4])) {
        fprintf(stderr, "drydock-objc refresh: out of memory\n");
        objc_analysis_destroy(a);
        return 4;
    }
    b = read_json(a, v[0], JSON_MAX, "reviewed evidence");
    rc = b && !schema2(a, b, v[0]) && !objc_lock_read(a, v[1], &lock) ? objc_refresh_repin(a, b, &lock, &f, &rp) : OBJC_CANNOT_MEASURE;
    for (li = 0; !rc && li < sizeof LISTS / sizeof *LISTS; li++) nrows += json_array_size(arr(b, LISTS[li]));
    if (!rc && !(bound = calloc(nrows + 1, 1))) rc = objc_fail(a, "out-of-memory", NULL, 0, "refresh");
    for (li = k = 0; !rc && li < sizeof LISTS / sizeof *LISTS; li++) json_array_foreach(arr(b, LISTS[li]), ri, r) bound[k++] = (unsigned char)rv_bound(r);
    if (!rc) {
        k = a->n_errors;
        rc = resolve_document(a, b, v[5], v[6]);
        refresh_refusals(a, b, k, &f);
        if (!a->n_errors) rc = 0;
    }
    for (li = k = 0; !rc && li < sizeof LISTS / sizeof *LISTS; li++)
        json_array_foreach(arr(b, LISTS[li]), ri, r) {
            char where[300];
            objc_refresh_row_name(where, sizeof where, r, LISTS[li], ri);
            if (bound[k++] && !rv_bound(r) && objc_refresh_add(&f, "unbound", where, NULL, NULL, NULL, NULL, S(r, "path")))
                rc = objc_fail(a, "out-of-memory", NULL, 0, "refresh");
        }
    for (k = 0; k < f.n; k++) print_finding(&f.v[k]);
    if (rc || a->n_errors) print_verb_errors("refresh", a);
    rc = rc || a->n_errors ? 4 : f.n ? 1 : write_document("refresh", b, v[7]);
    if (v[8] && (rc == 0 || rc == 1)) {
        if (!(rep = refresh_report(&f, &rp))) { fprintf(stderr, "drydock-objc refresh: out of memory\n"); rc = 4; }
        else { rc = write_document("refresh", rep, v[8]) ? 4 : rc; json_decref(rep); }
        if (rc == 4 && !f.n) unlink(v[7]);
    }
    free(bound);
    objc_refresh_repins_free(&rp);
    objc_refresh_findings_free(&f);
    objc_lock_free(&lock);
    objc_analysis_destroy(a);
    json_decref(b);
    return rc;
}

static int publish_rows(const char *dir, const char *name, const char *head, const ObjcRows *r) {
    char path[PATH_MAX];
    Out o;
    size_t i;
    int rc;
    memset(&o, 0, sizeof o);
    raw(&o, head);
    for (i = 0; i < r->n; i++) { raw(&o, r->v[i]); raw(&o, "\n"); }
    if (o.bad) fprintf(stderr, "drydock-objc overlay-facts: %s\n", o.why);
    rc = o.bad || snprintf(path, sizeof path, "%s/%s", dir, name) >= (int)sizeof path || publish(path, &o) ? 4 : 0;
    free(o.b);
    return rc;
}

/* overlay-facts: the rows overlay.h describes, as runtime.tsv, images.tsv and omitted.tsv in a new directory, or
 * nothing at all. */
static int overlay_facts_main(int argc, char **argv) {
    static const char *const NAMES[] = { "--image", "--floor-added", "--weak-absent", "--root-exception", "--references", "--output" };
    static const char *const FILES[] = { "runtime.tsv", "images.tsv", "omitted.tsv" };
    ObjcOverlayInputs in;
    ObjcOverlayFacts out;
    ObjcRows *lists[4];
    const char *one[2] = { NULL, NULL };
    RefInputs ref_inputs = { { NULL, 0 }, { NULL, 0 } };
    ObjcAnalysis *a = NULL;
    char manifest_sha[65];
    int i, k, rc = 0;
    memset(&in, 0, sizeof in); memset(&out, 0, sizeof out);
    lists[0] = &in.images; lists[1] = &in.floor_added; lists[2] = &in.weak_absent; lists[3] = &in.root_exceptions;
    for (i = 1; !rc && i < argc; i += 2) {
        for (k = 0; k < 6 && strcmp(argv[i], NAMES[k]); k++) ;
        if (k == 6 || i + 1 >= argc || !*argv[i + 1] || (k < 4 ? k > 1 && objc_rows_has(lists[k], argv[i + 1]) : one[k - 4] != NULL)) {
            fprintf(stderr, "drydock-objc overlay-facts: unknown, repeated or empty option %s\n", argv[i]);
            rc = 2;
        } else if (k >= 4) one[k - 4] = argv[i + 1];
        else if (objc_strv_push(&lists[k]->v, &lists[k]->n, argv[i + 1])) { fprintf(stderr, "drydock-objc overlay-facts: out of memory\n"); rc = 4; }
    }
    if (rc == 2 || (!rc && (!in.images.n || !one[0] || !one[1]))) {
        fprintf(stderr, "usage: drydock-objc overlay-facts --references DIR --image FILE [--image FILE]... [--floor-added FILE]... [--weak-absent PATH]... "
                        "[--root-exception CLASS]... --output NEW_DIR\n");
        rc = 2;
    }
    if (!rc) rc = fresh_output("overlay-facts", one[1]);
    if (!rc && !(a = objc_analysis_create())) rc = 4;
    if (!rc) {
        rc = load_manifest(a, one[0], &ref_inputs, manifest_sha);
        if (!rc) rc = objc_load_reference_set(a);
        if (!rc) rc = objc_overlay_facts(a, &in, &out);
        if (rc || a->n_errors) { print_verb_errors("overlay-facts", a); rc = 4; }
    }
    if (!rc && mkdir(one[1], 0777) != 0) {
        fprintf(stderr, "drydock-objc overlay-facts: %s: %s\n", one[1], strerror(errno));
        rc = errno == EEXIST ? 2 : 4;
    } else if (!rc) {
        rc = publish_rows(one[1], FILES[0], "# objc-overlay-runtime 1\n", &out.runtime);
        if (!rc) rc = publish_rows(one[1], FILES[1], "", &out.images);
        if (!rc) rc = publish_rows(one[1], FILES[2], "", &out.omitted);
        for (k = 0; rc && k < 3; k++) {
            char path[PATH_MAX];
            if (snprintf(path, sizeof path, "%s/%s", one[1], FILES[k]) < (int)sizeof path) unlink(path);
        }
        if (rc) rmdir(one[1]);
    }
    strv_free(&ref_inputs.name); strv_free(&ref_inputs.sha256);
    for (k = 0; k < 4; k++) objc_rows_free(lists[k]);
    objc_rows_free(&out.runtime); objc_rows_free(&out.images); objc_rows_free(&out.omitted);
    objc_analysis_destroy(a);
    return rc;
}

/* --link-map: the map the build evidence recorded, parsed for the undecoded-bytes sweep (attest.c). */
static int load_link_map(ObjcAnalysis *a, const char *path, const char *evidence) {
    if (objc_file_sha256(path, a->link_map_sha256)) return objc_fail(a, "unreadable-input", NULL, 0, "link map %s: %s", path, strerror(errno));
    if (!a->be_link_map_sha256) return objc_fail(a, "link-map-mismatch", NULL, 0, "build evidence %s records no link map", evidence);
    if (strcmp(a->link_map_sha256, a->be_link_map_sha256))
        return objc_fail(a, "link-map-mismatch", NULL, 0, "%s does not hash to the build evidence's link_map.sha256", path);
    if (!(a->map = calloc(1, sizeof *a->map))) return objc_fail(a, "out-of-memory", NULL, 0, "%s", "link map");
    if (objc_linkmap_read(a, path, a->map)) { free(a->map); a->map = NULL; return OBJC_CANNOT_MEASURE; }
    return OBJC_OK;
}

int main(int argc, char **argv) {
    const char *artifact = NULL, *root = NULL, *refs = NULL, *report = NULL, *evidence = NULL, *mode = "inventory";
    const char *analyzer_id = "unidentified";
    char rart[PATH_MAX], rroot[PATH_MAX], rrefs[PATH_MAX], manifest_sha[65] = "", be_sha[65] = "";
    const char *rel;
    struct stat st;
    ObjcAnalysis *a;
    RefInputs ref_inputs = { { NULL, 0 }, { NULL, 0 } };
    int i, rc = OBJC_OK, blocking = 0;
    size_t k;
    Out o;
    int seen[20] = {0}, volume = 0;
    Strv overlays = { NULL, 0 };
    const char *root_kind = "tree", *prefix = NULL, *receipt = NULL, *exceptions = NULL, *source_root = NULL, *crate_sources = NULL, *sdk_root = NULL;
    const char *link_map = NULL, *dsym = NULL, *dep_map = NULL, *own_receipt = NULL;
    char **object_dirs = NULL;
    size_t n_object_dirs = 0;
    static const char *OPT[] = { "--artifact", "--root", "--references", "--report", "--build-evidence", "--mode", "--analyzer-id",
                                 "--provider-prefix", "--source-receipt", "--exceptions", "--source-root", "--crate-sources",
                                 "--sdk-root", "--root-kind", "--link-map", "--object-dir", "--dsym", "--dependency-map", "--overlay",
                                 "--own-source-receipt" };
    if (argc > 1 && !strcmp(argv[1], "provider-link-args")) return link_args_main(argc - 1, argv + 1);
    if (argc > 1 && !strcmp(argv[1], "emit-build-evidence")) return build_evidence_main(argc - 1, argv + 1);
    if (argc > 1 && !strcmp(argv[1], "resolve")) return resolve_main(argc - 1, argv + 1);
    if (argc > 1 && !strcmp(argv[1], "refresh")) return refresh_main(argc - 1, argv + 1);
    if (argc > 1 && !strcmp(argv[1], "overlay-facts")) return overlay_facts_main(argc - 1, argv + 1);
    for (i = 1; i < argc; i++) {
        int n;
        for (n = 0; n < 20 && strcmp(argv[i], OPT[n]); n++) ;
        if (n == 20) return usage("unknown argument");
        if (i + 1 >= argc || !*argv[i + 1]) return usage("option without a value");
        if (seen[n]++ && n != 15 && n != 18) return usage("option given twice");
        switch (n) {
        case 0: artifact = argv[++i]; break;
        case 1: root = argv[++i]; break;
        case 2: refs = argv[++i]; break;
        case 3: report = argv[++i]; break;
        case 4: evidence = argv[++i]; break;
        case 5: mode = argv[++i]; break;
        case 6: analyzer_id = argv[++i]; break;
        case 7: prefix = argv[++i]; break;
        case 8: receipt = argv[++i]; break;
        case 9: exceptions = argv[++i]; break;
        case 10: source_root = argv[++i]; break;
        case 11: crate_sources = argv[++i]; break;
        case 12: sdk_root = argv[++i]; break;
        case 13: root_kind = argv[++i]; break;
        case 14: link_map = argv[++i]; break;
        case 16: dsym = argv[++i]; break;
        case 17: dep_map = argv[++i]; break;
        case 18: if (overlay_dir(argv[++i], &overlays)) return 2; break;
        case 19: own_receipt = argv[++i]; break;
        default:
            if (stat(argv[++i], &st) != 0 || !S_ISDIR(st.st_mode)) return usage("--object-dir is not a directory");
            if (objc_strv_push(&object_dirs, &n_object_dirs, argv[i])) { fprintf(stderr, "objc-compat: out of memory\n"); return 4; }
            break;
        }
    }
    if (!artifact || !root || !refs || !report) return usage("--artifact, --root, --references and --report are required");
    if (strcmp(mode, "inventory") && strcmp(mode, "strict")) return usage("--mode is inventory or strict");
    if (strcmp(root_kind, "tree") && !(volume = !strcmp(root_kind, "volume"))) return usage("--root-kind is tree or volume");
    if (receipt && (!prefix || !evidence)) return usage("--source-receipt needs --provider-prefix and --build-evidence");
    if (own_receipt && !dsym) return usage("--own-source-receipt needs --dsym");
    if ((source_root || crate_sources || sdk_root) && !evidence)
        return usage("--source-root, --crate-sources and --sdk-root need --build-evidence");
    if (link_map && !evidence) return usage("--link-map needs --build-evidence");
    if (n_object_dirs && !link_map) return usage("--object-dir needs --link-map");
    if (dep_map && volume) return usage("--dependency-map replaces a tree's own lookup; it does not take --root-kind volume");
    if (lstat(report, &st) == 0) return usage("the report destination already exists; it is never replaced");
    if (errno != ENOENT) return usage("the report destination's directory is not usable");
    {
        char dir[PATH_MAX];
        const char *slash = strrchr(report, '/');
        if (slash) snprintf(dir, sizeof dir, "%.*s", (int)(slash - report), report); else snprintf(dir, sizeof dir, ".");
        if (!*dir) snprintf(dir, sizeof dir, "/");
        if (stat(dir, &st) != 0 || !S_ISDIR(st.st_mode)) return usage("the report destination's directory does not exist");
    }
    if (!realpath(root, rroot) || stat(rroot, &st) != 0 || !S_ISDIR(st.st_mode)) return usage("--root is not a directory");
    if (!realpath(artifact, rart)) {
        fprintf(stderr, "objc-compat: %s: %s\n", artifact, strerror(errno));
        return errno == ENOENT ? usage("--artifact does not exist") : 4;
    }
    k = strlen(rroot);
    if (strncmp(rart, rroot, k) || (rart[k] != '/' && strcmp(rroot, "/"))) return usage("--artifact is not inside --root");
    rel = rart + k + (strcmp(rroot, "/") ? 1 : 0);
    if (!realpath(refs, rrefs)) return usage("--references is not a directory");
    if (!objc_utf8_ok((const unsigned char *)rart) || !objc_utf8_ok((const unsigned char *)rrefs)) return usage("paths must be UTF-8");

    if (!(a = objc_analysis_create()) || objc_set_string(&a->artifact_path, rart) || objc_set_string(&a->source_root, source_root) ||
        objc_set_string(&a->crate_sources, crate_sources) || objc_set_string(&a->sdk_root, sdk_root)) {
        fprintf(stderr, "objc-compat: out of memory\n");
        return 4;
    }
    a->object_dirs = object_dirs; a->n_object_dirs = n_object_dirs;
    if (dep_map) rc = load_dependency_map(a, dep_map, rel);
    {
        char h[65];
        if (objc_file_sha256(rart, h)) rc = objc_fail(a, "unreadable-artifact", NULL, 0, "%s: %s", g_dep_sha[0] ? shown(rel) : rart, strerror(errno));
        else if (objc_set_string(&a->artifact_sha256, h)) rc = OBJC_CANNOT_MEASURE;
    }
    if (!rc) rc = load_manifest(a, rrefs, &ref_inputs, manifest_sha);
    if (!rc) rc = load_overlays(a, &overlays, manifest_sha);
    strv_free(&overlays);
    if (!rc) rc = load_clusters(a, rrefs);
    if (!rc && prefix) rc = load_provider_prefix(a, prefix);
    if (!rc && evidence) {
        if (objc_file_sha256(evidence, be_sha)) rc = objc_fail(a, "unreadable-input", NULL, 0, "build evidence %s", evidence);
        else rc = load_build_evidence(a, evidence, manifest_sha);
    }
    if (!rc && link_map) rc = load_link_map(a, link_map, evidence);
    if (!rc && dsym) rc = load_dsym(a, dsym, own_receipt != NULL);
    if (!rc && !dsym) rc = rows_without_inlining(a);
    if (!rc && receipt) rc = objc_load_source_receipt(a, receipt);
    if (!rc && own_receipt) rc = objc_load_own_receipt(a, own_receipt);
    if (!rc && exceptions) rc = load_exceptions(a, exceptions);
    if (!rc && exceptions) rc = scope_tail_excuses(a, rel);
    if (!rc) rc = objc_load_references(a);
    if (!rc) rc = objc_load_reference_set(a);
    for (k = 0; k < a->n_providers; k++) if (!a->providers[k].legacy) a->defer_computed_selectors = 1;   /* objc_verify_providers decides them */
    if (!rc) rc = objc_bridge_roots(a);
    if (!rc) rc = objc_self_callers(a);
    if (!rc) rc = objc_collect_artifacts(a);
    if (!rc) rc = objc_dsym_bind(a);
    if (!rc) rc = objc_bind_own_source(a);
    if (!rc) rc = shipped_closure(a, rroot, rel, volume);
    if (!rc) rc = objc_floor_closure(a);
    if (!rc) {
        /* Providers first: a source receipt maps only into verified provider code. Sends are
         * classified even when verification fails, so the report still lists them. */
        int rv = objc_verify_providers(a);
        rc = objc_method_selves(a);
        if (!rc) rc = objc_classify_findings(a);
        if (!rc) rc = rv;
        if (!rc) rc = objc_provide_findings(a);
    }
    if (!rc && exceptions) rc = apply_exceptions(a, rel, evidence ? be_sha : NULL);
    for (k = 0; k < g_nexc; k++) if (g_exc[k].symbol) say_tail_excuse(&g_exc[k]);
    if (a->n_errors) rc = OBJC_CANNOT_MEASURE;
    for (k = 0; k < a->n_findings; k++)
        if (blocks(&a->findings[k])) blocking = 1;
    memset(&o, 0, sizeof o);
    write_report(&o, a, mode, shown(rel), manifest_sha, &ref_inputs, evidence, evidence ? be_sha : NULL, analyzer_id, rc == OBJC_OK, volume);
    if (o.bad) {
        fprintf(stderr, "objc-compat: no report written: %s\n", o.why);
        say_errors(a);
        free(o.b); objc_analysis_destroy(a);
        return 4;
    }
    if (publish(report, &o)) { free(o.b); objc_analysis_destroy(a); return 4; }
    free(o.b);
    /* Strict names what blocks it, so a caller (scripts/assert_binary_compatible.sh) can say why
     * without parsing the report. */
    if (!strcmp(mode, "strict"))
        for (k = 0; k < a->n_findings; k++)
            if (blocks(&a->findings[k]))
                fprintf(stderr, "objc-compat: blocking: %s %s: %s\n", a->findings[k].id, objc_verdict_name(a->findings[k].verdict),
                        a->findings[k].proof ? a->findings[k].proof : "");
    say_errors(a);
    objc_analysis_destroy(a);
    if (rc) return 4;
    return !strcmp(mode, "strict") && blocking ? 1 : 0;
}
