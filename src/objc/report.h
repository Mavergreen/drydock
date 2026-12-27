/* report.h -- the analysis records every objc-compat module shares, and their lifetime.
 *
 * Stage entry points return 0 when the stage measured, 4 after appending a cannot-measure
 * error; strict policy's 1 for blocking findings is the front end's (main.m). The reader and
 * binding adapter produce observations (evidence), binding mappings and cannot-measure errors;
 * the reference loader the versioned facts; classify.c one finding with a verdict per send.
 *
 * Every stored string is a heap copy owned by the ObjcAnalysis. Unknown values are NULL,
 * never a guessed name. */
#ifndef OBJC_COMPAT_REPORT_H
#define OBJC_COMPAT_REPORT_H
#include <stddef.h>
#include <stdint.h>
#include "dwarf-info.h"

#define OBJC_OK            0
#define OBJC_CANNOT_MEASURE 4

typedef enum {
    /* Conventional Objective-C metadata. */
    OBJC_EV_CLASS_DEF,       /* __objc_classlist entry: name=class, owner=superclass or NULL; symbol "root"
                              * when the superclass slot is a measured null, "unmeasured" when unreadable */
    OBJC_EV_CATEGORY_DEF,    /* __objc_catlist entry: name=category, owner=target class */
    OBJC_EV_METHOD_DEF,      /* owner=class, method_kind=+/-, selector; name=category or NULL */
    OBJC_EV_SELREF,          /* __objc_selrefs slot at address: selector */
    OBJC_EV_CLASSREF,        /* __objc_classrefs/__objc_superrefs slot: name=class */
    OBJC_EV_METADATA_USE,    /* code at address reads a selref/classref slot at target */
    /* objc2 lazily cached producers. */
    OBJC_EV_SEL_CACHE,       /* static at address, symbol; selector from its fetch site bytes */
    OBJC_EV_CLASS_CACHE,     /* static at address, symbol; name=class from its fetch site */
    OBJC_EV_CACHE_FETCH,     /* code at address passes cache target + literal to fetch */
    OBJC_EV_CACHE_USE,       /* code at address references cache target other than to fetch */
    /* Runtime registration/lookup with a recovered literal argument. */
    OBJC_EV_SEL_REGISTER,    /* call at address; name=callee; selector=literal */
    OBJC_EV_CLASS_LOOKUP,    /* call at address; name=callee; owner=literal class */
    /* Dispatch/allocation entry points (receiver/selector proof is a later stage). */
    OBJC_EV_DISPATCH_CALL,   /* call/jump at address to name=callee */
    /* A runtime method registration (class_addMethod) call at address; name=callee. It must lie
     * in code provider.c attests, or the artifact is cannot-measure. */
    OBJC_EV_METHOD_REGISTRATION,
    /* A sel_registerName call at address whose argument is not a literal; name=callee. Recorded, instead of
     * refused, only under defer_computed_selectors; provider.c refuses it unless a verified group explains it. */
    OBJC_EV_SEL_COMPUTED,
    /* A call or jump at address to target, one of bridge_roots; receiver is rdi's operand. */
    OBJC_EV_BRIDGE_CALL,
    /* A direct call or tail jump at address to target, another function's start, from an implementation a method list
     * or self_callers names, passing the caller's own argument 0 in rdi (method-self.c types the callee's argument 0). */
    OBJC_EV_SELF_CALL
} ObjcEvidenceKind;

/* Where a register value at a dispatch site came from, as the reader's per-function value
 * propagation measured it. `ref` is the cache static, reference slot, literal, producing call
 * site or argument register (0 rdi .. 5 r9) the form names; `text` the recovered name, if any. */
typedef enum {
    OBJC_VAL_NONE,          /* the entry point takes no such operand (objc_alloc's selector) */
    OBJC_VAL_UNKNOWN,       /* nothing this reader models: a field, a computed value, a merge */
    OBJC_VAL_ARGUMENT,      /* the enclosing function's incoming argument register ref */
    OBJC_VAL_SEL_CACHE,     /* loaded from, or fetched into, objc2 selector cache ref */
    OBJC_VAL_CLASS_CACHE,   /* loaded from, or fetched into, objc2 class cache ref */
    OBJC_VAL_SELREF,        /* loaded from __objc_selrefs slot ref */
    OBJC_VAL_CLASSREF,      /* loaded from __objc_classrefs slot ref */
    OBJC_VAL_SEL_LITERAL,   /* sel_registerName/Sel::register_unchecked of the C string at ref */
    OBJC_VAL_CLASS_LITERAL, /* objc_getClass-family lookup of the C string at ref */
    OBJC_VAL_SEL_NSSTRING,  /* NSSelectorFromString(NSString::from_str(bytes at ref, len)) */
    OBJC_VAL_RESULT,        /* the return value of the dispatch call at site ref */
    OBJC_VAL_SUPERREF       /* a super send's objc_super class field, loaded from __objc_superrefs (or, for
                             * objc_msgSendSuper, __objc_classrefs) slot ref; text the class named */
} ObjcValueForm;

typedef struct {
    ObjcValueForm form;
    uint64_t ref;
    char *text;
} ObjcValue;

/* A path condition at a dispatch site: on every direct path the reader follows to the site, the
 * BOOL result of the dispatch at `site` was tested (`test al, al` then je/jne) and found `value`
 * (1 YES, 0 NO), and that dispatch has not run again since. Blocks reached only indirectly carry
 * none; a merge keeps only the conditions every predecessor carries. */
typedef struct { uint64_t site; int value; } ObjcCond;
#define OBJC_MAX_CONDS 8

typedef struct {
    ObjcEvidenceKind kind;
    char *slice;        /* lipo-style arch of the slice, e.g. "x86_64" */
    uint64_t address;   /* VM address of the record or code site */
    uint64_t target;    /* referenced slot/cache, 0 when none */
    char *owner;
    char *method_kind;  /* "+", "-" or NULL */
    char *selector;
    char *name;
    char *symbol;       /* raw symbol naming the record, or NULL */
    char *types;        /* OBJC_EV_METHOD_DEF only: the method's type encoding, or NULL when unread */
    uint64_t def;       /* OBJC_EV_METHOD_DEF only: the class or category record (its address) whose list holds it */
    /* OBJC_EV_CLASSREF: the library its two-level bind names (an install name, or the reader's parenthesized
     * special ordinal: "(flat lookup)" ...); OBJC_EV_CLASS_DEF: its superclass reference's; OBJC_EV_CATEGORY_DEF: its
     * target's. NULL when the reference is no bind (a class of the image itself). */
    char *bound;
    /* OBJC_EV_DISPATCH_CALL only: the receiver, selector and first argument operands. */
    ObjcValue receiver, sel, arg;
    char *function;     /* the symbol of the function containing a code site, or NULL */
    ObjcCond conds[OBJC_MAX_CONDS]; size_t nconds;   /* OBJC_EV_DISPATCH_CALL only */
    /* OBJC_EV_DISPATCH_CALL only: 0 for a call measured once; for one call a compiler merged from
     * several sends (macho-reader.c, split per incoming path), the address of the instruction that
     * ends this record's predecessor path -- one record per path, each with that path's operands. */
    uint64_t incoming;
    /* The image the record was read from: 0 the artifact, k a shipped image (shipped[k - 1]). Only
     * class, category and method definitions come from shipped images (main.m "The shipped closure"). */
    size_t image;
    /* OBJC_EV_DISPATCH_CALL under --dsym (objc_dsym_bind): the inline chain holding the site, outermost first, each a
     * v0 path or NULL, with its DIE offset; nchain 0 when no subprogram holds it, and chain_ambiguous when the
     * .dSYM's ranges there do not nest. */
    char **chain; uint64_t *chain_die; size_t nchain;
    int chain_ambiguous;
    int chain_refused;  /* inline-match-disagrees already reported for this site */
} ObjcEvidence;

/* A dylib load command of a measured slice: how is load, weak, reexport, lazy or upward. */
typedef struct { char *slice, *path, *how; } ObjcDylib;

/* A non-system image the artifact loads, found inside the shipped root and read for its interface
 * only (main.m "The shipped closure"): its classes, categories, methods, loads and run paths. */
typedef struct {
    char *path;          /* realpath, relative to the shipped root */
    char *abs;           /* realpath */
    char *sha256;
    char *install;       /* the load command's path that first named it */
    char *how;           /* that load command's kind: load or reexport */
    size_t loader;       /* the image that loads it: 0 the artifact, k shipped[k - 1] */
    ObjcDylib *dylibs; size_t n_dylibs;
    char **rpaths; size_t n_rpaths;
    size_t classes;      /* class definitions read from it */
} ObjcShipped;

