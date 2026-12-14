#include "hmap.h"

#include <errno.h>
#include <limits.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>

#include "atomic_write.h"
#include "bplist.h"

#define STATIC_LIBRARY "com.apple.product-type.library.static"
#define FRAMEWORK "com.apple.product-type.framework"
#define APPLICATION "com.apple.product-type.application"
#define TOOL "com.apple.product-type.tool"
#define BUNDLE "com.apple.product-type.bundle"
#define UNIT_TEST "com.apple.product-type.bundle.unit-test"
#define DYNAMIC_LIBRARY "com.apple.product-type.library.dynamic"
/* A census line's room: drydock-xcode's, so that it is cut where the refusal without the census is. */
#define XH_WHY 2048

static const char *const kRoles[XH_NMAPS] = {"generated-files", "own-target-headers", "all-target-headers",
                                             "project-headers", "all-non-framework-target-headers", "traditional"};

const char *xh_role(int map) { return map >= 0 && map < XH_NMAPS ? kRoles[map] : NULL; }

/* The header-map settings and the value each must have, as every settings golden prints it: P_IS VALUE (or ALT for a
 * target of a product type ALT_TYPES names, where a golden of that type pins the maps at it too: settings-user-paths'
 * NoUser, a static library whose maps are User's, and settings-user-paths-types' Fw, Tool and App, a framework, a
 * tool and an application; settings-no-headermap's App, an application whose build writes none and whose compile
 * passes none); P_UNSET, as no golden prints
 * it; P_BUILTIN, drydock's built-in (the directories the maps and DerivedSources are in); P_VFS, NO, or refused for a
 * product type whose goldens print Xcode's (check_setting). Sorted bytewise: xh_setting
 * reads it for flags' classify. */
enum { P_IS, P_UNSET, P_BUILTIN, P_VFS };
static const struct {
    const char *name;
    int how;
    const char *value, *alt, *alt_types[4];
} kPinned[] = {
    {"ALWAYS_SEARCH_USER_PATHS", P_IS, "YES", "NO", {STATIC_LIBRARY, FRAMEWORK, TOOL, APPLICATION}},
    {"ALWAYS_USE_SEPARATE_HEADERMAPS", P_IS, "NO", NULL, {NULL}},
    {"CPP_HEADERMAP_FILE", P_UNSET, NULL, NULL, {NULL}},
    {"CPP_HEADERMAP_FILE_FOR_ALL_NON_FRAMEWORK_TARGET_HEADERS", P_UNSET, NULL, NULL, {NULL}},
    {"CPP_HEADERMAP_FILE_FOR_ALL_TARGET_HEADERS", P_UNSET, NULL, NULL, {NULL}},
    {"CPP_HEADERMAP_FILE_FOR_GENERATED_FILES", P_UNSET, NULL, NULL, {NULL}},
    {"CPP_HEADERMAP_FILE_FOR_OWN_TARGET_HEADERS", P_UNSET, NULL, NULL, {NULL}},
    {"CPP_HEADERMAP_FILE_FOR_PROJECT_FILES", P_UNSET, NULL, NULL, {NULL}},
    {"CPP_HEADERMAP_PRODUCT_HEADERS_VFS_FILE", P_UNSET, NULL, NULL, {NULL}},
    {"CPP_HEADER_SYMLINKS_DIR", P_UNSET, NULL, NULL, {NULL}},
    {"DERIVED_FILE_DIR", P_BUILTIN, NULL, NULL, {NULL}},
    {"HEADERMAP_FILE_FORMAT", P_UNSET, NULL, NULL, {NULL}},
    {"HEADERMAP_INCLUDES_FLAT_ENTRIES_FOR_TARGET_BEING_BUILT", P_IS, "YES", NULL, {NULL}},
    {"HEADERMAP_INCLUDES_FRAMEWORK_ENTRIES_FOR_ALL_PRODUCT_TYPES", P_IS, "YES", NULL, {NULL}},
    {"HEADERMAP_INCLUDES_FRAMEWORK_ENTRIES_FOR_TARGETS_NOT_BEING_BUILT", P_IS, "YES", NULL, {NULL}},
    {"HEADERMAP_INCLUDES_NONPUBLIC_NONPRIVATE_HEADERS", P_IS, "YES", NULL, {NULL}},
    {"HEADERMAP_INCLUDES_PROJECT_HEADERS", P_IS, "YES", NULL, {NULL}},
    {"HEADERMAP_USES_FRAMEWORK_PREFIX_ENTRIES", P_IS, "YES", NULL, {NULL}},
    {"HEADERMAP_USES_VFS", P_VFS, "NO", NULL, {NULL}},
    {"TARGET_TEMP_DIR", P_BUILTIN, NULL, NULL, {NULL}},
    {"USE_HEADERMAP", P_IS, "YES", "NO", {APPLICATION}},
    {"USE_HEADER_SYMLINKS", P_IS, "NO", NULL, {NULL}},
};
#define NPINNED (sizeof kPinned / sizeof *kPinned)

int xh_setting(const char *name) {
    size_t i;
    for (i = 0; i < NPINNED; i++)
        if (strcmp(kPinned[i].name, name) == 0) return 1;
    return 0;
}

static int failf(char *why, size_t whysz, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(why, whysz, fmt, ap);
    va_end(ap);
    return 1;
}

/* Where NAME's value is set, or "unset". */
static const char *origin_of(const XSettings *s, const char *name) {
    size_t lo = 0, hi = xs_count(s);
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        int c = strcmp(xs_name(s, mid), name);
        if (c == 0) return xs_origin(s, mid);
        if (c < 0) lo = mid + 1;
        else hi = mid;
    }
    return "unset";
}

/* Header-map setting I (NPINNED: PRODUCT_NAME, which names the maps) against the value the goldens pin: 0, or 1 with
 * why. */
static int check_setting(const XSettings *s, size_t i, char *why, size_t whysz) {
    const char *name, *v, *pn, *reason = NULL;
    int refused, ok;
    if (i == NPINNED) {
        /* The maps are named by PRODUCT_NAME (settings-operators' Hello, World! 2.0 (beta)-x_y). */
        pn = xs_get(s, "PRODUCT_NAME");
        if (!pn || !*pn || strchr(pn, '/'))
            return failf(why, whysz, "PRODUCT_NAME = %s (%s): no golden pins the header maps' names when it is empty "
                         "or holds a slash", pn ? pn : "", origin_of(s, "PRODUCT_NAME"));
        return 0;
    }
    name = kPinned[i].name;
    v = xs_get(s, name);
    refused = !v && xs_refused(s, name, &reason);
    switch (kPinned[i].how) {
    case P_IS:
        ok = v && strcmp(v, kPinned[i].value) == 0;
        if (v && !ok && kPinned[i].alt && strcmp(v, kPinned[i].alt) == 0) {
            const char *pt = xs_product_type(s);
            char types[256];
            size_t j, used = 0;
            types[0] = 0;
            for (j = 0; j < sizeof kPinned[i].alt_types / sizeof *kPinned[i].alt_types && kPinned[i].alt_types[j]; j++) {
                if (pt && strcmp(pt, kPinned[i].alt_types[j]) == 0) return 0;
                used += (size_t)snprintf(types + used, sizeof types - used, "%s%s", j ? ", a " : "",
                                         kPinned[i].alt_types[j]);
            }
            return failf(why, whysz, "%s = %s (%s) for a %s: no golden pins the header maps or search paths then but "
                         "for a %s", name, v, origin_of(s, name), pt ? pt : "target with no productType", types);
        }
        break;
    case P_UNSET: ok = !v && !refused; break;
    case P_BUILTIN: ok = v && strcmp(origin_of(s, name), "builtin") == 0; break;
    default: {
        /* Refused for these types, Xcode's value is every golden's: NO for a static library, an application, a
         * tool, a bundle, a unit test and a dynamic library (settings-more-products', settings-unit-test's); YES
         * for a framework (settings-product-types' Fw, ColorPicker), whose compile then has no -ivfsoverlay and
         * whose maps are a static library's with CLANG_ENABLE_MODULES = NO and DEFINES_MODULE = YES, as both
         * goldens', or CLANG_ENABLE_MODULES unset (settings-framework-defines-module's FwDefines); NO for a framework with DEFINES_MODULE = NO, CLANG_ENABLE_MODULES NO (settings-compile-framework-off's
         * FwOff) or unset (settings-framework-modules' Fw), whose maps are a static library's too. */
        const char *pt = xs_product_type(s), *m = xs_get(s, "CLANG_ENABLE_MODULES"), *d = xs_get(s, "DEFINES_MODULE");
        int fw = pt && strcmp(pt, FRAMEWORK) == 0 && (refused || (v && strcmp(v, "YES") == 0));
        if (v && pt && strcmp(pt, FRAMEWORK) == 0 && strcmp(v, "YES") != 0)
            return failf(why, whysz, "%s = %s (%s) for a framework: no golden pins the header maps then but with "
                         "Xcode's YES", name, v, origin_of(s, name));
        ok = (v && strcmp(v, kPinned[i].value) == 0) ||
             (refused && pt &&
              (strcmp(pt, STATIC_LIBRARY) == 0 || strcmp(pt, APPLICATION) == 0 || strcmp(pt, TOOL) == 0 ||
               strcmp(pt, BUNDLE) == 0 || strcmp(pt, UNIT_TEST) == 0 || strcmp(pt, DYNAMIC_LIBRARY) == 0));
        if (fw && (!m || strcmp(m, "NO") == 0) && d && strcmp(d, "YES") == 0) ok = 1;
        else if (fw && (!m || strcmp(m, "NO") == 0) && d && strcmp(d, "NO") == 0) ok = 1;
        else if (fw)
            return failf(why, whysz, "%s is YES for a framework, and no golden pins the header maps then but with "
                         "CLANG_ENABLE_MODULES NO or unset and DEFINES_MODULE YES or NO, not %s and %s", name, m ? m : "unset",
                         d ? d : "unset");
    }
    }
    if (ok) return 0;
    if (refused)
        return failf(why, whysz, "%s, which the header maps read, has no value drydock can give it: %s", name, reason);
    if (!v)
        return failf(why, whysz, "%s is unset, and no golden pins the header maps then (Xcode 27.2's is %s)", name,
                     kPinned[i].value ? kPinned[i].value : "its own");
    return failf(why, whysz, "%s = %s (%s): no golden pins the header maps or search paths then (%s%s%s)", name, v,
                 origin_of(s, name),
                 kPinned[i].how == P_UNSET ? "Xcode 27.2 leaves it unset"
                 : kPinned[i].how == P_BUILTIN ? "Xcode 27.2 derives it" : kPinned[i].value,
                 kPinned[i].alt ? " or " : "", kPinned[i].alt ? kPinned[i].alt : "");
}

