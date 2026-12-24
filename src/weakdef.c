/* weakdef.c -- `weak-def announce` and the `weak-defs` report. See weakdef.h. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <limits.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/stat.h>
#include <mach-o/loader.h>
#include <mach-o/fat.h>

#include "weakdef.h"
#include "arch_names.h"
#include "binddata.h"
#include "exports.h"
#include "fat.h"
#include "image.h"
#include "mach_compat.h"
#include "ordinals.h"
#include "rewrite.h"

#define WHAT "drydock-macho-rewrite: weak-def announce"

static int mwd_is_announcement(const mbd_entry *e) {
    return e->seg == MBD_NO_ADDRESS && (e->flags & BIND_SYMBOL_FLAGS_NON_WEAK_DEFINITION);
}

static int mwd_sorted(const char *who, const mbd_list *weak) {
    for (size_t i = 1; i < weak->n; i++)
        if (strcmp(weak->v[i - 1].symbol, weak->v[i].symbol) > 0) {
            fprintf(stderr, "%s: the weak-bind stream is not in name order (%s before %s), "
                            "and dyld merges it as a sorted list; refusing\n",
                    who, weak->v[i - 1].symbol, weak->v[i].symbol);
            return MR_REFUSED;
        }
    return 0;
}

static int mwd_merge_as(const char *who, mbd_list *weak, const char *const *symbols, int n, int *added,
                        unsigned char *already) {
    *added = 0;
    if (mwd_sorted(who, weak)) return MR_REFUSED;
    for (int k = 0; k < n; k++) {
        size_t at = 0, j;
        int announced = 0;
        while (at < weak->n && strcmp(weak->v[at].symbol, symbols[k]) < 0) at++;
        for (j = at; j < weak->n && strcmp(weak->v[j].symbol, symbols[k]) == 0; j++)
            if (mwd_is_announcement(&weak->v[j])) announced = 1;
        if (already) already[k] = (unsigned char)announced;
        if (announced) continue;
        mbd_entry e;
        memset(&e, 0, sizeof e);
        e.symbol = symbols[k];
        e.flags = BIND_SYMBOL_FLAGS_NON_WEAK_DEFINITION;
        e.seg = MBD_NO_ADDRESS;
        if (mbd_insert(weak, at, &e) != 0) {
            fprintf(stderr, "%s: out of memory\n", who);
            return MR_FAIL;
        }
        (*added)++;
    }
    return 0;
}

int mwd_merge(mbd_list *weak, const char *const *symbols, int n, int *added, unsigned char *already) {
    return mwd_merge_as(WHAT, weak, symbols, n, added, already);
}

typedef struct {
    int chained;
    struct dyld_info_command *di;
    struct segment_command_64 *linkedit;
} mwd_slice;

static int mwd_lc(const struct load_command *lc, void *ctx) {
    mwd_slice *s = ctx;
    if (lc->cmd == LC_DYLD_CHAINED_FIXUPS) {
        s->chained = 1;
    } else if (lc->cmd == LC_DYLD_INFO || lc->cmd == LC_DYLD_INFO_ONLY) {
        s->di = (struct dyld_info_command *)lc;
    } else if (lc->cmd == LC_SEGMENT_64) {
        struct segment_command_64 *sc = (struct segment_command_64 *)lc;
        if (strncmp(sc->segname, "__LINKEDIT", 16) == 0) s->linkedit = sc;
    }
    return 0;
}

/* What the slice's exports say of each operand; kind is a string literal of
 * src/exports.c's, so it outlives the call. */
typedef struct { const char *const *symbols; int n; const char **kind; int *weak; } mwd_exports;

static void mwd_row(const mexp_row *row, void *ctx) {
    mwd_exports *x = ctx;
    for (int k = 0; k < x->n; k++)
        if (strcmp(row->symbol, x->symbols[k]) == 0) {
            x->kind[k] = row->kind;
            x->weak[k] = row->weak;
        }
}

/* The refusals that name no one symbol name every operand. */
static void mwd_refuse(const char *who, const char *const *symbols, int n, const char *why) {
    fprintf(stderr, "%s", who);
    for (int k = 0; k < n; k++) fprintf(stderr, " %s", symbols[k]);
    fprintf(stderr, ": %s; refusing\n", why);
}