/* A cache static mapped through the binding adapter. Values come from the demangled symbol
 * and, only when a binding receipt supplies them, the source-declared class and kind. */
typedef struct {
    size_t evidence;    /* index of the OBJC_EV_SEL_CACHE / OBJC_EV_CLASS_CACHE record */
    char *form;         /* inherent-method, trait-method, free-fn or closure */
    char *crate;
    char *rust_owner;   /* impl self type or enclosing path, display form */
    char *rust_fn;
    char *demangled;
    char *receiver;     /* from a receipt only; NULL means unknown */
    char *method_kind;  /* from a receipt only */
    char *provenance;   /* the receipt's source column, or NULL */
} ObjcBinding;

typedef struct {
    char *code;         /* stable reason, e.g. "computed-selector-producer" */
    char *slice;        /* NULL when the failure is not slice-specific; resolve and refresh reuse it for a row's list name or "crates" */
    uint64_t address;
    char *detail;
    char *dependency;   /* the install name a dependency error is about, under --dependency-map; else NULL */
    char *loader;       /* with dependency: the image that loads it, by its name in the map */
} ObjcError;

/* A declared result, from the SDK signature companion (tools/objc-sdk-inventory.c header), with
 * schema 2's parameter facts: gprs, the declared parameters' SysV x86_64 GPR count without self,
 * _cmd or a hidden result pointer (-1 for "-", unclassified), and variadic (0 or 1). */
typedef struct {
    char *record, *owner, *method_kind, *selector, *result_kind, *result_class, *source;
    int gprs, variadic;
    int overlay;   /* an overlay's Headers declare it, not an SDK's */
} ObjcSignature;

/* An interface and its declared superclass ("-" for a root), from the eleven-column facts. */
typedef struct { char *name, *super; } ObjcClassFact;

/* One dispatch site's receiver/use closure. Closed: receiver and method_kind set, reason NULL.
 * Open: receiver NULL (never guessed) and reason says what is missing. */
typedef enum {
    OBJC_ORIGIN_OPEN,       /* receiver unknown */
    OBJC_ORIGIN_MEASURED,   /* class operand, allocation or declared result, binary only */
    OBJC_ORIGIN_RECEIPT,    /* the reviewed binding receipt */
    OBJC_ORIGIN_R2,         /* reviewed Rust monomorphized type evidence (source-evidence.c) */
    OBJC_ORIGIN_DOWNCAST,   /* a proven isKindOfClass: YES on the same value (classify.c) */
    OBJC_ORIGIN_SOURCE,     /* a provider body's source receipt, by its line table (source-evidence.c) */
    OBJC_ORIGIN_R3,         /* a reviewed positional row (source-evidence.c) */
    OBJC_ORIGIN_OWN_SOURCE, /* a row of the artifact's own-source receipt (own-source.c) */
    OBJC_ORIGINS
} ObjcOrigin;

/* Where an open receiver comes from, as far as the reader models it (binding.c): R3 checks a row's
 * stated position against it. */
typedef enum { OBJC_RECV_OTHER, OBJC_RECV_RESULT, OBJC_RECV_ARGUMENT, OBJC_RECV_UNMODELLED } ObjcRecvFrom;

typedef struct {
    size_t evidence;    /* index of the OBJC_EV_DISPATCH_CALL record */
    char *selector;     /* NULL when the selector itself is unresolved */
    char *receiver;
    char *method_kind;
    char *basis;        /* how the receiver was closed, or the chain that failed */
    char *reason;
    ObjcOrigin origin;
    int allocated;      /* the receiver is the direct result of +alloc of `receiver` */
    int exact;          /* receiver is exactly that class (a class operand), not a subclass */
    char *provenance;   /* source citation of a receipt/R2/R3 row, or NULL */
    char *protocol;     /* where receiver is an id<P> and no class: the 10.9 protocol, P or one it inherits, that requires the
                         * method (own-source.c); else NULL */
    char *bound;        /* the library the receiver's class reference binds (ObjcEvidence.bound), when its class is the
                         * class object a bound reference names; NULL when it came by name or is not known */
    ObjcRecvFrom recv_from;   /* an open receiver's modelled origin */
    size_t recv_send;         /* OBJC_RECV_RESULT: the dispatch evidence whose result it is */
} ObjcSend;

/* ---- reference set (reference.c) ---- */
typedef struct ObjcMap ObjcMap;   /* string -> string, owned; see reference.c */
ObjcMap *objc_map_create(void);
void objc_map_destroy(ObjcMap *m);
/* 0 stored, 1 key already present (value left), -1 out of memory. */
int objc_map_put(ObjcMap *m, const char *key, const char *value);
const char *objc_map_get(const ObjcMap *m, const char *key);

typedef struct { char *name, *super, *root, *image; } ObjcRtClass;
#define OBJC_CHAIN_MAX 64   /* the longest superclass chain a lookup follows */
/* An overlay (main.c load_overlay): the facts of a set of images that replace or join the floor's, for one analysis.
 * An image that replaces a floor image has its ID; replaces is then that ID, else NULL. */
typedef struct { char *id, *install_name, *uuid, *replaces; int floor_added; } ObjcOverlayImage;
enum { OBJC_OVERLAY_RUNTIME, OBJC_OVERLAY_PUBLIC, OBJC_OVERLAY_SIGNATURES, OBJC_OVERLAY_FILES };
extern const char *const objc_overlay_file[OBJC_OVERLAY_FILES];
typedef struct {
    char *name, *dir, *manifest_sha256, *file_sha256[OBJC_OVERLAY_FILES];
    ObjcOverlayImage *images; size_t n_images;
    char **weak_absent; size_t n_weak_absent;
    char **root_exceptions; size_t n_root_exceptions;
} ObjcOverlay;
void objc_overlay_free(ObjcOverlay *ov);
typedef struct {
    char *id, *cls, *construction, *concrete;   /* construction: space-joined steps */
    char **chain; size_t nchain;
    char **below; size_t nbelow;                /* selectors resolving below `cls` */
    char **below_owner;                         /* each one's implementing class, as the capture measured it */
} ObjcClusterProbe;

/* ---- source receipt (tools/objc-source-inventory.c writes it, source-evidence.c reads it) ---- */
typedef struct { char *label, *sha256; } ObjcSourceInput;
typedef struct {
    char *file, *form, *kind, *selector, *receiver, *type, *owner;
    uint32_t sl, sc, el, ec;            /* the expression's extent */
    uint32_t *anchors; size_t nanchors; /* line, column pairs of enclosing statement starts */
} ObjcSourceRow;
/* One row of an archive member's line table at its final address, inside the verified atom [lo, hi); seq is its
 * place in the order the members' line tables emitted their rows. */
typedef struct { uint64_t addr, lo, hi; char *file; uint32_t line, col; size_t seq; } ObjcLine;
/* Sort rows by address, rows at one address in emission order, so the last row emitted at an address is the one that
 * governs it, as in a DWARF line table, on every host; and the row governing va inside its atom, or NULL. */
void objc_sort_lines(ObjcLine *lines, size_t n);
const ObjcLine *objc_line_at(const ObjcLine *lines, size_t n, uint64_t va);

/* ---- build evidence (main.m parses it, source-evidence.c checks it) ---- */
typedef struct { char *demangled, *selector, *receiver, *kind, *provenance; } ObjcReceiptRow;
typedef struct { char *name, *version, *checksum, *disambiguator; } ObjcCrate;
typedef struct { char *rust_type, *cls, *source; } ObjcTypeMap;
/* Schema 2: a file a row rests on, and a guarded send a guard record covers. */
typedef struct { char *cite, *sha256; } ObjcCite;
typedef struct { char *selector; uint64_t count; } ObjcCover;
/* An inlined copy of a row's function (`inlined_path`): the artifact symbol of its outermost function, and the
 * demangled paths from that function down to the row's. */
typedef struct { char *symbol; char **chain; size_t nchain; } ObjcInlinedPath;
/* An inlined copy analyze confirmed for a row (source-evidence.c check_inlined): the .dSYM slice's arch, the copy's DIE
 * and its inlined_path entry. A row reaches a send in a copy only through one of these. */
