/* platform: realpath, fchdir and mkdtemp under -std=c99: _XOPEN_SOURCE on glibc, _DARWIN_C_SOURCE keeps the rest
 * visible on a Mac */
#define _XOPEN_SOURCE 700
#define _DARWIN_C_SOURCE
#include "inventory.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "declassify.h"
#include "image.h"

#define CPU_X86_64 0x01000007u
#define SUB_MASK 0x00ffffffu
#define SUB_X86_64_H 8u
#define MH_OBJECT_ 0x1u
#define MH_DSYM_ 0xau
#define MH_KEXT_ 0xbu

typedef struct { const char *addr; size_t alen; mw_kind kind; size_t member, root; int in_ar, stage; } cont;
typedef struct { const char *path; size_t m; int h; } ix_ent;
typedef struct { ix_ent *e; size_t n; } ix;

typedef struct { size_t mi; int h; char *raw_path; uint64_t size; } deferred_img;

typedef struct {
    vd_inventory *inv;
    size_t cap_m, cap_r;
    cont *stk;
    size_t nstk, cap_stk;
    size_t input, input_root;
    const char *input_addr;
    const char *rename;     /* "#N:" before each address of this INPUT, or NULL */
    int input_dir;
    const char *tool;
    int electron_left_out;
    mw_visit also;
    void *also_ctx;
    int also_rc;
    deferred_img *def;
    size_t ndef, cap_def;
} bld;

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

static const char *base_of(const char *address) {
    const char *b = address;
    for (const char *p = address; *p; p++)
        if (*p == '/' || *p == '!') b = p + 1;
    return b;
}

int vd_info_plist_entry(const vd_inventory *inv, size_t mi) {
    const vd_member *m = &inv->m[mi];
    const char *base = base_of(m->address);
    size_t l = strlen(base);
    if (m->kind == MW_DIR) return 0;
    return (l == 10 && ends_ci(base, l, "info.plist")) || (l == 16 && ends_ci(base, l, "info-macos.plist"));
}

int vd_resource_kind(const vd_inventory *inv, size_t mi) {
    const vd_member *m = &inv->m[mi];
    if (!m->staged || m->kind == MW_DIR || m->kind == MW_LINK || m->problem) return VD_RES_NONE;
    const char *base = base_of(m->address);
    if (vd_info_plist_entry(inv, mi)) return VD_RES_PLIST;
    if (!strcmp(base, "Assets.car")) return VD_RES_CAR;
    const char *pre = m->root < inv->nroots ? inv->roots[m->root].address_prefix : "";
    size_t pl = strlen(pre);
    const char *rel = strncmp(m->address, pre, pl) ? m->address : m->address + pl;
    for (const char *p = rel;;) {
        size_t l = strcspn(p, "/");
        if (l >= 4 && !memcmp(p + l - 4, ".nib", 4)) return VD_RES_NIB;
        if (!p[l]) return VD_RES_NONE;
        p += l + 1;
    }
}

/* A " Helper" app's name, as "* Helper*.app" matches it. */
static int helper_app(const char *s, size_t l) {
    if (l < 4 || memcmp(s + l - 4, ".app", 4)) return 0;
    for (size_t i = 0; i + 7 <= l - 4; i++)
        if (!memcmp(s + i, " Helper", 7)) return 1;
    return 0;
}

size_t vd_electron_runtime(const char *address, char *const *bundles, size_t n) {
    static const char fw[] = "/Contents/Frameworks/";
    for (size_t k = 0; k < n; k++) {
        size_t bl = strlen(bundles[k]);
        if (strncmp(address, bundles[k], bl) || strncmp(address + bl, fw, sizeof fw - 1)) continue;
        const char *c = address + bl + sizeof fw - 1;
        size_t l = strcspn(c, "/");
        if ((l == 28 && !memcmp(c, "Electron Framework.framework", 28)) || helper_app(c, l)) return bl;
    }
    return 0;
}