static const char *setting_name(size_t i) { return i == NPINNED ? "PRODUCT_NAME" : kPinned[i].name; }

static int check_settings(const XSettings *s, char *why, size_t whysz) {
    size_t i;
    for (i = 0; i <= NPINNED; i++)
        if (check_setting(s, i, why, whysz)) return 1;
    return 0;
}

const char *xh_refused_setting(const XSettings *s) {
    char why[16];
    size_t i;
    for (i = 0; i <= NPINNED; i++)
        if (check_setting(s, i, why, sizeof why)) return setting_name(i);
    return NULL;
}

int xh_path(const XSettings *s, int map, char **path, char *why, size_t whysz) {
    const char *dir, *pn;
    size_t n;
    *path = NULL;
    if (map < 0 || map >= XH_NMAPS) return failf(why, whysz, "no header map %d", map);
    if (check_settings(s, why, whysz)) return 1;
    dir = xs_get(s, "TARGET_TEMP_DIR");
    pn = xs_get(s, "PRODUCT_NAME");
    n = strlen(dir) + strlen(pn) + strlen(kRoles[map]) + 8;
    if (!(*path = malloc(n))) return failf(why, whysz, "out of memory");
    if (map == XH_TRADITIONAL) snprintf(*path, n, "%s/%s.hmap", dir, pn);
    else snprintf(*path, n, "%s/%s-%s.hmap", dir, pn, kRoles[map]);
    return 0;
}

/* ---- clang's header-map format: a 24-byte header (magic, version 1, reserved 0, string-table offset, entries,
 * buckets, longest value), buckets of three string offsets (key 0: empty), the strings NUL-terminated; a key goes in
 * the bucket its hash names, masked, or the next free one after. ---- */

#define HMAP_HEADER 24
#define HMAP_BUCKET 12

/* clang's HashHMapKey: each byte lower-cased (ASCII) times 13, summed; a byte as a char is signed, as on macOS. */
static uint32_t hmap_hash(const char *key) {
    uint32_t h = 0;
    for (; *key; key++) {
        int c = (signed char)*key;
        if (c >= 'A' && c <= 'Z') c += 'a' - 'A';
        h += (uint32_t)(c * 13);
    }
    return h;
}

static int lower(int c) { return c >= 'A' && c <= 'Z' ? c + ('a' - 'A') : c; }

static int casecmp(const char *a, const char *b) {
    for (; *a && lower((unsigned char)*a) == lower((unsigned char)*b); a++, b++) {}
    return lower((unsigned char)*a) - lower((unsigned char)*b);
}

static void put32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16);
    p[3] = (uint8_t)(v >> 24);
}

typedef struct {
    char *key, *prefix, *suffix;
    char *what;        /* the header it maps, for a refusal */
    const char *ref;   /* its file reference */
    size_t seq;        /* its place in the order added, so equal keys sort the same on every host */
} Ent;
typedef struct {
    Ent *e;
    size_t n, cap;
} Map;

static int by_key(const void *a, const void *b) {
    const Ent *x = a, *y = b;
    int c = casecmp(x->key, y->key);
    if (!c) c = strcmp(x->key, y->key);
    return c ? c : x->seq < y->seq ? -1 : x->seq > y->seq;
}

/* The map as clang reads it, little-endian; *buf malloc'd. */
static int serialize(Map *m, uint8_t **buf, size_t *size, char *why, size_t whysz) {
    size_t nb = 8, strs = 1, i, total, at;
    uint32_t longest = 0;
    uint8_t *b;
    while (nb < 2 * m->n + 1) nb *= 2;
    for (i = 0; i < m->n; i++) {
        size_t lv = strlen(m->e[i].prefix) + strlen(m->e[i].suffix);
        strs += strlen(m->e[i].key) + strlen(m->e[i].prefix) + strlen(m->e[i].suffix) + 3;
        if (lv > longest) longest = (uint32_t)lv;
    }
    total = HMAP_HEADER + HMAP_BUCKET * nb + strs;
    if (total > xp_output_cap() || total > UINT32_MAX)
        return failf(why, whysz, "a header map would hold %lu bytes, more than %lu", (unsigned long)total,
                     (unsigned long)xp_output_cap());
    if (!(b = calloc(1, total))) return failf(why, whysz, "out of memory");
    memcpy(b, "pamh", 4);
    b[4] = 1;
    put32(b + 8, (uint32_t)(HMAP_HEADER + HMAP_BUCKET * nb));
    put32(b + 12, (uint32_t)m->n);
    put32(b + 16, (uint32_t)nb);
    put32(b + 20, longest);
    at = 1;
    for (i = 0; i < m->n; i++) {
        size_t slot = hmap_hash(m->e[i].key) & (nb - 1), k;
        uint8_t *bk, *st = b + HMAP_HEADER + HMAP_BUCKET * nb;
        while (b[HMAP_HEADER + HMAP_BUCKET * slot] | b[HMAP_HEADER + HMAP_BUCKET * slot + 1] |
               b[HMAP_HEADER + HMAP_BUCKET * slot + 2] | b[HMAP_HEADER + HMAP_BUCKET * slot + 3])
            slot = (slot + 1) & (nb - 1);
        bk = b + HMAP_HEADER + HMAP_BUCKET * slot;
        for (k = 0; k < 3; k++) {
            const char *str = k == 0 ? m->e[i].key : k == 1 ? m->e[i].prefix : m->e[i].suffix;
            size_t len = strlen(str) + 1;
            put32(bk + 4 * k, (uint32_t)at);
            memcpy(st + at, str, len);
            at += len;
        }
    }
    *buf = b;
    *size = total;
    return 0;
}

/* ---- the project's headers ---- */

typedef struct {
    const char *ref, *tid, *tname, *vis;   /* vis: "public", "private" or "project" */
    char *abs;
} Rec;

typedef struct {
    const XProject *p;
    const XSettings *s;
    size_t target;
    char *why;
    size_t whysz;
    int failed;
    Rec *r;
    size_t nr, capr;
    Map maps[XH_NMAPS];
    const char *ref_now;   /* the file reference of the entries add() adds */
    const char **seen;   /* group walk: the ids visited, open addressing */
    size_t capseen, nseen;
    /* The census: each refusal added at WHERE, rooted at itself, and the walk goes on past it (go_on), unless FATAL. */
    XRefusals *census;
    const char *where;
    size_t nmet;
    int fatal;
} W;