typedef struct { const char *slice; uint64_t die; size_t entry; } ObjcCopy;
typedef struct {
    char *id, *symbol, *rust_type, *position, *kind, *source;
    char **selectors; size_t nselectors;
    char *path, *note; char **symbols; size_t nsymbols;     /* schema 2 */
    ObjcInlinedPath *inlined; size_t ninlined;
    ObjcCopy *copies; size_t ncopies;
    ObjcCite *sources; size_t nsources;
    int used, checked, valid;
} ObjcTypeEvidence;
/* R3: a reviewed positional row (build evidence `position_evidence`; source-evidence.c header). */
typedef struct {
    char *id, *symbol, *kind, *cls, *form, *position_selector, *rust_type, *field, *source;
    char **selectors; size_t nselectors;
    char *path, *note; char **symbols; size_t nsymbols;     /* schema 2 */
    ObjcInlinedPath *inlined; size_t ninlined;
    ObjcCopy *copies; size_t ncopies;
    ObjcCite *sources; size_t nsources;
    int used, checked, valid;
} ObjcPositionEvidence;
typedef struct {
    char *id, *symbol, *selector, *guard_selector, *fallback;
    char *source_file, *source_sha256, *source_revision, *patches_sha256, *features;
    uint64_t source_line;
    char *review_status, *reviewer, *review_reason;
    char *path; char **symbols; size_t nsymbols;            /* schema 2 */
    ObjcInlinedPath *inlined; size_t ninlined;
    ObjcCopy *copies; size_t ncopies;
    ObjcCite *sources; size_t nsources;
    ObjcCover *covers; size_t ncovers;
    int used, checked, valid;
} ObjcGuardRecord;

/* A 64-bit slice of the artifact: its arch and LC_UUID, if it has one. */
typedef struct { char arch[16]; uint8_t uuid[16]; int has_uuid; } ObjcSliceUuid;

/* A class symbol an image exports: _OBJC_CLASS_$_SYMBOL is the class at addr, which the runtime calls name. NAME is NULL
 * for an export that is no class here: a symbol another library supplies, or an address holding no class. */
typedef struct { char *symbol, *name; uint64_t addr; } ObjcClassExport;

typedef enum { OBJC_FLOOR_SUPPORTED, OBJC_PROVIDED, OBJC_GUARDED, OBJC_UNSUPPORTED, OBJC_UNRESOLVED, OBJC_SPI } ObjcVerdict;
typedef struct {
    char *id;
    size_t send;        /* index into sends */
    ObjcVerdict verdict;
    char *framework;    /* image/framework of the implementation or later declaration, or NULL */
    char *closure;      /* measured | receipt | R1 | R2 | downcast | source | R3 | own-source | NULL (receiver open) */
    char *proof;        /* the basis of the verdict, or why it is unresolved */
    char *alternatives; /* space-joined classes a receiver could still be, or NULL */
    char *spi_owner;    /* OBJC_SPI: the class that implements the undeclared method, or the undeclared class itself; NULL, with the
                         * three below, for any other verdict and for a send that more than one such class answers */
    char *spi_overlay;  /* the overlay whose facts say so */
    char *spi_kind, *spi_selector;   /* the message sent */
    int r1;             /* availability rests on the R1 root-method witness */
    size_t image;       /* the image whose code closed it: 0 none (the floor, or nothing), 1 the
                         * artifact, k + 1 shipped[k - 1] */
    char *deviation;    /* the objc-api deviation record excusing this blocking finding, or NULL (main.m) */
} ObjcFinding;

typedef struct {
    char *artifact_path;
    char *artifact_name;          /* under --dependency-map: what messages call the artifact; else NULL */
#define OBJC_ARTIFACT_NAME(a) ((a)->artifact_name ? (a)->artifact_name : (a)->artifact_path)
    char *binding_receipt_path;   /* optional */
    char *signatures_path;        /* optional: companion signatures, schema 1 */
    char *facts_path;             /* optional: eleven-column SDK facts, for superclasses */
    uint64_t limit_undecoded_bytes; /* code bytes the decoder could not walk (sweep-checked) */
    uint64_t limit_undecoded_attested; /* of those, the remainders that passed only through attest.c */
    ObjcEvidence *evidence; size_t n_evidence, cap_evidence;
    ObjcBinding *bindings;  size_t n_bindings, cap_bindings;
    ObjcError *errors;      size_t n_errors, cap_errors;
    ObjcSignature *signatures; size_t n_signatures, cap_signatures;
    ObjcClassFact *classes; size_t n_classes, cap_classes;
    ObjcSend *sends;        size_t n_sends, cap_sends;
    int references_loaded;
    /* Analyzer pipeline (main.m) only; the reader driver leaves these empty. */
    int findings_mode;            /* open sends become unresolved findings, not errors */
    int metadata_only;            /* read only load commands and Objective-C metadata, no code */
    int defer_computed_selectors; /* a computed sel_registerName is OBJC_EV_SEL_COMPUTED, not refused (analyze, with a group) */
    uint64_t *bridge_roots; size_t n_bridge_roots; /* own-absent roots' final addresses: calls to them are OBJC_EV_BRIDGE_CALL */
    struct ObjcTailExcuse *tail_excuses; size_t n_tail_excuses;   /* the caller's, read when the artifact's tails are */
    uint64_t *self_callers; size_t n_self_callers; /* schema-2 group members' implementations: their calls are OBJC_EV_SELF_CALL */
    char **rpaths; size_t n_rpaths;               /* the measured slice's LC_RPATHs */
    ObjcShipped *shipped; size_t n_shipped;       /* the shipped closure beyond the artifact (main.m) */
    char **image_paths; size_t n_image_paths;     /* 0 the artifact's path relative to the root, k shipped[k - 1]'s */
    ObjcDylib *dylibs;      size_t n_dylibs, cap_dylibs;
    char *references_dir;         /* versioned set: runtime/newer/cluster facts load from here */
    char *runtime_os, *runtime_build, *runtime_arch;   /* the manifest's runtime identity */
    char **manifest_roots; size_t n_manifest_roots;     /* the manifest's root_selectors */
    char **manifest_exceptions; size_t n_manifest_exceptions; int have_manifest_exceptions;  /* root_exceptions */
    /* root_subset_exceptions: "SELECTOR\tKINDS\tCLASS CLASS ..." per entry, KINDS "+-", "+" or "-" */
    char **manifest_subsets; size_t n_manifest_subsets; int have_manifest_subsets;
    char *runtime_tool_sha256;    /* the capture tool source the manifest names (the witness identity) */
    char **r1_exceptions; size_t n_r1_exceptions;  /* measured non-implementing classes; set only when they are the reviewed ones */
    /* The classes the analyzed closure defines (classify.c objc_measure_class_roots): "CLASS\tROOT" per
     * measured class, a reason naming each class or dependency that keeps R1 off receivers of unknown
     * class, and whether R1 applies to them (the reader refuses run-time class creation outright). */
    char **class_roots; size_t n_class_roots;
    char **roots_blocking; size_t n_roots_blocking;
    char **uncaptured_deps; size_t n_uncaptured_deps;
    int r1_unknown;
    ObjcRtClass *rt_classes; size_t n_rt_classes, cap_rt_classes;
    ObjcMap *rt_class, *rt_method, *rt_witness, *rt_behavior, *rt_image_role, *rt_override;
    /* The floor link closure (reference.c objc_floor_closure): each image row's path -> its ID, shadowed
     * method rows, "IMAGE\tDEP\tKIND" per image-dep row, the capture's schema (2 carries image-dep rows),
     * the distinct class names, and the artifact's closure, ID -> ID, once computed. */
    ObjcMap *rt_image_path, *rt_method_shadowed, *fl_closure;
    char **rt_deps, **rt_required; size_t n_rt_deps, n_rt_required, n_rt_names;
    int rt_schema;
    ObjcMap *nw_method, *nw_class, *fl_method, *fl_class, *nw_later_sel;
    char **root_selectors; size_t n_root_selectors;
    size_t n_witness;
    ObjcClusterProbe *probes; size_t n_probes;
    /* Build evidence, schema 1 or 2 (NULL/0 when none was given). */
    int have_build_evidence, be_schema;
    char *be_artifact_sha256, *be_source_revision, *be_patches_sha256, *be_features, *be_tree_sha256;
    char *source_root, *crate_sources, *sdk_root;   /* where schema-2 cites resolve (source-hash.c) */
    char *floor_sdk_header_tree_sha256;            /* the reference manifest's; sdk: cites need --sdk-root to have it */
    int sdk_root_checked, sdk_root_pinned;
    char *artifact_sha256;        /* measured by the front end */
    ObjcReceiptRow *receipt; size_t n_receipt;
    ObjcCrate *crates; size_t n_crates;
    ObjcTypeMap *typemap; size_t n_typemap;
    ObjcTypeEvidence *types; size_t n_types;
    ObjcPositionEvidence *positions; size_t n_positions;
    ObjcGuardRecord *guards; size_t n_guards;
    /* A source receipt (--source-receipt), and whether it was given. */
    char *src_path, *src_sha256, *src_sdk, *src_libclang;
    ObjcSourceInput *src_inputs; size_t n_src_inputs;
    ObjcSourceRow *src_rows; size_t n_src_rows;
    struct ObjcOwnSource *own;    /* --own-source-receipt, read (own-source.h) */
    ObjcFinding *findings;  size_t n_findings, cap_findings;
    /* Providers (provider.c): declarations from --provider-prefix, their build evidence and what
     * verification found. */
    struct ObjcProvider *providers; size_t n_providers;
    /* The undecoded-bytes sweep's attestation (attest.c): --link-map parsed, its sha256 and the one the build
     * evidence records, the --object-dir list, and the objects found, by map file index. */
    struct ObjcLinkMap *map;
    char link_map_sha256[65];
    char *be_link_map_sha256;
    char **object_dirs; size_t n_object_dirs;
    struct ObjcObjectSlot *objects;
    ObjcMap *nw_encoding;         /* newer SDK: "class\tkind\tselector" -> type encoding */
    ObjcMap *nw_proto_encoding;   /* newer SDK: "protocol\tkind\tselector" -> type encoding, required methods only */
    ObjcMap *fl_proto_required;   /* floor SDK: the same, */
    ObjcMap *fl_proto_optional;   /* and its optional methods */
    ObjcMap *later_adopters;      /* the same keys -> the class that classify.c's adopts_only_later named, or "" */
    char **nw_conforms; size_t n_nw_conforms;   /* newer SDK: "class\tprotocol", each adoption */
    char **nw_inherits; size_t n_nw_inherits;   /* newer SDK: "protocol\tprotocol it inherits" */
    char **fl_conforms; size_t n_fl_conforms;   /* floor SDK: the same rows (objc_floor_sdk_conforms) */
    char **fl_inherits; size_t n_fl_inherits;
    ObjcMap *coverage;            /* coverage.tsv: unit -> "covered", or "excluded" when a side unit-excludes it */
    ObjcMap *unit_images;         /* each unit's own image, realpath'd as its header paths are -> the unit */
    ObjcMap *floor_units;         /* each unit a floor row of coverage.tsv names -> itself */
    char **uncovered_units; size_t n_uncovered_units;   /* linked images objc_image_covered rejects, sorted (classify.c) */
    int uncovered_measured;       /* classify.c computed uncovered_units (the report prints null otherwise) */
    /* Argument registers (reference.c): selector -> the most parameter GPRs any declaration takes, and C
     * function -> its GPRs; "-" unbounded. Each catalog flag says it loaded (objc_load_gprs_catalogs). */
    ObjcMap *sel_gprs, *fn_gprs;
    int have_floor_sel_gprs, have_newer_sel_gprs, have_fn_gprs;
    ObjcMap *fn_home;             /* C function -> the install-name prefix it lives under, "" none (reference.c note_home) */
    ObjcMap *sel_relied;          /* selector -> what the reader's sends of it rely on (objc_rely_selector_gprs) */
    ObjcMap *sel_variadic;        /* selector -> "1": a signature catalog row declares it variadic */
    ObjcMap *sel_oversix;         /* selector -> "1": a declaration takes more than six parameter GPRs */
    /* Struct results (reference.c): selector -> the most bytes any declaration's or implementation's result takes in
     * memory, "-" when one returns otherwise or does not read; have_sel_result once both SDKs are read (the reference set
     * reads the floor runtime before them). sel_result_relied: what the reader's sends rely on (objc_rely_selector_result). */
    ObjcMap *sel_result, *sel_result_relied;
    int have_sel_result;
    ObjcDsym *dsym;               /* --dsym, opened */
    char ***dsym_paths;           /* per .dSYM slice, its objc_inline_node_paths, once asked */
    ObjcSliceUuid *slice_uuids; size_t n_slice_uuids;   /* the artifact's 64-bit slices */
    /* Under overlay_image (overlay.c), of the x86_64 slice: LC_ID_DYLIB's name, the slice's SHA-256, its first __objc*
     * section, and the class symbols it exports. */
    int overlay_image;
    char *install_name, *objc_section;
    char x86_64_sha256[65];
    ObjcClassExport *class_exports; size_t n_class_exports, cap_class_exports;
    struct ObjcSelfImp *self_imps; size_t n_self_imps;   /* method-self.c */
    ObjcOverlay *overlays; size_t n_overlays;   /* --overlay, sorted by name; the maps below are NULL without one */
    ObjcMap *ov_image;            /* overlay image ID -> overlay name */
    /* What each public.tsv and the floor SDK declare, a row left out when it or its class, category or protocol is unavailable: */
    ObjcMap *pub_method;          /* "class\tkind\tselector" -> "1", methods and property accessors */
    ObjcMap *pub_unavailable;     /* the same keys, for those declared unavailable, by themselves, their category or their class */
    ObjcMap *pub_class;           /* class -> "1" */
    ObjcMap *pub_proto;           /* "protocol\tkind\tselector" -> "1" */
    char **pub_conforms; size_t n_pub_conforms;   /* "class\tprotocol" */
    char **pub_inherits; size_t n_pub_inherits;   /* "protocol\tprotocol it inherits" */
    ObjcMap *rt_method_collides;  /* "class\tkind\tselector" -> "IMAGE and IMAGE": definitions with no known order */
} ObjcAnalysis;

