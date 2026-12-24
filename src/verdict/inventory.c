/* platform: realpath, fchdir, mkdtemp, readlink and symlink under -std=c99: _XOPEN_SOURCE on glibc, _DARWIN_C_SOURCE
 * keeps the rest visible on a Mac */
#define _XOPEN_SOURCE 700
#define _DARWIN_C_SOURCE
#include "inventory.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define CPU_X86_64 0x01000007u
#define SUB_MASK 0x00ffffffu
#define SUB_X86_64_H 8u
#define MH_OBJECT_ 0x1u
#define MH_DSYM_ 0xau
#define MH_KEXT_ 0xbu

typedef struct { char *addr; size_t alen; mw_kind kind; size_t member, root; char *hostrel; int in_ar; } cont;
typedef struct { char **slot; size_t cap, n; } sset;   /* open addressing */
typedef struct { const char *path; size_t m; int h; } ix_ent;
typedef struct { ix_ent *e; size_t n; } ix;

typedef struct {
    vd_inventory *inv;
    size_t cap_m, cap_r;
    cont *stk;
    size_t nstk, cap_stk;
    size_t input, input_root;
    const char *input_addr;
    int input_dir;
    sset names;
    int rc;
} bld;

/* ---- small helpers ---------------------------------------------------- */

static char *join3(const char *a, const char *b, const char *c) {
    size_t al = strlen(a), bl = strlen(b), cl = strlen(c);
    char *s = malloc(al + bl + cl + 1);
    if (!s) return NULL;
    memcpy(s, a, al);
    memcpy(s + al, b, bl);
    memcpy(s + al + bl, c, cl + 1);
    return s;
}

static uint32_t rd32(const uint8_t *p, int be) {
    return be ? (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]
              : (uint32_t)p[3] << 24 | (uint32_t)p[2] << 16 | (uint32_t)p[1] << 8 | p[0];
}

/* A Mach-O header's cputype, cpusubtype and filetype: 0, or -1 when p is not one. */
static int macho_header(const uint8_t *p, uint64_t n, uint32_t *cpu, uint32_t *sub, uint32_t *ft) {
    if (!p || n < 28) return -1;
    uint32_t m = rd32(p, 0);
    int be;
    if (m == 0xfeedfaceu || m == 0xfeedfacfu) be = 0;
    else if (m == 0xcefaedfeu || m == 0xcffaedfeu) be = 1;
    else return -1;
    *cpu = rd32(p + 4, be);
    *sub = rd32(p + 8, be);
    *ft = rd32(p + 12, be);
    return 0;
}

static uint64_t hash(const char *s) {
    uint64_t h = 1469598103934665603ull;
    for (; *s; s++) h = (h ^ (unsigned char)*s) * 1099511628211ull;
    return h;
}

/* 1 added, 0 present, -1 out of memory; takes s. */
static int sset_add(sset *t, char *s) {
    if (2 * (t->n + 1) > t->cap) {
        size_t cap = t->cap ? t->cap * 2 : 1024;
        char **ns = calloc(cap, sizeof *ns);
        if (!ns) { free(s); return -1; }
        for (size_t i = 0; i < t->cap; i++)
            if (t->slot[i]) {
                size_t j = hash(t->slot[i]) & (cap - 1);
                while (ns[j]) j = (j + 1) & (cap - 1);
                ns[j] = t->slot[i];
            }
        free(t->slot);
        t->slot = ns;
        t->cap = cap;
    }
    size_t j = hash(s) & (t->cap - 1);
    while (t->slot[j]) {
        if (!strcmp(t->slot[j], s)) { free(s); return 0; }
        j = (j + 1) & (t->cap - 1);
    }
    t->slot[j] = s;
    t->n++;
    return 1;
}

static void sset_free(sset *t) {
    for (size_t i = 0; i < t->cap; i++) free(t->slot[i]);
    free(t->slot);
}