/* REASON, a refusal of W's census: out of memory stops it. */
static void census_add(W *w, const char *root, const char *reason) {
    w->nmet++;
    if (strcmp(reason, "out of memory") == 0) w->fatal = 1, root = "(memory)";
    if (xr_add(w->census, w->where, NULL, root, reason)) w->fatal = 1;
}

static int fail(W *w, const char *fmt, ...) {
    va_list ap;
    if (w->census && !w->failed) {
        char reason[XH_WHY];
        va_start(ap, fmt);
        vsnprintf(reason, sizeof reason, fmt, ap);
        va_end(ap);
        w->failed = 1;
        census_add(w, reason, reason);
    } else if (!w->failed) {
        va_start(ap, fmt);
        vsnprintf(w->why, w->whysz, fmt, ap);
        va_end(ap);
        w->failed = 1;
    }
    return -1;
}

/* After a refusal: 1 when the census goes on past it, else 0. */
static int go_on(W *w) {
    if (!w->census || w->fatal) return 0;
    w->failed = 0;
    return 1;
}

static const char *str_at(const BpNode *d, const char *key) {
    const BpNode *v = d && bp_type(d) == BP_DICT ? bp_get(d, key) : NULL;
    size_t n;
    const char *s;
    if (!v || bp_type(v) != BP_STRING) return NULL;
    s = (const char *)bp_bytes(v, &n);
    return memchr(s, 0, n) ? NULL : s;
}

static const BpNode *list_at(const BpNode *d, const char *key) {
    const BpNode *v = d && bp_type(d) == BP_DICT ? bp_get(d, key) : NULL;
    return v && bp_type(v) == BP_ARRAY ? v : NULL;
}

static size_t cnt(const BpNode *list) { return list ? bp_count(list) : 0; }

static const char *elem(const BpNode *list, size_t i) {
    const BpNode *v = bp_at(list, i);
    size_t n;
    const char *s;
    if (!v || bp_type(v) != BP_STRING) return NULL;
    s = (const char *)bp_bytes(v, &n);
    return memchr(s, 0, n) ? NULL : s;
}

static char *dup2s(const char *a, const char *b) {
    size_t na = strlen(a), nb = strlen(b);
    char *s = malloc(na + nb + 1);
    if (s) { memcpy(s, a, na); memcpy(s + na, b, nb + 1); }
    return s;
}

static const char *base_of(const char *path) {
    const char *b = strrchr(path, '/');
    return b ? b + 1 : path;
}

/* REF's file type, explicitFileType before lastKnownFileType; NULL for none. An explicitFileType that is present but
 * no string (or holds a NUL) is refused, not passed over for lastKnownFileType: NULL with W failed. */
static const char *ftype(W *w, const char *id, const BpNode *ref) {
    const char *t = str_at(ref, "explicitFileType");
    if (!t && ref && bp_type(ref) == BP_DICT && bp_get(ref, "explicitFileType")) {
        const char *path = str_at(ref, "path");
        fail(w, "file reference %s (%s) has an explicitFileType that is not a string, or holds a NUL", id,
             path ? path : "");
        return NULL;
    }
    return t ? t : str_at(ref, "lastKnownFileType");
}

/* A header type the maps hold: sourcecode.c.h, and sourcecode.cpp.h in a group and no phase (settings-header-same-name's
 * lru.hpp, mapped as a C header is). */
static int mapped_type(const char *t) { return strcmp(t, "sourcecode.c.h") == 0 || strcmp(t, "sourcecode.cpp.h") == 0; }

/* A file reference that is a header: 1 for a type mapped_type names, 0 for what is not one; -1 refused, for what may
 * be one but no golden pins (another header type, or no type and a header's extension). */
static int is_header(W *w, const char *id, const BpNode *ref) {
    static const char *const exts[] = {"h", "hh", "hpp", "hxx", "h++", "H", "pch", "ipp", "tcc", "inl"};
    const char *t = ftype(w, id, ref), *path = str_at(ref, "path"), *dot;
    size_t i, n;
    if (w->failed) return -1;
    if (t && mapped_type(t)) return 1;
    if (t) {
        n = strlen(t);
        if ((n > 2 && strcmp(t + n - 2, ".h") == 0) || strstr(t, ".h."))
            return fail(w, "file reference %s (%s) is a %s; no golden pins how Xcode maps a header of that type", id,
                        path ? path : "", t);
        return 0;
    }
    if (path && (dot = strrchr(base_of(path), '.')))
        for (i = 0; i < sizeof exts / sizeof *exts; i++)
            if (strcmp(dot + 1, exts[i]) == 0)
                return fail(w, "file reference %s (%s) has no file type, and no golden pins whether Xcode maps it as "
                            "a header", id, path);
    return 0;
}

/* The header's absolute path, checked to be in the project and named as its file is; with GONE_OK, a file that is not
 * there is mapped as if it were (settings-header-missing's gone.h, in a group and no phase). */
static char *abs_path(W *w, const char *id, int gone_ok) {
    const char *rel, *name;
    const BpNode *ref = xp_object(w->p, id);
    char sub[1024];
    char *a;
    int gone;
    if (gone_ok ? xp_ref_path_gone(w->p, id, &rel, &gone, sub, sizeof sub) : xp_ref_path(w->p, id, &rel, sub, sizeof sub)) {
        fail(w, "header %s: %s", id, sub);
        return NULL;
    }
    if ((name = str_at(ref, "name")) && strcmp(name, base_of(rel)) != 0) {
        fail(w, "header %s is named %s but its file is %s; no golden pins which name Xcode maps", id, name, rel);
        return NULL;
    }
    if (!(a = malloc(strlen(xp_dir(w->p)) + strlen(rel) + 2))) { fail(w, "out of memory"); return NULL; }
    sprintf(a, "%s/%s", xp_dir(w->p), rel);
    return a;
}

/* A static library or an application: the types whose Headers phases settings-header-two-phases and
 * settings-header-app-lib show sharing a project header. */
static int shares_headers(W *w, const char *tid) {
    const char *t = str_at(xp_object(w->p, tid), "productType");
    return t && (strcmp(t, STATIC_LIBRARY) == 0 || strcmp(t, APPLICATION) == 0);
}

/* Build file BFID of target TID's Headers phase PID: one record. */
static int record(W *w, const char *tid, const char *tname, const char *pid, const char *bfid) {
    const char *ref, *vis = "project", *t;
    const BpNode *bf = xp_object(w->p, bfid), *st = bf ? bp_get(bf, "settings") : NULL, *attrs, *ro;
    size_t a;
    if (!bf || !(ref = str_at(bf, "fileRef")) || !(ro = xp_object(w->p, ref)))
        return fail(w, "target %s's Headers phase %s lists %s, which names no file", tname ? tname : "", pid,
                    bfid ? bfid : "(none)");
    /* settings-headermap's Public, Private and none: any other ATTRIBUTES no golden pins in a map. */
    attrs = st && bp_type(st) == BP_DICT ? list_at(st, "ATTRIBUTES") : NULL;
    if (cnt(attrs) == 1 && elem(attrs, 0) && strcmp(elem(attrs, 0), "Public") == 0) vis = "public";
    else if (cnt(attrs) == 1 && elem(attrs, 0) && strcmp(elem(attrs, 0), "Private") == 0) vis = "private";
    else if (cnt(attrs) || (st && bp_type(st) == BP_DICT && bp_get(st, "ATTRIBUTES") && !attrs)) {
        char list[256];
        size_t used = 0;
        list[0] = 0;
        for (a = 0; a < cnt(attrs) && used < sizeof list; a++) {
            int k = snprintf(list + used, sizeof list - used, "%s%s", a ? ", " : "",
                             elem(attrs, a) ? elem(attrs, a) : "(not a string)");
            if (k < 0) break;
            used += (size_t)k;
        }
        return fail(w, "build file %s of target %s's Headers phase has ATTRIBUTES (%s); no golden pins a header's map "
                    "entries but for Public, Private or none", bfid, tname ? tname : "", list);
    }
    t = str_at(ro, "isa") && strcmp(str_at(ro, "isa"), "PBXFileReference") == 0 ? ftype(w, ref, ro) : NULL;
    if (w->failed) return -1;
    if (!t || strcmp(t, "sourcecode.c.h") != 0)
        return fail(w, "target %s's Headers phase holds %s, not a sourcecode.c.h file reference; no golden pins how "
                    "Xcode maps it", tname ? tname : "", ref);
    /* settings-header-two-phases' shared.h, a project header of static libraries Lib and Other, and
     * settings-header-app-lib's, of applications App and App2 and static library Lib: each maps it as its own. */
    for (a = 0; a < w->nr; a++)
        if (strcmp(w->r[a].ref, ref) == 0 &&
            (strcmp(w->r[a].tid, tid) == 0 || strcmp(w->r[a].vis, "project") != 0 || strcmp(vis, "project") != 0 ||
             !shares_headers(w, w->r[a].tid) || !shares_headers(w, tid)))
            return fail(w, "header %s (%s) is in target %s's Headers phase as a %s header and target %s's as a %s one; "
                        "no golden pins how Xcode maps it then but as a project header of static libraries and applications",
                        base_of(w->r[a].abs), w->r[a].abs, w->r[a].tname, w->r[a].vis, tname ? tname : "", vis);
    if (w->nr == w->capr) {
        size_t nc = w->capr ? 2 * w->capr : 16;
        Rec *m = realloc(w->r, nc * sizeof *m);
        if (!m) return fail(w, "out of memory");
        w->r = m;
        w->capr = nc;
    }
    w->r[w->nr].ref = ref;
    w->r[w->nr].tid = tid;
    w->r[w->nr].tname = tname ? tname : "";
    w->r[w->nr].vis = vis;
    if (!(w->r[w->nr].abs = abs_path(w, ref, 0))) return -1;
    w->nr++;
    return 0;
}