ObjcAnalysis *objc_analysis_create(void);
void objc_analysis_destroy(ObjcAnalysis *a);
/* Copies the strings. Return 0, or -1 when out of memory (which also records an error). */
int objc_set_string(char **slot, const char *value);
/* Whether s is UTF-8 without overlongs, surrogates or code points past U+10FFFF: the report carries nothing else. */
int objc_utf8_ok(const unsigned char *s);
int objc_add_evidence(ObjcAnalysis *a, const ObjcEvidence *ev);
int objc_add_binding(ObjcAnalysis *a, const ObjcBinding *b);
/* Always returns OBJC_CANNOT_MEASURE, so a stage can `return objc_fail(...)`. */
int objc_fail(ObjcAnalysis *a, const char *code, const char *slice, uint64_t address,
              const char *fmt, ...) __attribute__((format(printf, 5, 6)));

/* Stage entry point: reads artifact_path's x86_64 code and metadata, then maps cache symbols
 * through the binding adapter. 0 = measured, 4 = at least one cannot-measure error. */
int objc_collect_artifacts(ObjcAnalysis *a);

/* binding.c, used by the reader. */
typedef enum { OBJC_FETCH_NONE, OBJC_FETCH_SEL, OBJC_FETCH_CLASS, OBJC_WRAP_SEL_CSTR,
               OBJC_WRAP_NSSTRING } ObjcFetchForm;
/* Whether `symbol` names a supported objc2 producer function: CachedSel/CachedClass::fetch
 * (objc2 0.6), Sel::register_unchecked (a selector from a C string; also the out-of-line body an
 * inlined fetch calls), or objc2-foundation 0.3's NSString::from_str (bytes + length). Anything
 * else, including an unparsable symbol, is OBJC_FETCH_NONE. */
ObjcFetchForm objc_binding_fetch_form(const char *symbol);
/* Whether `symbol` is an objc2 cache static (...::CACHED_SEL / ...::CACHED_CLASS):
 * 1 selector cache, 2 class cache, 0 neither. Mach-O suffixes like ".llvm.N" are ignored. */
int objc_binding_cache_kind(const char *symbol);
/* Maps every cache record in `a` through its symbol and the optional receipt. */
int objc_bind_caches(ObjcAnalysis *a);
/* Display demangling for diagnostics/tests; returns a malloc'd string or NULL. */
char *objc_binding_demangle(const char *symbol, char *why, size_t whysz);

/* demangle-v0.c: rustc-demangle's alternate ("{:#}") demangling of a v0 symbol, malloc'd, or NULL
 * with why for one it refuses. */
char *objc_demangle_v0(const char *symbol, char *why, size_t whysz);
/* A v0 function symbol as drydock-objc resolve sees it. Copies of one generic instance have the same
 * `own` bytes; they differ only past them. */
typedef struct {
    char *path;          /* objc_demangle_v0's text of the symbol's own path */
    char *own;           /* the mangled bytes of that path */
    char *suffix;        /* what follows the mangling: ".llvm.N", ".cold", ... */
    int instantiated;    /* an instantiating-crate path follows the own path */
    char *roots;         /* "name=dis\0" for every crate root the own path names, "" ending the list */
    char *crate, *crate_dis;   /* the crate root the path is defined under */
} ObjcV0Function;
int objc_v0_function(const char *symbol, ObjcV0Function *f, char *why, size_t whysz);
void objc_v0_function_free(ObjcV0Function *f);
/* Whether a suffix past the mangling ("", ".llvm.N", ".cold", ".cold.N", in any sequence) is one copies of
 * one generic instance may differ by. */
