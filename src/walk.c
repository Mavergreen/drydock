#include <CommonCrypto/CommonDigest.h>
#include <dirent.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "arch_names.h"
#include "archive.h"
#include "rewrite.h"
#include "fat.h"
#include "utf8proc.h"
#include "walk.h"
#include "walk_int.h"

const mw_limits MW_DEFAULT_LIMITS = { 8, 1000000u, 4ull << 30, 64ull << 30, 1000 };

const char *mw_kind_name(mw_kind k) {
    static const char *const names[] = { "dir", "link", "macho", "fat", "slice", "ar", "zip", "asar", "opaque" };
    return (unsigned)k <= MW_OPAQUE ? names[k] : "unknown";
}

static uint32_t be32(const uint8_t *p) {
    return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
}

static mw_kind sniff(const uint8_t *p, size_t n) {
    if (n >= 8 && memcmp(p, "!<arch>\n", 8) == 0) return MW_AR;
    if (n < 4) return MW_OPAQUE;
    uint32_t m = be32(p);
    if (m == 0xcafebabfu || m == 0xbfbafecau) return MW_FAT;
    /* A Java class file shares FAT_MAGIC; its version word is at least 45. */
    if (n >= 8 && m == 0xcafebabeu && be32(p + 4) < 45) return MW_FAT;
    if (n >= 8 && m == 0xbebafecau && (p[4] | p[5] << 8 | p[6] << 16 | (uint32_t)p[7] << 24) < 45) return MW_FAT;
    if (m == 0xfeedfaceu || m == 0xcefaedfeu || m == 0xfeedfacfu || m == 0xcffaedfeu) return MW_MACHO;
    if (mwi_is_asar(p, n)) return MW_ASAR;
    return mwi_is_zip(p, n) ? MW_ZIP : MW_OPAQUE;
}

static void digest_bytes(const uint8_t *p, size_t n, unsigned char out[32]) {
    CC_SHA256_CTX c;
    CC_SHA256_Init(&c);
    while (n) {
        CC_LONG k = n > (1u << 30) ? (1u << 30) : (CC_LONG)n;
        CC_SHA256_Update(&c, p, k);
        p += k;
        n -= k;
    }
    CC_SHA256_Final(out, &c);
}

/* Compare the address's path below the input with a converted bundle path.
 * A single ! crosses an archive; !! spells a literal ! in a name. */
static int same_bundle_path(const walker *w, const char *address, const char *path) {
    size_t root = strlen(w->root_addr);
    if (strncmp(address, w->root_addr, root) || address[root] != '/') return 0;
    const char *s = address + root + 1;
    for (; *s && *path; path++) {
        char c;
        if (*s == '!') {
            c = s[1] == '!' ? '!' : '/';
            s += s[1] == '!' ? 2 : 1;
        } else c = *s++;
        if (c != *path) return 0;
    }
    return !*s && !*path;
}

static char *bundle_path_of(const walker *w, const char *address) {
    size_t root = strlen(w->root_addr);
    if (strncmp(address, w->root_addr, root) || address[root] != '/') return NULL;
    const char *s = address + root + 1;
    char *out = malloc(strlen(s) + 1);
    if (!out) return NULL;
    char *d = out;
    while (*s) {
        if (*s == '!') {
            *d++ = s[1] == '!' ? '!' : '/';
            s += s[1] == '!' ? 2 : 1;
        } else *d++ = *s++;
    }
    *d = 0;
    return out;
}

/* The physical twin of a listed unpacked ASAR entry is X.unpacked/PATH.
 * Construct that path from its archive separator, even when X has no .asar suffix. */
static char *unpacked_alias(const walker *w, const char *address) {
    size_t root = strlen(w->root_addr);
    if (strncmp(address, w->root_addr, root) || address[root] != '/') return NULL;
    const char *s = address + root + 1;
    char *path = malloc(strlen(s) + 10);
    if (!path) return NULL;
    size_t at = 0, sep = SIZE_MAX;
    while (*s) {
        if (*s == '!' && s[1] != '!') { sep = at; path[at++] = '/'; s++; }
        else if (*s == '!') { path[at++] = '!'; s += 2; }
        else path[at++] = *s++;
    }
    if (sep == SIZE_MAX) { free(path); return NULL; }
    memmove(path + sep + 9, path + sep, at - sep);
    memcpy(path + sep, ".unpacked", 9);
    path[at + 9] = 0;
    return path;
}

/* Substitute bytes before kind, digest, and children are decided. The original
 * input is only read; the caller supplies the replacement's own file. */