/* Every target's Headers phases: one record per header. */
static int records(W *w) {
    const BpNode *root = xp_object(w->p, xp_root_id(w->p)), *targets = list_at(root, "targets"), *refs;
    size_t i, j, k;
    if ((refs = list_at(root, "projectReferences")) && cnt(refs)) {
        fail(w, "the project refers to other projects, whose targets' headers no golden pins in the header maps");
        if (!go_on(w)) return -1;
    }
    for (i = 0; i < cnt(targets); i++) {
        const char *tid = elem(targets, i), *tname;
        const BpNode *t = xp_object(w->p, tid), *phases = list_at(t, "buildPhases");
        if (!t) {
            fail(w, "the project names target %s, which it does not define", tid ? tid : "(none)");
            if (go_on(w)) continue;
            return -1;
        }
        tname = str_at(t, "name");
        for (j = 0; j < cnt(phases); j++) {
            const char *pid = elem(phases, j);
            const BpNode *ph = xp_object(w->p, pid), *files = list_at(ph, "files");
            const char *isa = str_at(ph, "isa");
            if (!isa || strcmp(isa, "PBXHeadersBuildPhase") != 0) continue;
            for (k = 0; k < cnt(files); k++)
                if (record(w, tid, tname, pid, elem(files, k)) && !go_on(w)) return -1;
        }
    }
    return 0;
}

static const char *type_of(W *w, const char *tid) { return str_at(xp_object(w->p, tid), "productType"); }

/* Target TID has a public or private header. */
static int has_named(W *w, const char *tid) {
    size_t i;
    for (i = 0; i < w->nr; i++)
        if (strcmp(w->r[i].tid, tid) == 0 && strcmp(w->r[i].vis, "project") != 0) return 1;
    return 0;
}

/* A target whose headers the maps name as PRODUCT_NAME/NAME (its public and private ones, and the built target's
 * project ones), whose PRODUCT_NAME is its name, as every golden's: a static library, built or beside a built static
 * library; a framework, as
 * settings-product-types' Fw, built or beside a built application or tool, as App and Tool; and the built
 * application, with project headers only, as App. */
static int check_named(W *w, const char *tid, const char *tname) {
    const char *type = type_of(w, tid), *built = type_of(w, xp_target_id(w->p, w->target));
    int own = strcmp(tid, xp_target_id(w->p, w->target)) == 0;
    XProject *q;
    XSettings *s;
    XSettingsOpts o = *xs_opts(w->s);
    char sub[1024];
    const char *pn;
    int bad;
    if (!type || (strcmp(type, STATIC_LIBRARY) != 0 && strcmp(type, FRAMEWORK) != 0 &&
                  !(own && strcmp(type, APPLICATION) == 0 && !has_named(w, tid))))
        return fail(w, "target %s, whose headers the maps name as %s/NAME, is a %s%s; no golden pins its headers' "
                    "entries in the header maps", tname, tname, type ? type : "target with no productType",
                    type && strcmp(type, APPLICATION) == 0 ? " with public or private headers, or not the one built" : "");
    if (!own && strcmp(type, FRAMEWORK) == 0 && (!built || (strcmp(built, APPLICATION) != 0 && strcmp(built, TOOL) != 0)))
        return fail(w, "target %s, whose headers the maps name as %s/NAME, is a framework, and the target built a %s; no "
                    "golden pins a framework's entries but for an application or a tool built", tname, tname,
                    built ? built : "target with no productType");
    if (!own && strcmp(type, STATIC_LIBRARY) == 0 && (!built || strcmp(built, STATIC_LIBRARY) != 0))
        return fail(w, "target %s, whose headers the maps name as %s/NAME, is a static library, and the target built a "
                    "%s; no golden pins a static library's entries but for a static library built", tname, tname,
                    built ? built : "target with no productType");
    if (own) {
        pn = xs_get(w->s, "PRODUCT_NAME");
        if (strcmp(pn, tname) == 0) return 0;
        return fail(w, "PRODUCT_NAME = %s (%s) is not the target's name, %s; no golden pins the header maps' entries for "
                    "its headers then", pn, origin_of(w->s, "PRODUCT_NAME"), tname);
    }
    if (xp_open(xp_path(w->p), &tname, 1, &q, sub, sizeof sub)) return fail(w, "target %s: %s", tname, sub);
    if (strcmp(xp_target_id(q, 0), tid) != 0) {
        xp_close(q);
        return fail(w, "two targets are named %s; no golden pins which the header maps name", tname);
    }
    o.census = NULL;   /* that target's refusals are this one's as one, as without the census */
    if (xs_resolve(q, 0, &o, &s, sub, sizeof sub)) {
        xp_close(q);
        return fail(w, "target %s: %s", tname, sub);
    }
    pn = xs_get(s, "PRODUCT_NAME");
    bad = !pn || strcmp(pn, tname) != 0;
    if (bad) fail(w, "target %s's PRODUCT_NAME is %s; no golden pins its headers' entries in the header maps then", tname,
                  pn ? pn : "unset");
    xs_free(s);
    xp_close(q);
    return bad ? -1 : 0;
}

static int add(W *w, int map, const char *key0, const char *key1, const char *prefix0, const char *prefix1,
               const char *suffix, const char *what) {
    Map *m = &w->maps[map];
    const char *c;
    if (m->n == m->cap) {
        size_t nc = m->cap ? 2 * m->cap : 16;
        Ent *e = realloc(m->e, nc * sizeof *e);
        if (!e) return fail(w, "out of memory");
        m->e = e;
        m->cap = nc;
    }
    m->e[m->n].seq = m->n;
    m->e[m->n].ref = w->ref_now;
    if (!(m->e[m->n].key = dup2s(key0, key1))) return fail(w, "out of memory");
    if (!(m->e[m->n].prefix = dup2s(prefix0, prefix1))) { free(m->e[m->n].key); return fail(w, "out of memory"); }
    if (!(m->e[m->n].suffix = dup2s(suffix, ""))) {
        free(m->e[m->n].key);
        free(m->e[m->n].prefix);
        return fail(w, "out of memory");
    }
    if (!(m->e[m->n].what = dup2s(what, ""))) {
        free(m->e[m->n].key);
        free(m->e[m->n].prefix);
        free(m->e[m->n].suffix);
        return fail(w, "out of memory");
    }
    for (c = m->e[m->n].key; *c; c++)
        if ((unsigned char)*c >= 0x80) {
            m->n++;
            return fail(w, "header %s's key %s is not ASCII; no golden pins one, and clang hashes it differently where "
                        "char is unsigned", what, m->e[m->n - 1].key);
        }
    m->n++;
    return 0;
}

static const Rec *rec_of(W *w, const char *ref) {
    size_t i;
    for (i = 0; i < w->nr; i++)
        if (strcmp(w->r[i].ref, ref) == 0) return &w->r[i];
    return NULL;
}

/* The directory part of ABS, with its slash, as a malloc'd string. */
static char *dir_of(const char *abs) {
    size_t n = (size_t)(base_of(abs) - abs);
    char *d = malloc(n + 1);
    if (d) { memcpy(d, abs, n); d[n] = 0; }
    return d;
}

