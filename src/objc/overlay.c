/* overlay.c -- the facts overlay.h describes. Each stage below finishes, naming everything it refuses, before the next
 * one reads what it settled. */
#include "overlay.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define NONE ((size_t)-1)
#define CHAIN_MAX 256
#define ROW_MAX 65535   /* reference.c reads a row, its newline included, into 65536 bytes */

typedef struct {
    const char *file;
    int added;                  /* --floor-added */
    ObjcAnalysis *sub;
    const char *install, *replaces, *id;
    char uuid[37];
} Image;

typedef enum { UNSEEN, WALKING, KNOWN, REFUSED } ChainState;
typedef struct {
    size_t image;
    const ObjcEvidence *ev;
    ChainState state;
    int omitted;
    const char *super, *root;   /* super NULL for a root */
    size_t up;                  /* its superclass here, or NONE */
    const ObjcRtClass *floor;   /* its superclass on the floor, or NULL */
} Class;
typedef struct {
    size_t image;
    const ObjcEvidence *ev;
    const char *cls;            /* its target's runtime name */
    int omitted;
} Category;
typedef struct {
    size_t image;
    const ObjcEvidence *ev;
    const char *cls, *id, *state;
    int category;
} Method;

typedef struct {
    ObjcAnalysis *a;
    const ObjcOverlayInputs *in;
    ObjcOverlayFacts *out;
    Image *images; size_t n_images;
    ObjcMap *replaced;          /* floor IDs */
    ObjcMap *by_name;           /* class name -> index */
    Class *classes; size_t n_classes, cap_classes;
    Category *categories; size_t n_categories, cap_categories;
    Method *methods; size_t n_methods, cap_methods;
    unsigned char *seen;        /* images one symbol lookup has been through */
} Overlay;

int objc_rows_has(const ObjcRows *r, const char *s) {
    size_t i;
    for (i = 0; i < r->n; i++) if (!strcmp(r->v[i], s)) return 1;
    return 0;
}

void objc_rows_free(ObjcRows *r) {
    size_t i;
    for (i = 0; i < r->n; i++) free(r->v[i]);
    free(r->v);
    r->v = NULL; r->n = 0;
}

static int oom(Overlay *o) { return objc_fail(o->a, "out-of-memory", NULL, 0, "overlay facts"); }

static int more(void **v, size_t *cap, size_t n, size_t size) {
    void *g;
    if (n < *cap) return 0;
    if (!(g = realloc(*v, (*cap ? *cap * 2 : 256) * size))) return -1;
    *v = g; *cap = *cap ? *cap * 2 : 256;
    return 0;
}

static int add_row(Overlay *o, ObjcRows *to, const char *const *f, size_t n) {
    size_t i, len = 0;
    char *line;
    int bad;
    for (i = 0; i < n; i++) {
        const unsigned char *p = (const unsigned char *)f[i];
        while (*p >= 0x20 && *p != 0x7f) p++;
        if (*p || !*f[i]) return objc_fail(o->a, "overlay-unwritable-name", NULL, 0, "a %s row has an empty name or a control byte in column %zu", f[0], i + 1);
        len += strlen(f[i]) + 1;
    }
    if (len > ROW_MAX) return objc_fail(o->a, "overlay-unwritable-name", NULL, 0, "a %s row of %.200s is over %d bytes", f[0], f[1], ROW_MAX);
    if (!(line = malloc(len))) return oom(o);
    for (*line = 0, len = i = 0; i < n; i++) len += (size_t)sprintf(line + len, "%s%s", i ? "\t" : "", f[i]);
    bad = objc_strv_push(&to->v, &to->n, line);
    free(line);
    return bad ? oom(o) : OBJC_OK;
}
#define ROW(o, to, ...) add_row(o, to, (const char *const[]){ __VA_ARGS__ }, sizeof((const char *const[]){ __VA_ARGS__ }) / sizeof(const char *))