/* Sets each member's `electron`. 0, or MW_NOMEM. */
static int mark_electron(vd_inventory *inv) {
    char **b = NULL;
    size_t nb = 0;
    int rc = 0;
    for (size_t i = 0; i < inv->n && !rc; i++) {
        const char *a = inv->m[i].address, *p = strstr(a, VD_ELECTRON_FRAMEWORK);
        char end = p ? p[sizeof VD_ELECTRON_FRAMEWORK - 1] : 0;
        if (!p || p == a || (end && end != '/')) continue;
        size_t bl = (size_t)(p - a), k = 0;
        while (k < nb && (strlen(b[k]) != bl || strncmp(b[k], a, bl))) k++;
        if (k < nb) continue;
        char **nbp = realloc(b, (nb + 1) * sizeof *b);
        if (!nbp || !(nbp[nb] = strndup(a, bl))) { if (nbp) b = nbp; rc = MW_NOMEM; break; }
        b = nbp;
        nb++;
    }
    for (size_t i = 0; i < inv->n && !rc; i++) inv->m[i].electron = vd_electron_runtime(inv->m[i].address, b, nb);
    for (size_t k = 0; k < nb; k++) free(b[k]);
    free(b);
    return rc;
}

/* A resource a later check reads: *.plist (an Info.plist, or what a link named so can end at), *.nib, anything under
 * *.nib/ or *.storyboardc/, Assets.car. */
static int staged_resource(const char *rel) {
    for (const char *p = rel;;) {
        size_t l = strcspn(p, "/");
        int last = !p[l];
        if (ends_ci(p, l, ".nib") || (!last && ends_ci(p, l, ".storyboardc"))) return 1;
        if (last) return ends_ci(p, l, ".plist") || (l == 10 && !memcmp(p, "Assets.car", 10));
        p += l + 1;
    }
}

/* Writes the bytes as the stage's file NAME, *out its path. 0, MW_NOMEM or VD_STAGE_FAIL: the stage's names are
 * its own, so any failure is the stage's, never a member's. */
static int stage(bld *b, const char *name, const uint8_t *p, uint64_t n, char **out) {
    char *path = join3(b->inv->stage, "/", name);
    if (!path) return MW_NOMEM;
    int fd = open(path, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW, 0600);
    int e = fd < 0 ? errno : 0;
    while (!e && n) {
        size_t k = n > (1u << 30) ? (1u << 30) : (size_t)n;
        ssize_t w = write(fd, p, k);
        if (w <= 0) e = w == 0 ? EIO : errno;
        else { p += w; n -= (uint64_t)w; }
    }
    if (fd >= 0 && close(fd) != 0 && !e) e = errno;
    if (e) {
        fprintf(stderr, "%s: cannot write the stage: %s\n", b->tool, strerror(e));
        free(path);
        return VD_STAGE_FAIL;
    }
    *out = path;
    return 0;
}

static int stage_member(bld *b, size_t mi, int h, const uint8_t *p, uint64_t n, char **out) {
    char name[32];
    snprintf(name, sizeof name, "m%zu%s", mi, h ? "h" : "");
    return stage(b, name, p, n, out);
}

/* The image's header and load commands as the stage's file mN.lcs (mNh.lcs), zero to its length N beyond them: what
 * the load graph reads of an image staging could not lower. 0, MW_NOMEM or VD_STAGE_FAIL. */
static int stage_graph_copy(bld *b, size_t mi, int h, const uint8_t *p, uint64_t n, char **out) {
    char name[40];
    snprintf(name, sizeof name, "m%zu%s.lcs", mi, h ? "h" : "");
    uint64_t k = 32 + (uint64_t)rd32(p + 20, 0);   /* mi_malformed_64 accepted sizeofcmds within the image */
    int rc = stage(b, name, p, k, out);
    if (rc) return rc;
    if (truncate(*out, (off_t)n) != 0) {
        fprintf(stderr, "%s: cannot write the stage: %s\n", b->tool, strerror(errno));
        free(*out);
        *out = NULL;
        return VD_STAGE_FAIL;
    }
    return 0;
}

static int unread(vd_image *im, const char *check, const char *why) {
    im->unread_check = check;
    return (im->unread_why = strdup(why)) ? 0 : MW_NOMEM;
}

