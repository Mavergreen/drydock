/* pbxproj.c -- see pbxproj.h. A port of shipyard's tools/xcode-project-inputs.m: its resolution rules, kinds and
 * refusals, with first-error-wins in place of its gError. */

#include <errno.h>
#include <limits.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include "asciiplist.h"
#include "pbxproj.h"

#define PBXPROJ_MAX ((size_t)1 << 28)
#define OUTPUT_MAX PBXPROJ_MAX

/* A path, resolved or spelled: up's, then a / where up's is not empty, then SLEN bytes of SEG, one or more
 * components; LEN bytes in all. The project directory, the root, has no up. A group whose path adds nothing shares its
 * parent's node, and a path's own components are SEG where they lie in it unbroken, so a group's node costs its own
 * path's bytes, not its whole path's. No group holds a string: one is made only for an entry (node_str). */
typedef struct Node {
    struct Node *up;
    const char *seg;
    size_t slen, len;
} Node;
#define NODES 256
typedef struct Nodes { struct Nodes *next; size_t n; Node at[NODES]; } Nodes;

enum { SK_WALKING = 1, SK_OK, SK_WHY, SK_CYCLE };
typedef struct Slot {
    const char *id;   /* NULL: an empty slot */
    const BpNode *obj;
    const char *isa;
    long parent;      /* the group listing it, a slot, or -1 */
    Node *node;       /* resolved */
    const char *rel;  /* an entry's resolved path, its output, once checked on disk */
    /* A group's spelling, made once for the files under it (spell_group()): SACC, the bytes the paths of it and the
     * groups above it add, up to where the walk stops; SNODE, for SK_OK, its spelling; SSTR, for SK_WHY why there is
     * none, for SK_CYCLE the id of the group its walk meets again; SLONG, the first group, from the top down, whose
     * spelling outgrows PATH_MAX, or NULL. */
    size_t sacc;
    Node *snode;
    const char *sstr;
    const struct Slot *slong;
    unsigned char state;   /* 0, 1 resolving, 2 resolved */
    unsigned char sk;      /* 0, or an SK_ */
    unsigned char product;
} Slot;

struct XProject {
    BpNode *plist;
    Slot *slots;
    size_t cap;
    char *root, *root_real;
    const char *main_group;
    int dirpath_set;   /* projectDirPath is not empty */
    XTarget *targets;
    const char **tids;   /* each target's object id */
    const char *root_id, *xcodeproj;
    size_t ntargets;
    char **strs;
    size_t nstrs, capstrs;
    char *why;
    size_t whysz;
    int failed;
    Slot **chain;     /* resolve()'s and spell_group()'s groups, p->cap of them */
    Node top;         /* the project directory */
    Nodes *nodes;
    size_t kept, steps;   /* bytes kept, groups walked: DRYDOCK_XCODE_STATS=1 prints them at xp_close */
    size_t out;           /* bytes the entries hold: XEntry, spelling, why and variant strings */
};

static int fail(XProject *p, const char *fmt, ...) {
    va_list ap;
    if (!p->failed) {
        va_start(ap, fmt);
        vsnprintf(p->why, p->whysz, fmt, ap);
        va_end(ap);
        p->failed = 1;
    }
    return -1;
}

static int oom(XProject *p) { return fail(p, "out of memory"); }

/* Keeps s, of N bytes, for xp_close to free; s, or NULL (out of memory, s freed). */
static char *keep_n(XProject *p, char *s, size_t n) {
    if (!s) { oom(p); return NULL; }
    if (p->nstrs == p->capstrs) {
        size_t c = p->capstrs ? p->capstrs * 2 : 64;
        char **m = realloc(p->strs, c * sizeof *m);
        if (!m) { free(s); oom(p); return NULL; }
        p->strs = m;
        p->capstrs = c;
    }
    p->kept += n;
    return p->strs[p->nstrs++] = s;
}
static char *keep(XProject *p, char *s) { return keep_n(p, s, s ? strlen(s) + 1 : 0); }

static char *dup_n(const char *s, size_t n) {
    char *d = malloc(n + 1);
    if (d) { memcpy(d, s, n); d[n] = 0; }
    return d;
}

/* 1 with *s for a string without NUL, 0 (and *s NULL) for no value, -1 for anything else. */
static int as_str(const BpNode *v, const char **s) {
    size_t n;
    const uint8_t *b;
    *s = NULL;
    if (!v) return 0;
    if (bp_type(v) != BP_STRING) return -1;
    b = bp_bytes(v, &n);
    if (memchr(b, 0, n)) return -1;
    *s = (const char *)b;
    return 1;
}

/* KEY of object ID as a string, or NULL when absent; -1 (refused) when it is something else. */
static int str_of(XProject *p, const Slot *o, const char *key, const char **s) {
    if (as_str(bp_get(o->obj, key), s) < 0) return fail(p, "%s has a %s that is not a string", o->id, key);
    return 0;
}

static int eq(const char *a, const char *b) { return a && b && strcmp(a, b) == 0; }

static size_t hash(const char *s) {
    uint32_t h = 2166136261u;
    for (; *s; s++) h = (h ^ (uint8_t)*s) * 16777619u;
    return h;
}

static long lookup(const XProject *p, const char *id) {
    size_t i;
    if (!id || !p->cap) return -1;
    for (i = hash(id) & (p->cap - 1); p->slots[i].id; i = (i + 1) & (p->cap - 1))
        if (strcmp(p->slots[i].id, id) == 0) return (long)i;
    return -1;
}

/* The object ID names, or NULL refusing it as undefined. */
static Slot *object(XProject *p, const char *id) {
    long i = lookup(p, id);
    if (i < 0) { fail(p, "the project names object %s, which it does not define", id ? id : "(none)"); return NULL; }
    return &p->slots[i];
}