int objc_v0_copy_suffix(const char *s);

/* reference.c: loads signatures_path and facts_path when set. 0 = loaded (or nothing asked),
 * 4 = unreadable or malformed. */
int objc_load_references(ObjcAnalysis *a);
int objc_add_signature(ObjcAnalysis *a, const ObjcSignature *s);
int objc_add_class_fact(ObjcAnalysis *a, const ObjcClassFact *c);
int objc_add_send(ObjcAnalysis *a, const ObjcSend *s);
/* Receiver/use closure (binding.c) over collected evidence, bindings and loaded references:
 * one ObjcSend per dispatch call. 0 = every send closed, 4 = at least one stays open. */
int objc_close_sends(ObjcAnalysis *a);
/* The library a class operand loaded from a class-reference slot binds (its OBJC_EV_CLASSREF record's bound), or NULL
 * for any other operand. */
const char *objc_classref_bound(const ObjcAnalysis *a, const char *slice, const ObjcValue *v);

int objc_add_dylib(ObjcAnalysis *a, const char *slice, const char *path, const char *how);
int objc_add_finding(ObjcAnalysis *a, const ObjcFinding *f);
/* Duplicate a string array element-wise into *out; -1 out of memory. */
int objc_strv_push(char ***v, size_t *n, const char *s);

/* reference.c: the versioned set's runtime capture, newer-SDK catalog and floor declarations,
 * from references_dir (manifest already verified by the front end). 0 or 4. */
int objc_load_reference_set(ObjcAnalysis *a);
/* The declarations alone, from references_dir (objc_load_reference_set calls it): newer-sdk.tsv, floor-sdk.tsv and
 * coverage.tsv. The analyzer refuses a set without coverage.tsv (main.c NEED); a test driver's partial set without it
 * has no unit, so only what a loaded capture recorded is covered. 0 or 4. */
int objc_load_declarations(ObjcAnalysis *a);
/* Whether install name PATH is covered: an image the floor capture recorded, whose runtime contribution is measured,
 * or exactly the own image of a covered unit only the newer SDK has (a framework's NAME beside its Headers,
 * realpath'd as coverage.tsv's header paths are; a dylib's by its path). A floor unit's image the capture did not
 * record (JavaVM, RubyCocoa, a 32-bit-only framework) is not covered: its runtime was never measured. Nothing is
 * covered by lying in a bundle: not a plug-in, a nested framework that is no unit, or what a symlink out of the bundle
 * reaches. Anything a unit-excluded unit encloses (Versions/V aside) never is, captured or not; nor is a relative
 * name, or one with an empty, . or .. component. */
int objc_image_covered(const ObjcAnalysis *a, const char *path);
/* Whether the floor SDK's headers declare CLASS conforming to PROTOCOL: a conformance row of CLASS or of a superclass
 * the floor SDK declares, to PROTOCOL or to one inheriting it there. Declarations only, never runtime credit: neither
 * the floor capture nor the artifact's floor closure is consulted. */
int objc_floor_sdk_conforms(const ObjcAnalysis *a, const char *cls, const char *protocol);
/* Whether the floor SDK's PROTOCOL or one it inherits there, then named in BY, requires KIND SEL, and none of them has it
 * optional. */
int objc_floor_protocol_requires(const ObjcAnalysis *a, const char *protocol, const char *kind, const char *sel, char *by, size_t bysz);
/* Whether the floor SDK's PROTOCOL itself declares KIND SEL, required or optional. */
int objc_floor_protocol_declares(const ObjcAnalysis *a, const char *protocol, const char *kind, const char *sel);
/* Whether the newer SDK's PROTOCOL is FROM or inherits it there. */
int objc_newer_protocol_inherits(const ObjcAnalysis *a, const char *protocol, const char *from);
/* The artifact's floor closure: the captured images its own and its shipped images' load commands name,
 * then, in a schema-2 capture, every image-dep they reach that dyld loaded. A schema-1 capture has no
 * image-dep rows, so its closure is unknown: the images named directly and the capture's required images, the only
 * ones whose methods it recorded. 0 or 4. */
int objc_floor_closure(ObjcAnalysis *a);
/* Floor rows as the artifact sees them: a row whose image is outside its floor closure is absent.
 * objc_floor_class is the only by-name lookup of a floor class (objc-classification-test.sh holds every other
 * reader of the table to it). Its status, which every caller maps:
 *   NONE      no captured definition;
 *   OUTSIDE   captured, none in the closure (first: one of them);
 *   ONE       one definition in the closure (one);
 *   SEVERAL   more than one in the closure (images: theirs), so which one answers is not measured;
 *   COLLIDES  the artifact defines a class of that name too, and a definition is in the closure, or any is
 *             captured when the closure is unknown (schema 1) (images: the floor's): never credited, a send
 *             unresolved and a provider refused, objc_floor_collision saying why.
 * captured, in_closure and first are set whatever the status, one only for ONE.
 * objc_floor_class_at: the I-th captured definition, for walks over the whole table, never a lookup by name.
 * objc_rt_method: the closure image implementing definition C's class's KIND SEL (an active entry first), or NULL,
 * NULL too unless C's name is a ONE; C comes from a lookup (or objc_floor_class_at), never a bare name. NULL as well for
 * a method objc_rt_collision names: whoever asks for absence must ask that too. */
typedef enum { OBJC_FLOOR_NONE, OBJC_FLOOR_OUTSIDE, OBJC_FLOOR_ONE, OBJC_FLOOR_SEVERAL, OBJC_FLOOR_COLLIDES } ObjcFloorStatus;
typedef struct {
    ObjcFloorStatus status;
    const ObjcRtClass *one, *first;
    size_t captured, in_closure;
    char images[512];
    const char *bound_away;   /* objc_floor_class_bound: the image of the floor definition the binding set aside */
    int bound_maybe;          /* ... one the bound library loads, so a per-symbol re-export (unmeasured) may reach it */
    int bound_flat;           /* ... set aside because the reference is a flat lookup */
} ObjcFloorClass;
ObjcFloorStatus objc_floor_class(const ObjcAnalysis *a, const char *name, ObjcFloorClass *q);
/* For a class reference that binds library LIB (ObjcEvidence.bound), as dyld resolves it: a ONE whose image is neither
 * LIB's nor one LIB re-exports, transitively, through the capture's image-dep reexport rows, or an OUTSIDE, is NONE with
 * bound_away naming the set-aside definition's image -- the reference names no floor class (LIB absent on the floor,
 * or not defining it), whatever the runtime holds by that name -- unless bound_maybe: LIB loads that image, through
 * any image-dep rows, and a per-symbol re-export the capture does not record may reach it, so which it is is not
 * measured. The floor's per-symbol class re-exports (CoreFoundation's of libobjc's NSObject) are known and credited.
 * NULL is a lookup by name: objc_floor_class's answer. "(flat lookup)" names no floor class (bound_flat): it finds only
 * an exported symbol, and the capture does not record which floor classes are exported. SEVERAL and COLLIDES stand. */
ObjcFloorStatus objc_floor_class_bound(const ObjcAnalysis *a, const char *name, const char *lib, ObjcFloorClass *q);
const char *objc_floor_collision(const ObjcFloorClass *q, const char *name, char *buf, size_t bufsz);
const ObjcRtClass *objc_floor_class_at(const ObjcAnalysis *a, size_t i);
const char *objc_rt_method(const ObjcAnalysis *a, const ObjcRtClass *c, const char *kind, const char *sel);
/* The images that define definition C's class's KIND SEL in no known order ("IMAGE and IMAGE"), the closure aside, or
 * NULL: only an overlay's rows say so. */
const char *objc_rt_collision(const ObjcAnalysis *a, const ObjcRtClass *c, const char *kind, const char *sel);
/* The overlay image ID IMAGE belongs to, by name, or NULL for the floor's own. */
const char *objc_overlay_of_image(const ObjcAnalysis *a, const char *image);
/* Whether an overlay's headers or the floor SDK's declare KIND SEL on floor class CLS, on a superclass of the captured
 * chain, or in a protocol one of them adopts; 0 from a class that declares it unavailable, or is unavailable and declares
 * it, up, and *UNAVAILABLE is then that class, else NULL. 0 when that chain is not known, or longer than OBJC_CHAIN_MAX. */
int objc_overlay_public(const ObjcAnalysis *a, const char *cls, const char *kind, const char *sel, const char **unavailable);
/* Whether those headers declare class CLS, or no overlay image defines it; 0 when which image does is not known. */
int objc_overlay_public_class(const ObjcAnalysis *a, const char *cls);
int objc_in_floor_closure(const ObjcAnalysis *a, const char *image);
/* The first image with an active floor method row for KIND SEL of a class named CLS, images in EXCEPT and the closure
 * aside, into OUT; 0 when none has one. For what an overlay's own method would collide with, never to credit. */
