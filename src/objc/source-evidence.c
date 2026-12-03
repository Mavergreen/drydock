/* source-evidence.c -- check reviewed build evidence against the artifact it claims to describe.
 *
 * Build evidence, schema 1 or 2, is parsed by the front end (main.m); this module decides what of it
 * may close a send. Schema 1 evidence records the prepared source's revision, patch digest and
 * features, and each row cites file:line plus the SHA-256 of that file, which nothing here reads;
 * schema 2 cites are hashed by the analyzer itself (below). What this module checks is the binding
 * between those rows and the artifact's bytes:
 *
 *   - The evidence names the artifact's SHA-256; any other artifact is cannot-measure
 *     (stale-build-evidence), never a partial reuse.
 *   - R2, Rust monomorphized type evidence (design revision R2 in the plan). A row names a
 *     function by its exact v0 symbol, the Rust type that the row says those sends go to, its
 *     position (the impl self type, or a generic argument within it), the selectors, the method
 *     kind and a source citation. It closes an open send only when the send's function symbol
 *     is the row's (an LLVM ".suffix" ignored), the selector is listed, the Rust type occurs as a
 *     whole path in that symbol's impl self type, and the type map -- objc2's declared
 *     extern_class! mapping, each entry cited -- maps the type to an Objective-C class. Every
 *     crate root in the artifact's cache statics and dispatching functions whose name the evidence pins must carry
 *     the pinned disambiguator: rustc derives it from the crate's version and source, so a
 *     different objc2 revision is cannot-measure (crate-revision-mismatch). An unparsable
 *     symbol, a type the map does not name, or a mapped type whose crate is not pinned is
 *     cannot-measure. A stripped artifact has no function symbol to match: its sends stay open.
 *   - R3, positional type evidence. A row names a function by its exact v0 symbol (an LLVM
 *     ".suffix" ignored), its selectors and kind, a floor class, and where the receiver comes from:
 *     `result` (a send of a named selector in this function returned it), `downcast` (a checked
 *     downcast to a Rust type the type map maps to that class) or `field` (an object field of a
 *     value whose Rust type occurs in the symbol's impl self type or its generic arguments), with a
 *     source citation. Every non-toolchain crate root the symbol names must be pinned and agree
 *     (core, alloc and std have no registry checksum: the toolchain identity binds them). It acts
 *     after receipts, R2, source receipts and downcast: on an open send it closes the send unless
 *     the reader's model of the receiver contradicts the position -- for `result`, a receiver the
 *     reader knows is another selector's result, an argument or anything else it models; one it does
 *     not model passes on the citation and the basis says "position not checked"; a downcast or
 *     field position is never compared with the binary and says so too. All of a send's rows are
 *     judged together: two that differ in class or kind are contradicted, whatever their order. On a
 *     send another rule already closed the rows are used when that closure names their class or a
 *     subclass, with the same kind, and contradicted otherwise. An unknown form, a missing field, an unknown class, an
 *     unpinned crate or a contradiction is cannot-measure; a row no send matches is reported unused.
 *   - Guard records. A record names the function and the guarded selector, the guard selector,
 *     the fallback, the source citation and the source identity it was reviewed under, and a
 *     review (status, reviewer, reason). A record reviewed under another revision, patch set or
 *     feature list than the evidence's own is cannot-measure (guard-evidence-stale). Whether a
 *     record makes a send guarded is classify.c's decision: it also needs the measured guard.
 *   - Schema 2 keys reviews to the source they read, not to the revision. The evidence records
 *     source.tree_sha256, the prepared tree's digest. A guard, R2 or R3 row names its function by
 *     demangled `path` and the `symbol` (or `symbols`, the copies of one generic instance) that
 *     drydock-objc resolve writes, and lists every file it rests on as `sources` [{cite, sha256}]
 *     (tree:PATH, crate:NAME-VERSION/PATH or sdk:PATH); an R2 or R3 row adds a `note`, a guard
 *     record its `covers` [{selector, count}] and `provenance`. Crates are {name, version,
 *     checksum?, disambiguator?}; a checksum is provenance. A row is checked when a send uses it,
 *     and any failure closes nothing: its symbols must demangle to its path, be copies of one
 *     instance and name only pinned crates (else malformed-build-evidence, as is a row with no
 *     symbol); the tree must be --source-root, whose digest is source.tree_sha256
 *     (source-tree-mismatch); every cite is hashed here (source-hash.c): a different hash is
 *     guard-source-changed (position-source-changed for R2 and R3), a cite source-hash.c cannot
 *     check is citation-unverifiable, and so is an sdk: cite unless --sdk-root's header digest is
 *     the reference manifest's floor SDK's. A guard record also needs, in each copy and slice, the
 *     guarded sends classify.c measures to be exactly its covers (guard-coverage-changed); an R2
 *     or R3 row then meets the schema-1 checks for each symbol. Provenance is never compared.
 *   - Source receipts (--source-receipt; tools/objc-source-inventory.c writes them with libclang,
 *     this module only reads them). They apply to an Objective-C provider's own code and nothing
 *     else: a send closes from a receipt only when it lies in an atom provider.c verified byte for
 *     byte against the provider's archive. The mapping is the archive member's own DWARF line table
 *     (__DWARF,__debug_line, DWARF 2-5, each DW_LNE_set_address checked against its relocation),
 *     carried to final addresses through the build evidence's verified atom placement: the call
 *     instruction's row names a file, line and (when the compiler records one) column. The file
 *     must be exactly one receipt input; the candidates are the receipt's send rows of that file
 *     and selector whose extent covers the position, or one of whose enclosing statements starts
 *     there (a compiler that attributes a statement's code to its first line, as Apple clang 6
 *     does, lands on one of those). The receipt must describe the declared prepared source: every
 *     input's label and SHA-256 in the declaration's source_inputs_receipt, and its SDK the one
 *     the archive was built against; otherwise cannot-measure (source-receipt-stale). Its `tool`
 *     line must be the SHA-256 of this analyzer's own tools/objc-source-inventory.c, which
 *     scripts/objc-compat-build.sh compiles in: a receipt from an edited or other copy of the tool
 *     is cannot-measure (source-receipt-tool-mismatch). Schema 1 and schema 2 are read; a schema-2
 *     unit row's flags (- for none) must be ones that tool can have written, its paths <stage>/ and an input,
 *     else malformed-source-receipt. Each send
 *     in verified provider code needs a line row and at least one candidate, or the artifact is
 *     cannot-measure (no-line-table, unmapped-source-send): an unknown compiler pattern or changed
 *     source never silently leaves the inventory. Two sends the receipt cannot speak for stay open
 *     instead, each an unresolved, blocking finding that says why, and other evidence (R1) may still
 *     close them: one whose selector the binary does not give (two sends a compiler merged into one
 *     call, a selector chosen at run time), and one the line table puts at line 0 (merged code).
 *     Neither can be matched to a receipt row, and neither hides anything: the send is reported. A send the artifact already closed must agree
 *     with a candidate's method kind (source-binary-disagreement). An open send closes, to the
 *     class of its static type (or a subclass), only when every candidate names the same class and
 *     kind; a static type of id, Class, id<P>, super or a type parameter, or candidates that
 *     disagree, leave it open and say so. A receipt never closes the consumer's own sends.
 */
#include "report.h"
#include "dwarf-rd.h"
#include <mach-o/nlist.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <CommonCrypto/CommonDigest.h>

#define TYPES_MAX 16384

/* `symbol` without an LLVM/linker suffix (".llvm.N", ".0"), copied into buf. */
static void base_symbol(const char *symbol, char *buf, size_t bufsz) {
    size_t n = strcspn(symbol, ".$");
    if (n >= bufsz) n = bufsz - 1;
    memcpy(buf, symbol, n); buf[n] = 0;
}

/* Whether `type` occurs in `text` as a whole path: not preceded or followed by an identifier
 * byte or a path separator. */
static int has_type(const char *text, const char *type) {
    size_t k = strlen(type);
    const char *p = text;
    if (!k) return 0;
    while ((p = strstr(p, type))) {
        char before = p == text ? ' ' : p[-1], after = p[k];
        int idb = (before >= 'a' && before <= 'z') || (before >= 'A' && before <= 'Z') ||
                  (before >= '0' && before <= '9') || before == '_' || before == ':';
        int ida = (after >= 'a' && after <= 'z') || (after >= 'A' && after <= 'Z') ||
                  (after >= '0' && after <= '9') || after == '_' || after == ':';
        if (!idb && !ida) return 1;
        p++;
    }
    return 0;
}

static const ObjcTypeMap *type_map(const ObjcAnalysis *a, const char *rust_type) {
    size_t i;
    for (i = 0; i < a->n_typemap; i++) if (!strcmp(a->typemap[i].rust_type, rust_type)) return &a->typemap[i];
    return NULL;
}

static const ObjcCrate *pinned(const ObjcAnalysis *a, const char *name) {
    size_t i;
    for (i = 0; i < a->n_crates; i++) if (!strcmp(a->crates[i].name, name)) return &a->crates[i];
    return NULL;
}

/* Each "name=dis" crate root in a symbol must agree with the pinned crate of that name. */
static int crates_agree(ObjcAnalysis *a, const char *cbuf, const char *where) {
    const char *c;
    for (c = cbuf; *c; c += strlen(c) + 1) {
        char name[256];
        const char *eq = strchr(c, '=');
        const ObjcCrate *p;
        size_t n = eq ? (size_t)(eq - c) : 0;
        if (!eq || n >= sizeof name) continue;
        memcpy(name, c, n); name[n] = 0;
        if ((p = pinned(a, name)) && strcmp(p->disambiguator, eq + 1))
            return objc_fail(a, "crate-revision-mismatch", NULL, 0, "%s: crate %s has disambiguator %s, the build evidence pins %s %s (%s)",
                             where, name, eq + 1, p->version, p->disambiguator, p->checksum ? p->checksum : "no checksum");
    }
    return OBJC_OK;
}

static int nonempty(const char *s) { return s && *s; }

/* One R3 row, naming its function by `symbol`: complete, a known form, a floor class, every
 * non-toolchain crate root pinned and agreeing. types and crates are TYPES_MAX scratch buffers. */
static int check_position_row(ObjcAnalysis *a, ObjcPositionEvidence *t, const char *symbol, char *types, char *crates) {
    size_t i = (size_t)(t - a->positions);
    const char *c;
    char why[200];
    size_t j;
    int result, downcast, field, status = OBJC_OK;
    ObjcFloorClass q;
    if (!nonempty(t->id) || !nonempty(symbol) || !nonempty(t->cls) || (a->be_schema != 2 && !nonempty(t->source)) ||
        !t->nselectors || !t->kind || (strcmp(t->kind, "+") && strcmp(t->kind, "-")) || !nonempty(t->form))
        return objc_fail(a, "malformed-build-evidence", NULL, 0, "position evidence %zu incomplete", i + 1);
    result = !strcmp(t->form, "result"); downcast = !strcmp(t->form, "downcast"); field = !strcmp(t->form, "field");
    if ((!result && !downcast && !field) || (result && !nonempty(t->position_selector)) ||
        ((downcast || field) && !nonempty(t->rust_type)) || (field && !nonempty(t->field)))
        return objc_fail(a, "malformed-build-evidence", NULL, 0, "%s: position form %s or its fields", t->id, t->form);
    for (j = 0; j < t->nselectors; j++)
        if (!nonempty(t->selectors[j])) status = objc_fail(a, "malformed-build-evidence", NULL, 0, "%s: empty selector", t->id);
    if (status) return status;
    if (objc_floor_class(a, t->cls, &q) == OBJC_FLOOR_NONE)
        return objc_fail(a, "unknown-class", NULL, 0, "%s: %s is not a class of the floor capture", t->id, t->cls);
    if (strncmp(symbol, "__R", 3) && strncmp(symbol, "_R", 2))
        return objc_fail(a, "unsupported-type-evidence", NULL, 0, "%s: %s is not a Rust v0 symbol", t->id, symbol);
    if (objc_binding_symbol_types(symbol, types, TYPES_MAX, crates, TYPES_MAX, why, sizeof why))
        return objc_fail(a, "unsupported-type-evidence", NULL, 0, "%s: %s", t->id, why);
    for (c = crates; *c && status == OBJC_OK; c += strlen(c) + 1) {
        char name[256];
        const char *eq = strchr(c, '=');
        size_t n = eq ? (size_t)(eq - c) : 0;
        if (!eq || n >= sizeof name) continue;
        memcpy(name, c, n); name[n] = 0;
        /* the toolchain's crates have no registry checksum; the toolchain identity binds them */
        if (strcmp(name, "core") && strcmp(name, "alloc") && strcmp(name, "std") && !pinned(a, name))
            status = objc_fail(a, "unpinned-crate", NULL, 0, "%s: %s names crate %s, which the evidence does not pin", t->id, symbol, name);
    }
    if (status == OBJC_OK) status = crates_agree(a, crates, t->id);
    if (status) return status;
    if (downcast) {
        const ObjcTypeMap *m = type_map(a, t->rust_type);
        if (!m) return objc_fail(a, "unmapped-rust-type", NULL, 0, "%s: %s has no declared Objective-C class in the type map", t->id, t->rust_type);
        if (strcmp(m->cls, t->cls))
            return objc_fail(a, "position-contradicted", NULL, 0, "%s: a downcast to %s yields %s, not %s", t->id, t->rust_type, m->cls, t->cls);
    }
    if (field && !has_type(types, t->rust_type))
        return objc_fail(a, "type-evidence-not-in-symbol", NULL, 0, "%s: %s is not in the impl self type of %s", t->id, t->rust_type, symbol);
    return OBJC_OK;
}

