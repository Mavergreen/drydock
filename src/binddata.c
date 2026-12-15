/* binddata.c -- see binddata.h. */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <mach-o/loader.h>

#include "binddata.h"
#include "image.h"
#include "ordinals.h"
#include "rewrite.h"

/* More slots than any one ULEB_TIMES opcode in a real image binds. */
#define MBD_MAX_TIMES (1u << 20)

static int mbd_push(mbd_list *l, const mbd_entry *e) {
    return mbd_insert(l, l->n, e);
}

int mbd_insert(mbd_list *l, size_t at, const mbd_entry *e) {
    if (at > l->n) return MR_FAIL;
    if (l->n == l->cap) {
        size_t cap = l->cap ? l->cap * 2 : 16;
        mbd_entry *v;
        if (cap > SIZE_MAX / sizeof *v) return MR_FAIL;
        v = realloc(l->v, cap * sizeof *v);
        if (!v) return MR_FAIL;
        l->v = v;
        l->cap = cap;
    }
    memmove(l->v + at + 1, l->v + at, (l->n - at) * sizeof *l->v);
    l->v[at] = *e;
    l->n++;
    return 0;
}

void mbd_free(mbd_list *l) {
    free(l->v);
    l->v = NULL;
    l->n = l->cap = 0;
}

struct mbd_dec {
    mbd_list *out;
    const uint8_t *base;
    int which, err;
    int pending;
    mbd_entry ann;
    const char *unbound;   /* a weak-bind name, no announcement, that no DO_BIND has followed yet */
};

static void mbd_check_unbound(struct mbd_dec *d) {
    if (!d->unbound || d->err) return;
    fprintf(stderr, "ERROR: bind data: the weak-bind stream names %s with no bind after it, "
                    "which dyld still reads and a re-encoding would drop; refusing\n", d->unbound);
    d->err = MR_REFUSED;
}

static void mbd_flush(struct mbd_dec *d) {
    if (d->pending && !d->err && mbd_push(d->out, &d->ann)) d->err = MR_FAIL;
    d->pending = 0;
}

static void mbd_obs(const mo_bind_state *st, void *ctx) {
    struct mbd_dec *d = ctx;
    if (d->err) return;
    if (st->event == MO_EV_SYMBOL) {
        mbd_flush(d);
        mbd_check_unbound(d);
        if (d->which == MBD_WEAK && !(st->flags & BIND_SYMBOL_FLAGS_NON_WEAK_DEFINITION))
            d->unbound = st->symbol;
        if (st->flags & BIND_SYMBOL_FLAGS_NON_WEAK_DEFINITION) {
            memset(&d->ann, 0, sizeof d->ann);
            d->ann.symbol = st->symbol;
            d->ann.flags = st->flags;
            d->ann.seg = MBD_NO_ADDRESS;
            d->pending = 1;
        }
        return;
    }
    d->pending = 0;
    d->unbound = NULL;
    if (!st->symbol || st->count > MBD_MAX_TIMES) {
        d->err = MR_REFUSED;
        return;
    }
    mbd_entry e;
    memset(&e, 0, sizeof e);
    e.symbol = st->symbol;
    e.flags = st->flags;
    e.ordinal = d->which == MBD_WEAK ? 0 : st->ordinal;
    e.type = st->type;
    e.seg = st->seg;
    e.addend = st->addend;
    if (d->which == MBD_LAZY && st->done_at)
        e.program = (uint32_t)(st->done_at + 1 - d->base);
    for (uint64_t i = 0; i < st->count; i++) {
        e.offset = st->offset + i * (8 + st->skip);
        if (mbd_push(d->out, &e)) {
            d->err = MR_FAIL;
            return;
        }
    }
}

int mbd_decode(const uint8_t *s, uint32_t size, int which, mbd_list *out) {
    struct mbd_dec d;
    if (which != MBD_BIND && which != MBD_WEAK && which != MBD_LAZY) return MR_REFUSED;
    memset(&d, 0, sizeof d);
    d.out = out;
    d.base = s;
    d.which = which;
    const uint8_t *done = NULL;
    if (mo_bind_observe_symbols(s, size, "bind data", mbd_obs, &d, &done) != 0) return MR_REFUSED;
    mbd_flush(&d);
    mbd_check_unbound(&d);
    if (!d.err && which != MBD_LAZY && done)
        for (const uint8_t *p = done + 1; p < s + size; p++)
            if (*p) {
                fprintf(stderr, "ERROR: bind data: the %s stream has bytes after its first DONE, "
                                "where dyld stops reading; refusing\n",
                        which == MBD_BIND ? "bind" : "weak-bind");
                d.err = MR_REFUSED;
                break;
            }
    return d.err;
}