/* An address's escaped "!!" as "!". */
static char *unescape(const char *s) {
    char *o = malloc(strlen(s) + 1), *q = o;
    if (!o) return NULL;
    while (*s) {
        if (s[0] == '!' && s[1] == '!') s++;
        *q++ = *s++;
    }
    *q = '\0';
    return o;
}

static char *escape(const char *s) {
    size_t n = 0;
    for (const char *p = s; *p; p++) n += *p == '!' ? 2 : 1;
    char *o = malloc(n + 1), *q = o;
    if (!o) return NULL;
    for (; *s; s++) {
        if (*s == '!') *q++ = '!';
        *q++ = *s;
    }
    *q = '\0';
    return o;
}

/* REL without its empty and "." components, in place; -1 when one is "..", or none is left. */
static int normalize_rel(char *rel) {
    char *o = rel;
    for (char *p = rel;;) {
        char *e = strchr(p, '/');
        size_t l = e ? (size_t)(e - p) : strlen(p);
        if (l == 2 && p[0] == '.' && p[1] == '.') return -1;
        if (l && !(l == 1 && p[0] == '.')) {
            if (o != rel) *o++ = '/';
            memmove(o, p, l);
            o += l;
        }
        if (!e) break;
        p = e + 1;
    }
    *o = '\0';
    return o == rel ? -1 : 0;
}

static int ends_ci(const char *s, size_t l, const char *suf) {
    size_t sl = strlen(suf);
    if (l < sl) return 0;
    for (size_t i = 0; i < sl; i++) {
        char c = s[l - sl + i];
        if (c >= 'A' && c <= 'Z') c = (char)(c - 'A' + 'a');
        if (c != suf[i]) return 0;
    }
    return 1;
}

const char *vd_bundle_out_of_scope(const char *address) {
    for (const char *p = address;;) {
        size_t l = strcspn(p, "/!");
        if (ends_ci(p, l, ".dsym")) return "dsym";
        if (ends_ci(p, l, ".kext")) return "kext";
        if (!p[l]) return NULL;
        p += l + 1;
    }
}

/* A resource a later check reads: Info.plist, *.nib, anything under *.nib/ or *.storyboardc/, Assets.car. */
static int staged_resource(const char *rel) {
    for (const char *p = rel;;) {
        size_t l = strcspn(p, "/");
        int last = !p[l];
        if (ends_ci(p, l, ".nib") || (!last && ends_ci(p, l, ".storyboardc"))) return 1;
        if (last) return (l == 10 && !memcmp(p, "Info.plist", 10)) || (l == 10 && !memcmp(p, "Assets.car", 10));
        p += l + 1;
    }
}

/* An errno that means the stage itself cannot be written, rather than this one name. */
static int fatal_errno(int e) {
    return e == ENOSPC || e == EIO || e == EDQUOT || e == EROFS || e == EACCES || e == ENOMEM || e == EPERM;
}

/* Makes each directory above PATH's last component; one that exists must be a directory, not a link. */
static int mkdirs_above(char *path) {
    for (char *p = path + 1; *p; p++) {
        if (*p != '/') continue;
        *p = '\0';
        struct stat st;
        int r = 0;
        if (mkdir(path, 0700) != 0) {
            if (errno != EEXIST) r = -1;
            else if (lstat(path, &st) != 0 || !S_ISDIR(st.st_mode)) { errno = ENOTDIR; r = -1; }
        }
        *p = '/';
        if (r) return -1;
    }
    return 0;
}

static int write_new(const char *path, const uint8_t *p, uint64_t n) {
    int fd = open(path, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW, 0600);
    if (fd < 0) return -1;
    while (n) {
        size_t k = n > (1u << 30) ? (1u << 30) : (size_t)n;
        ssize_t w = write(fd, p, k);
        if (w <= 0) { int e = errno; close(fd); unlink(path); errno = w == 0 ? EIO : e; return -1; }
        p += w;
        n -= (uint64_t)w;
    }
    if (close(fd) != 0) { int e = errno; unlink(path); errno = e; return -1; }
    return 0;
}