static const char *const kKnownIsa[] = {
    "PBXAggregateTarget", "PBXBuildFile", "PBXContainerItemProxy", "PBXCopyFilesBuildPhase", "PBXFileReference",
    "PBXFrameworksBuildPhase", "PBXGroup", "PBXHeadersBuildPhase", "PBXLegacyTarget", "PBXNativeTarget", "PBXProject",
    "PBXReferenceProxy", "PBXResourcesBuildPhase", "PBXRezBuildPhase", "PBXShellScriptBuildPhase",
    "PBXSourcesBuildPhase", "PBXTargetDependency", "PBXVariantGroup", "XCBuildConfiguration", "XCConfigurationList",
    "XCVersionGroup",
};
static const char *const kCodeTypes[] = {"sourcecode.c.objc", "sourcecode.c.c", "sourcecode.cpp.objcpp",
                                         "sourcecode.cpp.cpp"};
static const char *const kNotCompiledTypes[] = {"sourcecode.metal"};
static const char *const kIgnoredPhases[] = {"PBXFrameworksBuildPhase", "PBXCopyFilesBuildPhase",
                                             "PBXShellScriptBuildPhase", "PBXRezBuildPhase"};

static int in(const char *s, const char *const *set, size_t n) {
    size_t i;
    for (i = 0; s && i < n; i++)
        if (strcmp(s, set[i]) == 0) return 1;
    return 0;
}
#define IN(s, set) in((s), (set), sizeof(set) / sizeof(set)[0])

static int is_group(const char *isa) {
    return eq(isa, "PBXGroup") || eq(isa, "PBXVariantGroup") || eq(isa, "XCVersionGroup");
}

/* An array's elements, each a string: 0 (n 0 when absent), or -1 refused naming WHAT of ID. */
static int str_list(XProject *p, const BpNode *v, const char *id, const char *what) {
    size_t i;
    const char *s;
    if (!v) return 0;
    if (bp_type(v) != BP_ARRAY) return fail(p, "%s has %s that are not a list", id, what);
    for (i = 0; i < bp_count(v); i++)
        if (as_str(bp_at(v, i), &s) != 1) return fail(p, "%s has %s that are not all strings", id, what);
    return 0;
}
static size_t count(const BpNode *v) { return v ? bp_count(v) : 0; }
static const char *at(const BpNode *v, size_t i) {
    const char *s;
    as_str(bp_at(v, i), &s);
    return s;
}

/* PATH's components from the right, a .. cancelling the nearest one before it: the bytes the survivors take,
 * joined with /, with *NK of them, *POPS the ..s left over, and the span [*FIRST, *LAST) they lie in; written, when
 * OUT is not NULL, to OUT, ending there. */
static size_t scan(const char *path, char *out, size_t *pops, size_t *nk, size_t *first, size_t *last) {
    size_t pos = strlen(path), start, n, kb = 0;
    *pops = *nk = *first = *last = 0;
    for (;; pos = start - 1) {
        for (start = pos; start > 0 && path[start - 1] != '/'; start--) {}
        n = pos - start;
        if (n == 2 && path[start] == '.' && path[start + 1] == '.') ++*pops;
        else if (n == 0 || (n == 1 && path[start] == '.')) {}
        else if (*pops) --*pops;
        else {
            if (out) {
                if (*nk) out[-(long)(kb + *nk)] = '/';
                memcpy(out - (long)(kb + *nk + n), path + start, n);
            }
            if (!(*nk)++) *last = pos;
            *first = start;
            kb += n;
        }
        if (start == 0) return *nk ? kb + *nk - 1 : 0;
    }
}

static Node *new_node(XProject *p, Node *up, const char *seg, size_t slen, size_t len) {
    Node *n;
    if (!p->nodes || p->nodes->n == NODES) {
        Nodes *m = malloc(sizeof *m);
        if (!m) { oom(p); return NULL; }
        m->next = p->nodes;
        m->n = 0;
        p->nodes = m;
    }
    n = &p->nodes->at[p->nodes->n++];
    p->kept += sizeof *n;
    n->up = up;
    n->seg = seg;
    n->slen = slen;
    n->len = len;
    return n;
}

/* BASE joined with PATH, normalized: BASE itself where PATH adds nothing, else at most two new nodes and a copy of
 * PATH's surviving components where they are not unbroken in it. NULL refusing a PATH absolute, leaving the project
 * directory, or making a path no file system call takes. */
static Node *join(XProject *p, Node *base, const char *path, const char *id) {
    Node *n = base, *v;
    size_t pops, nk, first, last, sl, r, vlen, len;
    const char *seg;
    char *buf;
    if (!path || !*path) return base;
    if (*path == '/') {
        fail(p, "%s has the absolute path %s; only paths inside the project are read", id, path);
        return NULL;
    }
    sl = scan(path, NULL, &pops, &nk, &first, &last);
    for (r = n->slen; pops; pops--) {
        if (n->len - (n->slen - r) == 0) {
            fail(p, "%s's path %s leaves the project directory", id, path);
            return NULL;
        }
        while (r > 0 && n->seg[r - 1] != '/') r--;
        if (r > 0) r--;
        else n = n->up, r = n->slen;
    }
    vlen = n->len - (n->slen - r);
    len = nk ? vlen + (vlen ? 1 : 0) + sl : vlen;
    if (len >= PATH_MAX) {
        fail(p, "%s's path, joined to its groups', is longer than %d bytes", id, PATH_MAX);
        return NULL;
    }
    v = r == n->slen ? n : new_node(p, n->up, n->seg, r, vlen);
    if (!v || !nk) return v;
    if (last - first == sl) seg = path + first;
    else {
        if (!(buf = keep_n(p, malloc(sl + 1), sl + 1))) return NULL;
        buf[sl] = 0;
        scan(path, buf + sl, &pops, &nk, &first, &last);
        seg = buf;
    }
    return new_node(p, v, seg, sl, len);
}

