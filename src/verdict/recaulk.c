/* platform: strdup and lstat under -std=c99: _XOPEN_SOURCE on glibc, _DARWIN_C_SOURCE keeps the rest visible on a
 * Mac */
#define _XOPEN_SOURCE 700
#define _DARWIN_C_SOURCE
#include "recaulk.h"

#include <CommonCrypto/CommonDigest.h>
#include <dirent.h>
#include <fcntl.h>
#include <mach-o/fat.h>
#include <mach-o/loader.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "exports.h"
#include "fat.h"
#include "image.h"
#include "ordinals.h"

typedef struct { char *provider, *install; } rk_dylib;
typedef struct { const char *symbol; size_t d; } rk_row;   /* symbol points into its own allocation */

struct vd_recaulk {
    rk_dylib *d; size_t nd, capd;
    rk_row *row; size_t nrow, caprow;
    char **syms; size_t nsyms, capsyms;
    char sha[65];
};

static int grow(void **v, size_t *cap, size_t n, size_t each) {
    if (n < *cap) return 0;
    size_t c = *cap ? *cap * 2 : 16;
    void *p = realloc(*v, c * each);
    if (!p) return -1;
    *v = p;
    *cap = c;
    return 0;
}

static int read_file(const char *path, uint8_t **out, size_t *n) {
    int fd = open(path, O_RDONLY | O_NONBLOCK);
    struct stat st;
    if (fd < 0) return -1;
    if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode)) { close(fd); return -1; }
    uint8_t *b = malloc((size_t)st.st_size + 1);
    size_t got = 0;
    if (!b) { close(fd); return -1; }
    while (got < (size_t)st.st_size) {
        ssize_t k = read(fd, b + got, (size_t)st.st_size - got);
        if (k <= 0) break;
        got += (size_t)k;
    }
    close(fd);
    *out = b;
    *n = got;
    return 0;
}

typedef struct { const char *id; } id_ctx;
static int id_lc(const struct load_command *lc, void *ctx) {
    id_ctx *c = ctx;
    if (lc->cmd == LC_ID_DYLIB) c->id = mo_lc_str_at(lc, ((const struct dylib_command *)lc)->dylib.name.offset);
    return c->id != NULL;
}

/* The x86_64 image in buf: 1 with *im when it is a dylib, else 0. */
static int x86_64_dylib(uint8_t *buf, size_t n, mi_image *im) {
    uint32_t magic;
    if (n < sizeof magic) return 0;
    memcpy(&magic, buf, sizeof magic);
    if (magic == FAT_MAGIC || magic == FAT_CIGAM) {
        uint32_t narch;
        int swapped;
        if (mfat_parse(buf, n, &narch, &swapped) != 0) return 0;
        for (uint32_t i = 0; i < narch; i++) {
            mfat_arch a;
            mfat_get(buf, swapped, i, &a);
            if (a.cputype == CPU_TYPE_X86_64 && mi_wrap(buf + a.offset, a.size, im) == 0)
                return im->hdr->filetype == MH_DYLIB;
        }
        return 0;
    }
    if (magic != MH_MAGIC_64 || mi_wrap(buf, n, im) != 0) return 0;
    return im->hdr->cputype == CPU_TYPE_X86_64 && im->hdr->filetype == MH_DYLIB;
}

typedef struct { vd_recaulk *r; size_t d; int oom; } ex_ctx;
static void ex_row(const mexp_row *row, void *ctx) {
    ex_ctx *c = ctx;
    if (c->oom || (strcmp(row->arch, "-") && strcmp(row->arch, "x86_64"))) return;   /* "-": a thin x86_64 image */
    vd_recaulk *r = c->r;
    char *s = strdup(row->symbol);
    if (!s || grow((void **)&r->syms, &r->capsyms, r->nsyms, sizeof *r->syms) ||
        grow((void **)&r->row, &r->caprow, r->nrow, sizeof *r->row)) { free(s); c->oom = 1; return; }
    r->syms[r->nsyms++] = s;
    r->row[r->nrow].symbol = s;
    r->row[r->nrow++].d = c->d;
}

static int name_cmp(const void *a, const void *b) { return strcmp(*(char *const *)a, *(char *const *)b); }

/* Reads each dylib under DIR (its path under lib/ is REL), in bytewise order of names; links are not followed. */
static int scan(vd_recaulk *r, const char *dir, const char *rel, const char *tool) {
    DIR *d = opendir(dir);
    if (!d) return 4;
    char **names = NULL;
    size_t n = 0, cap = 0;
    int rc = 0;
    struct dirent *e;
    while ((e = readdir(d))) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
        if (grow((void **)&names, &cap, n, sizeof *names) || !(names[n] = strdup(e->d_name))) { rc = 4; break; }
        n++;
    }
    closedir(d);
    if (n) qsort(names, n, sizeof *names, name_cmp);
    for (size_t i = 0; i < n && !rc; i++) {
        size_t pl = strlen(dir) + strlen(names[i]) + 2, rl = strlen(rel) + strlen(names[i]) + 2;
        char *p = malloc(pl), *q = malloc(rl);
        struct stat st;
        if (!p || !q) { free(p); free(q); rc = 4; break; }
        snprintf(p, pl, "%s/%s", dir, names[i]);
        snprintf(q, rl, "%s%s%s", rel, *rel ? "/" : "", names[i]);
        if (lstat(p, &st) == 0 && S_ISDIR(st.st_mode)) rc = scan(r, p, q, tool);
        else if (lstat(p, &st) == 0 && S_ISREG(st.st_mode)) {
            uint8_t *buf;
            size_t bn;
            mi_image im;
            if (read_file(p, &buf, &bn) == 0) {
                if (x86_64_dylib(buf, bn, &im)) {
                    id_ctx ic = { NULL };
                    mi_each_lc(&im, id_lc, &ic);
                    size_t vl = strlen(q) + sizeof "@recaulk@/lib/";
                    char *prov = malloc(vl), *inst = ic.id ? strdup(ic.id) : NULL;
                    ex_ctx ec = { r, r->nd, 0 };
                    if (!prov || (ic.id && !inst) || grow((void **)&r->d, &r->capd, r->nd, sizeof *r->d)) {
                        free(prov); free(inst); rc = 4;
                    } else {
                        snprintf(prov, vl, "@recaulk@/lib/%s", q);
                        r->d[r->nd].provider = prov;
                        r->d[r->nd++].install = inst;
                        int x = mexp_report(buf, bn, ex_row, &ec);
                        if (ec.oom) rc = 4;
                        else if (x != MEXP_OK) fprintf(stderr, "%s: --recaulk: lib/%s: its exports cannot be read\n", tool, q);
                    }
                }
                free(buf);
            }
        }
        free(p);
        free(q);
    }
    for (size_t i = 0; i < n; i++) free(names[i]);
    free(names);
    return rc;
}