/* What a 64-bit image's load commands, which mi_malformed_64 accepted, say about its fixups and exports. */
static void scan_lcs(const uint8_t *p, int *chained, int *trie, int *info_exports) {
    uint32_t ncmds = rd32(p + 16, 0);
    const uint8_t *lc = p + 32;
    for (uint32_t i = 0; i < ncmds; lc += rd32(lc + 4, 0), i++) {
        uint32_t cmd = rd32(lc, 0);
        if (cmd == 0x80000034u) *chained = 1;
        else if (cmd == 0x80000033u) *trie = 1;
        else if ((cmd & 0x7fffffffu) == 0x22u && rd32(lc + 4, 0) >= 48 && rd32(lc + 44, 0))   /* export_size */
            *info_exports = 1;
    }
}

/* The refusal md_declassify_buf printed, its lines joined by "; ", each without a leading "ERROR: ". */
static char *refusal(const char *raw) {
    size_t n = strlen(raw);
    char *s = malloc(2 * n + 64), *q = s;
    if (!s) return NULL;
    for (const char *p = raw; *p;) {
        size_t l = strcspn(p, "\n");
        if (!strncmp(p, "ERROR: ", 7) && l >= 7) { p += 7; l -= 7; }
        while (l && (p[l - 1] == ' ' || p[l - 1] == '\r')) l--;
        if (l) {
            if (q != s) { *q++ = ';'; *q++ = ' '; }
            memcpy(q, p, l);
            q += l;
        }
        p += strcspn(p, "\n");
        if (*p) p++;
    }
    if (q == s) strcpy(s, "the classic lowering refused it");
    else *q = '\0';
    return s;
}

/* md_declassify_buf over buf, its standard output discarded and its standard error, where a refusal is said, kept
 * in why[0..whysz). The verdict is single-threaded, so nothing else writes while the two are redirected. */
static int declassify_quietly(uint8_t *buf, size_t n, size_t cap, size_t *outn, char *why, size_t whysz) {
    int pfd[2], so = -1, se = -1, null = -1, rc, err = 0;
    fflush(stdout);
    fflush(stderr);
    if (pipe(pfd) != 0) return VD_STAGE_FAIL;   /* errno is pipe's */
    if (fcntl(pfd[0], F_SETFL, O_NONBLOCK) != 0 || fcntl(pfd[1], F_SETFL, O_NONBLOCK) != 0 ||
        (null = open("/dev/null", O_WRONLY)) < 0 || (so = dup(1)) < 0 || (se = dup(2)) < 0 ||
        dup2(null, 1) < 0 || dup2(pfd[1], 2) < 0) {
        err = errno;
        rc = VD_STAGE_FAIL;
    }
    else {
        rc = md_declassify_buf(buf, n, cap, outn, NULL);
        fflush(stdout);
        fflush(stderr);
    }
    if ((so >= 0 && dup2(so, 1) < 0) || (se >= 0 && dup2(se, 2) < 0)) {
        if (!err) err = errno;
        rc = VD_STAGE_FAIL;
    }
    clearerr(stdout);
    clearerr(stderr);
    ssize_t k = read(pfd[0], why, whysz - 1);
    why[k > 0 ? k : 0] = '\0';
    close(pfd[0]); close(pfd[1]);
    if (so >= 0) close(so);
    if (se >= 0) close(se);
    if (null >= 0) close(null);
    errno = err;
    return rc;
}

/* mi_malformed_64 on an image's header and load commands, which it reads through their structs: a stored zip
 * member's bytes sit at whatever offset the zip gave them, so unaligned ones are judged in an aligned copy. Its
 * bounds read nothing past 32 + sizeofcmds, so the copy stops there. -1 when out of memory. */
static int malformed_lcs(const uint8_t *p, uint64_t n) {
    if (((uintptr_t)p & 7) == 0) return mi_malformed_64(p, (size_t)n);
    uint64_t k = 32 + (uint64_t)rd32(p + 20, 0);
    if (k > n) k = n;
    uint8_t *a = malloc((size_t)k);
    if (!a) return -1;
    memcpy(a, p, (size_t)k);
    int r = mi_malformed_64(a, (size_t)k);
    free(a);
    return r;
}