static int mwd_check_exports(const char *who, const uint8_t *buf, size_t size, const char *const *symbols, int n) {
    mwd_exports x = { symbols, n, calloc((size_t)n, sizeof(const char *)), calloc((size_t)n, sizeof(int)) };
    int rc = 0;
    if (!x.kind || !x.weak) {
        fprintf(stderr, "%s: out of memory\n", who);
        rc = MR_FAIL;
    } else if (mexp_report(buf, size, mwd_row, &x) != MEXP_OK) {
        mwd_refuse(who, symbols, n, "the image's exports cannot be read");
        rc = MR_REFUSED;
    }
    for (int k = 0; k < n && !rc; k++) {
        const char *kind = x.kind[k];
        if (!kind) {
            fprintf(stderr, "%s %s: the image does not export %s, so it has no strong "
                            "definition to announce; refusing\n", who, symbols[k], symbols[k]);
            rc = MR_REFUSED;
        } else if (x.weak[k]) {
            fprintf(stderr, "%s %s: the image exports %s as a weak definition, not a "
                            "strong one; refusing\n", who, symbols[k], symbols[k]);
            rc = MR_REFUSED;
        } else if (strcmp(kind, "reexport") == 0 || strcmp(kind, "stub-resolver") == 0 ||
                   strcmp(kind, "absolute") == 0) {
            fprintf(stderr, "%s %s: the image exports %s as %s, not a definition of its "
                            "own; refusing\n", who, symbols[k], symbols[k], kind);
            rc = MR_REFUSED;
        }
    }
    free(x.kind);
    free(x.weak);
    return rc;
}

int mwd_announce(uint8_t **pbuf, size_t *psize, const char *const *symbols, int n, mwd_report *rep) {
    return mwd_announce_each(WHAT, pbuf, psize, symbols, n, rep, NULL);
}