/* Node N's path, then a / and the TL bytes of TAIL where TL is not 0, as a string the caller owns; NULL. */
static char *node_str(const Node *n, const char *tail, size_t tl) {
    size_t pos = n->len + (tl ? (n->len ? 1 : 0) + tl : 0);
    char *s = malloc(pos + 1);
    const Node *m;
    if (!s) return NULL;
    s[pos] = 0;
    if (tl) {
        pos -= tl;
        memcpy(s + pos, tail, tl);
        if (pos) s[--pos] = '/';
    }
    for (m = n; m->up; m = m->up) {
        pos -= m->slen;
        memcpy(s + pos, m->seg, m->slen);
        if (pos) s[--pos] = '/';
    }
    return s;
}

/* The path of object S relative to the project directory, or NULL refused. S and the groups above it up to one
 * resolved, the main group or a SOURCE_ROOT group are collected, then joined from the top down. */
static Node *resolve(XProject *p, Slot *s) {
    const char *tree, *path;
    Node *base = NULL;
    size_t n = 0;
    Slot *c;
    if (!p->chain && !(p->chain = malloc(p->cap * sizeof *p->chain))) { oom(p); return NULL; }
    for (c = s;; c = &p->slots[c->parent]) {
        p->steps++;
        if (c->state == 2) { base = c->node; break; }
        if (c->state == 1) { fail(p, "group %s is its own ancestor: a group cycle", c->id); return NULL; }
        c->state = 1;
        p->chain[n++] = c;
        if (str_of(p, c, "sourceTree", &tree)) return NULL;
        if (eq(c->id, p->main_group) || eq(tree, "SOURCE_ROOT")) { base = &p->top; break; }
        if (!eq(tree, "<group>")) {
            fail(p, "%s has sourceTree %s; only <group> and SOURCE_ROOT are read", c->id, tree ? tree : "(none)");
            return NULL;
        }
        if (c->parent < 0) { fail(p, "%s is relative to its group but belongs to none", c->id); return NULL; }
    }
    while (n--) {
        c = p->chain[n];
        if (str_of(p, c, "path", &path) || !(base = c->node = join(p, base, path, c->id))) return NULL;
        c->state = 2;
    }
    return base;
}

static char *path_append(const char *a, const char *b) {
    size_t al = strlen(a), bl = strlen(b);
    int slash = al && a[al - 1] != '/';
    char *r = malloc(al + (size_t)slash + bl + 1);
    if (!r) return NULL;
    memcpy(r, a, al);
    if (slash) r[al] = '/';
    memcpy(r + al + (size_t)slash, b, bl + 1);
    return r;
}

/* The resolved path of S, checked to exist and to stay inside the project directory physically; NULL refused. */
static const char *existing(XProject *p, Slot *s) {
    Node *n;
    const char *rel;
    char *full, real[PATH_MAX];
    struct stat st;
    size_t rl;
    if (s->rel) return s->rel;   /* checked once: a repeat costs nothing more */
    if (!(n = resolve(p, s)) || !(rel = keep(p, node_str(n, NULL, 0)))) return NULL;
    if (!*rel) { fail(p, "%s resolves to the project directory itself", s->id); return NULL; }
    if (!(full = path_append(p->root, rel))) { oom(p); return NULL; }
    if (lstat(full, &st) != 0) {
        free(full);
        fail(p, "%s resolves to %s, which does not exist", s->id, rel);
        return NULL;
    }
    if (!realpath(full, real)) {
        free(full);
        fail(p, "%s resolves to %s, which cannot be resolved", s->id, rel);
        return NULL;
    }
    free(full);
    rl = strlen(p->root_real);
    if (strncmp(real, p->root_real, rl) != 0 || real[rl] != '/') {
        fail(p, "%s resolves to %s, which leads outside the project directory to %s", s->id, rel, real);
        return NULL;
    }
    return s->rel = rel;
}

/* The resolved path of S, which need not exist: what of it does exists must stay inside the project directory
 * physically, as existing() checks; *GONE 1 when S itself is not there. NULL refused. */
static const char *maybe_existing(XProject *p, Slot *s, int *gone) {
    Node *n;
    const char *rel;
    char *full, real[PATH_MAX], *cut;
    struct stat st;
    size_t rl;
    *gone = 0;
    if (s->rel) return s->rel;
    if (!(n = resolve(p, s)) || !(rel = keep(p, node_str(n, NULL, 0)))) return NULL;
    if (!*rel) { fail(p, "%s resolves to the project directory itself", s->id); return NULL; }
    if (!(full = path_append(p->root, rel))) { oom(p); return NULL; }
    if (lstat(full, &st) == 0) {
        free(full);
        return existing(p, s);
    }
    if (errno != ENOENT) {
        fail(p, "%s resolves to %s, which cannot be read: %s", s->id, rel, strerror(errno));
        free(full);
        return NULL;
    }
    /* The nearest directory above it that is there; the project's own at the last. */
    cut = full + strlen(p->root);
    for (;;) {
        char *slash = strrchr(cut, '/');
        if (!slash) { *cut = 0; break; }
        *slash = 0;
        if (lstat(full, &st) == 0) break;
    }
    if (!realpath(*cut ? full : p->root, real)) {
        free(full);
        fail(p, "%s resolves to %s, which does not exist, and the directory above it cannot be resolved", s->id, rel);
        return NULL;
    }
    free(full);
    rl = strlen(p->root_real);
    if (strncmp(real, p->root_real, rl) != 0 || (real[rl] != '/' && real[rl] != 0)) {
        fail(p, "%s resolves to %s, which does not exist, under %s, outside the project directory", s->id, rel, real);
        return NULL;
    }
    *gone = 1;
    return rel;
}