/* One R2 row, naming its function by `symbol`: complete, a v0 symbol whose impl self type holds the
 * row's mapped Rust type, its crate roots agreeing with the pins. types and crates are TYPES_MAX scratch. */
static int check_type_row(ObjcAnalysis *a, const ObjcTypeEvidence *t, const char *symbol, char *types, char *crates) {
    size_t i = (size_t)(t - a->types), j;
    char why[200];
    if (!nonempty(t->id) || !nonempty(symbol) || !nonempty(t->rust_type) || (a->be_schema != 2 && !nonempty(t->source)) ||
        !t->nselectors || !t->kind || (strcmp(t->kind, "+") && strcmp(t->kind, "-")) || !t->position ||
        (strcmp(t->position, "self") && strcmp(t->position, "generic")))
        return objc_fail(a, "malformed-build-evidence", NULL, 0, "type evidence %zu incomplete", i + 1);
    for (j = 0; j < t->nselectors; j++)
        if (!nonempty(t->selectors[j])) objc_fail(a, "malformed-build-evidence", NULL, 0, "%s: empty selector", t->id);
    if (strncmp(symbol, "__R", 3) && strncmp(symbol, "_R", 2))
        return objc_fail(a, "unsupported-type-evidence", NULL, 0, "%s: %s is not a Rust v0 symbol", t->id, symbol);
    if (objc_binding_symbol_types(symbol, types, TYPES_MAX, crates, TYPES_MAX, why, sizeof why))
        return objc_fail(a, "unsupported-type-evidence", NULL, 0, "%s: %s", t->id, why);
    if (!type_map(a, t->rust_type))
        return objc_fail(a, "unmapped-rust-type", NULL, 0, "%s: %s has no declared Objective-C class in the type map", t->id, t->rust_type);
    if (!types[0] || !has_type(types, t->rust_type))
        return objc_fail(a, "type-evidence-not-in-symbol", NULL, 0, "%s: %s is not in the impl self type of %s", t->id, t->rust_type, symbol);
    return crates_agree(a, crates, t->id);
}

static const char *reviewed_site_symbol(const ObjcEvidence *e) {
    if (e->kind == OBJC_EV_DISPATCH_CALL) return e->function;
    if (e->kind == OBJC_EV_SEL_CACHE || e->kind == OBJC_EV_CLASS_CACHE) return e->symbol;
    return NULL;
}

/* The resolver's own-path roots omit instantiating crates. Before removing a
 * pin, check the same dispatch and cache symbols analyze compares to its pins. */
int objc_check_retired_crate(ObjcAnalysis *a, const char *name, const char *version) {
    char *types = malloc(TYPES_MAX), *crates = malloc(TYPES_MAX), why[200];
    size_t i, len = strlen(name);
    int status = OBJC_OK;
    if (!types || !crates) {
        status = objc_fail(a, "out-of-memory", NULL, 0, "reviewed crate pins");
        goto done;
    }
    for (i = 0; i < a->n_evidence && !status; i++) {
        const ObjcEvidence *e = &a->evidence[i];
        const char *symbol = reviewed_site_symbol(e), *root;
        if (!symbol || strncmp(symbol, "__R", 3)) continue;
        if (objc_binding_symbol_types(symbol, types, TYPES_MAX, crates, TYPES_MAX, why, sizeof why)) {
            status = objc_fail(a, "stale-build-evidence", e->slice, e->address,
                               "crate %s %s: cannot rule it out at %s (%s)", name, version, symbol, why);
            continue;
        }
        for (root = crates; *root; root += strlen(root) + 1)
            if (!strncmp(root, name, len) && root[len] == '=') {
                status = objc_fail(a, "stale-build-evidence", e->slice, e->address,
                                   "crate %s %s: measured site %s names it, but its pin could not be resolved", name, version, symbol);
                break;
            }
    }
done:
    free(types); free(crates);
    return status;
}

int objc_check_build_evidence(ObjcAnalysis *a) {
    size_t i;
    int status = OBJC_OK;
    char *types = NULL, *crates = NULL, why[200];
    if (!a->have_build_evidence) return OBJC_OK;
    if (!a->artifact_sha256 || !a->be_artifact_sha256 || strcmp(a->artifact_sha256, a->be_artifact_sha256))
        return objc_fail(a, "stale-build-evidence", NULL, 0, "build evidence is for artifact %s, this one is %s",
                         a->be_artifact_sha256 ? a->be_artifact_sha256 : "(none)", a->artifact_sha256 ? a->artifact_sha256 : "(unhashed)");
    if (!(types = malloc(TYPES_MAX)) || !(crates = malloc(TYPES_MAX))) {
        free(types); free(crates);
        return objc_fail(a, "out-of-memory", NULL, 0, "type evidence");
    }
    for (i = 0; i < a->n_crates; i++)
        if (!nonempty(a->crates[i].name) || !nonempty(a->crates[i].version) || (a->be_schema != 2 && !nonempty(a->crates[i].checksum)) ||
            !nonempty(a->crates[i].disambiguator))
            status = objc_fail(a, "malformed-build-evidence", NULL, 0, "crate %zu lacks name, version, checksum or disambiguator", i + 1);
    for (i = 0; i < a->n_typemap; i++) {
        const ObjcTypeMap *m = &a->typemap[i];
        char crate[256];
        size_t n = m->rust_type ? strcspn(m->rust_type, ":") : 0;
        if (!nonempty(m->rust_type) || !nonempty(m->cls) || !nonempty(m->source) || n >= sizeof crate) {
            status = objc_fail(a, "malformed-build-evidence", NULL, 0, "type map entry %zu incomplete", i + 1);
            continue;
        }
        memcpy(crate, m->rust_type, n); crate[n] = 0;
        if (!pinned(a, crate))
            status = objc_fail(a, "unpinned-type-map", NULL, 0, "%s maps through crate %s, which the evidence does not pin", m->rust_type, crate);
    }
    /* The crate roots of every Rust symbol the reader attributed a record to -- cache statics
     * and the functions containing dispatch sites -- against the pins. */
    for (i = 0; i < a->n_evidence && status == OBJC_OK; i++) {
        const char *symbol = reviewed_site_symbol(&a->evidence[i]);
        if (!symbol || strncmp(symbol, "__R", 3)) continue;
        if (objc_binding_symbol_types(symbol, types, TYPES_MAX, crates, TYPES_MAX, why, sizeof why)) continue;
        status = crates_agree(a, crates, symbol);
    }
    for (i = 0; i < a->n_types && status == OBJC_OK && a->be_schema != 2; i++)
        status = check_type_row(a, &a->types[i], a->types[i].symbol, types, crates);
    if (a->be_schema == 2) {
        char tree[65];
        if (a->source_root && objc_tree_digest(a->source_root, tree))
            status = objc_fail(a, "unreadable-input", NULL, 0, "source root %s", a->source_root);
        else if (a->source_root && strcmp(tree, a->be_tree_sha256))
            status = objc_fail(a, "source-tree-mismatch", NULL, 0, "source root %s has digest %s; the build evidence describes %s",
                               a->source_root, tree, a->be_tree_sha256);
        free(types); free(crates);
        return status;
    }
    /* R3 rows: complete, a known form, a floor class, every non-toolchain crate root pinned and agreeing. */
    for (i = 0; i < a->n_positions && status == OBJC_OK; i++)
        status = check_position_row(a, &a->positions[i], a->positions[i].symbol, types, crates);
    for (i = 0; i < a->n_guards && status == OBJC_OK; i++) {
        const ObjcGuardRecord *g = &a->guards[i];
        if (!nonempty(g->id) || !nonempty(g->symbol) || !nonempty(g->selector) || !nonempty(g->guard_selector) ||
            !nonempty(g->fallback) || !nonempty(g->source_file) || !nonempty(g->source_sha256) || !g->source_line ||
            !nonempty(g->review_status)) {
            status = objc_fail(a, "malformed-build-evidence", NULL, 0, "guard record %zu incomplete", i + 1);
            break;
        }
        if (!nonempty(a->be_source_revision) || !g->source_revision || strcmp(g->source_revision, a->be_source_revision) ||
            !g->patches_sha256 || !a->be_patches_sha256 || strcmp(g->patches_sha256, a->be_patches_sha256) ||
            !g->features || !a->be_features || strcmp(g->features, a->be_features))
            status = objc_fail(a, "guard-evidence-stale", NULL, 0, "%s was reviewed under %s/%s/%s; this build is %s/%s/%s", g->id,
                               g->source_revision ? g->source_revision : "-", g->patches_sha256 ? g->patches_sha256 : "-",
                               g->features ? g->features : "-", a->be_source_revision ? a->be_source_revision : "-",
                               a->be_patches_sha256 ? a->be_patches_sha256 : "-", a->be_features ? a->be_features : "-");
    }
    free(types); free(crates);
    return status;
}

/* An inlined copy check_inlined confirmed: the row's function as the .dSYM names it there, and its inlined_path entry. */
typedef struct { const char *linkage; size_t entry; } CopyLeaf;
static int check_sources(ObjcAnalysis *a, const char *id, const ObjcCite *c, size_t n, const char *changed);
static int check_symbols(ObjcAnalysis *a, const char *id, const char *path, const char *symbol, char **symbols, size_t n,
                         const ObjcInlinedPath *in, size_t nin, CopyLeaf **leaves, size_t *nleaves, ObjcCopy **copies,
                         size_t *ncopies);
#define CHECK_SYMBOLS(a, r, lv, nlv) check_symbols((a), (r)->id, (r)->path, (r)->symbol, (r)->symbols, (r)->nsymbols, \
                                                   (r)->inlined, (r)->ninlined, (lv), (nlv), &(r)->copies, &(r)->ncopies)
static int own_symbol(const char *path, const char *sym, const ObjcInlinedPath *ip, size_t nip);
static int row_holds_send(ObjcAnalysis *a, const char *id, const char *path, const char *symbol, char **symbols, size_t n,
                          const ObjcInlinedPath *ip, size_t nip, const ObjcCopy *cp, size_t ncp, int by_chain, size_t ev,
                          uint64_t *copy);
/* ROW_HOLDS credits: a copy only as check_inlined confirmed it. ROW_REACHES only picks the rows to check: a copy by its
 * chain of paths, which two versions of one crate share. */
#define ROW_HOLDS(a, r, ev, copy) row_holds_send((a), (r)->id, (r)->path, (r)->symbol, (r)->symbols, (r)->nsymbols, \
                                                 (r)->inlined, (r)->ninlined, (r)->copies, (r)->ncopies, 0, (ev), (copy))
#define ROW_REACHES(a, r, ev, copy) row_holds_send((a), (r)->id, (r)->path, (r)->symbol, (r)->symbols, (r)->nsymbols, \
                                                   (r)->inlined, (r)->ninlined, NULL, 0, 1, (ev), (copy))
static void retag(ObjcAnalysis *a, size_t from, const char *path, const ObjcInlinedPath *p);
static void with_proof(char *buf, size_t bufsz, const ObjcEvidence *e, uint64_t copy);