/* Whether ADDRESS lies in an Electron app's runtime: 2 when Electron Framework.framework is named or already seen
 * beside it, 1 when it lies in a "* Helper*.app" whose bundle has not yet shown Electron Framework.framework (deferred
 * until mark_electron sees every walked member, identically across disk, archives, NFD paths and member limits), else 0. */
static int runtime_hint(const bld *b, const char *address) {
    static const char fw[] = "/Contents/Frameworks/";
    const char *p = address;
    int deferred = 0;
    while ((p = strstr(p, fw)) != NULL) {
        if (p == address) { p += sizeof fw - 1; continue; }
        const char *c = p + sizeof fw - 1;
        size_t l = strcspn(c, "/");
        if (l == 28 && !memcmp(c, "Electron Framework.framework", 28)) return 2;
        if (helper_app(c, l)) {
            size_t bl = (size_t)(p - address);
            for (size_t i = 0; i < b->inv->n; i++) {
                const char *a = b->inv->m[i].address;
                if (!strncmp(a, address, bl) &&
                    !strncmp(a + bl, VD_ELECTRON_FRAMEWORK, sizeof VD_ELECTRON_FRAMEWORK - 1)) {
                    char end = a[bl + sizeof VD_ELECTRON_FRAMEWORK - 1];
                    if (!end || end == '/') return 2;
                }
            }
            deferred = 1;
        }
        p = c;
    }
    return deferred;
}

static int has_deferred(const bld *b, size_t mi, int h) {
    for (size_t i = 0; i < b->ndef; i++)
        if (b->def[i].mi == mi && b->def[i].h == h) return 1;
    return 0;
}

static int defer_image(bld *b, size_t mi, int h, const uint8_t *p, uint64_t n) {
    char name[40], *raw = NULL;
    snprintf(name, sizeof name, "m%zu%s.raw", mi, h ? "h" : "");
    int rc = stage(b, name, p, n, &raw);
    if (rc) return rc;
    if (b->ndef == b->cap_def) {
        size_t cap = b->cap_def ? b->cap_def * 2 : 16;
        deferred_img *nd = realloc(b->def, cap * sizeof *nd);
        if (!nd) { unlink(raw); free(raw); return MW_NOMEM; }
        b->def = nd;
        b->cap_def = cap;
    }
    b->def[b->ndef++] = (deferred_img){ mi, h, raw, n };
    return 0;
}

/* Normal staging of a validated 64-bit x86_64 image: classic lowering if chained, else verbatim copy. */
static int stage_image_normal(bld *b, size_t mi, int h, const uint8_t *p, uint64_t n) {
    vd_member *m = &b->inv->m[mi];
    vd_image *im = &m->img[h];
    char **out = h ? &m->staged_h : &m->staged;
    int chained = 0, trie = 0, info_exports = 0;
    scan_lcs(p, &chained, &trie, &info_exports);
    im->exports_trie_only = trie && !info_exports;
    if (!chained) return stage_member(b, mi, h, p, n, out);
    uint8_t *buf = calloc((size_t)n + MDCL_SLACK, 1);
    if (!buf) return MW_NOMEM;
    memcpy(buf, p, (size_t)n);
    char why[2048];
    size_t outn = 0;
    int rc = declassify_quietly(buf, (size_t)n, (size_t)n + MDCL_SLACK, &outn, why, sizeof why);
    if (rc == MDCL_CONVERTED) {
        size_t nlcs = 32 + (size_t)rd32(p + 20, 0);   /* mi_malformed_64 accepted sizeofcmds within the image */
        im->lowered = 1;
        if (!(im->found_lcs = malloc(nlcs))) rc = MW_NOMEM;
        else {
            memcpy(im->found_lcs, p, nlcs);
            im->nfound_lcs = nlcs;
            rc = stage_member(b, mi, h, buf, outn, out);
        }
    } else if (rc == MDCL_PASSTHROUGH) {
        rc = stage_member(b, mi, h, p, n, out);
    } else if (rc == MDCL_REFUSED || rc == MDCL_NOT_MACHO) {
        char *r = rc == MDCL_REFUSED ? refusal(why) : NULL;
        rc = rc == MDCL_NOT_MACHO ? unread(im, "format", "malformed load commands")
           : r ? unread(im, "chained-fixups", r) : MW_NOMEM;
        free(r);
        if (!rc && im->unread_check && !strcmp(im->unread_check, "chained-fixups"))
            rc = stage_graph_copy(b, mi, h, p, n, &im->graph_copy);
    } else if (rc == MDCL_ERROR) {
        rc = MW_NOMEM;
    } else if (rc == VD_STAGE_FAIL) {
        fprintf(stderr, "%s: cannot set up the lowering's output: %s\n", b->tool, strerror(errno));
    }
    free(buf);
    return rc;
}

