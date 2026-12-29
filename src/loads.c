/* loads.c -- the load-graph resolver. See loads.h. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <limits.h>
#include <fcntl.h>
#include <unistd.h>
#include <regex.h>
#include <dirent.h>
#include <sys/stat.h>
#include <mach-o/loader.h>
#include <mach-o/nlist.h>
#include <mach-o/fat.h>
#ifdef __APPLE__
#include <mach-o/dyld.h>
#endif

#include "loads.h"
#include "image.h"
#include "fat.h"
#include "ordinals.h"
#include "exports.h"
#include "imports.h"
#include "gz.h"
#include "arch_names.h"
#include "mach_compat.h"

#define WHAT "drydock-macho-rewrite loads"

/* C++ runtime machinery: shipyard's cxxabi-machinery.txt, verbatim. */
#define MLD_MACHINERY_ERE "^(___cxa_|___gxx_personality|___dynamic_cast|__Unwind_|__ZT[ISV]St9exception|__ZNSt9exception|__ZT[ISV]N10__cxxabiv1)"

static char *dup_n(const char *s, size_t n) {
    char *p = malloc(n + 1);
    if (p) { memcpy(p, s, n); p[n] = '\0'; }
    return p;
}
static char *dup_s(const char *s) { return dup_n(s, strlen(s)); }

static int grow(void **v, size_t *cap, size_t n, size_t each) {
    if (n < *cap) return 0;
    size_t c = *cap ? *cap * 2 : 16;
    void *p = realloc(*v, c * each);
    if (!p) return -1;
    *v = p; *cap = c;
    return 0;
}

/* A FIFO is read to end of file, but no further than this. */
#define MLD_FIFO_MAX ((size_t)1 << 30)

/* The whole of `path`: a regular file, or a FIFO read to end of file so it is read once (at most MLD_FIFO_MAX
 * bytes). Any other kind (a device such as /dev/zero, a directory) is refused. */
static int read_whole(const char *path, uint8_t **out, size_t *outlen) {
    int fd = open(path, O_RDONLY);
    struct stat st;
    if (fd < 0) return -1;
    if (fstat(fd, &st) != 0 || st.st_size < 0) { close(fd); return -1; }
    int fifo = S_ISFIFO(st.st_mode);
    if (!S_ISREG(st.st_mode) && !fifo) { close(fd); return -1; }
    size_t cap = fifo ? 65536 : (size_t)st.st_size + 1, off = 0;
    uint8_t *buf = malloc(cap);
    if (!buf) { close(fd); return -1; }
    for (;;) {
        if (off == cap) {
            if (cap > SIZE_MAX / 2 || (fifo && cap >= MLD_FIFO_MAX)) { free(buf); close(fd); return -1; }
            uint8_t *bigger = realloc(buf, cap * 2);
            if (!bigger) { free(buf); close(fd); return -1; }
            buf = bigger; cap *= 2;
        }
        ssize_t n = read(fd, buf + off, cap - off);
        if (n < 0) { free(buf); close(fd); return -1; }
        if (n == 0) break;
        off += (size_t)n;
    }
    close(fd);
    *out = buf; *outlen = off;
    return 0;
}

/* ---- the floor table ------------------------------------------------------ */

typedef struct { const char *path, *install; int machinery; size_t d0, nd, r0, nr; } fl_image;
typedef struct { const char *path, *a, *b; size_t seq, img; } fl_rec;   /* dep: a=kind b=name; rpath: a; alias: a=target */

struct mld_floor {
    char *text;
    fl_image *img; size_t nimg;
    fl_rec *dep; size_t ndep;
    fl_rec *rp; size_t nrp;
    fl_rec *al; size_t nal;
};

static int img_cmp(const void *a, const void *b) {
    return strcmp(((const fl_image *)a)->path, ((const fl_image *)b)->path);
}
static int rec_path_cmp(const void *a, const void *b) {
    return strcmp(((const fl_rec *)a)->path, ((const fl_rec *)b)->path);
}
static int rec_img_cmp(const void *a, const void *b) {
    const fl_rec *x = a, *y = b;
    if (x->img != y->img) return x->img < y->img ? -1 : 1;
    return x->seq < y->seq ? -1 : x->seq > y->seq;
}

static long floor_image(const mld_floor *f, const char *path) {
    fl_image key;
    key.path = path;
    const fl_image *hit = f->img ? bsearch(&key, f->img, f->nimg, sizeof key, img_cmp) : NULL;
    return hit ? (long)(hit - f->img) : -1;
}

static long floor_lookup(const mld_floor *f, const char *path) {
    long i = floor_image(f, path);
    if (i >= 0 || !f->al) return i;
    fl_rec key;
    key.path = path;
    const fl_rec *a = bsearch(&key, f->al, f->nal, sizeof key, rec_path_cmp);
    return a ? (long)a->img : -1;
}

void mld_floor_free(mld_floor *f) {
    if (!f) return;
    free(f->text); free(f->img); free(f->dep); free(f->rp); free(f->al);
    free(f);
}

static int floor_bad(mld_floor *f, const char *path, size_t line, const char *why) {
    if (line) fprintf(stderr, WHAT ": %s:%zu: %s; refusing the floor table\n", path, line, why);
    else fprintf(stderr, WHAT ": %s: %s; refusing the floor table\n", path, why);
    mld_floor_free(f);
    return MLD_MALFORMED;
}

static int is_kind(const char *k) {
    return !strcmp(k, "load") || !strcmp(k, "weak") || !strcmp(k, "reexport") || !strcmp(k, "upward");
}

int mld_floor_open(const char *path, mld_floor **out) {
    uint8_t *buf;
    size_t size;
    if (read_whole(path, &buf, &size) != 0) {
        fprintf(stderr, WHAT ": %s: cannot open or read the floor table\n", path);
        return MLD_UNREADABLE;
    }
    mld_floor *f = calloc(1, sizeof *f);
    char *text = realloc(buf, size + 1);
    if (!f || !text) { free(f); free(text ? (void *)text : (void *)buf); fprintf(stderr, WHAT ": out of memory\n"); return MLD_UNREADABLE; }
    text[size] = '\0';
    f->text = text;
    if (memchr(text, '\0', size)) return floor_bad(f, path, 0, "it holds a NUL byte");
    size_t capi = 0, capd = 0, capr = 0, capa = 0, line = 0, seq = 0;
    int have_os = 0;
    char *p = text;
    while (*p) {
        char *nl = strchr(p, '\n'), *fld[5];
        int n = 0;
        if (nl) *nl = '\0';
        line++;
        if (line == 1) {
            if (strcmp(p, "drydock-floor\t1") != 0)
                return floor_bad(f, path, 1, "the first line is not 'drydock-floor<TAB>1'");
        } else if (*p != '#' && *p != '\0') {
            char *q = p;
            for (;;) {
                char *t = strchr(q, '\t');
                if (n == 5) return floor_bad(f, path, line, "a row has too many fields");
                fld[n++] = q;
                if (!t) break;
                *t = '\0';
                q = t + 1;
            }
            for (int i = 0; i < n; i++)
                if (!*fld[i]) return floor_bad(f, path, line, "a row has an empty field");
            const char *k = fld[0];
            if (!strcmp(k, "os")) {
                if (n != 4 || have_os++) return floor_bad(f, path, line, "a malformed or second os row");
            } else if (!strcmp(k, "image")) {
                if (n != 4 || (strcmp(fld[3], "yes") && strcmp(fld[3], "no")))
                    return floor_bad(f, path, line, "an image row is not PATH INSTALL_NAME yes|no");
                if (grow((void **)&f->img, &capi, f->nimg, sizeof *f->img)) goto oom;
                fl_image *im = &f->img[f->nimg++];
                memset(im, 0, sizeof *im);
                im->path = fld[1]; im->install = fld[2]; im->machinery = !strcmp(fld[3], "yes");
            } else if (!strcmp(k, "dep")) {
                if (n != 4 || !is_kind(fld[2]))
                    return floor_bad(f, path, line, "a dep row is not PATH load|weak|reexport|upward NAME");
                if (grow((void **)&f->dep, &capd, f->ndep, sizeof *f->dep)) goto oom;
                fl_rec r = { fld[1], fld[2], fld[3], seq++, 0 };
                f->dep[f->ndep++] = r;
            } else if (!strcmp(k, "rpath")) {
                if (n != 3) return floor_bad(f, path, line, "an rpath row is not PATH RPATH");
                if (grow((void **)&f->rp, &capr, f->nrp, sizeof *f->rp)) goto oom;
                fl_rec r = { fld[1], fld[2], NULL, seq++, 0 };
                f->rp[f->nrp++] = r;
            } else if (!strcmp(k, "alias")) {
                if (n != 3) return floor_bad(f, path, line, "an alias row is not LINK_PATH TARGET_PATH");
                if (grow((void **)&f->al, &capa, f->nal, sizeof *f->al)) goto oom;
                fl_rec r = { fld[1], fld[2], NULL, seq++, 0 };
                f->al[f->nal++] = r;
            } else {
                return floor_bad(f, path, line, "an unknown row kind");
            }
        }
        if (!nl) break;
        p = nl + 1;
    }
    if (line == 0) return floor_bad(f, path, 0, "it is empty");
    if (f->img) qsort(f->img, f->nimg, sizeof *f->img, img_cmp);
    for (size_t i = 1; i < f->nimg; i++)
        if (!strcmp(f->img[i - 1].path, f->img[i].path))
            return floor_bad(f, path, 0, "an image is listed twice");
    for (size_t i = 0; i < f->ndep; i++) {
        long at = floor_image(f, f->dep[i].path);
        if (at < 0) return floor_bad(f, path, 0, "a dep row names an image with no image row");
        f->dep[i].img = (size_t)at;
    }
    for (size_t i = 0; i < f->nrp; i++) {
        long at = floor_image(f, f->rp[i].path);
        if (at < 0) return floor_bad(f, path, 0, "an rpath row names an image with no image row");
        f->rp[i].img = (size_t)at;
    }
    for (size_t i = 0; i < f->nal; i++) {
        long at = floor_image(f, f->al[i].a);
        if (at < 0) return floor_bad(f, path, 0, "an alias names a target with no image row");
        f->al[i].img = (size_t)at;
    }
    if (f->dep) qsort(f->dep, f->ndep, sizeof *f->dep, rec_img_cmp);
    if (f->rp) qsort(f->rp, f->nrp, sizeof *f->rp, rec_img_cmp);
    if (f->al) qsort(f->al, f->nal, sizeof *f->al, rec_path_cmp);
    for (size_t i = 0; i < f->ndep; i++) {
        fl_image *im = &f->img[f->dep[i].img];
        if (!im->nd) im->d0 = i;
        im->nd++;
    }
    for (size_t i = 0; i < f->nrp; i++) {
        fl_image *im = &f->img[f->rp[i].img];
        if (!im->nr) im->r0 = i;
        im->nr++;
    }
    *out = f;
    return MLD_OK;
oom:
    fprintf(stderr, WHAT ": out of memory\n");
    mld_floor_free(f);
    return MLD_UNREADABLE;
}