int objc_apply_type_evidence(ObjcAnalysis *a) {
    size_t i, j, k;
    if (a->be_schema == 2) {   /* every row an open send would use, checked as R3 rows are */
        int status = OBJC_OK;
        char *types = malloc(TYPES_MAX), *crates = malloc(TYPES_MAX);
        if (!types || !crates) { free(types); free(crates); return objc_fail(a, "out-of-memory", NULL, 0, "R2"); }
        for (i = 0; i < a->n_sends; i++) {
            const ObjcSend *s = &a->sends[i];
            const ObjcEvidence *e = &a->evidence[s->evidence];
            if (s->origin != OBJC_ORIGIN_OPEN || !s->selector || !e->function) continue;
            for (j = 0; j < a->n_types; j++) {
                ObjcTypeEvidence *t = &a->types[j];
                int h;
                uint64_t copy;
                if (!t->symbol && !t->nsymbols) continue;
                for (k = 0; k < t->nselectors && strcmp(t->selectors[k], s->selector); k++) ;
                if (k == t->nselectors) continue;
                if ((h = ROW_REACHES(a, t, s->evidence, &copy)) <= 0) { if (h < 0) status = OBJC_CANNOT_MEASURE; continue; }
                if (!t->checked) {
                    size_t c, nlv = 0;
                    CopyLeaf *lv = NULL;
                    t->checked = 1;
                    if (CHECK_SYMBOLS(a, t, &lv, &nlv) == OBJC_OK &&
                             check_sources(a, t->id, t->sources, t->nsources, "position-source-changed") == OBJC_OK) {
                        t->valid = 1;
                        for (c = 0; c < (t->symbol ? 1 : t->nsymbols) && t->valid; c++) {
                            const char *sym = t->symbol ? t->symbol : t->symbols[c];
                            if (own_symbol(t->path, sym, t->inlined, t->ninlined))
                                t->valid = check_type_row(a, t, sym, types, crates) == OBJC_OK;
                        }
                        for (c = 0; c < nlv && t->valid; c++) {
                            size_t from = a->n_errors;
                            if (!(t->valid = check_type_row(a, t, lv[c].linkage, types, crates) == OBJC_OK))
                                retag(a, from, t->path, &t->inlined[lv[c].entry]);
                        }
                    }
                    free(lv);
                }
                if (!t->valid) { t->used = 1; status = OBJC_CANNOT_MEASURE; }
                else if (ROW_HOLDS(a, t, s->evidence, &copy) > 0) t->used = 1;
            }
        }
        free(types); free(crates);
        if (status) return status;
    }
    for (i = 0; i < a->n_sends; i++) {
        ObjcSend *s = &a->sends[i];
        const ObjcEvidence *e = &a->evidence[s->evidence];
        if (s->origin != OBJC_ORIGIN_OPEN || !s->selector || !e->function) continue;
        for (j = 0; j < a->n_types; j++) {
            ObjcTypeEvidence *t = &a->types[j];
            const ObjcTypeMap *m = type_map(a, t->rust_type);
            char basis[2048], prov[2048];
            uint64_t copy;
            if (!m) continue;
            for (k = 0; k < t->nselectors && strcmp(t->selectors[k], s->selector); k++) ;
            if (k == t->nselectors || ROW_HOLDS(a, t, s->evidence, &copy) <= 0) continue;
            snprintf(basis, sizeof basis, "R2 %s: %s %s of %s, objc2 maps it to %s", t->id, t->position, t->rust_type,
                     e->function, m->cls);
            with_proof(basis, sizeof basis, e, copy);
            if (a->be_schema == 2) {
                size_t at;
                objc_cites_text(t->sources, t->nsources, prov, sizeof prov);
                at = strlen(prov);
                snprintf(prov + at, sizeof prov - at, "%s%s; %s", t->note ? "; note: " : "", t->note ? t->note : "", m->source);
            } else
                snprintf(prov, sizeof prov, "%s; %s", t->source, m->source);
            if (objc_set_string(&s->receiver, m->cls) || objc_set_string(&s->method_kind, t->kind) ||
                objc_set_string(&s->basis, basis) || objc_set_string(&s->provenance, prov) ||
                objc_set_string(&s->reason, NULL))
                return objc_fail(a, "out-of-memory", NULL, 0, "R2");
            s->origin = OBJC_ORIGIN_R2; s->exact = 0; s->allocated = 0;
            t->used = 1;
            break;
        }
    }
    return OBJC_OK;
}

/* Whether floor class `cls` is `owner` or descends from it: 1, 0, or -1 at a collision (objc_floor_class), *why saying so. */
static int is_or_descends(const ObjcAnalysis *a, const char *cls, const char *owner, char *why, size_t whysz) {
    int depth;
    for (depth = 0; cls && depth < 64; depth++) {
        ObjcFloorClass q;
        ObjcFloorStatus st = objc_floor_class(a, cls, &q);
        if (st == OBJC_FLOOR_COLLIDES) { objc_floor_collision(&q, cls, why, whysz); return -1; }
        if (!strcmp(cls, owner)) return 1;
        if (st != OBJC_FLOOR_ONE) return 0;
        cls = q.one->super;
    }
    return 0;
}

/* Whether a row's symbol names its own function: one heading an inlined_path entry only if it demangles to the path. */
static int own_symbol(const char *path, const char *sym, const ObjcInlinedPath *ip, size_t nip) {
    ObjcV0Function f;
    char why[200];
    size_t k;
    int own;
    for (k = 0; k < nip && strcmp(ip[k].symbol, sym); k++) ;
    if (k == nip) return 1;
    if (objc_v0_function(sym, &f, why, sizeof why)) return 0;
    own = !strcmp(f.path, path);
    objc_v0_function_free(&f);
    return own;
}

/* Whether a row reaches the send at dispatch evidence ev: in its own function (*copy 0), or in the inlined copy of it
 * whose DIE is *copy, an inlined_path entry's chain leading the send's and, unless by_chain, the copy one of cp, those
 * check_inlined confirmed. -1 after inline-match-disagrees: the send is in an entry's outer function, but its chain is
 * unknown. */
static int row_holds_send(ObjcAnalysis *a, const char *id, const char *path, const char *symbol, char **symbols, size_t n,
                          const ObjcInlinedPath *ip, size_t nip, const ObjcCopy *cp, size_t ncp, int by_chain, size_t ev,
                          uint64_t *copy) {
    ObjcEvidence *e = &a->evidence[ev];
    char fn[4096], row[4096];
    size_t c, k, i;
    int heads = 0;
    *copy = 0;
    if (!e->function) return 0;
    base_symbol(e->function, fn, sizeof fn);
    for (c = 0; c < (symbol ? 1 : n); c++) {
        const char *sym = symbol ? symbol : symbols[c];
        base_symbol(sym, row, sizeof row);
        if (!strcmp(fn, row) && own_symbol(path, sym, ip, nip)) return 1;
    }
    for (k = 0; k < nip; k++) {
        const ObjcInlinedPath *p = &ip[k];
        uint64_t die;
        base_symbol(p->symbol, row, sizeof row);
        if (strcmp(fn, row)) continue;
        heads = 1;
        if (e->chain_ambiguous || !p->nchain || p->nchain > e->nchain) continue;
        for (i = 0; i < p->nchain && e->chain[i] && p->chain[i] && !strcmp(e->chain[i], p->chain[i]); i++) ;
        if (i < p->nchain || !(die = e->chain_die[i - 1])) continue;
        for (c = 0; !by_chain && c < ncp && (cp[c].die != die || !e->slice || strcmp(cp[c].slice, e->slice)); c++) ;
        if (by_chain || c < ncp) { *copy = die; return 1; }
    }
    if (!heads || (!e->chain_ambiguous && e->nchain)) return 0;
    if (!e->chain_refused) {
        e->chain_refused = 1;
        objc_fail(a, "inline-match-disagrees", e->slice, e->address, "%s: this send in %s may lie in an inlined copy of %s, but %s",
                  id, e->function, path, e->chain_ambiguous ? "the .dSYM's ranges do not nest here"
                                                            : "the .dSYM gives no inline chain here");
    }
    return -1;
}

void objc_inline_proof(const ObjcEvidence *e, uint64_t copy, char *buf, size_t bufsz) {
    size_t k, at;
    if (bufsz) buf[0] = 0;
    for (k = e->nchain; k-- && e->chain_die[k] != copy; ) ;
    if (k == (size_t)-1 || !bufsz) return;
    at = (size_t)snprintf(buf, bufsz, "reviewed in %s", e->chain[k] ? e->chain[k] : "?");
    while (k-- && at < bufsz) at += (size_t)snprintf(buf + at, bufsz - at, ", inlined into %s", e->chain[k] ? e->chain[k] : "?");
}

/* A basis for a send in an inlined copy gains the chain it was matched through. */
static void with_proof(char *buf, size_t bufsz, const ObjcEvidence *e, uint64_t copy) {
    size_t at = strlen(buf);
    if (!copy || at + 2 >= bufsz) return;
    snprintf(buf + at, bufsz - at, "; ");
    objc_inline_proof(e, copy, buf + at + 2, bufsz - at - 2);
}

void objc_cites_text(const ObjcCite *c, size_t n, char *buf, size_t bufsz) {
    size_t i, at = 0;
    if (bufsz) buf[0] = 0;
    for (i = 0; i < n && at < bufsz; i++)
        at += (size_t)snprintf(buf + at, bufsz - at, "%s%s sha256:%s", i ? "; " : "", c[i].cite, c[i].sha256);
}

/* Whether --sdk-root is the pinned floor SDK: its header digest is the reference manifest's. */
static int sdk_root_pinned(ObjcAnalysis *a) {
    char h[65];
    if (!a->sdk_root_checked) {
        a->sdk_root_checked = 1;
        a->sdk_root_pinned = a->sdk_root && a->floor_sdk_header_tree_sha256 && !objc_sdk_header_digest(a->sdk_root, h) &&
                             !strcmp(h, a->floor_sdk_header_tree_sha256);
    }
    return a->sdk_root_pinned;
}

/* A schema-2 row in use: every cite hashed here, against the hash it records. */
static int check_sources(ObjcAnalysis *a, const char *id, const ObjcCite *c, size_t n, const char *changed) {
    size_t i;
    int status = OBJC_OK;
    if (!a->source_root)
        return objc_fail(a, "source-tree-mismatch", NULL, 0, "%s: no --source-root, so the tree the build evidence describes (%s) "
                         "was not verified", id, a->be_tree_sha256);
    for (i = 0; i < n; i++) {
        char h[65];
        if (!strncmp(c[i].cite, "sdk:", 4) && !sdk_root_pinned(a))
            status = objc_fail(a, "citation-unverifiable", NULL, 0, "%s: %s cannot be checked: an sdk: cite verifies only against "
                               "the pinned floor SDK, and --sdk-root %s is not it (its header digest is not the reference "
                               "manifest's floor_sdk.header_tree_sha256 %s)", id, c[i].cite, a->sdk_root ? a->sdk_root : "(not given)",
                               a->floor_sdk_header_tree_sha256 ? a->floor_sdk_header_tree_sha256 : "(none)");
        else if (!strncmp(c[i].cite, "crate:", 6) && !objc_cite_crate(a, c[i].cite))
            status = objc_fail(a, "citation-unverifiable", NULL, 0, "%s: %s cannot be checked: the build evidence pins no crate of "
                               "that name and version", id, c[i].cite);
        else if (objc_cite_sha256(a, c[i].cite, h))
            status = objc_fail(a, "citation-unverifiable", NULL, 0, "%s: %s cannot be checked: its root is not given, the file is "
                               "missing or not a regular file, or its path leaves its root", id, c[i].cite);
        else if (strcmp(h, c[i].sha256))
            status = objc_fail(a, changed, NULL, 0, "%s: %s has sha256 %s; the record was reviewed at %s", id, c[i].cite, h, c[i].sha256);
    }
    return status;
}

int objc_review_selector_possible(const ObjcAnalysis *a, const char *selector) {
    size_t i;
    for (i = 0; i < a->n_sends; i++)
        if (!a->sends[i].selector || !strcmp(a->sends[i].selector, selector)) return 1;
    return 0;
}

/* With no binding, only the measured absence of every reviewed selector proves the row unused.
 * A matching selector anywhere could come from inlined code, even if no symbol or DWARF names it. */
static int check_unbound(ObjcAnalysis *a, const char *id, const char *path, char *const *selectors, size_t n, int *used) {
    size_t i;
    for (i = 0; i < n; i++) {
        if (!objc_review_selector_possible(a, selectors[i])) continue;
        *used = 1;
        return objc_fail(a, "malformed-build-evidence", NULL, 0, "%s: unresolved path %s could cover a measured send of %s; "
                         "run drydock-objc resolve with matching --dsym for inlined code", id, path, selectors[i]);
    }
    return OBJC_OK;
}

int objc_check_unbound_reviews(ObjcAnalysis *a) {
    size_t i;
    int status = OBJC_OK;
    if (a->be_schema != 2) return OBJC_OK;
    for (i = 0; i < a->n_types; i++) {
        ObjcTypeEvidence *t = &a->types[i];
        if (!t->symbol && !t->nsymbols && check_unbound(a, t->id, t->path, t->selectors, t->nselectors, &t->used))
            status = OBJC_CANNOT_MEASURE;
    }
    for (i = 0; i < a->n_positions; i++) {
        ObjcPositionEvidence *p = &a->positions[i];
        if (!p->symbol && !p->nsymbols && check_unbound(a, p->id, p->path, p->selectors, p->nselectors, &p->used))
            status = OBJC_CANNOT_MEASURE;
    }
    for (i = 0; i < a->n_guards; i++) {
        ObjcGuardRecord *g = &a->guards[i];
        if (!g->symbol && !g->nsymbols && check_unbound(a, g->id, g->path, &g->selector, 1, &g->used))
            status = OBJC_CANNOT_MEASURE;
    }
    return status;
}

/* Every non-toolchain crate root sym names is pinned under its disambiguator. */
static int roots_agree(ObjcAnalysis *a, const char *id, const char *sym, const char *roots) {
    const char *r;
    size_t k;
    for (r = roots; *r; r += strlen(r) + 1) {
        const char *eq = strchr(r, '=');
        size_t len = (size_t)(eq - r);
        int named = 0, agrees = 0;
        if ((len == 4 && !strncmp(r, "core", 4)) || (len == 5 && !strncmp(r, "alloc", 5)) || (len == 3 && !strncmp(r, "std", 3)))
            continue;
        for (k = 0; k < a->n_crates; k++)
            if (a->crates[k].name && strlen(a->crates[k].name) == len && !strncmp(a->crates[k].name, r, len)) {
                named = 1;
                agrees |= a->crates[k].disambiguator && !strcmp(a->crates[k].disambiguator, eq + 1);
            }
        if (!agrees)
            return objc_fail(a, "malformed-build-evidence", NULL, 0, "%s: symbol %s names crate %.*s with disambiguator %s, which "
                             "the build evidence %s; run drydock-objc resolve", id, sym, (int)len, r, eq + 1,
                             named ? "pins under another disambiguator" : "does not pin");
    }
    return OBJC_OK;
}