/* Stages member MI's x86_64 image (H: its x86_64h one) as mN (mNh): a chained image as its classic lowering, and
 * none whose load commands are malformed or whose lowering is refused, which is recorded as unread instead. */
static int stage_image(bld *b, size_t mi, int h, const uint8_t *p, uint64_t n) {
    vd_member *m = &b->inv->m[mi];
    vd_image *im = &m->img[h];
    int bad = n < 32 || n > SIZE_MAX - MDCL_SLACK || rd32(p, 0) != 0xfeedfacfu ? 1 : malformed_lcs(p, n);
    if (bad < 0) return MW_NOMEM;
    if (bad) return unread(im, "format", "malformed load commands");
    if (b->electron_left_out) {
        int hint = runtime_hint(b, m->address);
        if (hint == 2) {
            if (h == 0) return stage_graph_copy(b, mi, h, p, n, &im->graph_copy);
            return 0;
        }
        if (hint == 1) return defer_image(b, mi, h, p, n);
    }
    return stage_image_normal(b, mi, h, p, n);
}

/* Resolves deferred "* Helper*.app" images once mark_electron knows every Electron bundle in the walk. */
static int resolve_deferred(bld *b) {
    int rc = 0;
    for (size_t i = 0; i < b->ndef && !rc; i++) {
        const deferred_img *d = &b->def[i];
        int fd = open(d->raw_path, O_RDONLY);
        uint8_t *buf = fd >= 0 ? malloc((size_t)(d->size ? d->size : 1)) : NULL;
        uint64_t got = 0;
        int err = fd < 0 ? errno : !buf ? ENOMEM : 0;
        while (!err && got < d->size) {
            size_t want = (size_t)(d->size - got > (1u << 30) ? (1u << 30) : d->size - got);
            ssize_t r = read(fd, buf + got, want);
            if (r < 0 && errno == EINTR) continue;
            if (r <= 0) err = r ? errno : EIO;
            else got += (uint64_t)r;
        }
        if (fd >= 0) close(fd);
        unlink(d->raw_path);
        if (err) {
            free(buf);
            if (err == ENOMEM) rc = MW_NOMEM;
            else {
                fprintf(stderr, "%s: cannot read the stage: %s\n", b->tool, strerror(err));
                rc = VD_STAGE_FAIL;
            }
            break;
        }
        if (b->inv->m[d->mi].electron) {
            if (d->h == 0) rc = stage_graph_copy(b, d->mi, 0, buf, d->size, &b->inv->m[d->mi].img[0].graph_copy);
        } else {
            rc = stage_image_normal(b, d->mi, d->h, buf, d->size);
        }
        free(buf);
    }
    return rc;
}