const char *mld_default_floor(char *out, size_t outlen) {
    char self[PATH_MAX], real[PATH_MAX];
    struct stat st;
    char *slash;
    int up, found;
#ifdef __APPLE__
    uint32_t len = sizeof self;
    found = _NSGetExecutablePath(self, &len) == 0;
#else
    /* platform: Linux names the running binary in /proc. */
    ssize_t len = readlink("/proc/self/exe", self, sizeof self - 1);
    if ((found = len > 0)) self[len] = 0;
#endif
    if (found && realpath(self, real)) {
        for (up = 0; up < 2; up++) {
            if (!(slash = strrchr(real, '/'))) break;
            *slash = '\0';
        }
        if (up == 2 && (size_t)snprintf(out, outlen, "%s/share/drydock/loads/reference/floor.tsv", real) < outlen &&
            stat(out, &st) == 0 && S_ISREG(st.st_mode))
            return out;
    }
    return NULL;
}

/* ---- one image's x86_64 slice ------------------------------------------- */

#define SL_FOUND    1
#define SL_NONE     0
#define SL_BAD    (-1)

/* The fat file's x86_64 arch entry, CPU_SUBTYPE_X86_64_ALL first; -1 when none. */
static int pick_x86_64(const uint8_t *buf, int swapped, uint32_t narch) {
    int pick = -1;
    for (uint32_t i = 0; i < narch; i++) {
        mfat_arch a;
        mfat_get(buf, swapped, i, &a);
        if (a.cputype != CPU_TYPE_X86_64) continue;
        if (pick < 0 || (a.cpusubtype & ~CPU_SUBTYPE_MASK) == CPU_SUBTYPE_X86_64_ALL) pick = (int)i;
    }
    return pick;
}

static int x86_64_slice(uint8_t *buf, size_t size, mi_image *im) {
    uint32_t magic;
    if (size < sizeof magic) return SL_BAD;
    memcpy(&magic, buf, sizeof magic);
    if (magic == FAT_MAGIC || magic == FAT_CIGAM) {
        uint32_t narch;
        int swapped, pick;
        if (mfat_parse(buf, size, &narch, &swapped) != 0) return SL_BAD;
        if ((pick = pick_x86_64(buf, swapped, narch)) < 0) return SL_NONE;
        mfat_arch a;
        mfat_get(buf, swapped, (uint32_t)pick, &a);
        return mi_wrap(buf + a.offset, a.size, im) == 0 ? SL_FOUND : SL_BAD;
    }
    if (magic == MH_MAGIC_64) {
        if (size < sizeof(struct mach_header_64)) return SL_BAD;
        if (((const struct mach_header_64 *)buf)->cputype != CPU_TYPE_X86_64) return SL_NONE;
        return mi_wrap(buf, size, im) == 0 ? SL_FOUND : SL_BAD;
    }
    if (magic == MH_MAGIC || magic == MH_CIGAM || magic == MH_CIGAM_64) return SL_NONE;
    return SL_BAD;
}

/* ---- machinery ------------------------------------------------------------ */

static int machinery_name(const char *name, size_t len) {
    static regex_t re;
    static int ready;
    char small[256], *s = len < sizeof small ? small : malloc(len + 1);
    int hit;
    if (!ready) {
        if (regcomp(&re, MLD_MACHINERY_ERE, REG_EXTENDED | REG_NOSUB) != 0) return -1;
        ready = 1;
    }
    if (!s) return -1;
    if (len >= 3 && !memcmp(name + len - 3, ".eh", 3)) len -= 3;
    memcpy(s, name, len);
    s[len] = '\0';
    hit = regexec(&re, s, 0, NULL, 0) == 0;
    if (s != small) free(s);
    return hit;
}

typedef struct { const struct symtab_command *st; uint32_t toff, tsize; } mach_where;

static int mach_lc(const struct load_command *lc, void *ctx) {
    mach_where *w = ctx;
    if (lc->cmd == LC_SYMTAB) w->st = (const struct symtab_command *)lc;
    else if (lc->cmd == LC_DYLD_INFO || lc->cmd == LC_DYLD_INFO_ONLY) {
        const struct dyld_info_command *di = (const struct dyld_info_command *)lc;
        if (di->export_size) { w->toff = di->export_off; w->tsize = di->export_size; }
    } else if (lc->cmd == LC_DYLD_EXPORTS_TRIE) {
        const struct linkedit_data_command *ld = (const struct linkedit_data_command *)lc;
        if (ld->datasize) { w->toff = ld->dataoff; w->tsize = ld->datasize; }
    }
    return 0;
}

static int mach_terminal(const mexp_terminal *t, void *ctx) {
    int *hit = ctx;
    if (t->flags & EXPORT_SYMBOL_FLAGS_REEXPORT) return 0;
    int m = machinery_name(t->name ? t->name : "", t->name_len);
    if (m) { *hit = m; return 1; }
    return 0;
}

static int image_machinery(const mi_image *im) {
    mach_where w;
    memset(&w, 0, sizeof w);
    mi_each_lc(im, mach_lc, &w);
    if (w.st) {
        const struct symtab_command *st = w.st;
        if ((uint64_t)st->symoff + (uint64_t)st->nsyms * sizeof(struct nlist_64) > im->size ||
            (uint64_t)st->stroff + st->strsize > im->size) return -1;
        const struct nlist_64 *syms = (const struct nlist_64 *)(im->buf + st->symoff);
        const char *strs = (const char *)im->buf + st->stroff;
        for (uint32_t i = 0; i < st->nsyms; i++) {
            uint8_t type = syms[i].n_type & N_TYPE;
            if ((syms[i].n_type & N_STAB) || (type != N_SECT && type != N_ABS)) continue;
            uint32_t x = syms[i].n_un.n_strx;
            if (x >= st->strsize) return -1;
            size_t len = strnlen(strs + x, st->strsize - x);
            if (len == st->strsize - x) return -1;
            int m = machinery_name(strs + x, len);
            if (m) return m;
        }
    }
    if (w.tsize) {
        const char *why;
        int hit = 0;
        if ((uint64_t)w.toff + w.tsize > im->size) return -1;
        int r = mexp_trie_walk(im->buf + w.toff, w.tsize, mach_terminal, &hit, &why);
        if (r == MEXP_WALK_MALFORMED || r == MEXP_WALK_OOM) return -1;
        if (hit) return hit;
    }
    return 0;
}

/* ---- the graph ------------------------------------------------------------ */

typedef struct { const char *kind; char *name; } g_dep;

typedef struct node {
    char *path, *id, *key;   /* id NULL when the image has none */
    int virt;                /* path is on the target system, not the host */
    int exec_space;          /* read from the executable's tree, within exec_confine */
    int depth, machinery, processed;
    char **rpaths; size_t nrp, caprp;
    g_dep *deps; size_t nd, capd;
} node;

typedef struct chain { const node *n; const struct chain *next; } chain;

typedef struct { char *f[7]; int depth, machinery; } g_row;

typedef struct {
    const char *file, *root;
    mld_opts o;              /* o.root is root */
    node *exec;              /* MLD_EXEC_FILE: the executable, whose LC_RPATHs end every @rpath search; else NULL */
    int exec_named;          /* the executable is a name of the input, read through the lookup */
    const mld_floor *floor;
    node **nodes; size_t nn, capn;
    g_row *rows; size_t nr, capr;
    int rc;
} graph;

static void node_free(node *n) {
    if (!n) return;
    free(n->path); free(n->id); free(n->key);
    for (size_t i = 0; i < n->nrp; i++) free(n->rpaths[i]);
    for (size_t i = 0; i < n->nd; i++) free(n->deps[i].name);
    free(n->rpaths); free(n->deps);
    free(n);
}

static int fail(graph *g, int rc) { if (g->rc == MLD_OK) g->rc = rc; return rc; }


/* The first failure's reason, kept when the caller asked for it. */
static void why_set(const mld_opts *o, int why, const char *name) {
    mld_failure *f = o->failure;
    if (!f || f->why) return;
    f->why = why;
    f->name = name ? dup_s(name) : NULL;
}

const char *mld_why_text(int why) {
    switch (why) {
    case MLD_WHY_UNREADABLE: return "it cannot be opened or read";
    case MLD_WHY_NOT_MACHO:  return "it is not a readable Mach-O";
    case MLD_WHY_LC_NAME:    return "a load command's name lies outside it";
    case MLD_WHY_MACHINERY:  return "its symbol table or export trie is malformed";
    case MLD_WHY_NO_SLICE:   return "it has no x86_64 slice";
    case MLD_WHY_BINDS:      return "its x86_64 slice's binds are refused";
    case MLD_WHY_ROOT:       return "a path under the root cannot be resolved";
    case MLD_WHY_NAME:       return "a name holds a TAB or a NEWLINE";
    case MLD_WHY_OOM:        return "out of memory";
    default:                 return "it cannot be resolved";
    }
}

void mld_failure_clear(mld_failure *f) {
    if (!f) return;
    free(f->name);
    f->name = NULL;
    f->why = 0;
}

static int oom(graph *g) {
    fprintf(stderr, WHAT ": out of memory\n");
    why_set(&g->o, MLD_WHY_OOM, NULL);
    return fail(g, MLD_UNREADABLE);
}

typedef struct { node *n; const char *path; int bad; } lc_ctx;

static int clean(const char *s) { return !strpbrk(s, "\t\n"); }

static int node_lc(const struct load_command *lc, void *ctx_) {
    lc_ctx *c = ctx_;
    node *n = c->n;
    const char *kind = mo_kind_name(lc->cmd), *s;
    if (lc->cmd == LC_ID_DYLIB) {
        if (!(s = mo_lc_str_at(lc, ((const struct dylib_command *)lc)->dylib.name.offset))) goto bad;
        if (!n->id && !(n->id = dup_s(s))) goto mem;
    } else if (lc->cmd == LC_RPATH) {
        if (!(s = mo_lc_str_at(lc, ((const struct rpath_command *)lc)->path.offset))) goto bad;
        if (grow((void **)&n->rpaths, &n->caprp, n->nrp, sizeof *n->rpaths)) goto mem;
        if (!(n->rpaths[n->nrp] = dup_s(s))) goto mem;
        n->nrp++;
    } else if (kind) {
        if (!(s = mo_lc_str_at(lc, ((const struct dylib_command *)lc)->dylib.name.offset))) goto bad;
        if (grow((void **)&n->deps, &n->capd, n->nd, sizeof *n->deps)) goto mem;
        n->deps[n->nd].kind = kind;
        if (!(n->deps[n->nd].name = dup_s(s))) goto mem;
        n->nd++;
    }
    return 0;
bad:
    fprintf(stderr, WHAT ": %s: a load command's name lies outside it\n", c->path);
    c->bad = MLD_MALFORMED;
    return 1;
mem:
    c->bad = MLD_UNREADABLE;
    return 1;
}