static void chain_text(char **chain, size_t n, char *buf, size_t bufsz) {
    size_t k, at = 0;
    buf[0] = 0;
    for (k = 0; k < n && at < bufsz; k++) at += (size_t)snprintf(buf + at, bufsz - at, "%s%s", k ? " > " : "", chain[k]);
}

int objc_inlined_need_dsym(ObjcAnalysis *a, const char *id) {
    return objc_fail(a, "malformed-build-evidence", NULL, 0, "%s: inlined_path needs the .dSYM it was resolved from; pass --dsym", id);
}

/* Whether the artifact defines `sym` in a section. */
static int artifact_defines(const ObjcImage *im, const char *sym) {
    const char *nm;
    uint8_t type;
    uint64_t value;
    size_t i;
    for (i = 0; (nm = objc_image_nlist(im, i, &type, &value)); i++)
        if (!(type & N_STAB) && (type & N_TYPE) == N_SECT && !strcmp(nm, sym)) return 1;
    return 0;
}

/* Errors from `from` on, raised checking the copy of path along p, become inline-match-disagrees naming the copy. */
static void retag(ObjcAnalysis *a, size_t from, const char *path, const ObjcInlinedPath *p) {
    char text[4096];
    size_t i;
    chain_text(p->chain, p->nchain, text, sizeof text);
    for (i = from; i < a->n_errors; i++) {
        ObjcError *x = &a->errors[i];
        size_t len = strlen(path) + strlen(text) + strlen(p->symbol) + (x->detail ? strlen(x->detail) : 0) + 64;
        char *d = malloc(len), *code = strdup("inline-match-disagrees");
        if (!d || !code) { free(d); free(code); continue; }
        snprintf(d, len, "the copy of %s inlined along %s in %s: %s", path, text, p->symbol, x->detail ? x->detail : "");
        free(x->detail); x->detail = d;
        free(x->code); x->code = code;
    }
}

/* Whether crate roots name a pinned crate under a disambiguator no pin gives it: another version's function. */
static int other_version(const ObjcAnalysis *a, const char *roots) {
    const char *r;
    size_t k;
    for (r = roots; *r; r += strlen(r) + 1) {
        const char *eq = strchr(r, '=');
        size_t len = (size_t)(eq - r);
        int named = 0, agrees = 0;
        for (k = 0; k < a->n_crates; k++)
            if (a->crates[k].name && strlen(a->crates[k].name) == len && !strncmp(a->crates[k].name, r, len)) {
                named = 1;
                agrees |= a->crates[k].disambiguator && !strcmp(a->crates[k].disambiguator, eq + 1);
            }
        if (named && !agrees) return 1;
    }
    return 0;
}

/* Each inlined_path entry is a symbol of the row's and of the artifact, and a copy a bound slice of the .dSYM holds,
 * each copy's own crate pinned as an out-of-line symbol's must be. A copy of the path from another version of a pinned
 * crate is not the row's. The row's own symbols (first, when it has one) and its copies' linkage names must be copies
 * of one instance. *copies gets every copy confirmed, *leaves (when asked) their linkage names. */
static int check_inlined(ObjcAnalysis *a, const char *id, const char *path, const char *symbol, char **symbols, size_t n,
                         const ObjcInlinedPath *in, size_t nin, const char *first_sym, const ObjcV0Function *first,
                         CopyLeaf **leaves, size_t *nleaves, ObjcCopy **copies, size_t *ncopies) {
    size_t i, j, k, s, c;
    char text[4096], why[200];
    ObjcImage *im = NULL;
    const char *sym0 = first_sym;
    char *own0 = NULL;
    int status = OBJC_OK, suffix0 = first_sym ? objc_v0_copy_suffix(first->suffix) : 1;
    free(*copies); *copies = NULL; *ncopies = 0;
    if (nin && !a->dsym) return objc_inlined_need_dsym(a, id);
    if (nin && objc_image_open(a, a->artifact_path, &im)) return OBJC_CANNOT_MEASURE;
    if (first_sym && !(own0 = strdup(first->own))) status = objc_fail(a, "out-of-memory", NULL, 0, "inlined_path");
    for (i = 0; i < nin && status == OBJC_OK; i++) {
        const ObjcInlinedPath *e = &in[i];
        size_t found = 0;
        int listed = 0, any = 0;
        for (c = 0; c < (symbol ? 1 : n); c++) listed |= !strcmp(symbol ? symbol : symbols[c], e->symbol);
        if (!listed) {
            status = objc_fail(a, "malformed-build-evidence", NULL, 0, "%s: inlined_path symbol %s is not among the record's symbols; "
                               "run drydock-objc resolve", id, e->symbol);
            break;
        }
        if (!artifact_defines(im, e->symbol)) {
            status = objc_fail(a, "malformed-build-evidence", NULL, 0, "%s: inlined_path symbol %s is not a symbol of the artifact; "
                               "run drydock-objc resolve", id, e->symbol);
            break;
        }
        for (s = 0; s < a->dsym->nslices && status == OBJC_OK; s++) {
            const ObjcInlineMap *m = &a->dsym->slices[s].map;
            ObjcInlinedPath *cp;
            uint32_t *lf;
            size_t ncp;
            for (k = 0; k < a->n_slice_uuids && strcmp(a->slice_uuids[k].arch, a->dsym->slices[s].arch); k++) ;
            if (k == a->n_slice_uuids) continue;
            if (!a->dsym_paths && !(a->dsym_paths = calloc(a->dsym->nslices + 1, sizeof *a->dsym_paths))) {
                status = objc_fail(a, "out-of-memory", NULL, 0, "inlined_path");
                break;
            }
            if ((!a->dsym_paths[s] && !(a->dsym_paths[s] = objc_inline_node_paths(m))) ||
                objc_inline_copies(m, a->dsym_paths[s], path, &cp, &lf, &ncp)) {
                status = objc_fail(a, "out-of-memory", NULL, 0, "inlined_path");
                break;
            }
            any |= ncp > 0;
            for (j = 0; j < ncp && status == OBJC_OK; j++) {
                const char *leaf = m->nodes[lf[j]].linkage;
                ObjcV0Function f;
                ObjcCopy *g;
                if (!objc_symbol_names_linkage(e->symbol, cp[j].symbol) || cp[j].nchain != e->nchain) continue;
                for (k = 0; k < e->nchain && !strcmp(cp[j].chain[k], e->chain[k]); k++) ;
                if (k < e->nchain) continue;
                if (objc_v0_function(leaf, &f, why, sizeof why)) { status = objc_fail(a, "out-of-memory", NULL, 0, "inlined_path"); break; }
                if (other_version(a, f.roots)) { objc_v0_function_free(&f); continue; }
                found++;
                if (sym0 && (strcmp(f.own, own0) || !suffix0 || !objc_v0_copy_suffix(f.suffix)))
                    status = objc_fail(a, "malformed-build-evidence", NULL, 0, "%s: symbols %s and %s are not copies of one instance of "
                                       "the record's path %s; run drydock-objc resolve", id, sym0, leaf, path);
                else if (!sym0 && !(own0 = strdup(f.own))) status = objc_fail(a, "out-of-memory", NULL, 0, "inlined_path");
                else if (!sym0) { sym0 = leaf; suffix0 = objc_v0_copy_suffix(f.suffix); }
                if (status == OBJC_OK) status = roots_agree(a, id, leaf, f.roots);
                objc_v0_function_free(&f);
                if (status != OBJC_OK) break;
                if (!(g = realloc(*copies, (*ncopies + 1) * sizeof *g))) { status = objc_fail(a, "out-of-memory", NULL, 0, "inlined_path"); break; }
                *copies = g; g[*ncopies].slice = a->dsym->slices[s].arch; g[*ncopies].die = m->nodes[lf[j]].die; g[(*ncopies)++].entry = i;
                if (leaves) {
                    CopyLeaf *v = realloc(*leaves, (*nleaves + 1) * sizeof *v);
                    if (!v) { status = objc_fail(a, "out-of-memory", NULL, 0, "inlined_path"); break; }
                    *leaves = v; v[*nleaves].linkage = leaf; v[(*nleaves)++].entry = i;
                }
            }
            objc_inlined_free(cp, ncp); free(lf);
        }
        if (status != OBJC_OK || found) continue;
        chain_text(e->chain, e->nchain, text, sizeof text);
        status = any ? objc_fail(a, "malformed-build-evidence", NULL, 0, "%s: the .dSYM holds no copy of %s inlined along %s in %s; "
                                 "run drydock-objc resolve --dsym", id, path, text, e->symbol)
                     : objc_fail(a, "malformed-build-evidence", NULL, 0, "%s: the .dSYM holds no inlined copy of %s, so inlined_path "
                                 "%s in %s is not this build's; run drydock-objc resolve --dsym", id, path, text, e->symbol);
    }
    free(own0);
    if (im) objc_image_close(im);
    if (status != OBJC_OK) { free(*copies); *copies = NULL; *ncopies = 0; }
    return status;
}

/* Otherwise the row would carry its review to another function. A symbol that is not the row's path must head one of
 * its inlined_path entries. */
static int check_symbols(ObjcAnalysis *a, const char *id, const char *path, const char *symbol, char **symbols, size_t n,
                         const ObjcInlinedPath *in, size_t nin, CopyLeaf **leaves, size_t *nleaves, ObjcCopy **copies,
                         size_t *ncopies) {
    ObjcV0Function first, f;
    const char *first_sym = NULL;
    char why[200];
    size_t c, k;
    int status = OBJC_OK;
    memset(&first, 0, sizeof first);
    for (c = 0; c < (symbol ? 1 : n) && status == OBJC_OK; c++) {
        const char *sym = symbol ? symbol : symbols[c];
        if (objc_v0_function(sym, &f, why, sizeof why)) {
            status = objc_fail(a, "malformed-build-evidence", NULL, 0, "%s: symbol %s does not demangle (%s), so it is not the record's "
                               "path %s; run drydock-objc resolve", id, sym, why, path);
            break;
        }
        if (strcmp(f.path, path)) {
            for (k = 0; k < nin && strcmp(in[k].symbol, sym); k++) ;
            if (k == nin)
                status = objc_fail(a, "malformed-build-evidence", NULL, 0, "%s: symbol %s demangles to %s, not the record's path %s; "
                                   "run drydock-objc resolve", id, sym, f.path, path);
            objc_v0_function_free(&f);
            continue;
        }
        if (first_sym && (strcmp(f.own, first.own) || !objc_v0_copy_suffix(first.suffix) || !objc_v0_copy_suffix(f.suffix)))
            status = objc_fail(a, "malformed-build-evidence", NULL, 0, "%s: symbols %s and %s are not copies of one instance of the "
                               "record's path %s; run drydock-objc resolve", id, first_sym, sym, path);
        if (status == OBJC_OK) status = roots_agree(a, id, sym, f.roots);
        if (first_sym) objc_v0_function_free(&f); else { first = f; first_sym = sym; }
    }
    if (status == OBJC_OK)
        status = check_inlined(a, id, path, symbol, symbols, n, in, nin, first_sym, &first, leaves, nleaves, copies, ncopies);
    objc_v0_function_free(&first);
    return status;
}

/* One place a guard record's coverage is counted: a slice, and the function there (its own, copy 0) or the inlined
 * copy of it along entry `entry` whose DIE is `copy`. */
typedef struct { const char *slice, *sym; uint64_t copy; size_t entry; } CoverUnit;

static int add_unit(CoverUnit **u, size_t *n, const char *slice, const char *sym, uint64_t copy, size_t entry) {
    CoverUnit *g = realloc(*u, (*n + 1) * sizeof *g);
    if (!g) return -1;
    *u = g; g[*n].slice = slice; g[*n].sym = sym; g[*n].copy = copy; g[(*n)++].entry = entry;
    return 0;
}

/* Schema 2: in each copy of the record's function -- out of line, or inlined (with all inlined inside it) -- in each
 * slice, the guarded sends classify.c measures, per selector and call site, must be exactly the ones `covers` lists. */