static int mwi_replace(walker *w, mw_member *m, const uint8_t **p, size_t *n,
                       uint8_t **owned, const char **problem, int *mode, int physical) {
    for (size_t i = 0; i < w->nreplace; i++) {
        mw_replacement *r = &w->replace[i];
        int primary = !strcmp(m->address, r->address) || same_bundle_path(w, m->address, r->address);
        int alias = physical && !primary && w->replace_alias[i] && same_bundle_path(w, m->address, w->replace_alias[i]);
        if (physical && !primary && !alias && w->replace_alias[i] && r->alias_equal) {
            char *actual = bundle_path_of(w, m->address);
            if (!actual) return MW_NOMEM;
            alias = r->alias_equal(actual, w->replace_alias[i], r->alias_ctx);
            free(actual);
            if (alias < 0) return MW_NOMEM;
        }
        if (!primary && !alias) continue;
        int missing = m->unpacked && *problem && !strcmp(*problem, "unpacked file missing");
        /* With no original bytes, only Node's native-addon suffix establishes that this entry was intended as code. */
        size_t alen = strlen(m->address);
        if (missing && (alen < 5 || strcmp(m->address + alen - 5, ".node"))) return 0;
        mw_kind old = *p ? sniff(*p, *n) : MW_OPAQUE;
        if (!missing && (old != MW_MACHO && old != MW_FAT)) return 0;
        int fd = open(r->file, O_RDONLY | O_NONBLOCK);
        struct stat st;
        if (fd < 0 || fstat(fd, &st) || !S_ISREG(st.st_mode) || st.st_size < 0) {
            if (fd >= 0) close(fd);
            return MW_UNREADABLE;
        }
        uint64_t size = (uint64_t)st.st_size;
        if (size > w->lim->max_member_bytes || w->bytes > w->lim->max_total_bytes ||
            size > w->lim->max_total_bytes - w->bytes) {
            close(fd);
            return MW_UNREADABLE;
        }
        uint8_t *buf = NULL;
        size_t len = 0;
        int rc = mwi_read_all(fd, size, &buf, &len);
        close(fd);
        if (rc) return rc;
        mw_kind kind = sniff(buf, len);
        if (kind != MW_MACHO && kind != MW_FAT) { free(buf); return MW_UNREADABLE; }
        if (primary) {
            r->original_present = !missing && *p != NULL;
            if (r->original_present) digest_bytes(*p, *n, r->original_sha256);
            digest_bytes(buf, len, r->replacement_sha256);
        }
        if (primary && m->unpacked && !w->replace_alias[i]) {
            w->replace_alias[i] = unpacked_alias(w, m->address);
            if (!w->replace_alias[i]) { free(buf); return MW_NOMEM; }
        }
        w->bytes += len;
        free(*owned);
        *owned = buf;
        *p = buf;
        *n = len;
        *problem = NULL;
        *mode = MWI_MODE(st.st_mode);
        m->mode = *mode;
        if (primary) r->used++;
        if (alias) r->alias_used++;
        return 0;
    }
    return 0;
}

int mwi_emit(walker *w, mw_member *m) {
    if (w->done) return 0;
    if (++w->members > w->lim->max_members) {
        m->problem = "too many members in the input";
        w->done = 1;
    }
    memset(m->sha256, 0, sizeof m->sha256);
    if (m->data) {
        CC_SHA256_CTX c;
        const uint8_t *p = m->data;
        uint64_t left = m->size;
        CC_SHA256_Init(&c);
        while (left) {
            CC_LONG k = left > (1u << 30) ? (1u << 30) : (CC_LONG)left;
            CC_SHA256_Update(&c, p, k);
            p += k;
            left -= k;
        }
        CC_SHA256_Final(m->sha256, &c);
    }
    return w->visit(m, w->ctx);
}

char *mwi_addr_join(const char *parent, const char *sep, const char *name) {
    size_t pl = strlen(parent), sl = strlen(sep), extra = 0;
    for (const char *s = name; *s; s++) extra += *s == '!' ? 2 : 1;
    char *out = malloc(pl + sl + extra + 1), *o;
    if (!out) return NULL;
    memcpy(out, parent, pl);
    memcpy(out + pl, sep, sl);
    o = out + pl + sl;
    for (const char *s = name; *s; s++) {
        *o++ = *s;
        if (*s == '!') *o++ = '!';
    }
    *o = '\0';
    return out;
}

/* The NFC form of raw[0..len), or a copy of raw up to any NUL with *problem
 * set when it is not UTF-8. NULL only when out of memory. */
char *mwi_nfc_name(const char *raw, size_t len, const char **problem) {
    size_t z = strnlen(raw, len);
    char *copy = malloc(z + 1);
    if (!copy) return NULL;
    memcpy(copy, raw, z);
    copy[z] = '\0';
    if (z < len) { *problem = "name contains a NUL"; return copy; }
    char *n = (char *)utf8proc_NFC((const utf8proc_uint8_t *)copy);
    if (!n) { *problem = "name is not UTF-8"; return copy; }
    free(copy);
    return n;
}

