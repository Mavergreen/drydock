/* weaken.c -- `import weaken` and `import flatten`. See weaken.h. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <mach-o/loader.h>
#include <mach-o/nlist.h>

#include "weaken.h"
#include "binddata.h"
#include "image.h"
#include "ordinals.h"
#include "redirect.h"
#include "rewrite.h"
#include "mach_compat.h"

enum { MWK_WEAKEN, MWK_FLATTEN };
typedef struct { int mode; const char *what, *verb, *verbing; } mwk_how;
static const mwk_how mwk_weakening = { MWK_WEAKEN, "drydock-macho-rewrite: import weaken",
                                       "weaken", "weakening" };
static const mwk_how mwk_flattening = { MWK_FLATTEN, "drydock-macho-rewrite: import flatten",
                                        "flatten", "flattening" };

static int mwk_match(const mrd_sel *sel, const mbd_entry *e) {
    return e->seg != MBD_NO_ADDRESS && e->symbol && strcmp(e->symbol, sel->symbol) == 0 &&
           e->ordinal >= 1 && e->ordinal <= sel->n && sel->from[e->ordinal];
}

static int mwk_decode(const mwk_how *h, const uint8_t *buf, uint32_t off, uint32_t size,
                      int which, const char *name, mbd_list *out) {
    int rc;
    if (size == 0) return 0;
    if ((rc = mbd_decode(buf + off, size, which, out)) == MR_REFUSED)
        fprintf(stderr, "%s: the %s stream cannot be decoded; refusing\n", h->what, name);
    else if (rc)
        fprintf(stderr, "%s: out of memory\n", h->what);
    return rc;
}

static void mwk_free3(mbd_list *a, mbd_list *b, mbd_list *c) {
    mbd_free(a); mbd_free(b); mbd_free(c);
}

/* Does the lazy program holding `l` set its own library ordinal? dyld's lazy
 * binder starts each program at ordinal 0, so a program that does not names
 * no library, whatever the stream set before it. */
static int mwk_own_ordinal(const mrd_events *lev, const uint8_t *base, const mbd_entry *l) {
    for (size_t k = 0; k < lev->n; k++) {
        const mo_bind_state *b = &lev->v[k];
        uint32_t program = b->done_at ? (uint32_t)(b->done_at + 1 - base) : 0;
        uint64_t step = 8 + b->skip;
        if (program != l->program || b->seg != l->seg || l->offset < b->offset ||
            (l->offset - b->offset) % step || (l->offset - b->offset) / step >= b->count)
            continue;
        return b->ord_at && !(b->done_at && b->ord_at < b->done_at);
    }
    return 0;
}

/* Weaken: the bind list `want` is the old one with every match flagged, then
 * a copy of each lazy match whose slot the bind stream does not already bind.
 * Flatten: every match in `want` and `wlazy` is flat lookup. MR_REFUSED, naming
 * why, when a lazy match to copy has no ordinal of its own. */
