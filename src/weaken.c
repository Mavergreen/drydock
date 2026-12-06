/* weaken.c -- `import weaken`. See weaken.h. */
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

#define WHAT "drydock-macho-rewrite: import weaken"

static int mwk_match(const mrd_sel *sel, const mbd_entry *e) {
    return e->seg != MBD_NO_ADDRESS && e->symbol && strcmp(e->symbol, sel->symbol) == 0 &&
           e->ordinal >= 1 && e->ordinal <= sel->n && sel->from[e->ordinal];
}

static int mwk_decode(const uint8_t *buf, uint32_t off, uint32_t size, int which,
                      const char *name, mbd_list *out) {
    int rc;
    if (size == 0) return 0;
    if ((rc = mbd_decode(buf + off, size, which, out)) == MR_REFUSED)
        fprintf(stderr, WHAT ": the %s stream cannot be decoded; refusing\n", name);
    else if (rc)
        fprintf(stderr, WHAT ": out of memory\n");
    return rc;
}

static void mwk_free3(mbd_list *a, mbd_list *b, mbd_list *c) {
    mbd_free(a); mbd_free(b); mbd_free(c);
}

/* The bind list `want` is the old one with every match flagged, then a copy
 * of each lazy match whose slot the bind stream does not already bind. */
static int mwk_intend(const mbd_list *bind, const mbd_list *lazy, const mrd_sel *sel,
                      mbd_list *want, mwk_report *rep) {
    size_t k, j;
    for (k = 0; k < bind->n; k++) {
        mbd_entry e = bind->v[k];
        if (mwk_match(sel, &e)) {
            e.flags |= BIND_SYMBOL_FLAGS_WEAK_IMPORT;
            rep->bind++;
        }
        if (mbd_insert(want, want->n, &e) != 0) return MR_FAIL;
    }
    for (k = 0; k < lazy->n; k++) {
        const mbd_entry *l = &lazy->v[k];
        int bound = 0;
        if (!mwk_match(sel, l)) continue;
        for (j = 0; j < want->n && !bound; j++)
            bound = mwk_match(sel, &want->v[j]) && want->v[j].seg == l->seg &&
                    want->v[j].offset == l->offset;
        if (bound) continue;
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

static int mwk_same_bytes(const uint8_t *a, uint32_t aoff, uint32_t asize,
                          const uint8_t *b, uint32_t boff, uint32_t bsize) {
    return aoff == boff && asize == bsize && memcmp(a + aoff, b + boff, asize) == 0;
}

int mwk_weaken(uint8_t **pbuf, size_t *psize, const char *symbol, const char *lib,
               mwk_report *rep) {
    uint8_t *buf = *pbuf;
    size_t size = *psize;
    mi_image im;
    mrd_slice s;
    unsigned char islib[MO_MAX_DYLIBS + 1];
    int i, rc;

    memset(rep, 0, sizeof *rep);
    if (mi_wrap(buf, size, &im) != 0) {
        fprintf(stderr, WHAT ": the image is not a readable 64-bit Mach-O\n");
        return MR_REFUSED;
    }
    memset(&s, 0, sizeof s);
    mi_each_lc(&im, mrd_lc, &s);
    if (s.chained) {
        fprintf(stderr, WHAT ": the image uses LC_DYLD_CHAINED_FIXUPS; put "
                        "`fixups set classic` before this statement\n");
        return MR_REFUSED;
    }
    if (s.lazy_load) {
        fprintf(stderr, WHAT ": LC_LAZY_LOAD_DYLIB present; its place in the ordinal "
                        "sequence has never been established, so refusing rather "
                        "than guessing which library an ordinal names\n");
        return MR_REFUSED;
    }
    memset(islib, 0, sizeof islib);
    for (i = 1; i <= s.n; i++) {
        if (!s.names[i]) {
            fprintf(stderr, WHAT ": dylib load command %d has no name inside it; refusing\n", i);
            return MR_REFUSED;
        }
        if (strcmp(s.names[i], lib) == 0) { islib[i] = 1; if (!rep->lib) rep->lib = i; }
    }
    if (!rep->lib) {
        fprintf(stderr, WHAT ": %s is not a library this image loads, so no import "
                        "names it; refusing\n", lib);
        return MR_REFUSED;
    }
    if (!(im.hdr->flags & MH_TWOLEVEL)) {
        fprintf(stderr, WHAT ": flat namespace: no import names a library, so there "
                        "is none to weaken\n");
        return MR_REFUSED;
    }
    if (!s.di) {
        fprintf(stderr, WHAT ": no LC_DYLD_INFO: this image binds through relocation "
                        "entries, which import weaken does not rewrite\n");
        return MR_REFUSED;
    }
    const struct dyld_info_command *di = s.di;
    if (!mo_fits(di->bind_off, di->bind_size, size) ||
        !mo_fits(di->lazy_bind_off, di->lazy_bind_size, size) ||
        !mo_fits(di->weak_bind_off, di->weak_bind_size, size)) {
        fprintf(stderr, WHAT ": a bind stream does not fit within the %zu-byte image; "
                        "refusing\n", size);
        return MR_REFUSED;
    }
    if (s.st && (!mo_fits(s.st->symoff, (uint64_t)s.st->nsyms * sizeof(struct nlist_64), size) ||
                 !mo_fits(s.st->stroff, s.st->strsize, size))) {
        fprintf(stderr, WHAT ": LC_SYMTAB does not fit within the %zu-byte image; "
                        "refusing\n", size);
        return MR_REFUSED;
    }

    mrd_sel sel = { symbol, islib, s.n };
    mbd_list bind = {0}, lazy = {0}, weak = {0}, want = {0};
    if ((rc = mwk_decode(buf, di->bind_off, di->bind_size, MBD_BIND, "bind", &bind)) != 0 ||
        (rc = mwk_decode(buf, di->lazy_bind_off, di->lazy_bind_size, MBD_LAZY, "lazy bind", &lazy)) != 0 ||
        (rc = mwk_decode(buf, di->weak_bind_off, di->weak_bind_size, MBD_WEAK, "weak bind", &weak)) != 0) {
        mwk_free3(&bind, &lazy, &weak);
        return rc;
    }
    size_t k;
    for (k = 0; k < weak.n; k++)
        if (weak.v[k].seg != MBD_NO_ADDRESS && strcmp(weak.v[k].symbol, symbol) == 0) rep->weak++;
    if ((rc = mwk_intend(&bind, &lazy, &sel, &want, rep)) != 0) {
        fprintf(stderr, WHAT ": out of memory\n");
        mwk_free3(&bind, &lazy, &weak); mbd_free(&want);
        return rc;
    }

    rep->bind_before = rep->bind_after = di->bind_size;
    rep->linkedit_before = rep->linkedit_after = s.linkedit ? s.linkedit->filesize : 0;

    uint8_t *nb = malloc(size);
    if (!nb) {
        fprintf(stderr, WHAT ": out of memory\n");
        mwk_free3(&bind, &lazy, &weak); mbd_free(&want);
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
            fprintf(stderr, WHAT ": the weakened bind stream cannot be encoded; refusing\n");
        else if (rc)
            fprintf(stderr, WHAT ": out of memory\n");
        if (!rc) {
            for (live = len; live && enc[live - 1] == 0; live--) ;
            rc = mbd_place(WHAT, &nb, &nsize, MBD_BIND, enc, len, live, &placed);
        }
        free(enc);
        if (!rc) {
            rep->bind_after = placed.size_after;
            rep->linkedit_after = placed.linkedit_after;
        }
    }
    if (!rc && s.st) {
        struct nlist_64 *syms = (struct nlist_64 *)(nb + s.st->symoff);
        for (uint32_t q = 0; q < s.st->nsyms; q++) {
            if (!mrd_nlist_selected(nb, s.st, &syms[q], &sel)) continue;
            syms[q].n_desc |= N_WEAK_REF;
            rep->nlist++;
        }
    }

    mi_image nim;
    mrd_slice ns;
    memset(&ns, 0, sizeof ns);
    if (!rc && (mi_wrap(nb, nsize, &nim) != 0 || (mi_each_lc(&nim, mrd_lc, &ns), !ns.di))) {
        fprintf(stderr, WHAT ": internal error: the copy is not a Mach-O\n");
        rc = MR_FAIL;
    }
    if (!rc) {
        const struct dyld_info_command *ndi = ns.di;
        mbd_list back = {0};
        size_t diff = 0;
        if (!mwk_same_bytes(buf, di->lazy_bind_off, di->lazy_bind_size,
                            nb, ndi->lazy_bind_off, ndi->lazy_bind_size) ||
            !mwk_same_bytes(buf, di->weak_bind_off, di->weak_bind_size,
                            nb, ndi->weak_bind_off, ndi->weak_bind_size)) {
            fprintf(stderr, WHAT ": verification failed: the lazy or weak-bind stream "
                            "changed; refusing\n");
            rc = MR_REFUSED;
        } else if (mbd_decode(nb + ndi->bind_off, ndi->bind_size, MBD_BIND, &back) != 0 ||
                   !mbd_same(&back, &want, &diff)) {
            fprintf(stderr, WHAT ": verification failed: bind %zu is not what the weaken "
                            "meant it to be; refusing\n", diff);
            rc = MR_REFUSED;
        }
        mbd_free(&back);
    }
    if (!rc && s.st) {
        const struct nlist_64 *was = (const struct nlist_64 *)(buf + s.st->symoff);
        const struct nlist_64 *now = (const struct nlist_64 *)(nb + s.st->symoff);
        for (uint32_t q = 0; q < s.st->nsyms && !rc; q++) {
            struct nlist_64 expect = was[q];
            if (mrd_nlist_selected(buf, s.st, &was[q], &sel)) expect.n_desc |= N_WEAK_REF;
            if (memcmp(&expect, &now[q], sizeof expect) != 0) {
                fprintf(stderr, WHAT ": verification failed: symbol-table entry %u is "
                                "not what the weaken meant it to be; refusing\n", q);
                rc = MR_REFUSED;
            }
        }
    }
    mwk_free3(&bind, &lazy, &weak);
    mbd_free(&want);
    if (rc) { free(nb); return rc; }
    free(buf);
    *pbuf = nb;
    *psize = nsize;
    return 0;
}