int objc_rt_method_beside(const ObjcAnalysis *a, const char *cls, const char *kind, const char *sel, const ObjcMap *except,
                          char *out, size_t outsz);
/* Definition C's witness row for KIND SEL ("IMPL\tIMPL-IMAGE\tCOLUMN-7"), or NULL. */
const char *objc_rt_witness(const ObjcAnalysis *a, const ObjcRtClass *c, const char *kind, const char *sel);
/* An image implementing definition C's class's KIND SEL anywhere in the capture, closure aside, valid until the next
 * call, or NULL (always when C's name COLLIDES): only to name an image the artifact would have to load (provider.c),
 * never to credit. */
const char *objc_rt_method_anywhere(const ObjcAnalysis *a, const ObjcRtClass *c, const char *kind, const char *sel);
/* R1's reviewed root methods: whether KIND SEL is one (either kind of a root selector); the kinds
 * SEL's recorded subset covers ("+-", "+", "-", or NULL without a record); and the measured
 * non-implementing classes for KIND SEL, space-separated: the recorded subset when it covers KIND,
 * else the reviewed six. KIND NULL asks for both kinds at once, their union, so a one-kind record
 * (+class) gives the six. */
int objc_r1_reviewed(const ObjcAnalysis *a, const char *kind, const char *sel);
void objc_r1_selector_exceptions(const ObjcAnalysis *a, const char *kind, const char *sel, char *out, size_t outsz);
const char *objc_r1_subset_kinds(const ObjcAnalysis *a, const char *sel);
int objc_add_probe(ObjcAnalysis *a, const ObjcClusterProbe *p);

/* reference.c "argument registers": how many SysV x86_64 argument GPRs (rdi, rsi, rdx, rcx, r8, r9) a
 * call may use; -1 means unbounded, all six. objc_load_gprs_catalogs reads references_dir's
 * floor-signatures.tsv, newer-signatures.tsv, floor-functions.tsv and floor-functions-builtin.tsv
 * (objc_load_reference_set calls it); an absent one leaves what it bounds unbounded, a malformed one,
 * or a builtin name the SDK catalog also has, is cannot-measure. 0 or 4. */
int objc_load_gprs_catalogs(ObjcAnalysis *a);
/* The total at a send of SEL: self, _cmd, the hidden result pointer when STRET, and the most parameter
 * GPRs over every declaration of SEL in both catalogs and the analyzed images' method lists. A
 * selector without a colon needs no lookup. -1 when a declaration is variadic or unclassified, none is
 * known, a catalog is missing, or the total is over six. */
int objc_selector_gprs(const ObjcAnalysis *a, const char *sel, int stret);
/* Why objc_selector_gprs leaves colon selector SEL unbounded, for an error's detail: "variadic" when a
 * signature catalog row declares it so, "undeclared" when nothing has declared it so far, "oversix" when
 * a declaration's total (self and _cmd included) is over six, "uncounted" for any other unbounded
 * declaration (a type it cannot classify); NULL when SEL is bounded, has no colon, or a catalog is
 * missing. */
const char *objc_selector_unbounded_why(const ObjcAnalysis *a, const char *sel);
/* A direct call to import SYMBOL (leading "_", an asm label's "$SUFFIX" ignored): the floor function
 * catalog's GPRs, a hidden result pointer included; -1 when uncatalogued, variadic, unclassified or
 * over six. */
int objc_function_gprs(const ObjcAnalysis *a, const char *sym);
/* objc_function_gprs for an import of SYMBOL bound to LIB (an install name): only when LIB is the system
 * library the catalog's declaration lives in (reference.c note_home); a flat lookup, the main executable or
 * any other library is -1. */
int objc_import_gprs(const ObjcAnalysis *a, const char *sym, const char *lib);
/* The reader left the entry point in register REG (index REG_INDEX in rdi, rsi, rdx, rcx, r8, r9) out of
 * the arguments of a send of SEL at SITE in SLICE, by objc_selector_gprs. A declaration of SEL noted later
 * (objc_note_selector_gprs) that raises the bound past it records indirect-objc-entry at SITE. 0 or 4. */
int objc_rely_selector_gprs(ObjcAnalysis *a, const char *sel, int stret, int reg_index, const char *reg,
                            const char *slice, uint64_t site);
/* A method type encoding's parameter GPRs, self and _cmd excluded; -1 for anything it cannot classify. */
int objc_encoding_gprs(const char *types);
/* Merges one declaration of SEL taking PARAMS parameter GPRs (-1 unbounded) into a->sel_gprs. 0 or 4. */
int objc_note_selector_gprs(ObjcAnalysis *a, const char *sel, int params);
/* A method type encoding's result size when the SysV x86_64 ABI returns it in memory (an aggregate over 16 bytes); -1
 * for any other result, or one it cannot lay out. */
long objc_encoding_memory_result(const char *types);
/* Merges one declaration or implementation of SEL whose memory result takes SIZE bytes (-1 none, or unknown) into
 * a->sel_result. 0 or 4. */
int objc_note_selector_result(ObjcAnalysis *a, const char *sel, long size);
/* The most bytes a struct-returning send of SEL may write at its result address: every declaration and
 * implementation read returns in memory, the largest result; -1 otherwise. */
long objc_selector_result_bound(const ObjcAnalysis *a, const char *sel);
/* Records that the reader's send of SEL at SITE in SLICE relied on objc_selector_result_bound being at most LIMIT: a
 * method noted later (objc_note_selector_result) over it is cannot-measure at the earliest such send. 0 or 4. */
int objc_rely_selector_result(ObjcAnalysis *a, const char *sel, long limit, const char *slice, uint64_t site);

/* binding.c: the v0 helpers source-evidence.c needs. objc_binding_impl_types writes the
 * display text of an impl's self type and every generic argument in `symbol`'s path,
 * NUL-separated, into buf; and crates "name=disambiguator" pairs, NUL-separated, into cbuf.
 * 0 parsed, -1 refused (why set). */
int objc_binding_symbol_types(const char *symbol, char *buf, size_t bufsz, char *cbuf, size_t cbufsz,
                              char *why, size_t whysz);

/* source-evidence.c: R2 and guard records against the artifact. 0 or 4. */
int objc_check_build_evidence(ObjcAnalysis *a);
int objc_check_retired_crate(ObjcAnalysis *a, const char *name, const char *version);
/* After measuring sends, an unknown selector could match any reviewed selector. */
int objc_review_selector_possible(const ObjcAnalysis *a, const char *selector);
int objc_check_unbound_reviews(ObjcAnalysis *a);
/* R3: close open sends by reviewed positional rows, after downcast refinement. 0 or 4. */
int objc_apply_position_evidence(ObjcAnalysis *a);
int objc_apply_type_evidence(ObjcAnalysis *a);
/* The source receipt: parse it (0 or 4), and close open sends in verified provider code with it. */
int objc_load_source_receipt(ObjcAnalysis *a, const char *path);
int objc_apply_source_receipt(ObjcAnalysis *a);
/* DWARF 2-5 .debug_line of one object, rows at object addresses; see dwarf-line.c. `reloc` says whether the
 * operand at a section offset is a supported address relocation and gives its object address; 0 yes,
 * -1 no. 0 parsed, -1 refused (why set). */
int objc_dwarf_lines(const uint8_t *sect, size_t size, const uint8_t *line_str, size_t line_str_size,
                     int (*reloc)(void *ctx, uint64_t off, uint64_t *addr), void *ctx,
                     ObjcDwarfRow **rows, size_t *nrows, char *why, size_t whysz);
/* source-hash.c: the prepared tree's digest, and the SHA-256 of the file a cite names. 0, or -1
 * unreadable or uncheckable. */
int objc_file_sha256(const char *path, char out[65]);
int objc_tree_digest(const char *root, char out[65]);
int objc_sdk_header_digest(const char *root, char out[65]);
int objc_cite_sha256(const ObjcAnalysis *a, const char *cite, char out[65]);
/* The crates[] entry a crate:NAME-VERSION/ cite names (a "-" in NAME matching a "_"), or NULL. */
const ObjcCrate *objc_cite_crate(const ObjcAnalysis *a, const char *cite);
/* The reviewed guard record for the dispatch evidence at index `ev` (its function and
 * selector), or NULL; *copy the inlined copy of the record's function holding it, 0 for its own function. */