static int child_cmp(const void *a, const void *b) {
    const mw_child *x = a, *y = b;
    int c = strcmp(x->name, y->name);
    if (!c && x->raw && y->raw) c = strcmp(x->raw, y->raw);
    return c ? c : (x->order > y->order) - (x->order < y->order);
}

static mw_member member_at(const char *address) {
    mw_member m;
    memset(&m, 0, sizeof m);
    m.address = address;
    m.mode = -1;
    return m;
}

/* A NUL-terminated copy of p[0..n). */
static char *dupn(const char *p, size_t n) {
    char *s = malloc(n + 1);
    if (s) { memcpy(s, p, n); s[n] = '\0'; }
    return s;
}

void mwi_last_component(const char **s, size_t *n) {
    while (*n && (*s)[*n - 1] == '/') --*n;
    size_t i = *n;
    while (i && (*s)[i - 1] != '/') i--;
    *s += i;
    *n -= i;
}

/* A raw_name of s[0..n) in *out: NULL there when it holds a NUL. 0 or MW_NOMEM. */
static int raw_name_of(const char *s, size_t n, char **out) {
    *out = NULL;
    if (memchr(s, '\0', n)) return 0;
    return (*out = dupn(s, n)) ? 0 : MW_NOMEM;
}

/* Sorts kids by name, gives later same-named and empty-named ones their
 * problem, and visits each; frees every name. */
int mwi_walk_children(walker *w, const char *parent, mw_child *kids, size_t k, unsigned depth) {
    int rc = 0;
    qsort(kids, k, sizeof *kids, child_cmp);
    for (size_t i = 0; i < k; i++) {
        if (!kids[i].problem && !kids[i].name[0]) kids[i].problem = "empty name";
        if (!kids[i].problem && i > 0 && strcmp(kids[i].name, kids[i - 1].name) == 0) kids[i].problem = "duplicate name";
    }
    for (size_t i = 0; i < k && rc == 0 && !w->done; i++) {
        char *a = mwi_addr_join(parent, "!", kids[i].name);
        if (!a) { rc = MW_NOMEM; break; }
        const uint8_t *p = kids[i].p;
        size_t n = kids[i].n;
        uint8_t *owned = NULL;
        char *raw_name = NULL;
        const char *problem = kids[i].problem;
        if (!problem && !kids[i].is_dir && !kids[i].is_link && kids[i].load)
            rc = kids[i].load(w, kids[i].arg, &p, &n, &owned, &problem, &kids[i].mode);
        if (rc == 0) rc = raw_name_of(kids[i].spelled ? kids[i].spelled : "", kids[i].spelled_len, &raw_name);
        mw_member m = member_at(a);
        m.mode = kids[i].mode;
        m.unpacked = kids[i].unpacked;
        m.asar_offset = kids[i].asar_offset;
        m.asar_data_start = kids[i].asar_data_start;
        m.asar_declared_size = kids[i].asar_declared_size;
        m.raw_name = raw_name;
        if (rc == 0 && !kids[i].is_slice && !kids[i].is_dir && !kids[i].is_link)
            rc = mwi_replace(w, &m, &p, &n, &owned, &problem, &kids[i].mode, 0);
        if (rc == 0 && (kids[i].is_slice || kids[i].is_dir || kids[i].is_link || problem)) {
            int none = kids[i].is_dir || kids[i].is_link;
            m.kind = kids[i].is_slice ? MW_SLICE : kids[i].is_dir ? MW_DIR : kids[i].is_link ? MW_LINK : p ? sniff(p, n) : MW_OPAQUE;
            m.size = none ? 0 : n;
            m.data = none ? NULL : p;
            m.link_target = kids[i].is_link ? kids[i].link_target : NULL;
            m.link_hops = m.link_target ? 1 : 0;   /* a container's link names its own target, one link away */
            m.link_text = kids[i].is_link ? kids[i].link_text : NULL;
            m.problem = problem;
            rc = mwi_emit(w, &m);
        } else if (rc == 0) {
            rc = mwi_walk_bytes(w, &m, p, n, depth);
        }
        free(raw_name);
        free(owned);
        free(a);
    }
    for (size_t i = 0; i < k; i++) free(kids[i].name);
    return rc;
}