/* Reads a host file into a new node. SL_FOUND with *out set, SL_NONE, or an
 * MLD_ error already reported. */
static int load_host_keep(const char *path, node **out, uint8_t **keep, size_t *keepsize, int *why) {
    uint8_t *buf;
    size_t size;
    mi_image im;
    if (read_whole(path, &buf, &size) != 0) {
        fprintf(stderr, WHAT ": %s: cannot open or read\n", path);
        *why = MLD_WHY_UNREADABLE;
        return MLD_UNREADABLE;
    }
    int sl = x86_64_slice(buf, size, &im);
    if (sl == SL_NONE) { free(buf); return SL_NONE; }
    if (sl == SL_BAD) {
        fprintf(stderr, WHAT ": %s: not a readable Mach-O\n", path);
        free(buf);
        *why = MLD_WHY_NOT_MACHO;
        return MLD_MALFORMED;
    }
    node *n = calloc(1, sizeof *n);
    if (!n || !(n->path = dup_s(path))) { free(n); free(buf); *why = MLD_WHY_OOM; return MLD_UNREADABLE; }
    lc_ctx c = { n, path, 0 };
    mi_each_lc(&im, node_lc, &c);
    n->machinery = c.bad ? -1 : image_machinery(&im);
    if (c.bad) { free(buf); node_free(n); *why = c.bad == MLD_MALFORMED ? MLD_WHY_LC_NAME : MLD_WHY_OOM; return c.bad; }
    if (n->machinery < 0) {
        fprintf(stderr, WHAT ": %s: its symbol table or export trie is malformed\n", path);
        free(buf);
        node_free(n);
        *why = MLD_WHY_MACHINERY;
        return MLD_MALFORMED;
    }
    if (keep) { *keep = buf; *keepsize = size; } else free(buf);
    *out = n;
    return SL_FOUND;
}

static int load_host(const char *path, node **out, int *why) { return load_host_keep(path, out, NULL, NULL, why); }

/* FILE, the graph's first image: through the lookup when there is one, its node's path then the name. */
static int load_top(const mld_opts *o, const char *what, const char *file, node **out, uint8_t **keep, size_t *keepsize) {
    int why = 0, r;
    if (!o->lookup) {
        r = load_host_keep(file, out, keep, keepsize, &why);
        if (r < 0) why_set(o, why, file);
        return r;
    }
    char *host = NULL;
    r = o->lookup(o->lookup_ctx, file, &host);
    if (r != MLD_LOOKUP_FOUND || !host) {
        free(host);
        if (r < 0) fprintf(stderr, "%s: out of memory\n", what);
        else fprintf(stderr, "%s: %s: cannot open or read\n", what, file);
        why_set(o, r < 0 ? MLD_WHY_OOM : MLD_WHY_UNREADABLE, file);
        return MLD_UNREADABLE;
    }
    r = load_host_keep(host, out, keep, keepsize, &why);
    free(host);
    if (r < 0) why_set(o, why, file);
    if (r == SL_FOUND) {
        free((*out)->path);
        if (!((*out)->path = dup_s(file))) {
            node_free(*out);
            *out = NULL;
            if (keep) { free(*keep); *keep = NULL; }
            return MLD_UNREADABLE;
        }
    }
    return r;
}

static node *floor_node(const mld_floor *f, long i) {
    const fl_image *im = &f->img[i];
    node *n = calloc(1, sizeof *n);
    if (!n || !(n->path = dup_s(im->path)) || !(n->id = dup_s(im->install))) goto mem;
    n->virt = 1;
    n->machinery = im->machinery;
    if (im->nr && !(n->rpaths = calloc(im->nr, sizeof *n->rpaths))) goto mem;
    for (; n->nrp < im->nr; n->nrp++)
        if (!(n->rpaths[n->nrp] = dup_s(f->rp[im->r0 + n->nrp].a))) goto mem;
    if (im->nd && !(n->deps = calloc(im->nd, sizeof *n->deps))) goto mem;
    for (; n->nd < im->nd; n->nd++) {
        const fl_rec *d = &f->dep[im->d0 + n->nd];
        n->deps[n->nd].kind = mo_kind_name(mo_kind_from_name(d->a));
        if (!(n->deps[n->nd].name = dup_s(d->b))) goto mem;
    }
    return n;
mem:
    node_free(n);
    return NULL;
}

/* One candidate path's outcome. */
enum { R_FOUND, R_FLOOR, R_NOSLICE, R_MISSING, R_UNRESOLVED, R_UNKNOWN, R_OUTSIDE, R_CYCLE };
typedef struct { int status; char *path; node *n; } cand;

static int is_system(const char *p) {
    return !strncmp(p, "/usr/lib/", 9) || !strncmp(p, "/System/", 8);
}

int mld_is_system(const char *path) { return is_system(path); }

static char *join(const char *a, size_t alen, const char *b) {
    size_t blen = strlen(b);
    char *p = malloc(alen + blen + 1);
    if (p) { memcpy(p, a, alen); memcpy(p + alen, b, blen + 1); }
    return p;
}

/* dyld's own substitution: everything up to and including the last '/' of
 * `base`, then `rest`. */
static char *beside(const char *base, const char *rest) {
    const char *slash = strrchr(base, '/');
    return slash ? join(base, (size_t)(slash - base) + 1, rest) : dup_s(rest);
}

#define MLD_MAX_LINKS 32

/* `p` as an absolute path with '.', '..' and doubled slashes folded away, or NULL (out of memory). */
static char *absnorm(const char *p) {
    char cwd[PATH_MAX];
    size_t pl = strlen(p), cl = 0;
    if (p[0] != '/') {
        if (!getcwd(cwd, sizeof cwd)) return NULL;
        cl = strlen(cwd);
    }
    char *out = malloc(cl + pl + 3), *w;
    if (!out) return NULL;
    w = out;
    *w = '\0';
    for (int pass = 0; pass < 2; pass++) {
        const char *q = pass == 0 ? (cl ? cwd : "") : p;
        while (*q) {
            while (*q == '/') q++;
            if (!*q) break;
            const char *e = strchr(q, '/');
            size_t n = e ? (size_t)(e - q) : strlen(q);
            if (n == 1 && q[0] == '.') { /* nothing */ }
            else if (n == 2 && q[0] == '.' && q[1] == '.') { while (w > out && *--w != '/') ; }
            else { *w++ = '/'; memcpy(w, q, n); w += n; }
            *w = '\0';
            q += n;
        }
    }
    if (w == out) { out[0] = '/'; out[1] = '\0'; }
    return out;
}

/* `path` within `dir` (both physical, no trailing slash): the part after `dir`, '/'-first or empty; else NULL. */
static const char *below(const char *dir, const char *path) {
    size_t dl = strlen(dir);
    if (dl == 1) return path;
    return !strncmp(path, dir, dl) && (path[dl] == '/' || path[dl] == '\0') ? path + dl : NULL;
}

/* `path` is `dir` or a directory above it. */
static int above(const char *dir, const char *path) {
    size_t pl = strlen(path), dl = strlen(dir);
    if (pl == 0 || (pl == 1 && path[0] == '/')) return 1;
    return pl <= dl && !strncmp(dir, path, pl) && (dir[pl] == '/' || dir[pl] == '\0');
}

/* Resolves the host path `p` physically, a component at a time, and tells whether
 * the file it names is inside `confine`. Links are expanded as they are met, and
 * '..' drops the last component of the path walked so far, so the result is what
 * the kernel opens. 1 with *phys the physical path (malloc'd); 0 when the walk
 * leaves `confine` or cannot be done; -1 past MLD_MAX_LINKS links. Only the directories above `confine` (as
 * spelled, or as they are) and paths inside it are looked at: before the walk
 * enters `confine` a step that is neither is outside, and once it has entered,
 * any step that is not inside (a '..', a link target) is outside at once. */
static int confine_resolve(const char *confine, const char *p, char **phys) {
    char rc[PATH_MAX], cur[PATH_MAX], link[PATH_MAX], todo[2 * PATH_MAX], next[2 * PATH_MAX];
    char *nc = absnorm(confine);
    int ok = 0, links = 0, entered = 0;
    *phys = NULL;
    if (!nc) return 0;
    const char *base = realpath(confine, rc) ? rc : nc;
    size_t len = 0;
    const char *rest;
    if (p[0] != '/') {
        if (!getcwd(todo, sizeof todo) || strlen(todo) + 1 + strlen(p) >= sizeof todo) goto out;
        strcat(todo, "/");
        strcat(todo, p);
    } else if (strlen(p) >= sizeof todo) goto out;
    else strcpy(todo, p);
    rest = todo;
    cur[0] = '\0';
    for (;;) {
        while (*rest == '/') rest++;
        if (!*rest) break;
        size_t n = strcspn(rest, "/");
        if (n == 1 && rest[0] == '.') { rest += n; continue; }
        if (n == 2 && rest[0] == '.' && rest[1] == '.') {
            while (len > 0 && cur[len - 1] != '/') len--;
            if (len > 0) len--;
            cur[len] = '\0';
            rest += n;
            if (entered && !below(base, cur[0] ? cur : "/")) goto out;
            continue;
        }
        size_t dir = len;
        if (len + 1 + n >= sizeof cur) goto out;
        cur[len++] = '/';
        memcpy(cur + len, rest, n);
        len += n;
        cur[len] = '\0';
        rest += n;
        if (below(base, cur)) entered = 1;
        else if (entered || (!above(base, cur) && !above(nc, cur))) goto out;   /* nothing else is looked at */
        struct stat st;
        if (lstat(cur, &st) != 0) {   /* nothing here; what follows cannot exist either */
            if (!below(base, cur) || len + strlen(rest) >= sizeof cur) goto out;
            strcpy(cur + len, rest);
            ok = 1;
            goto out;
        }
        if (!S_ISLNK(st.st_mode)) continue;
        if (++links > MLD_MAX_LINKS) { ok = -1; goto out; }   /* ELOOP on 10.9, as a cycle is */
        ssize_t ln = readlink(cur, link, sizeof link - 1);
        if (ln < 0) goto out;
        link[ln] = '\0';
        if (entered && link[0] == '/' && !below(base, link) && !below(nc, link)) goto out;   /* leads out: not followed */
        int w = snprintf(next, sizeof next, "%s%s", link, rest);
        if (w < 0 || (size_t)w >= sizeof next) goto out;
        memcpy(todo, next, (size_t)w + 1);
        rest = todo;
        if (link[0] == '/') { len = 0; entered = 0; } else { len = dir; }
        cur[len] = '\0';
    }
    if (!below(base, cur[0] ? cur : "/")) goto out;
    ok = 1;
out:
    if (ok > 0 && !(*phys = dup_s(cur[0] ? cur : "/"))) ok = 0;
    free(nc);
    return ok;
}