/* NAME for a file directly in NAME.lproj, else NULL. */
static const char *lproj_of(XProject *p, const char *rel) {
    const char *end = strrchr(rel, '/'), *start;
    size_t n;
    if (!end) return NULL;
    for (start = end; start > rel && start[-1] != '/'; start--) {}
    n = (size_t)(end - start);
    if (n <= 6 || memcmp(end - 6, ".lproj", 6) != 0) return NULL;
    p->out += n - 5;
    return keep(p, dup_n(start, n - 6));
}

/* 1 for a relative path of N bytes of one or more components, none empty, . or .. */
static int plain_rel_n(const char *s, size_t n) {
    const char *c, *e, *end = s + n;
    if (!n || *s == '/') return 0;
    for (c = s;; c = e + 1) {
        size_t k;
        for (e = c; e < end && *e != '/'; e++) {}
        k = (size_t)(e - c);
        if (k == 0 || (k == 1 && c[0] == '.') || (k == 2 && c[0] == '.' && c[1] == '.')) return 0;
        if (e == end) return 1;
    }
}
static int plain_rel(const char *s) { return s && plain_rel_n(s, strlen(s)); }

/* Group G's own part of a spelling: NULL with *GP and *GL, its path less any trailing / (iTerm2's sources/), *GL 0
 * for none; or why no golden pins it. */
static const char *spell_own(const Slot *g, const char **gp, size_t *gl) {
    const char *tree;
    as_str(bp_get(g->obj, "sourceTree"), &tree);
    as_str(bp_get(g->obj, "path"), gp);
    *gl = 0;
    if (!eq(tree, "<group>") && !eq(tree, "SOURCE_ROOT")) return "a group above it has another sourceTree";
    if (*gp && **gp) {
        for (*gl = strlen(*gp); *gl > 1 && (*gp)[*gl - 1] == '/'; --*gl) {}
        if (!plain_rel_n(*gp, *gl)) return "a group above it has a path holding ./, .. or //";
    }
    return NULL;
}

/* The spelling of group G0, and of each group above it up to one spelled, the main group, the top or a group its walk
 * meets again: walked up once, then made from the top down, each from its parent's, a group without a path sharing
 * its parent's node. 0, or -1 out of memory, every group as it was before. */
static int spell_group(XProject *p, Slot *g0) {
    size_t n = 0, j, k, own, gl, total = 0;
    const char *gp, *why;
    Slot *g, *u, *slong;
    if (!p->chain && !(p->chain = malloc(p->cap * sizeof *p->chain))) return oom(p);
    for (g = g0;; g = &p->slots[g->parent]) {
        p->steps++;
        if (g->sk > SK_WALKING) break;
        if (g->sk == SK_WALKING) {   /* a cycle: G and the groups walked after it each meet themselves again */
            for (j = n - 1; p->chain[j] != g; j--) {}
            for (k = j; k < n; k++) {
                spell_own(p->chain[k], &gp, &gl);
                total += gl ? gl + 1 : 0;
            }
            slong = total && total - 1 >= PATH_MAX ? p->chain[n - 1] : NULL;
            for (k = j; k < n; k++) {
                u = p->chain[k];
                u->sk = SK_CYCLE, u->sacc = total, u->sstr = u->id, u->slong = slong;
            }
            n = j;
            break;
        }
        if ((why = spell_own(g, &gp, &gl))) {
            g->sk = SK_WHY, g->sacc = 0, g->sstr = why, g->slong = NULL;
            break;
        }
        own = gl ? gl + 1 : 0;
        if (eq(g->id, p->main_group) || g->parent < 0) {
            Node *top = gl ? new_node(p, &p->top, gp, gl, gl) : &p->top;
            if (!top) goto bad;
            g->sacc = own;
            g->slong = own && own - 1 >= PATH_MAX ? g : NULL;
            if (!eq(g->id, p->main_group)) g->sk = SK_WHY, g->sstr = "its groups do not reach the main group";
            else g->sk = SK_OK, g->snode = top;
            break;
        }
        g->sk = SK_WALKING;
        p->chain[n++] = g;
    }
    for (; n; n--) {
        g = p->chain[n - 1];
        u = &p->slots[g->parent];
        spell_own(g, &gp, &gl);
        if (u->sk == SK_OK)
            g->snode = !gl ? u->snode : new_node(p, u->snode, gp, gl, u->snode->len + (u->snode->len ? 1 : 0) + gl);
        if (u->sk == SK_OK && !g->snode) goto bad;
        g->sacc = (gl ? gl + 1 : 0) + u->sacc;
        g->sk = u->sk;
        g->sstr = u->sstr;
        g->slong = u->slong ? u->slong : gl && g->sacc - 1 >= PATH_MAX ? g : NULL;
    }
    return 0;
bad:
    for (k = 0; k < n; k++)
        if (p->chain[k]->sk == SK_WALKING) p->chain[k]->sk = 0;
    return -1;
}

/* The path of S as mulle-xcode-to-cmake spells it, which its goldens show is not resolve()'s: a SOURCE_ROOT file's
 * path verbatim (./, .. and // kept: mulle-source-root-files); else the paths of its groups up to and including the
 * main group joined with /, a group without a path adding nothing, a group path's trailing / dropped
 * (iterm2-3.2.9's sources/), and a SOURCE_ROOT group counting as <group>
 * (mulle-source-root-group-inside-group, where inputs and mulle disagree). NULL with *why for a spelling no golden
 * pins: a ./, .. or // inside a group's path or a <group> file's, a group above S of another sourceTree, a chain that
 * does not reach the main group, a non-empty projectDirPath, a spelling longer than PATH_MAX (naming the first group,
 * from the top down, whose own is, as join() does). NULL refused for a group above S that is its own ancestor. Which
 * why, from S up: the first group that has one, or where the spelling first outgrows PATH_MAX. */