static int open_fat(walker *w, const char *addr, const uint8_t *p, size_t n, unsigned depth, mw_member *m) {
    mfat_arch64 *archs = NULL;
    uint32_t na = 0;
    int r = mfat_parse_any(p, n, &archs, &na);
    if (r == MFAT_IO_ERROR) return MW_NOMEM;
    if (r != 0) { m->problem = "malformed fat file"; return mwi_emit(w, m); }
    mw_child *kids = calloc(na ? na : 1, sizeof *kids);
    if (!kids) { free(archs); return MW_NOMEM; }
    for (uint32_t i = 0; i < na; i++) {
        char name[32];
        ma_describe(archs[i].cputype, archs[i].cpusubtype, name);
        if (!(kids[i].name = strdup(name))) {
            while (i--) free(kids[i].name);
            free(kids); free(archs);
            return MW_NOMEM;
        }
        kids[i].p = p + archs[i].offset;
        kids[i].n = (size_t)archs[i].size;
        kids[i].order = i;
        kids[i].is_slice = 1;
        kids[i].mode = -1;
        kids[i].spelled = kids[i].name;
        kids[i].spelled_len = strlen(kids[i].name);
    }
    free(archs);
    int rc = mwi_emit(w, m);
    if (rc == 0) rc = mwi_walk_children(w, addr, kids, na, depth + 1);
    else for (uint32_t i = 0; i < na; i++) free(kids[i].name);
    free(kids);
    return rc;
}

static int open_ar(walker *w, const char *addr, const uint8_t *p, size_t n, unsigned depth, mw_member *m) {
    char why[300], reason[256];
    mar_archive a;
    if (n == 8) return mwi_emit(w, m);
    int r = mar_parse(p, n, &a, reason, sizeof reason);
    if (r == MR_FAIL) return MW_NOMEM;
    if (r != 0) {
        snprintf(why, sizeof why, "malformed archive: %s", reason);
        m->problem = why;
        int rc = mwi_emit(w, m);
        m->problem = NULL;
        return rc;
    }
    mw_child *kids = calloc(a.n ? a.n : 1, sizeof *kids);
    size_t k = 0;
    int rc = kids ? 0 : MW_NOMEM;
    for (size_t i = 0; i < a.n && rc == 0; i++) {
        if (a.m[i].is_index) continue;
        kids[k].problem = NULL;
        if (!(kids[k].name = mwi_nfc_name(a.m[i].name, strlen(a.m[i].name), &kids[k].problem))) { rc = MW_NOMEM; break; }
        kids[k].p = p + a.m[i].data_off;
        kids[k].n = a.m[i].data_size;
        kids[k].order = k;
        kids[k].mode = -1;
        kids[k].spelled = a.m[i].name;
        kids[k].spelled_len = strlen(a.m[i].name);
        k++;
    }
    if (rc == 0) rc = mwi_emit(w, m);
    if (rc == 0) rc = mwi_walk_children(w, addr, kids, k, depth + 1);
    else if (kids) for (size_t i = 0; i < k; i++) free(kids[i].name);
    free(kids);
    mar_free(&a);
    return rc;
}

/* Visits p[0..n) at m's address, nested `depth` containers deep, then its members. */
int mwi_walk_bytes(walker *w, mw_member *m, const uint8_t *p, size_t n, unsigned depth) {
    const char *addr = m->address;
    m->kind = sniff(p, n);
    m->size = n;
    m->data = p;
    switch (m->kind) {
    case MW_MACHO:
        if (n < (p[0] == 0xcf || p[3] == 0xcf ? 32u : 28u)) m->problem = "truncated Mach-O header";
        return mwi_emit(w, m);
    case MW_FAT:
    case MW_AR:
    case MW_ZIP:
    case MW_ASAR:
        if (depth > w->lim->max_depth) { m->problem = "nested too deep"; return mwi_emit(w, m); }
        if (m->kind == MW_ZIP) return mwi_open_zip(w, addr, p, n, depth, m);
        if (m->kind == MW_ASAR) return mwi_open_asar(w, addr, p, n, depth, m);
        return m->kind == MW_FAT ? open_fat(w, addr, p, n, depth, m) : open_ar(w, addr, p, n, depth, m);
    default:
        return mwi_emit(w, m);
    }
}

static char *path_join(const char *a, const char *b) {
    size_t al = strlen(a), bl = strlen(b);
    char *s = malloc(al + bl + 2);
    if (!s) return NULL;
    memcpy(s, a, al);
    s[al] = '/';
    memcpy(s + al + 1, b, bl + 1);
    if (!al) memmove(s, s + 1, bl + 1);
    return s;
}

enum { RL_OK, RL_NOMEM, RL_FAIL };