/* ---- staging ------------------------------------------------------------ */

static int set_problem(vd_member *m, int e) {
    char why[200];
    snprintf(why, sizeof why, "cannot be staged: %s", e == EEXIST ? "another member has this name, in another case"
                                                           : strerror(e));
    free(m->problem);
    return (m->problem = strdup(why)) ? 0 : MW_NOMEM;
}

/* Stages a file, a link or a directory at HOSTREL in root R: sets *out, or the member's problem. 0, MW_NOMEM or
 * VD_STAGE_FAIL. */
enum { S_FILE, S_LINK, S_DIR };
static int stage(bld *b, vd_member *m, size_t r, const char *hostrel, int how, const uint8_t *p, uint64_t n,
                 const char *link_text, char **out) {
    const vd_root *root = &b->inv->roots[r];
    char *norm = strdup(hostrel);
    if (!norm) return MW_NOMEM;
    if (normalize_rel(norm)) {
        free(norm);
        free(m->problem);
        return (m->problem = strdup("cannot be staged: the name is not a path inside its container")) ? 0 : MW_NOMEM;
    }
    hostrel = norm;
    if (how != S_DIR) {
        char key[32];
        snprintf(key, sizeof key, "%zu:", root->h ? root->twin : r);
        char *k = join3(key, hostrel, "");
        if (!k) { free(norm); return MW_NOMEM; }
        for (char *q = k; *q; q++)
            if (*q >= 'A' && *q <= 'Z') *q = (char)(*q - 'A' + 'a');
        int a = sset_add(&b->names, k);
        if (a <= 0 && (a < 0 || !root->h)) { free(norm); return a < 0 ? MW_NOMEM : set_problem(m, EEXIST); }
    }
    char *path = join3(root->stage_dir, "/", hostrel);
    free(norm);
    if (!path) return MW_NOMEM;
    int rc = mkdirs_above(path);
    if (rc == 0) {
        if (how == S_FILE) rc = write_new(path, p, n);
        else if (how == S_LINK) rc = symlink(link_text, path);
        else if (mkdir(path, 0700) != 0) {
            struct stat st;
            rc = errno == EEXIST && lstat(path, &st) == 0 && S_ISDIR(st.st_mode) ? 0 : -1;
            if (rc) errno = errno == EEXIST ? ENOTDIR : errno;
        }
    }
    if (rc) {
        int e = errno;
        free(path);
        if (fatal_errno(e)) {
            fprintf(stderr, "drydock-verdict: cannot write the stage: %s\n", strerror(e));
            return VD_STAGE_FAIL;
        }
        return set_problem(m, e);
    }
    *out = path;
    return 0;
}

/* The text of a relative symlink at FROM (a path inside a root) to TO (another, or "" for the root itself). */
static char *rel_link(const char *from, const char *to) {
    const char *slash = strrchr(from, '/');
    size_t dl = slash ? (size_t)(slash - from) : 0, fi = 0, ti = 0, ups = 0;
    while (fi < dl && to[ti]) {     /* past the components FROM's directory and TO share */
        size_t fe = fi, te = ti;
        while (fe < dl && from[fe] != '/') fe++;
        while (to[te] && to[te] != '/') te++;
        if (fe - fi != te - ti || memcmp(from + fi, to + ti, fe - fi)) break;
        fi = fe < dl ? fe + 1 : dl;
        ti = to[te] ? te + 1 : te;
    }
    if (fi < dl) {
        ups = 1;
        for (size_t k = fi; k < dl; k++) ups += from[k] == '/';
    }
    const char *rest = to + ti;
    char *s = malloc(3 * ups + strlen(rest) + 2), *q = s;
    if (!s) return NULL;
    for (size_t k = 0; k < ups; k++) { memcpy(q, "../", 3); q += 3; }
    if (*rest) strcpy(q, rest);
    else if (q > s) q[-1] = '\0';
    else strcpy(q, ".");
    return s;
}