static int mwk_intend(const mwk_how *h, const mbd_list *bind, const mbd_list *lazy,
                      const mrd_events *lev, const uint8_t *lbase, const mrd_sel *sel,
                      mbd_list *want, mbd_list *wlazy, mwk_report *rep) {
    int mode = h->mode;
    size_t k, j;
    for (k = 0; k < bind->n; k++) {
        mbd_entry e = bind->v[k];
        if (mwk_match(sel, &e)) {
            if (mode == MWK_FLATTEN) e.ordinal = MO_ORD_FLAT;
            else e.flags |= BIND_SYMBOL_FLAGS_WEAK_IMPORT;
            rep->bind++;
        }
        if (mbd_insert(want, want->n, &e) != 0) return MR_FAIL;
    }
    if (mode == MWK_FLATTEN) {
        for (k = 0; k < lazy->n; k++) {
            mbd_entry e = lazy->v[k];
            if (mwk_match(sel, &e)) { e.ordinal = MO_ORD_FLAT; rep->lazy_flat++; }
            if (mbd_insert(wlazy, wlazy->n, &e) != 0) return MR_FAIL;
        }
        return 0;
    }
    for (k = 0; k < lazy->n; k++) {
        const mbd_entry *l = &lazy->v[k];
        int bound = 0;
        if (!mwk_match(sel, l)) continue;
        for (j = 0; j < want->n && !bound; j++)
            bound = mwk_match(sel, &want->v[j]) && want->v[j].seg == l->seg &&
                    want->v[j].offset == l->offset;
        if (bound) continue;
        if (!mwk_own_ordinal(lev, lbase, l)) {
            fprintf(stderr, "%s: the lazy bind of %s sets no library ordinal of its "
                            "own; refusing\n", h->what, sel->symbol);
            return MR_REFUSED;
        }
        mbd_entry e;
        memset(&e, 0, sizeof e);
        e.symbol = l->symbol;
        e.flags = BIND_SYMBOL_FLAGS_WEAK_IMPORT;
        e.ordinal = l->ordinal;
        e.type = BIND_TYPE_POINTER;
        e.seg = l->seg;
        e.offset = l->offset;
        e.addend = l->addend;
        if (mbd_insert(want, want->n, &e) != 0) return MR_FAIL;
        rep->lazy_moved++;
    }
    return 0;
}

static void mwk_nlist_edit(int mode, struct nlist_64 *n) {
    if (mode == MWK_FLATTEN) {
        uint16_t d = n->n_desc;
        SET_LIBRARY_ORDINAL(d, DYNAMIC_LOOKUP_ORDINAL);
        n->n_desc = d;
    } else {
        n->n_desc |= N_WEAK_REF;
    }
}

static int mwk_lazy_match(const mrd_sel *sel, const mo_bind_state *b) {
    return b->symbol && strcmp(b->symbol, sel->symbol) == 0 && b->ordinal >= 1 &&
           b->ordinal <= sel->n && sel->from[b->ordinal];
}

/* Weaken flags each matching lazy bind's SET_SYMBOL_TRAILING_FLAGS_IMM, the
 * byte before its name. MR_REFUSED, naming why, when that opcode also serves
 * a bind that stays. */
static int mwk_lazy_flaggable(const mwk_how *h, const mrd_events *lev, const mrd_sel *sel) {
    for (size_t k = 0; k < lev->n; k++) {
        if (!mwk_lazy_match(sel, &lev->v[k])) continue;
        for (size_t j = 0; j < lev->n; j++) {
            if (lev->v[j].symbol != lev->v[k].symbol || mwk_lazy_match(sel, &lev->v[j])) continue;
            fprintf(stderr, "%s: the lazy bind of %s from that library shares its symbol "
                            "opcode with one from another; refusing\n", h->what, sel->symbol);
            return MR_REFUSED;
        }
    }
    return 0;
}

/* The lazy stream as it should come back: for weaken with each matching
 * program's symbol opcode flagged WEAK_IMPORT, for flatten with its one
 * ordinal byte now SET_DYLIB_SPECIAL_IMM flat. `e` holds a copy of it. */
static long mwk_lazy_edit(int mode, uint8_t *e, const uint8_t *base,
                          const mrd_events *lev, const mrd_sel *sel) {
    long n = 0;
    for (size_t k = 0; k < lev->n; k++) {
        const mo_bind_state *b = &lev->v[k];
        if (!mwk_lazy_match(sel, b)) continue;
        if (mode == MWK_FLATTEN)
            e[b->ord_at - base] =
                BIND_OPCODE_SET_DYLIB_SPECIAL_IMM | (BIND_SPECIAL_DYLIB_FLAT_LOOKUP & BIND_IMMEDIATE_MASK);
        else
            e[(const uint8_t *)b->symbol - 1 - base] |= BIND_SYMBOL_FLAGS_WEAK_IMPORT;
        n += (long)b->count;
    }
    return n;
}