/* KEY (TARGET/KEY when TARGET is given) mapped to ABS, split at its last slash. */
static int add_abs(W *w, int map, const char *target, const char *key, const char *abs) {
    char *d = dir_of(abs), *k = target ? dup2s(target, "/") : NULL;
    int rc;
    if (!d || (target && !k)) { free(d); free(k); return fail(w, "out of memory"); }
    rc = add(w, map, k ? k : "", key, d, "", base_of(abs), abs);
    free(d);
    free(k);
    return rc;
}

static size_t id_hash(const char *id) {
    size_t h = 5381;
    for (; *id; id++) h = h * 33 + (unsigned char)*id;
    return h;
}

/* 1 if the group walk has seen ID, else 0, marking it; -1 out of memory. */
static int seen(W *w, const char *id) {
    size_t i;
    if (2 * (w->nseen + 1) > w->capseen) {
        const char **old = w->seen;
        size_t oc = w->capseen, nc = oc ? 2 * oc : 1024, j;
        if (!(w->seen = calloc(nc, sizeof *w->seen))) { w->seen = old; return fail(w, "out of memory"); }
        w->capseen = nc;
        for (j = 0; j < oc; j++)
            if (old[j]) {
                for (i = id_hash(old[j]) & (nc - 1); w->seen[i]; i = (i + 1) & (nc - 1)) {}
                w->seen[i] = old[j];
            }
        free(old);
    }
    for (i = id_hash(id) & (w->capseen - 1); w->seen[i]; i = (i + 1) & (w->capseen - 1))
        if (strcmp(w->seen[i], id) == 0) return 1;
    w->seen[i] = id;
    w->nseen++;
    return 0;
}

static int was_seen(const W *w, const char *id) {
    size_t i;
    if (!w->capseen) return 0;
    for (i = id_hash(id) & (w->capseen - 1); w->seen[i]; i = (i + 1) & (w->capseen - 1))
        if (strcmp(w->seen[i], id) == 0) return 1;
    return 0;
}

/* A header some build file names (a Headers phase's, or any other phase's) that the group walk did not reach: Xcode's
 * project-headers map would hold it or not, as no golden shows, so it is refused. */
static void unreached(W *w) {
    size_t i;
    for (i = 0; i < xp_nslots(w->p) && !w->failed; i++) {
        const char *id = xp_slot_id(w->p, i), *ref, *isa, *t;
        const BpNode *o, *ro;
        if (!id || !(o = xp_object(w->p, id)) || !(isa = str_at(o, "isa")) || strcmp(isa, "PBXBuildFile") != 0) continue;
        if (!(ref = str_at(o, "fileRef")) || !(ro = xp_object(w->p, ref)) || !(isa = str_at(ro, "isa")) ||
            strcmp(isa, "PBXFileReference") != 0 || !(t = ftype(w, ref, ro)) || strcmp(t, "sourcecode.c.h") != 0) {
            if (w->failed && !go_on(w)) return;
            continue;
        }
        if (!was_seen(w, ref) &&
            fail(w, "header %s (%s), which build file %s names, is in no group under the project's mainGroup; no "
                 "golden pins whether Xcode maps it", ref, str_at(ro, "path") ? str_at(ro, "path") : "", id) &&
            !go_on(w))
            return;
    }
}

/* project-headers: every header the project's groups hold, a public or private one as TARGET/NAME. */
static int project_headers(W *w) {
    const BpNode *root = xp_object(w->p, xp_root_id(w->p));
    const char **stack;
    size_t sp = 0, cap = 64, i;
    const char *main_group = str_at(root, "mainGroup");
    if (!main_group) return fail(w, "the project has no mainGroup");
    if (!(stack = malloc(cap * sizeof *stack))) return fail(w, "out of memory");
    stack[sp++] = main_group;
    while (sp && !w->failed) {
        const char *id = stack[--sp], *isa;
        const BpNode *o = xp_object(w->p, id);
        int r;
        if ((r = seen(w, id)) != 0) {
            if (r < 0) break;
            continue;
        }
        if (!o) {
            fail(w, "the project names object %s, which it does not define", id);
            if (go_on(w)) continue;
            break;
        }
        isa = str_at(o, "isa");
        if (isa && (strcmp(isa, "PBXGroup") == 0 || strcmp(isa, "PBXVariantGroup") == 0)) {
            const BpNode *kids = list_at(o, "children");
            /* Pushed last first, so the walk reaches a group's children in its order, as Xcode lists them. */
            for (i = cnt(kids); i-- > 0;) {
                const char *k = elem(kids, i);
                if (!k) {
                    fail(w, "group %s lists a child that is not an object id", id);
                    if (go_on(w)) continue;
                    break;
                }
                if (strcmp(isa, "PBXVariantGroup") == 0) {
                    const BpNode *ko = xp_object(w->p, k);
                    if (ko && (r = is_header(w, k, ko)) != 0) {
                        if (r > 0) fail(w, "variant group %s holds header %s; no golden pins a localized header in the "
                                        "header maps", id, k);
                        if (go_on(w)) continue;
                        break;
                    }
                    continue;
                }
                if (sp == cap) {
                    const char **m = realloc(stack, 2 * cap * sizeof *m);
                    if (!m) { fail(w, "out of memory"); break; }
                    stack = m;
                    cap *= 2;
                }
                stack[sp++] = k;
            }
        } else if (isa && strcmp(isa, "PBXFileReference") == 0) {
            const Rec *rec;
            char *abs;
            if ((r = is_header(w, id, o)) < 0 && !go_on(w)) break;
            if (r <= 0) continue;
            w->ref_now = id;
            if (!(abs = abs_path(w, id, 1))) {
                if (go_on(w)) continue;
                break;
            }
            rec = rec_of(w, id);
            if (rec && strcmp(rec->vis, "project") != 0)
                r = add(w, XH_PROJECT_HEADERS, base_of(abs), "", rec->tname, "/", base_of(abs), abs);
            else r = add_abs(w, XH_PROJECT_HEADERS, NULL, base_of(abs), abs);
            free(abs);
            if (r && !go_on(w)) break;
        }
    }
    free(stack);
    if (!w->failed) unreached(w);
    return w->failed ? -1 : 0;
}

/* Data model E (an XCVersionGroup) generates no header, as settings-data-model's Xcode 7 Model.xcdatamodeld, whose maps
 * are empty: its current version, a directory in it, holds a regular file contents naming no codeGenerationType. Else
 * a refusal, in WHY. */
static int model_quiet(W *w, const XEntry *e, char *why, size_t whysz) {
    const BpNode *g = xp_object(w->p, e->ref_id), *v;
    const char *cv = str_at(g, "currentVersion"), *vp, *tree;
    char *path;
    struct stat st;
    FILE *f;
    size_t n = 0, got;
    char buf[4096 + 32];
    int found = 0;
    if (!cv || !(v = xp_object(w->p, cv)) || !(vp = str_at(v, "path")) || !*vp || strchr(vp, '/') ||
        strcmp(vp, ".") == 0 || strcmp(vp, "..") == 0 || !(tree = str_at(v, "sourceTree")) || strcmp(tree, "<group>") != 0)
        return failf(why, whysz, "its current version is not a file reference named in it");
    if (!(path = malloc(strlen(xp_dir(w->p)) + strlen(e->path) + strlen(vp) + 12)))
        return failf(why, whysz, "out of memory");
    sprintf(path, "%s/%s/%s", xp_dir(w->p), e->path, vp);
    if (lstat(path, &st) || !S_ISDIR(st.st_mode)) {
        free(path);
        return failf(why, whysz, "its current version %s is not a directory", vp);
    }
    strcat(path, "/contents");
    if (lstat(path, &st) || !S_ISREG(st.st_mode) || !(f = fopen(path, "rb"))) {
        free(path);
        return failf(why, whysz, "its current version %s holds no contents file to read", vp);
    }
    free(path);
    /* Read in pieces, each searched with the last 31 bytes before it, so a name split across two is found. */
    while (!found && (got = fread(buf + n, 1, sizeof buf - 1 - n, f)) > 0) {
        n += got;
        buf[n] = '\0';
        if (memchr(buf, '\0', n)) {
            fclose(f);
            return failf(why, whysz, "its current version's contents hold a NUL byte");
        }
        found = strstr(buf, "codeGenerationType") != NULL;
        if (n > 31) {
            memmove(buf, buf + n - 31, 31);
            n = 31;
        }
    }
    if (ferror(f)) found = -1;
    fclose(f);
    if (found < 0) return failf(why, whysz, "its current version's contents could not be read");
    if (found) return failf(why, whysz, "its current version's entities name a codeGenerationType");
    return 0;
}