const ObjcGuardRecord *objc_guard_record(ObjcAnalysis *a, size_t ev, uint64_t *copy);
/* For a send in inlined copy `copy` of a row's function: "reviewed in PATH, inlined into OUTER...", innermost first. */
void objc_inline_proof(const ObjcEvidence *e, uint64_t copy, char *buf, size_t bufsz);
/* A schema-2 row's sources as "CITE sha256:HASH; ...". */
void objc_cites_text(const ObjcCite *c, size_t n, char *buf, size_t bufsz);

/* classify.c: closure (open sends become findings), R2, downcast refinement, then one verdict
 * per send. 0 measured, 4 cannot-measure. */
int objc_classify_findings(ObjcAnalysis *a);
/* method-self.c: each implementation a method list of the artifact names, [lo, hi), with its list, class and kind;
 * untyped when its argument 0 is not that class's (the file's header). helper: a function only such implementations,
 * or a verified group's, call with their own argument 0 (list 0). Strings borrowed from the evidence or providers. */
typedef struct ObjcSelfImp { uint64_t lo, hi, list; const char *slice, *owner, *kind; int untyped, helper; } ObjcSelfImp;
int objc_method_selves(ObjcAnalysis *a);
const ObjcSelfImp *objc_self_imp_at(const ObjcAnalysis *a, const char *slice, uint64_t va);
/* Whether classify.c measures a respondsToSelector: guard of send `si`'s own selector. */
int objc_send_guarded(ObjcAnalysis *a, size_t si);
const char *objc_verdict_name(ObjcVerdict v);
/* The artifact's class record for name (OBJC_EV_CLASS_DEF), or NULL. */
const ObjcEvidence *objc_app_class(const ObjcAnalysis *a, const char *name);
/* The artifact implements kind/sel on cls itself (class body or one of its categories): that record, or NULL. */
const ObjcEvidence *objc_app_method(const ObjcAnalysis *a, const char *cls, const char *kind, const char *sel);
/* The first class on cls's superclass chain, through the artifact's classes, that the floor capture knows and
 * measured; NULL with *lacks the class where the chain left the artifact or the capture. */
const char *objc_floor_ancestor(const ObjcAnalysis *a, const char *cls, const char **lacks);
/* The floor capture's role for a dependency path (required, loaded, override...), or NULL when the
 * capture did not load it. */
const char *objc_floor_role(const ObjcAnalysis *a, const char *path);

/* ---- a read-only view of a linked image's x86_64 slice (macho-reader.c) ----
 * The same bounded load-command, symbol, stub/GOT and bind tables the reader uses, kept open for
 * provider.c. Opening records failures as cannot-measure errors in `a` and no dylibs. */
typedef struct ObjcImage ObjcImage;
int objc_image_open(ObjcAnalysis *a, const char *path, ObjcImage **out);
void objc_image_close(ObjcImage *im);
/* Measures the same bytes that supplied the open image's symbols. */
int objc_image_collect(ObjcAnalysis *a, const ObjcImage *im);
/* source-evidence.c: binds a->dsym to every slice in a->slice_uuids by arch and LC_UUID, then gives each of the artifact's
 * dispatch calls its inline chain, whose outermost function must be the one the artifact's symbol names. 0, or 4
 * after dsym-mismatch errors. Nothing to do without a->dsym. */
int objc_dsym_bind(ObjcAnalysis *a);
/* Each node's demangled v0 path, NULL where it has no v0 linkage name; NULL when out of memory. */
char **objc_inline_node_paths(const ObjcInlineMap *m);
void objc_inline_node_paths_free(char **paths, size_t n);
/* Every copy of the function at path that m holds inlined with code, every function on its chain named by a v0
 * linkage name: its outermost function's linkage name (objc_symbol_names_linkage finds its symbol), its chain, and
 * (leaf) its node. 0, or -1 out of memory. */
int objc_inline_copies(const ObjcInlineMap *m, char *const *paths, const char *path, ObjcInlinedPath **out, uint32_t **leaf,
                       size_t *n);
void objc_inlined_free(ObjcInlinedPath *p, size_t n);
/* Refuses row id's inlined_path, as no --dsym was given. */
int objc_inlined_need_dsym(ObjcAnalysis *a, const char *id);
/* A symbol without the suffix (".llvm.N", ".cold", ...) its copies differ by. */
void objc_base_symbol(const char *symbol, char *buf, size_t bufsz);
/* Whether symbol-table name sym is the function whose DWARF linkage name is `linkage`, suffixes aside: Mach-O adds one
 * leading '_' to a C name and none to an asm label, so either spelling. */
int objc_symbol_names_linkage(const char *sym, const char *linkage);
/* File bytes for [va, va+len) inside one section with file backing, or NULL. */
const uint8_t *objc_image_bytes(const ObjcImage *im, uint64_t va, uint64_t len);
size_t objc_image_nsections(const ObjcImage *im);
/* Section i: "SEG,SECT" name, address, size and flags. */
const char *objc_image_section(const ObjcImage *im, size_t i, uint64_t *addr, uint64_t *size, uint32_t *flags);
/* The section holding va (as objc_image_section), or NULL. */
const char *objc_image_section_of(const ObjcImage *im, uint64_t va, uint64_t *addr, uint64_t *size, uint32_t *flags);
/* The imported symbol a stub, GOT or lazy pointer at va stands for, or NULL. */
const char *objc_image_import_at(const ObjcImage *im, uint64_t va);
/* The symbol a data slot at va is bound to, or NULL. */
const char *objc_image_bound_at(const ObjcImage *im, uint64_t va);
/* The library a stub, GOT or lazy pointer (import_lib) or a bound data slot (bound_lib) at va binds
 * its symbol to: the install name of the dylib its two-level ordinal names, or a parenthesized
 * account of a special lookup ("(flat lookup)", "(the main executable)", ...); NULL when nothing is
 * there. */
const char *objc_image_import_lib_at(const ObjcImage *im, uint64_t va);
const char *objc_image_bound_lib_at(const ObjcImage *im, uint64_t va);
/* 1 when a defined symbol `name` is at `va`, else 0. */
int objc_image_has_symbol(const ObjcImage *im, const char *name, uint64_t va);
/* 1 when a classic REBASE_TYPE_POINTER entry (LC_DYLD_INFO[_ONLY] opcodes) covers the 8-byte slot at va, else 0 (a
 * 32-bit TEXT_ABSOLUTE32 rebase slides half of it, so is 0) (also
 * for a va outside file-backed segments). An image with LC_DYLD_CHAINED_FIXUPS is refused when opened, so
 * a view never answers for one. */
int objc_image_rebased(const ObjcImage *im, uint64_t va);
/* LC_FUNCTION_STARTS' addresses, strictly ascending; none when the image lists none. */
size_t objc_image_nfunctions(const ObjcImage *im);
uint64_t objc_image_function(const ObjcImage *im, size_t i);
/* A defined symbol at exactly va, or NULL. */
const char *objc_image_symbol_at(const ObjcImage *im, uint64_t va);
/* Symbol table entry i, in table order (stabs included): its name ("" for one outside the string
 * table), n_type and n_value; NULL past the end. */
const char *objc_image_nlist(const ObjcImage *im, size_t i, uint8_t *type, uint64_t *value);

/* Every direct reference in the image to an address inside n [lo, hi) ranges, each reported once to fn by the
 * referencing address (site), the address referred to, and its kind: a relative call, jump or jcc, or a call or
 * jump through a rip-relative slot (BRANCH, the target or the slot); a rip-relative operand only read
 * (objc_x86_reads_only: LOAD), taken by lea (ADDR), or used any other way (OTHER); a REBASE_TYPE_POINTER slot
 * holding it (POINTER, site the slot); or undecodable bytes that may encode it as a rel32 or disp32 (UNDECODED,
 * site the bytes' address). Code is walked as the reader scans it, but for a proven tail, which refers to nothing.
 * 0; fn's nonzero return, which stops the walk; or -1 for an executable that is not position-independent, whose
 * code may refer by absolute address. */
enum { OBJC_REF_BRANCH, OBJC_REF_LOAD, OBJC_REF_ADDR, OBJC_REF_OTHER, OBJC_REF_POINTER, OBJC_REF_UNDECODED };
typedef int (*ObjcRefFn)(void *ctx, uint64_t site, uint64_t target, int kind);
int objc_image_refs(const ObjcImage *im, const uint64_t *ranges, size_t n, ObjcRefFn fn, void *ctx);
/* 1 when va lies in a proven tail: bytes after a function's last reachable terminator, to its next start, that
 * nothing in the image can reach as code (macho-reader.c tails_compute). */