struct mbd_buf { uint8_t *p; size_t n, cap; int err; };

static void mbd_put(struct mbd_buf *b, const void *src, size_t n) {
    if (b->err) return;
    if (b->n + n > b->cap) {
        size_t cap = b->cap ? b->cap : 64;
        while (cap < b->n + n) cap *= 2;
        uint8_t *p = realloc(b->p, cap);
        if (!p) { b->err = MR_FAIL; return; }
        b->p = p;
        b->cap = cap;
    }
    memcpy(b->p + b->n, src, n);
    b->n += n;
}

static void mbd_byte(struct mbd_buf *b, uint8_t c) { mbd_put(b, &c, 1); }

static void mbd_uleb(struct mbd_buf *b, uint64_t v) {
    do {
        uint8_t c = v & 0x7f;
        v >>= 7;
        if (v) c |= 0x80;
        mbd_byte(b, c);
    } while (v);
}

static void mbd_sleb(struct mbd_buf *b, int64_t v) {
    int more = 1;
    while (more) {
        uint8_t c = v & 0x7f;
        v >>= 7;
        if ((v == 0 && !(c & 0x40)) || (v == -1 && (c & 0x40))) more = 0;
        else c |= 0x80;
        mbd_byte(b, c);
    }
}

static int mbd_put_ordinal(struct mbd_buf *b, int ord) {
    switch (ord) {
    case MO_ORD_SELF: mbd_byte(b, BIND_OPCODE_SET_DYLIB_SPECIAL_IMM | 0x0); return 0;
    case MO_ORD_EXE:  mbd_byte(b, BIND_OPCODE_SET_DYLIB_SPECIAL_IMM | 0xF); return 0;
    case MO_ORD_FLAT: mbd_byte(b, BIND_OPCODE_SET_DYLIB_SPECIAL_IMM | 0xE); return 0;
    case MO_ORD_WEAK_LOOKUP: mbd_byte(b, BIND_OPCODE_SET_DYLIB_SPECIAL_IMM | 0xD); return 0;
    }
    if (ord < 1 || ord > MO_MAX_DYLIBS) return MR_REFUSED;
    if (ord <= BIND_IMMEDIATE_MASK) {
        mbd_byte(b, (uint8_t)(BIND_OPCODE_SET_DYLIB_ORDINAL_IMM | ord));
    } else {
        mbd_byte(b, BIND_OPCODE_SET_DYLIB_ORDINAL_ULEB);
        mbd_uleb(b, (uint64_t)ord);
    }
    return 0;
}

static void mbd_put_symbol(struct mbd_buf *b, const mbd_entry *e) {
    mbd_byte(b, (uint8_t)(BIND_OPCODE_SET_SYMBOL_TRAILING_FLAGS_IMM | e->flags));
    mbd_put(b, e->symbol, strlen(e->symbol) + 1);
}