static int add_root(bld *b, const char *dirname, const char *prefix, const char *address, size_t *idx) {
    vd_inventory *inv = b->inv;
    if (inv->nroots == b->cap_r) {
        size_t cap = b->cap_r ? b->cap_r * 2 : 16;
        vd_root *nr = realloc(inv->roots, cap * sizeof *nr);
        if (!nr) return MW_NOMEM;
        inv->roots = nr;
        b->cap_r = cap;
    }
    vd_root *r = &inv->roots[inv->nroots];
    memset(r, 0, sizeof *r);
    r->twin = VD_NONE;
    r->stage_dir = join3(inv->stage, "/", dirname);
    r->address_prefix = strdup(prefix);
    r->address = address ? strdup(address) : NULL;
    if (!r->stage_dir || !r->address_prefix || (address && !r->address)) {
        free(r->stage_dir); free(r->address_prefix); free(r->address);
        return MW_NOMEM;
    }
    inv->nroots++;
    if (mkdir(r->stage_dir, 0700) != 0) {
        fprintf(stderr, "drydock-verdict: cannot write the stage: %s\n", strerror(errno));
        return VD_STAGE_FAIL;
    }
    *idx = inv->nroots - 1;
    return 0;
}

static int new_root(bld *b, const char *prefix, const char *address, size_t *idx) {
    char name[32];
    snprintf(name, sizeof name, "r%zu", b->inv->nroots);
    return add_root(b, name, prefix, address, idx);
}

static int twin_of(bld *b, size_t r, size_t *t) {
    vd_inventory *inv = b->inv;
    if (inv->roots[r].twin != VD_NONE) { *t = inv->roots[r].twin; return 0; }
    const char *base = strrchr(inv->roots[r].stage_dir, '/') + 1;
    char *name = join3(base, ".h", "");
    if (!name) return MW_NOMEM;
    char *prefix = strdup(inv->roots[r].address_prefix);
    char *addr = inv->roots[r].address ? strdup(inv->roots[r].address) : NULL;
    int rc = (!prefix || (inv->roots[r].address && !addr)) ? MW_NOMEM : add_root(b, name, prefix, addr, t);
    free(name); free(prefix); free(addr);
    if (rc) return rc;
    inv->roots[*t].h = 1;
    inv->roots[*t].twin = r;
    inv->roots[r].twin = *t;
    return 0;
}

/* Member ADDR belongs to container C: ADDR is C's address, then a separator '!' that is not half of an escaped
 * one (an odd run of '!'), then a name. */
static int belongs(const char *addr, const cont *c) {
    if (strncmp(addr, c->addr, c->alen) || addr[c->alen] != '!') return 0;
    size_t run = 0;
    while (addr[c->alen + run] == '!') run++;
    return run % 2 == 1;
}