int mwd_announce_each(const char *who, uint8_t **pbuf, size_t *psize, const char *const *symbols, int n,
                      mwd_report *rep, unsigned char *already) {
    uint8_t *buf = *pbuf;
    size_t size = *psize;
    mi_image im;
    mwd_slice s;
    int rc;

    memset(rep, 0, sizeof *rep);
    if (mi_wrap(buf, size, &im) != 0) {
        mwd_refuse(who, symbols, n, "the image is not a readable 64-bit Mach-O");
        return MR_REFUSED;
    }
    memset(&s, 0, sizeof s);
    mi_each_lc(&im, mwd_lc, &s);
    if (s.chained) {
        mwd_refuse(who, symbols, n, "the image uses LC_DYLD_CHAINED_FIXUPS, which has no weak-bind "
                               "stream; write `fixups set classic` first");
        return MR_REFUSED;
    }
    uint32_t ft = im.hdr->filetype;
    if (ft != MH_EXECUTE && ft != MH_DYLIB && ft != MH_BUNDLE) {
        char why[160];
        snprintf(why, sizeof why, "filetype %u is not an executable, a dylib or a bundle, "
                                  "the images dyld coalesces weak definitions across", ft);
        mwd_refuse(who, symbols, n, why);
        return MR_REFUSED;
    }
    if (!s.di) {
        mwd_refuse(who, symbols, n, "no LC_DYLD_INFO, so no weak-bind stream to announce in");
        return MR_REFUSED;
    }
    const uint32_t woff = s.di->weak_bind_off, wsize = s.di->weak_bind_size;
    if (wsize && !mo_fits(woff, wsize, size)) {
        mwd_refuse(who, symbols, n, "the weak-bind stream does not fit within the image");
        return MR_REFUSED;
    }
    /* A copy: the decoded names point into it, and placing may move the image. */
    uint8_t *old = malloc(wsize ? wsize : 1);
    if (!old) { fprintf(stderr, "%s: out of memory\n", who); return MR_FAIL; }
    memcpy(old, buf + woff, wsize);
    mbd_list weak = {0};
    if ((rc = mbd_decode(old, wsize, MBD_WEAK, &weak)) != 0) {
        if (rc == MR_REFUSED) mwd_refuse(who, symbols, n, "the weak-bind stream cannot be decoded");
        else fprintf(stderr, "%s: out of memory\n", who);
        mbd_free(&weak); free(old);
        return rc;
    }
    if ((rc = mwd_sorted(who, &weak)) != 0 || n == 0 ||
        (rc = mwd_check_exports(who, buf, size, symbols, n)) != 0 ||
        (rc = mwd_merge_as(who, &weak, symbols, n, &rep->added, already)) != 0) {
        mbd_free(&weak); free(old);
        return rc;
    }
    rep->already = n - rep->added;
    rep->weak_before = rep->weak_after = wsize;
    rep->linkedit_before = rep->linkedit_after = s.linkedit ? s.linkedit->filesize : 0;

    uint8_t *nb = malloc(size);
    if (!nb) {
        fprintf(stderr, "%s: out of memory\n", who);
        mbd_free(&weak); free(old);
        return MR_FAIL;
    }
    memcpy(nb, buf, size);
    size_t nsize = size;
    if (rep->added) {
        uint8_t *enc = NULL;
        uint32_t len = 0;
        mbd_placed placed;
        mbd_list back = {0};
        size_t diff = 0;
        rc = mbd_encode(&weak, MBD_WEAK, &enc, &len);
        if (rc == MR_REFUSED)
            mwd_refuse(who, symbols, n, "the merged weak-bind stream cannot be encoded");
        if (!rc) rc = mbd_place(who, &nb, &nsize, MBD_WEAK, enc, len, len - 1, &placed);
        free(enc);
        if (!rc) {
            mi_image nim;
            mwd_slice ns;
            memset(&ns, 0, sizeof ns);
            if (mi_wrap(nb, nsize, &nim) == 0) mi_each_lc(&nim, mwd_lc, &ns);
            if (!ns.di || mbd_decode(nb + ns.di->weak_bind_off, ns.di->weak_bind_size, MBD_WEAK,
                                     &back) != 0 || !mbd_same(&back, &weak, &diff)) {
                fprintf(stderr, "%s: verification failed: the weak-bind stream written is "
                                "not the one merged (entry %zu); refusing\n", who, diff);
                rc = MR_REFUSED;
            }
            mbd_free(&back);
            rep->weak_after = placed.size_after;
            rep->linkedit_after = placed.linkedit_after;
        }
    }
    mbd_free(&weak);
    free(old);
    if (rc) { free(nb); return rc; }
    struct mach_header_64 *h = (struct mach_header_64 *)nb;
    if (!(h->flags & MH_WEAK_DEFINES)) {
        h->flags |= MH_WEAK_DEFINES;
        rep->set_weak_defines = 1;
    }
    free(buf);
    *pbuf = nb;
    *psize = nsize;
    return 0;
}

/* ---- weak-defs: the report ------------------------------------------------ */

#define WDS "drydock-macho-rewrite weak-defs"
#define WDC "drydock-macho-rewrite: weak-def announce-colliding"

typedef struct { char arch[32]; uint32_t cputype; uint8_t *buf; size_t size; } mwd_part;