static int by_bytes(const void *x, const void *y) { return strcmp(*(char *const *)x, *(char *const *)y); }
static void sort_rows(ObjcRows *r) {
    size_t i, k = 0;
    if (r->n) qsort(r->v, r->n, sizeof *r->v, by_bytes);
    for (i = 0; i < r->n; i++)
        if (k && !strcmp(r->v[k - 1], r->v[i])) free(r->v[i]);
        else r->v[k++] = r->v[i];
    r->n = k;
}

/* ---- images ---- */

static size_t image_named(const Overlay *o, const char *install) {
    size_t i;
    for (i = 0; i < o->n_images; i++) if (o->images[i].install && !strcmp(o->images[i].install, install)) return i;
    return NONE;
}

static int read_image(Overlay *o, const char *file, int added) {
    Image *im = &o->images[o->n_images++];
    const ObjcSliceUuid *u = NULL;
    ObjcAnalysis *s;
    const unsigned char *p;
    size_t i, n = 0;
    im->file = file; im->added = added;
    if (!(im->sub = s = objc_analysis_create()) || objc_set_string(&s->artifact_path, file)) return oom(o);
    s->metadata_only = s->overlay_image = 1;
    if (objc_collect_artifacts(s) || s->n_errors) {
        for (i = 0; i < s->n_errors; i++)
            objc_fail(o->a, s->errors[i].code, s->errors[i].slice, s->errors[i].address, "image %s: %s", file,
                      s->errors[i].detail ? s->errors[i].detail : "");
        return OBJC_CANNOT_MEASURE;
    }
    for (i = 0; i < s->n_slice_uuids; i++)
        if (!strncmp(s->slice_uuids[i].arch, "x86_64", 6)) { u = &s->slice_uuids[i]; n++; }
    if (n != 1) return objc_fail(o->a, "overlay-image-slices", NULL, 0, "%s has %zu x86_64 slices: which one runs depends on the processor", file, n);
    if (!u->has_uuid) return objc_fail(o->a, "overlay-image-unnamed", NULL, 0, "%s has no LC_UUID", file);
    if (!s->install_name || *s->install_name != '/')
        return objc_fail(o->a, "overlay-image-unnamed", NULL, 0, "%s has no absolute install name (%s)", file, s->install_name ? s->install_name : "no LC_ID_DYLIB");
    for (p = (const unsigned char *)s->install_name; *p >= 0x20 && *p != 0x7f; p++) ;
    if (*p || p[-1] == '/')
        return objc_fail(o->a, "overlay-unwritable-name", NULL, 0, "%s: its install name has a control byte or ends in \"/\"", file);
    for (i = n = 0; i < 16; i++) n += (size_t)sprintf(im->uuid + n, "%s%02X", i == 4 || i == 6 || i == 8 || i == 10 ? "-" : "", u->uuid[i]);
    if (image_named(o, s->install_name) != NONE)
        return objc_fail(o->a, "overlay-image-twice", NULL, 0, "%s and %s are both %s", o->images[image_named(o, s->install_name)].file, file, s->install_name);
    im->install = s->install_name;
    im->replaces = objc_map_get(o->a->rt_image_path, im->install);
    if (added && im->replaces) return objc_fail(o->a, "overlay-floor-added", NULL, 0, "%s: %s is a floor image already", file, im->install);
    if (added && s->objc_section)
        return objc_fail(o->a, "overlay-floor-added", NULL, 0, "%s has a section %s: its Objective-C needs a floor capture", file, s->objc_section);
    if (im->replaces && objc_map_put(o->replaced, im->replaces, im->install) < 0) return oom(o);
    return OBJC_OK;
}

static const char *last_component(const char *path) { return strrchr(path, '/') + 1; }