static int read_link(const char *path, char **out) {
    size_t cap = 256;
    *out = NULL;
    for (;;) {
        char *b = mwi_alloc(cap);
        if (!b) return RL_NOMEM;
        ssize_t k = readlink(path, b, cap);
        if (k < 0) { free(b); return RL_FAIL; }
        if ((size_t)k < cap) { b[k] = '\0'; *out = b; return RL_OK; }
        free(b);
        if (cap > 1 << 20) return RL_FAIL;
        cap *= 2;
    }
}

enum { LINK_INSIDE, LINK_MISSING, LINK_LEAVES, LINK_NOMEM, LINK_CYCLE, LINK_UNREADABLE, LINK_TOO_MANY };

/* Follows the link at root-relative `rel` through any links on the way; *out
 * is the target's root-relative path. A target outside the root or absolute
 * LEAVES; one more than MW_MAX_LINKS hops away is TOO_MANY, as 10.9's kernel
 * refuses it (ELOOP); a chain that returns to a link already on it is a
 * CYCLE; a link that cannot be read is UNREADABLE. */
static int resolve_chain(walker *w, const char *rel, char **out, unsigned *nlinks) {
    char *host = path_join(w->root, rel), *todo = NULL;
    const char *slash = strrchr(rel, '/');
    char *cur = dupn(rel, slash ? (size_t)(slash - rel) : 0);
    char *chain[MW_MAX_LINKS + 1];
    int hops = 0, result = LINK_INSIDE;
    *out = NULL;
    int rl = host ? read_link(host, &todo) : RL_NOMEM;
    free(host);
    if (rl != RL_OK || !cur) { free(todo); free(cur); return rl == RL_FAIL ? LINK_UNREADABLE : LINK_NOMEM; }
    if (!(chain[0] = strdup(rel))) { free(todo); free(cur); return LINK_NOMEM; }
    char *t = todo;
    while (result == LINK_INSIDE || result == LINK_MISSING) {
        if (*t == '/' && t == todo) { result = LINK_LEAVES; break; }
        while (*t == '/') t++;
        if (!*t) break;
        size_t cl = strcspn(t, "/");
        if (cl == 1 && t[0] == '.') { t += cl; continue; }
        if (cl == 2 && t[0] == '.' && t[1] == '.') {
            if (!*cur) { result = LINK_LEAVES; break; }
            char *s = strrchr(cur, '/');
            if (s) *s = '\0'; else *cur = '\0';
            t += cl;
            continue;
        }
        char *comp = dupn(t, cl), *next = comp ? path_join(cur, comp) : NULL;
        free(comp);
        if (!next) { result = LINK_NOMEM; break; }
        free(cur);
        cur = next;
        t += cl;
        if (result == LINK_MISSING) continue;
        struct stat st;
        char *h = path_join(w->root, cur);
        if (!h) { result = LINK_NOMEM; break; }
        if (lstat(h, &st) != 0) { free(h); result = LINK_MISSING; continue; }
        if (!S_ISLNK(st.st_mode)) { free(h); continue; }
        int seen = 0;
        for (int i = 0; i <= hops; i++) if (strcmp(chain[i], cur) == 0) seen = 1;
        if (seen) { free(h); result = LINK_CYCLE; break; }
        if (hops + 1 >= MW_MAX_LINKS) { free(h); result = LINK_TOO_MANY; break; }   /* `rel` itself is the first */
        char *l = NULL;
        rl = read_link(h, &l);
        free(h);
        if (rl != RL_OK) { result = rl == RL_FAIL ? LINK_UNREADABLE : LINK_NOMEM; break; }
        if (l[0] == '/') { free(l); result = LINK_LEAVES; break; }
        if (!(chain[hops + 1] = strdup(cur))) { free(l); result = LINK_NOMEM; break; }
        hops++;
        char *nt = path_join(l, t);
        free(l);
        if (!nt) { result = LINK_NOMEM; break; }
        free(todo);
        todo = t = nt;
        char *s = strrchr(cur, '/');
        if (s) *s = '\0'; else *cur = '\0';
    }
    free(todo);
    for (int i = 0; i <= hops && i <= MW_MAX_LINKS; i++) free(chain[i]);
    if (result == LINK_INSIDE || result == LINK_MISSING) { *out = cur; *nlinks = (unsigned)hops + 1; }
    else free(cur);
    return result;
}

/* Whether directory `dir` (root-relative, "" the root) holds root-relative `rel`. */
static int dir_holds(const char *dir, const char *rel) {
    size_t cl = strlen(dir);
    return !cl || (strncmp(rel, dir, cl) == 0 && rel[cl] == '/');
}

/* The entries of directory `host` except . and .., sorted as the walk sorts
 * members, in kids (and their raw names in raws, by kid->order). Each name is
 * freed with free_dir_list. 0, MW_NOMEM, or MW_UNREADABLE. */
