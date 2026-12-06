/* weakdef.c -- `weak-def announce`. See weakdef.h. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <mach-o/loader.h>

#include "weakdef.h"
#include "binddata.h"
#include "exports.h"
#include "image.h"
#include "mach_compat.h"
#include "ordinals.h"
#include "rewrite.h"

#define WHAT "drydock-macho-rewrite: weak-def announce"

static int mwd_is_announcement(const mbd_entry *e) {
    return e->seg == MBD_NO_ADDRESS && (e->flags & BIND_SYMBOL_FLAGS_NON_WEAK_DEFINITION);
}

int mwd_merge(mbd_list *weak, const char *const *symbols, int n, int *added) {
    size_t i;
    *added = 0;
    for (i = 1; i < weak->n; i++)
        if (strcmp(weak->v[i - 1].symbol, weak->v[i].symbol) > 0) {
            fprintf(stderr, WHAT ": the weak-bind stream is not in name order (%s before %s), "
                            "and dyld merges it as a sorted list; refusing\n",
                    weak->v[i - 1].symbol, weak->v[i].symbol);
            return MR_REFUSED;
        }
    for (int k = 0; k < n; k++) {
        size_t at = 0, j;
        int announced = 0;
        while (at < weak->n && strcmp(weak->v[at].symbol, symbols[k]) < 0) at++;
        for (j = at; j < weak->n && strcmp(weak->v[j].symbol, symbols[k]) == 0; j++)
            if (mwd_is_announcement(&weak->v[j])) announced = 1;
        if (announced) continue;
        mbd_entry e;
        memset(&e, 0, sizeof e);
        e.symbol = symbols[k];
        e.flags = BIND_SYMBOL_FLAGS_NON_WEAK_DEFINITION;
        e.seg = MBD_NO_ADDRESS;
        if (mbd_insert(weak, at, &e) != 0) {
            fprintf(stderr, WHAT ": out of memory\n");
            return MR_FAIL;
        }
        (*added)++;
    }
    return 0;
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
static void mwd_refuse(const char *const *symbols, int n, const char *why) {
    fprintf(stderr, WHAT);
    for (int k = 0; k < n; k++) fprintf(stderr, " %s", symbols[k]);
    fprintf(stderr, ": %s; refusing\n", why);
}

static int mwd_check_exports(const uint8_t *buf, size_t size, const char *const *symbols, int n) {
    mwd_exports x = { symbols, n, calloc((size_t)n, sizeof(const char *)), calloc((size_t)n, sizeof(int)) };
    int rc = 0;
    if (!x.kind || !x.weak) {
        fprintf(stderr, WHAT ": out of memory\n");
        rc = MR_FAIL;
    } else if (mexp_report(buf, size, mwd_row, &x) != MEXP_OK) {
        mwd_refuse(symbols, n, "the image's exports cannot be read");
        rc = MR_REFUSED;
    }
    for (int k = 0; k < n && !rc; k++) {
        const char *kind = x.kind[k];
        if (!kind) {
            fprintf(stderr, WHAT " %s: the image does not export %s, so it has no strong "
                            "definition to announce; refusing\n", symbols[k], symbols[k]);
            rc = MR_REFUSED;
        } else if (x.weak[k]) {
            fprintf(stderr, WHAT " %s: the image exports %s as a weak definition, not a "
                            "strong one; refusing\n", symbols[k], symbols[k]);
            rc = MR_REFUSED;
        } else if (strcmp(kind, "reexport") == 0 || strcmp(kind, "stub-resolver") == 0 ||
                   strcmp(kind, "absolute") == 0) {
            fprintf(stderr, WHAT " %s: the image exports %s as %s, not a definition of its "
                            "own; refusing\n", symbols[k], symbols[k], kind);
            rc = MR_REFUSED;
        }
    }
    free(x.kind);
    free(x.weak);
    return rc;
}

int mwd_announce(uint8_t **pbuf, size_t *psize, const char *const *symbols, int n, mwd_report *rep) {
    uint8_t *buf = *pbuf;
    size_t size = *psize;
    mi_image im;
    mwd_slice s;
    int rc;

    memset(rep, 0, sizeof *rep);
    if (mi_wrap(buf, size, &im) != 0) {
        mwd_refuse(symbols, n, "the image is not a readable 64-bit Mach-O");
        return MR_REFUSED;
    }
    memset(&s, 0, sizeof s);
    mi_each_lc(&im, mwd_lc, &s);
    if (s.chained) {
        mwd_refuse(symbols, n, "the image uses LC_DYLD_CHAINED_FIXUPS, which has no weak-bind "
                               "stream; write `fixups set classic` first");
        return MR_REFUSED;
    }
    uint32_t ft = im.hdr->filetype;
    if (ft != MH_EXECUTE && ft != MH_DYLIB && ft != MH_BUNDLE) {
        char why[160];
        snprintf(why, sizeof why, "filetype %u is not an executable, a dylib or a bundle, "
                                  "the images dyld coalesces weak definitions across", ft);
        mwd_refuse(symbols, n, why);
        return MR_REFUSED;
    }
    if (!s.di) {
        mwd_refuse(symbols, n, "no LC_DYLD_INFO, so no weak-bind stream to announce in");
        return MR_REFUSED;
    }
    const uint32_t woff = s.di->weak_bind_off, wsize = s.di->weak_bind_size;
    if (wsize && !mo_fits(woff, wsize, size)) {
        mwd_refuse(symbols, n, "the weak-bind stream does not fit within the image");
        return MR_REFUSED;
    }
    /* A copy: the decoded names point into it, and placing may move the image. */
    uint8_t *old = malloc(wsize ? wsize : 1);
    if (!old) { fprintf(stderr, WHAT ": out of memory\n"); return MR_FAIL; }
    memcpy(old, buf + woff, wsize);
    mbd_list weak = {0};
    if ((rc = mbd_decode(old, wsize, MBD_WEAK, &weak)) != 0) {
        if (rc == MR_REFUSED) mwd_refuse(symbols, n, "the weak-bind stream cannot be decoded");
        else fprintf(stderr, WHAT ": out of memory\n");
        mbd_free(&weak); free(old);
        return rc;
    }
    if ((rc = mwd_check_exports(buf, size, symbols, n)) != 0 ||
        (rc = mwd_merge(&weak, symbols, n, &rep->added)) != 0) {
        mbd_free(&weak); free(old);
        return rc;
    }
    rep->already = n - rep->added;
    rep->weak_before = rep->weak_after = wsize;
    rep->linkedit_before = rep->linkedit_after = s.linkedit ? s.linkedit->filesize : 0;

    uint8_t *nb = malloc(size);
    if (!nb) {
        fprintf(stderr, WHAT ": out of memory\n");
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
            mwd_refuse(symbols, n, "the merged weak-bind stream cannot be encoded");
        if (!rc) rc = mbd_place(WHAT, &nb, &nsize, MBD_WEAK, enc, len, len - 1, &placed);
        free(enc);
        if (!rc) {
            mi_image nim;
            mwd_slice ns;
            memset(&ns, 0, sizeof ns);
            if (mi_wrap(nb, nsize, &nim) == 0) mi_each_lc(&nim, mwd_lc, &ns);
            if (!ns.di || mbd_decode(nb + ns.di->weak_bind_off, ns.di->weak_bind_size, MBD_WEAK,
                                     &back) != 0 || !mbd_same(&back, &weak, &diff)) {
                fprintf(stderr, WHAT ": verification failed: the weak-bind stream written is "
                                "not the one merged (entry %zu); refusing\n", diff);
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
