/* platform: realpath, fchdir and mkdtemp under -std=c99: _XOPEN_SOURCE on glibc, _DARWIN_C_SOURCE keeps the rest
 * visible on a Mac */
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

typedef struct { const char *addr; size_t alen; mw_kind kind; size_t member, root; int in_ar, stage; } cont;
typedef struct { const char *path; size_t m; int h; } ix_ent;
typedef struct { ix_ent *e; size_t n; } ix;

typedef struct {
    vd_inventory *inv;
    size_t cap_m, cap_r;
    cont *stk;
    size_t nstk, cap_stk;
    size_t input, input_root;
    const char *input_addr;
    const char *rename;     /* "#N:" before each address of this INPUT, or NULL */
    int input_dir;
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
        fprintf(stderr, "drydock-verdict: cannot write the stage: %s\n", strerror(e));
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
        if ((is_main || is_h) && c->stage && !m->problem && mm->data && image_ft) {
            if (is_main || !fat->staged) rc = stage_member(b, c->member, 0, mm->data, mm->size, &fat->staged);
            else rc = stage_member(b, c->member, 1, mm->data, mm->size, &fat->staged_h);
        }
    } else if (stageable && !(c && (c->kind == MW_FAT || c->kind == MW_AR)) && mm->data) {
        if ((m->kind == MW_MACHO && m->cputype == CPU_X86_64 && image_ft && m->filetype) ||
            (m->kind == MW_OPAQUE && staged_resource(rel)))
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
    if (!e) return NULL;
    const vd_member *m = &inv->m[e->m];
    int n = snprintf(buf, bufsz, "%s%s", m->address, e->h ? "!x86_64h" : m->staged_h ? "!x86_64" : "");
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
    if (!out->stage) { rmdir(tmpl); free(tmpl); return VD_STAGE_FAIL; }
    free(tmpl);
    char **prefix = calloc(n ? (size_t)n : 1, sizeof *prefix);
    if (!(out->inputs = calloc(n ? (size_t)n : 1, sizeof *out->inputs)) || !prefix) { free(prefix); return MW_NOMEM; }
    int rc = input_prefixes(inputs, n, prefix);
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
        rc = mw_walk(name, lim, visit, &b);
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
    if (rc == MW_OK) rc = build_index(out);
    return rc;
}