static int read_images(Overlay *o) {
    const ObjcRows *from[2];
    size_t i, j;
    int k, rc = OBJC_OK;
    from[0] = &o->in->images; from[1] = &o->in->floor_added;
    if (!(o->images = calloc(from[0]->n + from[1]->n + 1, sizeof *o->images)) || !(o->seen = calloc(from[0]->n + from[1]->n + 1, 1))) return oom(o);
    for (k = 0; k < 2; k++) for (i = 0; i < from[k]->n; i++) if (read_image(o, from[k]->v[i], k)) rc = OBJC_CANNOT_MEASURE;
    for (i = 0; !rc && i < o->n_images; i++) {
        Image *im = &o->images[i];
        const char *base = last_component(im->install);
        im->id = im->replaces ? im->replaces : base;
        if (im->replaces) continue;
        if (objc_map_get(o->a->rt_image_role, base)) im->id = im->install;
        for (j = 0; j < o->n_images; j++) if (j != i && !strcmp(last_component(o->images[j].install), base)) im->id = im->install;
    }
    for (i = 0; !rc && i < o->n_images; i++) {
        const Image *im = &o->images[i];
        rc = ROW(o, &o->out->runtime, "image", im->id, "-", im->install, im->uuid, "required", im->added ? "anchor-apple" : "unsigned");
        if (!rc) rc = ROW(o, &o->out->images, im->id, im->install, im->uuid, im->sub->x86_64_sha256, im->replaces ? im->replaces : "-",
                          im->added ? "floor-added" : "payload");
    }
    return rc;
}

/* ---- dependencies ---- */

static int dependencies(Overlay *o) {
    const ObjcRows *wa = &o->in->weak_absent;
    size_t i, j, k;
    int rc = OBJC_OK;
    for (k = 0; k < wa->n; k++) {
        if (objc_map_get(o->a->rt_image_path, wa->v[k])) rc = objc_fail(o->a, "overlay-weak-absent", NULL, 0, "%s is a floor image", wa->v[k]);
        else if (image_named(o, wa->v[k]) != NONE) rc = objc_fail(o->a, "overlay-weak-absent", NULL, 0, "%s is an overlay image", wa->v[k]);
    }
    for (i = 0; i < o->n_images; i++) {
        const Image *im = &o->images[i];
        for (j = 0; j < im->sub->n_dylibs; j++) {
            const ObjcDylib *d = &im->sub->dylibs[j];
            const char *kind = d->how;
            if (!strcmp(d->how, "lazy")) {
                rc = objc_fail(o->a, "overlay-unsupported-load", NULL, 0, "%s loads %s lazily", im->install, d->path);
                continue;
            }
            if (!im->added && objc_rows_has(wa, d->path)) {
                if (strcmp(d->how, "weak")) {
                    rc = objc_fail(o->a, "overlay-weak-absent", NULL, 0, "%s loads %s, and not weakly (%s)", im->install, d->path, d->how);
                    continue;
                }
                kind = "weak-absent";
            } else if (image_named(o, d->path) == NONE) {
                if (!objc_map_get(o->a->rt_image_path, d->path)) {
                    rc = objc_fail(o->a, "overlay-dependency-missing", NULL, 0, "%s loads %s, neither a floor image nor an overlay one", im->install, d->path);
                    continue;
                }
                if (objc_add_dylib(o->a, d->slice, d->path, d->how)) return OBJC_CANNOT_MEASURE;
            }
            if (ROW(o, &o->out->runtime, "image-dep", im->id, "-", d->path, kind, "-", "-")) rc = OBJC_CANNOT_MEASURE;
        }
    }
    for (k = 0; k < wa->n; k++) {
        int loaded = 0;
        for (i = 0; i < o->n_images; i++)
            for (j = 0; j < o->images[i].sub->n_dylibs; j++) loaded |= !o->images[i].added && !strcmp(o->images[i].sub->dylibs[j].path, wa->v[k]);
        if (!loaded) rc = objc_fail(o->a, "overlay-weak-absent", NULL, 0, "%s: no overlay image loads it", wa->v[k]);
    }
    return rc ? rc : objc_floor_closure(o->a);
}

/* ---- class symbols ---- */

typedef enum { REF_NONE, REF_ABSENT, REF_OVERLAY, REF_FLOOR, REF_UNKNOWN } RefKind;
typedef struct { RefKind kind; size_t cls; const ObjcRtClass *floor; const char *why; } Ref;   /* why: REF_UNKNOWN's */