/* Every 64-bit slice of buf, thin or fat; *parts is malloc'd. */
static int mwd_parts(const char *who, const char *label, const uint8_t *buf, size_t size, mwd_part **parts, size_t *n) {
    uint32_t magic = 0, narch;
    int swapped;
    *parts = NULL;
    *n = 0;
    if (size >= sizeof magic) memcpy(&magic, buf, sizeof magic);
    if (magic == FAT_MAGIC || magic == FAT_CIGAM) {
        if (mfat_parse(buf, size, &narch, &swapped) != 0) {
            fprintf(stderr, "%s: %s: a malformed fat file\n", who, label);
            return MR_REFUSED;
        }
        if (!(*parts = calloc(narch ? narch : 1, sizeof **parts))) return MR_FAIL;
        for (uint32_t i = 0; i < narch; i++) {
            mfat_arch a;
            mi_image im;
            mfat_get(buf, swapped, i, &a);
            if (mi_malformed_64(buf + a.offset, a.size)) {
                fprintf(stderr, "%s: %s: a slice is not a readable 64-bit Mach-O\n", who, label);
                free(*parts);
                *parts = NULL;
                return MR_REFUSED;
            }
            if (mi_wrap((uint8_t *)buf + a.offset, a.size, &im) != 0) continue;
            mwd_part *p = &(*parts)[(*n)++];
            ma_describe(a.cputype, a.cpusubtype, p->arch);
            p->cputype = a.cputype;
            p->buf = (uint8_t *)buf + a.offset;
            p->size = a.size;
        }
        return 0;
    }
    mi_image im;
    if (mi_wrap((uint8_t *)buf, size, &im) != 0) {
        fprintf(stderr, "%s: %s: not a readable 64-bit Mach-O\n", who, label);
        return MR_REFUSED;
    }
    if (!(*parts = calloc(1, sizeof **parts))) return MR_FAIL;
    ma_describe(im.hdr->cputype, im.hdr->cpusubtype, (*parts)->arch);
    (*parts)->cputype = im.hdr->cputype;
    (*parts)->buf = (uint8_t *)buf;
    (*parts)->size = size;
    *n = 1;
    return 0;
}

typedef struct { char **v; size_t n, cap; int want_weak, oom; } mwd_names;

static void mwd_name_row(const mexp_row *row, void *ctx) {
    mwd_names *x = ctx;
    if (x->oom) return;
    if (x->want_weak ? !row->weak
                     : (row->weak || (strcmp(row->kind, "regular") && strcmp(row->kind, "thread-local"))))
        return;
    if (x->n == x->cap) {
        size_t c = x->cap ? x->cap * 2 : 64;
        char **v = realloc(x->v, c * sizeof *v);
        if (!v) { x->oom = 1; return; }
        x->v = v;
        x->cap = c;
    }
    if (!(x->v[x->n] = strdup(row->symbol))) { x->oom = 1; return; }
    x->n++;
}

static int mwd_strp_cmp(const void *a, const void *b) {
    return strcmp(*(char *const *)a, *(char *const *)b);
}

static void mwd_names_free(mwd_names *x) {
    for (size_t i = 0; i < x->n; i++) free(x->v[i]);
    free(x->v);
}

/* The slice's strong (want_weak 0) or weak (1) definitions, sorted. */
static int mwd_defs(const char *who, const char *label, const mwd_part *p, int want_weak, mwd_names *x) {
    memset(x, 0, sizeof *x);
    x->want_weak = want_weak;
    if (mexp_report(p->buf, p->size, mwd_name_row, x) != MEXP_OK) {
        fprintf(stderr, "%s: %s: slice %s: its exports cannot be read\n", who, label, p->arch);
        mwd_names_free(x);
        return MR_REFUSED;
    }
    if (x->oom) { mwd_names_free(x); return MR_FAIL; }
    if (x->n) qsort(x->v, x->n, sizeof *x->v, mwd_strp_cmp);
    return 0;
}

/* The slice's weak-bind announcements; none when it has no LC_DYLD_INFO. */
static int mwd_announced(const char *who, const char *label, const mwd_part *p, mbd_list *weak) {
    mi_image im;
    mwd_slice s;
    memset(weak, 0, sizeof *weak);
    memset(&s, 0, sizeof s);
    if (mi_wrap(p->buf, p->size, &im) != 0) return MR_REFUSED;
    mi_each_lc(&im, mwd_lc, &s);
    if (!s.di || !s.di->weak_bind_size) return 0;
    if (!mo_fits(s.di->weak_bind_off, s.di->weak_bind_size, p->size)) {
        fprintf(stderr, "%s: %s: slice %s: the weak-bind stream does not fit within the image\n",
                who, label, p->arch);
        return MR_REFUSED;
    }
    int rc = mbd_decode(p->buf + s.di->weak_bind_off, s.di->weak_bind_size, MBD_WEAK, weak);
    if (rc == MR_REFUSED)
        fprintf(stderr, "%s: %s: slice %s: the weak-bind stream cannot be decoded\n", who, label, p->arch);
    return rc;
}