static const char *spelling(XProject *p, const Slot *s, const char **why) {
    const char *tree, *path;
    Slot *g0;
    size_t l;
    *why = NULL;
    if (p->dirpath_set) { *why = "the project's projectDirPath is not empty"; return NULL; }
    as_str(bp_get(s->obj, "sourceTree"), &tree);
    as_str(bp_get(s->obj, "path"), &path);
    if (eq(tree, "SOURCE_ROOT") && path && *path && *path != '/') return path;
    if (eq(s->id, p->main_group) || !eq(tree, "<group>")) { *why = "its sourceTree"; return NULL; }
    if (!plain_rel(path)) { *why = "its path holds ./, .. or // (or none), inside a group"; return NULL; }
    if (s->parent < 0) { *why = "its groups do not reach the main group"; return NULL; }
    g0 = &p->slots[s->parent];
    if (g0->sk <= SK_WALKING && spell_group(p, g0)) return NULL;
    l = strlen(path);
    if (g0->sacc && l + g0->sacc >= PATH_MAX) {
        if (!g0->slong) *why = "its path, joined to its groups', is longer than PATH_MAX";
        else {
            size_t n = strlen(g0->slong->id) + 64;
            char *w = malloc(n);
            if (w) snprintf(w, n, "group %s's path, joined to its groups', is longer than PATH_MAX", g0->slong->id);
            p->out += n;
            *why = keep(p, w);
        }
        return NULL;
    }
    if (g0->sk == SK_WHY) { *why = g0->sstr; return NULL; }
    if (g0->sk == SK_CYCLE) { fail(p, "group %s is its own ancestor: a group cycle", g0->sstr); return NULL; }
    if (!g0->snode->len) return path;
    p->out += g0->snode->len + 1 + l + 1;
    return keep(p, node_str(g0->snode, path, l));
}

size_t xp_output_cap(void) {
    const char *v = getenv("DRYDOCK_XCODE_OUTPUT_CAP");
    char *end;
    unsigned long n;
    if (!v || !*v) return OUTPUT_MAX;
    n = strtoul(v, &end, 10);
    return *end || n == 0 || n > OUTPUT_MAX ? OUTPUT_MAX : (size_t)n;
}

/* Refuses, naming T, once the entries hold more than the output cap: the work stops at the crossing. */
static int capped(XProject *p, const XTarget *t) {
    if (p->out <= xp_output_cap()) return 0;
    return fail(p, "target %s: its entries would make more than %lu bytes of output", t->name,
                (unsigned long)xp_output_cap());
}

static int add(XProject *p, XTarget *t, size_t *cap, XPhase ph, XKind k, const char *path, const char *type,
               const char *vis, const char *variant, const char *ref) {
    XEntry *e;
    p->out += sizeof *e;
    if (capped(p, t)) return -1;
    if (t->n == *cap) {
        size_t c = *cap ? *cap * 2 : 16;
        XEntry *m = realloc(t->entries, c * sizeof *m);
        if (!m) return oom(p);
        t->entries = m;
        *cap = c;
    }
    e = &t->entries[t->n++];
    e->phase = ph;
    e->kind = k;
    e->path = path;
    e->type = type;
    e->visibility = vis;
    e->variant = variant;
    e->ref_id = ref;
    e->phase_no = t->nphases - 1;
    e->spelled = k == XK_PRODUCT ? path : NULL;
    e->spelled_why = NULL;
    e->file_type = e->file_type_why = e->compiler_flags = e->compiler_flags_why = NULL;
    return 0;
}

static int add_existing(XProject *p, XTarget *t, size_t *cap, XPhase ph, XKind k, Slot *s, const char *type,
                        const char *vis) {
    const char *rel = existing(p, s), *variant = NULL;
    if (!rel) return -1;
    if (k == XK_VARIANT && !(variant = lproj_of(p, rel)) && p->failed) return -1;
    if (add(p, t, cap, ph, k, rel, type, vis, variant, s->id)) return -1;
    t->entries[t->n - 1].spelled = spelling(p, s, &t->entries[t->n - 1].spelled_why);
    return p->failed || capped(p, t) ? -1 : 0;
}

/* "public", "private" or "project", from build file BF's ATTRIBUTES (checked to be a list of strings at open).
 * (Public, Private) is private, as mulle-header-visibility's golden has it; Private before Public no golden pins. */
static const char *visibility(XProject *p, const Slot *bf) {
    const BpNode *settings = bp_get(bf->obj, "settings"), *attrs = settings ? bp_get(settings, "ATTRIBUTES") : NULL;
    size_t i;
    int pub = 0, priv = 0;
    for (i = 0; i < count(attrs); i++) {
        if (eq(at(attrs, i), "Public")) {
            if (priv) { fail(p, "build file %s's ATTRIBUTES list Private before Public", bf->id); return NULL; }
            pub = 1;
        }
        priv |= eq(at(attrs, i), "Private");
    }
    return priv ? "private" : pub ? "public" : "project";
}