/* The target's own phases: what may make a header Xcode maps as generated is refused. */
static int check_generators(W *w) {
    const XTarget *t = xp_target(w->p, w->target);
    const BpNode *to = xp_object(w->p, xp_target_id(w->p, w->target)), *phases = list_at(to, "buildPhases");
    size_t i;
    for (i = 0; i < t->n; i++) {
        const XEntry *e = &t->entries[i];
        const char *ty;
        char sub[256];
        const char *pt = xs_product_type(w->s);
        if (e->kind == XK_MODEL &&
            (e->phase != XP_SOURCES ? failf(sub, sizeof sub, "it is in no Sources phase")
             : !pt || strcmp(pt, APPLICATION) != 0
                 ? failf(sub, sizeof sub, "the target is a %s, and no golden shows a data model but in an application",
                         pt ? pt : "target with no productType")
                 : model_quiet(w, e, sub, sizeof sub)))
            fail(w, "target %s compiles data model %s: %s; no golden pins the headers it may generate in the header "
                 "maps", t->name, e->path, sub);
        else if (e->phase == XP_RESOURCES && e->ref_id && (ty = ftype(w, e->ref_id, xp_object(w->p, e->ref_id))) &&
                 mapped_type(ty))
            fail(w, "target %s copies header %s as a resource; no golden pins it in the header maps", t->name, e->path);
        if (w->failed && !go_on(w)) return -1;
    }
    for (i = 0; i < cnt(phases); i++) {
        const char *pid = elem(phases, i), *isa;
        const BpNode *ph = xp_object(w->p, pid), *o1 = list_at(ph, "outputPaths"), *o2 = list_at(ph, "outputFileListPaths");
        if (!(isa = str_at(ph, "isa")) || strcmp(isa, "PBXShellScriptBuildPhase") != 0) continue;
        if ((cnt(o1) || cnt(o2)) &&
            fail(w, "target %s's script phase %s has outputs (%s); no golden pins whether Xcode maps what it makes",
                 t->name, pid, cnt(o1) ? elem(o1, 0) ? elem(o1, 0) : "" : "a file list") && !go_on(w))
            return -1;
    }
    return 0;
}

/* Records I's target needs naming as TARGET/NAME (a public or private header), or is the one built. */
static int needs_check(W *w, size_t i) {
    return strcmp(w->r[i].vis, "project") != 0 || strcmp(w->r[i].tid, xp_target_id(w->p, w->target)) == 0;
}

static int build_maps(W *w) {
    const char *own = xp_target_id(w->p, w->target), *pn = xs_get(w->s, "PRODUCT_NAME"), *bt = type_of(w, own);
    int fw = bt && strcmp(bt, FRAMEWORK) == 0;
    size_t i, j;
    if (check_generators(w) || records(w)) return -1;   /* in a census, each goes on past its refusals itself */
    for (i = 0; i < w->nr; i++) {
        const Rec *r = &w->r[i];
        const char *base = base_of(r->abs);
        int named = strcmp(r->vis, "project") != 0, done = 0;
        w->ref_now = r->ref;
        if (needs_check(w, i)) {
            for (j = 0; j < i && !done; j++) done = strcmp(w->r[j].tid, r->tid) == 0 && needs_check(w, j);
            if (!done && check_named(w, r->tid, r->tname) && !go_on(w)) return -1;
        }
        if (strcmp(r->tid, own) == 0) {
            if ((named ? add(w, XH_OWN_TARGET_HEADERS, base, "", pn, "/", base, r->abs)
                       : add_abs(w, XH_OWN_TARGET_HEADERS, NULL, base, r->abs) ||
                             add_abs(w, XH_OWN_TARGET_HEADERS, pn, base, r->abs)) &&
                !go_on(w))
                return -1;
        }
        /* A built framework's all-non-framework-target-headers leaves its own out (settings-product-types' Fw). */
        if (named && (add_abs(w, XH_ALL_TARGET_HEADERS, r->tname, base, r->abs) ||
                      (!fw && add_abs(w, XH_ALL_NON_FRAMEWORK_TARGET_HEADERS, r->tname, base, r->abs))) &&
            !go_on(w))
            return -1;
    }
    return project_headers(w);
}

static void free_maps(W *w) {
    int m;
    size_t i;
    for (m = 0; m < XH_NMAPS; m++) {
        for (i = 0; i < w->maps[m].n; i++) {
            free(w->maps[m].e[i].key);
            free(w->maps[m].e[i].prefix);
            free(w->maps[m].e[i].suffix);
            free(w->maps[m].e[i].what);
        }
        free(w->maps[m].e);
    }
    for (i = 0; i < w->nr; i++) free(w->r[i].abs);
    free(w->r);
    free(w->seen);
}

static void free_ent(Ent *e) {
    free(e->key);
    free(e->prefix);
    free(e->suffix);
    free(e->what);
}

/* A and B are one entry for one header (settings-header-same-name's twice.h, two file references to one file). */
static int same_entry(const Ent *a, const Ent *b) {
    return strcmp(a->key, b->key) == 0 && strcmp(a->prefix, b->prefix) == 0 && strcmp(a->suffix, b->suffix) == 0 &&
           strcmp(a->what, b->what) == 0;
}

/* Entry E maps its header to the header's own path (not TARGET/NAME). */
static int own_path(const Ent *e) {
    size_t n = strlen(e->prefix);
    return strncmp(e->what, e->prefix, n) == 0 && strcmp(e->what + n, e->suffix) == 0;
}

/* Run E[0..N) of keys clang reads as one: 1 when Xcode's choice is pinned, the first kept. The same entry, each time
 * (same_entry); or, in own-target-headers and project-headers, one key naming headers each at its own path (a/dup.h
 * and b/dup.h), the first in the phase's or the groups' order kept, as Xcode keeps a/dup.h, where that one is also
 * the first by file reference id, the order the golden does not tell from those. */
static int pinned_run(int map, const Ent *e, size_t n) {
    size_t i;
    int same = 1, own = map == XH_OWN_TARGET_HEADERS || map == XH_PROJECT_HEADERS;
    for (i = 1; i < n; i++) {
        if (!same_entry(&e[0], &e[i])) same = 0;
        if (strcmp(e[0].key, e[i].key) != 0 || !own_path(&e[i]) || !e[i].ref || !e[0].ref ||
            strcmp(e[0].ref, e[i].ref) >= 0)
            own = 0;
    }
    return same || (own && own_path(&e[0]));
}

/* Two keys clang reads as one: the first kept where pinned_run says Xcode's choice is pinned, else refused. */
static int collisions(W *w) {
    int m;
    size_t i, j, k, out;
    for (m = 0; m < XH_NMAPS; m++) {
        Map *mp = &w->maps[m];
        qsort(mp->e, mp->n, sizeof *mp->e, by_key);
        for (i = 0, out = 0; i < mp->n; i = j) {
            for (j = i + 1; j < mp->n && casecmp(mp->e[i].key, mp->e[j].key) == 0; j++) {}
            if (j - i > 1 && pinned_run(m, &mp->e[i], j - i)) {
                for (k = i + 1; k < j; k++) free_ent(&mp->e[k]);
                mp->e[out++] = mp->e[i];
                continue;
            }
            for (k = i; k < j; k++) {
                if (k > i &&
                    fail(w, "header map %s: keys %s (%s%s, header %s) and %s (%s%s, header %s) are one to clang, which "
                            "looks keys up case-insensitively; no golden pins which Xcode keeps", kRoles[m],
                            mp->e[k - 1].key, mp->e[k - 1].prefix, mp->e[k - 1].suffix, mp->e[k - 1].what, mp->e[k].key,
                            mp->e[k].prefix, mp->e[k].suffix, mp->e[k].what) &&
                    !go_on(w)) {
                    for (; k < mp->n; k++) mp->e[out++] = mp->e[k];
                    mp->n = out;
                    return -1;
                }
                mp->e[out++] = mp->e[k];
            }
        }
        mp->n = out;
    }
    return 0;
}

/* DIR under BUILD, each component after BUILD/ neither empty, . nor ..: 0, or -1 refused. */
static int check_dir(W *w, const char *build, const char *dir) {
    size_t bn = strlen(build);
    const char *c;
    while (bn > 1 && build[bn - 1] == '/') bn--;
    if (strncmp(dir, build, bn) != 0 || dir[bn] != '/')
        return fail(w, "TARGET_TEMP_DIR = %s is not under --build-dir %s", dir, build);
    for (c = dir + bn + 1;;) {
        size_t n = strcspn(c, "/");
        if (n == 0 || (n == 1 && c[0] == '.') || (n == 2 && c[0] == '.' && c[1] == '.'))
            return fail(w, "TARGET_TEMP_DIR = %s: a component is empty, . or .., so it may leave --build-dir %s", dir,
                        build);
        if (!c[n]) break;
        c += n + 1;
    }
    return 0;
}