static size_t class_at(const Overlay *o, size_t image, uint64_t addr) {
    size_t i;
    for (i = 0; i < o->n_classes; i++) if (o->classes[i].image == image && o->classes[i].ev->address == addr) return i;
    return NONE;
}

/* The class LIB supplies for class symbol SYM. o->seen marks the images this lookup has been through. */
static Ref supplied(const Overlay *o, const char *lib, const char *sym) {
    Ref r = { REF_NONE, NONE, NULL, "no image it reaches supplies that class" };
    size_t k = image_named(o, lib), i;
    const ObjcAnalysis *s;
    if (objc_rows_has(&o->in->weak_absent, lib)) { r.kind = REF_ABSENT; return r; }
    if (k == NONE) {
        ObjcFloorClass q;
        ObjcFloorStatus st;
        if (!objc_map_get(o->a->rt_image_path, lib)) return r;
        st = objc_floor_class_bound(o->a, sym, lib, &q);
        if (st == OBJC_FLOOR_ONE && !objc_map_get(o->replaced, q.one->image)) { r.kind = REF_FLOOR; r.floor = q.one; }
        else if (st == OBJC_FLOOR_ONE) { r.kind = REF_UNKNOWN; r.why = "the floor's is in an image the overlay replaces"; }
        else if (st != OBJC_FLOOR_NONE) { r.kind = REF_UNKNOWN; r.why = "several floor images define it"; }
        return r;
    }
    if (o->seen[k]) return r;
    o->seen[k] = 1;
    s = o->images[k].sub;
    for (i = 0; i < s->n_class_exports; i++) {
        if (strcmp(s->class_exports[i].symbol, sym)) continue;
        r.cls = s->class_exports[i].name ? class_at(o, k, s->class_exports[i].addr) : NONE;
        r.kind = r.cls == NONE ? REF_UNKNOWN : REF_OVERLAY;
        if (r.cls == NONE) r.why = "the export is no class of that image";
        return r;
    }
    for (i = 0; i < s->n_dylibs; i++) {
        Ref x;
        if (strcmp(s->dylibs[i].how, "reexport")) continue;
        x = supplied(o, s->dylibs[i].path, sym);
        if (x.kind == REF_NONE || (x.kind == r.kind && x.cls == r.cls && x.floor == r.floor)) continue;
        if (r.kind != REF_NONE) { r.kind = REF_UNKNOWN; r.why = "two re-exported images supply different classes"; return r; }
        r = x;
    }
    return r;
}

/* The class a superclass or category record of IMAGE names: its owner, bound to a library or in the image itself. */
static Ref referenced(const Overlay *o, size_t image, const ObjcEvidence *ev) {
    Ref r = { REF_UNKNOWN, NONE, NULL, "it is no class the image lists" };
    const char *at;
    if (!ev->bound) {
        if ((at = objc_map_get(o->by_name, ev->owner))) r.cls = strtoul(at, NULL, 10);
        if (r.cls != NONE && o->classes[r.cls].image == image) r.kind = REF_OVERLAY;
        return r;
    }
    memset(o->seen, 0, o->n_images);
    return supplied(o, strcmp(ev->bound, "(this image)") ? ev->bound : o->images[image].install, ev->owner);
}

/* The floor image whose class SYM library LIB supplies or re-exports, with every image here transparent; or NULL. */
static const char *floor_class_behind(const Overlay *o, const char *lib, const char *sym) {
    static char image[512];
    size_t k = image_named(o, lib), i;
    const char *hit = NULL;
    if (k == NONE) {
        ObjcFloorClass q;
        if (!objc_map_get(o->a->rt_image_path, lib) || objc_floor_class_bound(o->a, sym, lib, &q) == OBJC_FLOOR_NONE) return NULL;
        snprintf(image, sizeof image, "%s", q.one ? q.one->image : q.images);
        return image;
    }
    if (o->seen[k]) return NULL;
    o->seen[k] = 1;
    for (i = 0; !hit && i < o->images[k].sub->n_dylibs; i++)
        if (!strcmp(o->images[k].sub->dylibs[i].how, "reexport")) hit = floor_class_behind(o, o->images[k].sub->dylibs[i].path, sym);
    return hit;
}