static int visit(const mw_member *mm, void *ctx) {
    bld *b = ctx;
    vd_inventory *inv = b->inv;
    if (inv->n == b->cap_m) {
        size_t cap = b->cap_m ? b->cap_m * 2 : 256;
        vd_member *nm = realloc(inv->m, cap * sizeof *nm);
        if (!nm) return MW_NOMEM;
        inv->m = nm;
        b->cap_m = cap;
    }
    size_t mi = inv->n;
    vd_member *m = &inv->m[mi];
    memset(m, 0, sizeof *m);
    m->address = strdup(mm->address);
    m->problem = mm->problem ? strdup(mm->problem) : NULL;
    m->link_target = mm->link_target ? strdup(mm->link_target) : NULL;
    if (!m->address || (mm->problem && !m->problem) || (mm->link_target && !m->link_target)) {
        free(m->address); free(m->problem); free(m->link_target);
        return MW_NOMEM;
    }
    inv->n++;
    m->kind = mm->kind;
    m->size = mm->size;
    memcpy(m->sha256, mm->sha256, sizeof m->sha256);
    m->input = b->input;
    m->parent = VD_NONE;

    int rc;
    if (b->input_root == VD_NONE) {
        b->input_addr = m->address;
        b->input_dir = mm->kind == MW_DIR;
        char *prefix = b->input_dir ? join3(m->address, "/", "") : strdup("");
        if (!prefix) return MW_NOMEM;
        rc = new_root(b, prefix, b->input_dir ? m->address : NULL, &b->input_root);
        free(prefix);
        if (rc) return rc;
        inv->inputs[b->input] = mi;
    }
    while (b->nstk && !belongs(m->address, &b->stk[b->nstk - 1])) {
        b->nstk--;
        free(b->stk[b->nstk].hostrel);
    }
    const cont *c = b->nstk ? &b->stk[b->nstk - 1] : NULL;
    size_t root = b->input_root;
    const char *rel = NULL;
    if (c) {
        m->parent = c->member;
        m->in_ar = c->kind == MW_AR || c->in_ar;
        root = c->root;
        if (c->kind == MW_ZIP || c->kind == MW_ASAR) rel = m->address + c->alen + 1;
    } else if (!b->input_dir) {
        rel = m->address;
    } else {
        size_t il = strlen(b->input_addr);
        rel = m->address[il] == '/' ? m->address + il + 1 : "";
    }
    m->root = root;

    uint32_t ft = 0;
    if (m->kind == MW_MACHO || m->kind == MW_SLICE) {
        if (macho_header(mm->data, mm->size, &m->cputype, &m->cpusubtype, &ft) == 0) {
            m->x86_64h = m->cputype == CPU_X86_64 && (m->cpusubtype & SUB_MASK) == SUB_X86_64_H;
            if (m->kind == MW_MACHO) m->filetype = ft;
        }
    }
    char *hostrel = rel ? unescape(rel) : NULL;
    if (rel && !hostrel) return MW_NOMEM;
    int stageable = !m->problem && !m->in_ar && !vd_bundle_out_of_scope(m->address);
    rc = 0;

    if ((m->kind == MW_ZIP || m->kind == MW_ASAR || m->kind == MW_FAT || m->kind == MW_AR) && !m->problem) {
        if (b->nstk == b->cap_stk) {
            size_t cap = b->cap_stk ? b->cap_stk * 2 : 16;
            cont *ns = realloc(b->stk, cap * sizeof *ns);
            if (!ns) { free(hostrel); return MW_NOMEM; }
            b->stk = ns;
            b->cap_stk = cap;
        }
        cont *k = &b->stk[b->nstk];
        memset(k, 0, sizeof *k);
        k->addr = m->address;
        k->alen = strlen(m->address);
        k->kind = m->kind;
        k->member = mi;
        k->in_ar = m->in_ar;
        k->root = root;
        if (m->kind == MW_ZIP || m->kind == MW_ASAR) {
            char *prefix = join3(m->address, "!", "");
            if (!prefix) { free(hostrel); return MW_NOMEM; }
            rc = new_root(b, prefix, m->address, &k->root);
            free(prefix);
        } else if (m->kind == MW_FAT && stageable && hostrel) {
            k->hostrel = hostrel;
            hostrel = NULL;
        }
        b->nstk++;
    } else if (c && c->kind == MW_FAT && m->kind == MW_SLICE) {
        vd_member *fat = &inv->m[c->member];
        const char *name = m->address + c->alen + 1;
        int is_main = !strcmp(name, "x86_64"), is_h = !strcmp(name, "x86_64h");
        if (!fat->filetype || is_main) fat->filetype = ft;
        if ((is_main || is_h) && c->hostrel && !m->problem && mm->data &&
            ft != MH_OBJECT_ && ft != MH_DSYM_ && ft != MH_KEXT_) {
            if (is_main || !fat->staged)
                rc = stage(b, fat, root, c->hostrel, S_FILE, mm->data, mm->size, NULL, &fat->staged);
            else {
                size_t t;
                rc = twin_of(b, root, &t);
                if (!rc) rc = stage(b, fat, t, c->hostrel, S_FILE, mm->data, mm->size, NULL, &fat->staged_h);
            }
        }
    } else if (stageable && hostrel && !(c && (c->kind == MW_FAT || c->kind == MW_AR))) {
        if (m->kind == MW_DIR) {
            if (*hostrel) rc = stage(b, m, root, hostrel, S_DIR, NULL, 0, NULL, &m->staged);
            else if (!(m->staged = strdup(inv->roots[root].stage_dir))) rc = MW_NOMEM;
        } else if (m->kind == MW_LINK && m->link_target) {
            const vd_root *R = &inv->roots[root];
            size_t pl = strlen(R->address_prefix);
            const char *t = NULL;
            if (R->address && !strcmp(m->link_target, R->address)) t = "";
            else if (pl && !strncmp(m->link_target, R->address_prefix, pl)) t = m->link_target + pl;
            if (t) {
                char *th = unescape(t), *from = strdup(hostrel), *text = NULL;
                if (th && from) {
                    normalize_rel(from);
                    if (*th) normalize_rel(th);
                    text = rel_link(from, th);
                }
                free(from);
                if (!text) rc = MW_NOMEM;
                else rc = stage(b, m, root, hostrel, S_LINK, NULL, 0, text, &m->staged);
                free(th);
                free(text);
            }
        } else if (m->kind == MW_MACHO && mm->data && m->cputype == CPU_X86_64 && ft != MH_OBJECT_ && ft != MH_DSYM_ &&
                   ft != MH_KEXT_ && m->filetype) {
            rc = stage(b, m, root, hostrel, S_FILE, mm->data, mm->size, NULL, &m->staged);
        } else if (m->kind == MW_OPAQUE && mm->data && staged_resource(hostrel)) {
            rc = stage(b, m, root, hostrel, S_FILE, mm->data, mm->size, NULL, &m->staged);
        }
    }
    free(hostrel);
    return rc;
}