static int check_coverage(ObjcAnalysis *a, ObjcGuardRecord *g) {
    size_t c, k, i, j, sl, ds, u, nslices = 0, nunits = 0;
    char fn[4096], other[4096], seen[4096], text[4096];
    const char **slices;
    CoverUnit *units = NULL;
    int status = OBJC_OK;
    if (!(slices = malloc((a->n_sends + 1) * sizeof *slices))) return objc_fail(a, "out-of-memory", NULL, 0, "coverage");
    for (i = 0; i < a->n_sends; i++) {
        const char *x = a->evidence[a->sends[i].evidence].slice;
        for (sl = 0; x && sl < nslices && strcmp(slices[sl], x); sl++) ;
        if (x && sl == nslices) slices[nslices++] = x;
    }
    if (!nslices) status = objc_fail(a, "guard-coverage-changed", NULL, 0, "%s: no slice measures a send", g->id);
    for (c = 0; c < (g->symbol ? 1 : g->nsymbols) && status == OBJC_OK; c++) {
        const char *sym = g->symbol ? g->symbol : g->symbols[c];
        if (!own_symbol(g->path, sym, g->inlined, g->ninlined)) continue;
        base_symbol(sym, fn, sizeof fn);
        for (u = 0; u < nunits; u++) { base_symbol(units[u].sym, seen, sizeof seen); if (!strcmp(seen, fn)) break; }
        if (u < nunits) continue;
        for (sl = 0; sl < nslices; sl++)
            if (add_unit(&units, &nunits, slices[sl], sym, 0, 0)) status = objc_fail(a, "out-of-memory", NULL, 0, "coverage");
    }
    for (ds = 0; ds < g->ncopies && status == OBJC_OK; ds++) {   /* the copies check_inlined confirmed */
        const ObjcCopy *x = &g->copies[ds];
        for (sl = 0; sl < nslices && strcmp(slices[sl], x->slice); sl++) ;
        if (sl < nslices && add_unit(&units, &nunits, slices[sl], g->inlined[x->entry].symbol, x->die, x->entry))
            status = objc_fail(a, "out-of-memory", NULL, 0, "coverage");
    }
    for (u = 0; u < nunits && status == OBJC_OK; u++) {
        const CoverUnit *w = &units[u];
        uint64_t *got;
        if (w->copy) chain_text(g->inlined[w->entry].chain, g->inlined[w->entry].nchain, text, sizeof text);
        base_symbol(w->sym, fn, sizeof fn);
        if (!(got = calloc(g->ncovers + 1, sizeof *got))) { status = objc_fail(a, "out-of-memory", NULL, 0, "coverage"); break; }
        for (i = 0; i < a->n_sends && status == OBJC_OK; i++) {
            const ObjcSend *s = &a->sends[i];
            const ObjcEvidence *e = &a->evidence[s->evidence];
            uint64_t copy;
            int h;
            if (!e->function || !s->selector || !e->slice || strcmp(e->slice, w->slice)) continue;
            base_symbol(e->function, other, sizeof other);
            if (strcmp(fn, other) || !objc_send_guarded(a, i)) continue;
            if (w->copy) {
                if ((h = ROW_HOLDS(a, g, s->evidence, &copy)) < 0) { status = OBJC_CANNOT_MEASURE; break; }
                if (!h || copy != w->copy) continue;
            }
            for (j = 0; j < i; j++) {   /* one call site reached on several paths is one send */
                const ObjcSend *t = &a->sends[j];
                const ObjcEvidence *f = &a->evidence[t->evidence];
                if (f->address == e->address && f->slice && !strcmp(f->slice, e->slice) && t->selector && !strcmp(t->selector, s->selector) &&
                    f->function && !strcmp(f->function, e->function) && objc_send_guarded(a, j)) break;
            }
            if (j < i) continue;
            for (k = 0; k < g->ncovers && strcmp(g->covers[k].selector, s->selector); k++) ;
            if (k == g->ncovers)
                status = w->copy ? objc_fail(a, "inline-match-disagrees", e->slice, e->address, "%s: the copy of %s inlined along %s in %s "
                                             "measures a guarded %s send the record does not cover (measures 1 or more, covers 0)", g->id,
                                             g->path, text, w->sym, s->selector)
                                 : objc_fail(a, "guard-coverage-changed", e->slice, e->address, "%s: %s measures a guarded %s send the record does "
                                             "not cover (measures 1 or more, covers 0)", g->id, fn, s->selector);
            else got[k]++;
        }
        for (k = 0; k < g->ncovers && status == OBJC_OK; k++)
            if (got[k] != g->covers[k].count)
                status = w->copy ? objc_fail(a, "inline-match-disagrees", NULL, 0, "%s: the copy of %s inlined along %s in %s (DIE 0x%llx) "
                                             "measures %llu guarded %s sends in %s; the record covers %llu", g->id, g->path, text, w->sym,
                                             (unsigned long long)w->copy, (unsigned long long)got[k], g->covers[k].selector, w->slice,
                                             (unsigned long long)g->covers[k].count)
                                 : objc_fail(a, "guard-coverage-changed", NULL, 0, "%s: %s measures %llu guarded %s sends in %s; the record covers %llu",
                                             g->id, fn, (unsigned long long)got[k], g->covers[k].selector, w->slice,
                                             (unsigned long long)g->covers[k].count);
        free(got);
    }
    free(units);
    free(slices);
    return status;
}

/* R3, after receipts, R2, source receipts and downcast. A row names one function (suffix ignored),
 * its selectors and kind, a class and the receiver's position. On an open send it closes the send
 * when the reader's model of the receiver does not contradict the position: for `result`, a
 * receiver the reader knows is another send's result must be that selector's, and one it knows is
 * an argument or anything else contradicts; one it does not model passes on the citation, and the
 * basis says so; a downcast or field position is never compared and says so too. A send's rows are
 * judged together (two that differ in class or kind are contradicted, whatever their order); on a
 * send another rule closed they are used when it names their class or a subclass, with their kind. */
int objc_apply_position_evidence(ObjcAnalysis *a) {
    size_t i, j, k;
    int status = OBJC_OK;
    if (a->be_schema == 2) {
        char *types = malloc(TYPES_MAX), *crates = malloc(TYPES_MAX);
        if (!types || !crates) { free(types); free(crates); return objc_fail(a, "out-of-memory", NULL, 0, "R3"); }
        for (i = 0; i < a->n_sends; i++) {
            const ObjcSend *s = &a->sends[i];
            const ObjcEvidence *e = &a->evidence[s->evidence];
            if (!s->selector || !e->function) continue;
            for (j = 0; j < a->n_positions; j++) {
                ObjcPositionEvidence *u = &a->positions[j];
                int h;
                uint64_t copy;
                if (!u->symbol && !u->nsymbols) continue;
                for (k = 0; k < u->nselectors && strcmp(u->selectors[k], s->selector); k++) ;
                if (k == u->nselectors) continue;
                if ((h = ROW_REACHES(a, u, s->evidence, &copy)) <= 0) { if (h < 0) status = OBJC_CANNOT_MEASURE; continue; }
                if (!u->checked) {
                    size_t c, nlv = 0;
                    CopyLeaf *lv = NULL;
                    u->checked = 1;
                    if (CHECK_SYMBOLS(a, u, &lv, &nlv) == OBJC_OK &&
                             check_sources(a, u->id, u->sources, u->nsources, "position-source-changed") == OBJC_OK) {
                        u->valid = 1;
                        for (c = 0; c < (u->symbol ? 1 : u->nsymbols) && u->valid; c++) {
                            const char *sym = u->symbol ? u->symbol : u->symbols[c];
                            if (own_symbol(u->path, sym, u->inlined, u->ninlined))
                                u->valid = check_position_row(a, u, sym, types, crates) == OBJC_OK;
                        }
                        for (c = 0; c < nlv && u->valid; c++) {
                            size_t from = a->n_errors;
                            if (!(u->valid = check_position_row(a, u, lv[c].linkage, types, crates) == OBJC_OK))
                                retag(a, from, u->path, &u->inlined[lv[c].entry]);
                        }
                    }
                    free(lv);
                }
                if (!u->valid) { u->used = 1; status = OBJC_CANNOT_MEASURE; }
                else if (ROW_HOLDS(a, u, s->evidence, &copy) > 0) u->used = 1;
            }
        }
        free(types); free(crates);
        if (status) return status;
    }
    for (i = 0; i < a->n_sends; i++) {
        ObjcSend *s = &a->sends[i];
        const ObjcEvidence *e = &a->evidence[s->evidence];
        ObjcPositionEvidence *t = NULL;   /* the first matching row; every other must agree with it */
        char basis[2048], prov[2048], cwhy[1024];
        const char *checked = "";
        uint64_t copy, t_copy = 0;
        if (!s->selector || !e->function) continue;
        /* All of a send's rows together, so their order never decides: any two that differ in class
         * or kind are refused, whichever comes first and even when one class descends from the other. */
        for (j = 0; j < a->n_positions; j++) {
            ObjcPositionEvidence *u = &a->positions[j];
            for (k = 0; k < u->nselectors && strcmp(u->selectors[k], s->selector); k++) ;
            if (k == u->nselectors || ROW_HOLDS(a, u, s->evidence, &copy) <= 0) continue;
            if (!t) { t = u; t_copy = copy; continue; }
            if (strcmp(t->cls, u->cls) || strcmp(t->kind, u->kind))
                return objc_fail(a, "position-contradicted", e->slice, e->address, "%s and %s: %s in %s is %s%s by one and %s%s by the other",
                                 t->id, u->id, s->selector, e->function, t->kind, t->cls, u->kind, u->cls);
        }
        if (!t) continue;
        if (s->origin != OBJC_ORIGIN_OPEN) {
            int d = s->receiver ? is_or_descends(a, s->receiver, t->cls, cwhy, sizeof cwhy) : 0;
            if (d < 0)
                return objc_fail(a, "position-contradicted", e->slice, e->address, "%s: %s in %s is closed to %s, but %s", t->id, s->selector, e->function,
                                 s->receiver, cwhy);
            if (!s->receiver || !s->method_kind || strcmp(s->method_kind, t->kind) || !d)
                return objc_fail(a, "position-contradicted", e->slice, e->address, "%s: %s in %s is already closed to %s%s, not %s%s",
                                 t->id, s->selector, e->function, s->method_kind ? s->method_kind : "?",
                                 s->receiver ? s->receiver : "(nothing)", t->kind, t->cls);
        } else if (!strcmp(t->form, "result")) {
            if (s->recv_from == OBJC_RECV_RESULT) {
                const char *got = s->recv_send < a->n_evidence ? a->evidence[s->recv_send].sel.text : NULL;
                if (!got || strcmp(got, t->position_selector))
                    return objc_fail(a, "position-contradicted", e->slice, e->address, "%s: the receiver of %s in %s is the result of %s, not %s",
                                     t->id, s->selector, e->function, got ? got : "an unknown send", t->position_selector);
                checked = " (position checked)";
            } else if (s->recv_from == OBJC_RECV_UNMODELLED) {
                checked = " (position not checked: the receiver value is not modelled)";
            } else {
                return objc_fail(a, "position-contradicted", e->slice, e->address, "%s: the receiver of %s in %s is %s, not the result of %s",
                                 t->id, s->selector, e->function, s->reason ? s->reason : "something else", t->position_selector);
            }
        } else {
            /* a downcast or field position is never compared with the binary's receiver */
            checked = " (position not checked: a downcast or field position is taken on its citation)";
        }
        for (j = 0; j < a->n_positions; j++) {   /* every agreeing row is used */
            ObjcPositionEvidence *u = &a->positions[j];
            for (k = 0; k < u->nselectors && strcmp(u->selectors[k], s->selector); k++) ;
            if (k < u->nselectors && ROW_HOLDS(a, u, s->evidence, &copy) > 0) u->used = 1;
        }
        if (s->origin != OBJC_ORIGIN_OPEN) continue;
        if (!strcmp(t->form, "result"))
            snprintf(basis, sizeof basis, "R3 %s: the result of %s in %s is %s%s", t->id, t->position_selector, e->function, t->cls, checked);
        else if (!strcmp(t->form, "downcast"))
            snprintf(basis, sizeof basis, "R3 %s: a downcast to %s in %s is %s%s", t->id, t->rust_type, e->function, t->cls, checked);
        else
            snprintf(basis, sizeof basis, "R3 %s: field %s of %s in %s is %s%s", t->id, t->field, t->rust_type, e->function, t->cls, checked);
        with_proof(basis, sizeof basis, e, t_copy);
        if (a->be_schema == 2) {
            size_t at;
            objc_cites_text(t->sources, t->nsources, prov, sizeof prov);
            at = strlen(prov);
            if (t->note) snprintf(prov + at, sizeof prov - at, "; note: %s", t->note);
        }
        if (objc_set_string(&s->receiver, t->cls) || objc_set_string(&s->method_kind, t->kind) ||
            objc_set_string(&s->basis, basis) || objc_set_string(&s->provenance, a->be_schema == 2 ? prov : t->source) ||
            objc_set_string(&s->reason, NULL))
            return objc_fail(a, "out-of-memory", NULL, 0, "R3");
        s->origin = OBJC_ORIGIN_R3; s->exact = 0; s->allocated = 0;
    }
    return OBJC_OK;
}