static int row_cmp(const void *a, const void *b) {
    const rk_row *x = a, *y = b;
    int c = strcmp(x->symbol, y->symbol);
    return c ? c : (x->d > y->d) - (x->d < y->d);
}

int vd_recaulk_open_tool(const char *dir, const char *tool, vd_recaulk **out) {
    if (!tool || !*tool) tool = "drydock-verdict";
    vd_recaulk *r = calloc(1, sizeof *r);
    size_t l = strlen(dir) + 5;
    char *lib = malloc(l);
    if (!r || !lib) { free(r); free(lib); return 4; }
    snprintf(lib, l, "%s/lib", dir);
    int rc = scan(r, lib, "", tool);
    free(lib);
    if (rc || !r->nd) {
        fprintf(stderr, "%s: --recaulk %s: %s\n", tool, dir, rc ? "cannot be read" : "holds no dylib under lib/");
        vd_recaulk_free(r);
        return 4;
    }
    if (r->nrow) qsort(r->row, r->nrow, sizeof *r->row, row_cmp);
    /* The digest is over "PROVIDER\tSYMBOL\n" rows sorted by provider then symbol, each once. */
    rk_row *byd = malloc((r->nrow ? r->nrow : 1) * sizeof *byd);
    if (!byd) { vd_recaulk_free(r); return 4; }
    memcpy(byd, r->row, r->nrow * sizeof *byd);
    size_t *order = malloc(r->nd * sizeof *order);
    if (!order) { free(byd); vd_recaulk_free(r); return 4; }
    for (size_t d = 0; d < r->nd; d++) order[d] = d;
    for (size_t a = 1; a < r->nd; a++)   /* by provider, bytewise: a handful of dylibs */
        for (size_t b = a; b > 0 && strcmp(r->d[order[b - 1]].provider, r->d[order[b]].provider) > 0; b--) {
            size_t t = order[b]; order[b] = order[b - 1]; order[b - 1] = t;
        }
    CC_SHA256_CTX c;
    CC_SHA256_Init(&c);
    for (size_t k = 0; k < r->nd; k++)
        for (size_t i = 0, d = order[k]; i < r->nrow; i++) {
            if (byd[i].d != d || (i && byd[i - 1].d == d && !strcmp(byd[i - 1].symbol, byd[i].symbol))) continue;
            CC_SHA256_Update(&c, r->d[d].provider, (CC_LONG)strlen(r->d[d].provider));
            CC_SHA256_Update(&c, "\t", 1);
            CC_SHA256_Update(&c, byd[i].symbol, (CC_LONG)strlen(byd[i].symbol));
            CC_SHA256_Update(&c, "\n", 1);
        }
    free(byd);
    free(order);
    unsigned char h[32];
    CC_SHA256_Final(h, &c);
    for (int i = 0; i < 32; i++) snprintf(r->sha + 2 * i, 3, "%02x", h[i]);
    *out = r;
    return 0;
}

int vd_recaulk_open(const char *dir, vd_recaulk **out) {
    return vd_recaulk_open_tool(dir, NULL, out);
}

const char *vd_recaulk_provider(const vd_recaulk *r, const char *symbol) {
    size_t lo = 0, hi = r->nrow;
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        if (strcmp(r->row[mid].symbol, symbol) < 0) lo = mid + 1; else hi = mid;
    }
    return lo < r->nrow && !strcmp(r->row[lo].symbol, symbol) ? r->d[r->row[lo].d].provider : NULL;
}

const char *vd_recaulk_exports_sha256(const vd_recaulk *r) { return r->sha; }
size_t vd_recaulk_dylibs(const vd_recaulk *r) { return r->nd; }

const char *vd_recaulk_install_name(const vd_recaulk *r, const char *provider) {
    for (size_t i = 0; i < r->nd; i++)
        if (!strcmp(r->d[i].provider, provider)) return r->d[i].install;
    return NULL;
}

void vd_recaulk_free(vd_recaulk *r) {
    if (!r) return;
    for (size_t i = 0; i < r->nd; i++) { free(r->d[i].provider); free(r->d[i].install); }
    for (size_t i = 0; i < r->nsyms; i++) free(r->syms[i]);
    free(r->d);
    free(r->row);
    free(r->syms);
    free(r);
}