int mbd_encode(const mbd_list *in, int which, uint8_t **out, uint32_t *len) {
    struct mbd_buf b = { NULL, 0, 0, 0 };
    const mbd_entry *prev = NULL;   /* symbol opcode in effect, NULL to force one */
    int have_ord = 0, ord = 0, type = 0, rc = 0;
    int64_t addend = 0;
    if (which != MBD_BIND && which != MBD_WEAK) return MR_REFUSED;
    for (size_t i = 0; i < in->n && !rc; i++) {
        const mbd_entry *e = &in->v[i];
        if (!e->symbol || e->flags > BIND_IMMEDIATE_MASK) { rc = MR_REFUSED; break; }
        if (e->seg == MBD_NO_ADDRESS) {
            mbd_put_symbol(&b, e);
            prev = NULL;
            continue;
        }
        if (e->seg < 0 || e->seg > BIND_IMMEDIATE_MASK ||
            e->type < 0 || e->type > BIND_IMMEDIATE_MASK) { rc = MR_REFUSED; break; }
        if (which == MBD_WEAK) {
            if (e->ordinal != 0) { rc = MR_REFUSED; break; }
        } else if (!have_ord || e->ordinal != ord) {
            if ((rc = mbd_put_ordinal(&b, e->ordinal))) break;
            have_ord = 1;
            ord = e->ordinal;
        }
        if (!prev || prev->flags != e->flags || strcmp(prev->symbol, e->symbol)) {
            mbd_put_symbol(&b, e);
            prev = e;
        }
        if (e->type != type) {
            mbd_byte(&b, (uint8_t)(BIND_OPCODE_SET_TYPE_IMM | e->type));
            type = e->type;
        }
        if (e->addend != addend) {
            mbd_byte(&b, BIND_OPCODE_SET_ADDEND_SLEB);
            mbd_sleb(&b, e->addend);
            addend = e->addend;
        }
        mbd_byte(&b, (uint8_t)(BIND_OPCODE_SET_SEGMENT_AND_OFFSET_ULEB | e->seg));
        mbd_uleb(&b, e->offset);
        mbd_byte(&b, BIND_OPCODE_DO_BIND);
    }
    if (!rc) {
        mbd_byte(&b, BIND_OPCODE_DONE);
        while (b.n % 8) mbd_byte(&b, 0);
        rc = b.err;
    }
    if (!rc && b.n > UINT32_MAX) rc = MR_REFUSED;
    if (rc) {
        free(b.p);
        return rc;
    }
    *out = b.p;
    *len = (uint32_t)b.n;
    return 0;
}

static int mbd_entry_eq(const mbd_entry *x, const mbd_entry *y) {
    if ((x->symbol == NULL) != (y->symbol == NULL)) return 0;
    if (x->symbol && strcmp(x->symbol, y->symbol)) return 0;
    return x->flags == y->flags && x->ordinal == y->ordinal && x->type == y->type &&
           x->seg == y->seg && x->offset == y->offset && x->addend == y->addend &&
           x->program == y->program;
}

int mbd_same(const mbd_list *a, const mbd_list *b, size_t *first_diff) {
    size_t n = a->n < b->n ? a->n : b->n;
    for (size_t i = 0; i < n; i++)
        if (!mbd_entry_eq(&a->v[i], &b->v[i])) {
            if (first_diff) *first_diff = i;
            return 0;
        }
    if (a->n != b->n) {
        if (first_diff) *first_diff = n;
        return 0;
    }
    return 1;
}

struct mbd_where { struct dyld_info_command *di; struct segment_command_64 *le; };

static int mbd_where_lc(const struct load_command *lc, void *ctx) {
    struct mbd_where *w = ctx;
    if (lc->cmd == LC_DYLD_INFO || lc->cmd == LC_DYLD_INFO_ONLY) {
        w->di = (struct dyld_info_command *)lc;
    } else if (lc->cmd == LC_SEGMENT_64) {
        struct segment_command_64 *sc = (struct segment_command_64 *)lc;
        if (strncmp(sc->segname, "__LINKEDIT", 16) == 0) w->le = sc;
    }
    return 0;
}

static int mbd_find(uint8_t *buf, size_t size, int which, struct mbd_where *w,
                    uint32_t **off, uint32_t **sz) {
    mi_image im;
    memset(w, 0, sizeof *w);
    if (mi_wrap(buf, size, &im) != 0) return -1;
    mi_each_lc(&im, mbd_where_lc, w);
    if (!w->di) return -1;
    *off = which == MBD_BIND ? &w->di->bind_off :
           which == MBD_WEAK ? &w->di->weak_bind_off : &w->di->lazy_bind_off;
    *sz  = which == MBD_BIND ? &w->di->bind_size :
           which == MBD_WEAK ? &w->di->weak_bind_size : &w->di->lazy_bind_size;
    return 0;
}

static int mbd_place_any(const char *what, uint8_t **pbuf, size_t *psize, int which,
                         const uint8_t *s, uint32_t len, uint32_t live, mbd_placed *rep);