static int mwd_add(mwd_collisions *c, const char *arch, const char *symbol, const char *library,
                   int announced) {
    if (c->n == c->cap) {
        size_t cap = c->cap ? c->cap * 2 : 16;
        mwd_collision *v = realloc(c->v, cap * sizeof *v);
        if (!v) return MR_FAIL;
        c->v = v;
        c->cap = cap;
    }
    mwd_collision *r = &c->v[c->n];
    snprintf(r->arch, sizeof r->arch, "%s", arch);
    if (!(r->symbol = strdup(symbol))) return MR_FAIL;
    r->library = library;
    r->announced = announced;
    c->n++;
    return 0;
}

static int mwd_collision_cmp(const void *a, const void *b) {
    const mwd_collision *x = a, *y = b;
    int d = strcmp(x->arch, y->arch);
    if (!d) d = strcmp(x->symbol, y->symbol);
    if (!d) d = strcmp(x->library, y->library);
    return d;
}

void mwd_collisions_free(mwd_collisions *c) {
    for (size_t i = 0; i < c->n; i++) free(c->v[i].symbol);
    free(c->v);
    free(c->arches);
    for (size_t i = 0; i < c->nowned; i++) free(c->owned[i]);
    free(c->owned);
    memset(c, 0, sizeof *c);
}

/* Compares one program slice with every library. */
static int mwd_collide_part(const char *who, const char *prog_label, const mwd_part *pp, const mwd_library *libs,
                            int nlib, int strict, mwd_collisions *out) {
    mwd_names strong;
    mbd_list weak = {0};
    int rc = mwd_defs(who, prog_label, pp, 0, &strong);
    if (rc) return rc;
    if ((rc = mwd_announced(who, prog_label, pp, &weak)) != 0) { mwd_names_free(&strong); return rc; }
    const int flagged = (((const struct mach_header_64 *)pp->buf)->flags & MH_WEAK_DEFINES) != 0;
    for (int l = 0; l < nlib && !rc; l++) {
        mwd_part *lp = NULL, *pick = NULL;
        size_t nl = 0;
        if ((rc = mwd_parts(who, libs[l].label, libs[l].buf, libs[l].size, &lp, &nl)) != 0) break;
        for (size_t i = 0; i < nl && !pick; i++)
            if (strcmp(lp[i].arch, pp->arch) == 0) pick = &lp[i];
        for (size_t i = 0; i < nl && !pick; i++)
            if (lp[i].cputype == pp->cputype) pick = &lp[i];
        if (!pick && strict)
            fprintf(stderr, WDC ": %s has no %s slice; not compared, as dyld would not load it\n",
                    libs[l].label, pp->arch);
        mwd_names lw;
        if (pick && (rc = mwd_defs(who, libs[l].label, pick, 1, &lw)) == 0) {
            for (size_t k = 0; k < strong.n && !rc; k++) {
                if (!bsearch(&strong.v[k], lw.v, lw.n, sizeof *lw.v, mwd_strp_cmp)) continue;
                int announced = 0;
                for (size_t j = 0; j < weak.n && flagged; j++)
                    if (mwd_is_announcement(&weak.v[j]) && strcmp(weak.v[j].symbol, strong.v[k]) == 0)
                        announced = 1;
                rc = mwd_add(out, pp->arch, strong.v[k], libs[l].label, announced);
            }
            mwd_names_free(&lw);
        }
        free(lp);
    }
    mbd_free(&weak);
    mwd_names_free(&strong);
    return rc;
}