/* ---- the twins, the index ------------------------------------------------ */

static int copy_file(const char *from, const char *to) {
    int fd = open(from, O_RDONLY | O_NOFOLLOW);
    if (fd < 0) return -1;
    struct stat st;
    if (fstat(fd, &st) != 0) { close(fd); return -1; }
    uint8_t *buf = malloc(st.st_size ? (size_t)st.st_size : 1);
    size_t got = 0;
    while (buf && got < (size_t)st.st_size) {
        ssize_t r = read(fd, buf + got, (size_t)st.st_size - got);
        if (r <= 0) { free(buf); buf = NULL; errno = r ? errno : EIO; break; }
        got += (size_t)r;
    }
    close(fd);
    if (!buf) return -1;
    int rc = write_new(to, buf, got);
    free(buf);
    return rc;
}

/* Fills each rN.h with what rN holds, but for the members staged there as their x86_64h slice. */
static int fill_twins(bld *b) {
    vd_inventory *inv = b->inv;
    for (size_t i = 0; i < inv->n; i++) {
        vd_member *m = &inv->m[i];
        size_t t = inv->roots[m->root].twin;
        if (t == VD_NONE || !m->staged || m->staged_h) continue;
        const char *from_dir = inv->roots[m->root].stage_dir;
        char *to = join3(inv->roots[t].stage_dir, m->staged + strlen(from_dir), "");
        if (!to) return MW_NOMEM;
        int rc = mkdirs_above(to);
        if (!rc) {
            if (m->kind == MW_DIR) {
                if (mkdir(to, 0700) != 0 && errno != EEXIST) rc = -1;
            } else if (m->kind == MW_LINK) {
                char text[PATH_MAX];
                ssize_t k = readlink(m->staged, text, sizeof text - 1);
                if (k < 0) rc = -1;
                else { text[k] = '\0'; rc = symlink(text, to); }
            } else
                rc = copy_file(m->staged, to);
        }
        if (rc && errno != EEXIST) {
            fprintf(stderr, "drydock-verdict: cannot write the stage: %s\n", strerror(errno));
            free(to);
            return VD_STAGE_FAIL;
        }
        free(to);
    }
    return 0;
}