int mbd_place(const char *what, uint8_t **pbuf, size_t *psize, int which, const uint8_t *s,
              uint32_t len, uint32_t live, mbd_placed *rep) {
    if ((which != MBD_BIND && which != MBD_WEAK) || live > len) {
        fprintf(stderr, "%s: internal error: only a bind or weak-bind stream is placed, "
                        "with its live bytes inside it; refusing\n", what);
        return MR_REFUSED;
    }
    return mbd_place_any(what, pbuf, psize, which, s, len, live, rep);
}

int mbd_place_lazy(const char *what, uint8_t **pbuf, size_t *psize, const uint8_t *s,
                   uint32_t len, uint32_t live, mbd_placed *rep) {
    if (live > len) {
        fprintf(stderr, "%s: internal error: the lazy stream's live bytes are not inside "
                        "it; refusing\n", what);
        return MR_REFUSED;
    }
    return mbd_place_any(what, pbuf, psize, MBD_LAZY, s, len, live, rep);
}

static int mbd_place_any(const char *what, uint8_t **pbuf, size_t *psize, int which,
                         const uint8_t *s, uint32_t len, uint32_t live, mbd_placed *rep) {
    const char *name = which == MBD_BIND ? "bind" : which == MBD_WEAK ? "weak-bind" : "lazy-bind";
    uint8_t *buf = *pbuf;
    size_t size = *psize;
    struct mbd_where w;
    uint32_t *offp, *szp;
    if (mbd_find(buf, size, which, &w, &offp, &szp) != 0) {
        fprintf(stderr, "%s: the image has no LC_DYLD_INFO to place the %s stream through; "
                        "refusing\n", what, name);
        return MR_REFUSED;
    }
    const uint32_t off = *offp, old = *szp;
    if (old && !mo_fits(off, old, size)) {
        fprintf(stderr, "%s: the %s stream does not fit within the %zu-byte image; refusing\n",
                what, name, size);
        return MR_REFUSED;
    }
    mbd_placed r;
    r.off_before = r.off_after = off;
    r.size_before = r.size_after = old;
    r.linkedit_before = r.linkedit_after = w.le ? w.le->filesize : 0;
    if (old && len <= old) {
        memcpy(buf + off, s, len);
        memset(buf + off + len, 0, old - len);
    } else if (old && (uint64_t)live + 1 <= old) {
        memcpy(buf + off, s, live);
        buf[off + live] = BIND_OPCODE_DONE;
        memset(buf + off + live + 1, 0, old - live - 1);
    } else {
        if (!w.le || w.le->fileoff + w.le->filesize != size) {
            fprintf(stderr, "%s: the %s stream must grow, and it can only grow at the end of "
                            "__LINKEDIT, which does not end the image; refusing\n", what, name);
            return MR_REFUSED;
        }
        size_t new_off = (size + 7) & ~(size_t)7;
        size_t padded = ((size_t)live + 1 + 7) & ~(size_t)7;
        size_t nsize = new_off + padded;
        if (nsize > UINT32_MAX) {
            fprintf(stderr, "%s: the image would pass 4GB; refusing\n", what);
            return MR_REFUSED;
        }
        size_t at_off = (size_t)((uint8_t *)offp - buf), at_sz = (size_t)((uint8_t *)szp - buf),
               at_le = (size_t)((uint8_t *)w.le - buf);
        uint8_t *nb = realloc(buf, nsize);
        if (!nb) {
            fprintf(stderr, "%s: out of memory\n", what);
            return MR_FAIL;
        }
        struct segment_command_64 *le = (struct segment_command_64 *)(nb + at_le);
        memset(nb + size, 0, nsize - size);
        if (old) memset(nb + off, 0, old);
        memcpy(nb + new_off, s, live);
        nb[new_off + live] = BIND_OPCODE_DONE;
        *(uint32_t *)(nb + at_off) = (uint32_t)new_off;
        *(uint32_t *)(nb + at_sz) = (uint32_t)padded;
        uint64_t fs = nsize - le->fileoff;
        uint64_t vs = (fs + 0xFFF) & ~(uint64_t)0xFFF;
        le->filesize = fs;
        if (vs > le->vmsize) le->vmsize = vs;
        r.off_after = (uint32_t)new_off;
        r.size_after = (uint32_t)padded;
        r.linkedit_after = fs;
        *pbuf = nb;
        *psize = nsize;
    }
    if (rep) *rep = r;
    return 0;
}