int mwd_collide(const char *prog_label, const uint8_t *prog, size_t psize,
                const mwd_library *libs, int nlib, mwd_collisions *out) {
    mwd_part *pp = NULL;
    size_t np = 0;
    int rc = mwd_parts(WDS, prog_label, prog, psize, &pp, &np);
    if (!rc && !(out->arches = calloc(np ? np : 1, sizeof *out->arches))) rc = MR_FAIL;
    for (size_t i = 0; i < np && !rc; i++) {
        memcpy(out->arches[out->narch++], pp[i].arch, sizeof pp[i].arch);
        rc = mwd_collide_part(WDS, prog_label, &pp[i], libs, nlib, 0, out);
    }
    free(pp);
    if (rc == MR_FAIL) fprintf(stderr, WDS ": out of memory\n");
    if (rc) return rc;
    if (out->n) qsort(out->v, out->n, sizeof *out->v, mwd_collision_cmp);
    size_t w = 0;
    for (size_t i = 0; i < out->n; i++) {
        if (w && mwd_collision_cmp(&out->v[w - 1], &out->v[i]) == 0) { free(out->v[i].symbol); continue; }
        out->v[w++] = out->v[i];
    }
    out->n = w;
    return 0;
}

int mwd_colliding(const char *prog_label, const uint8_t *slice, size_t size,
                  const mwd_library *libs, int nlib, mwd_collisions *out) {
    mwd_part *pp = NULL;
    size_t np = 0;
    int rc = mwd_parts(WDC, prog_label, slice, size, &pp, &np);
    if (!rc && np != 1) {
        fprintf(stderr, WDC ": %s: %zu 64-bit slices, where one thin slice was expected\n", prog_label, np);
        rc = MR_REFUSED;
    }
    if (!rc && !(out->arches = calloc(1, sizeof *out->arches))) rc = MR_FAIL;
    if (!rc) {
        memcpy(out->arches[out->narch++], pp[0].arch, sizeof pp[0].arch);
        rc = mwd_collide_part(WDC, prog_label, &pp[0], libs, nlib, 1, out);
    }
    free(pp);
    if (rc == MR_FAIL) fprintf(stderr, WDC ": out of memory\n");
    if (rc) return rc;
    if (out->n) qsort(out->v, out->n, sizeof *out->v, mwd_collision_cmp);
    return 0;
}

/* An operand as the script reader takes it back: quoted, with " and \\
 * escaped, when it is empty or holds a blank, either quote, a backslash or a #. */
static int mwd_bare(const char *s) { return *s && !strpbrk(s, " \t\"'\\#"); }

char *mwd_quote(const char *s) {
    size_t n = 3;
    for (const char *p = s; *p; p++) n += (*p == '"' || *p == '\\') ? 2 : 1;
    char *q = malloc(n), *w = q;
    if (!q) return NULL;
    if (mwd_bare(s)) { memcpy(q, s, strlen(s) + 1); return q; }
    *w++ = '"';
    for (; *s; s++) {
        if (*s == '"' || *s == '\\') *w++ = '\\';
        *w++ = *s;
    }
    *w++ = '"';
    *w = 0;
    return q;
}

static void mwd_operand(FILE *o, const char *s) {
    if (mwd_bare(s)) { fprintf(o, " %s", s); return; }
    fputs(" \"", o);
    for (; *s; s++) {
        if (*s == '"' || *s == '\\') fputc('\\', o);
        fputc(*s, o);
    }
    fputc('"', o);
}

static int mwd_cstrp_cmp(const void *a, const void *b) {
    return strcmp(*(const char *const *)a, *(const char *const *)b);
}

int mwd_print(const mwd_collisions *c, FILE *o) {
    int any = 0;
    fprintf(o, "arch\tsymbol\tlibrary\tannounced\n");
    for (size_t i = 0; i < c->n; i++) {
        fprintf(o, "%s\t%s\t%s\t%s\n", c->v[i].arch, c->v[i].symbol, c->v[i].library,
                c->v[i].announced ? "yes" : "no");
        if (!c->v[i].announced) any = 1;
    }
    if (!any) return 0;
    const char **libs = malloc(c->n * sizeof *libs);
    if (!libs) { fprintf(stderr, WDS ": out of memory\n"); return -1; }
    for (size_t i = 0; i < c->n; i++) libs[i] = c->v[i].library;
    qsort(libs, c->n, sizeof *libs, mwd_cstrp_cmp);
    fprintf(o, "\nweak-def announce-colliding");
    for (size_t i = 0; i < c->n; i++)
        if (!i || strcmp(libs[i - 1], libs[i])) mwd_operand(o, libs[i]);
    fputc('\n', o);
    free(libs);
    return 1;
}