static int list_dir(const char *host, mw_child **kidsp, char ***rawsp, size_t *kp) {
    DIR *d = opendir(host);
    mw_child *kids = NULL;
    char **raws = NULL;
    size_t k = 0, cap = 0;
    int rc = 0;
    struct dirent *e;
    *kidsp = NULL; *rawsp = NULL; *kp = 0;
    if (!d) return MW_UNREADABLE;
    while ((e = readdir(d)) != NULL) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
        if (k == cap) {
            size_t nc = cap ? cap * 2 : 16;
            mw_child *nk = realloc(kids, nc * sizeof *nk);
            if (nk) kids = nk;
            char **nr = nk ? realloc(raws, nc * sizeof *nr) : NULL;
            if (nr) raws = nr;
            if (!nk || !nr) { rc = MW_NOMEM; break; }
            cap = nc;
        }
        memset(&kids[k], 0, sizeof kids[k]);
        if (!(raws[k] = strdup(e->d_name))) { rc = MW_NOMEM; break; }
        if (!(kids[k].name = mwi_nfc_name(e->d_name, strlen(e->d_name), &kids[k].problem))) { free(raws[k]); rc = MW_NOMEM; break; }
        kids[k].order = k;
        kids[k].raw = raws[k];
        k++;
    }
    closedir(d);
    if (mwi_list_reversed)
        for (size_t i = 0; i < k / 2; i++) { mw_child t = kids[i]; kids[i] = kids[k - 1 - i]; kids[k - 1 - i] = t; }
    if (k) qsort(kids, k, sizeof *kids, child_cmp);
    *kidsp = kids; *rawsp = raws; *kp = k;
    return rc;
}

static void free_dir_list(mw_child *kids, char **raws, size_t k) {
    for (size_t i = 0; i < k; i++) { free(kids[i].name); free(raws[i]); }
    free(kids);
    free(raws);
}

/* Whether, from the directory `dir` and through the links inside it, the
 * directories reached include one holding `origin`. 1 or 0, or -1 when out of
 * memory. Entries are scanned in sorted order, so where the budget or the
 * depth cuts the scan off is the same on every host. */
static int scan_for_cycle(walker *w, const char *origin, const char *dir, mwi_pset *seen, unsigned depth) {
    if (depth > 64) return 0;
    char *host = path_join(w->root, dir);
    mw_child *kids;
    char **raws;
    size_t k;
    if (!host) return -1;
    int lr = list_dir(host, &kids, &raws, &k);
    free(host);
    int result = lr == MW_NOMEM ? -1 : 0;
    for (size_t i = 0; i < k && result == 0; i++) {
        if (w->link_scan == 0) break;
        w->link_scan--;
        mwi_scan_steps++;
        char *crel = path_join(dir, raws[kids[i].order]), *chost = crel ? path_join(w->root, crel) : NULL;
        struct stat st;
        if (!chost) { free(crel); result = -1; break; }
        if (lstat(chost, &st) == 0) {
            if (S_ISDIR(st.st_mode)) {
                result = scan_for_cycle(w, origin, crel, seen, depth + 1);
            } else if (S_ISLNK(st.st_mode)) {
                char *t = NULL;
                unsigned nl;
                int r = resolve_chain(w, crel, &t, &nl);
                if (r == LINK_NOMEM) result = -1;
                if (r == LINK_INSIDE) {
                    char *th = path_join(w->root, t);
                    if (!th) result = -1;
                    else if (stat(th, &st) == 0 && S_ISDIR(st.st_mode)) {
                        if (dir_holds(t, origin)) result = 1;
                        else {
                            int added = mwi_pset_add(seen, t);
                            result = added < 0 ? -1 : added ? scan_for_cycle(w, origin, t, seen, depth + 1) : 0;
                        }
                    }
                    free(th);
                }
                free(t);
            }
        }
        free(chost);
        free(crel);
    }
    free_dir_list(kids, raws, k);
    return result;
}

/* resolve_chain, then: a target directory that holds the link, or leads back
 * to a directory that does through the links inside it, is a CYCLE. */
static int resolve_link(walker *w, const char *rel, char **out, unsigned *nlinks) {
    int r = resolve_chain(w, rel, out, nlinks);
    if (r != LINK_INSIDE) return r;
    struct stat st;
    char *h = path_join(w->root, *out);
    if (!h) r = LINK_NOMEM;
    else if (stat(h, &st) == 0 && S_ISDIR(st.st_mode)) {
        if (dir_holds(*out, rel)) r = LINK_CYCLE;
        else {
            mwi_pset seen;
            memset(&seen, 0, sizeof seen);
            int added = mwi_pset_add(&seen, *out);
            int hit = added < 0 ? -1 : scan_for_cycle(w, rel, *out, &seen, 0);
            mwi_pset_free(&seen);
            if (hit < 0) r = LINK_NOMEM;
            else if (hit) r = LINK_CYCLE;
        }
    }
    free(h);
    if (r != LINK_INSIDE) { free(*out); *out = NULL; }
    return r;
}