/* DIR, checked by check_dir, made: each component under BUILD that is there must be a directory, not a symbolic link,
 * checked before any is made; then the rest are made, and DIR must resolve inside BUILD, else what was made is
 * removed. */
static int make_dir(W *w, const char *build, const char *dir) {
    size_t bn = strlen(build), nmade = 0, i;
    char real_b[PATH_MAX], real_d[PATH_MAX], *d, *c, *missing = NULL;
    char **made = NULL;
    int rc = -1;
    while (bn > 1 && build[bn - 1] == '/') bn--;
    if (!realpath(build, real_b)) return fail(w, "--build-dir %s: %s", build, strerror(errno));
    if (!(d = dup2s(dir, ""))) return fail(w, "out of memory");
    for (c = d + bn + 1;; c++)
        if (*c == '/' || !*c) {
            char save = *c;
            struct stat sb;
            *c = 0;
            if (lstat(d, &sb) != 0) {
                if (errno != ENOENT) { fail(w, "%s: %s", d, strerror(errno)); goto out; }
                *c = save;
                missing = c;
                break;
            }
            if (S_ISLNK(sb.st_mode)) { fail(w, "%s, under --build-dir, is a symbolic link; the header maps are not "
                                            "written through one", d); goto out; }
            if (!S_ISDIR(sb.st_mode)) { fail(w, "%s, under --build-dir, is not a directory", d); goto out; }
            *c = save;
            if (!save) break;
        }
    if (missing) {
        c = missing;
        if (!(made = calloc(strlen(dir) / 2 + 2, sizeof *made))) { fail(w, "out of memory"); goto out; }
        for (;; c++)
            if (*c == '/' || !*c) {
                char save = *c;
                *c = 0;
                if (mkdir(d, 0777) != 0) { fail(w, "cannot make %s: %s", d, strerror(errno)); goto out; }
                if (!(made[nmade] = dup2s(d, ""))) { fail(w, "out of memory"); goto out; }
                nmade++;
                *c = save;
                if (!save) break;
            }
    }
    if (!realpath(dir, real_d)) { fail(w, "cannot resolve %s: %s", dir, strerror(errno)); goto out; }
    if (strncmp(real_d, real_b, strlen(real_b)) != 0 || real_d[strlen(real_b)] != '/') {
        fail(w, "TARGET_TEMP_DIR = %s resolves to %s, outside --build-dir %s", dir, real_d, real_b);
        goto out;
    }
    rc = 0;
out:
    if (rc)
        for (i = nmade; i > 0; i--) rmdir(made[i - 1]);
    for (i = 0; i < nmade; i++) free(made[i]);
    free(made);
    free(d);
    return rc;
}

int xh_used(const XSettings *s) {
    const char *v = xs_get(s, "USE_HEADERMAP");
    return !v || strcmp(v, "NO") != 0;
}

/* Everything hmap checks and makes before it writes: the paths and serialized maps, or 1 with why. With
 * USE_HEADERMAP = NO, the settings alone, and none to write. */
typedef struct {
    int unused;
    W w;
    char *paths[XH_NMAPS];
    uint8_t *bufs[XH_NMAPS];
    size_t sizes[XH_NMAPS];
} Prep;

static void unprepare(Prep *pr) {
    int m;
    for (m = 0; m < XH_NMAPS; m++) free(pr->paths[m]), free(pr->bufs[m]);
    free_maps(&pr->w);
}

static int prepare(Prep *pr, const XProject *p, size_t target, const XSettings *s, char *why, size_t whysz) {
    const char *build = xs_opts(s)->build_dir;
    size_t total = 0;
    int m;
    memset(pr, 0, sizeof *pr);
    pr->w.p = p;
    pr->w.s = s;
    pr->w.target = target;
    pr->w.why = why;
    pr->w.whysz = whysz;
    for (m = 0; m < XH_NMAPS; m++)
        if (xh_path(s, m, &pr->paths[m], why, whysz)) return 1;
    if (!build) return failf(why, whysz, "the header maps are written under --build-dir, which is not given");
    if ((pr->unused = !xh_used(s))) return 0;
    if (check_dir(&pr->w, build, xs_get(s, "TARGET_TEMP_DIR")) || build_maps(&pr->w) || collisions(&pr->w)) return 1;
    for (m = 0; m < XH_NMAPS; m++) {
        if (serialize(&pr->w.maps[m], &pr->bufs[m], &pr->sizes[m], why, whysz)) return 1;
        total += pr->sizes[m];
    }
    if (total > xp_output_cap())
        return failf(why, whysz, "target %s's header maps would make more than %lu bytes", xp_target(p, target)->name,
                     (unsigned long)xp_output_cap());
    return 0;
}

int xh_check(const XProject *p, size_t target, const XSettings *s, char *why, size_t whysz) {
    Prep pr;
    int rc = prepare(&pr, p, target, s, why, whysz);
    unprepare(&pr);
    return rc;
}

int xh_check_census(const XProject *p, size_t target, const XSettings *s, XRefusals *census) {
    Prep pr;
    W *w = &pr.w;
    const char *build = xs_opts(s)->build_dir, *name = xp_target(p, target)->name;
    char why[XH_WHY], *where = malloc(strlen(name) + 8);
    size_t i, total = 0;
    int m, named = 1, dir = build != NULL;
    memset(&pr, 0, sizeof pr);
    if (!where) {
        (void)xr_add(census, name, NULL, "(memory)", "out of memory");
        return 1;
    }
    sprintf(where, "target %s", name);
    w->p = p;
    w->s = s;
    w->target = target;
    w->why = why;
    w->whysz = sizeof why;
    w->census = census;
    w->where = where;
    /* Every setting; past them only where PRODUCT_NAME names the maps, and TARGET_TEMP_DIR is where they go. */
    for (i = 0; i <= NPINNED; i++)
        if (check_setting(s, i, why, sizeof why)) {
            census_add(w, setting_name(i), why);
            if (i == NPINNED) named = 0;
            if (strcmp(setting_name(i), "TARGET_TEMP_DIR") == 0) dir = 0;
        }
    if (!build) census_add(w, "(--build-dir)", "the header maps are written under --build-dir, which is not given");
    if (!w->fatal && named && xh_used(s)) {
        if (dir && check_dir(w, build, xs_get(s, "TARGET_TEMP_DIR"))) go_on(w);
        /* Each goes on past its refusals itself: a -1 is memory, which ends the census. */
        if (!w->fatal) (void)build_maps(w);
        if (!w->fatal) (void)collisions(w);
        for (m = 0; !w->fatal && m < XH_NMAPS; m++) {
            if (serialize(&w->maps[m], &pr.bufs[m], &pr.sizes[m], why, sizeof why)) {
                census_add(w, why, why);
                break;
            }
            total += pr.sizes[m];
        }
        if (m == XH_NMAPS && total > xp_output_cap()) {
            snprintf(why, sizeof why, "target %s's header maps would make more than %lu bytes", name,
                     (unsigned long)xp_output_cap());
            census_add(w, why, why);
        }
    }
    unprepare(&pr);
    free(where);
    return w->nmet != 0;
}

int xh_write(const XProject *p, size_t target, const XSettings *s, char *why, size_t whysz) {
    Prep pr;
    struct wa_staged st[XH_NMAPS];
    int m, nst = 0, rc = 1;
    if (prepare(&pr, p, target, s, why, whysz)) goto out;
    if (pr.unused) {
        rc = 0;
        goto out;
    }
    if (make_dir(&pr.w, xs_opts(s)->build_dir, xs_get(s, "TARGET_TEMP_DIR"))) goto out;
    for (m = 0; m < XH_NMAPS; m++) {
        struct stat sb;
        if (lstat(pr.paths[m], &sb) == 0 && !S_ISREG(sb.st_mode)) {
            failf(why, whysz, "%s is there and is not a file", pr.paths[m]);
            goto out;
        }
    }
    for (m = 0; m < XH_NMAPS; m++, nst++)
        if (wa_stage(pr.paths[m], pr.bufs[m], pr.sizes[m], &st[m])) {
            failf(why, whysz, "cannot write %s", pr.paths[m]);
            goto out;
        }
    for (m = 0; m < XH_NMAPS; m++)
        if (wa_commit(&st[m])) {
            failf(why, whysz, "cannot write %s", pr.paths[m]);
            for (m++; m < XH_NMAPS; m++) wa_abort(&st[m]);
            nst = 0;
            goto out;
        }
    nst = 0;
    rc = 0;
out:
    while (nst > 0) wa_abort(&st[--nst]);
    unprepare(&pr);
    return rc;
}