/* An artifact's reference to such a symbol would be read as the floor's class (objc_floor_class_bound), which it is not. */
static int symbol_aliases(Overlay *o) {
    size_t k, i;
    int rc = OBJC_OK;
    for (k = 0; k < o->n_images; k++)
        for (i = 0; i < o->images[k].sub->n_class_exports; i++) {
            const ObjcClassExport *e = &o->images[k].sub->class_exports[i];
            const char *floor;
            if (e->name && !strcmp(e->name, e->symbol)) continue;
            memset(o->seen, 0, o->n_images);
            if ((floor = floor_class_behind(o, o->images[k].install, e->symbol)))
                rc = objc_fail(o->a, "overlay-symbol-alias", NULL, 0, "%s exports %s for %s, and re-exports %s, whose class %s it hides",
                               o->images[k].install, e->symbol, e->name ? e->name : "no class of its own", floor, e->symbol);
        }
    return rc;
}

/* ---- classes and categories ---- */

/* An image may list one class twice, as __objc_classlist and __objc_nlclslist do. */
static int collect(Overlay *o) {
    size_t k, i;
    int rc = OBJC_OK;
    for (k = 0; k < o->n_images; k++) {
        const ObjcAnalysis *s = o->images[k].sub;
        for (i = 0; i < s->n_evidence; i++) {
            const ObjcEvidence *e = &s->evidence[i];
            char at[32];
            int put;
            if (e->kind == OBJC_EV_CATEGORY_DEF) {
                Category *c;
                if (more((void **)&o->categories, &o->cap_categories, o->n_categories, sizeof *c)) return oom(o);
                c = &o->categories[o->n_categories++];
                memset(c, 0, sizeof *c);
                c->image = k; c->ev = e;
            }
            if (e->kind != OBJC_EV_CLASS_DEF || class_at(o, k, e->address) != NONE) continue;
            snprintf(at, sizeof at, "%zu", o->n_classes);
            if ((put = objc_map_put(o->by_name, e->name, at)) < 0) return oom(o);
            if (put) {
                const Class *was = &o->classes[strtoul(objc_map_get(o->by_name, e->name), NULL, 10)];
                rc = objc_fail(o->a, "overlay-ambiguous-class", NULL, 0, "class %s is defined at 0x%llx in %s and at 0x%llx in %s", e->name,
                               (unsigned long long)was->ev->address, o->images[was->image].install, (unsigned long long)e->address, o->images[k].install);
                continue;
            }
            if (more((void **)&o->classes, &o->cap_classes, o->n_classes, sizeof *o->classes)) return oom(o);
            memset(&o->classes[o->n_classes], 0, sizeof *o->classes);
            o->classes[o->n_classes].image = k; o->classes[o->n_classes].ev = e; o->classes[o->n_classes++].up = NONE;
        }
    }
    return rc;
}

static int root_unknown(Overlay *o, const Class *c, const char *why) {
    return objc_fail(o->a, "overlay-root-unknown", NULL, 0, "class %s in %s: superclass %s (bound to %s): %s", c->ev->name, o->images[c->image].install,
                     c->ev->owner ? c->ev->owner : "unread", c->ev->bound ? c->ev->bound : "its own image", why);
}

