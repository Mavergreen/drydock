/* respell.c -- library-ordinal opcodes at a new width. See respell.h. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <mach-o/loader.h>

#include "respell.h"
#include "binddata.h"
#include "image.h"
#include "ordinals.h"
#include "redirect.h"
#include "rewrite.h"
#include "uleb.h"
#include "mach_compat.h"

/* A bind's segment index is a 4-bit immediate, so no more are addressable. */
#define MRS_SEGS 16

typedef struct {
    struct dyld_info_command *di;
    const struct segment_command_64 *seg[MRS_SEGS];
    int nseg;
    const struct section_64 *helper;
} mrs_layout;

static int mrs_lc(const struct load_command *lc, void *ctx) {
    mrs_layout *l = ctx;
    if (lc->cmd == LC_DYLD_INFO || lc->cmd == LC_DYLD_INFO_ONLY) {
        l->di = (struct dyld_info_command *)lc;
    } else if (lc->cmd == LC_SEGMENT_64) {
        const struct segment_command_64 *sc = (const struct segment_command_64 *)lc;
        const struct section_64 *sect = (const struct section_64 *)(sc + 1);
        if (l->nseg < MRS_SEGS) l->seg[l->nseg] = sc;
        l->nseg++;
        for (uint32_t k = 0; k < sc->nsects; k++)
            if (strncmp(sect[k].sectname, "__stub_helper", 16) == 0) l->helper = &sect[k];
    }
    return 0;
}

static int mrs_layout_of(uint8_t *buf, size_t size, mrs_layout *l, uint32_t *cputype) {
    mi_image im;
    memset(l, 0, sizeof *l);
    if (mi_wrap(buf, size, &im) != 0) return -1;
    mi_each_lc(&im, mrs_lc, l);
    *cputype = (uint32_t)im.hdr->cputype;
    return l->di ? 0 : -1;
}

static void mrs_stream(const struct dyld_info_command *di, int which, uint32_t *off, uint32_t *size) {
    *off  = which == MBD_BIND ? di->bind_off  : which == MBD_WEAK ? di->weak_bind_off  : di->lazy_bind_off;
    *size = which == MBD_BIND ? di->bind_size : which == MBD_WEAK ? di->weak_bind_size : di->lazy_bind_size;
}

/* The opcode setting `ord` in exactly `width` bytes, or 0 when it cannot. */
static uint32_t mrs_encode(uint8_t *p, int ord, uint32_t width) {
    if (width == 1) {
        if (ord > BIND_IMMEDIATE_MASK) return 0;
        p[0] = (uint8_t)(BIND_OPCODE_SET_DYLIB_ORDINAL_IMM | ord);
        return 1;
    }
    p[0] = BIND_OPCODE_SET_DYLIB_ORDINAL_ULEB;
    return mu_encode_fixed(p + 1, (uint64_t)ord, (int)width - 1) ? width : 0;
}

static uint32_t mrs_shortest(int ord) {
    return ord <= BIND_IMMEDIATE_MASK ? 1 : 1 + (uint32_t)mu_minlen((uint64_t)ord);
}

static int mrs_by_at(const void *a, const void *b) {
    const mo_respell *x = a, *y = b;
    return x->at < y->at ? -1 : x->at > y->at;
}

/* Where stream offset `o` ends up: past every edit that starts before it. */
static uint32_t mrs_moved(const mo_respell *ops, const uint32_t *newlen, size_t n, uint32_t o) {
    int64_t d = 0;
    for (size_t k = 0; k < n && ops[k].at < o; k++) d += (int64_t)newlen[k] - (int64_t)ops[k].len;
    return (uint32_t)((int64_t)o + d);
}

static uint32_t mrs_program(const mo_bind_state *b, const uint8_t *base) {
    return b->done_at ? (uint32_t)(b->done_at + 1 - base) : 0;
}

/* The stub-helper entry pushing lazy program `program`, found through the
 * slot its bind `b` names: the file offset of its operand, or 0, with the
 * reason on stderr unless `what` is NULL. */