/* ---- weak-defs: what FILE loads, and the comparison ---------------------- */

struct mwd_scan_ctx {
    const mld_opts *o;
    char **keys, **labels;   /* a library's real path, or the file the lookup gives; and its name */
    size_t n, cap;
    mwd_scan_info *info;
    int oom;
};

/* The host file holding PATH, malloc'd: its real path, or with a lookup the file the lookup gives. NULL with *oom 0
 * when there is none. */
static char *mwd_key(const mld_opts *o, const char *path, int *oom) {
    char real[PATH_MAX], *host = NULL;
    *oom = 0;
    if (o->lookup) {
        int r = o->lookup(o->lookup_ctx, path, &host);
        if (r < 0) { *oom = 1; return NULL; }
        if (r != MLD_LOOKUP_FOUND) { free(host); return NULL; }
        return host;
    }
    if (!realpath(path, real)) return NULL;
    if (!(host = strdup(real))) *oom = 1;
    return host;
}

/* PATH, once by its key. 0, MR_REFUSED when it has no file, or MR_FAIL. */
static int mwd_scan_add(struct mwd_scan_ctx *x, const char *path) {
    char dir[PATH_MAX], rdir[PATH_MAX], *label;
    int oom;
    char *key = mwd_key(x->o, path, &oom);
    if (!key) return oom ? MR_FAIL : MR_REFUSED;
    for (size_t i = 0; i < x->n; i++)
        if (!strcmp(x->keys[i], key)) { free(key); return 0; }
    if (x->o->lookup) {
        label = strdup(path);
    } else {
        const char *slash = strrchr(path, '/'), *leaf = slash ? slash + 1 : path;
        snprintf(dir, sizeof dir, "%.*s", slash ? (int)(slash - path) + 1 : 1, slash ? path : ".");
        if (!realpath(dir, rdir)) { free(key); return MR_REFUSED; }
        size_t len = strlen(rdir) + 1 + strlen(leaf) + 1;
        if ((label = malloc(len))) snprintf(label, len, "%s%s%s", rdir, strcmp(rdir, "/") ? "/" : "", leaf);
    }
    if (!label) { free(key); return MR_FAIL; }
    if (x->n == x->cap) {
        size_t c = x->cap ? x->cap * 2 : 16;
        char **v = realloc(x->keys, c * sizeof *v), **w;
        if (v) x->keys = v;
        if (!v || !(w = realloc(x->labels, c * sizeof *w))) { free(key); free(label); return MR_FAIL; }
        x->labels = w;
        x->cap = c;
    }
    x->keys[x->n] = key;
    x->labels[x->n++] = label;
    return 0;
}

static void mwd_scan_unread(struct mwd_scan_ctx *x, const mld_row *r) {
    x->info->unread_loads++;
    if (mld_is_system(r->install_name)) { x->info->unread_system++; return; }
    if (!strcmp(r->kind, "weak") || (x->o->lookup && r->install_name[0] == '/')) return;   /* the latter outside the input */
    if (strcmp(r->status, "missing") && strcmp(r->status, "unresolved") && strcmp(r->status, "no-slice")) return;
    fprintf(stderr, WDS ": %s loads %s, which is %s; its weak definitions cannot be compared (see `loads`)\n",
            r->loader, r->install_name, r->status);
    x->info->unread_needed++;
    if (x->info->row) x->info->row(r, 1, x->info->row_ctx);
}

static void mwd_scan_row(const mld_row *r, void *ctx) {
    struct mwd_scan_ctx *x = ctx;
    if (r->depth == 0 || x->oom) return;
    if (!strcmp(r->status, "floor")) {
        x->info->floor_skipped++;
        if (x->info->row) x->info->row(r, 0, x->info->row_ctx);
        return;
    }
    if (strcmp(r->status, "found")) { mwd_scan_unread(x, r); return; }
    int rc = mwd_scan_add(x, r->path);
    if (rc == MR_FAIL) x->oom = 1;
    else if (rc == MR_REFUSED && x->o->lookup) mwd_scan_unread(x, r);   /* found, but in no file the lookup gives */
}