/* `shown` is the path a row carries; `hp` is the file opened. */
static int try_host_at(graph *g, const char *hp, const char *shown, int exec_space, cand *c) {
    struct stat st;
    int why = 0;
    if (stat(hp, &st) != 0 || !S_ISREG(st.st_mode)) { c->status = R_MISSING; return 0; }
    int r = load_host(hp, &c->n, &why);
    if (r < 0 && exec_space && g->o.lookup) { c->status = R_OUTSIDE; return 0; }   /* context, not the input */
    if (r < 0) { why_set(&g->o, why, shown); return fail(g, r); }
    if (!(c->path = dup_s(shown))) return oom(g);
    c->status = r == SL_FOUND ? R_FOUND : R_NOSLICE;
    return 0;
}

/* A host path read within `confine` (NULL: unconfined): outside it, R_OUTSIDE and nothing is read. */
static int try_host_confined(graph *g, const char *p, const char *confine, int exec_space, cand *c) {
    char *phys;
    if (!confine) return try_host_at(g, p, p, exec_space, c);
    int in = confine_resolve(confine, p, &phys);
    if (in <= 0) { c->status = in < 0 ? R_CYCLE : R_OUTSIDE; return 0; }
    int r = try_host_at(g, phys, p, exec_space, c);
    free(phys);
    return r;
}

static int try_host(graph *g, const char *hp, cand *c) { return try_host_at(g, hp, hp, 0, c); }

/* A name of the input, through the lookup: nothing is opened by that name. */
static int try_lookup(graph *g, const char *p, cand *c) {
    char *file = NULL;
    int r = g->o.lookup(g->o.lookup_ctx, p, &file);
    if (r < 0) { free(file); return oom(g); }
    if (r == MLD_LOOKUP_FOUND && file) {
        int why = 0, rr = load_host(file, &c->n, &why);
        free(file);
        if (rr < 0) { why_set(&g->o, why, p); return fail(g, rr); }
        if (!(c->path = dup_s(p))) return oom(g);
        c->status = rr == SL_FOUND ? R_FOUND : R_NOSLICE;
        return 0;
    }
    if (r == MLD_LOOKUP_OUTSIDE || r == MLD_LOOKUP_CYCLE) {
        c->status = r == MLD_LOOKUP_CYCLE ? R_CYCLE : R_OUTSIDE;
        c->path = file;
        return 0;
    }
    free(file);
    if (r == MLD_LOOKUP_NOSLICE) {
        c->status = R_NOSLICE;
        return (c->path = dup_s(p)) ? 0 : oom(g);
    }
    c->status = R_MISSING;
    return 0;
}

/* A path beside an image: in the executable's tree, read within exec_confine; else in the input, through the
 * lookup when there is one, or read within confine. */
static int try_beside(graph *g, const char *p, int exec_space, cand *c) {
    if (exec_space) {
        int r = try_host_confined(g, p, g->o.exec_confine, 1, c);
        if (c->n) c->n->exec_space = 1;
        return r;
    }
    if (g->o.lookup) return try_lookup(g, p, c);
    return try_host_confined(g, p, g->o.confine, 0, c);
}


/* *out: the host path of `v`, an absolute path on the target system, under
 * --root, with each symlink resolved inside the root: an absolute target
 * re-rooted, a relative one beside the link. *out NULL: absent. */
static int under_root(graph *g, const char *v, char **out) {
    char path[PATH_MAX], todo[PATH_MAX], link[PATH_MAX], next[PATH_MAX];
    size_t rl = strlen(g->root), len = rl;
    int links = 0;
    const char *p = todo;
    *out = NULL;
    if (rl >= sizeof path || strlen(v) >= sizeof todo) goto toolong;
    memcpy(path, g->root, rl + 1);
    memcpy(todo, v, strlen(v) + 1);
    for (;;) {
        while (*p == '/') p++;
        if (!*p) break;
        const char *q = strchr(p, '/');
        size_t n = q ? (size_t)(q - p) : strlen(p);
        if (n == 1 && p[0] == '.') { p += n; continue; }
        if (n == 2 && p[0] == '.' && p[1] == '.') {
            if (len == rl) {
                fprintf(stderr, WHAT ": %s resolves outside %s; refusing\n", v, g->root);
                why_set(&g->o, MLD_WHY_ROOT, v);
                return fail(g, MLD_MALFORMED);
            }
            while (len > rl && path[len] != '/') len--;
            path[len] = '\0';
            p += n;
            continue;
        }
        size_t at = len;
        if (len + 1 + n >= sizeof path) goto toolong;
        path[len++] = '/';
        memcpy(path + len, p, n);
        len += n;
        path[len] = '\0';
        p += n;
        struct stat st;
        if (lstat(path, &st) != 0) {
            if (len + strlen(p) >= sizeof path) return 0;   /* absent, however long the rest */
            strcpy(path + len, p);
            break;
        }
        if (!S_ISLNK(st.st_mode)) continue;
        if (++links > MLD_MAX_LINKS) {
            fprintf(stderr, WHAT ": %s: too many levels of symbolic links under %s; refusing\n", v, g->root);
            why_set(&g->o, MLD_WHY_ROOT, v);
            return fail(g, MLD_MALFORMED);
        }
        ssize_t ln = readlink(path, link, sizeof link - 1);
        if (ln < 0) {
            fprintf(stderr, WHAT ": %s: cannot read the symbolic link\n", path);
            why_set(&g->o, MLD_WHY_ROOT, v);
            return fail(g, MLD_UNREADABLE);
        }
        link[ln] = '\0';
        if ((size_t)snprintf(next, sizeof next, "%s/%s", link, p) >= sizeof next) goto toolong;
        memcpy(todo, next, strlen(next) + 1);
        p = todo;
        len = link[0] == '/' ? rl : at;
        path[len] = '\0';
    }
    if (!(*out = dup_s(path))) return oom(g);
    return 0;
toolong:
    fprintf(stderr, WHAT ": %s: the path under %s is too long\n", v, g->root);
    why_set(&g->o, MLD_WHY_ROOT, v);
    return fail(g, MLD_MALFORMED);
}

/* A floor table's paths have no doubled slash; the kernel reads one as one. */
static char *one_slash(const char *p) {
    char *s = dup_s(p), *w = s;
    if (!s) return NULL;
    for (const char *r = s; *r; r++)
        if (!(*r == '/' && w > s && w[-1] == '/')) *w++ = *r;
    *w = '\0';
    return s;
}

/* `p` on the target system when `virt`, else beside an image of the input, or of the executable's tree when
 * `exec_space` (try_beside). */
static int try_path(graph *g, const char *p, int virt, int exec_space, cand *c) {
    memset(c, 0, sizeof *c);
    if (!virt) {
        return try_beside(g, p, exec_space, c);
    }
    if (is_system(p)) {
        if (g->root) {
            char *hp;
            struct stat st;
            if (under_root(g, p, &hp)) return g->rc;
            if (hp && stat(hp, &st) == 0 && S_ISREG(st.st_mode)) {
                int r = try_host(g, hp, c);
                free(hp);
                return r;
            }
            free(hp);
        }
        char *fp = one_slash(p);
        if (!fp) return oom(g);
        long i = floor_lookup(g->floor, fp);
        free(fp);
        if (i < 0) { c->status = R_UNRESOLVED; return 0; }
        if (!(c->n = floor_node(g->floor, i))) return oom(g);
        if (!(c->path = dup_s(c->n->path))) return oom(g);
        c->status = R_FLOOR;
        return 0;
    }
    if (!g->root) {
        if (g->o.lookup && !exec_space) { c->status = R_OUTSIDE; return 0; }
        return try_host_confined(g, p, exec_space ? g->o.exec_confine : g->o.confine, exec_space, c);
    }
    char *hp;
    if (under_root(g, p, &hp)) return g->rc;
    if (!hp) { c->status = R_MISSING; return 0; }
    int r = try_host(g, hp, c);
    free(hp);
    return r;
}

static void cand_drop(cand *c) { free(c->path); node_free(c->n); memset(c, 0, sizeof *c); }

/* Where @executable_path/REST is read, per the options: *p is malloc'd (NULL for
 * MLD_EXEC_UNKNOWN, where it is read nowhere), *exec_space whether it is in the executable's tree. */
static int exec_path(graph *g, const char *rest, char **p, int *exec_space) {
    *p = NULL;
    *exec_space = 0;
    if (g->o.exec_mode == MLD_EXEC_UNKNOWN) return 0;
    if (g->o.exec_mode == MLD_EXEC_FILE && g->o.executable) {
        *exec_space = !g->exec_named;
        *p = beside(g->o.executable, rest);
    } else {
        *p = beside(g->file, rest);
    }
    return *p ? 0 : oom(g);
}