static int chain(Overlay *o, size_t i, int depth) {
    Class *c = &o->classes[i];
    Ref r;
    if (c->state == KNOWN) return OBJC_OK;
    if (c->state == REFUSED) return OBJC_CANNOT_MEASURE;
    if (c->state == WALKING || depth > CHAIN_MAX) return root_unknown(o, c, "the superclass chain does not end");
    c->state = REFUSED;
    if (c->ev->symbol && !strcmp(c->ev->symbol, "root")) {
        if (!objc_rows_has(&o->in->root_exceptions, c->ev->name))
            return objc_fail(o->a, "overlay-root-unknown", NULL, 0, "class %s in %s is a root class that no --root-exception names", c->ev->name, o->images[c->image].install);
        c->root = c->ev->name; c->state = KNOWN;
        return OBJC_OK;
    }
    if (!c->ev->owner) return root_unknown(o, c, "its superclass slot does not read");
    r = referenced(o, c->image, c->ev);
    switch (r.kind) {
    case REF_ABSENT:
        c->omitted = 1; c->super = c->ev->owner;
        break;
    case REF_FLOOR:
        if (strcmp(r.floor->root, "NSObject") && strcmp(r.floor->root, "NSProxy")) return root_unknown(o, c, "its root is neither NSObject nor NSProxy");
        c->floor = r.floor; c->super = r.floor->name; c->root = r.floor->root;
        break;
    case REF_OVERLAY:
        c->state = WALKING;
        if (chain(o, r.cls, depth + 1)) { c->state = REFUSED; return OBJC_CANNOT_MEASURE; }
        c->up = r.cls; c->super = o->classes[r.cls].ev->name; c->root = o->classes[r.cls].root; c->omitted = o->classes[r.cls].omitted;
        break;
    default:
        return root_unknown(o, c, r.why);
    }
    c->state = KNOWN;
    return OBJC_OK;
}

static int resolve_names(Overlay *o) {
    size_t i;
    int rc = OBJC_OK;
    for (i = 0; i < o->n_classes; i++) if (chain(o, i, 0)) rc = OBJC_CANNOT_MEASURE;
    for (i = 0; !rc && i < o->n_classes; i++) {
        const Class *c = &o->classes[i];
        const char *id = o->images[c->image].id;
        rc = c->omitted ? ROW(o, &o->out->omitted, "class", c->ev->name, c->super, id)
                        : ROW(o, &o->out->runtime, "class", c->ev->name, "-", c->super ? c->super : "-", c->root, id, "-");
    }
    if (rc) return rc;
    for (i = 0; i < o->n_categories; i++) {
        Category *c = &o->categories[i];
        Ref r = referenced(o, c->image, c->ev);
        if (r.kind == REF_NONE || r.kind == REF_UNKNOWN) {
            rc = objc_fail(o->a, "overlay-root-unknown", NULL, 0, "category %s in %s: class %s (bound to %s): %s", c->ev->name, o->images[c->image].install,
                           c->ev->owner, c->ev->bound ? c->ev->bound : "its own image", r.why);
            continue;
        }
        c->cls = r.kind == REF_ABSENT ? c->ev->owner : r.kind == REF_FLOOR ? r.floor->name : o->classes[r.cls].ev->name;
        c->omitted = r.kind == REF_ABSENT || (r.kind == REF_OVERLAY && o->classes[r.cls].omitted);
        if (c->omitted && ROW(o, &o->out->omitted, "category", c->ev->name, c->cls, o->images[c->image].id)) rc = OBJC_CANNOT_MEASURE;
    }
    return rc;
}

/* ---- methods ---- */

static int by_key(const Method *x, const char *cls, const char *kind, const char *sel) {
    int c = strcmp(x->cls, cls);
    if (!c) c = strcmp(x->ev->method_kind, kind);
    return c ? c : strcmp(x->ev->selector, sel);
}
static int by_number(uint64_t x, uint64_t y) { return x < y ? -1 : x > y; }
static int by_method(const void *vx, const void *vy) {
    const Method *x = vx, *y = vy;
    int c = by_key(x, y->cls, y->ev->method_kind, y->ev->selector);
    if (!c) c = strcmp(x->id, y->id);
    if (!c) c = by_number(x->ev->def, y->ev->def);
    if (!c) c = by_number(x->ev->address, y->ev->address);
    if (!c) c = by_number(x->ev->target, y->ev->target);
    return c ? c : strcmp(x->ev->types ? x->ev->types : "-", y->ev->types ? y->ev->types : "-");
}