static int mwd_read(const char *path, uint8_t **out, size_t *outlen) {
    int fd = open(path, O_RDONLY);
    struct stat st;
    if (fd < 0 || fstat(fd, &st) != 0 || st.st_size < 0) {
        fprintf(stderr, WDS ": %s: cannot open or read\n", path);
        if (fd >= 0) close(fd);
        return MR_REFUSED;
    }
    size_t size = (size_t)st.st_size, off = 0;
    uint8_t *buf = malloc(size ? size : 1);
    if (!buf) { fprintf(stderr, WDS ": out of memory\n"); close(fd); return MR_REFUSED; }   /* as `weak-defs` always said */
    while (off < size) {
        ssize_t n = read(fd, buf + off, size - off);
        if (n <= 0) {
            fprintf(stderr, WDS ": %s: cannot open or read\n", path);
            close(fd);
            free(buf);
            return MR_REFUSED;
        }
        off += (size_t)n;
    }
    close(fd);
    *out = buf;
    *outlen = size;
    return 0;
}

int mwd_scan(const char *file, const mld_floor *floor, const mld_opts *o, const char *const *libs, int nlib,
             mwd_collisions *out, mwd_scan_info *info) {
    struct mwd_scan_ctx x;
    int rc = 0, oom;
    memset(&x, 0, sizeof x);
    void (*hook)(const mld_row *, int, void *) = info->row;
    void *hook_ctx = info->row_ctx;
    memset(info, 0, sizeof *info);
    info->row = hook;
    info->row_ctx = hook_ctx;
    x.o = o;
    x.info = info;
    char *prog_key = mwd_key(o, file, &oom);
    if (!prog_key) {
        if (oom) fprintf(stderr, WDS ": out of memory\n");
        else fprintf(stderr, WDS ": %s: cannot open or read\n", file);
        return oom ? MR_FAIL : MR_REFUSED;
    }
    for (int i = 0; i < nlib && !rc; i++)
        if ((rc = mwd_scan_add(&x, libs[i])) == MR_REFUSED)
            fprintf(stderr, WDS ": %s: cannot open or read\n", libs[i]);
    if (!rc) {
        if (mld_resolve_opts(file, floor, o, mwd_scan_row, &x) != MLD_OK) { rc = MR_REFUSED; info->graph_failed = 1; }
        else if (x.oom) rc = MR_FAIL;
        else if (info->unread_needed) rc = MR_REFUSED;
    }
    if (!rc)
        fprintf(stderr, WDS ": %d floor image%s not compared: the floor table records no exports\n",
                info->floor_skipped, info->floor_skipped == 1 ? "" : "s");
    if (!rc && info->unread_loads)
        fprintf(stderr, WDS ": %d load%s not compared: nothing was read for %s (see `loads`)\n", info->unread_loads,
                info->unread_loads == 1 ? "" : "s", info->unread_loads == 1 ? "it" : "them");

    mwd_library *lib = calloc(x.n ? x.n : 1, sizeof *lib);
    uint8_t *prog = NULL;
    size_t psize = 0, nl = 0;
    if (!rc && !lib) rc = MR_FAIL;
    if (rc == MR_FAIL) fprintf(stderr, WDS ": out of memory\n");
    if (!rc) rc = mwd_read(prog_key, &prog, &psize);
    for (size_t i = 0; i < x.n && !rc; i++) {
        uint8_t *b;
        size_t sz;
        if (!strcmp(x.keys[i], prog_key)) continue;
        if ((rc = mwd_read(x.keys[i], &b, &sz)) != 0) break;
        lib[nl].label = x.labels[i];
        lib[nl].buf = b;
        lib[nl].size = sz;
        nl++;
    }
    out->owned = x.labels;
    out->nowned = x.n;
    if (!rc) rc = mwd_collide(file, prog, psize, lib, (int)nl, out);
    for (size_t i = 0; i < nl; i++) free((void *)lib[i].buf);
    free(lib);
    free(prog);
    free(prog_key);
    for (size_t i = 0; i < x.n; i++) free(x.keys[i]);
    free(x.keys);
    return rc;
}