/* Resolves `name` as `n` loads it; *via is malloc'd or NULL for "-". */
static int resolve(graph *g, const node *n, const chain *ch, const char *name, cand *c, char **via) {
    *via = NULL;
    if (!strncmp(name, "@executable_path/", 17)) {
        char *p;
        int space;
        if (exec_path(g, name + 17, &p, &space)) return g->rc;
        int r;
        if (!p) { memset(c, 0, sizeof *c); c->status = R_UNKNOWN; r = 0; }
        else r = try_path(g, p, 0, space, c);
        free(p);
        if (!(*via = dup_s("executable_path"))) return oom(g);
        return r;
    }
    if (!strncmp(name, "@loader_path/", 13)) {
        char *p = beside(n->path, name + 13);
        if (!p) return oom(g);
        int r = try_path(g, p, n->virt, n->exec_space, c);
        free(p);
        if (!(*via = dup_s("loader_path"))) return oom(g);
        return r;
    }
    if (!strncmp(name, "@rpath/", 7)) {
        cand noslice;
        char *noslice_via = NULL, *stopped = NULL;   /* where the first cycle, or else the first outside, stopped */
        int unknown = g->o.exec_mode == MLD_EXEC_UNKNOWN, outside = 0, cycle = 0;   /* the executable's LC_RPATHs are unseen */
        memset(&noslice, 0, sizeof noslice);
        memset(c, 0, sizeof *c);
        const chain *cp = ch;
        for (int tail = 0;;) {
            const node *cn;
            if (cp) { cn = cp->n; cp = cp->next; }
            else if (!tail && g->exec) { cn = g->exec; tail = 1; }
            else break;
            for (size_t i = 0; i < cn->nrp; i++) {
                const char *rp = cn->rpaths[i];
                char *dir;
                int virt, space = cn->exec_space;   /* where cn sits */
                if (!strncmp(rp, "@loader_path/", 13)) {
                    dir = beside(cn->path, rp + 13);
                    virt = cn->virt;
                } else if (!strncmp(rp, "@executable_path/", 17)) {
                    if (exec_path(g, rp + 17, &dir, &space)) {
                        cand_drop(&noslice); free(noslice_via); free(stopped);
                        return g->rc;
                    }
                    if (!dir) { unknown = 1; continue; }
                    virt = 0;
                } else if (rp[0] == '/') {
                    dir = dup_s(rp);
                    virt = 1;
                } else {
                    continue;
                }
                if (!dir) { free(stopped); return oom(g); }
                char *p = join(dir, strlen(dir), name + 6);
                free(dir);
                if (!p) { free(stopped); return oom(g); }
                int r = try_path(g, p, virt, space, c);
                free(p);
                if (r) { cand_drop(&noslice); free(noslice_via); free(stopped); return r; }
                if (c->status == R_FOUND || c->status == R_FLOOR) {
                    cand_drop(&noslice);
                    free(noslice_via);
                    free(stopped);
                    if (!(*via = join("rpath:", 6, rp))) return oom(g);
                    return 0;
                }
                if (c->status == R_NOSLICE && !noslice.path) {
                    noslice = *c;
                    if (!(noslice_via = join("rpath:", 6, rp))) return oom(g);
                    memset(c, 0, sizeof *c);
                } else {
                    if ((c->status == R_CYCLE && !cycle) || (c->status == R_OUTSIDE && !cycle && !outside)) {
                        free(stopped);
                        stopped = c->path;
                        c->path = NULL;
                    }
                    if (c->status == R_OUTSIDE) outside = 1;
                    if (c->status == R_CYCLE) cycle = 1;
                    cand_drop(c);
                }
            }
        }
        if (unknown) {   /* the executable could have it, so no candidate the input holds is the answer */
            cand_drop(&noslice);
            free(noslice_via);
            free(stopped);
            c->status = R_UNKNOWN;
            return 0;
        }
        if (noslice.path) { *c = noslice; *via = noslice_via; free(stopped); return 0; }
        c->status = cycle ? R_CYCLE : outside ? R_OUTSIDE : R_MISSING;
        c->path = stopped;
        return 0;
    }
    if (name[0] == '/') {
        if (!(*via = dup_s("absolute"))) return oom(g);
        return try_path(g, name, 1, n->exec_space, c);
    }
    memset(c, 0, sizeof *c);
    c->status = name[0] == '@' ? R_MISSING : R_UNRESOLVED;
    return 0;
}

static int add_row(graph *g, int depth, const char *loader, const char *kind, const char *install,
                   const char *path, const char *status, const char *via, int machinery) {
    const char *in[7] = { NULL, loader, kind, install, path, status, via };
    if (grow((void **)&g->rows, &g->capr, g->nr, sizeof *g->rows)) return oom(g);
    g_row *r = &g->rows[g->nr];
    memset(r, 0, sizeof *r);
    for (int i = 1; i < 7; i++) {
        if (!clean(in[i])) {
            fprintf(stderr, WHAT ": a name holds a TAB or a NEWLINE, which would corrupt the TSV row: %s\n", in[i]);
            for (int j = 1; j < i; j++) free(r->f[j]);
            why_set(&g->o, MLD_WHY_NAME, NULL);
            return fail(g, MLD_MALFORMED);
        }
        if (!(r->f[i] = dup_s(in[i]))) {
            for (int j = 1; j < i; j++) free(r->f[j]);
            return oom(g);
        }
    }
    r->depth = depth;
    r->machinery = machinery;
    g->nr++;
    return 0;
}

static node *find_key(const graph *g, const char *key) {
    for (size_t i = 0; i < g->nn; i++)
        if (!strcmp(g->nodes[i]->key, key)) return g->nodes[i];
    return NULL;
}

static int adopt(graph *g, node *n) {
    if (!(n->key = dup_s(n->id ? n->id : n->path))) return oom(g);
    if (grow((void **)&g->nodes, &g->capn, g->nn, sizeof *g->nodes)) return oom(g);
    g->nodes[g->nn++] = n;
    return 0;
}

static const char *const STATUS[] = { "found", "floor", "no-slice", "missing", "unresolved", "unknown-context", "outside",
                                      "cycle" };

static int visit(graph *g, node *n, const chain *up) {
    if (n->processed) return 0;
    n->processed = 1;
    chain here = { n, up };
    node **child = n->nd ? calloc(n->nd, sizeof *child) : NULL;
    int rc = 0;
    if (n->nd && !child) return oom(g);
    for (size_t i = 0; i < n->nd && !rc; i++) {
        cand c;
        char *via = NULL;
        memset(&c, 0, sizeof c);
        const char *name = n->deps[i].name;
        if ((rc = resolve(g, n, &here, name, &c, &via)) != 0) { cand_drop(&c); free(via); break; }
        if (c.status == R_FOUND || c.status == R_FLOOR) {
            node *seen = find_key(g, c.n->id ? c.n->id : c.path);
            if (seen) {
                child[i] = seen;
            } else {
                node *m = c.n;
                c.n = NULL;
                free(m->path);
                m->path = c.path;
                c.path = NULL;
                m->depth = n->depth + 1;
                if ((rc = adopt(g, m)) != 0) { node_free(m); }
                else {
                    child[i] = m;
                    rc = add_row(g, m->depth, n->path, n->deps[i].kind, m->id ? m->id : name, m->path,
                                 STATUS[c.status], via ? via : "-", m->machinery);
                }
            }
        } else {
            rc = add_row(g, n->depth + 1, n->path, n->deps[i].kind, name, c.path ? c.path : "-",
                         STATUS[c.status], via ? via : "-", -1);
        }
        cand_drop(&c);
        free(via);
    }
    for (size_t i = 0; i < n->nd && !rc; i++)
        if (child[i]) rc = visit(g, child[i], &here);
    free(child);
    return rc;
}

/* g's options from `o`; *rootdup is o->root without trailing slashes (NULL when empty). 0, or MLD_UNREADABLE. */
static int graph_opts(graph *g, const mld_opts *o, char **rootdup) {
    *rootdup = NULL;
    g->o = *o;
    if (o->root && *o->root) {
        size_t rl = strlen(o->root);
        while (rl > 1 && o->root[rl - 1] == '/') rl--;
        if (!(*rootdup = dup_n(o->root, rl))) { fprintf(stderr, WHAT ": out of memory\n"); return MLD_UNREADABLE; }
    }
    g->root = g->o.root = *rootdup;
    if (g->o.exec_mode == MLD_EXEC_FILE && !g->o.executable) g->o.exec_mode = MLD_EXEC_SELF;
    g->exec_named = g->o.exec_mode == MLD_EXEC_FILE && g->o.exec_in_input && g->o.lookup;
    if (g->exec_named) {
        int r = load_top(&g->o, WHAT, g->o.executable, &g->exec, NULL, NULL);
        if (r == SL_NONE) fprintf(stderr, WHAT ": %s: has no x86_64 slice; its LC_RPATHs are not searched\n", g->o.executable);
        else if (r < 0) return r;
    } else if (g->o.exec_mode == MLD_EXEC_FILE) {
        char *phys = NULL;
        if (!g->o.exec_confine) phys = dup_s(g->o.executable);
        else if (confine_resolve(g->o.exec_confine, g->o.executable, &phys) <= 0) phys = NULL;
        if (!phys && g->o.exec_confine)
            fprintf(stderr, WHAT ": %s: outside its confine; it is not read and its LC_RPATHs are not searched\n", g->o.executable);
        if (phys) {
            int why = 0, r = load_host(phys, &g->exec, &why);
            free(phys);
            if (r == SL_NONE) fprintf(stderr, WHAT ": %s: has no x86_64 slice; its LC_RPATHs are not searched\n", g->o.executable);
            else if (r < 0 && g->o.lookup) { g->exec = NULL; return 0; }   /* context: as if outside exec_confine */
            else if (r < 0) { why_set(&g->o, why, g->o.executable); return r; }
            else if (g->exec) {
                g->exec->exec_space = 1;
                free(g->exec->path);
                if (!(g->exec->path = dup_s(g->o.executable))) return MLD_UNREADABLE;
            }
        }
    }
    return 0;
}

int mld_executable_check(const mld_opts *o) {
    char *phys = NULL;
    node *n = NULL;
    int why = 0;
    if (!o->exec_confine) phys = dup_s(o->executable);
    else {
        int in = confine_resolve(o->exec_confine, o->executable, &phys);
        if (in <= 0) return in < 0 ? MLD_XC_LINKS : MLD_XC_OUTSIDE;
    }
    if (!phys) return MLD_XC_UNREADABLE;
    int r = load_host(phys, &n, &why);
    free(phys);
    node_free(n);
    return r == SL_FOUND ? MLD_XC_READ : r == SL_NONE ? MLD_XC_NO_SLICE : MLD_XC_UNREADABLE;
}

int mld_too_many_links(const char *path) {
    char *phys = NULL;
    int in = confine_resolve("/", path, &phys);
    free(phys);
    return in < 0;
}

int mld_resolve(const char *file, const char *root, const mld_floor *floor,
                void (*row)(const mld_row *, void *), void *ctx) {
    mld_opts o = { root, NULL, MLD_EXEC_SELF, NULL, NULL, NULL, NULL, 0, NULL };
    return mld_resolve_opts(file, floor, &o, row, ctx);
}

static int mld_resolve_opts_(const char *file, const mld_floor *floor, const mld_opts *o,
                     void (*row)(const mld_row *, void *), void *ctx) {

    graph g;
    memset(&g, 0, sizeof g);
    g.file = file;
    char *rootdup = NULL;
    int ro = graph_opts(&g, o, &rootdup);
    if (ro) { free(rootdup); node_free(g.exec); return ro; }
    g.floor = floor;
    node *top = NULL;
    int r = load_top(&g.o, WHAT, file, &top, NULL, NULL);
    if (r == SL_NONE) {
        fprintf(stderr, WHAT ": %s: has no x86_64 slice\n", file);
        why_set(&g.o, MLD_WHY_NO_SLICE, file);
        r = MLD_MALFORMED;
    }
    if (r < 0) { free(rootdup); node_free(g.exec); return r; }
    if (adopt(&g, top) != 0) { node_free(top); free(rootdup); node_free(g.exec); return g.rc; }
    if (add_row(&g, 0, "-", "entry", top->id ? top->id : "-", file, "found", "-", top->machinery) == 0)
        visit(&g, top, NULL);
    if (g.rc == MLD_OK) {
        for (size_t i = 0; i < g.nr; i++) {
            mld_row out;
            g_row *gr = &g.rows[i];
            out.depth = gr->depth;
            out.loader = gr->f[1]; out.kind = gr->f[2]; out.install_name = gr->f[3];
            out.path = gr->f[4]; out.status = gr->f[5]; out.via = gr->f[6];
            out.machinery = gr->machinery;
            row(&out, ctx);
        }
    }
    for (size_t i = 0; i < g.nr; i++)
        for (int j = 1; j < 7; j++) free(g.rows[i].f[j]);
    free(g.rows);
    for (size_t i = 0; i < g.nn; i++) node_free(g.nodes[i]);
    free(g.nodes);
    free(rootdup);
    node_free(g.exec);
    return g.rc;
}