static int phase_file(XProject *p, XTarget *t, size_t *cap, XPhase ph, const char *phname, const Slot *bf,
                      const char *ref) {
    Slot *o = object(p, ref);
    const char *type, *tree, *path;
    if (!o) return -1;
    if (str_of(p, o, "explicitFileType", &type)) return -1;
    if (!type && str_of(p, o, "lastKnownFileType", &type)) return -1;
    if (ph == XP_SOURCES) {
        if (eq(o->isa, "XCVersionGroup")) return add_existing(p, t, cap, ph, XK_MODEL, o, NULL, NULL);
        if (eq(o->isa, "PBXFileReference") && IN(type, kCodeTypes))
            return add_existing(p, t, cap, ph, XK_SOURCE, o, NULL, NULL);
        if (eq(o->isa, "PBXFileReference") && IN(type, kNotCompiledTypes))
            return add_existing(p, t, cap, ph, XK_NOT_COMPILED, o, type, NULL);
    } else if (ph == XP_HEADERS) {
        if (eq(o->isa, "PBXFileReference") && eq(type, "sourcecode.c.h")) {
            const char *vis = visibility(p, bf);
            return vis ? add_existing(p, t, cap, ph, XK_HEADER, o, NULL, vis) : -1;
        }
    } else {
        if (str_of(p, o, "sourceTree", &tree)) return -1;
        if (eq(o->isa, "PBXFileReference") && eq(tree, "BUILT_PRODUCTS_DIR")) {
            if (str_of(p, o, "path", &path)) return -1;
            if (!o->product || !path || !*path || strchr(path, '/'))
                return fail(p, "%s is a built-products reference that is no target's product", ref);
            return add(p, t, cap, ph, XK_PRODUCT, path, NULL, NULL, NULL, o->id);
        }
        if (eq(o->isa, "PBXFileReference")) return add_existing(p, t, cap, ph, XK_FILE, o, NULL, NULL);
        if (eq(o->isa, "XCVersionGroup")) return add_existing(p, t, cap, ph, XK_MODEL, o, NULL, NULL);
        if (eq(o->isa, "PBXVariantGroup")) {
            const BpNode *kids = bp_get(o->obj, "children");
            size_t i;
            for (i = 0; i < count(kids); i++) {
                Slot *c = object(p, at(kids, i));
                if (!c) return -1;
                if (!eq(c->isa, "PBXFileReference"))
                    return fail(p, "variant group %s holds %s, a %s", ref, c->id, c->isa);
                if (add_existing(p, t, cap, ph, XK_VARIANT, c, NULL, NULL)) return -1;
            }
            return 0;
        }
    }
    return fail(p, "the %s phase holds %s, a %s of type %s, which this does not read", phname, ref, o->isa,
                type ? type : "(null)");
}

/* The entries from N0 on, which build file BF gave: each one's file type, and BF's COMPILER_FLAGS. Neither is
 * refused here, as inputs and export read neither: describe refuses what it cannot read. */
static void file_facts(XProject *p, XTarget *t, size_t n0, const Slot *bf) {
    const BpNode *settings = bp_get(bf->obj, "settings");
    const char *flags = NULL, *why = NULL;
    if (settings && as_str(bp_get(settings, "COMPILER_FLAGS"), &flags) < 0)
        why = "COMPILER_FLAGS that are not a string, or hold a NUL";
    for (; n0 < t->n; n0++) {
        XEntry *e = &t->entries[n0];
        long k = lookup(p, e->ref_id);
        const char *type = NULL;
        int rc = k >= 0 ? as_str(bp_get(p->slots[k].obj, "explicitFileType"), &type) : 0;
        if (k >= 0 && rc == 0) as_str(bp_get(p->slots[k].obj, "lastKnownFileType"), &type);
        e->file_type = type;
        e->file_type_why = rc < 0 ? "an explicitFileType that is not a string, or holds a NUL" : NULL;
        e->compiler_flags = flags;
        e->compiler_flags_why = why;
    }
}

static int walk_target(XProject *p, const Slot *ts, XTarget *t) {
    const BpNode *phases = bp_get(ts->obj, "buildPhases");
    size_t i, j, cap = 0, n0;
    if (str_list(p, phases, ts->id, "buildPhases")) return -1;
    for (i = 0; i < count(phases); i++) {
        Slot *ph = object(p, at(phases, i));
        const BpNode *files;
        XPhase kind;
        const char *name;
        if (!ph) return -1;
        if (eq(ph->isa, "PBXSourcesBuildPhase")) kind = XP_SOURCES, name = "sources";
        else if (eq(ph->isa, "PBXHeadersBuildPhase")) kind = XP_HEADERS, name = "headers";
        else if (eq(ph->isa, "PBXResourcesBuildPhase")) kind = XP_RESOURCES, name = "resources";
        else if (IN(ph->isa, kIgnoredPhases)) continue;
        else return fail(p, "target %s has a %s (%s), which this does not read", t->name, ph->isa, ph->id);
        if (!(t->nphases & (t->nphases - 1))) {   /* 0 or a power of two: full */
            XPhase *m = realloc(t->phases, (t->nphases ? 2 * t->nphases : 1) * sizeof *m);
            if (!m) return oom(p);
            t->phases = m;
        }
        t->phases[t->nphases++] = kind;
        files = bp_get(ph->obj, "files");
        if (str_list(p, files, ph->id, "files")) return -1;
        for (j = 0; j < count(files); j++) {
            Slot *bf = object(p, at(files, j));
            const char *ref;
            if (!bf) return -1;
            if (!eq(bf->isa, "PBXBuildFile"))
                return fail(p, "phase %s lists %s, a %s, not a PBXBuildFile", ph->id, bf->id, bf->isa);
            if (as_str(bp_get(bf->obj, "fileRef"), &ref) != 1) return fail(p, "build file %s names no file", bf->id);
            n0 = t->n;
            if (phase_file(p, t, &cap, kind, name, bf, ref)) return -1;
            file_facts(p, t, n0, bf);
        }
    }
    return 0;
}

static uint8_t *read_all(XProject *p, const char *path, size_t *outn) {
    FILE *f = fopen(path, "rb");
    uint8_t *buf = NULL, *more;
    size_t n = 0, cap = 1 << 16;
    if (!f) { fail(p, "%s: cannot read: %s", path, strerror(errno)); return NULL; }
    for (;;) {
        if (!(more = realloc(buf, cap))) { oom(p); goto bad; }
        buf = more;
        n += fread(buf + n, 1, cap - n, f);
        if (n < cap) break;
        if (cap >= PBXPROJ_MAX) { fail(p, "%s: larger than %lu bytes", path, (unsigned long)PBXPROJ_MAX); goto bad; }
        cap *= 2;
    }
    if (ferror(f)) { fail(p, "%s: cannot read: %s", path, strerror(errno)); goto bad; }
    fclose(f);
    *outn = n;
    return buf;
bad:
    free(buf);
    fclose(f);
    return NULL;
}