static int ix_cmp(const void *a, const void *b) {
    return strcmp(((const ix_ent *)a)->path, ((const ix_ent *)b)->path);
}

static int build_index(vd_inventory *inv) {
    ix *x = calloc(1, sizeof *x);
    if (!x) return MW_NOMEM;
    size_t k = 0;
    for (size_t i = 0; i < inv->n; i++) k += (inv->m[i].staged != NULL) + (inv->m[i].staged_h != NULL);
    x->e = malloc((k ? k : 1) * sizeof *x->e);
    if (!x->e) { free(x); return MW_NOMEM; }
    for (size_t i = 0; i < inv->n; i++) {
        if (inv->m[i].staged) x->e[x->n++] = (ix_ent){ inv->m[i].staged, i, 0 };
        if (inv->m[i].staged_h) x->e[x->n++] = (ix_ent){ inv->m[i].staged_h, i, 1 };
    }
    qsort(x->e, x->n, sizeof *x->e, ix_cmp);
    inv->index = x;
    return 0;
}

static const ix_ent *ix_find(const vd_inventory *inv, const char *path) {
    const ix *x = inv->index;
    if (!x) return NULL;
    ix_ent key = { path, 0, 0 };
    return bsearch(&key, x->e, x->n, sizeof *x->e, ix_cmp);
}

static size_t root_of(const vd_inventory *inv, const char *path, const char **rest) {
    size_t best = VD_NONE, bl = 0;
    for (size_t r = 0; r < inv->nroots; r++) {
        size_t l = strlen(inv->roots[r].stage_dir);
        if (l > bl && !strncmp(path, inv->roots[r].stage_dir, l) && (path[l] == '/' || !path[l])) {
            best = r;
            bl = l;
        }
    }
    if (best != VD_NONE) *rest = path[bl] ? path + bl + 1 : path + bl;
    return best;
}

const char *vd_address_of(const vd_inventory *inv, const char *host_path, char *buf, size_t bufsz) {
    const ix_ent *e = ix_find(inv, host_path);
    int n;
    if (e) {
        const vd_member *m = &inv->m[e->m];
        n = snprintf(buf, bufsz, "%s%s", m->address, e->h ? "!x86_64h" : m->staged_h ? "!x86_64" : "");
    } else {
        const char *rest;
        size_t r = root_of(inv, host_path, &rest);
        if (r == VD_NONE) return NULL;
        if (!*rest) {
            if (!inv->roots[r].address) return NULL;
            n = snprintf(buf, bufsz, "%s", inv->roots[r].address);
        } else {
            char *esc = escape(rest);
            if (!esc) return NULL;
            n = snprintf(buf, bufsz, "%s%s", inv->roots[r].address_prefix, esc);
            free(esc);
        }
    }
    return n >= 0 && (size_t)n < bufsz ? buf : NULL;
}

int vd_keep(const vd_inventory *inv, const char *host_path) {
    const char *rest;
    size_t r = root_of(inv, host_path, &rest);
    if (r == VD_NONE || !inv->roots[r].h) return 1;
    const ix_ent *e = ix_find(inv, host_path);
    return e && e->h;
}

/* ---- inputs, build, free ------------------------------------------------- */

int vd_split_input(const char *input, char **buf, const char **dir, const char **name) {
    size_t n = strlen(input);
    char *s, *slash;
    while (n > 1 && input[n - 1] == '/') n--;
    if (!(s = malloc(n + 1))) return -1;
    memcpy(s, input, n);
    s[n] = '\0';
    slash = strrchr(s, '/');
    const char *last = slash ? slash + 1 : s;
    if (!strcmp(last, ".") || !strcmp(last, "..")) {
        char *real = realpath(s, NULL);
        free(s);
        if (!real) { *buf = NULL; return 1; }
        s = real;
        slash = strrchr(s, '/');
    }
    *buf = s;
    if (!slash || slash[1] == '\0') {   /* a bare name, or "/" itself */
        *dir = NULL;
        *name = s;
    } else if (slash == s) {
        *dir = "/";
        *name = slash + 1;
    } else {
        *slash = '\0';
        *dir = s;
        *name = slash + 1;
    }
    return 0;
}