/* ---- cxx-runtimes ---------------------------------------------------------- */

#define CX "drydock-macho-rewrite cxx-runtimes"

typedef struct { char *path; uint32_t filetype; int in_bundle; } cx_file;

typedef struct {
    cx_file *f; size_t n, cap;
    char **reached; size_t nreached, capreached;
    const char *entry, *kind, *root;
    const mld_opts *o;
    void (*row)(const mld_cxx_row *, void *); void *ctx;
    int abis, unresolved, oom;
} cx;

/* 1 with *filetype set when `path` is a Mach-O with an x86_64 slice, 0 when it
 * has no x86_64 slice, or an MLD_ error already reported. */
static int cx_filetype(const char *path, uint32_t *filetype) {
    uint8_t *buf;
    size_t size;
    uint32_t magic = 0;
    mi_image im;
    if (read_whole(path, &buf, &size) != 0) {
        fprintf(stderr, CX ": %s: cannot open or read\n", path);
        return MLD_UNREADABLE;
    }
    if (size >= sizeof magic) memcpy(&magic, buf, sizeof magic);
    if (magic != FAT_MAGIC && magic != FAT_CIGAM && magic != MH_MAGIC_64 && magic != MH_MAGIC &&
        magic != MH_CIGAM && magic != MH_CIGAM_64) {
        free(buf);
        fprintf(stderr, CX ": %s: not a Mach-O\n", path);
        return MLD_MALFORMED;
    }
    int sl = x86_64_slice(buf, size, &im);
    if (sl == SL_FOUND) *filetype = im.hdr->filetype;
    free(buf);
    if (sl == SL_BAD) {
        fprintf(stderr, CX ": %s: not a readable Mach-O\n", path);
        return MLD_MALFORMED;
    }
    if (sl == SL_NONE) fprintf(stderr, CX ": %s: no x86_64 slice; not a root\n", path);
    return sl == SL_FOUND;
}

static uint32_t be32(const uint8_t *b) {
    return (uint32_t)b[0] << 24 | (uint32_t)b[1] << 16 | (uint32_t)b[2] << 8 | b[3];
}

/* As cx_filetype, for a file found in DIR, from its first bytes and its
 * x86_64 slice's header; the roots are read whole later. A file that is not
 * a Mach-O is 0: so is a 0xCAFEBABE one with 20 or more arches, or with an
 * arch outside the file, as file(1) judges, since a Java class begins so. */
static int cx_peek(const char *path, uint32_t *filetype) {
    uint8_t head[4096];
    struct mach_header_64 mh;
    struct stat st;
    size_t n = 0, size;
    uint32_t magic = 0;
    int rc = 0, fd = open(path, O_RDONLY);
    if (fd < 0 || fstat(fd, &st) != 0 || st.st_size < 0) goto unreadable;
    size = (size_t)st.st_size;
    while (n < sizeof head && n < size) {
        ssize_t r = read(fd, head + n, (size < sizeof head ? size : sizeof head) - n);
        if (r <= 0) goto unreadable;
        n += (size_t)r;
    }
    if (n >= sizeof magic) memcpy(&magic, head, sizeof magic);
    if (magic == MH_MAGIC_64) {
        if (n < sizeof mh) goto bad;
        memcpy(&mh, head, sizeof mh);
        if (mh.cputype == CPU_TYPE_X86_64) { *filetype = mh.filetype; rc = 1; }
    } else if (magic == FAT_MAGIC || magic == FAT_CIGAM) {
        uint32_t narch = be32(head + 4);
        int swapped = magic == FAT_CIGAM, pick;
        if (narch >= 20 || sizeof(struct fat_header) + (uint64_t)narch * sizeof(struct fat_arch) > n) {
            close(fd);
            return 0;
        }
        for (uint32_t i = 0; i < narch; i++) {
            mfat_arch a;
            mfat_get(head, swapped, i, &a);
            if ((uint64_t)a.offset + a.size > size) { close(fd); return 0; }
        }
        if ((pick = pick_x86_64(head, swapped, narch)) >= 0) {
            mfat_arch a;
            mfat_get(head, swapped, (uint32_t)pick, &a);
            if (a.size < sizeof mh || pread(fd, &mh, sizeof mh, a.offset) != (ssize_t)sizeof mh ||
                mh.magic != MH_MAGIC_64)
                goto bad;
            *filetype = mh.filetype;
            rc = 1;
        }
    } else if (magic != MH_MAGIC && magic != MH_CIGAM && magic != MH_CIGAM_64) {
        close(fd);
        return 0;
    }
    close(fd);
    if (!rc) fprintf(stderr, CX ": %s: no x86_64 slice; not a root\n", path);
    return rc;
bad:
    close(fd);
    fprintf(stderr, CX ": %s: not a readable Mach-O\n", path);
    return MLD_MALFORMED;
unreadable:
    if (fd >= 0) close(fd);
    fprintf(stderr, CX ": %s: cannot open or read\n", path);
    return MLD_UNREADABLE;
}

static int ends_with(const char *s, size_t len, const char *suffix) {
    size_t n = strlen(suffix);
    return len >= n && !memcmp(s + len - n, suffix, n);
}

static int cx_walk(cx *x, char *dir, int in_bundle) {
    DIR *d = opendir(dir);
    struct dirent *e;
    int rc = 0;
    if (!d) { fprintf(stderr, CX ": %s: cannot open or read\n", dir); return MLD_UNREADABLE; }
    while (!rc && (e = readdir(d))) {
        struct stat st;
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
        size_t dl = strlen(dir), nl = strlen(e->d_name);
        char *p = malloc(dl + nl + 2);
        if (!p) { fprintf(stderr, CX ": out of memory\n"); rc = MLD_UNREADABLE; break; }
        memcpy(p, dir, dl); p[dl] = '/'; memcpy(p + dl + 1, e->d_name, nl + 1);
        if (lstat(p, &st) != 0) {
            fprintf(stderr, CX ": %s: cannot open or read\n", p);
            rc = MLD_UNREADABLE;
        } else if (S_ISDIR(st.st_mode)) {
            int b = in_bundle || ends_with(e->d_name, nl, ".bundle") || ends_with(e->d_name, nl, ".plugin") ||
                    ends_with(e->d_name, nl, ".appex");
            rc = cx_walk(x, p, b);
        } else if (S_ISREG(st.st_mode)) {
            uint32_t ft = 0;
            int r = cx_peek(p, &ft);
            if (r < 0) rc = r;
            else if (r == 1 && (ft == MH_EXECUTE || ft == MH_BUNDLE || ft == MH_DYLIB)) {
                if (grow((void **)&x->f, &x->cap, x->n, sizeof *x->f)) {
                    fprintf(stderr, CX ": out of memory\n");
                    rc = MLD_UNREADABLE;
                } else {
                    x->f[x->n].path = p; x->f[x->n].filetype = ft; x->f[x->n].in_bundle = in_bundle;
                    x->n++;
                    p = NULL;
                }
            }
        }
        free(p);
    }
    closedir(d);
    return rc;
}

static int cx_file_cmp(const void *a, const void *b) {
    return strcmp(((const cx_file *)a)->path, ((const cx_file *)b)->path);
}

static const char *base_of(const char *s) {
    const char *slash = strrchr(s, '/');
    return slash ? slash + 1 : s;
}

static void cx_emit(cx *x, const mld_row *r, const char *role, const char *machinery) {
    mld_cxx_row out;
    out.entry = x->entry; out.root_kind = x->kind; out.role = role;
    out.install_name = r->install_name; out.path = r->path; out.machinery = machinery;
    out.loaded_by = r->loader;
    x->row(&out, x->ctx);
}

static void cx_reach(cx *x, const char *path) {
    char real[PATH_MAX];
    if (!realpath(path, real)) return;
    if (grow((void **)&x->reached, &x->capreached, x->nreached, sizeof *x->reached) ||
        !(x->reached[x->nreached] = dup_s(real))) { x->oom = 1; return; }
    x->nreached++;
}

/* A system image is one that sits on the target system: in the floor table,
 * or under --root. Its install name says nothing. */
static int cx_system(const cx *x, const mld_row *r) {
    if (!strcmp(r->status, "floor")) return is_system(r->path);
    if (!x->root || !*x->root) return 0;
    size_t rl = strlen(x->root);
    while (rl > 1 && x->root[rl - 1] == '/') rl--;
    return !strncmp(r->path, x->root, rl) && r->path[rl] == '/' && is_system(r->path + rl);
}

static void cx_row(const mld_row *r, void *ctx) {
    cx *x = ctx;
    int weak = !strcmp(r->kind, "weak");
    if (!strcmp(r->status, "unknown-context") || !strcmp(r->status, "outside") || !strcmp(r->status, "cycle")) return;
    if (!strcmp(r->status, "no-slice")) {
        fprintf(stderr, CX ": %s: %s load %s has no x86_64 slice%s\n", x->entry, r->kind, r->path,
                weak ? "; dyld skips it" : "");
        if (!weak) x->unresolved = 1;
        return;
    }
    if (!strcmp(r->status, "missing") || !strcmp(r->status, "unresolved")) {
        if (!weak && !is_system(r->install_name)) {
            fprintf(stderr, CX ": %s: %s loads %s, which resolves nowhere\n", x->entry, r->loader, r->install_name);
            x->unresolved = 1;
        }
        return;
    }
    const char *base = base_of(strcmp(r->install_name, "-") ? r->install_name : r->path);
    int floor = !strcmp(r->status, "floor");
    if (!floor && r->depth > 0 && !(x->o && x->o->lookup)) cx_reach(x, r->path);   /* a name is no host path */
    if (!strncmp(base, "libc++.", 7)) cx_emit(x, r, "libc++", r->machinery ? "yes" : "no");
    if (cx_system(x, r)) {
        if (!strncmp(base, "libc++abi", 9)) {
            cx_emit(x, r, "libc++abi", r->machinery ? "yes" : "no");
            if (r->machinery == 1) x->abis++;
        }
    } else if (r->machinery == 1) {
        cx_emit(x, r, "libc++abi", "yes");
        x->abis++;
    } else if (!strncmp(base, "libc++abi", 9)) {
        cx_emit(x, r, "libc++abi", "re-export-only");
    }
}