/* The directory holding the .xcodeproj, as Foundation's stringByDeletingLastPathComponent gives it. */
static char *parent_dir(const char *path) {
    size_t n = strlen(path);
    while (n > 1 && path[n - 1] == '/') n--;
    while (n > 0 && path[n - 1] != '/') n--;
    while (n > 1 && path[n - 1] == '/') n--;
    return n ? dup_n(path, n) : dup_n("/", 1);
}

/* Indexes every object, refusing one that is not a dictionary with a known isa, and a build file with settings
 * other than a dictionary, or ATTRIBUTES other than a list of strings. */
static int index_objects(XProject *p, const BpNode *objects) {
    size_t n = bp_count(objects), i, k;
    for (p->cap = 16; p->cap < 2 * n + 1; p->cap *= 2) {}
    if (!(p->slots = calloc(p->cap, sizeof *p->slots))) return oom(p);
    for (i = 0; i < n; i++) {
        const char *id, *isa;
        const BpNode *o = bp_value_at(objects, i);
        Slot *s;
        as_str(bp_key_at(objects, i), &id);
        if (!id) return fail(p, "an object's id holds NUL");
        if (bp_type(o) != BP_DICT) return fail(p, "object %s is not a dictionary", id);
        if (as_str(bp_get(o, "isa"), &isa) != 1) return fail(p, "object %s has no isa", id);
        if (!IN(isa, kKnownIsa)) return fail(p, "object %s is a %s, which drydock does not read", id, isa);
        for (k = hash(id) & (p->cap - 1); p->slots[k].id; k = (k + 1) & (p->cap - 1)) {}
        s = &p->slots[k];
        s->id = id;
        s->obj = o;
        s->isa = isa;
        s->parent = -1;
        if (eq(isa, "PBXBuildFile")) {
            const BpNode *settings = bp_get(o, "settings");
            if (settings && bp_type(settings) != BP_DICT)
                return fail(p, "build file %s has settings that are not a dictionary", id);
            if (settings && str_list(p, bp_get(settings, "ATTRIBUTES"), id, "ATTRIBUTES")) return -1;
        }
    }
    return 0;
}

/* Each group's children: every one defined, and in one group only. */
static int index_parents(XProject *p, const BpNode *objects) {
    size_t i, j;
    for (i = 0; i < bp_count(objects); i++) {
        const char *id;
        long gi;
        const BpNode *kids;
        as_str(bp_key_at(objects, i), &id);
        gi = lookup(p, id);
        if (!is_group(p->slots[gi].isa)) continue;
        kids = bp_get(p->slots[gi].obj, "children");
        if (str_list(p, kids, id, "children")) return -1;
        for (j = 0; j < count(kids); j++) {
            long c = lookup(p, at(kids, j));
            if (c < 0) return fail(p, "group %s lists %s, which the project does not define", id, at(kids, j));
            if (p->slots[c].parent >= 0 && p->slots[c].parent != gi)
                return fail(p, "%s belongs to two groups, %s and %s", at(kids, j), p->slots[p->slots[c].parent].id, id);
            p->slots[c].parent = gi;
        }
    }
    return 0;
}

static int open_project(XProject *p, const char *xcodeproj, const char *const *names, size_t nnames, int flags) {
    char *file, real[PATH_MAX];
    uint8_t *buf;
    size_t n, i, j;
    const BpNode *objects, *targets;
    const char *root_id, *dirpath;
    char *dir;
    Node *dn;
    Slot *proj;
    int rc;
    if (!(file = keep(p, path_append(xcodeproj, "project.pbxproj")))) return -1;
    if (!(p->xcodeproj = keep(p, dup_n(xcodeproj, strlen(xcodeproj))))) return -1;
    if (!(buf = read_all(p, file, &n))) return -1;
    rc = ap_read(buf, n, &p->plist, p->why, p->whysz);
    free(buf);
    if (rc) {
        char inner[512];
        snprintf(inner, sizeof inner, "%s", p->why);
        return fail(p, "%s: %s", file, inner);
    }
    if (bp_type(p->plist) != BP_DICT) return fail(p, "%s has no readable project", file);
    objects = bp_get(p->plist, "objects");
    if (!objects || bp_type(objects) != BP_DICT) return fail(p, "the project has no objects");
    if (index_objects(p, objects)) return -1;
    if (as_str(bp_get(p->plist, "rootObject"), &root_id) != 1) return fail(p, "the project has no rootObject");
    if (!(proj = object(p, root_id))) return -1;
    if (!eq(proj->isa, "PBXProject")) return fail(p, "the root object is a %s, not a PBXProject", proj->isa);
    if (str_of(p, proj, "projectDirPath", &dirpath)) return -1;
    p->top.seg = "";
    if (!(dn = join(p, &p->top, dirpath, "projectDirPath"))) return -1;
    if (!(dir = node_str(dn, NULL, 0))) return oom(p);
    p->dirpath_set = dirpath && *dirpath;
    if ((p->root = parent_dir(xcodeproj)) && *dir) {
        char *r = path_append(p->root, dir);
        free(p->root);
        p->root = r;
    }
    free(dir);
    if (!p->root) return oom(p);
    if (!realpath(p->root, real)) return fail(p, "the project directory %s cannot be resolved", p->root);
    if (!(p->root_real = dup_n(real, strlen(real)))) return oom(p);
    if (str_of(p, proj, "mainGroup", &p->main_group)) return -1;
    targets = bp_get(proj->obj, "targets");
    if (str_list(p, targets, proj->id, "targets")) return -1;
    for (i = 0; i < count(targets); i++) {
        Slot *t = object(p, at(targets, i));
        const char *pr;
        if (!t) return -1;
        if (str_of(p, t, "productReference", &pr)) return -1;
        if (pr) {
            Slot *ps = object(p, pr);
            if (!ps) return -1;
            ps->product = 1;
        }
    }
    if (index_parents(p, objects)) return -1;
    p->root_id = root_id;
    if (!(p->targets = calloc(nnames ? nnames : 1, sizeof *p->targets))) return oom(p);
    if (!(p->tids = calloc(nnames ? nnames : 1, sizeof *p->tids))) return oom(p);
    for (i = 0; i < nnames; i++) {
        const Slot *found = NULL;
        for (j = 0; j < i; j++)
            if (strcmp(names[i], names[j]) == 0) return fail(p, "target %s is named twice", names[i]);
        for (j = 0; j < count(targets); j++) {
            Slot *t = object(p, at(targets, j));
            const char *tn;
            if (str_of(p, t, "name", &tn)) return -1;
            if (eq(tn, names[i])) {
                if (!eq(t->isa, "PBXNativeTarget"))
                    return fail(p, "target %s is a %s, not a PBXNativeTarget", names[i], t->isa);
                if (!found || !(flags & XP_FIRST_TARGET)) found = t;
            }
        }
        if (!found) return fail(p, "the project has no target %s", names[i]);
        if (!(p->targets[i].name = keep(p, dup_n(names[i], strlen(names[i]))))) return -1;
        p->ntargets = i + 1;
        p->tids[i] = found->id;
        if (walk_target(p, found, &p->targets[i])) return -1;
    }
    return 0;
}