int objc_image_in_proven_tail(const ObjcImage *im, uint64_t va);
/* Candidate tail i (in address order): its function, [start, end), and "proven" or the ways in that keep it code,
 * comma-separated into why (n bytes), the first found at *site; NULL past the end. */
size_t objc_image_ntails(const ObjcImage *im);
const char *objc_image_tail(const ObjcImage *im, size_t i, uint64_t *fn, uint64_t *start, uint64_t *end, uint64_t *site,
                            char *why, size_t n);
/* For candidate tail i whose own lea tail-taint.h refused: the rule its prefix breaks, at its site; else NULL. */
const char *objc_image_tail_taint(const ObjcImage *im, size_t i);
/* A declared tail excuse (main.c "objc-api scoped deviations"): it waives the lea-taint walk for the tail of the one
 * function a non-debug symbol SYMBOL names, while the SHA-256 of that function's bytes [F, end) is SHA256 and TR_LEA
 * is the tail's only way in; the reader fills in the outcome when it computes the artifact's tails. */
typedef struct ObjcTailExcuse {
    const char *id, *symbol, *sha256;
    int applied;              /* 1: the tail of fn is proven through it */
    int declared_other;       /* the record's count of unreached other code (0 unless it declares one) */
    const char *why_not;      /* when not applied: symbol-absent, symbol-not-unique, not-a-function-start, no-tail,
                                 unreadable, hash-mismatch, no-lea, walk-passes, unreached-other (other is not
                                 declared_other), other-disprover, out-of-memory, not-evaluated */
    const char *rule;         /* the walk's refusal it waives (objc_tail_taint_rule), at sink; NULL before the walk */
    uint64_t sink;
    char disprovers[256];     /* for other-disprover, the other ways in */
    uint64_t fn, start;
    int padding, other;       /* applied: the prefix instructions no path from fn reaches, padding and not (both -1:
                                 undecidable); other > 0 means code the walk never judged, for the reviewer to judge */
    uint64_t first_other;
    uint64_t (*also)[2]; size_t n_also;   /* applied: the other tails (fn, start) proven only because this one is */
} ObjcTailExcuse;
/* For candidate tail i: the id of the excuse that proved it, else NULL. */
const char *objc_image_tail_excuse(const ObjcImage *im, size_t i);
/* For candidate tail i: the k-th excuse whose tail alone keeps it reachable when retired, else NULL. */
const char *objc_image_tail_via(const ObjcImage *im, size_t i, size_t k);
/* Bound data slot i (in address order): its symbol, and its address in *va; NULL past the end. */
size_t objc_image_nbinds(const ObjcImage *im);
const char *objc_image_bind(const ObjcImage *im, size_t i, uint64_t *va);
/* 1 when a function with an LSDA (__unwind_info's LSDA index, or an __eh_frame FDE's LSDA pointer) starts in (or, for
 * an FDE, overlaps) one of n [lo, hi) ranges, its start in *fn; 0 when none; -1 when the unwind tables do not read. */
int objc_image_lsda(const ObjcImage *im, const uint64_t *ranges, size_t n, uint64_t *fn);

/* ---- providers (provider.c; main.m parses their JSON) ---- */
typedef struct { char *member, *symbol; uint64_t address, size; } ObjcProviderAtom;
/* An external definition outside the provider's archive that the link map places for a name its members leave undefined. */
typedef struct { char *symbol, *file; uint64_t address, size; } ObjcProviderDefinition;
typedef struct { char *name, *sha256; } ObjcProviderMember;
typedef struct ObjcProviderMethod { char *kind, *selector, *encoding, *impl_symbol; } ObjcProviderMethod;
typedef struct { char *impl_symbol, *selector; int used; } ObjcSuperFallback;
typedef struct ObjcProvider {
    /* The validated declaration (PREFIX/share/recaulk/objc-providers.json). schema is the file's (1 or 2);
     * legacy is 1 for a schema-1-shaped entry of either file schema (method_kind..impl_symbol below, no
     * methods). A schema-2 group has guard "absent-only" or "own-absent", methods, and no method_kind/
     * selector/encoding/impl_symbol. An own-absent group (own_absent 1) has no cls: its classes are the
     * literal classes its root is called with; it may name a class_table data symbol and super_fallbacks. An
     * adds-nothing group (adds_nothing 1) has no cls and no methods: its root registers nothing. */
    int schema, legacy, own_absent, adds_nothing;
    char *guard;
    ObjcProviderMethod *methods; size_t n_methods;
    char *class_table;
    ObjcSuperFallback *fallbacks; size_t n_fallbacks;
    char **bridged, **bridged_floor; size_t n_bridged;
    /* Own-absent: member k's function [imp_lo[k], imp_hi[k]); receiver_known 1 when every reference into one is the
     * root registering it (provider.c header, own-absent (5)); dormant 1 when nothing calls or refers to the root, whose
     * function is then [root_lo, root_hi). */
    uint64_t *imp_lo, *imp_hi, root_lo, root_hi;
    int receiver_known, dormant;
    char *provider_id, *cls, *method_kind, *selector, *encoding, *impl_symbol, *root_symbol;
    char **frameworks; size_t nframeworks;
    char *archive;              /* PREFIX/build.archive_path, resolved */
    char *archive_sha256;       /* measured, and equal to the declared digest */
    char *declaration_sha256;   /* measured */
    char *sdk_settings_sha256;   /* declared: the SDK the archive was built against */
    char *source_inputs;         /* declared source_inputs_receipt: `SHA256  LABEL` lines */
    /* Its build evidence; have_evidence 0 when none names this provider. */
    int have_evidence;
    char *ev_declaration_sha256, *ev_archive_sha256;
    ObjcProviderMember *members; size_t n_members;
    ObjcProviderAtom *atoms; size_t n_atoms;
    ObjcProviderDefinition *definitions; size_t n_definitions;
    /* Verification. */
    int active;
    char *reason;               /* why inactive, or what made it active */
    uint64_t constructor;       /* final address of the attested constructor, or 0 */
    size_t verified;            /* atoms verified byte for byte */
    uint64_t *ranges; size_t n_ranges;   /* [lo, hi) pairs of verified provider code and data */
    /* A group whose derived registration verified: its sel_registerName sites the executor reached, every arrival
     * with a literal from the image (OBJC_EV_SEL_COMPUTED there is explained). */
    uint64_t *literal_sel_sites; size_t n_literal_sel_sites;
    uint64_t *sel_sites; size_t n_sel_sites;   /* every sel_registerName site the executor reached, literal or not */
    uint64_t *mutator_sites; size_t n_mutator_sites;   /* a verified group's: the executor's mutator call sites */
    ObjcLine *lines; size_t n_lines;     /* line rows of the linked members, by final address (with a receipt) */
    int verify_failed;                   /* its verification returned nonzero: its own error stands, so no line table is owed */
} ObjcProvider;

int objc_add_provider(ObjcAnalysis *a, ObjcProvider **out);
/* Verify every provider against the artifact and refuse unattested method registrations; with a
 * source receipt, also map each linked member's line table to final addresses. 0 or 4. */
int objc_verify_providers(ObjcAnalysis *a);
/* Before the artifact is read: bridge_roots, each own-absent group's evidenced _ROOT address (none unplaced). 0 or 4. */
int objc_bridge_roots(ObjcAnalysis *a);
/* Fills a->self_callers with each schema-2 group's member implementation addresses (OBJC_EV_SELF_CALL). 0 or 4. */
int objc_self_callers(ObjcAnalysis *a);
/* The verified, active absent-only group whose member IMP holds va (*member its index) and every reference into whose
 * member IMPs is its constructor's registration (provider.c header, "Groups" (7)); or NULL. */
const ObjcProvider *objc_group_imp_at(const ObjcAnalysis *a, uint64_t va, size_t *member);
/* The own-absent group, active or dormant and receiver_known, one of whose member IMPs holds va (*member its index), or
 * NULL. */
const ObjcProvider *objc_bridge_imp_at(const ObjcAnalysis *a, uint64_t va, size_t *member);
/* After classification: turn the unsupported sends an active provider answers into `provided`. */
int objc_provide_findings(ObjcAnalysis *a);
/* The build-evidence side: map each provider's archive members through a link map, cross-checked
 * against the prestrip image's symbols, after proving the final and prestrip images carry the
 * same section bytes. Fills members/atoms (none when the archive is not in the link). 0 or 4. */
int objc_map_provider_link(ObjcAnalysis *a, const char *final, const char *prestrip, const char *link_map);
/* PATH, a regular file of at most MAX bytes, read NUL-terminated into *buf; WHAT names it in errors. 0 or 4. */
int objc_read_file(ObjcAnalysis *a, const char *path, size_t max, uint8_t **buf, size_t *size, const char *what);
#endif