static int cx_root(cx *x, const char *file, const char *kind, const mld_opts *o, const mld_floor *floor) {
    x->entry = file; x->kind = kind; x->root = o->root; x->abis = 0;
    int rc = mld_resolve_opts(file, floor, o, cx_row, x);
    if (rc) return rc;
    if (x->oom) { fprintf(stderr, CX ": out of memory\n"); return MLD_UNREADABLE; }
    if (x->abis > 1) {
        fprintf(stderr, CX ": %s reaches %d C++ ABI runtimes with machinery; a process may have one\n",
                file, x->abis);
        return 1;
    }
    return 0;
}

static const char *cx_kind(uint32_t filetype, int in_bundle) {
    if (filetype == MH_BUNDLE || (filetype == MH_EXECUTE && in_bundle)) return "bundle";
    return filetype == MH_EXECUTE ? "executable" : "orphan-dylib";
}

int mld_cxx_runtimes(const char *target, const char *root, const mld_floor *floor,
                     void (*row)(const mld_cxx_row *, void *), void *ctx) {
    mld_opts o = { root, NULL, MLD_EXEC_SELF, NULL, NULL, NULL, NULL, 0, NULL };
    return mld_cxx_runtimes_opts(target, floor, &o, row, ctx);
}

static int mld_cxx_runtimes_opts_(const char *target, const mld_floor *floor, const mld_opts *o,
                          void (*row)(const mld_cxx_row *, void *), void *ctx) {

    cx x;
    struct stat st;
    int rc = 0, two = 0;
    memset(&x, 0, sizeof x);
    x.row = row; x.ctx = ctx; x.o = o;
    if (o->lookup) {   /* TARGET is one root's name */
        char *host = NULL;
        uint32_t ft = 0;
        int r = o->lookup(o->lookup_ctx, target, &host);
        if (r != MLD_LOOKUP_FOUND || !host) {
            free(host);
            fprintf(stderr, CX ": %s: cannot open or read\n", target);
            return MLD_UNREADABLE;
        }
        r = cx_filetype(host, &ft);
        free(host);
        if (r < 0) return r;
        if (r == 0) return MLD_MALFORMED;
        rc = cx_root(&x, target, cx_kind(ft, 0), o, floor);
        free(x.reached);
        if (rc < 0) return rc;
        return x.unresolved ? MLD_UNRESOLVED : rc;
    }
    if (stat(target, &st) != 0) {
        fprintf(stderr, CX ": %s: cannot open or read\n", target);
        return MLD_UNREADABLE;
    }
    if (!S_ISDIR(st.st_mode)) {
        uint32_t ft = 0;
        int r = cx_filetype(target, &ft);
        if (r < 0) return r;
        if (r == 0) return MLD_MALFORMED;
        if (ft != MH_EXECUTE && ft != MH_BUNDLE && ft != MH_DYLIB) {
            fprintf(stderr, CX ": %s: not an executable, bundle or dylib\n", target);
            return MLD_MALFORMED;
        }
        rc = cx_root(&x, target, cx_kind(ft, 0), o, floor);
        for (size_t i = 0; i < x.nreached; i++) free(x.reached[i]);
        free(x.reached);
        if (rc < 0) return rc;
        return x.unresolved ? MLD_UNRESOLVED : rc;
    }
    size_t tl = strlen(target);
    while (tl > 1 && target[tl - 1] == '/') tl--;
    char *dir = dup_n(target, tl);
    if (!dir) { fprintf(stderr, CX ": out of memory\n"); return MLD_UNREADABLE; }
    rc = cx_walk(&x, dir, 0);
    free(dir);
    if (!rc && x.f) qsort(x.f, x.n, sizeof *x.f, cx_file_cmp);
    for (int pass = 0; pass < 2 && rc >= 0; pass++) {
        for (size_t i = 0; i < x.n && rc >= 0; i++) {
            const cx_file *f = &x.f[i];
            if ((f->filetype == MH_DYLIB) != (pass == 1)) continue;
            if (pass == 1) {
                char real[PATH_MAX];
                int seen = 0;
                if (!realpath(f->path, real)) continue;
                for (size_t j = 0; j < x.nreached && !seen; j++) seen = !strcmp(x.reached[j], real);
                if (seen) continue;
            }
            rc = cx_root(&x, f->path, cx_kind(f->filetype, f->in_bundle), o, floor);
            if (rc == 1) { two = 1; rc = 0; }
        }
    }
    for (size_t i = 0; i < x.n; i++) free(x.f[i].path);
    free(x.f);
    for (size_t i = 0; i < x.nreached; i++) free(x.reached[i]);
    free(x.reached);
    if (rc < 0) return rc;
    return x.unresolved ? MLD_UNRESOLVED : two;
}

/* ---- the exports table and symbols ---------------------------------------- */

#define SY "drydock-macho-rewrite symbols"

typedef struct { const char *path; size_t s0, n, count; } ex_img;

struct mld_exports {
    const mld_floor *floor;
    char *text;
    ex_img *img; size_t nimg;
    const char **sym; size_t nsym;
};

void mld_exports_free(mld_exports *ex) {
    if (!ex) return;
    free(ex->text); free(ex->img); free(ex->sym);
    free(ex);
}

static int ex_bad(mld_exports *ex, const char *path, size_t line, const char *why) {
    if (line) fprintf(stderr, SY ": %s:%zu: %s; refusing the exports table\n", path, line, why);
    else fprintf(stderr, SY ": %s: %s; refusing the exports table\n", path, why);
    mld_exports_free(ex);
    return MLD_MALFORMED;
}

static int ex_img_cmp(const void *a, const void *b) {
    return strcmp(((const ex_img *)a)->path, ((const ex_img *)b)->path);
}
static int str_cmp(const void *a, const void *b) {
    return strcmp(*(const char *const *)a, *(const char *const *)b);
}

static int count_of(const char *s, size_t *out) {
    size_t n = 0;
    if (!*s) return -1;
    for (; *s; s++) {
        if (*s < '0' || *s > '9') return -1;
        size_t d = (size_t)(*s - '0');
        if (n > ((size_t)-1 - d) / 10) return -1;
        n = n * 10 + d;
    }
    *out = n;
    return 0;
}

static int exports_cover(const mld_floor *floor, const mld_exports *ex, const char *path);

int mld_exports_open(const char *path, const mld_floor *floor, mld_exports **out) {
    uint8_t *buf;
    size_t size;
    if (read_whole(path, &buf, &size) != 0) {
        fprintf(stderr, SY ": %s: cannot open or read the exports table\n", path);
        return MLD_UNREADABLE;
    }
    if (size >= 2 && buf[0] == 0x1f && buf[1] == 0x8b) {
        uint8_t *plain;
        size_t n;
        int r = mgz_gunzip(buf, size, &plain, &n);
        free(buf);
        if (r == MGZ_ENOMEM) { fprintf(stderr, SY ": out of memory\n"); return MLD_UNREADABLE; }
        if (r != MGZ_OK) {
            fprintf(stderr, SY ": %s: not one whole gzip member (%s); refusing the exports table\n", path,
                    r == MGZ_ETRUNCATED ? "truncated" : "malformed");
            return MLD_MALFORMED;
        }
        buf = plain;
        size = n;
    }
    mld_exports *ex = calloc(1, sizeof *ex);
    char *text = realloc(buf, size + 1);
    if (!ex || !text) { free(ex); free(text ? (void *)text : (void *)buf); fprintf(stderr, SY ": out of memory\n"); return MLD_UNREADABLE; }
    text[size] = '\0';
    ex->text = text;
    if (!size) return ex_bad(ex, path, 0, "it is empty");
    if (memchr(text, '\0', size)) return ex_bad(ex, path, 0, "it holds a NUL byte");
    size_t capi = 0, caps = 0, line = 0;
    ex_img *cur = NULL;
    char *p = text;
    while (*p) {
        char *nl = strchr(p, '\n'), *fld[6];
        int n = 0;
        if (nl) *nl = '\0';
        line++;
        if (line == 1) {
            if (strcmp(p, "drydock-exports\t1") != 0)
                return ex_bad(ex, path, 1, "the first line is not 'drydock-exports<TAB>1'");
        } else if (*p != '#') {
            char *q = p;
            for (;;) {
                char *t = strchr(q, '\t');
                if (n == 6) break;
                fld[n++] = q;
                if (!t) break;
                *t = '\0';
                q = t + 1;
            }
            if (!strcmp(fld[0], "image")) {
                if (n != 3 || !*fld[1]) return ex_bad(ex, path, line, "an image row is not PATH COUNT");
                if (cur && cur->n != cur->count)
                    return ex_bad(ex, path, line, "the image row before this one has a count its export rows do not match");
                if (grow((void **)&ex->img, &capi, ex->nimg, sizeof *ex->img)) goto oom;
                cur = &ex->img[ex->nimg++];
                cur->path = fld[1]; cur->s0 = ex->nsym; cur->n = 0;
                if (count_of(fld[2], &cur->count)) return ex_bad(ex, path, line, "an image row's count is not a number");
            } else if (!strcmp(fld[0], "export")) {
                if (n != 5) return ex_bad(ex, path, line, "an export row does not have five fields");
                for (int i = 1; i < n; i++)
                    if (!*fld[i]) return ex_bad(ex, path, line, "an export row has an empty field");
                if (!cur || strcmp(cur->path, fld[1]))
                    return ex_bad(ex, path, line, "an export row does not follow its image's image row");
                if (++cur->n > cur->count)
                    return ex_bad(ex, path, line, "an image has more export rows than its image row's count");
                if (grow((void **)&ex->sym, &caps, ex->nsym, sizeof *ex->sym)) goto oom;
                ex->sym[ex->nsym++] = fld[2];
            } else {
                return ex_bad(ex, path, line, "an unknown row kind");
            }
        }
        if (!nl) break;
        p = nl + 1;
    }
    if (cur && cur->n != cur->count)
        return ex_bad(ex, path, 0, "the last image row has a count its export rows do not match");
    for (size_t i = 0; i < ex->nimg; i++)
        if (ex->img[i].n) qsort(ex->sym + ex->img[i].s0, ex->img[i].n, sizeof *ex->sym, str_cmp);
    if (ex->img) qsort(ex->img, ex->nimg, sizeof *ex->img, ex_img_cmp);
    for (size_t i = 1; i < ex->nimg; i++)
        if (!strcmp(ex->img[i - 1].path, ex->img[i].path)) {
            fprintf(stderr, SY ": %s: %s has an image row twice; refusing the exports table\n", path, ex->img[i].path);
            mld_exports_free(ex);
            return MLD_MALFORMED;
        }
    if (exports_cover(floor, ex, path) != MLD_OK) { mld_exports_free(ex); return MLD_MALFORMED; }
    ex->floor = floor;
    *out = ex;
    return MLD_OK;
oom:
    fprintf(stderr, SY ": out of memory\n");
    mld_exports_free(ex);
    return MLD_UNREADABLE;
}