static int new_root(bld *b, const char *prefix, const char *address, size_t *idx) {
    vd_inventory *inv = b->inv;
    if (inv->nroots == b->cap_r) {
        size_t cap = b->cap_r ? b->cap_r * 2 : 16;
        vd_root *nr = realloc(inv->roots, cap * sizeof *nr);
        if (!nr) return MW_NOMEM;
        inv->roots = nr;
        b->cap_r = cap;
    }
    vd_root *r = &inv->roots[inv->nroots];
    r->address_prefix = strdup(prefix);
    r->address = address ? strdup(address) : NULL;
    if (!r->address_prefix || (address && !r->address)) {
        free(r->address_prefix); free(r->address);
        return MW_NOMEM;
    }
    *idx = inv->nroots++;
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

static char *renamed(const bld *b, const char *s) {
    return s ? (b->rename ? join3(b->rename, s, "") : strdup(s)) : NULL;
}

static int visit(const mw_member *mm, void *ctx) {
    bld *b = ctx;
    if (b->also) {
        int arc = b->also(mm, b->also_ctx);
        if (arc) { b->also_rc = arc; return arc; }
    }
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
    m->address = renamed(b, mm->address);
    m->problem = mm->problem ? strdup(mm->problem) : NULL;
    m->link_target = renamed(b, mm->link_target);
    m->link_hops = mm->link_hops;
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
    while (b->nstk && !belongs(m->address, &b->stk[b->nstk - 1])) b->nstk--;
    const cont *c = b->nstk ? &b->stk[b->nstk - 1] : NULL;
    size_t root = b->input_root;
    const char *rel;
    if (c) {
        m->parent = c->member;
        m->in_ar = c->kind == MW_AR || c->in_ar;
        root = c->root;
        rel = m->address + c->alen + 1;
    } else if (!b->input_dir) {
        rel = m->address;
    } else {
        size_t il = strlen(b->input_addr);
        rel = m->address[il] == '/' ? m->address + il + 1 : "";
    }
    m->root = root;

    uint32_t ft = 0;
    if ((m->kind == MW_MACHO || m->kind == MW_SLICE) &&
        macho_header(mm->data, mm->size, &m->cputype, &m->cpusubtype, &ft) == 0) {
        m->x86_64h = m->cputype == CPU_X86_64 && (m->cpusubtype & SUB_MASK) == SUB_X86_64_H;
        if (m->kind == MW_MACHO) m->filetype = ft;
    }
    int stageable = !m->problem && !m->in_ar && !vd_bundle_out_of_scope(m->address);
    int image_ft = ft != MH_OBJECT_ && ft != MH_DSYM_ && ft != MH_KEXT_;
    rc = 0;

    if ((m->kind == MW_ZIP || m->kind == MW_ASAR || m->kind == MW_FAT || m->kind == MW_AR) && !m->problem) {
        if (b->nstk == b->cap_stk) {
            size_t cap = b->cap_stk ? b->cap_stk * 2 : 16;
            cont *ns = realloc(b->stk, cap * sizeof *ns);
            if (!ns) return MW_NOMEM;
            b->stk = ns;
            b->cap_stk = cap;
        }
        cont *k = &b->stk[b->nstk];
        k->addr = m->address;
        k->alen = strlen(m->address);
        k->kind = m->kind;
        k->member = mi;
        k->in_ar = m->in_ar;
        k->root = root;
        k->stage = m->kind == MW_FAT && stageable;
        if (m->kind == MW_ZIP || m->kind == MW_ASAR) {
            char *prefix = join3(m->address, "!", "");
            if (!prefix) return MW_NOMEM;
            rc = new_root(b, prefix, m->address, &k->root);
            free(prefix);
        }
        b->nstk++;
    } else if (c && c->kind == MW_FAT && m->kind == MW_SLICE) {
        vd_member *fat = &inv->m[c->member];
        int is_main = !strcmp(rel, "x86_64"), is_h = !strcmp(rel, "x86_64h");
        if (!fat->filetype || is_main) fat->filetype = ft;
        if ((is_main || is_h) && c->stage && !m->problem && mm->data && image_ft)
            rc = stage_image(b, c->member,
                             !is_main && (fat->staged || fat->img[0].unread_check || fat->img[0].graph_copy ||
                                          has_deferred(b, c->member, 0)),
                             mm->data, mm->size);
    } else if (stageable && !(c && (c->kind == MW_FAT || c->kind == MW_AR)) && mm->data) {
        if (m->kind == MW_MACHO && m->cputype == CPU_X86_64 && image_ft && m->filetype)
            rc = stage_image(b, mi, 0, mm->data, mm->size);
        else if (m->kind == MW_OPAQUE && staged_resource(rel))
            rc = stage_member(b, mi, 0, mm->data, mm->size, &m->staged);
    }
    return rc;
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

const char *vd_address_of(const vd_inventory *inv, const char *host_path, char *buf, size_t bufsz) {
    const ix *x = inv->index;
    ix_ent key = { host_path, 0, 0 };
    const ix_ent *e = x ? bsearch(&key, x->e, x->n, sizeof *x->e, ix_cmp) : NULL;
    return e ? vd_image_address(inv, e->m, e->h, buf, bufsz) : NULL;
}

const char *vd_image_address(const vd_inventory *inv, size_t mi, int h, char *buf, size_t bufsz) {
    const vd_member *m = &inv->m[mi];
    int both = m->staged_h || m->img[1].unread_check;
    int n = snprintf(buf, bufsz, "%s%s", m->address, h ? "!x86_64h" : both ? "!x86_64" : "");
    return n >= 0 && (size_t)n < bufsz ? buf : NULL;
}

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

static void remove_stage(const char *path) {
    DIR *d = opendir(path);
    if (d) {
        struct dirent *e;
        while ((e = readdir(d))) {
            if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
            char *p = join3(path, "/", e->d_name);
            if (p) { unlink(p); free(p); }
        }
        closedir(d);
    }
    rmdir(path);
}

void vd_inventory_free(vd_inventory *inv) {
    if (!inv) return;
    if (inv->stage) remove_stage(inv->stage);
    for (size_t i = 0; i < inv->n; i++) {
        vd_member *m = &inv->m[i];
        free(m->address); free(m->problem); free(m->link_target); free(m->staged); free(m->staged_h);
        free(m->img[0].unread_why); free(m->img[1].unread_why);
        free(m->img[0].found_lcs); free(m->img[1].found_lcs);
        free(m->img[0].graph_copy); free(m->img[1].graph_copy);
    }
    for (size_t r = 0; r < inv->nroots; r++) { free(inv->roots[r].address_prefix); free(inv->roots[r].address); }
    if (inv->index) free(((ix *)inv->index)->e);
    free(inv->index);
    free(inv->m); free(inv->roots); free(inv->inputs); free(inv->stage);
    memset(inv, 0, sizeof *inv);
}

/* For each INPUT whose name another INPUT shares, "#N:", N its position from 1; NULL for the rest. Prefixing can
 * make a name equal another INPUT's literal one, which is then prefixed too, until every name is unique. */
static int input_prefixes(const char *const *inputs, int n, char **prefix) {
    char **names = calloc((size_t)n, sizeof *names);
    int rc = names ? 0 : MW_NOMEM;
    for (int i = 0; i < n && !rc; i++) {
        char *buf;
        const char *dir, *name;
        int s = vd_split_input(inputs[i], &buf, &dir, &name);
        if (s < 0) rc = MW_NOMEM;
        else if (s == 0) { names[i] = strdup(name); free(buf); if (!names[i]) rc = MW_NOMEM; }
    }
    char *hit = rc ? NULL : calloc(n ? (size_t)n : 1, 1);
    if (!rc && !hit) rc = MW_NOMEM;
    for (int changed = 1; changed && !rc;) {
        changed = 0;
        for (int i = 0; i < n; i++) {
            hit[i] = 0;
            for (int j = 0; j < n && !prefix[i] && names[i]; j++)
                if (i != j && names[j] && !strcmp(names[i], names[j])) hit[i] = 1;
        }
        for (int i = 0; i < n && !rc; i++) {
            if (!hit[i]) continue;
            char p[32];
            snprintf(p, sizeof p, "#%d:", i + 1);
            char *nn = join3(p, names[i], "");
            if (!nn || !(prefix[i] = strdup(p))) { free(nn); rc = MW_NOMEM; break; }
            free(names[i]);
            names[i] = nn;
            changed = 1;
        }
    }
    free(hit);
    for (int i = 0; names && i < n; i++) free(names[i]);
    free(names);
    return rc;
}

int vd_inventory_build_opts(const char *const *inputs, int n, const mw_limits *lim, const vd_inventory_opts *o,
                            vd_inventory *out) {
    memset(out, 0, sizeof *out);
    bld b;
    memset(&b, 0, sizeof b);
    b.inv = out;
    b.tool = o && o->tool && *o->tool ? o->tool : "drydock-verdict";
    b.electron_left_out = o ? o->electron_left_out : 0;
    b.also = o ? o->also : NULL;
    b.also_ctx = o ? o->also_ctx : NULL;
    const char *tmp = getenv("TMPDIR");
    char *tmpl = join3(tmp && *tmp ? tmp : "/tmp", "/", "drydock-verdict.XXXXXX");
    if (!tmpl) return MW_NOMEM;
    if (!mkdtemp(tmpl)) {
        fprintf(stderr, "%s: cannot make the stage in %s: %s\n", b.tool, tmp && *tmp ? tmp : "/tmp", strerror(errno));
        free(tmpl);
        return VD_STAGE_FAIL;
    }
    out->stage = realpath(tmpl, NULL);
    if (!out->stage) { rmdir(tmpl); free(tmpl); return VD_STAGE_FAIL; }
    free(tmpl);
    char **prefix = calloc(n ? (size_t)n : 1, sizeof *prefix);
    if (!(out->inputs = calloc(n ? (size_t)n : 1, sizeof *out->inputs)) || !prefix) { free(prefix); return MW_NOMEM; }
    int rc = input_prefixes(inputs, n, prefix);
    mw_replacement *replacements = NULL;
    size_t nr = o ? o->nreplace : 0;
    if (!rc && nr) {
        if (!o->replace || !(replacements = calloc(nr, sizeof *replacements))) rc = MW_NOMEM;
        for (size_t i = 0; i < nr && rc == MW_OK; i++) {
            replacements[i] = o->replace[i];
            replacements[i].file = realpath(o->replace[i].file, NULL);
            if (!replacements[i].file) rc = MW_UNREADABLE;
        }
    }
    int cwd = rc ? -1 : open(".", O_RDONLY);
    if (!rc && cwd < 0) rc = MW_UNREADABLE;
    for (int i = 0; i < n && rc == MW_OK; i++) {
        char *buf;
        const char *dir, *name;
        b.input = (size_t)i;
        b.input_root = VD_NONE;
        b.rename = prefix[i];
        out->bad_input = (size_t)i;
        int s = vd_split_input(inputs[i], &buf, &dir, &name);
        if (s < 0) { rc = MW_NOMEM; break; }
        if (s > 0 || (dir && chdir(dir) != 0)) { free(buf); rc = MW_UNREADABLE; break; }
        rc = mw_walk_replacing(name, lim, replacements, nr, visit, &b);
        if (b.also_rc) rc = VD_ALSO_STOP;
        free(buf);
        if (fchdir(cwd) != 0 && rc == MW_OK) rc = MW_UNREADABLE;
        b.nstk = 0;
        if (rc == MW_OK && b.input_root == VD_NONE) rc = MW_UNREADABLE;
        out->ninputs = (size_t)i + (rc == MW_OK);
    }
    if (cwd >= 0) close(cwd);
    for (int i = 0; i < n; i++) free(prefix[i]);
    free(prefix);
    free(b.stk);
    for (size_t i = 0; i < nr && replacements; i++) {
        o->replace[i].used = replacements[i].used;
        o->replace[i].alias_used = replacements[i].alias_used;
        o->replace[i].original_present = replacements[i].original_present;
        memcpy(o->replace[i].original_sha256, replacements[i].original_sha256, 32);
        memcpy(o->replace[i].replacement_sha256, replacements[i].replacement_sha256, 32);
        free((char *)replacements[i].file);
    }
    free(replacements);
    if (rc == MW_OK) rc = mark_electron(out);
    if (rc == MW_OK) rc = resolve_deferred(&b);
    for (size_t i = 0; i < b.ndef; i++) { unlink(b.def[i].raw_path); free(b.def[i].raw_path); }
    free(b.def);
    if (rc == MW_OK) rc = build_index(out);
    return rc;
}

int vd_inventory_build(const char *const *inputs, int n, const mw_limits *lim, vd_inventory *out) {
    return vd_inventory_build_opts(inputs, n, lim, NULL, out);
}