static int methods(Overlay *o) {
    size_t k, i, j, n;
    char floor[512];
    for (k = 0; k < o->n_images; k++) {
        const ObjcAnalysis *s = o->images[k].sub;
        for (i = 0; i < s->n_evidence; i++) {
            const ObjcEvidence *e = &s->evidence[i];
            Method m;
            size_t at;
            int omitted;
            if (e->kind != OBJC_EV_METHOD_DEF) continue;
            memset(&m, 0, sizeof m);
            m.image = k; m.id = o->images[k].id; m.ev = e;
            if ((at = class_at(o, k, e->def)) != NONE) { m.cls = o->classes[at].ev->name; omitted = o->classes[at].omitted; }
            else {
                for (at = 0; at < o->n_categories && (o->categories[at].image != k || o->categories[at].ev->address != e->def); at++) ;
                if (at == o->n_categories)
                    return objc_fail(o->a, "malformed-objc-metadata", e->slice, e->address, "%s: a method list no class or category there has", o->images[k].install);
                m.cls = o->categories[at].cls; omitted = o->categories[at].omitted; m.category = 1;
            }
            if (omitted) continue;
            if (more((void **)&o->methods, &o->cap_methods, o->n_methods, sizeof m)) return oom(o);
            o->methods[o->n_methods++] = m;
        }
    }
    if (o->n_methods) qsort(o->methods, o->n_methods, sizeof *o->methods, by_method);
    for (i = n = 0; i < o->n_methods; i++) if (!n || by_method(&o->methods[n - 1], &o->methods[i])) o->methods[n++] = o->methods[i];
    o->n_methods = n;
    for (i = 0; i < n; i = j) {
        Method *m = &o->methods[i];
        const char *state = "collides";
        int pair;
        for (j = i + 1; j < n && !by_key(&o->methods[j], m->cls, m->ev->method_kind, m->ev->selector); j++) ;
        pair = j == i + 2 && m[0].image == m[1].image && m[0].category != m[1].category;
        if ((j == i + 1 || pair) && !objc_rt_method_beside(o->a, m->cls, m->ev->method_kind, m->ev->selector, o->replaced, floor, sizeof floor))
            state = "active";
        for (k = i; k < j; k++) {
            const ObjcEvidence *e = o->methods[k].ev;
            o->methods[k].state = pair && *state == 'a' && !o->methods[k].category ? "shadowed" : state;
            if (ROW(o, &o->out->runtime, "method", m->cls, e->method_kind, e->selector, e->types ? e->types : "-",
                    o->methods[k].id, o->methods[k].state))
                return OBJC_CANNOT_MEASURE;
        }
    }
    return OBJC_OK;
}

/* The image of a definition of KIND SEL on class CLS here: the active one, else the first; or NONE. */
static size_t implementer(const Overlay *o, const char *cls, const char *kind, const char *sel) {
    size_t lo = 0, hi = o->n_methods, i;
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        if (by_key(&o->methods[mid], cls, kind, sel) < 0) lo = mid + 1; else hi = mid;
    }
    for (i = lo; i < o->n_methods && !by_key(&o->methods[i], cls, kind, sel); i++) if (*o->methods[i].state == 'a') return o->methods[i].image;
    return lo < o->n_methods && !by_key(&o->methods[lo], cls, kind, sel) ? o->methods[lo].image : NONE;
}

/* ---- witnesses ---- */

/* Class I's witness for KIND SEL: IMPL "-" when nothing implements it. A class message to a root of the images' own would
 * fall to its instance methods, but witnesses() refuses a root that has any of these. */