/* The address of root-relative host path `rel`, each component NFC. */
static char *addr_of_rel(walker *w, const char *rel) {
    char *a = strdup(w->root_addr);
    const char *s = rel;
    while (a && *s) {
        size_t cl = strcspn(s, "/");
        const char *problem = NULL;
        char *n = mwi_nfc_name(s, cl, &problem), *na = n ? mwi_addr_join(a, "/", n) : NULL;
        free(n);
        free(a);
        a = na;
        s += cl;
        if (*s == '/') s++;
    }
    return a;
}

static int emit_link(walker *w, mw_member *m, const char *host, const char *rel) {
    char *text = NULL;
    char *target = NULL, *taddr = NULL;
    unsigned nlinks = 0;
    int r = resolve_link(w, rel, &target, &nlinks);
    if (r == LINK_NOMEM) return MW_NOMEM;
    if (target && !(taddr = addr_of_rel(w, target))) { free(target); return MW_NOMEM; }
    free(target);
    if (read_link(host, &text) == RL_NOMEM) { free(taddr); return MW_NOMEM; }
    m->kind = MW_LINK;
    m->link_target = taddr;
    m->link_hops = taddr ? nlinks : 0;
    m->link_text = text;
    m->problem = r == LINK_UNREADABLE ? "link cannot be read" : r == LINK_CYCLE ? "link cycle" : r == LINK_LEAVES ? "link leaves the input" : r == LINK_TOO_MANY ? "too many links" : r == LINK_MISSING ? "link target is missing" : NULL;
    int rc = mwi_emit(w, m);
    free(taddr);
    free(text);
    return rc;
}

static int emit_problem(walker *w, mw_member *m, mw_kind kind, uint64_t size, const char *problem) {
    m->kind = kind;
    m->size = size;
    m->problem = problem;
    return mwi_emit(w, m);
}

/* Reads all of fd, expected to be `size` bytes. NULL if it cannot. */
void *(*mwi_alloc)(size_t) = malloc;
uint64_t mwi_scan_steps;
int mwi_list_reversed;
uint64_t mwi_link_budget = 1000000;

int mwi_read_all(int fd, uint64_t size, uint8_t **out, size_t *n) {
    *out = NULL;
    if (size > (uint64_t)SIZE_MAX - 1) return MW_NOMEM;
    uint8_t *b = mwi_alloc(size ? (size_t)size : 1);
    size_t got = 0;
    if (!b) return MW_NOMEM;
    while (got < size) {
        ssize_t k = read(fd, b + got, (size_t)size - got > (1u << 30) ? (1u << 30) : (size_t)size - got);
        if (k < 0) { free(b); return MW_UNREADABLE; }
        if (k == 0) break;
        got += (size_t)k;
    }
    *out = b;
    *n = got;
    return 0;
}

static int walk_file(walker *w, const char *host, mw_member *m, int is_root) {
    int fd = open(host, O_RDONLY | O_NONBLOCK | (is_root ? 0 : O_NOFOLLOW));
    struct stat st;
    if (fd < 0 || fstat(fd, &st) != 0 || !S_ISREG(st.st_mode)) {
        if (fd >= 0) close(fd);
        return is_root ? MW_UNREADABLE : emit_problem(w, m, MW_OPAQUE, 0, "cannot be read");
    }
    m->mode = MWI_MODE(st.st_mode);
    uint64_t size = (uint64_t)st.st_size;
    const char *problem = NULL;
    if (size > w->lim->max_member_bytes) problem = "larger than the member size limit";
    else if (size > w->lim->max_total_bytes - w->bytes) problem = "past the input's total size limit";
    if (problem) { close(fd); return emit_problem(w, m, MW_OPAQUE, size, problem); }
    size_t n = 0;
    uint8_t *buf;
    int rr = mwi_read_all(fd, size, &buf, &n);
    close(fd);
    if (rr == MW_NOMEM) return MW_NOMEM;
    if (rr) return is_root ? MW_UNREADABLE : emit_problem(w, m, MW_OPAQUE, size, "cannot be read");
    w->bytes += n;
    const char *outer = w->file_host;
    w->file_host = is_root ? NULL : host;
    const uint8_t *p = buf;
    const char *replacement_problem = NULL;
    int mode = m->mode;
    int rc = mwi_replace(w, m, &p, &n, &buf, &replacement_problem, &mode, 1);
    if (!rc) rc = mwi_walk_bytes(w, m, p, n, 0);
    w->file_host = outer;
    free(buf);
    return rc;
}