const ObjcGuardRecord *objc_guard_record(ObjcAnalysis *a, size_t ev, uint64_t *copy) {
    const ObjcEvidence *e = &a->evidence[ev];
    const ObjcGuardRecord *hit = NULL;
    size_t i, s;
    int refused = 0, h;
    uint64_t at;
    const char *sel = NULL;
    *copy = 0;
    for (s = 0; s < a->n_sends; s++) if (a->sends[s].evidence == ev) { sel = a->sends[s].selector; break; }
    if (!e->function || !sel) return NULL;
    for (i = 0; i < a->n_guards; i++) {
        ObjcGuardRecord *g = &a->guards[i];
        if (strcmp(g->selector, sel)) continue;
        if (a->be_schema == 2 && !g->symbol && !g->nsymbols) continue;
        if ((h = ROW_REACHES(a, g, ev, &at)) < 0) { g->used = 1; refused = 1; continue; }
        if (!h) continue;
        if (a->be_schema != 2) { g->used = 1; return g; }
        if (!g->checked) {
            g->checked = 1;
            g->valid = CHECK_SYMBOLS(a, g, NULL, NULL) == OBJC_OK &&
                       check_sources(a, g->id, g->sources, g->nsources, "guard-source-changed") == OBJC_OK &&
                       check_coverage(a, g) == OBJC_OK;
        }
        if (!g->valid) { g->used = 1; refused = 1; }
        else if (ROW_HOLDS(a, g, ev, &at) > 0) { g->used = 1; if (!hit) { hit = g; *copy = at; } }
    }
    if (refused) *copy = 0;
    return refused ? NULL : hit;
}

/* ---- DWARF .debug_line ------------------------------------------------------------------------ */

static const char *rd_str(Rd *r) {
    const uint8_t *s = r->p;
    while (!r->bad && r->p < r->end && *r->p) r->p++;
    if (r->bad || r->p >= r->end) { r->bad = 1; return NULL; }
    r->p++;
    return (const char *)s;
}

typedef struct { char **v; size_t n; } Strs;
static int strs_add(Strs *s, char *x) {
    char **g;
    if (!x || !(g = realloc(s->v, (s->n + 1) * sizeof *g))) { free(x); return -1; }
    s->v = g; s->v[s->n++] = x;
    return 0;
}
static void strs_free(Strs *s) { size_t i; for (i = 0; i < s->n; i++) free(s->v[i]); free(s->v); memset(s, 0, sizeof *s); }
static char *dup_join(const char *dir, const char *name) {
    size_t a = dir ? strlen(dir) : 0, b = strlen(name);
    char *r = malloc(a + b + 2);
    if (!r) return NULL;
    if (name[0] == '/' || !a) memcpy(r, name, b + 1);
    else { memcpy(r, dir, a); r[a] = '/'; memcpy(r + a + 1, name, b + 1); }
    return r;
}

/* One DWARF 5 entry-format list: path and directory index only (timestamps, sizes, MD5 skipped). */
static int v5_entries(Rd *r, const uint8_t *ls, size_t lsz, const Strs *dirs, Strs *out, int is_dir, char *why, size_t whysz) {
    uint64_t fmt[16][2], count, i;
    unsigned nfmt = (unsigned)rd_n(r, 1), k;
    if (nfmt > 16) { snprintf(why, whysz, "a DWARF 5 entry format with %u fields", nfmt); return -1; }
    for (k = 0; k < nfmt; k++) { fmt[k][0] = rd_uleb(r); fmt[k][1] = rd_uleb(r); }
    count = rd_uleb(r);
    if (r->bad || count > 100000) { snprintf(why, whysz, "truncated DWARF 5 entry formats"); return -1; }
    for (i = 0; i < count; i++) {
        const char *path = NULL;
        uint64_t dir = 0;
        for (k = 0; k < nfmt; k++) {
            uint64_t ct = fmt[k][0], form = fmt[k][1], v = 0;
            const char *s = NULL;
            switch (form) {
            case 0x08: s = rd_str(r); break;                                  /* DW_FORM_string */
            case 0x1f: v = rd_n(r, 4);                                        /* DW_FORM_line_strp */
                if (!ls || v >= lsz || !memchr(ls + v, 0, lsz - v)) { snprintf(why, whysz, "a line_strp outside __debug_line_str"); return -1; }
                s = (const char *)ls + v; break;
            case 0x0f: v = rd_uleb(r); break;                                 /* DW_FORM_udata */
            case 0x0b: v = rd_n(r, 1); break;
            case 0x05: v = rd_n(r, 2); break;
            case 0x06: v = rd_n(r, 4); break;
            case 0x07: v = rd_n(r, 8); break;
            case 0x1e: rd_n(r, 8); rd_n(r, 8); break;                         /* DW_FORM_data16 (MD5) */
            case 0x09: { uint64_t n = rd_uleb(r); if ((uint64_t)(r->end - r->p) < n) r->bad = 1; else r->p += n; break; }
            default: snprintf(why, whysz, "DWARF 5 form 0x%llx in a file table", (unsigned long long)form); return -1;
            }
            if (ct == 1) path = s;
            else if (ct == 2) dir = v;
        }
        if (r->bad || !path) { snprintf(why, whysz, "a DWARF 5 %s entry without a path", is_dir ? "directory" : "file"); return -1; }
        if (is_dir) { if (strs_add(out, strdup(path))) return -1; }
        else {
            if (dir >= dirs->n) { snprintf(why, whysz, "a file entry naming directory %llu of %zu", (unsigned long long)dir, dirs->n); return -1; }
            if (strs_add(out, dup_join(dirs->v[dir], path))) return -1;
        }
    }
    return 0;
}

static int add_row_(ObjcDwarfRow **rows, size_t *n, size_t *cap, uint64_t addr, const Strs *files, uint64_t file, int v5,
                    uint64_t line, uint64_t col, int end, char *why, size_t whysz) {
    ObjcDwarfRow *g;
    uint64_t fi = v5 ? file : file - 1;
    if ((!v5 && !file) || fi >= files->n) { snprintf(why, whysz, "a row naming file %llu of %zu", (unsigned long long)file, files->n); return -1; }
    if (*n == *cap) {
        if (!(g = realloc(*rows, (*cap = *cap ? *cap * 2 : 256) * sizeof *g))) return -1;
        *rows = g;
    }
    g = &(*rows)[(*n)++];
    g->addr = addr; g->line = (uint32_t)line; g->col = (uint32_t)col; g->end = end;
    if (!(g->file = strdup(files->v[fi]))) { (*n)--; return -1; }
    return 0;
}

int objc_dwarf_lines(const uint8_t *sect, size_t size, const uint8_t *line_str, size_t line_str_size,
                     int (*reloc)(void *ctx, uint64_t off, uint64_t *addr), void *ctx,
                     ObjcDwarfRow **rows, size_t *nrows, char *why, size_t whysz) {
    size_t off = 0, cap = 0;
    *rows = NULL; *nrows = 0;
    while (off < size) {
        Rd r, prog;
        uint64_t len, hlen, version;
        unsigned min_inst, line_range, opcode_base, k;
        int line_base, have_addr = 0;
        uint8_t std_len[256];
        Strs dirs = {0}, files = {0};
        uint64_t addr = 0, file = 1, line = 1, col = 0;
        r.p = sect + off; r.end = sect + size; r.bad = 0;
        len = rd_n(&r, 4);
        if (r.bad || len == 0xffffffff || len > (uint64_t)(r.end - r.p)) { snprintf(why, whysz, "a line program unit at 0x%zx is truncated or 64-bit DWARF", off); goto refuse; }
        r.end = r.p + len;
        off = (size_t)(r.end - sect);
        version = rd_n(&r, 2);
        if (version < 2 || version > 5) { snprintf(why, whysz, "DWARF line table version %llu", (unsigned long long)version); goto refuse; }
        if (version == 5 && (rd_n(&r, 1) != 8 || rd_n(&r, 1) != 0)) { snprintf(why, whysz, "a DWARF 5 line table not for 8-byte addresses"); goto refuse; }
        hlen = rd_n(&r, 4);
        if (r.bad || hlen > (uint64_t)(r.end - r.p)) { snprintf(why, whysz, "a line table header past its unit"); goto refuse; }
        prog = r; prog.p = r.p + hlen;
        min_inst = (unsigned)rd_n(&r, 1);
        if (version >= 4 && rd_n(&r, 1) != 1) { snprintf(why, whysz, "a VLIW line table"); goto refuse; }
        rd_n(&r, 1);   /* default_is_stmt */
        line_base = (int8_t)rd_n(&r, 1);
        line_range = (unsigned)rd_n(&r, 1);
        opcode_base = (unsigned)rd_n(&r, 1);
        if (r.bad || !line_range || !opcode_base) { snprintf(why, whysz, "a malformed line table header"); goto refuse; }
        for (k = 1; k < opcode_base; k++) std_len[k] = (uint8_t)rd_n(&r, 1);
        if (version < 5) {
            const char *s;
            while ((s = rd_str(&r)) && *s) if (strs_add(&dirs, strdup(s))) goto oom;
            while ((s = rd_str(&r)) && *s) {
                uint64_t d = rd_uleb(&r);
                rd_uleb(&r); rd_uleb(&r);
                if (d > dirs.n) { snprintf(why, whysz, "a file entry naming directory %llu", (unsigned long long)d); goto refuse; }
                if (strs_add(&files, dup_join(d ? dirs.v[d - 1] : NULL, s))) goto oom;
            }
            if (r.bad) { snprintf(why, whysz, "a truncated file table"); goto refuse; }
        } else if (v5_entries(&r, line_str, line_str_size, NULL, &dirs, 1, why, whysz) ||
                   v5_entries(&r, line_str, line_str_size, &dirs, &files, 0, why, whysz))
            goto refuse;
        file = version == 5 ? 0 : 1;
        while (prog.p < prog.end && !prog.bad) {
            unsigned op = (unsigned)rd_n(&prog, 1);
            if (op >= opcode_base) {
                unsigned adj = op - opcode_base;
                addr += (uint64_t)(adj / line_range) * min_inst;
                line = (uint64_t)((int64_t)line + line_base + (int)(adj % line_range));
                if (!have_addr) { snprintf(why, whysz, "a row before any DW_LNE_set_address"); goto refuse; }
                if (add_row_(rows, nrows, &cap, addr, &files, file, version == 5, line, col, 0, why, whysz)) goto refuse;
                continue;
            }
            switch (op) {
            case 0: {
                uint64_t n = rd_uleb(&prog);
                const uint8_t *next = prog.p + n;
                unsigned sub;
                if (prog.bad || !n || n > (uint64_t)(prog.end - prog.p)) { snprintf(why, whysz, "a truncated extended opcode"); goto refuse; }
                sub = (unsigned)rd_n(&prog, 1);
                if (sub == 1) {
                    if (!have_addr) { snprintf(why, whysz, "a sequence without DW_LNE_set_address"); goto refuse; }
                    if (add_row_(rows, nrows, &cap, addr, &files, file, version == 5, line, col, 1, why, whysz)) goto refuse;
                    addr = 0; file = version == 5 ? 0 : 1; line = 1; col = 0; have_addr = 0;
                } else if (sub == 2) {
                    uint64_t at = (uint64_t)(prog.p - sect);
                    if (n != 9) { snprintf(why, whysz, "a DW_LNE_set_address not of 8 bytes"); goto refuse; }
                    rd_n(&prog, 8);
                    if (reloc(ctx, at, &addr)) { snprintf(why, whysz, "the DW_LNE_set_address at 0x%llx has no supported relocation", (unsigned long long)at); goto refuse; }
                    have_addr = 1;
                } else if (sub == 3 && version < 5) {
                    const char *s = rd_str(&prog);
                    uint64_t d = rd_uleb(&prog);
                    if (!s || d > dirs.n || strs_add(&files, dup_join(d ? dirs.v[d - 1] : NULL, s))) { snprintf(why, whysz, "a bad DW_LNE_define_file"); goto refuse; }
                }
                prog.p = next;
                break;
            }
            case 1:
                if (!have_addr) { snprintf(why, whysz, "a row before any DW_LNE_set_address"); goto refuse; }
                if (add_row_(rows, nrows, &cap, addr, &files, file, version == 5, line, col, 0, why, whysz)) goto refuse;
                break;
            case 2: addr += rd_uleb(&prog) * min_inst; break;
            case 3: line = (uint64_t)((int64_t)line + rd_sleb(&prog)); break;
            case 4: file = rd_uleb(&prog); break;
            case 5: col = rd_uleb(&prog); break;
            case 8: addr += (uint64_t)((255 - opcode_base) / line_range) * min_inst; break;
            case 9: addr += rd_n(&prog, 2); break;
            case 6: case 7: case 10: case 11: break;
            default:
                for (k = 0; op < opcode_base && k < std_len[op]; k++) rd_uleb(&prog);
                break;
            }
        }
        if (prog.bad) { snprintf(why, whysz, "a truncated line program"); goto refuse; }
        strs_free(&dirs); strs_free(&files);
        continue;
    oom:
        snprintf(why, whysz, "out of memory");
    refuse:
        strs_free(&dirs); strs_free(&files);
        { size_t i; for (i = 0; i < *nrows; i++) free((*rows)[i].file); }
        free(*rows); *rows = NULL; *nrows = 0;
        return -1;
    }
    return 0;
}

/* ---- the source receipt ----------------------------------------------------------------------- */