static size_t mrs_helper(const char *what, const uint8_t *buf, size_t size, const mrs_layout *l,
                         const mo_bind_state *b, uint32_t program) {
    const char *sym = b->symbol ? b->symbol : "a bind with no symbol";
    if (b->seg < 0 || b->seg >= l->nseg || b->seg >= MRS_SEGS || !l->helper) {
        if (what) fprintf(stderr, "%s: the lazy bind of %s names no slot a stub helper can be found "
                        "through; refusing\n", what, sym);
        return 0;
    }
    const struct segment_command_64 *sc = l->seg[b->seg];
    if (b->offset > sc->filesize || sc->filesize - b->offset < 8 ||
        !mo_fits(sc->fileoff + b->offset, 8, size)) {
        if (what) fprintf(stderr, "%s: the lazy bind of %s names a slot outside its segment's file "
                        "contents; refusing\n", what, sym);
        return 0;
    }
    uint64_t v;
    memcpy(&v, buf + sc->fileoff + b->offset, 8);
    const struct section_64 *h = l->helper;
    uint32_t imm;
    if (v < h->addr || v - h->addr > h->size || h->size - (v - h->addr) < 5 ||
        !mo_fits((uint64_t)h->offset + (v - h->addr), 5, size) ||
        buf[h->offset + (v - h->addr)] != 0x68 /* pushq $imm32 */ ||
        (memcpy(&imm, buf + h->offset + (v - h->addr) + 1, 4), imm != program)) {
        if (what) fprintf(stderr, "%s: the slot %s's lazy program binds does not lead to a stub-helper "
                        "entry pushing that program's offset (%u), so moving the program would "
                        "strand it; refusing\n", what, sym, program);
        return 0;
    }
    return (size_t)h->offset + (size_t)(v - h->addr) + 1;
}

static int mrs_same_bind(const mo_bind_state *x, const mo_bind_state *y) {
    int same_sym = (!x->symbol && !y->symbol) ||
                   (x->symbol && y->symbol && strcmp(x->symbol, y->symbol) == 0);
    return same_sym && x->flags == y->flags && x->seg == y->seg && x->type == y->type &&
           x->offset == y->offset && x->addend == y->addend && x->count == y->count &&
           x->skip == y->skip;
}

typedef struct { size_t at; uint32_t to; } mrs_patch;