static uint8_t *mwk_expected_lazy(int mode, const uint8_t *buf,
                                  const struct dyld_info_command *di,
                                  const mrd_events *lev, const mrd_sel *sel) {
    uint8_t *e = malloc(di->lazy_bind_size ? di->lazy_bind_size : 1);
    if (!e) return NULL;
    memcpy(e, buf + di->lazy_bind_off, di->lazy_bind_size);
    mwk_lazy_edit(mode, e, buf + di->lazy_bind_off, lev, sel);
    return e;
}

static int mwk_same_bytes(const uint8_t *a, uint32_t aoff, uint32_t asize,
                          const uint8_t *b, uint32_t boff, uint32_t bsize) {
    return aoff == boff && asize == bsize && memcmp(a + aoff, b + boff, asize) == 0;
}

static int mwk_run(const mwk_how *h, uint8_t **pbuf, size_t *psize, const char *symbol,
                   const char *lib, mwk_report *rep) {
    uint8_t *buf = *pbuf;
    size_t size = *psize;
    mi_image im;
    mrd_slice s;
    unsigned char islib[MO_MAX_DYLIBS + 1];
    int i, rc;

    memset(rep, 0, sizeof *rep);
    if (mi_wrap(buf, size, &im) != 0) {
        fprintf(stderr, "%s: the image is not a readable 64-bit Mach-O\n", h->what);
        return MR_REFUSED;
    }
    memset(&s, 0, sizeof s);
    mi_each_lc(&im, mrd_lc, &s);
    if (s.chained) {
        fprintf(stderr, "%s: the image uses LC_DYLD_CHAINED_FIXUPS; put "
                        "`fixups set classic` before this statement\n", h->what);
        return MR_REFUSED;
    }
    if (s.lazy_load) {
        fprintf(stderr, "%s: LC_LAZY_LOAD_DYLIB present; its place in the ordinal "
                        "sequence has never been established, so refusing rather "
                        "than guessing which library an ordinal names\n", h->what);
        return MR_REFUSED;
    }
    memset(islib, 0, sizeof islib);
    for (i = 1; i <= s.n; i++) {
        if (!s.names[i]) {
            fprintf(stderr, "%s: dylib load command %d has no name inside it; refusing\n",
                    h->what, i);
            return MR_REFUSED;
        }
        if (strcmp(s.names[i], lib) == 0) { islib[i] = 1; if (!rep->lib) rep->lib = i; }
    }
    if (!(im.hdr->flags & MH_TWOLEVEL)) {
        fprintf(stderr, "%s: flat namespace: no import names a library, so there "
                        "is none to %s\n", h->what, h->verb);
        return MR_REFUSED;
    }
    if (!rep->lib) return 0;
    if (!s.di) {
        fprintf(stderr, "%s: no LC_DYLD_INFO: this image binds through relocation "
                        "entries, which import %s does not rewrite\n", h->what, h->verb);
        return MR_REFUSED;
    }
    const struct dyld_info_command *di = s.di;
    if (!mo_fits(di->bind_off, di->bind_size, size) ||
        !mo_fits(di->lazy_bind_off, di->lazy_bind_size, size) ||
        !mo_fits(di->weak_bind_off, di->weak_bind_size, size)) {
        fprintf(stderr, "%s: a bind stream does not fit within the %zu-byte image; "
                        "refusing\n", h->what, size);
        return MR_REFUSED;
    }
    if (s.st && (!mo_fits(s.st->symoff, (uint64_t)s.st->nsyms * sizeof(struct nlist_64), size) ||
                 !mo_fits(s.st->stroff, s.st->strsize, size))) {
        fprintf(stderr, "%s: LC_SYMTAB does not fit within the %zu-byte image; "
                        "refusing\n", h->what, size);
        return MR_REFUSED;
    }

    mrd_sel sel = { symbol, islib, s.n };
    mbd_list bind = {0}, lazy = {0}, weak = {0}, want = {0}, wlazy = {0};
    mrd_events lev = {0};
    if ((rc = mwk_decode(h, buf, di->bind_off, di->bind_size, MBD_BIND, "bind", &bind)) != 0 ||
        (rc = mwk_decode(h, buf, di->lazy_bind_off, di->lazy_bind_size, MBD_LAZY, "lazy bind", &lazy)) != 0 ||
        (rc = mwk_decode(h, buf, di->weak_bind_off, di->weak_bind_size, MBD_WEAK, "weak bind", &weak)) != 0) {
        mwk_free3(&bind, &lazy, &weak);
        return rc;
    }
    if ((rc = mrd_walk(h->what, buf, di->lazy_bind_off, di->lazy_bind_size, "lazy bind", &lev)) != 0 ||
        (h->mode == MWK_FLATTEN &&
         (rc = mrd_lazy_patchable(h->what, h->verb, h->verbing, &lev, &sel, MO_ORD_FLAT)) != 0) ||
        (h->mode == MWK_WEAKEN && (rc = mwk_lazy_flaggable(h, &lev, &sel)) != 0)) {
        mwk_free3(&bind, &lazy, &weak); free(lev.v);
        return rc;
    }
    size_t k;
    for (k = 0; k < weak.n; k++)
        if (weak.v[k].seg != MBD_NO_ADDRESS && strcmp(weak.v[k].symbol, symbol) == 0) rep->weak++;
    if ((rc = mwk_intend(h, &bind, &lazy, &lev, buf + di->lazy_bind_off, &sel, &want, &wlazy,
                         rep)) != 0) {
        if (rc == MR_FAIL) fprintf(stderr, "%s: out of memory\n", h->what);
        mwk_free3(&bind, &lazy, &weak); mbd_free(&want); mbd_free(&wlazy); free(lev.v);
        return rc;
    }

    rep->bind_before = rep->bind_after = di->bind_size;
    rep->linkedit_before = rep->linkedit_after = s.linkedit ? s.linkedit->filesize : 0;

    uint8_t *nb = malloc(size);
    if (!nb) {
        fprintf(stderr, "%s: out of memory\n", h->what);
        mwk_free3(&bind, &lazy, &weak); mbd_free(&want); mbd_free(&wlazy); free(lev.v);
        return MR_FAIL;
    }
    memcpy(nb, buf, size);
    size_t nsize = size;
    if (rep->bind + rep->lazy_moved) {
        uint8_t *enc = NULL;
        uint32_t len = 0, live;
        mbd_placed placed;
        rc = mbd_encode(&want, MBD_BIND, &enc, &len);
        if (rc == MR_REFUSED)
            fprintf(stderr, "%s: the %sed bind stream cannot be encoded; refusing\n",
                    h->what, h->verb);
        else if (rc)
            fprintf(stderr, "%s: out of memory\n", h->what);
        if (!rc) {
            for (live = len; live && enc[live - 1] == 0; live--) ;
            rc = mbd_place(h->what, &nb, &nsize, MBD_BIND, enc, len, live, &placed);
        }
        free(enc);
        if (!rc) {
            rep->bind_after = placed.size_after;
            rep->linkedit_after = placed.linkedit_after;
        }
    }
    if (!rc && h->mode == MWK_FLATTEN) mrd_lazy_patch(nb, buf, &lev, &sel, MO_ORD_FLAT);
    if (!rc && h->mode == MWK_WEAKEN)
        rep->lazy_flagged = mwk_lazy_edit(MWK_WEAKEN, nb + di->lazy_bind_off,
                                          buf + di->lazy_bind_off, &lev, &sel);
    if (!rc && s.st) {
        struct nlist_64 *syms = (struct nlist_64 *)(nb + s.st->symoff);
        for (uint32_t q = 0; q < s.st->nsyms; q++) {
            if (!mrd_nlist_selected(nb, s.st, &syms[q], &sel)) continue;
            mwk_nlist_edit(h->mode, &syms[q]);
            rep->nlist++;
        }
    }

    mi_image nim;
    mrd_slice ns;
    memset(&ns, 0, sizeof ns);
    if (!rc && (mi_wrap(nb, nsize, &nim) != 0 || (mi_each_lc(&nim, mrd_lc, &ns), !ns.di))) {
        fprintf(stderr, "%s: internal error: the copy is not a Mach-O\n", h->what);
        rc = MR_FAIL;
    }
    if (!rc) {
        const struct dyld_info_command *ndi = ns.di;
        mbd_list back = {0}, lback = {0};
        size_t diff = 0;
        uint8_t *elazy = mwk_expected_lazy(h->mode, buf, di, &lev, &sel);
        if (!elazy) {
            fprintf(stderr, "%s: out of memory\n", h->what);
            rc = MR_FAIL;
        } else if (ndi->lazy_bind_off != di->lazy_bind_off ||
                   ndi->lazy_bind_size != di->lazy_bind_size ||
                   memcmp(elazy, nb + ndi->lazy_bind_off, di->lazy_bind_size) != 0 ||
                   !mwk_same_bytes(buf, di->weak_bind_off, di->weak_bind_size,
                                   nb, ndi->weak_bind_off, ndi->weak_bind_size)) {
            fprintf(stderr, "%s: verification failed: the lazy or weak-bind stream "
                            "changed; refusing\n", h->what);
            rc = MR_REFUSED;
        } else if (mbd_decode(nb + ndi->bind_off, ndi->bind_size, MBD_BIND, &back) != 0 ||
                   !mbd_same(&back, &want, &diff)) {
            fprintf(stderr, "%s: verification failed: bind %zu is not what the %s "
                            "meant it to be; refusing\n", h->what, diff, h->verb);
            rc = MR_REFUSED;
        } else if (h->mode == MWK_FLATTEN &&
                   (mbd_decode(nb + ndi->lazy_bind_off, ndi->lazy_bind_size, MBD_LAZY, &lback) != 0 ||
                    !mbd_same(&lback, &wlazy, &diff))) {
            fprintf(stderr, "%s: verification failed: lazy bind %zu is not what the %s "
                            "meant it to be; refusing\n", h->what, diff, h->verb);
            rc = MR_REFUSED;
        }
        free(elazy);
        mbd_free(&back); mbd_free(&lback);
    }
    if (!rc && s.st) {
        const struct nlist_64 *was = (const struct nlist_64 *)(buf + s.st->symoff);
        const struct nlist_64 *now = (const struct nlist_64 *)(nb + s.st->symoff);
        for (uint32_t q = 0; q < s.st->nsyms && !rc; q++) {
            struct nlist_64 expect = was[q];
            if (mrd_nlist_selected(buf, s.st, &was[q], &sel)) mwk_nlist_edit(h->mode, &expect);
            if (memcmp(&expect, &now[q], sizeof expect) != 0) {
                fprintf(stderr, "%s: verification failed: symbol-table entry %u is "
                                "not what the %s meant it to be; refusing\n", h->what, q, h->verb);
                rc = MR_REFUSED;
            }
        }
    }
    mwk_free3(&bind, &lazy, &weak);
    mbd_free(&want); mbd_free(&wlazy); free(lev.v);
    if (rc) { free(nb); return rc; }
    free(buf);
    *pbuf = nb;
    *psize = nsize;
    return 0;
}

int mwk_weaken(uint8_t **pbuf, size_t *psize, const char *symbol, const char *lib,
               mwk_report *rep) {
    return mwk_run(&mwk_weakening, pbuf, psize, symbol, lib, rep);
}

int mwk_flatten(uint8_t **pbuf, size_t *psize, const char *symbol, const char *lib,
                mwk_report *rep) {
    return mwk_run(&mwk_flattening, pbuf, psize, symbol, lib, rep);
}