#define RECEIPT_MAX (16u << 20)
#define RECEIPT_PROFILE "recaulk-objc-x86_64-10.9"
/* scripts/objc-compat-build.sh defines it: the SHA-256 of tools/objc-source-inventory.c in the tree
 * this analyzer was built from, the only tool whose receipts it reads. */
#ifndef OBJC_SOURCE_INVENTORY_SHA256
#error "OBJC_SOURCE_INVENTORY_SHA256 is defined by scripts/objc-compat-build.sh"
#endif

static int hex64s(const char *s) {
    size_t i;
    for (i = 0; i < 64; i++) if (!((s[i] >= '0' && s[i] <= '9') || (s[i] >= 'a' && s[i] <= 'f'))) return 0;
    return !s[64];
}
static int pos_pair(const char *s, uint32_t *l, uint32_t *c) {
    char *e;
    unsigned long a = strtoul(s, &e, 10), b;
    if (e == s || *e != ':') return -1;
    s = e + 1; b = strtoul(s, &e, 10);
    if (e == s || a > 10000000 || b > 100000) return -1;
    *l = (uint32_t)a; *c = (uint32_t)b;
    return (int)(e - s) + 0;
}

/* tools/objc-source-inventory.c's UNIT_FLAGS, the same list (objc-provider-test.sh compares the two). */
static const char *const UNIT_FLAGS[] = {"-fobjc-arc", "-fno-objc-arc", "-fno-modules", "-fno-autolink", "-w", "-Wall",
                                         "-Wextra", "-Werror", "-Wno-deprecated-declarations", NULL};
static int src_input(const ObjcAnalysis *a, const char *label, int dir) {
    size_t i, n = strlen(label);
    for (i = 0; i < a->n_src_inputs; i++)
        if (dir ? !strncmp(a->src_inputs[i].label, label, n) && a->src_inputs[i].label[n] == '/' : !strcmp(a->src_inputs[i].label, label)) return 1;
    return 0;
}
/* tools/objc-source-inventory.c's label_ok: a relative path of [A-Za-z0-9._+-] components, none empty, "." or "..". */
static int stage_label_ok(const char *s) {
    const char *c = s;
    if (!*s || *s == '/' || strlen(s) > 400) return 0;
    while (*c) {
        size_t n = strcspn(c, "/"), i;
        if (!n || (n == 1 && c[0] == '.') || (n == 2 && c[0] == '.' && c[1] == '.')) return 0;
        for (i = 0; i < n; i++)
            if (!((c[i] >= 'a' && c[i] <= 'z') || (c[i] >= 'A' && c[i] <= 'Z') || (c[i] >= '0' && c[i] <= '9') || strchr("._-+", c[i])))
                return 0;
        c += n; if (*c == '/') c++; else break;
    }
    return s[strlen(s) - 1] != '/';
}
/* A schema-2 unit row's flags: - alone for none, else space-separated, each in UNIT_FLAGS, or -include <stage>/INPUT,
 * or -I <stage>/DIR with an input under DIR. Input rows precede unit rows; one that does not is refused. */
static int unit_flags_ok(const ObjcAnalysis *a, char *s) {
    char *t, *v;
    size_t k;
    if (!strcmp(s, "-")) return 1;
    for (t = s; t; t = v) {
        if ((v = strchr(t, ' '))) *v++ = 0;
        if (!strcmp(t, "-include") || !strcmp(t, "-I")) {
            int dir = t[1] == 'I';
            if (!(t = v) || strncmp(t, "<stage>/", 8)) return 0;
            if ((v = strchr(t, ' '))) *v++ = 0;
            if (!stage_label_ok(t + 8) || !src_input(a, t + 8, dir)) return 0;
            continue;
        }
        for (k = 0; UNIT_FLAGS[k] && strcmp(UNIT_FLAGS[k], t); k++) ;
        if (!UNIT_FLAGS[k]) return 0;
    }
    return 1;
}

int objc_load_source_receipt(ObjcAnalysis *a, const char *path) {
    FILE *f = fopen(path, "rb");
    char *buf, *line, *save = NULL, h[65];
    size_t size, nl = 0;
    int header = 0, schema = 0, rc = OBJC_OK;
    unsigned char d[CC_SHA256_DIGEST_LENGTH];
    int i;
    if (!f) return objc_fail(a, "unreadable-input", NULL, 0, "source receipt %s", path);
    if (!(buf = malloc(RECEIPT_MAX + 1))) { fclose(f); return objc_fail(a, "out-of-memory", NULL, 0, "receipt"); }
    size = fread(buf, 1, RECEIPT_MAX + 1, f);
    if (ferror(f) || size > RECEIPT_MAX) { fclose(f); free(buf); return objc_fail(a, "oversized-input", NULL, 0, "source receipt %s", path); }
    fclose(f);
    buf[size] = 0;
    CC_SHA256(buf, (CC_LONG)size, d);
    for (i = 0; i < CC_SHA256_DIGEST_LENGTH; i++) snprintf(h + 2 * i, 3, "%02x", d[i]);
    if (objc_set_string(&a->src_path, path) || objc_set_string(&a->src_sha256, h)) { free(buf); return OBJC_CANNOT_MEASURE; }
    if (memchr(buf, 0, size) || !size || buf[size - 1] != '\n') { free(buf); return objc_fail(a, "malformed-source-receipt", NULL, 0, "%s is not newline-terminated text", path); }
    for (line = strtok_r(buf, "\n", &save); line && rc == OBJC_OK; line = strtok_r(NULL, "\n", &save)) {
        char *col[12];
        int n = 0;
        char *p = line;
        nl++;
        while (n < 12) { col[n++] = p; if (!(p = strchr(p, '\t'))) break; *p++ = 0; }
        if (p) { rc = objc_fail(a, "malformed-source-receipt", NULL, 0, "%s:%zu: too many fields", path, nl); break; }
        /* The header, in order. */
        if (header < 6) {
            static const char *KEY[] = { "# objc-source-receipt ", "profile", "args", "libclang", "sdk", "tool" };
            int ok = header == 0 ? n == 1 && !strncmp(col[0], KEY[0], 22) && (schema = col[0][22] == '1' ? 1 : col[0][22] == '2' ? 2 : 0) && !col[0][23]
                                 : n == 2 && !strcmp(col[0], KEY[header]);
            if (ok && header == 1) ok = !strcmp(col[1], RECEIPT_PROFILE);
            if (ok && (header == 4 || header == 5)) ok = hex64s(col[1]);
            if (ok && header == 3) ok = objc_set_string(&a->src_libclang, col[1]) == 0;
            if (ok && header == 4) ok = objc_set_string(&a->src_sdk, col[1]) == 0;
            if (!ok) { rc = objc_fail(a, "malformed-source-receipt", NULL, 0, "%s:%zu: not the schema-1 or schema-2 %s profile header", path, nl, RECEIPT_PROFILE); break; }
            if (header == 5 && strcmp(col[1], OBJC_SOURCE_INVENTORY_SHA256)) {
                rc = objc_fail(a, "source-receipt-tool-mismatch", NULL, 0, "the source receipt was written by inventory tool source %.16s..., not this analyzer's tools/objc-source-inventory.c (%.16s...)",
                               col[1], OBJC_SOURCE_INVENTORY_SHA256);
                break;
            }
            header++;
            continue;
        }
        if (!strcmp(col[0], "input") && n == 3 && hex64s(col[2])) {
            ObjcSourceInput *g = realloc(a->src_inputs, (a->n_src_inputs + 1) * sizeof *g);
            if (!g) { rc = objc_fail(a, "out-of-memory", NULL, 0, "receipt"); break; }
            a->src_inputs = g; g = &g[a->n_src_inputs++]; memset(g, 0, sizeof *g);
            if (objc_set_string(&g->label, col[1]) || objc_set_string(&g->sha256, col[2])) rc = OBJC_CANNOT_MEASURE;
        } else if (!strcmp(col[0], "unit") && n == schema + 1) {
            if (!src_input(a, col[1], 0) || (schema == 2 && !unit_flags_ok(a, col[2]))) {
                rc = objc_fail(a, "malformed-source-receipt", NULL, 0, "%s:%zu: a unit row whose label or flags the receipt tool cannot have written", path, nl); break;
            }
        } else if (!strcmp(col[0], "send") && n == 10) {
            ObjcSourceRow *g = realloc(a->src_rows, (a->n_src_rows + 1) * sizeof *g), *r;
            char *q, *anc;
            uint32_t l, c;
            int k;
            if (!g) { rc = objc_fail(a, "out-of-memory", NULL, 0, "receipt"); break; }
            a->src_rows = g; r = &g[a->n_src_rows++]; memset(r, 0, sizeof *r);
            if ((k = pos_pair(col[2], &r->sl, &r->sc)) < 0 || col[2][strcspn(col[2], "-")] != '-' ||
                pos_pair(strchr(col[2], '-') + 1, &r->el, &r->ec) < 0 ||
                (strcmp(col[5], "+") && strcmp(col[5], "-")) || !*col[6] || !*col[7]) {
                rc = objc_fail(a, "malformed-source-receipt", NULL, 0, "%s:%zu: a malformed send row", path, nl); break;
            }
            if (objc_set_string(&r->file, col[1]) || objc_set_string(&r->form, col[4]) || objc_set_string(&r->kind, col[5]) ||
                objc_set_string(&r->selector, col[6]) || objc_set_string(&r->receiver, col[7]) || objc_set_string(&r->type, col[8]) ||
                objc_set_string(&r->owner, col[9])) { rc = OBJC_CANNOT_MEASURE; break; }
            for (anc = col[3]; strcmp(anc, "-") && anc && *anc; anc = q ? q + 1 : NULL) {
                uint32_t *ga;
                q = strchr(anc, ',');
                if (pos_pair(anc, &l, &c) < 0 || !(ga = realloc(r->anchors, (r->nanchors + 1) * 2 * sizeof *ga))) {
                    rc = objc_fail(a, "malformed-source-receipt", NULL, 0, "%s:%zu: malformed anchors", path, nl); break;
                }
                r->anchors = ga; ga[2 * r->nanchors] = l; ga[2 * r->nanchors + 1] = c; r->nanchors++;
                if (!q) break;
            }
        } else rc = objc_fail(a, "malformed-source-receipt", NULL, 0, "%s:%zu: an unknown row", path, nl);
    }
    free(buf);
    if (rc == OBJC_OK && header < 6) rc = objc_fail(a, "malformed-source-receipt", NULL, 0, "%s: no complete header", path);
    if (rc == OBJC_OK && !a->n_src_inputs) rc = objc_fail(a, "malformed-source-receipt", NULL, 0, "%s: no inputs", path);
    return rc;
}

/* The receipt input a line table's file names: the one label that is the path or its tail after
 * a '/'; NULL for none or several. */
static const ObjcSourceInput *input_named(const ObjcAnalysis *a, const char *file) {
    const ObjcSourceInput *hit = NULL;
    size_t i, n = strlen(file);
    for (i = 0; i < a->n_src_inputs; i++) {
        const char *l = a->src_inputs[i].label;
        size_t k = strlen(l);
        if (k > n || strcmp(file + n - k, l) || (k < n && file[n - k - 1] != '/')) continue;
        if (hit) return NULL;
        hit = &a->src_inputs[i];
    }
    return hit;
}

/* Whether the declaration's source_inputs_receipt lists LABEL with SHA. */
static int declared(const char *receipt, const char *label, const char *sha) {
    const char *p = receipt;
    size_t k = strlen(label);
    while (p && *p) {
        const char *e = strchr(p, '\n');
        size_t n = e ? (size_t)(e - p) : strlen(p);
        if (n == 66 + k && !strncmp(p, sha, 64) && p[64] == ' ' && p[65] == ' ' && !strncmp(p + 66, label, k)) return 1;
        p = e ? e + 1 : NULL;
    }
    return 0;
}

static int covers(const ObjcSourceRow *r, uint32_t line, uint32_t col) {
    size_t i;
    if (!col) {
        if (line >= r->sl && line <= r->el) return 1;
        for (i = 0; i < r->nanchors; i++) if (r->anchors[2 * i] == line) return 1;
        return 0;
    }
    if ((line > r->sl || (line == r->sl && col >= r->sc)) && (line < r->el || (line == r->el && col <= r->ec))) return 1;
    for (i = 0; i < r->nanchors; i++) if (r->anchors[2 * i] == line && r->anchors[2 * i + 1] == col) return 1;
    return 0;
}

const ObjcLine *objc_line_at(const ObjcLine *lines, size_t n, uint64_t va) {
    size_t lo = 0, hi = n;
    const ObjcLine *best = NULL;
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        if (lines[mid].addr <= va) { best = &lines[mid]; lo = mid + 1; } else hi = mid;
    }
    return best && va >= best->lo && va < best->hi ? best : NULL;
}