/* ---- reading one back ---- */

static uint32_t get32(const uint8_t *p, int big) {
    return big ? (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]
               : (uint32_t)p[3] << 24 | (uint32_t)p[2] << 16 | (uint32_t)p[1] << 8 | p[0];
}

static int utf8(const unsigned char *s) {
    while (*s) {
        int n = *s < 0x80 ? 0 : (*s & 0xe0) == 0xc0 ? 1 : (*s & 0xf0) == 0xe0 ? 2 : (*s & 0xf8) == 0xf0 ? 3 : -1;
        if (n < 0 || (n == 1 && *s < 0xc2)) return 0;
        for (s++; n > 0; n--, s++)
            if ((*s & 0xc0) != 0x80) return 0;
    }
    return 1;
}

/* A row, key<TAB>prefix<TAB>suffix<NL>, read in place: its bucket and its three strings. */
typedef struct {
    const char *s[3];
    uint32_t bucket, dist;
} Row;

static int row_char(int seg, const char *p) {
    if (seg == 3) return -1;
    return *p ? (unsigned char)*p : seg < 2 ? '\t' : '\n';
}

/* Bytewise, as the rows would compare written out. */
static int by_row(const void *a, const void *b) {
    const Row *x = a, *y = b;
    const char *p = x->s[0], *q = y->s[0];
    int sp = 0, sq = 0;
    for (;;) {
        int c = row_char(sp, p), d = row_char(sq, q);
        if (c != d) return c - d;
        if (c < 0) return 0;
        if (*p) p++;
        else if (++sp < 3) p = x->s[sp];
        if (*q) q++;
        else if (++sq < 3) q = y->s[sq];
    }
}

/* Keys equal but for ASCII case together, nearest their hash's bucket first. */
static int by_folded_key(const void *a, const void *b) {
    const Row *x = a, *y = b;
    int c = casecmp(x->s[0], y->s[0]);
    return c ? c : x->dist < y->dist ? -1 : x->dist > y->dist;
}

int xh_dump(const char *path, FILE *out, char *why, size_t whysz) {
    FILE *f = fopen(path, "rb");
    uint8_t *d = NULL, *more;
    size_t n = 0, cap = 1 << 16, i, nrows = 0, total = 0, run = 0;
    Row *rows = NULL;
    uint32_t strings, nb;
    int big, rc = 1;
    if (!f) return failf(why, whysz, "%s: cannot read: %s", path, strerror(errno));
    for (;;) {
        if (!(more = realloc(d, cap))) { failf(why, whysz, "out of memory"); fclose(f); goto out; }
        d = more;
        n += fread(d + n, 1, cap - n, f);
        if (n < cap) break;
        if (cap >= xp_output_cap()) {
            failf(why, whysz, "%s: larger than %lu bytes", path, (unsigned long)xp_output_cap());
            fclose(f);
            goto out;
        }
        cap *= 2;
    }
    if (ferror(f)) { failf(why, whysz, "%s: cannot read: %s", path, strerror(errno)); fclose(f); goto out; }
    fclose(f);
    if (n < HMAP_HEADER) { failf(why, whysz, "%s: %lu bytes, shorter than a header map's 24-byte header", path, (unsigned long)n); goto out; }
    if (memcmp(d, "pamh", 4) == 0) big = 0;
    else if (memcmp(d, "hmap", 4) == 0) big = 1;
    else { failf(why, whysz, "%s: magic %.4s is not a header map's", path, (const char *)d); goto out; }
    {
        unsigned version = big ? (unsigned)d[4] << 8 | d[5] : (unsigned)d[5] << 8 | d[4];
        unsigned reserved = big ? (unsigned)d[6] << 8 | d[7] : (unsigned)d[7] << 8 | d[6];
        if (version != 1) { failf(why, whysz, "%s: version %u, not 1", path, version); goto out; }
        if (reserved != 0) { failf(why, whysz, "%s: reserved field %u, not 0", path, reserved); goto out; }
    }
    strings = get32(d + 8, big);
    nb = get32(d + 16, big);
    if (nb == 0 || (nb & (nb - 1))) { failf(why, whysz, "%s: %lu buckets, not a power of two", path, (unsigned long)nb); goto out; }
    if ((uint64_t)HMAP_HEADER + (uint64_t)HMAP_BUCKET * nb > n) {
        failf(why, whysz, "%s: %lu buckets run past the file's %lu bytes", path, (unsigned long)nb, (unsigned long)n);
        goto out;
    }
    if (strings > n) {
        failf(why, whysz, "%s: string table at %lu, past the file's %lu bytes", path, (unsigned long)strings, (unsigned long)n);
        goto out;
    }
    if (!(rows = malloc((size_t)nb * sizeof *rows))) { failf(why, whysz, "out of memory"); goto out; }
    /* clang's lookup: from the key's hash, bucket by bucket, the first whose key matches, case aside, before an empty
     * one. So a key is reached when the buckets from its hash's to its own are full, run counting those just before
     * bucket i (the table's last ones before bucket 0), and no key equal to it, case aside, lies nearer its hash's. */
    while (run < nb && get32(d + HMAP_HEADER + HMAP_BUCKET * (nb - 1 - run), big) != 0) run++;
    /* Each string is read once, and the rows, as printed, are at most the cap, so the reading is too. */
    for (i = 0; i < nb; i++, run++) {
        Row *r = &rows[nrows];
        static const char *const what[3] = {"key", "prefix", "suffix"};
        int k;
        if (get32(d + HMAP_HEADER + HMAP_BUCKET * i, big) == 0) { run = (size_t)-1; continue; }
        for (k = 0; k < 3; k++) {
            uint32_t off = get32(d + HMAP_HEADER + HMAP_BUCKET * i + 4 * k, big);
            uint64_t start = (uint64_t)strings + off;
            const uint8_t *nul;
            if (start >= n) {
                failf(why, whysz, "%s: bucket %lu's %s at string offset %lu is past the file", path, (unsigned long)i,
                      what[k], (unsigned long)off);
                goto out;
            }
            if (!(nul = memchr(d + start, 0, n - (size_t)start))) {
                failf(why, whysz, "%s: bucket %lu's %s at string offset %lu is not NUL-terminated", path,
                      (unsigned long)i, what[k], (unsigned long)off);
                goto out;
            }
            total += (size_t)(nul - (d + start)) + 1;
            if (total > xp_output_cap()) {
                failf(why, whysz, "%s: its rows would make more than %lu bytes", path, (unsigned long)xp_output_cap());
                goto out;
            }
            r->s[k] = (const char *)d + start;
            if (!utf8((const unsigned char *)r->s[k])) {
                failf(why, whysz, "%s: bucket %lu's %s is not UTF-8", path, (unsigned long)i, what[k]);
                goto out;
            }
            if (strpbrk(r->s[k], "\t\n")) {
                failf(why, whysz, "%s: bucket %lu's %s holds a tab or newline", path, (unsigned long)i, what[k]);
                goto out;
            }
        }
        r->bucket = (uint32_t)i;
        r->dist = ((uint32_t)i - hmap_hash(r->s[0])) & (nb - 1);
        if (run < nb && r->dist > run) {
            failf(why, whysz, "%s: bucket %lu's key %s: clang's lookup, from the bucket its hash names, does not reach "
                  "it", path, (unsigned long)i, r->s[0]);
            goto out;
        }
        nrows++;
    }
    qsort(rows, nrows, sizeof *rows, by_folded_key);
    {
        const Row *first = NULL;
        for (i = 1; i < nrows; i++)
            if (casecmp(rows[i - 1].s[0], rows[i].s[0]) == 0 && (!first || rows[i].bucket < first->bucket))
                first = &rows[i];
        if (first) {
            failf(why, whysz, "%s: bucket %lu's key %s: clang's lookup, from the bucket its hash names, does not reach "
                  "it", path, (unsigned long)first->bucket, first->s[0]);
            goto out;
        }
    }
    qsort(rows, nrows, sizeof *rows, by_row);
    for (i = 0; i < nrows; i++) fprintf(out, "%s\t%s\t%s\n", rows[i].s[0], rows[i].s[1], rows[i].s[2]);
    rc = 0;
out:
    free(rows);
    free(d);
    return rc;
}