int xp_open(const char *xcodeproj, const char *const *targets, size_t ntargets, XProject **out, char *why,
            size_t whysz) {
    return xp_open_flags(xcodeproj, targets, ntargets, 0, out, why, whysz);
}

int xp_open_flags(const char *xcodeproj, const char *const *targets, size_t ntargets, int flags, XProject **out,
                  char *why, size_t whysz) {
    XProject *p = calloc(1, sizeof *p);
    *out = NULL;
    if (!p) { snprintf(why, whysz, "out of memory"); return 1; }
    p->why = why;
    p->whysz = whysz;
    if (open_project(p, xcodeproj, targets, ntargets, flags) || p->failed) {
        p->failed = 1;
        xp_close(p);
        return 1;
    }
    p->why = NULL;
    *out = p;
    return 0;
}

size_t xp_count(const XProject *p) { return p->ntargets; }

const XTarget *xp_target(const XProject *p, size_t i) { return i < p->ntargets ? &p->targets[i] : NULL; }

const BpNode *xp_object(const XProject *p, const char *id) {
    long i = lookup(p, id);
    return i < 0 ? NULL : p->slots[i].obj;
}

const char *xp_root_id(const XProject *p) { return p->root_id; }

size_t xp_nslots(const XProject *p) { return p->cap; }

const char *xp_slot_id(const XProject *p, size_t i) { return i < p->cap ? p->slots[i].id : NULL; }

const char *xp_target_id(const XProject *p, size_t i) { return i < p->ntargets ? p->tids[i] : NULL; }

const char *xp_dir(const XProject *p) { return p->root_real; }

const char *xp_path(const XProject *p) { return p->xcodeproj; }

int xp_ref_path(const XProject *cp, const char *id, const char **rel, char *why, size_t whysz) {
    XProject *p = (XProject *)cp;   /* existing() caches what it resolves; what the project says does not change */
    long i = lookup(p, id);
    *rel = NULL;
    if (i < 0) {
        snprintf(why, whysz, "the project names object %s, which it does not define", id ? id : "(none)");
        return 1;
    }
    if (!eq(p->slots[i].isa, "PBXFileReference")) {
        snprintf(why, whysz, "%s is a %s, not a file reference", id, p->slots[i].isa);
        return 1;
    }
    p->why = why;
    p->whysz = whysz;
    p->failed = 0;
    *rel = existing(p, &p->slots[i]);
    p->why = NULL;
    if (!*rel || p->failed) {
        *rel = NULL;
        p->failed = 0;
        return 1;
    }
    return 0;
}

int xp_ref_path_gone(const XProject *cp, const char *id, const char **rel, int *gone, char *why, size_t whysz) {
    XProject *p = (XProject *)cp;
    long i = lookup(p, id);
    *rel = NULL;
    *gone = 0;
    if (i < 0) {
        snprintf(why, whysz, "the project names object %s, which it does not define", id ? id : "(none)");
        return 1;
    }
    if (!eq(p->slots[i].isa, "PBXFileReference")) {
        snprintf(why, whysz, "%s is a %s, not a file reference", id, p->slots[i].isa);
        return 1;
    }
    p->why = why;
    p->whysz = whysz;
    p->failed = 0;
    *rel = maybe_existing(p, &p->slots[i], gone);
    p->why = NULL;
    if (!*rel || p->failed) {
        *rel = NULL;
        p->failed = 0;
        return 1;
    }
    return 0;
}

void xp_close(XProject *p) {
    size_t i;
    if (!p) return;
    if (getenv("DRYDOCK_XCODE_STATS") && strcmp(getenv("DRYDOCK_XCODE_STATS"), "1") == 0)
        fprintf(stderr, "drydock-xcode: stats: kept %lu bytes, walked %lu group steps\n"
                "drydock-xcode: stats: entries hold %lu bytes\n", (unsigned long)p->kept, (unsigned long)p->steps,
                (unsigned long)p->out);
    for (i = 0; i < p->ntargets; i++) free(p->targets[i].entries), free(p->targets[i].phases);
    free(p->targets);
    free(p->tids);
    for (i = 0; i < p->nstrs; i++) free(p->strs[i]);
    free(p->strs);
    free(p->slots);
    free(p->chain);
    while (p->nodes) {
        Nodes *m = p->nodes->next;
        free(p->nodes);
        p->nodes = m;
    }
    free(p->root);
    free(p->root_real);
    bp_free(p->plist);
    free(p);
}