int objc_apply_source_receipt(ObjcAnalysis *a) {
    size_t i, j, k;
    int status = OBJC_OK;
    if (!a->src_sha256) return OBJC_OK;
    /* The receipt must describe exactly the prepared source each provider declares. */
    for (j = 0; j < a->n_providers; j++) {
        const ObjcProvider *p = &a->providers[j];
        if (!p->n_ranges) continue;
        if (!p->sdk_settings_sha256 || strcmp(p->sdk_settings_sha256, a->src_sdk))
            return objc_fail(a, "source-receipt-stale", NULL, 0, "%s was built against SDK %s; the receipt parsed SDK %s", p->provider_id,
                             p->sdk_settings_sha256 ? p->sdk_settings_sha256 : "-", a->src_sdk);
        for (k = 0; k < a->n_src_inputs; k++)
            if (!p->source_inputs || !declared(p->source_inputs, a->src_inputs[k].label, a->src_inputs[k].sha256))
                return objc_fail(a, "source-receipt-stale", NULL, 0, "%s: the receipt's %s (%s) is not the prepared source the declaration records",
                                 p->provider_id, a->src_inputs[k].label, a->src_inputs[k].sha256);
    }
    for (i = 0; i < a->n_sends; i++) {
        ObjcSend *s = &a->sends[i];
        const ObjcEvidence *e = &a->evidence[s->evidence];
        const ObjcProvider *p = NULL;
        const ObjcLine *ln = NULL;
        const ObjcSourceInput *in;
        const ObjcSourceRow *first = NULL;
        size_t ncand = 0, nkind = 0;
        int agree = 1;
        char where[600], basis[1200], prov[800];
        for (j = 0; j < a->n_providers && !p; j++)
            for (k = 0; k < a->providers[j].n_ranges; k++)
                if (e->address >= a->providers[j].ranges[2 * k] && e->address < a->providers[j].ranges[2 * k + 1]) { p = &a->providers[j]; break; }
        if (!p) continue;
        if (p->verify_failed) continue;
        if (!p->n_lines) { status = objc_fail(a, "no-line-table", e->slice, e->address, "%s: the linked archive members carry no line table to map this send to its source", p->provider_id); continue; }
        if (!(ln = objc_line_at(p->lines, p->n_lines, e->address))) {
            status = objc_fail(a, "unmapped-source-send", e->slice, e->address, "%s: the line table has no row for this send", p->provider_id);
            continue;
        }
        if (!ln->line || !s->selector) {
            char reason[1400];
            snprintf(reason, sizeof reason, "%s%s%s", !ln->line ? "the line table attributes this send to no source line"
                                                                 : "the binary gives no selector here",
                     ", so the source receipt cannot close it; ", s->reason ? s->reason : "no other evidence closes it");
            if (s->origin == OBJC_ORIGIN_OPEN || !s->selector)
                if (objc_set_string(&s->reason, reason)) return objc_fail(a, "out-of-memory", NULL, 0, "source");
            continue;
        }
        if (!(in = input_named(a, ln->file))) {
            status = objc_fail(a, "unmapped-source-send", e->slice, e->address, "%s: the line table names %s, which is no single input of the receipt", p->provider_id, ln->file);
            continue;
        }
        snprintf(where, sizeof where, "%s:%u%s", in->label, ln->line, "");
        if (ln->col) snprintf(where + strlen(where), sizeof where - strlen(where), ":%u", ln->col);
        for (k = 0; k < a->n_src_rows; k++) {
            const ObjcSourceRow *r = &a->src_rows[k];
            if (strcmp(r->file, in->label) || !s->selector || strcmp(r->selector, s->selector) || !covers(r, ln->line, ln->col)) continue;
            ncand++;
            if (s->method_kind && !strcmp(r->kind, s->method_kind)) nkind++;
            if (!first) first = r;
            else if (strcmp(first->receiver, r->receiver) || strcmp(first->kind, r->kind)) agree = 0;
        }
        if (!ncand) {
            status = objc_fail(a, "unmapped-source-send", e->slice, e->address, "%s: no %s send of the receipt is at %s", p->provider_id,
                               s->selector ? s->selector : "(unresolved selector)", where);
            continue;
        }
        if (s->origin != OBJC_ORIGIN_OPEN) {
            if (s->method_kind && !nkind)
                status = objc_fail(a, "source-binary-disagreement", e->slice, e->address, "the artifact measures %s%s %s; the receipt at %s says %s",
                                   s->method_kind, s->receiver ? s->receiver : "?", s->selector, where, first->kind);
            continue;
        }
        snprintf(prov, sizeof prov, "%s (sha256 %s), source receipt %.16s", where, in->sha256, a->src_sha256);
        if (!agree || !strcmp(first->receiver, "-")) {
            char reason[1400];
            if (!agree) snprintf(reason, sizeof reason, "the source receipt has %zu %s sends at %s with different receivers",
                                 ncand, s->selector, where);
            else snprintf(reason, sizeof reason, "at %s the source receipt gives the receiver static type %s (%s), which names no class",
                          where, first->type, first->form);
            if (objc_set_string(&s->reason, reason) || objc_set_string(&s->provenance, prov)) return objc_fail(a, "out-of-memory", NULL, 0, "source");
            continue;
        }
        snprintf(basis, sizeof basis, "source receipt %.16s: %s %s at %s, static type %s", a->src_sha256, first->form, s->selector, where, first->type);
        if (objc_set_string(&s->receiver, first->receiver) || objc_set_string(&s->method_kind, first->kind) ||
            objc_set_string(&s->basis, basis) || objc_set_string(&s->provenance, prov) || objc_set_string(&s->reason, NULL))
            return objc_fail(a, "out-of-memory", NULL, 0, "source");
        s->origin = OBJC_ORIGIN_SOURCE; s->exact = 0; s->allocated = 0;
    }
    return status;
}

/* ---- --dsym (report.h objc_dsym_bind) ---- */
static void uuid_text(const uint8_t *u, char out[37]) {
    snprintf(out, 37, "%02X%02X%02X%02X-%02X%02X-%02X%02X-%02X%02X-%02X%02X%02X%02X%02X%02X", u[0], u[1], u[2], u[3], u[4], u[5],
             u[6], u[7], u[8], u[9], u[10], u[11], u[12], u[13], u[14], u[15]);
}

/* e's inline chain from m. A chain whose outermost function is not the artifact's symbol for the site is a
 * dsym-mismatch; one with no linkage name there (a C or Objective-C function) is kept unconfirmed. */
static int bind_chain(ObjcAnalysis *a, ObjcEvidence *e, const ObjcInlineMap *m) {
    size_t n = objc_inline_chain(m, e->address, NULL, 0), k;
    uint32_t *nodes;
    const char *outer;
    char why[200];
    if (n == OBJC_INLINE_AMBIGUOUS) { e->chain_ambiguous = 1; return 0; }
    if (!n || !e->function) return 0;
    if (!(nodes = malloc(n * sizeof *nodes))) return objc_fail(a, "out-of-memory", e->slice, e->address, "inline chain");
    objc_inline_chain(m, e->address, nodes, n);
    outer = m->nodes[nodes[0]].linkage;
    if (outer && !objc_symbol_names_linkage(e->function, outer)) {
        free(nodes);
        return objc_fail(a, "dsym-mismatch", e->slice, e->address, "the .dSYM puts this %s send in %s, the artifact's symbol "
                         "there is %s", e->slice, outer, e->function);
    }
    if (!(e->chain = calloc(n, sizeof *e->chain)) || !(e->chain_die = calloc(n, sizeof *e->chain_die))) {
        free(nodes); free(e->chain); e->chain = NULL;
        return objc_fail(a, "out-of-memory", e->slice, e->address, "inline chain");
    }
    e->nchain = n;
    for (k = 0; k < n; k++) {
        const ObjcInlineNode *x = &m->nodes[nodes[k]];
        ObjcV0Function f;
        e->chain_die[k] = x->die;
        if (x->linkage && !objc_v0_function(x->linkage, &f, why, sizeof why)) { e->chain[k] = f.path; f.path = NULL; objc_v0_function_free(&f); }
    }
    free(nodes);
    return 0;
}

int objc_dsym_bind(ObjcAnalysis *a) {
    const ObjcDsym *d = a->dsym;
    size_t i, j;
    int rc = OBJC_OK;
    char ua[37], ud[37];
    if (!d) return OBJC_OK;
    for (i = 0; i < a->n_slice_uuids; i++) {
        const ObjcSliceUuid *u = &a->slice_uuids[i];
        for (j = 0; j < d->nslices && strcmp(d->slices[j].arch, u->arch); j++) ;
        if (!u->has_uuid) { rc = objc_fail(a, "dsym-mismatch", u->arch, 0, "the artifact's %s slice has no LC_UUID to bind a .dSYM to", u->arch); continue; }
        uuid_text(u->uuid, ua);
        if (j == d->nslices) rc = objc_fail(a, "dsym-mismatch", u->arch, 0, "the .dSYM has no %s slice for the artifact's (LC_UUID %s)", u->arch, ua);
        else if (memcmp(d->slices[j].uuid, u->uuid, 16)) {
            uuid_text(d->slices[j].uuid, ud);
            rc = objc_fail(a, "dsym-mismatch", u->arch, 0, "the artifact's %s slice has LC_UUID %s, the .dSYM's %s", u->arch, ua, ud);
        }
    }
    if (rc) return rc;
    for (i = 0; i < a->n_evidence; i++) {
        ObjcEvidence *e = &a->evidence[i];
        if (e->kind != OBJC_EV_DISPATCH_CALL || e->image || !e->slice) continue;
        for (j = 0; j < d->nslices && strcmp(d->slices[j].arch, e->slice); j++) ;
        if (j == d->nslices) { rc = objc_fail(a, "dsym-mismatch", e->slice, e->address, "the .dSYM has no %s slice", e->slice); continue; }
        if (bind_chain(a, e, &d->slices[j].map)) rc = OBJC_CANNOT_MEASURE;
    }
    return rc;
}

char **objc_inline_node_paths(const ObjcInlineMap *m) {
    char **p = calloc(m->nnodes ? m->nnodes : 1, sizeof *p), why[200];
    size_t i;
    for (i = 0; p && i < m->nnodes; i++) {
        ObjcV0Function f;
        if (m->nodes[i].linkage && !objc_v0_function(m->nodes[i].linkage, &f, why, sizeof why)) {
            p[i] = f.path; f.path = NULL; objc_v0_function_free(&f);
        }
    }
    return p;
}

void objc_inline_node_paths_free(char **paths, size_t n) {
    size_t i;
    for (i = 0; paths && i < n; i++) free(paths[i]);
    free(paths);
}

void objc_inlined_free(ObjcInlinedPath *p, size_t n) {
    size_t i, k;
    for (i = 0; p && i < n; i++) {
        free(p[i].symbol);
        for (k = 0; k < p[i].nchain; k++) free(p[i].chain[k]);
        free(p[i].chain);
    }
    free(p);
}

int objc_inline_copies(const ObjcInlineMap *m, char *const *paths, const char *path, ObjcInlinedPath **out, uint32_t **leaf,
                       size_t *n) {
    unsigned char *code = calloc(m->nnodes ? m->nnodes : 1, 1);
    size_t i, k, depth;
    *out = NULL; *leaf = NULL; *n = 0;
    if (!code) return -1;
    for (i = 0; i < m->nranges; i++) if (m->ranges[i].hi > m->ranges[i].lo) code[m->ranges[i].node] = 1;
    for (i = 0; i < m->nnodes; i++) {
        uint32_t x = (uint32_t)i, *l;
        ObjcInlinedPath *e;
        const char *root;
        if (m->nodes[i].parent == UINT32_MAX || !code[i] || !paths[i] || strcmp(paths[i], path)) continue;
        for (depth = 1; m->nodes[x].parent != UINT32_MAX && paths[x] && depth <= m->nnodes; depth++) x = m->nodes[x].parent;
        if (m->nodes[x].parent != UINT32_MAX || !paths[x]) continue;
        root = m->nodes[x].linkage;
        if (!(e = realloc(*out, (*n + 1) * sizeof *e))) goto oom;
        *out = e;
        if (!(l = realloc(*leaf, (*n + 1) * sizeof *l))) goto oom;
        *leaf = l; l[*n] = (uint32_t)i;
        e = &e[(*n)++];
        e->nchain = 0;
        if (!(e->symbol = strdup(root)) || !(e->chain = calloc(depth, sizeof *e->chain))) {
            if (!e->symbol) e->chain = NULL;
            goto oom;
        }
        e->nchain = depth;
        for (x = (uint32_t)i, k = depth; k--; x = m->nodes[x].parent)
            if (!(e->chain[k] = strdup(paths[x]))) goto oom;
    }
    free(code);
    return 0;
oom:
    free(code);
    objc_inlined_free(*out, *n); free(*leaf);
    *out = NULL; *leaf = NULL; *n = 0;
    return -1;
}

void objc_base_symbol(const char *symbol, char *buf, size_t bufsz) { base_symbol(symbol, buf, bufsz); }

int objc_symbol_names_linkage(const char *sym, const char *linkage) {
    char s[4096], l[4096], u[4096];
    base_symbol(sym, s, sizeof s);
    base_symbol(linkage, l, sizeof l);
    snprintf(u, sizeof u, "_%s", l);
    return !strcmp(s, l) || !strcmp(s, u);
}