static const ex_img *ex_image(const mld_exports *ex, const char *path) {
    ex_img key;
    key.path = path;
    return ex->img ? bsearch(&key, ex->img, ex->nimg, sizeof key, ex_img_cmp) : NULL;
}

static int exports_cover(const mld_floor *floor, const mld_exports *ex, const char *path) {
    for (size_t i = 0; i < floor->nimg; i++)
        if (!ex_image(ex, floor->img[i].path)) {
            fprintf(stderr, SY ": %s: no image row for the floor's %s; refusing the exports table\n",
                    path, floor->img[i].path);
            return MLD_MALFORMED;
        }
    for (size_t i = 0; i < ex->nimg; i++)
        if (floor_image(floor, ex->img[i].path) < 0) {
            fprintf(stderr, SY ": %s: %s is not an image of the floor table; refusing the exports table\n",
                    path, ex->img[i].path);
            return MLD_MALFORMED;
        }
    return MLD_OK;
}

static int ex_has(const mld_exports *ex, const char *path, const char *symbol) {
    const ex_img *im = ex_image(ex, path);
    return im && im->n && bsearch(&symbol, ex->sym + im->s0, im->n, sizeof *ex->sym, str_cmp);
}

/* A re-exported library's floor image, or -1; only absolute names are followed. */
static long reexport_image(const mld_floor *f, const char *name, int *oom) {
    if (name[0] != '/') return -1;
    char *p = one_slash(name);
    if (!p) { *oom = 1; return -1; }
    long i = floor_lookup(f, p);
    free(p);
    return i;
}

const char *mld_symbol_status(const mld_floor *floor, const mld_exports *ex,
                              const char *image_path, const char *symbol) {
    int oom = 0;
    if (!floor || !ex || floor != ex->floor) return NULL;
    long top = reexport_image(floor, image_path, &oom);
    if (oom) return NULL;
    if (top < 0) return "not-floor";
    size_t *todo = malloc(floor->nimg * sizeof *todo), n = 0;
    unsigned char *seen = calloc(floor->nimg, 1);
    const char *status = "missing";
    if (!todo || !seen) { free(todo); free(seen); return NULL; }
    todo[n++] = (size_t)top;
    seen[top] = 1;
    while (n) {
        const fl_image *im = &floor->img[todo[--n]];
        if (ex_has(ex, im->path, symbol)) { status = "present"; break; }
        for (size_t d = im->d0; d < im->d0 + im->nd; d++) {
            const fl_rec *r = &floor->dep[d];
            if (strcmp(r->a, "reexport")) continue;
            long j = reexport_image(floor, r->b, &oom);
            if (oom) { status = NULL; n = 0; break; }
            if (j >= 0 && !seen[j]) { seen[j] = 1; todo[n++] = (size_t)j; }
        }
    }
    free(todo);
    free(seen);
    return status;
}

const char *mld_symbol_status_in(const mld_exports *ex, const char *image_path, const char *symbol) {
    return ex ? mld_symbol_status(ex->floor, ex, image_path, symbol) : NULL;
}

typedef struct { int ordinal, weak; char *symbol; size_t seq; } sy_bind;
typedef struct { sy_bind *b; size_t n, cap; int oom; } sy_binds;

static void sy_collect(const mimp_row *r, void *ctx) {
    sy_binds *s = ctx;
    if (s->oom || r->ordinal < 1) return;
    if (grow((void **)&s->b, &s->cap, s->n, sizeof *s->b) || !(s->b[s->n].symbol = dup_s(r->symbol))) {
        s->oom = 1;
        return;
    }
    s->b[s->n].ordinal = r->ordinal;
    s->b[s->n].weak = r->weak != 0;
    s->b[s->n].seq = s->n;
    s->n++;
}

static int sy_key_cmp(const void *a, const void *b) {
    const sy_bind *x = a, *y = b;
    if (x->ordinal != y->ordinal) return x->ordinal < y->ordinal ? -1 : 1;
    int c = strcmp(x->symbol, y->symbol);
    if (c) return c;
    return x->seq < y->seq ? -1 : x->seq > y->seq;
}
static int sy_seq_cmp(const void *a, const void *b) {
    const sy_bind *x = a, *y = b;
    return x->seq < y->seq ? -1 : x->seq > y->seq;
}

int mld_symbols(const char *file, const char *root, const mld_floor *floor, const mld_exports *ex,
                void (*row)(const mld_sym_row *, void *), void *ctx) {
    mld_opts o = { root, NULL, MLD_EXEC_SELF, NULL, NULL, NULL, NULL, 0, NULL };
    return mld_symbols_opts(file, floor, ex, &o, row, ctx);
}

static int mld_symbols_opts_(const char *file, const mld_floor *floor, const mld_exports *ex, const mld_opts *o,
                     void (*row)(const mld_sym_row *, void *), void *ctx) {

    if (!floor || !ex) {
        fprintf(stderr, SY ": no exports table\n");
        return MLD_MALFORMED;
    }
    if (floor != ex->floor) {
        fprintf(stderr, SY ": the exports table was opened against another floor table\n");
        return MLD_MALFORMED;
    }
    graph g;
    memset(&g, 0, sizeof g);
    g.file = file;
    g.floor = floor;
    char *rootdup = NULL, **at = NULL, *absent = NULL, *unknown = NULL, arch[32];
    uint8_t *buf = NULL;
    size_t size;
    node *top = NULL;
    sy_binds s;
    mi_image im;
    memset(&s, 0, sizeof s);
    int ro = graph_opts(&g, o, &rootdup);
    if (ro) { fail(&g, ro); goto done; }
    int r = load_top(&g.o, SY, file, &top, &buf, &size);
    if (r == SL_NONE) {
        fprintf(stderr, SY ": %s: has no x86_64 slice\n", file);
        why_set(&g.o, MLD_WHY_NO_SLICE, file);
        r = MLD_MALFORMED;
    }
    if (r < 0) { fail(&g, r); goto done; }
    if (x86_64_slice(buf, size, &im) != SL_FOUND) {
        fprintf(stderr, SY ": %s: not a readable Mach-O\n", file);
        why_set(&g.o, MLD_WHY_NOT_MACHO, file);
        fail(&g, MLD_MALFORMED);
        goto done;
    }
    ma_describe(im.hdr->cputype, im.hdr->cpusubtype, arch);
    if (mimp_report(im.buf, im.size, sy_collect, &s) != MIMP_OK) {
        fprintf(stderr, SY ": %s: its x86_64 slice's binds are refused (see above)\n", file);
        why_set(&g.o, MLD_WHY_BINDS, file);
        fail(&g, MLD_MALFORMED);
        goto done;
    }
    if (s.oom) { oom(&g); goto done; }
    if (top->nd && (!(at = calloc(top->nd, sizeof *at)) || !(absent = calloc(top->nd, 1)) ||
                  !(unknown = calloc(top->nd, 1)))) { oom(&g); goto done; }
    chain here = { top, NULL };
    for (size_t i = 0; i < top->nd; i++) {
        cand c;
        char *via = NULL;
        memset(&c, 0, sizeof c);
        int rr = resolve(&g, top, &here, top->deps[i].name, &c, &via);
        if (!rr && c.status == R_FLOOR) { at[i] = c.path; c.path = NULL; }
        if (!rr && c.status == R_UNRESOLVED && is_system(top->deps[i].name)) absent[i] = 1;
        if (!rr && (c.status == R_UNKNOWN || c.status == R_OUTSIDE || c.status == R_CYCLE)) unknown[i] = 1;
        cand_drop(&c);
        free(via);
        if (rr) goto done;
    }
    if (s.n) qsort(s.b, s.n, sizeof *s.b, sy_key_cmp);
    size_t kept = 0;
    for (size_t i = 0; i < s.n; i++) {
        if (kept && s.b[kept - 1].ordinal == s.b[i].ordinal && !strcmp(s.b[kept - 1].symbol, s.b[i].symbol)) {
            s.b[kept - 1].weak &= s.b[i].weak;
            free(s.b[i].symbol);
            continue;
        }
        s.b[kept++] = s.b[i];
    }
    s.n = kept;
    if (s.n) qsort(s.b, s.n, sizeof *s.b, sy_seq_cmp);
    for (size_t i = 0; i < s.n; i++) {
        const sy_bind *b = &s.b[i];
        const char *st = "not-floor";
        if ((size_t)b->ordinal > top->nd) continue;
        if (at[b->ordinal - 1]) {
            if (!(st = mld_symbol_status(floor, ex, at[b->ordinal - 1], b->symbol))) { oom(&g); goto done; }
        } else if (absent[b->ordinal - 1]) {
            st = "missing";
        } else if (unknown[b->ordinal - 1]) {
            st = "unknown";
        }
        if (!strcmp(st, "missing") && b->weak) st = "weak-missing";
        mld_sym_row out = { arch, top->deps[b->ordinal - 1].name, b->symbol, st, b->weak };
        row(&out, ctx);
    }
done:
    if (at) for (size_t i = 0; i < top->nd; i++) free(at[i]);
    free(at);
    free(absent);
    free(unknown);
    for (size_t i = 0; i < s.n; i++) free(s.b[i].symbol);
    free(s.b);
    free(buf);
    node_free(top);
    free(rootdup);
    node_free(g.exec);
    return g.rc;
}

int mld_resolve_opts(const char *file, const mld_floor *floor, const mld_opts *o,
                     void (*row)(const mld_row *, void *), void *ctx) {
    int r = mld_resolve_opts_(file, floor, o, row, ctx);
    if (r != MLD_OK) why_set(o, MLD_WHY_OTHER, NULL);
    return r;
}

int mld_symbols_opts(const char *file, const mld_floor *floor, const mld_exports *ex, const mld_opts *o,
                     void (*row)(const mld_sym_row *, void *), void *ctx) {
    int r = mld_symbols_opts_(file, floor, ex, o, row, ctx);
    if (r != MLD_OK) why_set(o, MLD_WHY_OTHER, NULL);
    return r;
}

int mld_cxx_runtimes_opts(const char *target, const mld_floor *floor, const mld_opts *o,
                          void (*row)(const mld_cxx_row *, void *), void *ctx) {
    int r = mld_cxx_runtimes_opts_(target, floor, o, row, ctx);
    if (r != MLD_OK) why_set(o, MLD_WHY_OTHER, NULL);
    return r;
}