static void remove_tree(const char *path) {
    struct stat st;
    if (lstat(path, &st) != 0) return;
    if (S_ISDIR(st.st_mode)) {
        DIR *d = opendir(path);
        if (d) {
            struct dirent *e;
            while ((e = readdir(d))) {
                if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
                char *p = join3(path, "/", e->d_name);
                if (p) { remove_tree(p); free(p); }
            }
            closedir(d);
        }
        rmdir(path);
    } else
        unlink(path);
}

void vd_inventory_free(vd_inventory *inv) {
    if (!inv) return;
    if (inv->stage) remove_tree(inv->stage);
    for (size_t i = 0; i < inv->n; i++) {
        vd_member *m = &inv->m[i];
        free(m->address); free(m->problem); free(m->link_target); free(m->staged); free(m->staged_h);
    }
    for (size_t r = 0; r < inv->nroots; r++) {
        free(inv->roots[r].stage_dir); free(inv->roots[r].address_prefix); free(inv->roots[r].address);
    }
    if (inv->index) free(((ix *)inv->index)->e);
    free(inv->index);
    free(inv->m); free(inv->roots); free(inv->inputs); free(inv->stage);
    memset(inv, 0, sizeof *inv);
}

int vd_inventory_build(const char *const *inputs, int n, const mw_limits *lim, vd_inventory *out) {
    memset(out, 0, sizeof *out);
    bld b;
    memset(&b, 0, sizeof b);
    b.inv = out;
    const char *tmp = getenv("TMPDIR");
    char *tmpl = join3(tmp && *tmp ? tmp : "/tmp", "/", "drydock-verdict.XXXXXX");
    if (!tmpl) return MW_NOMEM;
    if (!mkdtemp(tmpl)) {
        fprintf(stderr, "drydock-verdict: cannot make the stage in %s: %s\n", tmp && *tmp ? tmp : "/tmp", strerror(errno));
        free(tmpl);
        return VD_STAGE_FAIL;
    }
    out->stage = realpath(tmpl, NULL);
    if (!out->stage) { remove_tree(tmpl); free(tmpl); return VD_STAGE_FAIL; }
    free(tmpl);
    if (!(out->inputs = calloc(n ? (size_t)n : 1, sizeof *out->inputs))) return MW_NOMEM;
    int cwd = open(".", O_RDONLY);
    if (cwd < 0) return MW_UNREADABLE;
    int rc = MW_OK;
    for (int i = 0; i < n && rc == MW_OK; i++) {
        char *buf;
        const char *dir, *name;
        b.input = (size_t)i;
        b.input_root = VD_NONE;
        out->bad_input = (size_t)i;
        int s = vd_split_input(inputs[i], &buf, &dir, &name);
        if (s < 0) { rc = MW_NOMEM; break; }
        if (s > 0 || (dir && chdir(dir) != 0)) { free(buf); rc = MW_UNREADABLE; break; }
        rc = mw_walk(name, lim, visit, &b);
        free(buf);
        if (fchdir(cwd) != 0 && rc == MW_OK) rc = MW_UNREADABLE;
        while (b.nstk) free(b.stk[--b.nstk].hostrel);
        if (rc == MW_OK && b.input_root == VD_NONE) rc = MW_UNREADABLE;
        out->ninputs = (size_t)i + (rc == MW_OK);
    }
    close(cwd);
    free(b.stk);
    sset_free(&b.names);
    if (rc == MW_OK) rc = fill_twins(&b);
    if (rc == MW_OK) rc = build_index(out);
    return rc;
}