static int witness(Overlay *o, size_t i, const char *kind, const char *sel, int *resolves) {
    const Class *c = &o->classes[i];
    const char *cls = c->ev->name, *id = o->images[c->image].id, *w, *t;
    char impl[4200], image[512];
    size_t at = NONE, k;
    *resolves = 1;
    for (k = i; k != NONE && (at = implementer(o, o->classes[k].ev->name, kind, sel)) == NONE; k = c->up) c = &o->classes[k];
    if (at != NONE) {
        snprintf(impl, sizeof impl, "%s%s", kind, o->classes[k].ev->name);
        return ROW(o, &o->out->runtime, "witness", cls, kind, sel, impl, o->images[at].id, id);
    }
    if (!c->floor) { *resolves = 0; return ROW(o, &o->out->runtime, "witness", cls, kind, sel, "-", "-", id); }
    if (!(w = objc_rt_witness(o->a, c->floor, kind, sel)) || !(t = strchr(w, '\t')))
        return objc_fail(o->a, "overlay-witness", NULL, 0, "the floor has no witness row for %s%s %s", kind, c->floor->name, sel);
    snprintf(impl, sizeof impl, "%.*s", (int)(t - w), w);
    snprintf(image, sizeof image, "%.*s", (int)strcspn(t + 1, "\t"), t + 1);
    if (objc_map_get(o->replaced, image))
        return objc_fail(o->a, "overlay-witness", NULL, 0, "%s inherits %s%s %s from %s, which the overlay replaces", cls, kind, c->floor->name, sel, image);
    *resolves = strcmp(impl, "-") != 0;
    return ROW(o, &o->out->runtime, "witness", cls, kind, sel, impl, image, id);
}

static int witnesses(Overlay *o) {
    const ObjcRows *named = &o->in->root_exceptions;
    size_t i, j;
    int rc = OBJC_OK;
    for (i = 0; i < named->n; i++) {
        const char *at = objc_map_get(o->by_name, named->v[i]);
        const Class *c = at ? &o->classes[strtoul(at, NULL, 10)] : NULL;
        if (!c || c->super) rc = objc_fail(o->a, "overlay-root-exception", NULL, 0, "%s is no root class of the overlay", named->v[i]);
    }
    for (i = 0; i < o->n_methods; i++) {
        const Method *m = &o->methods[i];
        for (j = 0; j < o->a->n_root_selectors && strcmp(o->a->root_selectors[j], m->ev->selector); j++) ;
        if (j < o->a->n_root_selectors && !objc_map_get(o->by_name, m->cls))
            rc = objc_fail(o->a, "overlay-witness", NULL, 0, "%s defines %s[%s %s]: the floor's witness rows no longer hold for that class",
                           o->images[m->image].install, m->ev->method_kind, m->cls, m->ev->selector);
    }
    for (i = 0; i < o->n_classes; i++) {
        const char *name = o->classes[i].ev->name;
        int exception = objc_rows_has(named, name), told = 0, resolves;
        if (o->classes[i].omitted) continue;
        for (j = 0; j < o->a->n_root_selectors * 2; j++) {
            const char *kind = j & 1 ? "+" : "-", *sel = o->a->root_selectors[j / 2];
            if (witness(o, i, kind, sel, &resolves)) rc = OBJC_CANNOT_MEASURE;
            else if (resolves == exception && !told++)
                rc = objc_fail(o->a, "overlay-root-exception", NULL, 0, exception ? "%s resolves %s%s: a root exception resolves no root selector"
                               : "%s does not resolve %s%s, and is no root exception", name, kind, sel);
        }
    }
    return rc;
}

int objc_overlay_facts(ObjcAnalysis *a, const ObjcOverlayInputs *in, ObjcOverlayFacts *out) {
    Overlay o;
    size_t i;
    int rc;
    memset(&o, 0, sizeof o);
    o.a = a; o.in = in; o.out = out;
    rc = !(o.replaced = objc_map_create()) || !(o.by_name = objc_map_create()) ? oom(&o) : read_images(&o);
    if (!rc) rc = dependencies(&o);
    if (!rc) rc = collect(&o);
    if (!rc) rc = symbol_aliases(&o);
    if (!rc) rc = resolve_names(&o);
    if (!rc) rc = methods(&o);
    if (!rc) rc = witnesses(&o);
    sort_rows(&out->runtime); sort_rows(&out->images); sort_rows(&out->omitted);
    for (i = 0; i < o.n_images; i++) objc_analysis_destroy(o.images[i].sub);
    objc_map_destroy(o.replaced); objc_map_destroy(o.by_name);
    free(o.images); free(o.classes); free(o.categories); free(o.methods); free(o.seen);
    return rc;
}