static int walk_dir(walker *w, const char *host, mw_member *m, const char *rel, int is_root);

static int walk_entry(walker *w, const char *host, mw_member *m, const char *rel, const char *problem) {
    struct stat st;
    if (lstat(host, &st) != 0) return emit_problem(w, m, MW_OPAQUE, 0, "cannot be read");
    m->mode = S_ISLNK(st.st_mode) ? -1 : MWI_MODE(st.st_mode);
    if (problem) {
        mw_kind k = S_ISDIR(st.st_mode) ? MW_DIR : S_ISLNK(st.st_mode) ? MW_LINK : MW_OPAQUE;
        return emit_problem(w, m, k, S_ISREG(st.st_mode) ? (uint64_t)st.st_size : 0, problem);
    }
    if (S_ISLNK(st.st_mode)) return emit_link(w, m, host, rel);
    if (S_ISDIR(st.st_mode)) return walk_dir(w, host, m, rel, 0);
    if (S_ISREG(st.st_mode)) return walk_file(w, host, m, 0);
    return emit_problem(w, m, MW_OPAQUE, 0, "not a regular file");
}

static int walk_dir(walker *w, const char *host, mw_member *m, const char *rel, int is_root) {
    const char *addr = m->address;
    mw_child *kids;
    char **raws;
    size_t k;
    int rc = list_dir(host, &kids, &raws, &k);
    if (rc == MW_UNREADABLE) return is_root ? MW_UNREADABLE : emit_problem(w, m, MW_DIR, 0, "cannot be read");
    if (rc == 0) {
        m->kind = MW_DIR;
        rc = mwi_emit(w, m);
    }
    for (size_t i = 0; i < k; i++) {
        if (!kids[i].problem && i > 0 && strcmp(kids[i].name, kids[i - 1].name) == 0) kids[i].problem = "duplicate name";
    }
    for (size_t i = 0; i < k && rc == 0 && !w->done; i++) {
        const char *raw = raws[kids[i].order];
        char *ch = path_join(host, raw), *ca = mwi_addr_join(addr, "/", kids[i].name), *cr = path_join(rel, raw);
        mw_member child = member_at(ca);
        child.raw_name = raw;
        rc = ch && ca && cr ? walk_entry(w, ch, &child, cr, kids[i].problem) : MW_NOMEM;
        free(ch); free(ca); free(cr);
    }
    free_dir_list(kids, raws, k);
    return rc;
}

int mw_walk_replacing(const char *input, const mw_limits *lim, mw_replacement *r, size_t nr,
                      mw_visit visit, void *ctx) {
    walker w;
    struct stat st;
    memset(&w, 0, sizeof w);
    w.lim = lim ? lim : &MW_DEFAULT_LIMITS;
    w.visit = visit;
    w.ctx = ctx;
    w.replace = r;
    w.nreplace = nr;
    if (!input || !*input || !visit || (nr && !r) || stat(input, &st) != 0) return MW_UNREADABLE;
    for (size_t i = 0; i < nr; i++)
        if (!r[i].address || !r[i].file || !*r[i].address || !*r[i].file) return MW_UNREADABLE;
    if (nr && !(w.replace_alias = calloc(nr, sizeof *w.replace_alias))) return MW_NOMEM;
    size_t len = strlen(input);
    while (len > 1 && input[len - 1] == '/') len--;
    const char *problem = NULL;
    char *name = mwi_nfc_name(input, len, &problem), *addr = name ? mwi_addr_join("", "", name) : NULL, *raw = NULL;
    free(name);
    const char *base = input;
    size_t base_len = len;
    mwi_last_component(&base, &base_len);
    if (!addr || raw_name_of(base, base_len, &raw) != 0) { free(addr); free(w.replace_alias); return MW_NOMEM; }
    mw_member m = member_at(addr);
    m.mode = MWI_MODE(st.st_mode);
    m.raw_name = raw;
    int rc;
    w.root = input;
    w.link_scan = mwi_link_budget;
    w.root_addr = addr;
    if (S_ISDIR(st.st_mode)) rc = walk_dir(&w, input, &m, "", 1);
    else if (S_ISREG(st.st_mode)) rc = walk_file(&w, input, &m, 1);
    else rc = MW_UNREADABLE;
    free(addr);
    free(raw);
    for (size_t i = 0; i < nr; i++) free(w.replace_alias[i]);
    free(w.replace_alias);
    return rc;
}

int mw_walk(const char *input, const mw_limits *lim, mw_visit visit, void *ctx) {
    return mw_walk_replacing(input, lim, NULL, 0, visit, ctx);
}