int mrs_respell(const char *what, uint8_t **pbuf, size_t *psize, int which,
                const mo_respell *in_ops, size_t n, mrs_report *rep) {
    uint8_t *buf = *pbuf;
    size_t size = *psize;
    const char *name = which == MBD_BIND ? "bind" : which == MBD_WEAK ? "weak bind" : "lazy bind";
    mrs_layout l, nl;
    uint32_t cputype, ncpu, off, ssize, noff, nssize, len = 0, cur = 0;
    size_t nsize = size;
    int rc = 0;

    memset(rep, 0, sizeof *rep);
    if (mrs_layout_of(buf, size, &l, &cputype) != 0) {
        fprintf(stderr, "%s: the image has no LC_DYLD_INFO to re-spell an ordinal in; "
                        "refusing\n", what);
        return MR_REFUSED;
    }
    mrs_stream(l.di, which, &off, &ssize);
    rep->off_before = rep->off_after = off;
    rep->size_before = rep->size_after = ssize;
    if (n == 0) return 0;
    if (!mo_fits(off, ssize, size)) {
        fprintf(stderr, "%s: the %s stream does not fit within the %zu-byte image; refusing\n",
                what, name, size);
        return MR_REFUSED;
    }

    mo_respell *ops = malloc(n * sizeof *ops);
    uint32_t *newlen = malloc(n * sizeof *newlen);
    uint8_t *ns = malloc((size_t)ssize + n * 16 + 1);
    mrd_events was, now;
    mrs_patch *patch = NULL;
    size_t npatch = 0;
    uint8_t *nb = NULL;
    memset(&was, 0, sizeof was); memset(&now, 0, sizeof now);
    if (!ops || !newlen || !ns) {
        fprintf(stderr, "%s: out of memory\n", what);
        rc = MR_FAIL;
        goto out;
    }
    memcpy(ops, in_ops, n * sizeof *ops);
    qsort(ops, n, sizeof *ops, mrs_by_at);
    if ((rc = mrd_walk(what, buf, off, ssize, name, &was)) != 0) goto out;

    /* Each edit must be one ordinal opcode the walk found, whole. */
    for (size_t e = 0; e < n; e++) {
        int found = 0;
        for (size_t q = 0; q < was.n && !found; q++)
            found = was.v[q].ord_at == buf + off + ops[e].at && was.v[q].ord_len == ops[e].len;
        if (!found || ops[e].ord < 1 || ops[e].ord > MO_MAX_DYLIBS ||
            (e && ops[e].at < ops[e - 1].at + ops[e - 1].len)) {
            fprintf(stderr, "%s: internal error: edit %zu is not one library-ordinal opcode "
                            "of the %s stream; refusing\n", what, e, name);
            rc = MR_REFUSED;
            goto out;
        }
    }

    /* The new stream: every byte copied but the edited opcodes. */
    for (size_t e = 0; e < n; e++) {
        memcpy(ns + len, buf + off + cur, ops[e].at - cur);
        len += ops[e].at - cur;
        newlen[e] = mrs_encode(ns + len, ops[e].ord, ops[e].len);
        if (!newlen[e]) {
            newlen[e] = mrs_encode(ns + len, ops[e].ord, mrs_shortest(ops[e].ord));
            rep->widened++;
        }
        len += newlen[e];
        cur = ops[e].at + ops[e].len;
    }
    memcpy(ns + len, buf + off + cur, ssize - cur);
    len += ssize - cur;

    /* Every lazy program that moves takes its stub-helper entry with it. */
    if (which == MBD_LAZY) {
        patch = malloc((was.n ? was.n : 1) * sizeof *patch);
        if (!patch) { fprintf(stderr, "%s: out of memory\n", what); rc = MR_FAIL; goto out; }
        for (size_t q = 0; q < was.n; q++) {
            uint32_t p = mrs_program(&was.v[q], buf + off), to = mrs_moved(ops, newlen, n, p);
            size_t at, j;
            if (to == p) continue;
            if (cputype != CPU_TYPE_X86_64) {
                fprintf(stderr, "%s: the lazy bind of %s would move, and its stub-helper entry "
                                "is re-pointed only in an x86_64 image; refusing\n", what,
                        was.v[q].symbol ? was.v[q].symbol : "a bind with no symbol");
                rc = MR_REFUSED;
                goto out;
            }
            if (!(at = mrs_helper(what, buf, size, &l, &was.v[q], p))) { rc = MR_REFUSED; goto out; }
            for (j = 0; j < npatch && patch[j].at != at; j++) ;
            if (j == npatch) { patch[npatch].at = at; patch[npatch].to = to; npatch++; }
        }
    }

    nb = malloc(size);
    if (!nb) { fprintf(stderr, "%s: out of memory\n", what); rc = MR_FAIL; goto out; }
    memcpy(nb, buf, size);
    if (len == ssize) {
        memcpy(nb + off, ns, len);
    } else {
        uint32_t live = len;
        mbd_placed placed;
        while (live && ns[live - 1] == 0) live--;
        ns[live] = BIND_OPCODE_DONE;
        rc = which == MBD_LAZY ? mbd_place_lazy(what, &nb, &nsize, ns, live + 1, live, &placed)
                               : mbd_place(what, &nb, &nsize, which, ns, live + 1, live, &placed);
        if (rc) goto out;
        rep->off_after = placed.off_after;
        rep->size_after = placed.size_after;
        rep->linkedit_before = placed.linkedit_before;
        rep->linkedit_after = placed.linkedit_after;
    }
    for (size_t j = 0; j < npatch; j++) memcpy(nb + patch[j].at, &patch[j].to, 4);
    rep->repointed = (long)npatch;

    /* Verification, against the image as it now is. */
    if (mrs_layout_of(nb, nsize, &nl, &ncpu) != 0) {
        fprintf(stderr, "%s: internal error: the copy is not a Mach-O\n", what);
        rc = MR_FAIL;
        goto out;
    }
    mrs_stream(nl.di, which, &noff, &nssize);
    if ((rc = mrd_walk(what, nb, noff, nssize, name, &now)) != 0) goto out;
    for (int other = MBD_BIND; other <= MBD_LAZY && !rc; other++) {
        uint32_t o0, s0, o1, s1;
        if (other == which) continue;
        mrs_stream(l.di, other, &o0, &s0);
        mrs_stream(nl.di, other, &o1, &s1);
        if (o0 != o1 || s0 != s1 || (s0 && memcmp(buf + o0, nb + o1, s0) != 0)) rc = MR_REFUSED;
    }
    if (!rc && now.n != was.n) rc = MR_REFUSED;
    for (size_t q = 0; q < was.n && !rc; q++) {
        const mo_bind_state *x = &was.v[q], *y = &now.v[q];
        int want = x->ordinal;
        for (size_t e = 0; e < n; e++)
            if (x->ord_at == buf + off + ops[e].at) want = ops[e].ord;
        if (!mrs_same_bind(x, y) || y->ordinal != want ||
            (which == MBD_LAZY &&
             mrs_program(y, nb + noff) != mrs_moved(ops, newlen, n, mrs_program(x, buf + off))))
            rc = MR_REFUSED;
    }
    /* Each bind whose program moved, read afresh: its slot leads to an entry
     * pushing the offset at which this walk found its own program. */
    for (size_t q = 0; q < was.n && !rc && npatch; q++) {
        uint32_t p = mrs_program(&was.v[q], buf + off);
        if (mrs_moved(ops, newlen, n, p) != p &&
            !mrs_helper(NULL, nb, nsize, &nl, &now.v[q], mrs_program(&now.v[q], nb + noff)))
            rc = MR_REFUSED;
    }
    if (rc) fprintf(stderr, "%s: verification failed: the %s stream is not what re-spelling "
                            "its ordinals meant it to be; refusing\n", what, name);
out:
    free(ops); free(newlen); free(ns); free(patch); free(was.v); free(now.v);
    if (rc) { free(nb); return rc; }
    free(buf);
    *pbuf = nb;
    *psize = nsize;
    return 0;
}
