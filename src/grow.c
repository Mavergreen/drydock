/* grow.c -- see grow.h for the design and every function's contract. */

#include <CommonCrypto/CommonDigest.h>
#include <mach-o/compact_unwind_encoding.h>
#include <mach-o/nlist.h>
#include <mach-o/stab.h>
#include <stdarg.h>
#include <stddef.h>

#include "uuid.h"
#include "exports.h"
#include "grow.h"
#include "hdrref.h"
#include "ordinals.h"

/* Whether [off, off + size) is not all in the image. The sum could wrap. */
static int mg_outside(uint64_t off, uint64_t size, size_t fsize) {
    return off > fsize || size > fsize - off;
}

/* mg_first_sect_off's mi_each_lc callback: track the lowest LC_SEGMENT_64
 * section file offset seen so far in ctx->first. Always returns 0 (never
 * stops early) -- every command must be visited, there is no refusal here. */
static int mg_first_sect_cb(const struct load_command *lc, void *ctx_) {
    uint32_t *first = (uint32_t *)ctx_;
    if (lc->cmd == LC_SEGMENT_64) {
        const struct segment_command_64 *seg = (const struct segment_command_64 *)lc;
        const struct section_64 *sect =
            (const struct section_64 *)((const uint8_t *)lc + sizeof(*seg));
        for (uint32_t j = 0; j < seg->nsects; j++)
            if (sect[j].offset && sect[j].offset < *first) *first = sect[j].offset;
    }
    return 0;
}

uint32_t mg_first_sect_off(const uint8_t *buf, size_t fsize) {
    mi_image im;
    /* mi_wrap's own signature is necessarily non-const: mi_image.buf is
     * uint8_t* because OTHER callers (build_lcs, mg_grow_header itself) use
     * the same function to get a WRITABLE view. This function is not one of
     * them -- everything below reads im.buf/im.hdr and never writes through
     * either -- so the cast only works around mi_wrap's shared signature, it
     * does not let this function itself break the "never modifies buf"
     * contract its own `const uint8_t *buf` parameter promises callers. */
    if (mi_wrap((uint8_t *)buf, fsize, &im) != 0) {
        fprintf(stderr, "ERROR: image fails validation (bad magic, or load commands "
                        "that don't fit or are shorter than their kinds); refusing to guess "
                        "the header pad boundary\n");
        return UINT32_MAX;
    }

    uint32_t first = UINT32_MAX;
    mi_each_lc(&im, mg_first_sect_cb, &first);
    /* Still the sentinel: no section has file data. Say so; see grow.h for
     * why this is not a default offset. */
    return first == UINT32_MAX ? MG_NO_SECTION_DATA : first;
}

/* Whether the image in `buf` has a `cmd` load command; 0 if unreadable. */
static int mg_find_cb(const struct load_command *lc, void *ctx_) {
    return lc->cmd == *(const uint32_t *)ctx_;
}
static int mg_has_cmd(uint8_t *buf, size_t fsize, uint32_t cmd) {
    mi_image im;
    return mi_wrap(buf, fsize, &im) == 0 && !mi_each_lc(&im, mg_find_cb, &cmd);
}

/* The image base, for mg_ensure_pad's announcement; 0 if unreadable. */
static uint64_t mg_base_of(uint8_t *buf, size_t fsize) {
    mi_image im;
    uint64_t base = 0;
    if (mi_wrap(buf, fsize, &im) != 0 || mi_image_base(&im, &base) != 0) return 0;
    return base;
}

int mg_ensure_pad(uint8_t **pbuf, size_t *pfsize, uint32_t need_end,
                  const char *label) {
    uint32_t first = mg_first_sect_off(*pbuf, *pfsize);
    if (first == UINT32_MAX) {
        fprintf(stderr, "ERROR: %s fails validation; refusing (see above)\n", label);
        return -1;
    }
    if (first == MG_NO_SECTION_DATA) {
        fprintf(stderr, "ERROR: %s: no section data bounds the header pad; "
                        "refusing rather than guess where it ends\n", label);
        return -1;
    }
    /* `first` bounds every write into the pad, and it comes straight from
     * the file (mi_wrap does not check section file ranges). Past the
     * buffer's end it is no bound: answering "fits" against it would let a
     * caller write past the end of the buffer. */
    if (first > *pfsize) {
        fprintf(stderr, "ERROR: %s: the first section's file offset (%u) lies past the end "
                        "of the image (%zu bytes); refusing\n", label, first, *pfsize);
        return -1;
    }
    if (need_end <= first) return 0;

    const struct mach_header_64 *hdr = (const struct mach_header_64 *)*pbuf;
    uint32_t cur_lc_end = (uint32_t)sizeof *hdr + hdr->sizeofcmds;
    uint32_t pad_avail  = first > cur_lc_end ? first - cur_lc_end : 0;
    uint32_t new_lcs    = need_end - (uint32_t)sizeof *hdr;
    uint32_t first_before = first;
    uint64_t base_before = mg_base_of(*pbuf, *pfsize);
    int raise = hdr->filetype == MH_DYLIB || hdr->filetype == MH_BUNDLE;
    int split = raise && mg_has_cmd(*pbuf, *pfsize, LC_SEGMENT_SPLIT_INFO);
    int uuid = raise && mg_has_cmd(*pbuf, *pfsize, LC_UUID);
    int64_t refs = mhr_scan(*pbuf, *pfsize, base_before, NULL, NULL);
    char why[256];
    int64_t ptrs = raise ? 0 : mg_header_pointers(*pbuf, *pfsize, base_before, first, 0, 0, why,
                                                  sizeof why);

    uint32_t grow_req = need_end - first;
    if (mg_grow_header(pbuf, pfsize, grow_req) != 0) {
        fprintf(stderr, "ERROR: %s: new LCs (%u bytes) don't fit in header pad (%u avail), "
                        "and the header could not be grown (see above)\n",
                label, new_lcs, pad_avail);
        return -1;
    }
    first = mg_first_sect_off(*pbuf, *pfsize);
    if (first == UINT32_MAX) {
        fprintf(stderr, "ERROR: %s: header grow produced an image that fails validation\n", label);
        return -1;
    }
    if (first == MG_NO_SECTION_DATA) {
        fprintf(stderr, "ERROR: %s: header grow left no section data to bound the pad\n", label);
        return -1;
    }
    /* Held by test_ensure_pad_grows_and_announces in tests/grow_test.c. */
    fflush(stdout);
    hdr = (const struct mach_header_64 *)*pbuf;
    fprintf(stderr, "%s: grew the header pad by %u bytes (%u -> %u available); ", label,
            first - first_before, pad_avail, first - (uint32_t)sizeof *hdr - hdr->sizeofcmds);
    if (raise)
        fprintf(stderr, "contents raised by %#x%s", first - first_before, uuid ? "; new UUID" : "");
    else
        fprintf(stderr, "image base %#llx -> %#llx", (unsigned long long)base_before,
                (unsigned long long)mg_base_of(*pbuf, *pfsize));
    if (split && !mg_has_cmd(*pbuf, *pfsize, LC_SEGMENT_SPLIT_INFO))
        fprintf(stderr, "; dropped LC_SEGMENT_SPLIT_INFO");
    int64_t repaired = (refs > 0 ? refs : 0) + (ptrs > 0 ? ptrs : 0);
    if (repaired > 0)
        fprintf(stderr, "; repaired %lld reference%s to the header", (long long)repaired,
                repaired == 1 ? "" : "s");
    fprintf(stderr, "\n");
    return 0;
}

int mg_reencode_funcstarts_base(uint8_t *blob, uint32_t size, uint32_t grow) {
    if (size == 0) return -1;
    uint64_t d0; int n0 = mu_decode(blob, blob + size, &d0);
    if (n0 == 0) return -1;
    if (d0 == 0) return 1;
    uint64_t nd = d0 + grow;
    if (mu_minlen(nd) > n0) return 0;          /* would widen -> caller refuses */
    return mu_encode_fixed(blob, nd, n0) ? 1 : 0;
}

int mg_funcstarts_decode(const uint8_t *blob, uint32_t size,
                                uint64_t base, uint64_t *out, int max) {
    const uint8_t *p = blob, *end = blob + size; uint64_t addr = base; int n = 0;
    while (p < end && n < max) {
        uint64_t d; int c = mu_decode(p, end, &d);
        if (c == 0) return -1;
        p += c;
        if (d == 0) break;
        addr += d; out[n++] = addr;
    }
    return n;
}

struct mg_init_offsets_ctx {
    uint8_t *buf;
    size_t fsize;
    uint32_t grow;
    int patch;
};

/* mg_init_offsets_pass's mi_each_lc callback: edits S_INIT_FUNC_OFFSETS
 * section CONTENT in place (patch=1) or just audits it (patch=0) -- never
 * lc->cmd/cmdsize/hdr->ncmds, so it stays inside mi_each_lc's mutation
 * contract. Returns non-zero to stop the walk on the first malformed/unsafe
 * section, exactly the refusal mg_init_offsets_pass itself used to return
 * early for. */
static int mg_init_offsets_cb(const struct load_command *lc, void *ctx_) {
    struct mg_init_offsets_ctx *ctx = (struct mg_init_offsets_ctx *)ctx_;
    if (lc->cmd != LC_SEGMENT_64) return 0;
    struct segment_command_64 *seg = (struct segment_command_64 *)lc;
    struct section_64 *sect = (struct section_64 *)(seg + 1);
    for (uint32_t j = 0; j < seg->nsects; j++) {
        if ((sect[j].flags & SECTION_TYPE) != S_INIT_FUNC_OFFSETS) continue;
        if (sect[j].size % 4) return -1;
        if (mg_outside(sect[j].offset, sect[j].size, ctx->fsize)) return -1;
        uint32_t n = (uint32_t)(sect[j].size / 4);
        uint32_t *e = (uint32_t *)(ctx->buf + sect[j].offset);
        for (uint32_t k = 0; k < n; k++) {
            if (!ctx->patch) { if (e[k] > UINT32_MAX - ctx->grow) return -1; }
            else e[k] += ctx->grow;
        }
    }
    return 0;
}

int mg_init_offsets_pass(uint8_t *buf, size_t fsize, uint32_t grow, int patch) {
    mi_image im;
    if (mi_wrap(buf, fsize, &im) != 0) return -1;
    struct mg_init_offsets_ctx ctx = { buf, fsize, grow, patch };
    return mi_each_lc(&im, mg_init_offsets_cb, &ctx) ? 0 : -1;
}

int mg_trie_scan(const uint8_t *trie, uint32_t size, uint32_t off, int depth) {
    if (depth > MT_TRIE_MAX_DEPTH || off >= size) return -1;
    const uint8_t *p = trie + off, *end = trie + size;
    uint64_t term; int n = mu_decode(p, end, &term);
    if (n == 0) return -1;
    p += n;
    if (term) {
        if (term > (uint64_t)(end - p)) return -1;
        const uint8_t *tend = p + term;
        uint64_t flags; n = mu_decode(p, end, &flags);
        if (n == 0) return -1;
        p += n;
        if (!(flags & MG_EXPORT_REEXPORT)) {       /* re-exports carry no address */
            uint64_t a; n = mu_decode(p, end, &a);
            if (n == 0) return -1;
            if (a != 0) return 1;
            if (flags & MG_EXPORT_STUB_AND_RESOLVER) {
                p += n;
                n = mu_decode(p, end, &a);
                if (n == 0) return -1;
                if (a != 0) return 1;
            }
        }
        p = tend;
    }
    if (p >= end) return -1;
    uint8_t nch = *p++;
    for (uint8_t i = 0; i < nch; i++) {
        while (p < end && *p) p++;
        if (p >= end) return -1;
        p++;
        uint64_t coff; n = mu_decode(p, end, &coff);
        if (n == 0) return -1;
        p += n;
        int r = mg_trie_scan(trie, size, (uint32_t)coff, depth + 1);
        if (r != 0) return r;
    }
    return 0;
}

struct mg_collect_ctx {
    const uint8_t *buf;
    size_t fsize;
    uint64_t base;
    uint64_t *out;
    uint8_t *kinds;
    uint32_t max;
    uint32_t n;
};

/* mg_collect's mi_each_lc callback: LC_FUNCTION_STARTS' leading (base-relative)
 * delta, and every S_INIT_FUNC_OFFSETS entry, both resolved to an absolute
 * address and appended to ctx->out. Read-only over the command chain; returns
 * non-zero to stop on the first malformed/overflowing structure, same as the
 * hand-rolled loop's early `return -1`. */
static int mg_collect_cb(const struct load_command *lc, void *ctx_) {
    struct mg_collect_ctx *ctx = (struct mg_collect_ctx *)ctx_;
    if (lc->cmd == LC_FUNCTION_STARTS) {
        const struct linkedit_data_command *d = (const struct linkedit_data_command *)lc;
        if (d->datasize) {
            if ((size_t)d->dataoff + d->datasize > ctx->fsize) return -1;
            uint64_t d0;
            if (mu_decode(ctx->buf + d->dataoff, ctx->buf + d->dataoff + d->datasize, &d0) == 0)
                return -1;
            if (d0 == 0) return 0;
            if (ctx->n >= ctx->max) return -1;
            if (ctx->kinds) ctx->kinds[ctx->n] = MG_K_FUNC;   /* the first function's address */
            ctx->out[ctx->n++] = ctx->base + d0;
        }
    }
    if (lc->cmd == LC_SEGMENT_64) {
        const struct segment_command_64 *seg = (const struct segment_command_64 *)lc;
        const struct section_64 *sect = (const struct section_64 *)(seg + 1);
        for (uint32_t j = 0; j < seg->nsects; j++) {
            if ((sect[j].flags & SECTION_TYPE) != S_INIT_FUNC_OFFSETS) continue;
            if (mg_outside(sect[j].offset, sect[j].size, ctx->fsize)) return -1;
            const uint32_t *e = (const uint32_t *)(ctx->buf + sect[j].offset);
            uint64_t cnt = sect[j].size / sizeof(uint32_t);
            for (uint64_t k = 0; k < cnt; k++) {
                if (ctx->n >= ctx->max) return -1;
                if (ctx->kinds) ctx->kinds[ctx->n] = MG_K_FUNC;   /* initializers are functions */
                ctx->out[ctx->n++] = ctx->base + e[k];
            }
        }
    }
    return 0;
}

struct mg_each_ctx { mg_off_fn fn; void *ctx; };

static int mg_each_seg_cb(const struct load_command *lc_in, void *ctx_) {
    struct mg_each_ctx *e = (struct mg_each_ctx *)ctx_;
    struct load_command *lc = (struct load_command *)lc_in;
    if (lc->cmd == LC_SEGMENT_64) {
        struct segment_command_64 *seg = (struct segment_command_64 *)lc;
        struct section_64 *sect = (struct section_64 *)(seg + 1);
        for (uint32_t j = 0; j < seg->nsects; j++) {
            if (e->fn(&sect[j].offset, 4, sect[j].size, 0, e->ctx) != 0) return 1;
            if (e->fn(&sect[j].reloff, 4, 0, 0, e->ctx) != 0) return 1;
        }
    } else if (lc->cmd == LC_MAIN) {
        struct entry_point_command *c = (struct entry_point_command *)lc;
        if (e->fn(&c->entryoff, 8, 0, 0, e->ctx) != 0) return 1;
    }
    return 0;
}

static int mg_each_ml_cb(uint32_t *off, uint32_t cmd, int flags, void *ctx_) {
    struct mg_each_ctx *e = (struct mg_each_ctx *)ctx_;
    (void)cmd;
    return e->fn(off, 4, 0, flags, e->ctx);
}

int mg_each_fileoff(mi_image *im, mg_off_fn fn, void *ctx) {
    struct mg_each_ctx e = { fn, ctx };
    if (!mi_each_lc(im, mg_each_seg_cb, &e)) return -1;
    return ml_each_off(im, mg_each_ml_cb, &e);
}

struct mg_map_ctx { uint64_t off, vm, at_end; };

static int mg_map_cb(const struct load_command *lc, void *ctx_) {
    struct mg_map_ctx *c = (struct mg_map_ctx *)ctx_;
    if (lc->cmd != LC_SEGMENT_64) return 0;
    const struct segment_command_64 *seg = (const struct segment_command_64 *)lc;
    uint64_t mapped = seg->filesize < seg->vmsize ? seg->filesize : seg->vmsize;
    if (mapped == 0 || c->off < seg->fileoff) return 0;
    uint64_t rel = c->off - seg->fileoff;
    if (rel < mapped) { c->vm = seg->vmaddr + rel; return 1; }
    if (rel == mapped && c->at_end == MG_UNMAPPED) c->at_end = seg->vmaddr + rel;
    return 0;
}

uint64_t mg_fileoff_vm(const mi_image *im, uint64_t off) {
    struct mg_map_ctx c = { off, MG_UNMAPPED, MG_UNMAPPED };
    mi_each_lc(im, mg_map_cb, &c);
    return c.vm != MG_UNMAPPED ? c.vm : c.at_end;
}

struct mg_resolve_ctx {
    const mi_image *im;
    uint64_t *out;
    uint8_t *kinds;
    uint32_t max;
    uint32_t n;
};

static int mg_resolve_emit(struct mg_resolve_ctx *c, uint64_t off) {
    if (c->n >= c->max) return 1;
    if (c->kinds) c->kinds[c->n] = MG_K_ANY;
    c->out[c->n++] = mg_fileoff_vm(c->im, off);
    return 0;
}

static int mg_resolve_cb(void *field, int width, uint64_t span, int flags, void *ctx_) {
    struct mg_resolve_ctx *c = (struct mg_resolve_ctx *)ctx_;
    /* The trie rebuild may move it; the trie walk watches its content.
     * Held by test_verify_watches_every_adjusted_field in
     * tests/grow_test.c. */
    if (flags & ML_OFF_EXPORT_TRIE) return 0;
    uint64_t off = width == 8 ? *(uint64_t *)field : *(uint32_t *)field;
    if (off == 0) return 0;                     /* absent */
    if (mg_resolve_emit(c, off) != 0) return 1;
    if (span == 0) return 0;
    uint64_t last = span - 1 > UINT64_MAX - off ? UINT64_MAX : off + span - 1;
    return mg_resolve_emit(c, last);
}

int mg_collect(const uint8_t *buf, size_t fsize, uint64_t *out, uint8_t *kinds,
                      uint32_t max, uint32_t *n_out) {
    mi_image im;
    if (mi_wrap((uint8_t *)buf, fsize, &im) != 0) return -1;
    /* image base first: __TEXT is the segment mapping the header (fileoff 0,
     * has content). mi_image_base, not mi_text_base: a dylib is linked at
     * base 0, and reading that 0 as mi_text_base's "no segment maps the
     * header" sentinel is what made this refuse every dylib outright. Only
     * the absence of a header-bearing segment is a refusal here. */
    uint64_t base;
    if (mi_image_base(&im, &base) != 0) return -1;

    struct mg_collect_ctx ctx = { buf, fsize, base, out, kinds, max, 0 };
    if (!mi_each_lc(&im, mg_collect_cb, &ctx)) return -1;
    uint32_t n = ctx.n;

    /* Compact unwind last, so element order is stable across before/after. The
     * cast is safe: with `out` non-NULL the walker only reads. */
    if (mg_trie_walk((uint8_t *)buf, fsize, 0, 0, base, out, kinds, &n, max) != 0) return -1;
    if (mg_dice_walk((uint8_t *)buf, fsize, 0, 0, base, out, kinds, &n, max) != 0) return -1;
    if (mg_unwind_walk((uint8_t *)buf, fsize, 0, 0, base, out, kinds, &n, max) != 0) return -1;

    struct mg_resolve_ctx rctx = { &im, out, kinds, max, n };
    if (mg_each_fileoff(&im, mg_resolve_cb, &rctx) != 0) return -1;
    n = rctx.n;
    *n_out = n;
    return 0;
}

/* The segments a rebase can name (its segment index is four bits) and the
 * image's LC_DYLD_INFO[_ONLY]s. */
struct mg_rb_lcs {
    const struct segment_command_64 *seg[16];
    int nsegs, ndi;
    const struct dyld_info_command *di;
    uint32_t nlocrel;
};

static int mg_rb_lcs_cb(const struct load_command *lc, void *ctx_) {
    struct mg_rb_lcs *c = (struct mg_rb_lcs *)ctx_;
    if (lc->cmd == LC_SEGMENT_64 && c->nsegs < 16)
        c->seg[c->nsegs++] = (const struct segment_command_64 *)lc;
    if (lc->cmd == LC_DYLD_INFO || lc->cmd == LC_DYLD_INFO_ONLY) {
        c->ndi++;
        if (!c->di) c->di = (const struct dyld_info_command *)lc;
    }
    if (lc->cmd == LC_DYSYMTAB)
        c->nlocrel += ((const struct dysymtab_command *)lc)->nlocrel;
    return 0;
}

static int mg_rb_fail(mg_rebases *r, char *why, size_t whysz, const char *fmt, ...)
    __attribute__((format(printf, 4, 5)));
static int mg_rb_fail(mg_rebases *r, char *why, size_t whysz, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(why, whysz, fmt, ap);
    va_end(ap);
    mg_rebases_free(r);
    return -1;
}

int mg_rebases_read(const uint8_t *buf, size_t fsize, mg_rebases *r, char *why, size_t whysz) {
    mi_image im;
    struct mg_rb_lcs c;
    char dwhy[160];
    memset(r, 0, sizeof *r);
    memset(&c, 0, sizeof c);
    if (mi_wrap((uint8_t *)buf, fsize, &im) != 0)
        return mg_rb_fail(r, why, whysz, "the image does not validate");
    mi_each_lc(&im, mg_rb_lcs_cb, &c);
    if (c.ndi > 1)
        return mg_rb_fail(r, why, whysz, "the image has %d LC_DYLD_INFO commands", c.ndi);
    if (!c.di && c.nlocrel)
        return mg_rb_fail(r, why, whysz, "the image lists its pointers in LC_DYSYMTAB's local "
                          "relocation entries (%u), not in rebase opcodes, and a grow does not "
                          "read those", c.nlocrel);
    if (!c.di || !c.di->rebase_size) return 0;
    if (c.di->rebase_size > fsize || c.di->rebase_off > fsize - c.di->rebase_size)
        return mg_rb_fail(r, why, whysz, "the rebase opcodes (%u bytes at offset %u) run past "
                          "the end of the %zu-byte image", c.di->rebase_size, c.di->rebase_off,
                          fsize);
    int rc = mrb_decode(buf + c.di->rebase_off, c.di->rebase_size, c.nsegs, &r->s, dwhy,
                        sizeof dwhy);
    if (rc != MRB_OK)
        return mg_rb_fail(r, why, whysz, "%s", rc == MRB_NOMEM ? "out of memory" : dwhy);
    r->v = (mg_rbval *)malloc(r->s.n * sizeof *r->v + 1);
    if (!r->v) return mg_rb_fail(r, why, whysz, "out of memory");
    for (size_t i = 0; i < r->s.n; i++) {
        const mrb_slot *t = &r->s.v[i];
        const struct segment_command_64 *seg = c.seg[t->seg];
        if (t->type != REBASE_TYPE_POINTER)
            return mg_rb_fail(r, why, whysz, "the rebase at %.16s+%#llx is of type %u, not a "
                              "pointer", seg->segname, (unsigned long long)t->off, t->type);
        if (seg->fileoff == 0 && seg->filesize > 0)
            return mg_rb_fail(r, why, whysz, "the rebase at %.16s+%#llx lies in the segment that "
                              "maps the header", seg->segname, (unsigned long long)t->off);
        if (seg->filesize < 8 || t->off > seg->filesize - 8)
            return mg_rb_fail(r, why, whysz, "the rebase at %.16s+%#llx lies past the %llu bytes "
                              "of that segment the file holds, so its value is not in the file",
                              seg->segname, (unsigned long long)t->off,
                              (unsigned long long)seg->filesize);
        if (seg->fileoff > fsize || fsize - seg->fileoff < 8 || t->off > fsize - seg->fileoff - 8)
            return mg_rb_fail(r, why, whysz, "the rebase at %.16s+%#llx lies past the end of the "
                              "%zu-byte image", seg->segname, (unsigned long long)t->off, fsize);
        r->v[i].at = seg->fileoff + t->off;
        r->v[i].vm = seg->vmaddr + t->off;
        memcpy(&r->v[i].value, buf + r->v[i].at, sizeof r->v[i].value);
    }
    mrb_set o = { (mrb_slot *)malloc(r->s.n * sizeof *r->s.v + 1), r->s.n, r->s.n, 0 };
    if (!o.v) return mg_rb_fail(r, why, whysz, "out of memory");
    memcpy(o.v, r->s.v, r->s.n * sizeof *o.v);
    mrb_sort(&o);
    for (size_t i = 1; i < o.n; i++) {
        if (o.v[i].seg != o.v[i - 1].seg || o.v[i].off != o.v[i - 1].off) continue;
        snprintf(dwhy, sizeof dwhy, "%.16s+%#llx", c.seg[o.v[i].seg]->segname,
                 (unsigned long long)o.v[i].off);
        mrb_free(&o);
        return mg_rb_fail(r, why, whysz, "the rebase opcodes name %s more than once", dwhy);
    }
    mrb_free(&o);
    return 0;
}

void mg_rebases_free(mg_rebases *r) {
    mrb_free(&r->s);
    free(r->v);
    r->v = NULL;
}

/* Whether `v`, a pointer's value read at `vm`, lies strictly between the
 * header and its first content, at base + `first`: a byte a grow moves
 * apart from what it names. Sets `why` and returns 1 when it does, else 0;
 * shared by mg_header_pointers and mg_raise_pointers, whose callers both
 * free the read-in rebases and return -1 on a 1. */
static int mg_ptr_inside_header(uint64_t v, uint64_t vm, uint64_t base, uint64_t first,
                                char *why, size_t whysz) {
    if (v > base && v - base < first) {
        snprintf(why, whysz, "the pointer at %#llx names %#llx, between the header at %#llx "
                 "and its first content at %#llx, which a grow moves apart",
                 (unsigned long long)vm, (unsigned long long)v,
                 (unsigned long long)base, (unsigned long long)(base + first));
        return 1;
    }
    return 0;
}

int64_t mg_header_pointers(uint8_t *buf, size_t fsize, uint64_t base, uint64_t first,
                           uint32_t below, uint32_t grow, char *why, size_t whysz) {
    mg_rebases rb;
    int64_t n = 0;
    if (mg_rebases_read(buf, fsize, &rb, why, whysz) != 0) return -1;
    for (size_t i = 0; i < rb.s.n; i++) {
        uint64_t v = rb.v[i].value;
        if (mg_ptr_inside_header(v, rb.v[i].vm, base, first, why, whysz)) {
            mg_rebases_free(&rb);
            return -1;
        }
        if (v < base && base - v <= below) {
            snprintf(why, whysz, "the pointer at %#llx names %#llx, within the %#x bytes below "
                     "the header at %#llx, where the grown header will lie",
                     (unsigned long long)rb.v[i].vm, (unsigned long long)v, below,
                     (unsigned long long)base);
            mg_rebases_free(&rb);
            return -1;
        }
        if (v != base) continue;
        n++;
        v -= grow;
        memcpy(buf + rb.v[i].at, &v, sizeof v);
    }
    mg_rebases_free(&rb);
    return n;
}

/* Each segment's vm range, [lo, hi], for the first 64 segments with any. */
struct mg_segs { uint64_t lo[64], hi[64]; int n; };
static int mg_segs_cb(const struct load_command *lc, void *ctx_) {
    struct mg_segs *s = (struct mg_segs *)ctx_;
    const struct segment_command_64 *seg = (const struct segment_command_64 *)lc;
    if (lc->cmd != LC_SEGMENT_64 || seg->vmsize == 0 || s->n == 64) return 0;
    s->lo[s->n] = seg->vmaddr;
    s->hi[s->n++] = seg->vmaddr + seg->vmsize;
    return 0;
}

int mg_raise_pointers(const uint8_t *buf, size_t fsize, uint64_t base, uint64_t first,
                      char *why, size_t whysz) {
    mg_rebases rb;
    mi_image im;
    struct mg_segs segs;
    if (mg_rebases_read(buf, fsize, &rb, why, whysz) != 0) return -1;
    memset(&segs, 0, sizeof segs);
    if (mi_wrap((uint8_t *)buf, fsize, &im) != 0) {
        snprintf(why, whysz, "the image does not validate");
        mg_rebases_free(&rb);
        return -1;
    }
    mi_each_lc(&im, mg_segs_cb, &segs);
    for (size_t i = 0; i < rb.s.n; i++) {
        uint64_t v = rb.v[i].value;
        int mapped = 0;
        if (mg_ptr_inside_header(v, rb.v[i].vm, base, first, why, whysz)) {
            mg_rebases_free(&rb);
            return -1;
        }
        for (int k = 0; k < segs.n && !mapped; k++) mapped = v >= segs.lo[k] && v <= segs.hi[k];
        if (!mapped) {
            snprintf(why, whysz, "the pointer at %#llx names %#llx, which no segment maps",
                     (unsigned long long)rb.v[i].vm, (unsigned long long)v);
            mg_rebases_free(&rb);
            return -1;
        }
    }
    mg_rebases_free(&rb);
    return 0;
}

/* mg_binds_ok's observer: the first bind that names no segment of the image,
 * or lies in the segment that maps the header. */
struct mg_bind_ctx { const struct mg_rb_lcs *l; const char *kind; char *why; size_t whysz; int bad; };
static void mg_bind_obs(const mo_bind_state *st, void *ctx_) {
    struct mg_bind_ctx *c = (struct mg_bind_ctx *)ctx_;
    if (c->bad) return;
    if (st->seg >= c->l->nsegs) {
        snprintf(c->why, c->whysz, "the %s opcodes name segment %d, and there are %d", c->kind,
                 st->seg, c->l->nsegs);
        c->bad = 1;
        return;
    }
    const struct segment_command_64 *seg = c->l->seg[st->seg];
    if (seg->fileoff != 0 || seg->filesize == 0) return;
    snprintf(c->why, c->whysz, "the %s at %.16s+%#llx lies in the segment that maps the header",
             c->kind, seg->segname, (unsigned long long)st->offset);
    c->bad = 1;
}

/* 0, or -1 with `why` set when a bind, weak bind or lazy bind lies in the
 * segment that maps the header, whose contents a grow moves out from under
 * it, or when those opcodes cannot be read. */
static int mg_binds_ok(const uint8_t *buf, size_t fsize, char *why, size_t whysz) {
    mi_image im;
    struct mg_rb_lcs c;
    memset(&c, 0, sizeof c);
    if (mi_wrap((uint8_t *)buf, fsize, &im) != 0) {
        snprintf(why, whysz, "the image does not validate");
        return -1;
    }
    mi_each_lc(&im, mg_rb_lcs_cb, &c);
    if (!c.di) return 0;
    const struct { const char *kind; uint32_t off, size; } s[3] = {
        { "bind", c.di->bind_off, c.di->bind_size },
        { "weak bind", c.di->weak_bind_off, c.di->weak_bind_size },
        { "lazy bind", c.di->lazy_bind_off, c.di->lazy_bind_size },
    };
    for (int i = 0; i < 3; i++) {
        char what[32];
        struct mg_bind_ctx x = { &c, s[i].kind, why, whysz, 0 };
        if (!s[i].size) continue;
        if (!mo_fits(s[i].off, s[i].size, fsize)) {
            snprintf(why, whysz, "the %s opcodes (%u bytes at offset %u) run past the end of the "
                     "%zu-byte image", s[i].kind, s[i].size, s[i].off, fsize);
            return -1;
        }
        snprintf(what, sizeof what, "the %s opcodes", s[i].kind);
        if (mo_bind_observe(buf + s[i].off, s[i].size, what, mg_bind_obs, &x) != 0) {
            snprintf(why, whysz, "the %s opcodes do not decode", s[i].kind);
            return -1;
        }
        if (x.bad) return -1;
    }
    return 0;
}

/* mg_snapshot_take's mhr_scan callback: keep each reference to the header. */
static int mg_keep_ref(const mhr_cand *c, void *ctx_) {
    mg_snapshot *s = (mg_snapshot *)ctx_;
    mhr_cand *r = (mhr_cand *)realloc(s->refs, (s->nrefs + 1) * sizeof *r);
    if (!r) return 1;
    s->refs = r;
    s->refs[s->nrefs++] = *c;
    return 0;
}

/* The first LC_SYMTAB (*st) and its table, or NULL with *nsyms 0 when
 * there is none; -1 when it does not fit within the image. */
struct mg_symtab_ctx { const struct symtab_command *st; };
static int mg_symtab_cb(const struct load_command *lc, void *ctx_) {
    if (lc->cmd != LC_SYMTAB) return 0;
    ((struct mg_symtab_ctx *)ctx_)->st = (const struct symtab_command *)lc;
    return 1;
}
static int mg_symtab(const mi_image *im, size_t fsize, const struct symtab_command **st,
                     const struct nlist_64 **nl, uint32_t *nsyms) {
    struct mg_symtab_ctx c = { NULL };
    mi_each_lc(im, mg_symtab_cb, &c);
    *st = c.st;
    *nl = NULL;
    *nsyms = 0;
    if (!c.st) return 0;
    if ((uint64_t)c.st->symoff + (uint64_t)c.st->nsyms * sizeof(struct nlist_64) > fsize) return -1;
    *nl = (const struct nlist_64 *)(im->buf + c.st->symoff);
    *nsyms = c.st->nsyms;
    return 0;
}

/* The name of symbol `nl` in LC_SYMTAB `st`'s string table, as a length and
 * a pointer; empty when it lies outside the table or the image. */
static int mg_sym_name(const uint8_t *buf, size_t fsize, const struct symtab_command *st,
                       const struct nlist_64 *nl, const char **name) {
    *name = "";
    if (st->strsize > fsize || st->stroff > fsize - st->strsize || nl->n_un.n_strx >= st->strsize)
        return 0;
    *name = (const char *)buf + st->stroff + nl->n_un.n_strx;
    const char *nul = (const char *)memchr(*name, 0, st->strsize - nl->n_un.n_strx);
    return nul ? (int)(nul - *name) : (int)(st->strsize - nl->n_un.n_strx);
}

/* Whether stab `nl` holds an address: 1 if it does; 0 if its value is a
 * size, a timestamp or nothing; -1 for a type this does not know. `named`:
 * its name is not empty. */
static int mg_stab_address(const struct nlist_64 *nl, int named) {
    switch (nl->n_type) {
    case N_BNSYM: case N_STSYM: case N_LCSYM: case N_SLINE:
        return 1;
    case N_FUN:
        return named;
    case N_SO: case N_SOL:
        return nl->n_sect != NO_SECT;
    case N_ENSYM: case N_OSO: case N_GSYM: case N_OPT: case N_OLEVEL: case N_AST:
        return 0;
    }
    return -1;
}

/* Whether symbol `nl` of LC_SYMTAB `st` holds an address a grow moves: an
 * N_SECT symbol, not a stab; and, on a raise, a stab mg_stab_address says
 * does. -1 for a stab of a type it does not know, on a raise. */
static int mg_sym_address(const uint8_t *buf, size_t fsize, const struct symtab_command *st,
                          const struct nlist_64 *nl, int raise) {
    const char *name;
    if (!(nl->n_type & N_STAB)) return (nl->n_type & N_TYPE) == N_SECT;
    return raise ? mg_stab_address(nl, mg_sym_name(buf, fsize, st, nl, &name) > 0) : 0;
}

int mg_snapshot_take(const uint8_t *buf, size_t fsize, mg_snapshot *s) {
    mi_image im;
    const struct symtab_command *st;
    const struct nlist_64 *nl;
    char why[256];
    const struct mach_header_64 *h = (const struct mach_header_64 *)buf;
    s->refs = NULL;
    s->nrefs = 0;
    s->symval = NULL;
    s->symtype = NULL;
    s->symaddr = NULL;
    s->nsyms = 0;
    memset(&s->rb, 0, sizeof s->rb);
    s->kinds = NULL;
    s->old = NULL;
    s->oldsize = 0;
    s->lcs = NULL;
    s->oracles = 0;
    s->first = mg_first_sect_off(buf, fsize);
    s->raise = h->filetype == MH_DYLIB || h->filetype == MH_BUNDLE;
    s->addr = (uint64_t *)malloc(MG_SNAP_MAX * sizeof(uint64_t));
    if (!s->addr || !(s->kinds = (uint8_t *)malloc(MG_SNAP_MAX)) ||
        mg_collect(buf, fsize, s->addr, s->kinds, MG_SNAP_MAX, &s->n) != 0 ||
        mi_wrap((uint8_t *)buf, fsize, &im) != 0 || mi_image_base(&im, &s->base) != 0 ||
        mhr_scan(buf, fsize, s->base, mg_keep_ref, s) != (int64_t)s->nrefs ||
        mg_symtab(&im, fsize, &st, &nl, &s->nsyms) != 0 ||
        !(s->symval = (uint64_t *)malloc((s->nsyms + 1) * sizeof *s->symval)) ||
        !(s->symtype = (uint8_t *)malloc(s->nsyms + 1)) ||
        !(s->symaddr = (uint8_t *)malloc(s->nsyms + 1)) ||
        mg_rebases_read(buf, fsize, &s->rb, why, sizeof why) != 0) {
        mg_snapshot_free(s);
        return -1;
    }
    for (uint32_t i = 0; i < s->nsyms; i++) {
        s->symval[i] = nl[i].n_value;
        s->symtype[i] = nl[i].n_type;
        s->symaddr[i] = mg_sym_address(buf, fsize, st, &nl[i], s->raise) == 1;
    }
    if (!s->raise) return 0;
    size_t lcend = sizeof *h + h->sizeofcmds;
    if (!(s->old = (uint8_t *)malloc(fsize + 1)) || !(s->lcs = (uint8_t *)malloc(lcend))) {
        mg_snapshot_free(s);
        return -1;
    }
    memcpy(s->old, buf, fsize);
    memcpy(s->lcs, buf, lcend);
    s->oldsize = fsize;
    s->oracles = mg_oracles(buf, fsize, 0, why, sizeof why);
    return 0;
}

void mg_snapshot_free(mg_snapshot *s) {
    free(s->addr); s->addr = NULL; s->n = 0;
    free(s->kinds); s->kinds = NULL;
    free(s->refs); s->refs = NULL; s->nrefs = 0;
    free(s->symval); s->symval = NULL;
    free(s->symtype); s->symtype = NULL;
    free(s->symaddr); s->symaddr = NULL; s->nsyms = 0;
    free(s->old); s->old = NULL; s->oldsize = 0;
    free(s->lcs); s->lcs = NULL;
    mg_rebases_free(&s->rb);
}

struct mg_overlap_ctx { const mi_image *im; const struct segment_command_64 *a, *hit; };

static int mg_overlap_inner_cb(const struct load_command *lc, void *ctx_) {
    struct mg_overlap_ctx *c = (struct mg_overlap_ctx *)ctx_;
    if (lc->cmd != LC_SEGMENT_64 || (const void *)lc == (const void *)c->a) return 0;
    const struct segment_command_64 *b = (const struct segment_command_64 *)lc;
    if (b->vmsize == 0) return 0;
    if (c->a->vmaddr < b->vmaddr + b->vmsize && b->vmaddr < c->a->vmaddr + c->a->vmsize) {
        c->hit = b; return 1;
    }
    return 0;
}

static int mg_overlap_outer_cb(const struct load_command *lc, void *ctx_) {
    struct mg_overlap_ctx *c = (struct mg_overlap_ctx *)ctx_;
    if (lc->cmd != LC_SEGMENT_64) return 0;
    c->a = (const struct segment_command_64 *)lc;
    if (c->a->vmsize == 0) return 0;
    return !mi_each_lc(c->im, mg_overlap_inner_cb, c);
}

static int mg_first_ref(const mhr_cand *c, void *ctx_) { *(mhr_cand *)ctx_ = *c; return 1; }

struct mg_found { const mg_snapshot *s; uint64_t delta; uint8_t *seen; };
static int mg_found_ref(const mhr_cand *c, void *ctx_) {
    struct mg_found *f = (struct mg_found *)ctx_;
    for (uint32_t i = 0; i < f->s->nrefs; i++)
        if (f->s->refs[i].addr + f->delta == c->addr && f->s->refs[i].immlen == c->immlen)
            f->seen[i] = 1;
    return 0;
}

/* No code addresses `grow` past the header, where an unrepaired reference
 * to it would, and every reference the snapshot recorded, now `delta`
 * further on, addresses it. */
static int mg_verify_refs(const uint8_t *buf, size_t fsize, const mg_snapshot *before,
                          uint64_t base, uint64_t grow, uint64_t delta) {
    mhr_cand stale = { 0, 0, 0, 0 };
    int64_t n = mhr_scan(buf, fsize, base + grow, mg_first_ref, &stale);
    if (n < 0) {
        fprintf(stderr, "ERROR: verify FAILED -- an instruction section lies past the end of "
                        "the %zu-byte image, so it cannot be searched for code that addresses "
                        "the header; refusing.\n", fsize);
        return -1;
    }
    if (n != 0) {
        fprintf(stderr, "ERROR: verify FAILED -- code at %#llx addresses %#llx, as a reference "
                        "to the header the grow did not repair would; refusing.\n",
                (unsigned long long)stale.addr, (unsigned long long)(base + grow));
        return -1;
    }
    struct mg_found f = { before, delta, (uint8_t *)calloc(before->nrefs + 1, 1) };
    if (!f.seen) return -1;
    mhr_scan(buf, fsize, base, mg_found_ref, &f);
    for (uint32_t i = 0; i < before->nrefs; i++) {
        if (f.seen[i]) continue;
        fprintf(stderr, "ERROR: verify FAILED -- the reference to the header at %#llx does "
                        "not address it after the grow; refusing.\n",
                (unsigned long long)(before->refs[i].addr + delta));
        free(f.seen);
        return -1;
    }
    free(f.seen);
    return 0;
}

/* Every symbol keeps its type, and its value unless it held an address a
 * grow moves (mg_sym_address): one that named the header names it where it
 * is now, and one that named content, at the first section or past it, has
 * moved `delta`. */
static int mg_verify_symbols(const mi_image *im, size_t fsize, const mg_snapshot *before,
                             uint64_t base, uint64_t delta) {
    const struct symtab_command *st;
    const struct nlist_64 *nl;
    uint32_t nsyms;
    if (mg_symtab(im, fsize, &st, &nl, &nsyms) != 0) {
        fprintf(stderr, "ERROR: verify FAILED -- LC_SYMTAB's symbol table does not fit within "
                        "the grown image; refusing.\n");
        return -1;
    }
    if (nsyms != before->nsyms) {
        fprintf(stderr, "ERROR: verify FAILED -- LC_SYMTAB holds %u symbols, %u before the "
                        "grow; refusing.\n", nsyms, before->nsyms);
        return -1;
    }
    for (uint32_t i = 0; i < nsyms; i++) {
        uint8_t t = before->symtype[i];
        uint64_t want = before->symval[i];
        if (before->symaddr[i])
            want = want > before->base && want - before->base >= before->first ? want + delta
                 : want == before->base ? base : want;
        if (nl[i].n_type == t && nl[i].n_value == want) continue;
        fprintf(stderr, "ERROR: verify FAILED -- symbol %u is type %#x, value %#llx after the "
                        "grow, and must be type %#x, value %#llx; refusing.\n", i, nl[i].n_type,
                (unsigned long long)nl[i].n_value, t, (unsigned long long)want);
        return -1;
    }
    return 0;
}

/* The rebase targets are the same slots, in the same order, each read from
 * the file offset that loads at its address (mg_fileoff_vm, which does not
 * share mg_rebases_read's mapping), and each holds what it held, unless that
 * named the header: that one names it where it is now. */
static int mg_verify_pointers(const mi_image *im, const uint8_t *buf, size_t fsize,
                              const mg_snapshot *before, uint64_t base, uint64_t delta) {
    mg_rebases now;
    char why[256];
    int rc = 0;
    if (mg_rebases_read(buf, fsize, &now, why, sizeof why) != 0) {
        fprintf(stderr, "ERROR: verify FAILED -- the grown image's rebases cannot be read (%s); "
                        "refusing.\n", why);
        return -1;
    }
    if (now.s.n != before->rb.s.n) {
        fprintf(stderr, "ERROR: verify FAILED -- the grown image rebases %zu pointers, %zu before "
                        "the grow; refusing.\n", now.s.n, before->rb.s.n);
        rc = -1;
    }
    for (size_t i = 0; rc == 0 && i < now.s.n; i++) {
        const mg_rbval *was = &before->rb.v[i], *is = &now.v[i];
        uint64_t want = was->value == before->base ? base : was->value + delta;
        uint64_t loads = mg_fileoff_vm(im, is->at);
        if (loads != is->vm) {
            fprintf(stderr, "ERROR: verify FAILED -- rebase %zu is read from file offset %#llx, "
                            "which loads at %#llx, not %#llx; refusing.\n", i,
                    (unsigned long long)is->at, (unsigned long long)loads,
                    (unsigned long long)is->vm);
            rc = -1;
        } else if (is->vm != was->vm + delta) {
            fprintf(stderr, "ERROR: verify FAILED -- rebase %zu is at %#llx after the grow, and "
                            "must be at %#llx; refusing.\n", i, (unsigned long long)is->vm,
                    (unsigned long long)(was->vm + delta));
            rc = -1;
        } else if (is->value != want) {
            fprintf(stderr, "ERROR: verify FAILED -- the pointer at %#llx holds %#llx after the "
                            "grow, and must hold %#llx; refusing.\n", (unsigned long long)is->vm,
                    (unsigned long long)is->value, (unsigned long long)want);
            rc = -1;
        }
    }
    mg_rebases_free(&now);
    return rc;
}

/* What a raise of `grow` makes of a load command: its addresses, and its
 * segments' and sections' file offsets, by the raise's rules restated apart
 * from mg_raise_cb and mg_each_fileoff; its UUID by the raise's own
 * mg_raised_uuid, and so mg_verify_uuid also asks what any new UUID must be.
 * mg_expect_off moves its other file offsets through ml_each_off, as the
 * raise does. mg_verify_bytes compares the result with what the raise made. */
struct mg_expect_ctx { uint32_t first; uint32_t grow; };
static int mg_expect_cb(const struct load_command *lc_in, void *ctx_) {
    struct mg_expect_ctx *x = (struct mg_expect_ctx *)ctx_;
    if (lc_in->cmd == LC_UUID) {
        struct uuid_command *u = (struct uuid_command *)lc_in;
        mg_raised_uuid(u->uuid, x->grow, u->uuid);
    } else if (lc_in->cmd == LC_ROUTINES_64) {
        ((struct routines_command_64 *)lc_in)->init_address += x->grow;
    } else if (lc_in->cmd == LC_SEGMENT_64) {
        struct segment_command_64 *seg = (struct segment_command_64 *)lc_in;
        struct section_64 *s = (struct section_64 *)(seg + 1);
        int header = seg->fileoff == 0 && seg->filesize > 0;
        seg->vmaddr += header ? 0 : x->grow;
        seg->vmsize += header ? x->grow : 0;
        seg->filesize += header ? x->grow : 0;
        seg->fileoff += seg->fileoff >= x->first ? x->grow : 0;
        for (uint32_t j = 0; j < seg->nsects; j++) {
            s[j].addr += x->grow;
            s[j].offset += s[j].offset >= x->first ? x->grow : 0;
            s[j].reloff += s[j].reloff >= x->first ? x->grow : 0;
        }
    }
    return 0;
}
static int mg_expect_off(uint32_t *off, uint32_t cmd, int flags, void *ctx_) {
    struct mg_expect_ctx *x = (struct mg_expect_ctx *)ctx_;
    (void)cmd; (void)flags;
    *off += *off >= x->first ? x->grow : 0;
    return 0;
}

/* A rebuilt trie too wide for its place lies past __LINKEDIT's old end,
 * moved up `grow`, and runs to the end of the file: the command that locates
 * it says so, __LINKEDIT's file size reaches the end, and its vm size is that
 * rounded up to a page, if that is more. `want` holds the load commands the
 * raise makes, `oim` the image as it was. */
static void mg_expect_appended_trie(uint8_t *want, size_t lcend, const mi_image *oim,
                                    size_t fsize, uint32_t grow) {
    mi_image wim;
    long lc;
    uint32_t cmd;
    if (mi_wrap(want, lcend, &wim) != 0 || !mg_find_trie_lc(want, lcend, &lc, &cmd)) return;
    struct segment_command_64 *wl = mi_find_segment(&wim, "__LINKEDIT");
    const struct segment_command_64 *ol = mi_find_segment(oim, "__LINKEDIT");
    if (!wl || !ol || wl->fileoff > fsize) return;
    wl->filesize = fsize - wl->fileoff;
    uint64_t vm = (wl->filesize + MG_PAGE - 1) & ~(uint64_t)(MG_PAGE - 1);
    if (vm > wl->vmsize) wl->vmsize = vm;
    uint64_t at = ol->fileoff + ol->filesize + grow;
    struct load_command *l = (struct load_command *)(want + lc);
    if (cmd == LC_DYLD_INFO || cmd == LC_DYLD_INFO_ONLY) {
        ((struct dyld_info_command *)l)->export_off = (uint32_t)at;
        ((struct dyld_info_command *)l)->export_size = (uint32_t)(fsize - at);
    } else if (cmd == LC_DYLD_EXPORTS_TRIE) {
        ((struct linkedit_data_command *)l)->dataoff = (uint32_t)at;
        ((struct linkedit_data_command *)l)->datasize = (uint32_t)(fsize - at);
    }
}

/* What any UUID a raise gives must be, whatever computed it: not the old
 * one, version 4, RFC 4122's variant. */
static int mg_uuid_cb(const struct load_command *lc, void *ctx_) {
    if (lc->cmd != LC_UUID) return 0;
    *(const uint8_t **)ctx_ = ((const struct uuid_command *)lc)->uuid;
    return 1;
}
static int mg_verify_uuid(const mi_image *now, const mi_image *was) {
    const uint8_t *u = NULL, *o = NULL;
    mi_each_lc(now, mg_uuid_cb, &u);
    mi_each_lc(was, mg_uuid_cb, &o);
    if (!u || !o) return 0;         /* the load commands' comparison sees one missing */
    const char *why = memcmp(u, o, 16) == 0 ? "is the original's" :
                      u[6] >> 4 != 4 ? "is not version 4" :
                      (u[8] & 0xc0) != 0x80 ? "is not RFC 4122's variant" : NULL;
    if (!why) return 0;
    fprintf(stderr, "ERROR: verify FAILED -- the raised image's UUID %s; refusing.\n", why);
    return -1;
}

/* An export as check 3 compares a rebuilt trie's with the old one's: each
 * field as the trie holds it, but the old one's addresses as the raise must
 * move them (an absolute one, or one at offset 0, stays). */
typedef struct {
    size_t name, name_len;
    uint64_t flags, ordinal, addr, other;
    const uint8_t *import;
    size_t import_len;
} mg_export;

static int mg_export_read(const mexp_terminal *t, uint64_t grow, mg_export *x) {
    const uint8_t *p = t->info;
    int k;
    memset(x, 0, sizeof *x);
    x->flags = t->flags;
    if (t->flags & MG_EXPORT_REEXPORT) {
        if (!(k = mu_decode(p, t->info_end, &x->ordinal))) return -1;
        x->import = p += k;
        while (p < t->info_end && *p) p++;
        x->import_len = (size_t)(p - x->import);
        return p < t->info_end ? 0 : -1;
    }
    uint64_t *a[2] = { &x->addr, &x->other };
    int moves = (t->flags & MG_EXPORT_KIND_MASK) != MG_EXPORT_KIND_ABSOLUTE;
    for (int r = 0; r < ((t->flags & MG_EXPORT_STUB_AND_RESOLVER) ? 2 : 1); r++) {
        if (!(k = mu_decode(p, t->info_end, a[r]))) return -1;
        p += k;
        if (moves && *a[r]) *a[r] += grow;
    }
    return 0;
}

struct mg_exports {
    mg_export *e;
    uint32_t n, cap, at;
    char *names;
    size_t used, room;
    uint64_t grow;
    const char *why;        /* why a walk stopped, if not at an export that differs */
};

static int mg_export_keep(const mexp_terminal *t, void *ctx_) {
    struct mg_exports *c = (struct mg_exports *)ctx_;
    if (c->n == c->cap) {
        uint32_t cap = c->cap ? c->cap * 2 : 256;
        mg_export *e = (mg_export *)realloc(c->e, cap * sizeof *e);
        if (!e) { c->why = "out of memory"; return 1; }
        c->e = e; c->cap = cap;
    }
    if (c->used + t->name_len > c->room) {
        size_t room = c->room ? c->room : 4096;
        while (room < c->used + t->name_len) room *= 2;
        char *names = (char *)realloc(c->names, room);
        if (!names) { c->why = "out of memory"; return 1; }
        c->names = names; c->room = room;
    }
    mg_export *x = &c->e[c->n];
    if (mg_export_read(t, c->grow, x) != 0) { c->why = "an export's terminal is malformed"; return 1; }
    if (t->name_len) memcpy(c->names + c->used, t->name, t->name_len);
    x->name = c->used;
    x->name_len = t->name_len;
    c->used += t->name_len;
    c->n++;
    return 0;
}

static int mg_export_match(const mexp_terminal *t, void *ctx_) {
    struct mg_exports *c = (struct mg_exports *)ctx_;
    mg_export x;
    if (mg_export_read(t, 0, &x) != 0) { c->why = "an export's terminal is malformed"; return 1; }
    uint32_t i = c->at++;
    if (i >= c->n) return 0;                /* only counted: the totals differ */
    const mg_export *w = &c->e[i];
    const char *field =
        t->name_len != w->name_len || (w->name_len && memcmp(t->name, c->names + w->name,
                                                             w->name_len)) ? "name" :
        x.flags != w->flags ? "flags" :
        x.ordinal != w->ordinal ? "re-export ordinal" :
        x.import_len != w->import_len || (w->import_len && memcmp(x.import, w->import,
                                                                  w->import_len)) ? "imported name" :
        x.addr != w->addr ? "address" :
        x.other != w->other ? "resolver" : NULL;
    if (!field) return 0;
    fprintf(stderr, "ERROR: verify FAILED -- export %u of the raised trie, \"%.*s\", differs in its "
                    "%s from what the raise makes of the old one, \"%.*s\"; refusing.\n", i,
            (int)t->name_len, t->name ? t->name : "", field, (int)w->name_len,
            c->names ? c->names + w->name : "");
    return 1;
}

/* The raised export trie, rebuilt or patched in place, holds the old one's
 * exports, in its order, each as mg_export_read has it: both read by
 * mexp_trie_walk, which neither mt_trie_rebuild nor mg_trie_walk uses. */
static int mg_verify_trie_exports(const uint8_t *buf, size_t fsize, const uint8_t *old, size_t n,
                                  uint64_t grow) {
    uint32_t off, size;
    const char *why = "it does not lie within the image", *which = "old";
    struct mg_exports c;
    int r = MEXP_WALK_MALFORMED, rc = -1;
    if (!mg_find_trie(old, n, &off, &size) || !off || !size) return 0;
    memset(&c, 0, sizeof c);
    c.grow = grow;
    if ((uint64_t)off + size <= n)
        r = mexp_trie_walk(old + off, size, mg_export_keep, &c, &why);
    if (r == MEXP_WALK_DONE) {
        which = "raised";
        r = MEXP_WALK_MALFORMED;
        why = "it does not lie within the image";
        if (mg_find_trie(buf, fsize, &off, &size) && (uint64_t)off + size <= fsize)
            r = mexp_trie_walk(buf + off, size, mg_export_match, &c, &why);
        if (r == MEXP_WALK_STOPPED && !c.why) goto out;      /* said which export differs */
    }
    if (r != MEXP_WALK_DONE) {
        fprintf(stderr, "ERROR: verify FAILED -- the %s export trie could not be read: %s; "
                        "refusing.\n", which, r == MEXP_WALK_OOM ? "out of memory" :
                                              r == MEXP_WALK_STOPPED ? c.why : why);
        goto out;
    }
    if (c.at != c.n) {
        fprintf(stderr, "ERROR: verify FAILED -- the raised export trie holds %u exports, and the "
                        "old one %u; refusing.\n", c.at, c.n);
        goto out;
    }
    rc = 0;
out:
    free(c.e);
    free(c.names);
    return rc;
}

/* Marks old[lo, lo + len) as bytes check 3 does not compare, within n: a
 * bit of `mask` for each byte. */
static void mg_exempt(uint8_t *mask, size_t n, uint64_t lo, uint64_t len) {
    for (uint64_t i = lo; i < lo + len && i < n; i++) mask[i / 8] |= (uint8_t)(1u << (i % 8));
}
static int mg_exempted(const uint8_t *mask, size_t i) { return mask[i / 8] >> (i % 8) & 1; }

/* is[k / 4] = 1 for each word at u + k that grow.h's "MUST gain" list names; -1 if unreadable. */
static int mg_uw_offsets(const uint8_t *u, uint64_t size, uint8_t *is) {
    struct unwind_info_section_header h;
    struct unwind_info_section_header_index_entry e, next;
    struct unwind_info_regular_second_level_page_header pg;
    const uint64_t esz = sizeof e, lsz = sizeof(struct unwind_info_section_header_lsda_index_entry),
                   rsz = sizeof(struct unwind_info_regular_second_level_entry);
    if (size < sizeof h) return -1;
    memcpy(&h, u, sizeof h);
    if (h.version != UNWIND_SECTION_VERSION || h.indexCount < 1 ||
        (uint64_t)h.personalityArraySectionOffset + 4ull * h.personalityArrayCount > size ||
        (uint64_t)h.indexSectionOffset + esz * h.indexCount > size)
        return -1;
    for (uint32_t k = 0; k < h.personalityArrayCount; k++)
        is[(h.personalityArraySectionOffset + 4ull * k) / 4] = 1;
    for (uint32_t k = 0; k < h.indexCount; k++) {
        uint64_t at = h.indexSectionOffset + esz * k;
        memcpy(&e, u + at, sizeof e);
        is[(at + offsetof(struct unwind_info_section_header_index_entry, functionOffset)) / 4] = 1;
        if (k + 1 == h.indexCount) break;
        memcpy(&next, u + at + esz, sizeof next);
        if (next.lsdaIndexArraySectionOffset < e.lsdaIndexArraySectionOffset ||
            next.lsdaIndexArraySectionOffset > size)
            return -1;
        for (uint64_t l = e.lsdaIndexArraySectionOffset; l + lsz <= next.lsdaIndexArraySectionOffset;
             l += lsz) {
            is[(l + offsetof(struct unwind_info_section_header_lsda_index_entry, functionOffset)) / 4] = 1;
            is[(l + offsetof(struct unwind_info_section_header_lsda_index_entry, lsdaOffset)) / 4] = 1;
        }
        if (!e.secondLevelPagesSectionOffset) continue;
        if ((uint64_t)e.secondLevelPagesSectionOffset + sizeof pg > size)
            return -1;
        memcpy(&pg, u + e.secondLevelPagesSectionOffset, sizeof pg);
        if (pg.kind == UNWIND_SECOND_LEVEL_COMPRESSED) continue;
        if (pg.kind != UNWIND_SECOND_LEVEL_REGULAR) return -1;
        uint64_t first = (uint64_t)e.secondLevelPagesSectionOffset + pg.entryPageOffset;
        if (first + rsz * pg.entryCount > size) return -1;
        for (uint32_t j = 0; j < pg.entryCount; j++)
            is[(first + rsz * j + offsetof(struct unwind_info_regular_second_level_entry,
                                           functionOffset)) / 4] = 1;
    }
    return 0;
}

/* Check 3's comparison of compact unwind: each word of the old image's
 * holds, `grow` further into the raised one, what it held, plus `grow` where
 * mg_uw_offsets says it is an offset from the base. Marks the section in
 * `mask`, so the byte comparison leaves it to this. */
struct mg_unwind_sect { uint64_t off, size; int found; };
static int mg_unwind_sect_cb(const struct load_command *lc, void *ctx_) {
    struct mg_unwind_sect *u = (struct mg_unwind_sect *)ctx_;
    if (lc->cmd != LC_SEGMENT_64) return 0;
    const struct segment_command_64 *seg = (const struct segment_command_64 *)lc;
    const struct section_64 *s = (const struct section_64 *)(seg + 1);
    for (uint32_t j = 0; j < seg->nsects; j++) {
        if (strncmp(s[j].sectname, "__unwind_info", sizeof s[j].sectname)) continue;
        u->off = s[j].offset; u->size = s[j].size; u->found = 1;
        return 1;
    }
    return 0;
}
static int mg_verify_unwind(const mi_image *oim, const uint8_t *buf, uint32_t grow,
                            uint8_t *mask) {
    struct mg_unwind_sect u = { 0, 0, 0 };
    mi_each_lc(oim, mg_unwind_sect_cb, &u);
    if (!u.found || !u.size || mg_outside(u.off, u.size, oim->size)) return 0;
    uint8_t *is = (uint8_t *)calloc(u.size / 4 + 1, 1);
    if (!is || mg_uw_offsets(oim->buf + u.off, u.size, is) != 0) {
        fprintf(stderr, "ERROR: verify FAILED -- compact unwind does not read as check 3 reads it; "
                        "refusing.\n");
        free(is);
        return -1;
    }
    for (uint64_t k = 0; k < u.size; k += 4) {
        uint32_t o = 0, r = 0;
        size_t w = u.size - k < 4 ? (size_t)(u.size - k) : 4;
        memcpy(&o, oim->buf + u.off + k, w);
        memcpy(&r, buf + u.off + grow + k, w);
        uint32_t want = is[k / 4] ? o + grow : o;
        if (r == want) continue;
        fprintf(stderr, "ERROR: verify FAILED -- compact unwind's word at file offset %#llx holds %#x "
                        "after the grow, and must hold %#x, %s; refusing.\n",
                (unsigned long long)(u.off + k + grow), r, want,
                is[k / 4] ? "the offset from the base it held, moved" : "as it held before it");
        free(is);
        return -1;
    }
    free(is);
    mg_exempt(mask, oim->size, u.off, u.size);
    return 0;
}

struct mg_exempt_ctx { const uint8_t *old; size_t n; uint8_t *mask; };
static int mg_exempt_cb(const struct load_command *lc, void *ctx_) {
    struct mg_exempt_ctx *x = (struct mg_exempt_ctx *)ctx_;
    const struct linkedit_data_command *d = (const struct linkedit_data_command *)lc;
    if (lc->cmd == LC_SYMTAB) {
        const struct symtab_command *st = (const struct symtab_command *)lc;
        for (uint32_t i = 0; i < st->nsyms; i++)
            mg_exempt(x->mask, x->n, st->symoff + 16ull * i + 8, 8);        /* n_value */
    } else if (lc->cmd == LC_FUNCTION_STARTS && d->datasize && d->dataoff < x->n) {
        uint64_t v;
        uint64_t end = (uint64_t)d->dataoff + d->datasize > x->n ? x->n : d->dataoff + d->datasize;
        mg_exempt(x->mask, x->n, d->dataoff,
                  (uint64_t)mu_decode(x->old + d->dataoff, x->old + end, &v));
    } else if (lc->cmd == LC_DATA_IN_CODE) {
        for (uint32_t k = 0; k + 8 <= d->datasize; k += 8)
            mg_exempt(x->mask, x->n, (uint64_t)d->dataoff + k, 4);            /* offset */
    } else if (lc->cmd == LC_SEGMENT_64) {
        const struct segment_command_64 *seg = (const struct segment_command_64 *)lc;
        const struct section_64 *s = (const struct section_64 *)(seg + 1);
        for (uint32_t j = 0; j < seg->nsects; j++)
            if ((s[j].flags & SECTION_TYPE) == S_INIT_FUNC_OFFSETS)
                mg_exempt(x->mask, x->n, s[j].offset, s[j].size);
    }
    return 0;
}

/* ---- mg_oracles ---- */
struct mg_or_lcs {
    const struct linkedit_data_command *fs;
    const struct symtab_command *st;
    const struct routines_command_64 *rt;
    const struct section_64 *unwind, *except[4], *nl[8];
    int nexcept, nnl;
};
static int mg_or_lcs_cb(const struct load_command *lc, void *ctx_) {
    struct mg_or_lcs *c = (struct mg_or_lcs *)ctx_;
    if (lc->cmd == LC_FUNCTION_STARTS && !c->fs) c->fs = (const struct linkedit_data_command *)lc;
    if (lc->cmd == LC_SYMTAB && !c->st) c->st = (const struct symtab_command *)lc;
    if (lc->cmd == LC_ROUTINES_64 && !c->rt) c->rt = (const struct routines_command_64 *)lc;
    if (lc->cmd != LC_SEGMENT_64) return 0;
    const struct segment_command_64 *seg = (const struct segment_command_64 *)lc;
    const struct section_64 *s = (const struct section_64 *)(seg + 1);
    for (uint32_t j = 0; j < seg->nsects; j++) {
        if (!strncmp(s[j].sectname, "__gcc_except_tab", 16) && c->nexcept < 4)
            c->except[c->nexcept++] = &s[j];
        if (!c->unwind && !strncmp(s[j].sectname, "__unwind_info", 16)) c->unwind = &s[j];
        if ((s[j].flags & SECTION_TYPE) == S_NON_LAZY_SYMBOL_POINTERS && c->nnl < 8)
            c->nl[c->nnl++] = &s[j];
    }
    return 0;
}

/* Every 8-byte slot of every S_LAZY_SYMBOL_POINTERS section, in turn: its
 * address, and the value the file holds there. `bad` when out of memory. */
typedef struct { uint64_t at, v; } mg_or_slot;
struct mg_or_slots { const uint8_t *buf; size_t fsize; mg_or_slot *s; size_t n, cap; int bad; };
static int mg_or_slots_cb(const struct load_command *lc, void *ctx_) {
    struct mg_or_slots *c = (struct mg_or_slots *)ctx_;
    if (lc->cmd != LC_SEGMENT_64) return 0;
    const struct segment_command_64 *seg = (const struct segment_command_64 *)lc;
    const struct section_64 *s = (const struct section_64 *)(seg + 1);
    for (uint32_t j = 0; j < seg->nsects; j++) {
        if ((s[j].flags & SECTION_TYPE) != S_LAZY_SYMBOL_POINTERS || !s[j].offset) continue;
        for (uint64_t k = 0; k + 8 <= s[j].size && s[j].offset + k + 8 <= c->fsize; k += 8) {
            if (c->n == c->cap) {
                mg_or_slot *t = (mg_or_slot *)realloc(c->s, (c->cap * 2 + 64) * sizeof *t);
                if (!t) { c->bad = 1; return 1; }
                c->s = t;
                c->cap = c->cap * 2 + 64;
            }
            c->s[c->n].at = s[j].addr + k;
            memcpy(&c->s[c->n++].v, c->buf + s[j].offset + k, 8);
        }
    }
    return 0;
}

/* Whether a raise moves `v`, a pointer's value in the image as it was: it
 * lies in a segment's vm range, its end included, and is not the base,
 * where the header stays. */
struct mg_or_moves { uint64_t v, base; int moves; };
static int mg_or_moves_cb(const struct load_command *lc, void *ctx_) {
    struct mg_or_moves *m = (struct mg_or_moves *)ctx_;
    if (lc->cmd != LC_SEGMENT_64) return 0;
    const struct segment_command_64 *seg = (const struct segment_command_64 *)lc;
    if (!seg->vmsize || m->v == m->base || m->v < seg->vmaddr || m->v - seg->vmaddr > seg->vmsize)
        return 0;
    m->moves = 1;
    return 1;
}

static int mg_by_u64(const void *a, const void *b) {
    uint64_t x = *(const uint64_t *)a, y = *(const uint64_t *)b;
    return x < y ? -1 : x > y;
}

/* Each 8-byte value of every section of `type`, in turn, to `fn`; stops at the
 * first it returns nonzero for, and returns that. */
struct mg_or_vals { const uint8_t *buf; size_t fsize; uint32_t type; int (*fn)(uint64_t, void *);
                    void *ctx; int r; };
static int mg_or_vals_cb(const struct load_command *lc, void *ctx_) {
    struct mg_or_vals *v = (struct mg_or_vals *)ctx_;
    if (lc->cmd != LC_SEGMENT_64) return 0;
    const struct segment_command_64 *seg = (const struct segment_command_64 *)lc;
    const struct section_64 *s = (const struct section_64 *)(seg + 1);
    for (uint32_t j = 0; j < seg->nsects && !v->r; j++) {
        if ((s[j].flags & SECTION_TYPE) != v->type || !s[j].offset) continue;
        for (uint64_t k = 0; k + 8 <= s[j].size && s[j].offset + k + 8 <= v->fsize && !v->r; k += 8) {
            uint64_t x;
            memcpy(&x, v->buf + s[j].offset + k, sizeof x);
            v->r = v->fn(x, v->ctx);
        }
    }
    return v->r;
}

struct mg_or_starts { const uint64_t *a; size_t n; uint64_t bad; };
static int mg_or_not_start(uint64_t x, void *ctx_) {
    struct mg_or_starts *s = (struct mg_or_starts *)ctx_;
    if (bsearch(&x, s->a, s->n, sizeof *s->a, mg_by_u64)) return 0;
    s->bad = x;
    return 1;
}

/* A regular export: its name, and its offset from the base. `name` holds the
 * name the walk is at, `namecap` bytes, grown as an edge needs. */
typedef struct { char *name; uint64_t off; } mg_or_exp;
struct mg_or_trie { const uint8_t *t; uint32_t size; uint8_t *seen; char *name; size_t namecap;
                    mg_or_exp *e; size_t n, cap; int bad; };
static void mg_or_trie_walk(struct mg_or_trie *w, uint32_t off, size_t len, int depth) {
    const uint8_t *p, *end = w->t + w->size;
    uint64_t term, flags, a, coff;
    int k;
    if (w->bad || depth > MT_TRIE_MAX_DEPTH || off >= w->size || w->seen[off]) { w->bad = 1; return; }
    w->seen[off] = 1;
    p = w->t + off;
    if (!(k = mu_decode(p, end, &term))) { w->bad = 1; return; }
    p += k;
    if (term) {
        const uint8_t *q = p;
        if (!(k = mu_decode(q, end, &flags))) { w->bad = 1; return; }
        q += k;
        if (!(flags & (MG_EXPORT_REEXPORT | MG_EXPORT_STUB_AND_RESOLVER | MG_EXPORT_KIND_MASK))) {
            if (!(k = mu_decode(q, end, &a))) { w->bad = 1; return; }
            if (w->n == w->cap) {
                mg_or_exp *e = (mg_or_exp *)realloc(w->e, (w->cap * 2 + 16) * sizeof *e);
                if (!e) { w->bad = 1; return; }
                w->e = e;
                w->cap = w->cap * 2 + 16;
            }
            if (!(w->e[w->n].name = (char *)malloc(len + 1))) { w->bad = 1; return; }
            if (len) memcpy(w->e[w->n].name, w->name, len);
            w->e[w->n].name[len] = 0;
            w->e[w->n++].off = a;
        }
        if (term > (uint64_t)(end - p)) { w->bad = 1; return; }
        p += term;
    }
    if (p >= end) { w->bad = 1; return; }
    for (uint8_t i = 0, nch = *p++; i < nch && !w->bad; i++) {
        size_t l = 0;
        while (p + l < end && p[l]) l++;
        if (p + l >= end) { w->bad = 1; return; }
        if (len + l >= w->namecap) {
            char *name = (char *)realloc(w->name, (len + l) * 2 + 1);
            if (!name) { w->bad = 1; return; }
            w->name = name;
            w->namecap = (len + l) * 2 + 1;
        }
        memcpy(w->name + len, p, l);
        p += l + 1;
        if (!(k = mu_decode(p, end, &coff))) { w->bad = 1; return; }
        p += k;
        mg_or_trie_walk(w, (uint32_t)(coff > UINT32_MAX ? UINT32_MAX : coff), len + l, depth + 1);
    }
}
static int mg_or_by_name(const void *a, const void *b) {
    return strcmp(((const mg_or_exp *)a)->name, ((const mg_or_exp *)b)->name);
}

/* 0 when every regular export whose name an N_SECT | N_EXT symbol has names
 * that symbol's address; else 1, with `why` set; -1 when it cannot tell. It
 * skips thread-local and stub-and-resolver exports, which the raise moves
 * and check 3's export compare covers. */
static int mg_or_exports(const uint8_t *buf, size_t fsize, uint64_t base,
                         const struct symtab_command *st, char *why, size_t whysz) {
    uint32_t off, size;
    struct mg_or_trie w;
    int r = 0;
    if (!mg_find_trie(buf, fsize, &off, &size) || !off || !size || !st) return 0;
    if ((uint64_t)off + size > fsize || (uint64_t)st->symoff + 16ull * st->nsyms > fsize ||
        (uint64_t)st->stroff + st->strsize > fsize)
        return -1;
    memset(&w, 0, sizeof w);
    w.t = buf + off;
    w.size = size;
    if (!(w.seen = (uint8_t *)calloc(size, 1))) return -1;
    mg_or_trie_walk(&w, 0, 0, 0);
    if (w.bad) r = -1;
    else qsort(w.e, w.n, sizeof *w.e, mg_or_by_name);
    const struct nlist_64 *nl = (const struct nlist_64 *)(buf + st->symoff);
    for (uint32_t i = 0; r == 0 && i < st->nsyms; i++) {
        if ((nl[i].n_type & (N_STAB | N_TYPE | N_EXT)) != (N_SECT | N_EXT) ||
            nl[i].n_un.n_strx >= st->strsize)
            continue;
        const char *nm = (const char *)buf + st->stroff + nl[i].n_un.n_strx;
        if (!memchr(nm, 0, st->strsize - nl[i].n_un.n_strx)) continue;
        mg_or_exp key = { (char *)nm, 0 };
        const mg_or_exp *e = (const mg_or_exp *)bsearch(&key, w.e, w.n, sizeof *w.e, mg_or_by_name);
        if (!e || base + e->off == nl[i].n_value) continue;
        snprintf(why, whysz, "the export %s names %#llx, and its symbol %#llx", nm,
                 (unsigned long long)(base + e->off), (unsigned long long)nl[i].n_value);
        r = 1;
    }
    for (size_t i = 0; i < w.n; i++) free(w.e[i].name);
    free(w.e);
    free(w.seen);
    free(w.name);
    return r;
}

/* Whether `a` is an 8-byte slot of a non-lazy pointer section. */
static int mg_or_in_nl(const struct mg_or_lcs *c, uint64_t a) {
    for (int k = 0; k < c->nnl; k++)
        if (a >= c->nl[k]->addr && a - c->nl[k]->addr < c->nl[k]->size &&
            (a - c->nl[k]->addr) % 8 == 0)
            return 1;
    return 0;
}

/* 0 when every personality compact unwind names is a slot of __got or
 * __nl_symbol_ptr, and every LSDA it names lies in a section named
 * __gcc_except_tab; else 1, with `why` set; -1 when __unwind_info cannot be
 * read. Read here, not through mg_unwind_walk. On 0, *lsda is its LSDA
 * index, *nlsda entries of a function offset and an LSDA offset. */
static int mg_or_unwind(const uint8_t *buf, size_t fsize, uint64_t base,
                        const struct mg_or_lcs *c, const uint8_t **lsda, uint32_t *nlsda,
                        char *why, size_t whysz) {
    const struct section_64 *u = c->unwind;
    uint32_t h[7], lo, hi;
    *lsda = NULL;
    *nlsda = 0;
    if (!u || !u->size) return 0;
    if (u->offset > fsize || u->size > fsize - u->offset || u->size < sizeof h) return -1;
    const uint8_t *p = buf + u->offset;
    memcpy(h, p, sizeof h);
    if (h[0] != 1 || (uint64_t)h[3] + 4ull * h[4] > u->size || h[6] < 1 ||
        (uint64_t)h[5] + 12ull * h[6] > u->size)
        return -1;
    for (uint32_t k = 0; k < h[4]; k++) {
        uint32_t pe;
        memcpy(&pe, p + h[3] + 4 * k, sizeof pe);
        if (mg_or_in_nl(c, base + pe)) continue;
        snprintf(why, whysz, "the personality %#llx names no __got or __nl_symbol_ptr slot",
                 (unsigned long long)(base + pe));
        return 1;
    }
    memcpy(&lo, p + h[5] + 8, sizeof lo);
    memcpy(&hi, p + h[5] + 12ull * (h[6] - 1) + 8, sizeof hi);
    if (hi < lo || hi > u->size) return -1;
    for (uint32_t e = lo; e + 8 <= hi; e += 8) {
        uint32_t l;
        int k = 0;
        memcpy(&l, p + e + 4, sizeof l);
        uint64_t a = base + l;
        while (k < c->nexcept && !(a >= c->except[k]->addr && a - c->except[k]->addr < c->except[k]->size))
            k++;
        if (k < c->nexcept) continue;
        snprintf(why, whysz, "the LSDA %#llx lies outside __gcc_except_tab", (unsigned long long)a);
        return 1;
    }
    *lsda = p + lo;
    *nlsda = hi > lo ? (hi - lo) / 8 : 0;
    return 0;
}

/* Every slot the rebase opcodes of the image in `buf` name, in their order:
 * where its 8 bytes lie in the file, and its address. Read here, not
 * through mrb_decode or mg_rebases_read. `bad` when the image has no
 * readable opcodes to read, or they name a type other than a pointer, a
 * segment past its first 16, or a slot past its segment's file data. */
typedef struct { uint64_t at, vm; } mg_or_rb;
struct mg_or_rbs { mg_or_rb *r; size_t n, cap; int bad; };
struct mg_or_rbsrc { const struct segment_command_64 *seg[16]; int nsegs; const struct dyld_info_command *di; };
static int mg_or_rbsrc_cb(const struct load_command *lc, void *ctx_) {
    struct mg_or_rbsrc *c = (struct mg_or_rbsrc *)ctx_;
    if (lc->cmd == LC_SEGMENT_64 && c->nsegs < 16) c->seg[c->nsegs++] = (const struct segment_command_64 *)lc;
    if ((lc->cmd == LC_DYLD_INFO || lc->cmd == LC_DYLD_INFO_ONLY) && !c->di)
        c->di = (const struct dyld_info_command *)lc;
    return 0;
}
static void mg_or_rb_add(struct mg_or_rbs *x, const struct mg_or_rbsrc *c, int seg, uint64_t off,
                         size_t fsize) {
    const struct segment_command_64 *s;
    if (x->bad || seg < 0 || seg >= c->nsegs) { x->bad = 1; return; }
    s = c->seg[seg];
    if (s->filesize < 8 || off > s->filesize - 8 || s->fileoff > fsize - 8 ||
        off > fsize - 8 - s->fileoff) {
        x->bad = 1;
        return;
    }
    if (x->n == x->cap) {
        mg_or_rb *r = (mg_or_rb *)realloc(x->r, (x->cap * 2 + 64) * sizeof *r);
        if (!r) { x->bad = 1; return; }
        x->r = r;
        x->cap = x->cap * 2 + 64;
    }
    x->r[x->n].at = s->fileoff + off;
    x->r[x->n++].vm = s->vmaddr + off;
}
static void mg_or_rebases(const uint8_t *buf, size_t fsize, struct mg_or_rbs *x) {
    mi_image im;
    struct mg_or_rbsrc c;
    memset(&c, 0, sizeof c);
    if (fsize < 8 || mi_wrap((uint8_t *)buf, fsize, &im) != 0) { x->bad = 1; return; }
    mi_each_lc(&im, mg_or_rbsrc_cb, &c);
    if (!c.di || !c.di->rebase_size) return;
    if (c.di->rebase_size > fsize || c.di->rebase_off > fsize - c.di->rebase_size) { x->bad = 1; return; }
    const uint8_t *p = buf + c.di->rebase_off, *end = p + c.di->rebase_size;
    int seg = -1, k;
    uint64_t off = 0, count, skip;
    while (p < end && !x->bad) {
        uint8_t op = *p & REBASE_OPCODE_MASK, imm = *p & REBASE_IMMEDIATE_MASK;
        p++;
        switch (op) {
        case REBASE_OPCODE_DONE:
            return;
        case REBASE_OPCODE_SET_TYPE_IMM:
            if (imm != REBASE_TYPE_POINTER) x->bad = 1;
            break;
        case REBASE_OPCODE_SET_SEGMENT_AND_OFFSET_ULEB:
            seg = imm;
            if (!(k = mu_decode(p, end, &off))) { x->bad = 1; break; }
            p += k;
            break;
        case REBASE_OPCODE_ADD_ADDR_ULEB:
            if (!(k = mu_decode(p, end, &skip))) { x->bad = 1; break; }
            p += k;
            off += skip;
            break;
        case REBASE_OPCODE_ADD_ADDR_IMM_SCALED:
            off += 8ull * imm;
            break;
        case REBASE_OPCODE_DO_REBASE_IMM_TIMES:
            for (uint8_t i = 0; i < imm && !x->bad; i++, off += 8) mg_or_rb_add(x, &c, seg, off, fsize);
            break;
        case REBASE_OPCODE_DO_REBASE_ULEB_TIMES:
            if (!(k = mu_decode(p, end, &count))) { x->bad = 1; break; }
            p += k;
            for (uint64_t i = 0; i < count && !x->bad; i++, off += 8) mg_or_rb_add(x, &c, seg, off, fsize);
            break;
        case REBASE_OPCODE_DO_REBASE_ADD_ADDR_ULEB:
            if (!(k = mu_decode(p, end, &skip))) { x->bad = 1; break; }
            p += k;
            mg_or_rb_add(x, &c, seg, off, fsize);
            off += 8 + skip;
            break;
        case REBASE_OPCODE_DO_REBASE_ULEB_TIMES_SKIPPING_ULEB:
            if (!(k = mu_decode(p, end, &count))) { x->bad = 1; break; }
            p += k;
            if (!(k = mu_decode(p, end, &skip))) { x->bad = 1; break; }
            p += k;
            for (uint64_t i = 0; i < count && !x->bad; i++, off += 8 + skip)
                mg_or_rb_add(x, &c, seg, off, fsize);
            break;
        default:
            x->bad = 1;
        }
    }
}

unsigned mg_oracles_raised(const uint8_t *buf, size_t fsize, const uint8_t *old, size_t n,
                           uint64_t grow, unsigned want, char *why, size_t whysz) {
    mi_image im, oim;
    struct mg_or_lcs c, oc;
    uint64_t base, obase;
    unsigned holds = 0;
    char w[5][256] = { "LC_FUNCTION_STARTS could not be read", "the lazy pointers could not be read",
                       "the export trie or the symbols could not be read",
                       "__unwind_info could not be read", "the rebased pointers could not be read" };
    memset(&c, 0, sizeof c);
    memset(&oc, 0, sizeof oc);
    snprintf(why, whysz, "the image could not be read");
    if (mi_wrap((uint8_t *)buf, fsize, &im) != 0 || mi_image_base(&im, &base) != 0 ||
        mi_wrap((uint8_t *)old, n, &oim) != 0 || mi_image_base(&oim, &obase) != 0)
        return 0;
    mi_each_lc(&im, mg_or_lcs_cb, &c);
    mi_each_lc(&oim, mg_or_lcs_cb, &oc);

    uint32_t nfs = c.fs && c.fs->datasize <= fsize && c.fs->dataoff <= fsize - c.fs->datasize
                   ? c.fs->datasize : 0;
    struct mg_or_starts s = { NULL, 0, 0 };
    uint64_t *a = (uint64_t *)malloc(nfs * sizeof *a + 1);
    int ns = a ? mg_funcstarts_decode(buf + (nfs ? c.fs->dataoff : 0), nfs, base, a, (int)nfs) : -1;
    s.a = a;
    s.n = ns > 0 ? (size_t)ns : 0;
    qsort(a, s.n, sizeof *a, mg_by_u64);
    struct mg_or_vals v = { buf, fsize, S_MOD_INIT_FUNC_POINTERS, mg_or_not_start, &s, 0 };
    if (ns == 0) {
        holds |= MG_OR_INITS;
    } else if (ns > 0) {
        mi_each_lc(&im, mg_or_vals_cb, &v);
        v.type = S_MOD_TERM_FUNC_POINTERS;
        if (!v.r) mi_each_lc(&im, mg_or_vals_cb, &v);
        if (!v.r && c.rt) v.r = mg_or_not_start(c.rt->init_address, &s);
        if (!v.r) holds |= MG_OR_INITS;
        else snprintf(w[0], sizeof w[0], "the initializer %#llx is not a function start",
                      (unsigned long long)s.bad);
    }
    free(a);

    /* Each lazy pointer, slot by slot, holds what the old one held, moved
     * as a raise moves it. */
    struct mg_or_slots ls = { buf, fsize, NULL, 0, 0, 0 }, ols = { old, n, NULL, 0, 0, 0 };
    mi_each_lc(&im, mg_or_slots_cb, &ls);
    mi_each_lc(&oim, mg_or_slots_cb, &ols);
    if (!ls.bad && !ols.bad && ls.n != ols.n) {
        snprintf(w[1], sizeof w[1], "the image holds %zu lazy pointers, and held %zu,", ls.n,
                 ols.n);
    } else if (!ls.bad && !ols.bad) {
        size_t i = 0;
        uint64_t to = 0;
        for (; i < ls.n; i++) {
            struct mg_or_moves m = { ols.s[i].v, obase, 0 };
            mi_each_lc(&oim, mg_or_moves_cb, &m);
            to = m.moves ? ols.s[i].v + grow : ols.s[i].v;
            if (ls.s[i].v != to) break;
        }
        if (i == ls.n) holds |= MG_OR_LAZY;
        else snprintf(w[1], sizeof w[1], "the lazy pointer at %#llx holds %#llx, and must hold %#llx",
                      (unsigned long long)ls.s[i].at, (unsigned long long)ls.s[i].v,
                      (unsigned long long)to);
    }
    free(ls.s);
    free(ols.s);

    if (mg_or_exports(buf, fsize, base, c.st, w[2], sizeof w[2]) == 0) holds |= MG_OR_EXPORTS;

    /* And each LSDA index entry holds what the old one held, moved. */
    const uint8_t *l, *ol;
    uint32_t nl, onl;
    char ow[256];
    int u = mg_or_unwind(buf, fsize, base, &c, &l, &nl, w[3], sizeof w[3]);
    if (u == 0 && mg_or_unwind(old, n, obase, &oc, &ol, &onl, ow, sizeof ow) != 0) {
        snprintf(w[3], sizeof w[3], "__unwind_info could not be read as it was");
        u = -1;
    } else if (u == 0 && nl != onl) {
        snprintf(w[3], sizeof w[3], "compact unwind lists %u LSDAs, and listed %u,", nl, onl);
        u = 1;
    }
    for (uint32_t k = 0; u == 0 && k < nl; k++) {
        uint32_t e[2], oe[2];
        memcpy(e, l + 8 * k, sizeof e);
        memcpy(oe, ol + 8 * k, sizeof oe);
        if (e[0] == oe[0] + grow && e[1] == oe[1] + grow) continue;
        snprintf(w[3], sizeof w[3], "the LSDA index names %#llx's LSDA at %#llx, and must name "
                 "%#llx's at %#llx", (unsigned long long)(base + e[0]),
                 (unsigned long long)(base + e[1]), (unsigned long long)(obase + oe[0] + grow),
                 (unsigned long long)(obase + oe[1] + grow));
        u = 1;
    }
    if (u == 0) holds |= MG_OR_UNWIND;

    /* Each rebased pointer, slot by slot, as the opcodes name it. */
    struct mg_or_rbs rb = { NULL, 0, 0, 0 }, orb = { NULL, 0, 0, 0 };
    mg_or_rebases(buf, fsize, &rb);
    mg_or_rebases(old, n, &orb);
    if (!rb.bad && !orb.bad && rb.n != orb.n) {
        snprintf(w[4], sizeof w[4], "the rebase opcodes name %zu pointers, and named %zu,", rb.n,
                 orb.n);
    } else if (!rb.bad && !orb.bad) {
        size_t i = 0;
        uint64_t v = 0, was = 0, to = 0;
        for (; i < rb.n; i++) {
            if (rb.r[i].vm != orb.r[i].vm + grow) {
                snprintf(w[4], sizeof w[4], "the rebase opcodes name %#llx, and must name %#llx",
                         (unsigned long long)rb.r[i].vm, (unsigned long long)(orb.r[i].vm + grow));
                break;
            }
            memcpy(&v, buf + rb.r[i].at, sizeof v);
            memcpy(&was, old + orb.r[i].at, sizeof was);
            struct mg_or_moves m = { was, obase, 0 };
            mi_each_lc(&oim, mg_or_moves_cb, &m);
            to = m.moves ? was + grow : was;
            if (v != to) {
                snprintf(w[4], sizeof w[4], "the rebased pointer at %#llx holds %#llx, and must hold "
                         "%#llx", (unsigned long long)rb.r[i].vm, (unsigned long long)v,
                         (unsigned long long)to);
                break;
            }
        }
        if (i == rb.n) holds |= MG_OR_REBASES;
    }
    free(rb.r);
    free(orb.r);
    for (int i = 0; i < 5; i++)
        if (want & ~holds & (1u << i)) {
            snprintf(why, whysz, "%s", w[i]);
            break;
        }
    return holds;
}

unsigned mg_oracles(const uint8_t *buf, size_t fsize, unsigned want, char *why, size_t whysz) {
    return mg_oracles_raised(buf, fsize, buf, fsize, 0, want, why, whysz);
}

/* Deletes every LC_SEGMENT_SPLIT_INFO from the header and load commands at
 * `lc`, as a raise must, restated apart from the raise's own drop; returns
 * where the load commands end now. */
static size_t mg_expect_no_split_info(uint8_t *lc) {
    struct mach_header_64 *h = (struct mach_header_64 *)lc;
    size_t end = sizeof *h + h->sizeofcmds, at = sizeof *h;
    for (uint32_t i = 0, n = h->ncmds; i < n && end - at >= sizeof(struct load_command); i++) {
        uint32_t size = ((const struct load_command *)(lc + at))->cmdsize;
        if (size < sizeof(struct load_command) || size > end - at) break;
        if (((const struct load_command *)(lc + at))->cmd != LC_SEGMENT_SPLIT_INFO) {
            at += size;
            continue;
        }
        memmove(lc + at, lc + at + size, end - at - size);
        end -= size;
        h->ncmds--;
        h->sizeofcmds -= size;
    }
    return end;
}

/* Check 3 of a raise (see mg_verify). */
static int mg_verify_bytes(const uint8_t *buf, size_t fsize, const mg_snapshot *before,
                           uint64_t grow) {
    const uint8_t *old = before->old;
    size_t n = before->oldsize, had = sizeof(struct mach_header_64) +
                                      ((const struct mach_header_64 *)before->lcs)->sizeofcmds;
    uint32_t first = before->first, toff = 0, tsize = 0;
    int rc = -1, appended = fsize > n + grow, rebuilt = -1;
    uint8_t *want = (uint8_t *)malloc(had), *mask = (uint8_t *)calloc(n / 8 + 1, 1);
    uint8_t *trie = NULL, *seen = NULL;
    size_t lcend = 0;
    mi_image wim, oim, bim;
    struct mg_expect_ctx x = { first, (uint32_t)grow };
    struct mg_exempt_ctx e = { old, n, mask };
    if (want && mask) {
        lcend = mg_expect_no_split_info(memcpy(want, before->lcs, had));
        /* What an export trie patched in place becomes: a copy of it alone. */
        rebuilt = mg_trie_walk((uint8_t *)old, n, (uint32_t)grow, 0, 0, NULL, NULL, NULL, 0);
        if (rebuilt == 0 && mg_find_trie(old, n, &toff, &tsize) && toff && tsize &&
            (!(trie = (uint8_t *)malloc(tsize)) || !(seen = (uint8_t *)calloc(tsize, 1)) ||
             mg_trie_node(memcpy(trie, old + toff, tsize), tsize, 0, 0, (uint32_t)grow, 1, 0, NULL,
                          NULL, NULL, 0, seen) != 0))
            rebuilt = -1;
    }
    if (mg_has_cmd((uint8_t *)buf, fsize, LC_SEGMENT_SPLIT_INFO)) {
        fprintf(stderr, "ERROR: verify FAILED -- the raised image carries LC_SEGMENT_SPLIT_INFO, "
                        "whose offsets a raise leaves stale; refusing.\n");
        goto out;
    }
    if (lcend && (fsize < n + grow || (appended && rebuilt == 0) ||
                  memcmp(want, buf, sizeof(struct mach_header_64)) != 0)) {
        fprintf(stderr, "ERROR: verify FAILED -- the grown image's header, or its size (%zu bytes), "
                        "is not the original's with %llu more; refusing.\n", fsize,
                (unsigned long long)grow);
        goto out;
    }
    if (!lcend || rebuilt < 0 || mi_wrap(want, lcend, &wim) != 0 ||
        mi_wrap((uint8_t *)old, n, &oim) != 0 || mi_wrap((uint8_t *)buf, fsize, &bim) != 0) {
        fprintf(stderr, "ERROR: verify FAILED -- could not work out what the raise should make of "
                        "the image as it was (out of memory, or the image or its export trie does "
                        "not read); refusing.\n");
        goto out;
    }
    if (mg_verify_unwind(&oim, buf, (uint32_t)grow, mask) != 0 || mg_verify_uuid(&bim, &oim) != 0)
        goto out;
    mi_each_lc(&wim, mg_expect_cb, &x);
    ml_each_off(&wim, mg_expect_off, &x);
    if (appended) mg_expect_appended_trie(want, lcend, &oim, fsize, (uint32_t)grow);
    for (size_t i = sizeof(struct mach_header_64); i < lcend; i++) {
        if (want[i] == buf[i]) continue;
        fprintf(stderr, "ERROR: verify FAILED -- load-command byte %#zx holds %#x after the grow, "
                        "and must hold %#x; refusing.\n", i, buf[i], want[i]);
        goto out;
    }
    for (size_t i = lcend; i < first + grow; i++) {
        uint8_t w = i >= had && i < first ? old[i] : 0;
        if (buf[i] == w) continue;
        fprintf(stderr, "ERROR: verify FAILED -- header pad byte %#zx holds %#x after the grow, "
                        "and must hold %#x; refusing.\n", i, buf[i], w);
        goto out;
    }
    mi_each_lc(&oim, mg_exempt_cb, &e);
    if (rebuilt && !appended && mg_find_trie(old, n, &toff, &tsize)) mg_exempt(mask, n, toff, tsize);
    for (size_t i = 0; i < before->rb.s.n; i++) mg_exempt(mask, n, before->rb.v[i].at, 8);
    for (uint32_t i = 0; i < before->nrefs; i++) mg_exempt(mask, n, before->refs[i].off, 4);
    for (size_t i = first; i < n; i++) {
        uint8_t w = trie && i >= toff && i - toff < tsize ? trie[i - toff] : old[i];
        if (mg_exempted(mask, i) || buf[i + grow] == w) continue;
        if (w == old[i])
            fprintf(stderr, "ERROR: verify FAILED -- file offset %#llx holds %#x after the grow, "
                            "and must hold %#x, as file offset %#zx did before it; refusing.\n",
                    (unsigned long long)(i + grow), buf[i + grow], old[i], i);
        else
            fprintf(stderr, "ERROR: verify FAILED -- file offset %#llx holds %#x after the grow, "
                            "and must hold %#x, file offset %#zx's %#x raised; refusing.\n",
                    (unsigned long long)(i + grow), buf[i + grow], w, i, old[i]);
        goto out;
    }
    if (mg_verify_trie_exports(buf, fsize, old, n, grow) != 0) goto out;
    rc = 0;
out:
    free(want);
    free(mask);
    free(trie);
    free(seen);
    return rc;
}

int mg_verify(const uint8_t *buf, size_t fsize, const mg_snapshot *before) {
    uint64_t grow = (uint64_t)mg_first_sect_off(buf, fsize) - before->first;
    uint64_t delta = before->raise ? grow : 0;
    uint64_t *now = (uint64_t *)malloc(MG_SNAP_MAX * sizeof(uint64_t));
    if (!now) return -1;
    uint32_t n = 0;
    if (mg_collect(buf, fsize, now, NULL, MG_SNAP_MAX, &n) != 0) {
        fprintf(stderr, "ERROR: verify could not re-read the base-relative structures\n");
        free(now); return -1;
    }
    if (n != before->n) {
        fprintf(stderr, "ERROR: verify found %u watched entries, %u before -- "
                        "the grow added or dropped one\n", n, before->n);
        free(now); return -1;
    }
    for (uint32_t i = 0; i < n; i++) {
        uint64_t want = before->addr[i] == MG_UNMAPPED || before->kinds[i] == MG_K_ABS
                        ? before->addr[i] : before->addr[i] + delta;
        if (now[i] == want) continue;
        if (now[i] == MG_UNMAPPED || before->addr[i] == MG_UNMAPPED) {
            fprintf(stderr, "ERROR: verify FAILED -- entry %u is a file offset that "
                            "%s mapped before the grow and %s after; refusing.\n", i,
                    before->addr[i] == MG_UNMAPPED ? "no segment" : "a segment",
                    now[i] == MG_UNMAPPED ? "no segment" : "a segment");
            free(now); return -1;
        }
        int64_t moved = (int64_t)(now[i] - before->addr[i]);
        fprintf(stderr, "ERROR: verify FAILED -- entry %u resolved to "
                        "%#llx before the grow and %#llx after (moved %+lld bytes), and must "
                        "resolve to %#llx; refusing.\n",
                i, (unsigned long long)before->addr[i], (unsigned long long)now[i],
                (long long)moved, (unsigned long long)want);
        free(now); return -1;
    }
    free(now);

    mi_image im;
    if (mi_wrap((uint8_t *)buf, fsize, &im) != 0) return -1;
    struct mg_overlap_ctx oc = { &im, NULL, NULL };
    if (!mi_each_lc(&im, mg_overlap_outer_cb, &oc)) {
        fprintf(stderr, "ERROR: verify FAILED -- segments %.16s and %.16s overlap in "
                        "memory after the grow; refusing.\n", oc.a->segname, oc.hit->segname);
        return -1;
    }
    uint64_t base;
    if (mi_image_base(&im, &base) != 0) return -1;
    if (mg_verify_symbols(&im, fsize, before, base, delta) != 0) return -1;
    if (mg_verify_pointers(&im, buf, fsize, before, base, delta) != 0) return -1;
    if (mg_verify_refs(buf, fsize, before, base, grow, delta) != 0) return -1;
    if (!before->raise) return 0;
    if (mg_verify_bytes(buf, fsize, before, grow) != 0) return -1;
    char why[256];
    if ((mg_oracles_raised(buf, fsize, before->old, before->oldsize, grow, before->oracles, why,
                           sizeof why) & before->oracles) == before->oracles)
        return 0;
    fprintf(stderr, "ERROR: verify FAILED -- %s after the grow, which held before it; "
                    "refusing.\n", why);
    return -1;
}

int mg_uw_bump(uint8_t *p, uint32_t grow, int patch) {
    uint32_t v; memcpy(&v, p, sizeof v);
    if (v > 0xffffffffu - grow) return -1;      /* would overflow the 32-bit field */
    if (patch) { v += grow; memcpy(p, &v, sizeof v); }
    return 0;
}

struct mg_unwind_find_ctx {
    uint8_t *buf;
    size_t fsize;
    uint8_t *u;         /* result: section content, or NULL if not found */
    uint32_t usz;
    int zero_size;      /* matched a __unwind_info section, but its size is 0 */
    int overflow;       /* matched, but offset+size runs past fsize */
};

/* mg_unwind_walk's mi_each_lc callback: find the FIRST LC_SEGMENT_64 section
 * named "__unwind_info" and stop -- this is a find-first search, not an
 * iterate-everything walk, so it always returns 1 once it has visited a
 * segment with a matching-named section (whatever the outcome: found, zero
 * size, or overflow), matching the original loop's `&& !u` early exit. */
static int mg_unwind_find_cb(const struct load_command *lc, void *ctx_) {
    struct mg_unwind_find_ctx *ctx = (struct mg_unwind_find_ctx *)ctx_;
    if (lc->cmd != LC_SEGMENT_64) return 0;
    const struct segment_command_64 *seg = (const struct segment_command_64 *)lc;
    const struct section_64 *sect = (const struct section_64 *)(seg + 1);
    for (uint32_t j = 0; j < seg->nsects; j++) {
        if (strncmp(sect[j].sectname, "__unwind_info", sizeof sect[j].sectname)) continue;
        if (!sect[j].size) { ctx->zero_size = 1; return 1; }
        if (mg_outside(sect[j].offset, sect[j].size, ctx->fsize)) { ctx->overflow = 1; return 1; }
        ctx->u = ctx->buf + sect[j].offset; ctx->usz = (uint32_t)sect[j].size;
        return 1;
    }
    return 0;
}

int mg_unwind_walk(uint8_t *buf, size_t fsize, uint32_t grow, int patch,
                          uint64_t base, uint64_t *out, uint8_t *kinds,
                          uint32_t *n, uint32_t max) {
    mi_image im;
    if (mi_wrap(buf, fsize, &im) != 0) return -1;
    struct mg_unwind_find_ctx fctx = { buf, fsize, NULL, 0, 0, 0 };
    mi_each_lc(&im, mg_unwind_find_cb, &fctx);
    if (fctx.zero_size) return 0;
    if (fctx.overflow) return -1;
    uint8_t *u = fctx.u; uint32_t usz = fctx.usz;
    if (!u) return 0;                       /* no compact unwind: nothing to do */

#define UW_RD(off) ({ uint32_t _v; memcpy(&_v, u + (off), sizeof _v); _v; })
#define UW_VISIT(off, k) do {                                                  \
        if (out) {                                                             \
            if (*n >= max) return -1;                                          \
            if (kinds) kinds[*n] = (k);                                        \
            out[(*n)++] = base + UW_RD(off);                                   \
        } else if (mg_uw_bump(u + (off), grow, patch) != 0) return -1;          \
    } while (0)

    if (usz < 28) return -1;
    if (UW_RD(0) != 1) return -1;           /* unknown version -> refuse, do not guess */
    uint32_t peOff = UW_RD(12), peCnt = UW_RD(16);
    uint32_t idxOff = UW_RD(20), idxCnt = UW_RD(24);

    if (peCnt) {
        if ((uint64_t)peOff + 4ull * peCnt > usz) return -1;
        for (uint32_t k = 0; k < peCnt; k++) UW_VISIT(peOff + 4 * k, MG_K_ANY); /* GOT slot */
    }

    if (idxCnt < 1) return -1;
    if ((uint64_t)idxOff + 12ull * idxCnt > usz) return -1;
    /* The LAST first-level entry is the sentinel: its functionOffset marks the END
     * of the final function, not the start of one, so it is not required to appear
     * in LC_FUNCTION_STARTS. It still needs re-basing like the rest. (It happens to
     * coincide with a function start on Claude Code 2.1.263 -- 13/13 -- which is
     * exactly the sort of single-sample coincidence that makes a wrong rule look
     * right; a small dylib in change_dylib_test.sh disproved it.) */
    for (uint32_t k = 0; k < idxCnt; k++)
        UW_VISIT(idxOff + 12 * k, (k + 1 == idxCnt) ? MG_K_ANY : MG_K_FUNC);

    /* The last first-level entry is the sentinel: it has no page, and its lsda
     * offset marks the end of the previous entry's LSDA array. */
    for (uint32_t k = 0; k + 1 < idxCnt; k++) {
        uint32_t lo = UW_RD(idxOff + 12 * k + 8);
        uint32_t hi = UW_RD(idxOff + 12 * (k + 1) + 8);
        if (hi < lo || hi > usz) return -1;
        for (uint32_t e = lo; e + 8 <= hi; e += 8) {
            UW_VISIT(e, MG_K_FUNC);        /* functionOffset */
            UW_VISIT(e + 4, MG_K_ANY);     /* lsdaOffset -> __gcc_except_tab */
        }
    }

    for (uint32_t k = 0; k + 1 < idxCnt; k++) {
        uint32_t pg = UW_RD(idxOff + 12 * k + 4);
        if (!pg) continue;
        if ((uint64_t)pg + 8 > usz) return -1;
        uint32_t kind = UW_RD(pg);
        if (kind == 3) continue;            /* COMPRESSED: deltas, leave alone */
        if (kind != 2) return -1;           /* unknown page kind -> refuse */
        uint16_t epo, ec;
        memcpy(&epo, u + pg + 4, sizeof epo);
        memcpy(&ec,  u + pg + 6, sizeof ec);
        uint64_t first = (uint64_t)pg + epo;
        if (first + 8ull * ec > usz) return -1;
        for (uint32_t e = 0; e < ec; e++) UW_VISIT((uint32_t)(first + 8ull * e), MG_K_FUNC);
    }
#undef UW_VISIT
#undef UW_RD
    return 0;
}

struct mg_dice_ctx {
    uint8_t *buf;
    uint32_t grow;
    int patch;
    uint64_t base;
    uint64_t *out;
    uint8_t *kinds;
    uint32_t *n;
    uint32_t max;
    size_t fsize;
    int error;
};

/* mg_dice_walk's mi_each_lc callback: LC_DATA_IN_CODE is a find-first search
 * (there is at most one), so the callback does the ENTIRE original body --
 * validate, then either collect (out != NULL) or bump (patch) every entry --
 * and always returns 1 to stop once it has visited that command, success or
 * failure alike; ctx->error carries which. */
static int mg_dice_cb(const struct load_command *lc, void *ctx_) {
    struct mg_dice_ctx *ctx = (struct mg_dice_ctx *)ctx_;
    if (lc->cmd != LC_DATA_IN_CODE) return 0;
    const struct linkedit_data_command *d = (const struct linkedit_data_command *)lc;
    if (!d->datasize) return 1;
    if ((uint64_t)d->dataoff + d->datasize > ctx->fsize) { ctx->error = 1; return 1; }
    if (d->datasize % 8) { ctx->error = 1; return 1; }          /* not a whole number of entries */
    uint8_t *e = ctx->buf + d->dataoff;
    for (uint32_t k = 0; k < d->datasize; k += 8) {
        if (ctx->out) {
            if (*ctx->n >= ctx->max) { ctx->error = 1; return 1; }
            uint32_t v; memcpy(&v, e + k, sizeof v);
            if (ctx->kinds) ctx->kinds[*ctx->n] = MG_K_ANY;   /* jump tables sit mid-function */
            ctx->out[(*ctx->n)++] = ctx->base + v;
        } else if (mg_uw_bump(e + k, ctx->grow, ctx->patch) != 0) {
            ctx->error = 1; return 1;
        }
    }
    return 1;
}

int mg_dice_walk(uint8_t *buf, size_t fsize, uint32_t grow, int patch,
                        uint64_t base, uint64_t *out, uint8_t *kinds,
                        uint32_t *n, uint32_t max) {
    mi_image im;
    if (mi_wrap(buf, fsize, &im) != 0) return -1;
    struct mg_dice_ctx ctx = { buf, grow, patch, base, out, kinds, n, max, fsize, 0 };
    mi_each_lc(&im, mg_dice_cb, &ctx);
    return ctx.error ? -1 : 0;
}

int mg_trie_node(uint8_t *trie, uint32_t size, uint32_t off, int depth,
                        uint32_t grow, int patch, uint64_t base,
                        uint64_t *out, uint8_t *kinds, uint32_t *n, uint32_t max,
                        uint8_t *seen) {
    if (depth > MT_TRIE_MAX_DEPTH || off >= size) return -1;
    if (seen[off]) return 0;
    seen[off] = 1;
    uint8_t *p = trie + off, *end = trie + size;
    uint64_t term; int k = mu_decode(p, end, &term);
    if (k == 0) return -1;
    p += k;
    if (term) {
        if (term > (uint64_t)(end - p)) return -1;
        uint8_t *tend = p + term;
        uint64_t flags; k = mu_decode(p, end, &flags);
        if (k == 0) return -1;
        p += k;
        if (!(flags & MG_EXPORT_REEXPORT)) {          /* re-exports carry no address */
            int absolute = (flags & MG_EXPORT_KIND_MASK) == MG_EXPORT_KIND_ABSOLUTE;
            int rounds = (flags & MG_EXPORT_STUB_AND_RESOLVER) ? 2 : 1;
            for (int r = 0; r < rounds; r++) {
                uint64_t a; int w = mu_decode(p, end, &a);
                if (w == 0) return -1;
                if (a != 0) {
                    if (out) {
                        if (*n >= max) return -1;
                        if (kinds) kinds[*n] = absolute ? MG_K_ABS : MG_K_ANY;
                        out[(*n)++] = absolute ? a : base + a;
                    } else if (!absolute) {
                        if (mu_minlen(a + grow) > w) return 1;   /* would widen */
                        if (patch && !mu_encode_fixed(p, a + grow, w)) return 1;
                    }
                }
                p += w;
            }
        }
        p = tend;
    }
    if (p >= end) return -1;
    uint8_t nch = *p++;
    for (uint8_t i = 0; i < nch; i++) {
        while (p < end && *p) p++;
        if (p >= end) return -1;
        p++;
        uint64_t coff; k = mu_decode(p, end, &coff);
        if (k == 0) return -1;
        p += k;
        int r = mg_trie_node(trie, size, (uint32_t)coff, depth + 1, grow, patch,
                             base, out, kinds, n, max, seen);
        if (r != 0) return r;
    }
    return 0;
}

/* Was left as a hand-rolled walk on the grounds that every call site already
 * held a validated buffer -- a code-review round found that reasoning
 * incomplete: this symbol is EXPORTED from grow.h, strides lc->cmdsize from
 * h->ncmds with NO bounds check of its own, and was therefore safe only by
 * coincidence -- exactly the "safe by coincidence" hazard src/image.h's own
 * header comment names as this module's reason to exist. Every one of the
 * five call sites (grow.c's own mg_find_trie below, mg_grow_header's
 * pre-realloc audit and post-realloc widen-append path, and
 * tests/grow_test.c's two) already had `fsize`/`final_size` in scope one
 * line away, so the fix costs one parameter, not a redesign. */
struct mg_trie_lc_ctx { const uint8_t *buf; long lc_off; uint32_t cmd; int found; };
static int mg_trie_lc_cb(const struct load_command *lc, void *ctx_) {
    struct mg_trie_lc_ctx *ctx = (struct mg_trie_lc_ctx *)ctx_;
    if (lc->cmd == LC_DYLD_INFO || lc->cmd == LC_DYLD_INFO_ONLY ||
        lc->cmd == LC_DYLD_EXPORTS_TRIE) {
        ctx->lc_off = (const uint8_t *)lc - ctx->buf;
        ctx->cmd = lc->cmd;
        ctx->found = 1;
        return 1;
    }
    return 0;
}

int mg_find_trie_lc(const uint8_t *buf, size_t fsize, long *lc_off, uint32_t *cmd) {
    mi_image im;
    if (mi_wrap((uint8_t *)buf, fsize, &im) != 0) return 0;
    struct mg_trie_lc_ctx ctx = { buf, 0, 0, 0 };
    mi_each_lc(&im, mg_trie_lc_cb, &ctx);
    if (!ctx.found) return 0;
    *lc_off = ctx.lc_off; *cmd = ctx.cmd;
    return 1;
}

int mg_find_trie(const uint8_t *buf, size_t fsize, uint32_t *off, uint32_t *size) {
    long lc_off; uint32_t cmd;
    if (!mg_find_trie_lc(buf, fsize, &lc_off, &cmd)) return 0;
    if (cmd == LC_DYLD_INFO || cmd == LC_DYLD_INFO_ONLY) {
        const struct dyld_info_command *d = (const struct dyld_info_command *)(buf + lc_off);
        *off = d->export_off; *size = d->export_size;
    } else {
        const struct linkedit_data_command *d =
            (const struct linkedit_data_command *)(buf + lc_off);
        *off = d->dataoff; *size = d->datasize;
    }
    return 1;
}

int mg_trie_walk(uint8_t *buf, size_t fsize, uint32_t grow, int patch,
                        uint64_t base, uint64_t *out, uint8_t *kinds,
                        uint32_t *n, uint32_t max) {
    uint32_t off, size;
    if (!mg_find_trie(buf, fsize, &off, &size)) return 0;
    if (!off || !size) return 0;
    if ((uint64_t)off + size > fsize) return -1;
    uint8_t *seen = (uint8_t *)calloc(size, 1);
    if (!seen) return -1;
    int r = mg_trie_node(buf + off, size, 0, 0, grow, patch, base, out, kinds, n, max, seen);
    free(seen);
    return r;
}

/* mg_classify's LC_DYLD_CHAINED_FIXUPS reason, shared with mg_raise_ok_cb
 * below: growing an image, whether by lowering its base (an executable) or
 * raising its content (a dylib or bundle) while leaving the base where it
 * is, moves the addresses chained pointers encode -- and this tool does not
 * know how to walk and patch that format, either way. Same refusal, same
 * remedy, either route. */
static const char mg_chained_fixups_why[] =
    "LC_DYLD_CHAINED_FIXUPS: chained pointers encode offsets from the "
    "image base, which growing moves; convert them first (`fixups set "
    "classic` in an edit script)";

/* The refusal every "why" load command prints below, whichever of the two
 * callers below hands it a reason. */
static void mg_why_refused(const char *why) {
    fprintf(stderr, "ERROR: %s. Refusing to grow. Reclaim header bytes "
                    "instead by deleting load commands (uuid, codesig).\n", why);
}

/* mg_classify's mi_each_lc callback: classify one load command (and, for
 * LC_SEGMENT_64, every one of its sections), refusing to stop the walk the
 * instant something unclassified turns up. Every `return -1` here is exactly
 * the hand-rolled loop's early `return -1` -- "unknown means unsafe", never
 * widened to keep going. */
static int mg_classify_cb(const struct load_command *lc, void *ctx_) {
    const char *why = NULL;
    switch (lc->cmd) {
        /* Handled by a re-baser above. */
        case LC_FUNCTION_STARTS: case LC_DATA_IN_CODE:
        case LC_DYLD_INFO: case LC_DYLD_INFO_ONLY: case LC_DYLD_EXPORTS_TRIE:
        case LC_SEGMENT_64:
            break;

        /* Inert under a base move: absolute addresses (which do not change),
         * file offsets (shifted by the walk), indices, strings, or build metadata.
         *
         * The seven case labels below this comment (LC_SYMTAB through
         * LC_ENCRYPTION_INFO_64) are generated from src/linkedit.h's
         * ML_PLAIN_OFFSET_LCS, not hand-typed here -- see that macro's own
         * comment for what this couples (this accept decision and
         * ml_bump_lc's matching case cannot disagree for this group; a
         * load command cannot be added here without also being added
         * there, checked at link time) and what it deliberately does not
         * (a load command needing content re-basing on top of its file
         * offset, or one ml_bump_lc has never been taught at all). */
#define GROW_PLAIN_OFFSET_CASE(cmd) case cmd:
        ML_PLAIN_OFFSET_LCS(GROW_PLAIN_OFFSET_CASE)
#undef GROW_PLAIN_OFFSET_CASE
        case LC_UUID:
        case LC_LOAD_DYLIB: case LC_ID_DYLIB: case LC_LOAD_WEAK_DYLIB:
        case LC_REEXPORT_DYLIB: case LC_LAZY_LOAD_DYLIB: case LC_PREBOUND_DYLIB:
        case LC_LOAD_UPWARD_DYLIB:
        case LC_LOAD_DYLINKER: case LC_ID_DYLINKER: case LC_DYLD_ENVIRONMENT:
        case LC_RPATH: case LC_MAIN: case LC_UNIXTHREAD: case LC_THREAD:
        case LC_VERSION_MIN_MACOSX: case LC_VERSION_MIN_IPHONEOS:
        case LC_SOURCE_VERSION: case LC_BUILD_VERSION: case LC_LINKER_OPTION:
        case LC_SUB_FRAMEWORK: case LC_SUB_UMBRELLA:
        case LC_SUB_CLIENT: case LC_SUB_LIBRARY:
        case LC_PREBIND_CKSUM: case LC_ROUTINES_64:
            break;

        /* Known to carry base-relative payloads we do NOT re-base. */
        case LC_SEGMENT_SPLIT_INFO:
            if (*(const int *)ctx_) break;       /* a raise drops it */
            why = "LC_SEGMENT_SPLIT_INFO carries base-relative offsets that are not re-based";
            break;
        case LC_LINKER_OPTIMIZATION_HINT:
            why = "LC_LINKER_OPTIMIZATION_HINT carries base-relative ULEB offsets that are "
                  "not re-based";
            break;
        case LC_DYLD_CHAINED_FIXUPS:
            why = mg_chained_fixups_why;
            break;
        /* LC_NOTE (note_command: a uint64_t offset/size pair, per publicly
         * documented ld64/dyld source) and LC_ATOM_INFO (reported elsewhere
         * as a plain linkedit_data_command) each carry a real file offset
         * that src/linkedit.h's table does NOT bump -- neither struct's
         * exact layout could be verified against any header available
         * while that module was written (both postdate the 10.9 SDK and
         * the modern host SDK on hand). Refuse rather than guess a shape
         * and silently leave that file offset `grow` bytes low -- the tool
         * would otherwise report success on a binary that will not load.
         * See src/linkedit.h's own top comment for the fuller note. */
        case LC_NOTE:
            why = "LC_NOTE carries a file offset (note_command.offset) this tool does not "
                  "verify or re-base";
            break;
        case LC_ATOM_INFO:
            why = "LC_ATOM_INFO carries a file offset (dataoff) this tool does not verify "
                  "or re-base";
            break;
        default:
            fprintf(stderr, "ERROR: load command %#x is not classified, so it cannot be "
                            "shown safe to grow past. Unknown means unsafe: it may hold "
                            "offsets from the image base, as LC_DATA_IN_CODE does. Refusing.\n",
                    lc->cmd);
            return -1;
        }
        if (why) {
            mg_why_refused(why);
            return -1;
        }

        if (lc->cmd == LC_SEGMENT_64) {
            const struct segment_command_64 *seg = (const struct segment_command_64 *)lc;
            const struct section_64 *sect = (const struct section_64 *)(seg + 1);
            for (uint32_t j = 0; j < seg->nsects; j++) {
                uint32_t type = sect[j].flags & SECTION_TYPE;
                if (type > S_INIT_FUNC_OFFSETS) {
                    fprintf(stderr, "ERROR: %.16s,%.16s has section type %#x, which is not "
                                    "classified; it may hold offsets from the image base. "
                                    "Refusing.\n", sect[j].segname, sect[j].sectname, type);
                    return -1;
                }
            }
        }
    return 0;
}

int mg_classify(const uint8_t *buf, size_t fsize, int raise) {
    mi_image im;
    /* Same reasoning as mg_first_sect_off's identical cast above: mi_wrap's
     * signature is non-const only because some OTHER caller needs a
     * writable view; mg_classify_cb only reads through `lc`, never writes,
     * so casting away const here does not let this function itself violate
     * its own `const uint8_t *buf` promise to callers. */
    if (mi_wrap((uint8_t *)buf, fsize, &im) != 0) {
        fprintf(stderr, "ERROR: image fails validation (bad magic, or load commands "
                        "that don't fit or are shorter than their kinds); refusing to "
                        "classify\n");
        return -1;
    }
    return mi_each_lc(&im, mg_classify_cb, &raise) ? 0 : -1;
}

int mg_addr_known(const uint64_t *sorted, int n, uint64_t a) {
    int lo = 0, hi = n - 1;
    while (lo <= hi) {
        int mid = lo + (hi - lo) / 2;
        if (sorted[mid] == a) return 1;
        if (sorted[mid] < a) lo = mid + 1; else hi = mid - 1;
    }
    return 0;
}

struct mg_plausible_find_ctx {
    uint32_t fsoff, fssize;
};

/* mg_plausible's mi_each_lc callback: capture the LAST LC_FUNCTION_STARTS
 * seen (matching the original loop, which had no `break` and so kept
 * overwriting fsoff/fssize on every match -- a well-formed image has at
 * most one, so this only matters for a malformed one, and is preserved
 * exactly rather than "fixed" into a first-match). Never stops early: every
 * command must be visited, same as the original unconditional loop. */
static int mg_plausible_find_cb(const struct load_command *lc, void *ctx_) {
    struct mg_plausible_find_ctx *ctx = (struct mg_plausible_find_ctx *)ctx_;
    if (lc->cmd == LC_FUNCTION_STARTS) {
        const struct linkedit_data_command *d = (const struct linkedit_data_command *)lc;
        ctx->fsoff = d->dataoff; ctx->fssize = d->datasize;
    }
    return 0;
}

int mg_plausible(const uint8_t *buf, size_t fsize) {
    mi_image im;
    if (mi_wrap((uint8_t *)buf, fsize, &im) != 0) {
        fprintf(stderr, "ERROR: implausible -- not a 64-bit Mach-O with a load-command "
                        "chain this can walk\n");
        return -1;
    }
    /* image base: the first segment mapping the header (fileoff 0 with
     * content). Via mi_image_base so a base of 0 -- every dylib -- is a
     * legitimate answer rather than the "not found" sentinel. Reading it as
     * the sentinel is what made this gate bail at its precondition on every
     * dylib on the machine, so the LC_FUNCTION_STARTS heuristic below never
     * ran and `verify` printed a verdict it had not reached.
     *
     * This path says so on stderr because the caller that matters prints
     * "FAILED (see above)" (cli/drydock-macho-rewrite.c's cmd_verify) and a silent -1 here
     * is what made that line contentless -- the exact fingerprint this bug
     * was finally identified by. The refusal is correct and now rare; it
     * should still be legible when it happens.
     *
     * That now holds for EVERY refusal this function can return: each -1
     * below is preceded by its own stderr line naming the fact that caused
     * it. Adding a refusal path here without one reintroduces the
     * contentless "FAILED (see above)". */
    uint64_t base;
    if (mi_image_base(&im, &base) != 0) {
        fprintf(stderr, "ERROR: implausible -- no segment maps the header, so there "
                        "is no image base to resolve base-relative entries against\n");
        return -1;
    }

    struct mg_plausible_find_ctx fctx = { 0, 0 };
    mi_each_lc(&im, mg_plausible_find_cb, &fctx);
    uint32_t fsoff = fctx.fsoff, fssize = fctx.fssize;
    if (!fsoff || !fssize) return 0;                 /* nothing to check against */
    if ((uint64_t)fsoff + fssize > fsize) {
        fprintf(stderr, "ERROR: implausible -- LC_FUNCTION_STARTS claims %u bytes at "
                        "offset %u, which runs past the end of the %llu-byte file\n",
                fssize, fsoff, (unsigned long long)fsize);
        return -1;
    }

    uint64_t *starts = (uint64_t *)malloc((size_t)fssize * sizeof(uint64_t));
    uint64_t *addr   = (uint64_t *)malloc(MG_SNAP_MAX * sizeof(uint64_t));
    uint8_t  *kinds  = (uint8_t  *)malloc(MG_SNAP_MAX);
    if (!starts || !addr || !kinds) {
        fprintf(stderr, "ERROR: cannot check plausibility -- out of memory\n");
        free(starts); free(addr); free(kinds); return -1;
    }

    /* Three unrelated outcomes, three answers. `ns <= 0 || mg_collect(...)`
     * used to fold all of them into one silent -1, and the one that is not a
     * refusal at all was the one that bit: a dylib with NO CODE, whose
     * function-starts list is therefore empty. The trigger is __text size 0
     * -- then LC_FUNCTION_STARTS is datasize=8, all eight bytes zero, which
     * decodes to ns == 0. It was refused contentlessly through `verify`, and
     * through the rewrite path with a message about "offsets that name no
     * known function" when the image has no function starts to name anything.
     *
     * On the provenance of the instance that found this, because the first
     * two tries got it wrong: it was /usr/lib/swift/libswiftObjectiveC.dylib,
     * which is NOT stock 10.9 (Swift postdates 10.9 by a year) and is NOT
     * shipped by Mavergreen swift-runtime either (that package's BOM
     * carries only libswiftCore and libswiftSwiftOnoneSupport). No receipt
     * owns it; it is an unreceipted development leftover. See
     * tests/mkimplausible.c for what a sweep of this host actually shows.
     *
     * mg_funcstarts_decode's contract (above): -1 ONLY when mu_decode fails,
     * i.e. a malformed ULEB. Any n >= 0 means the blob decoded. */
    int ns = mg_funcstarts_decode(buf + fsoff, fssize, base, starts, (int)fssize);
    uint32_t n = 0;
    int rc = 0;
    if (ns < 0) {
        /* the blob would not decode: a ULEB128 entry runs off its end. */
        fprintf(stderr, "ERROR: implausible -- the %u-byte LC_FUNCTION_STARTS blob at "
                        "offset %u does not decode: a ULEB128 entry runs off its end\n",
                fssize, fsoff);
        rc = -1;
    } else if (ns == 0) {
        /* The blob decoded and declares no function starts -- the terminator
         * is the first thing in it. That is the same fact about the image as
         * having no LC_FUNCTION_STARTS at all, which the `!fsoff || !fssize`
         * line above answers with "nothing to check against". Same
         * fact, same answer: accept. rc stays 0 and the loop is skipped. */
    } else if (mg_collect(buf, fsize, addr, kinds, MG_SNAP_MAX, &n) != 0) {
        /* collection itself failed -- a malformed or overflowing structure
         * among the base-relative entries, or more of them than MG_SNAP_MAX.
         * Nothing was compared, so this is not a verdict about the offsets. */
        fprintf(stderr, "ERROR: implausible -- the base-relative entries (initializers, "
                        "export-trie, data-in-code and unwind starts) could not be "
                        "collected, so nothing could be checked against "
                        "LC_FUNCTION_STARTS\n");
        rc = -1;
    } else {
        for (uint32_t i = 0; i < n && rc == 0; i++) {
            if (kinds[i] != MG_K_FUNC) continue;      /* only these name functions */
            if (mg_addr_known(starts, ns, addr[i])) continue;
            fprintf(stderr, "ERROR: implausible -- a base-relative entry names %#llx, "
                            "which is not one of the %d addresses in LC_FUNCTION_STARTS. "
                            "Initializers and unwind entries must land on a function start; "
                            "this is what an un-re-based offset looks like.\n",
                    (unsigned long long)addr[i], ns);
            rc = -1;
        }
    }
    free(starts); free(addr); free(kinds);
    return rc;
}

struct mg_fs_find_ctx { uint32_t dataoff, datasize; };

/* mg_grow_header's mi_each_lc callback: find the FIRST LC_FUNCTION_STARTS and
 * stop (`break` in the original loop -- first match wins, unlike
 * mg_plausible's deliberately-preserved last-match-wins). */
static int mg_fs_find_cb(const struct load_command *lc, void *ctx_) {
    struct mg_fs_find_ctx *ctx = (struct mg_fs_find_ctx *)ctx_;
    if (lc->cmd != LC_FUNCTION_STARTS) return 0;
    const struct linkedit_data_command *ld = (const struct linkedit_data_command *)lc;
    ctx->dataoff = ld->dataoff; ctx->datasize = ld->datasize;
    return 1;
}

struct mg_patch_ctx {
    uint32_t insert;
    uint32_t grow;
};

/* mg_grow_header's mi_each_lc callback for the segment geometry: __PAGEZERO
 * donates `grow` bytes of vm, the header-bearing segment takes them, and a
 * later segment's file content moves. Every other file offset a grow moves is
 * mg_each_fileoff's, so mg_collect watches it. Edits never lc->cmd,
 * lc->cmdsize or hdr->ncmds, per mi_each_lc's mutation contract. */
static int mg_patch_cb(const struct load_command *lc_in, void *ctx_) {
    struct mg_patch_ctx *ctx = (struct mg_patch_ctx *)ctx_;
    if (lc_in->cmd != LC_SEGMENT_64) return 0;
    struct segment_command_64 *seg = (struct segment_command_64 *)lc_in;
    /* Identify segments by criteria, not by a saved pointer: the earlier
     * realloc may have moved the buffer, invalidating any pointer found
     * during validation. The header-bearing segment is the one mapped
     * at file offset 0 with content (i.e. __TEXT, not __PAGEZERO). */
    if (strcmp(seg->segname, "__PAGEZERO") == 0) {
        seg->vmsize -= ctx->grow;            /* donate space below __TEXT */
    } else if (seg->fileoff == 0 && seg->filesize > 0) {
        seg->vmaddr  -= ctx->grow;           /* lower the image base */
        seg->vmsize  += ctx->grow;
        seg->filesize += ctx->grow;          /* fileoff stays 0 */
    } else if (seg->fileoff >= ctx->insert) {
        seg->fileoff += ctx->grow;           /* later segment: file moves, vm fixed */
    }
    return 0;
}

void mg_raised_uuid(const uint8_t old[16], uint64_t grow, uint8_t out[16]) {
    uint8_t in[24], digest[CC_SHA256_DIGEST_LENGTH];
    memcpy(in, old, 16);
    for (int i = 0; i < 8; i++) in[16 + i] = (uint8_t)(grow >> (8 * i));
    CC_SHA256(in, (CC_LONG)sizeof in, digest);
    memcpy(out, digest, 16);
    muu_rfc4122_v4(out);
}

/* mg_grow_header's mi_each_lc callback for a raise's geometry: every segment
 * but the one that maps the header moves up `grow` in memory, and in the
 * file when its data lies past the insert; the header's segment grows by
 * `grow`; every section's address, and LC_ROUTINES_64's initializer, moves
 * up `grow`; LC_UUID is replaced (mg_raised_uuid). */
static int mg_raise_cb(const struct load_command *lc_in, void *ctx_) {
    struct mg_patch_ctx *ctx = (struct mg_patch_ctx *)ctx_;
    if (lc_in->cmd == LC_UUID) {
        struct uuid_command *u = (struct uuid_command *)lc_in;
        mg_raised_uuid(u->uuid, ctx->grow, u->uuid);
        return 0;
    }
    if (lc_in->cmd == LC_ROUTINES_64) {
        ((struct routines_command_64 *)lc_in)->init_address += ctx->grow;
        return 0;
    }
    if (lc_in->cmd != LC_SEGMENT_64) return 0;
    struct segment_command_64 *seg = (struct segment_command_64 *)lc_in;
    struct section_64 *s = (struct section_64 *)(seg + 1);
    if (seg->fileoff == 0 && seg->filesize > 0) {
        seg->vmsize += ctx->grow;
        seg->filesize += ctx->grow;
    } else {
        seg->vmaddr += ctx->grow;
        if (seg->fileoff >= ctx->insert) seg->fileoff += ctx->grow;
    }
    for (uint32_t j = 0; j < seg->nsects; j++) s[j].addr += ctx->grow;
    return 0;
}

/* mg_each_fileoff's visitor for the grow: move each file offset at or past
 * `insert` by `grow`, refusing rather than wrapping. entryoff is the one
 * 64-bit field, checked at its own width rather than truncated to ml_bump's. */
static int mg_bump_cb(void *field, int width, uint64_t span, int flags, void *ctx_) {
    struct mg_patch_ctx *ctx = (struct mg_patch_ctx *)ctx_;
    (void)span; (void)flags;
    if (width == 4) return ml_bump((uint32_t *)field, ctx->insert, ctx->grow) != 0;
    uint64_t *v = (uint64_t *)field;
    if (*v < (uint64_t)ctx->insert) return 0;
    if (*v > UINT64_MAX - (uint64_t)ctx->grow) {
        fprintf(stderr, "ERROR: LC_MAIN's entryoff (%#llx) would overflow "
                        "a 64-bit field after growing by %#x; refusing rather "
                        "than wrap\n", (unsigned long long)*v, ctx->grow);
        return 1;
    }
    *v += ctx->grow;
    return 0;
}

/* mg_header_refs_ok's mhr_scan callback: stop at the first reference whose
 * disp32 cannot take the grow off without passing INT32_MIN. */
struct mg_reach_ctx { const uint8_t *buf; uint32_t grow; int hit; mhr_cand far; int32_t disp; };
static int mg_out_of_reach(const mhr_cand *c, void *ctx_) {
    struct mg_reach_ctx *x = (struct mg_reach_ctx *)ctx_;
    int32_t disp;
    memcpy(&disp, x->buf + c->off, sizeof disp);
    if ((int64_t)disp - (int64_t)x->grow >= INT32_MIN) return 0;
    x->hit = 1;
    x->far = *c;
    x->disp = disp;
    return 1;
}

/* 0 if every candidate mhr_scan finds for the image's base is an
 * instruction mhr_confirm vouches for, which the grow then repairs by taking
 * `grow` off its disp32; otherwise -1, having said why. */
static int mg_header_refs_ok(const uint8_t *buf, size_t fsize, uint32_t grow) {
    mhr_cand bad = { 0, 0, 0 };
    int r = mhr_confirm(buf, fsize, &bad);
    if (r == MHR_CONFIRMED) {
        struct mg_reach_ctx x = { buf, grow, 0, { 0, 0, 0 }, 0 };
        mhr_scan(buf, fsize, mg_base_of((uint8_t *)buf, fsize), mg_out_of_reach, &x);
        if (!x.hit) return 0;
        fprintf(stderr, "ERROR: the code at %#llx addresses the image's own header with a "
                        "disp32 of %d, and a grow of %u would take it past INT32_MIN; "
                        "refusing to grow\n", (unsigned long long)x.far.addr, x.disp, grow);
        return -1;
    }
    if (r == MHR_UNSCANNABLE)
        fprintf(stderr, "ERROR: an instruction section lies past the end of the image, so "
                        "it cannot be searched for code that addresses the image's own "
                        "header; refusing to grow\n");
    else if (r == MHR_NO_STARTS)
        fprintf(stderr, "ERROR: the bytes at %#llx may be code that addresses the image's "
                        "own header, and with no LC_FUNCTION_STARTS there is no function to "
                        "decode them from; refusing to grow rather than leave them pointing "
                        "past it\n", (unsigned long long)bad.addr);
    else if (r == MHR_UNCONFIRMED)
        fprintf(stderr, "ERROR: the bytes at %#llx may be code that addresses the image's "
                        "own header, and decoding their function does not confirm it; "
                        "refusing to grow rather than patch them or leave them pointing "
                        "past it\n", (unsigned long long)bad.addr);
    else
        fprintf(stderr, "ERROR: could not search the image for code that addresses its own "
                        "header; refusing to grow\n");
    return -1;
}

/* mg_inside_refs_ok's verdict callback: stops at the first candidate
 * decoding does not refute -- confirmed, not reached, or no starts. */
struct mg_inside_ctx { int hit; mhr_cand c; };
static int mg_inside_cb(const mhr_cand *c, int verdict, void *ctx_) {
    struct mg_inside_ctx *x = (struct mg_inside_ctx *)ctx_;
    if (verdict == MHR_REFUTED) return 0;
    x->hit = 1;
    x->c = *c;
    return 1;
}

/* 0 unless code names a byte strictly between the header at `base` and its
 * first content at base + `first`, which a grow moves apart; then -1,
 * having said so. */
static int mg_inside_refs_ok(const uint8_t *buf, size_t fsize, uint64_t base, uint32_t first) {
    struct mg_inside_ctx x = { 0, { 0, 0, 0, 0 } };
    int r = mhr_confirm_each(buf, fsize, base + 1, base + first - 1, mg_inside_cb, &x);
    if (r == MHR_CONFIRMED && !x.hit) return 0;
    if (x.hit)
        fprintf(stderr, "ERROR: the code at %#llx names %#llx, between the header at %#llx and "
                        "its first content at %#llx, which a grow moves apart; refusing to grow\n",
                (unsigned long long)x.c.addr, (unsigned long long)x.c.target,
                (unsigned long long)base, (unsigned long long)(base + first));
    else
        fprintf(stderr, "ERROR: could not search the image for code that names the inside of "
                        "its header; refusing to grow\n");
    return -1;
}

/* 0 unless an export, other than an absolute one, names a byte strictly
 * between the header at `base` and its first content at base + `first`;
 * then -1, having said so. */
static int mg_exports_ok(uint8_t *buf, size_t fsize, uint64_t base, uint32_t first) {
    uint64_t *a = (uint64_t *)malloc(MG_SNAP_MAX * sizeof *a);
    uint8_t *k = (uint8_t *)malloc(MG_SNAP_MAX);
    uint32_t n = 0;
    int rc = -1;
    if (!a || !k || mg_trie_walk(buf, fsize, 0, 0, base, a, k, &n, MG_SNAP_MAX) != 0) {
        fprintf(stderr, "ERROR: could not read the export trie's addresses; refusing to grow\n");
        n = 0;
    } else {
        rc = 0;
    }
    for (uint32_t i = 0; i < n; i++) {
        if (k[i] == MG_K_ABS || a[i] - base >= first) continue;
        fprintf(stderr, "ERROR: an export names %#llx, between the header at %#llx and its first "
                        "content at %#llx, which a grow moves apart; refusing to grow\n",
                (unsigned long long)a[i], (unsigned long long)base,
                (unsigned long long)(base + first));
        rc = -1;
        break;
    }
    free(a);
    free(k);
    return rc;
}

/* The symbols a grow moves (mg_sym_address). With `patch`, on a lowering,
 * one whose value is `base` loses `grow`, following the header down; on a
 * raise, one that names content, at base + `first` or past it, gains
 * `grow`, following the content up. Without `patch`, this checks that the
 * symbol table lies within the image, and says so on stderr when it does
 * not; on a raise, it refuses a stab of a type it does not know. Either way,
 * one that names a byte strictly between the header and its first content,
 * at base + `first`, is refused, saying so. Returns 0, or -1. */
struct mg_hsym_ctx {
    uint8_t *buf;
    size_t fsize;
    uint64_t base, first;
    uint32_t grow;
    int raise, patch, bad, n;
};

static int mg_hsym_cb(const struct load_command *lc, void *ctx_) {
    struct mg_hsym_ctx *c = (struct mg_hsym_ctx *)ctx_;
    if (lc->cmd != LC_SYMTAB) return 0;
    if (++c->n > 1) {
        fprintf(stderr, "ERROR: the image has more than one LC_SYMTAB; refusing to grow\n");
        c->bad = 1;
        return 1;
    }
    const struct symtab_command *st = (const struct symtab_command *)lc;
    if ((uint64_t)st->symoff + (uint64_t)st->nsyms * sizeof(struct nlist_64) > c->fsize) {
        fprintf(stderr, "ERROR: LC_SYMTAB's symbol table (offset %u, %u entries) does not fit "
                        "within the %zu-byte image; refusing to grow\n",
                st->symoff, st->nsyms, c->fsize);
        c->bad = 1;
        return 1;
    }
    struct nlist_64 *nl = (struct nlist_64 *)(c->buf + st->symoff);
    for (uint32_t i = 0; i < st->nsyms; i++) {
        const char *name;
        int addr = mg_sym_address(c->buf, c->fsize, st, &nl[i], c->raise);
        if (addr < 0) {
            int len = mg_sym_name(c->buf, c->fsize, st, &nl[i], &name);
            fprintf(stderr, "ERROR: symbol %u, \"%.*s\", is a stab of type %#x, which a raise "
                            "does not know how to move; refusing to grow\n", i, len, name,
                    nl[i].n_type);
            c->bad = 1;
            return 1;
        }
        if (!addr) continue;
        uint64_t v = nl[i].n_value;
        if (v > c->base && v - c->base < c->first) {
            int len = mg_sym_name(c->buf, c->fsize, st, &nl[i], &name);
            fprintf(stderr, "ERROR: symbol %u, \"%.*s\", names %#llx, between the header at %#llx "
                            "and its first content at %#llx, which a grow moves apart; refusing "
                            "to grow\n", i, len, name, (unsigned long long)v,
                    (unsigned long long)c->base, (unsigned long long)(c->base + c->first));
            c->bad = 1;
            return 1;
        }
        if (c->patch && !c->raise && v == c->base) nl[i].n_value -= c->grow;
        if (c->patch && c->raise && v > c->base && v - c->base >= c->first)
            nl[i].n_value += c->grow;
    }
    return 0;
}

static int mg_move_symbols(uint8_t *buf, size_t fsize, uint64_t base, uint64_t first,
                           uint32_t grow, int raise, int patch) {
    mi_image im;
    if (mi_wrap(buf, fsize, &im) != 0) return -1;
    struct mg_hsym_ctx c = { buf, fsize, base, first, grow, raise, patch, 0, 0 };
    mi_each_lc(&im, mg_hsym_cb, &c);
    return c.bad ? -1 : 0;
}

/* mg_raise_ok's mi_each_lc callback: says why, and stops, at the first load
 * command a raise cannot vouch for; notes LC_DYLD_INFO and LC_DYSYMTAB's
 * counts, which mg_raise_ok judges together. */
struct mg_raise_ctx {
    uint64_t base; uint32_t first; const struct segment_command_64 *header_seg;
    int di; uint32_t toc, mod, ext, loc;
};

/* mg_raise_ok's own hunt for the header segment: exactly mi_image_base's own
 * search (the first LC_SEGMENT_64 with fileoff 0 and real file content), but
 * keeping which segment it was, not just its vmaddr -- so mg_raise_ok_cb can
 * ask "is this THAT segment" by identity, rather than re-deriving the same
 * predicate for every segment, which a second segment also at fileoff 0
 * would satisfy too. */
static int mg_raise_header_seg_cb(const struct load_command *lc, void *ctx_) {
    const struct segment_command_64 **out = (const struct segment_command_64 **)ctx_;
    if (lc->cmd != LC_SEGMENT_64) return 0;
    const struct segment_command_64 *seg = (const struct segment_command_64 *)lc;
    if (seg->fileoff != 0 || seg->filesize == 0) return 0;
    *out = seg;
    return 1;
}

static int mg_raise_ok_cb(const struct load_command *lc, void *ctx_) {
    struct mg_raise_ctx *c = (struct mg_raise_ctx *)ctx_;
    switch (lc->cmd) {
    case LC_DYLD_INFO: case LC_DYLD_INFO_ONLY:
        c->di = 1;
        return 0;
    case LC_DYLD_CHAINED_FIXUPS:
        mg_why_refused(mg_chained_fixups_why);
        return 1;
    case LC_UNIXTHREAD: case LC_THREAD:
        fprintf(stderr, "ERROR: a dylib or bundle with a thread command (%#x), whose register "
                        "state a raise does not move; refusing to grow\n", lc->cmd);
        return 1;
    case LC_DYSYMTAB: {
        const struct dysymtab_command *d = (const struct dysymtab_command *)lc;
        c->toc += d->ntoc;
        c->mod += d->nmodtab;
        c->ext += d->nextrel;
        c->loc += d->nlocrel;
        return 0;
    }
    case LC_SEGMENT_64: {
        const struct segment_command_64 *seg = (const struct segment_command_64 *)lc;
        const struct section_64 *s = (const struct section_64 *)(seg + 1);
        int header = seg == c->header_seg;
        if (!header && seg->filesize > 0 && seg->fileoff < c->first) {
            fprintf(stderr, "ERROR: segment %.16s's file data starts at %llu, before the first "
                            "content at %u; refusing to grow\n", seg->segname,
                    (unsigned long long)seg->fileoff, c->first);
            return 1;
        }
        for (uint32_t j = 0; j < seg->nsects; j++) {
            if (s[j].align > 12) {
                fprintf(stderr, "ERROR: section %.16s,%.16s is aligned to 2^%u bytes, more than "
                                "the page a raise moves it by; refusing to grow\n", s[j].segname,
                        s[j].sectname, s[j].align);
                return 1;
            }
            if (s[j].addr < c->base + c->first) {
                fprintf(stderr, "ERROR: section %.16s,%.16s lies at %#llx, below the first "
                                "content at %#llx; refusing to grow\n", s[j].segname,
                        s[j].sectname, (unsigned long long)s[j].addr,
                        (unsigned long long)(c->base + c->first));
                return 1;
            }
            if (header && s[j].addr - c->base != s[j].offset) {
                fprintf(stderr, "ERROR: section %.16s,%.16s lies %#llx past the image base in "
                                "memory and %#x in the file; refusing to grow\n", s[j].segname,
                        s[j].sectname, (unsigned long long)(s[j].addr - c->base), s[j].offset);
                return 1;
            }
        }
        return 0;
    }
    }
    return 0;
}

/* mg_grow_header's mi_each_lc callback, on either route: says why, and
 * stops, at an encryption command whose cryptid is not 0 or a segment
 * flagged SG_PROTECTED_VERSION_1, whose pages the kernel decrypts where they
 * lie in the file. */
static int mg_crypt_cb(const struct load_command *lc, void *ctx_) {
    (void)ctx_;
    if (lc->cmd == LC_ENCRYPTION_INFO || lc->cmd == LC_ENCRYPTION_INFO_64) {
        const struct encryption_info_command *e = (const struct encryption_info_command *)lc;
        if (!e->cryptid) return 0;
        fprintf(stderr, "ERROR: the image is encrypted (cryptid %u), and a grow would move "
                        "its encrypted pages; refusing to grow\n", e->cryptid);
        return 1;
    }
    if (lc->cmd != LC_SEGMENT_64) return 0;
    const struct segment_command_64 *seg = (const struct segment_command_64 *)lc;
    if (!(seg->flags & SG_PROTECTED_VERSION_1)) return 0;
    fprintf(stderr, "ERROR: segment %.16s is protected (SG_PROTECTED_VERSION_1), and a grow "
                    "would move its encrypted pages; refusing to grow\n", seg->segname);
    return 1;
}

/* 0 when a raise can vouch for every load command of the dylib or bundle
 * `im`, whose image base is `base` and first content base + `first`; else
 * -1, having said why. */
static int mg_raise_ok(const mi_image *im, uint64_t base, uint32_t first) {
    const struct segment_command_64 *header_seg = NULL;
    mi_each_lc(im, mg_raise_header_seg_cb, &header_seg);
    struct mg_raise_ctx c = { base, first, header_seg, 0, 0, 0, 0, 0 };
    if (!mi_each_lc(im, mg_raise_ok_cb, &c)) return -1;
    if (!c.di) {
        fprintf(stderr, "ERROR: a dylib or bundle with no LC_DYLD_INFO[_ONLY]: only its rebase "
                        "opcodes list every pointer a raise moves; refusing to grow\n");
        return -1;
    }
    if (!(c.toc | c.mod | c.ext | c.loc)) return 0;
    fprintf(stderr, "ERROR: LC_DYSYMTAB lists %u table-of-contents entries, %u modules, %u "
                    "external and %u local relocations beside LC_DYLD_INFO, whose addresses a "
                    "raise does not move; refusing to grow\n", c.toc, c.mod, c.ext, c.loc);
    return -1;
}

/* The pointers a raise moves, as the snapshot read them before anything
 * moved (mg_raise_pointers vouched for each): every rebase target's value,
 * unless it names the header, gains `grow`, in its slot, which the insert
 * moved `grow` further into the file. */
static void mg_raise_rebased(uint8_t *buf, const mg_snapshot *snap, uint32_t grow) {
    for (size_t i = 0; i < snap->rb.s.n; i++) {
        uint64_t v = snap->rb.v[i].value;
        if (v == snap->base) continue;
        v += grow;
        memcpy(buf + snap->rb.v[i].at + grow, &v, sizeof v);
    }
}

/* Deletes each LC_SEGMENT_SPLIT_INFO, whose offsets a raise would leave
 * stale, from the load commands of the validated image in `buf`; its
 * payload stays, unreferenced. */
static void mg_drop_split_info(uint8_t *buf) {
    struct mach_header_64 *h = (struct mach_header_64 *)buf;
    uint8_t *lc = (uint8_t *)(h + 1), *end = lc + h->sizeofcmds;
    for (uint32_t i = 0; i < h->ncmds;) {
        uint32_t size = ((struct load_command *)lc)->cmdsize;
        if (((struct load_command *)lc)->cmd != LC_SEGMENT_SPLIT_INFO) {
            lc += size;
            i++;
            continue;
        }
        memmove(lc, lc + size, (size_t)(end - lc - size));
        end -= size;
        memset(end, 0, size);
        h->ncmds--;
        h->sizeofcmds -= size;
    }
}

/* A grow puts the header and its code `grow` bytes closer together on
 * either route, so each reference the snapshot recorded, which the insert
 * moved `grow` further into the file, loses `grow`. */
static void mg_repair_refs(uint8_t *buf, const mg_snapshot *snap, uint32_t grow) {
    for (uint32_t i = 0; i < snap->nrefs; i++) {
        uint8_t *d = buf + snap->refs[i].off + grow;
        int32_t disp;
        memcpy(&disp, d, sizeof disp);
        disp = (int32_t)((int64_t)disp - (int64_t)grow);
        memcpy(d, &disp, sizeof disp);
    }
}

int mg_grow_header(uint8_t **pbuf, size_t *pfsize, uint32_t grow_req) {
    uint8_t *buf = *pbuf;
    size_t fsize = *pfsize;
    struct mach_header_64 *hdr = (struct mach_header_64 *)buf;

    uint32_t grow = (uint32_t)((grow_req + MG_PAGE - 1) & ~(MG_PAGE - 1));
    if (grow == 0) return 0;

    /* Validate preconditions before mutating anything. The image-base trick is
     * only sound for a PIE executable: it needs a __PAGEZERO to donate vm space
     * from, and it relies on the image being position-independent so that
     * lowering the base (every address shifts by the same amount) is a no-op at
     * load time. A dylib or bundle has no __PAGEZERO, so it is raised, and
     * every absolute address that names its contents moves with them. Refuse
     * loudly rather than silently corrupt.
     *
     * 32-bit stays refused here too, on purpose:
     * this function and everything it calls -- mg_first_sect_off, mg_collect
     * (which mg_snapshot_take/mg_verify use), mg_classify, mg_unwind_walk,
     * mg_init_offsets_pass, and the LC_SEGMENT_64/section_64 patching loop
     * below -- walk the 64-bit segment/section structs. Supporting 32-bit
     * would mean adding a parallel LC_SEGMENT/struct section path to each of
     * those roughly seven places, in the one file whose correctness already
     * depends on ULEB-exact, snapshot-verified arithmetic (mg_verify,
     * mg_plausible). That is a lot of new surface in the highest-risk part of
     * this toolkit, for a format none of the other six rewriters here support
     * either (src/image.h draws the identical line, deliberately, for the
     * same reason) and that Apple stopped shipping newly linked 10.9-era
     * binaries in years before this toolkit existed. See
     * tests/grow_test.c's test_grow_refuses_32bit_mach_header for the pinned
     * regression test and docs/prior-art.md for the fuller write-up. */
    if (hdr->magic != MH_MAGIC_64) {
        fprintf(stderr, "ERROR: not a 64-bit Mach-O (magic=0x%x); 32-bit is a "
                        "deliberately unsupported format, not a bug -- see the comment "
                        "above this check\n", hdr->magic);
        return -1;
    }
    int raise = hdr->filetype == MH_DYLIB || hdr->filetype == MH_BUNDLE;
    if (hdr->filetype != MH_EXECUTE && !raise) {
        fprintf(stderr, "ERROR: only MH_EXECUTE, MH_DYLIB and MH_BUNDLE can be grown "
                        "(filetype=%u)\n", hdr->filetype);
        return -1;
    }
    if (raise && hdr->cputype != CPU_TYPE_X86_64) {
        fprintf(stderr, "ERROR: only an x86_64 dylib or bundle can be grown (cputype=%#x): "
                        "its code is decoded to find what addresses its header\n",
                hdr->cputype);
        return -1;
    }
    if (!raise && !(hdr->flags & MH_PIE)) {
        fprintf(stderr, "ERROR: executable is not PIE (flags=0x%x); lowering the "
                        "image base would require fixing absolute relocations, which "
                        "this tool does not do\n", hdr->flags);
        return -1;
    }
    /* platform: arm64 maps 16 KB pages; a base lowered by MG_PAGE leaves
     * every segment misaligned, and the kernel kills the process at exec. */
    if (hdr->cputype == CPU_TYPE_ARM64) {
        fprintf(stderr, "ERROR: an arm64 image maps 16 KB pages, and this grow "
                        "lowers the image base by 4 KB pages, which arm64 cannot load; "
                        "refusing\n");
        return -1;
    }

    uint32_t insert = mg_first_sect_off(buf, fsize);
    if (insert == UINT32_MAX) return -1;   /* already explained itself on stderr */
    if (insert == MG_NO_SECTION_DATA) {
        fprintf(stderr, "ERROR: no section data bounds the header pad; refusing to "
                        "grow it rather than guess where it ends\n");
        return -1;
    }
    /* `insert` is read from the file (mi_wrap validates load commands, not
     * section file ranges). Everything from it to the end of the image moves
     * up by `grow`, and past the end that length, fsize - insert, wraps: a
     * 256-byte image whose one section claimed offset 0x7000 died of SIGSEGV
     * (tests/grow_test.c's test_grow_refuses_a_section_past_the_image). */
    if (insert > fsize) {
        fprintf(stderr, "ERROR: the first section's file offset (%u) lies past the end "
                        "of the image (%zu bytes); refusing to grow it\n", insert, fsize);
        return -1;
    }

    /* We insert space at `insert` (the first section's file offset) and shift
     * everything from there onward. That point must be at/after the end of the
     * load commands, or we'd memmove the tail of the LC table itself. A healthy
     * binary always satisfies this; refuse the anomalous case rather than
     * corrupt it. */
    uint32_t lc_end = (uint32_t)sizeof(*hdr) + hdr->sizeofcmds;
    if (insert < lc_end) {
        fprintf(stderr, "ERROR: first section (%u) precedes end of load commands "
                        "(%u); refusing to grow a malformed header\n", insert, lc_end);
        return -1;
    }

    /* A lowering's donor (__PAGEZERO) and the image base, through the
     * finders every other walk here uses. Each takes the FIRST match:
     * mi_find_segment the first segment named "__PAGEZERO", mi_image_base
     * the first segment at file offset 0 with file data. No fixture carries
     * two of either. */
    mi_image find_im;
    if (mi_wrap(buf, fsize, &find_im) != 0) {
        fprintf(stderr, "ERROR: internal error -- the header no longer validates\n");
        return -1;
    }
    struct segment_command_64 *pagezero = mi_find_segment(&find_im, "__PAGEZERO");
    uint64_t base;
    if (mi_image_base(&find_im, &base) != 0) {
        fprintf(stderr, "ERROR: no __TEXT-like segment holds the header\n");
        return -1;
    }
    if (!mi_each_lc(&find_im, mg_crypt_cb, NULL)) return -1;
    if (raise) {
        if (mg_raise_ok(&find_im, base, insert) != 0) return -1;
    } else if (!pagezero || pagezero->vmsize < grow) {
        fprintf(stderr, "ERROR: need a __PAGEZERO >= %u bytes to lower the image "
                        "base (image-base trick requires a PIE executable)\n", grow);
        return -1;
    }

    /* Locate LC_FUNCTION_STARTS and confirm its base-relative leading delta can
     * absorb `grow` without widening its ULEB encoding (the common case for a
     * page-sized grow). We check BEFORE mutating so a refusal leaves the buffer
     * untouched. dyld ignores function-starts, but avxemu uses it to find
     * function bounds for patch-safety; a stale leading delta makes every bound N
     * low and the emulator declines to patch (a SIGILL storm). fs_dataoff is the
     * ORIGINAL file offset; after the memmove the blob lives at fs_dataoff+grow. */
    uint32_t fs_dataoff = 0, fs_datasize = 0;
    {
        struct mg_fs_find_ctx fctx = { 0, 0 };
        /* find_im (above) still validly wraps this same buf/fsize -- neither
         * has changed since -- so it is reused rather than re-wrapped. */
        mi_each_lc(&find_im, mg_fs_find_cb, &fctx);
        fs_dataoff = fctx.dataoff; fs_datasize = fctx.datasize;
    }
    if (fs_dataoff && fs_datasize) {
        if (mg_outside(fs_dataoff, fs_datasize, fsize)) {
            fprintf(stderr, "ERROR: LC_FUNCTION_STARTS lies past the end of the image; "
                            "refusing to grow it\n");
            return -1;
        }
        uint64_t d0; int n0 = mu_decode(buf + fs_dataoff,
                                             buf + fs_dataoff + fs_datasize, &d0);
        if (n0 == 0) {
            fprintf(stderr, "ERROR: malformed LC_FUNCTION_STARTS leading delta\n");
            return -1;
        }
        if (d0 != 0 && mu_minlen(d0 + grow) > n0) {
            fprintf(stderr, "ERROR: grow of %u would widen the LC_FUNCTION_STARTS "
                            "leading delta (%llu -> %llu crosses a ULEB byte boundary); "
                            "in-place re-encode impossible and __LINKEDIT resize is not "
                            "implemented. Use a smaller grow.\n",
                    grow, (unsigned long long)d0, (unsigned long long)(d0 + grow));
            return -1;
        }
    }

    /* Audit the other base-relative structures before touching the buffer, so a
     * refusal leaves it pristine. Silently shipping a binary whose constructors
     * or exports are `grow` bytes low is far worse than failing here. */
    if (mg_classify(buf, fsize, raise) != 0) return -1;
    if (mg_dice_walk(buf, fsize, grow, 0, 0, NULL, NULL, NULL, 0) != 0) {
        fprintf(stderr, "ERROR: LC_DATA_IN_CODE is malformed or an entry offset would "
                        "overflow; refusing to grow\n");
        return -1;
    }
    if (mg_unwind_walk(buf, fsize, grow, 0, 0, NULL, NULL, NULL, 0) != 0) {
        fprintf(stderr, "ERROR: __TEXT,__unwind_info is malformed, uses a layout this "
                        "does not understand, or an offset would overflow; refusing to grow\n");
        return -1;
    }
    if (mg_init_offsets_pass(buf, fsize, grow, 0) != 0) {
        fprintf(stderr, "ERROR: malformed S_INIT_FUNC_OFFSETS section; refusing to grow\n");
        return -1;
    }
    if (mg_header_refs_ok(buf, fsize, grow) != 0) return -1;
    if (mg_inside_refs_ok(buf, fsize, mg_base_of(buf, fsize), insert) != 0) return -1;
    if (mg_move_symbols(buf, fsize, base, insert, grow, raise, 0) != 0) return -1;
    {
        char why[256];
        int64_t n = raise ? mg_raise_pointers(buf, fsize, base, insert, why, sizeof why)
                          : mg_header_pointers(buf, fsize, base, insert, grow, 0, why, sizeof why);
        if (n < 0 || mg_binds_ok(buf, fsize, why, sizeof why) != 0) {
            fprintf(stderr, "ERROR: %s; refusing to grow\n", why);
            return -1;
        }
    }
    /* If an address's ULEB would widen, mg_trie_node's in-place patch (below,
     * after the buffer is mutated) can't do it: widening one entry cascades
     * into the byte width of every child-offset ULEB after it in the trie.
     * REBUILD it instead: decode the whole thing, add `grow` to every
     * nonzero offset from the base, and re-serialize from scratch with everything
     * minimally encoded (src/trie.c, mt_trie_rebuild) -- adapted from
     * Wowfunhappy's export-trie rebuilder in insert_dylib commit 6d3aa61
     * (public domain/CC0/WTFPL per his own statement, see
     * docs/prior-art.md). Done HERE, before any mutation, so a rebuild
     * failure (malformed trie, or its own MT_TRIE_MAX_DEPTH guard) leaves
     * the buffer untouched, same as every other audit in this function --
     * and so the exact same bytes get patched below as were validated here,
     * with no possibility of the two disagreeing. */
    uint8_t *mg_new_trie = NULL;
    uint32_t mg_new_trie_size = 0;
    int mg_trie_needs_rebuild = 0;
    {
        int r = mg_trie_walk(buf, fsize, grow, 0, 0, NULL, NULL, NULL, 0);
        if (r < 0) {
            fprintf(stderr, "ERROR: export trie is malformed; refusing to grow\n");
            return -1;
        }
        if (r > 0) {
            uint32_t toff, tsize;
            if (!mg_find_trie(buf, fsize, &toff, &tsize) || !toff || !tsize) {
                fprintf(stderr, "ERROR: internal error locating the export trie that "
                                "just reported needing a wider ULEB\n");
                return -1;
            }
            if (mt_trie_rebuild(buf + toff, tsize, grow, &mg_new_trie, &mg_new_trie_size) != 0) {
                fprintf(stderr, "ERROR: refusing to grow -- see the trie error above.\n");
                return -1;
            }
            mg_trie_needs_rebuild = 1;
        }
    }
    if (mg_exports_ok(buf, fsize, mg_base_of(buf, fsize), insert) != 0) {
        free(mg_new_trie);
        return -1;
    }

    /* Room for the `grow` bytes, before the snapshot copies the image for
     * check 3: realloc may copy the image, and that copy is freed before the
     * snapshot's is made. Nothing has changed yet. */
    uint8_t *nbuf = (uint8_t *)realloc(buf, fsize + grow);
    if (!nbuf) {
        fprintf(stderr, "ERROR: realloc failed\n");
        free(mg_new_trie);
        return -1;
    }
    buf = nbuf;
    /* Hand the new pointer back IMMEDIATELY. realloc may have moved the block and
     * freed the old one, so from here on the caller's *pbuf would otherwise be
     * dangling on any failure return -- a double free waiting for whoever frees
     * on error. */
    *pbuf = buf;
    hdr = (struct mach_header_64 *)buf;

    /* Check 3 expects the load commands from these, as they were before the
     * drop, so that it sees what the drop did. */
    uint8_t *lcs = NULL;
    if (raise) {
        if (!(lcs = (uint8_t *)malloc(lc_end))) {
            fprintf(stderr, "ERROR: out of memory copying the load commands; refusing to grow\n");
            free(mg_new_trie);
            return -1;
        }
        memcpy(lcs, buf, lc_end);
        mg_drop_split_info(buf);
    }

    /* Phase 4 prep: snapshot every base-relative resolved address BEFORE touching
     * a byte, so the verify at the end has something to prove against. If we
     * cannot read them we cannot prove anything, so refuse rather than grow
     * blind. */
    mg_snapshot snap;
    if (mg_snapshot_take(buf, fsize, &snap) != 0) {
        fprintf(stderr, "ERROR: could not snapshot the base-relative structures; "
                        "refusing to grow without a way to verify the result\n");
        free(lcs);
        free(mg_new_trie);
        return -1;
    }
    if (raise) {
        free(snap.lcs);
        snap.lcs = lcs;
    }

    /* Insert `grow` zero bytes after the load commands, shifting file data down. */
    memmove(buf + insert + grow, buf + insert, fsize - insert);
    memset(buf + insert, 0, grow);

    /* Every size below this point is FINAL_SIZE, not fsize+grow: if the
     * export trie needed rebuilding AND the rebuild is wider than the
     * original trie, the block just below grows __LINKEDIT (and so the
     * file) a second time, independently of the header-pad `grow` above. */
    size_t final_size = fsize + grow;

    /* Patch the header. Load commands live before `insert`, so memmove didn't
     * touch them. The segment geometry first, then every file offset
     * mg_each_fileoff names -- the list mg_collect resolves. A refusal
     * (an offset would overflow) has already said why on stderr; fields
     * visited before it are patched in place and not rolled back, so the
     * caller must discard this buffer, never write it out. */
    {
        mi_image patch_im;
        if (mi_wrap(buf, final_size, &patch_im) != 0) {
            fprintf(stderr, "ERROR: internal error -- the header we just moved no "
                            "longer validates\n");
            free(mg_new_trie);
            mg_snapshot_free(&snap);
            return -1;
        }
        struct mg_patch_ctx pctx = { insert, grow };
        mi_each_lc(&patch_im, raise ? mg_raise_cb : mg_patch_cb, &pctx);
        if (mg_each_fileoff(&patch_im, mg_bump_cb, &pctx) != 0) {
            free(mg_new_trie);
            mg_snapshot_free(&snap);
            return -1;
        }
    }

    /* Everything measured from the base now lies `grow` further from it, on
     * either route: a lowering drops the base and leaves the content, a raise
     * keeps the base and moves the content up. So each export-trie address
     * gains `grow` (in place, or by the rebuild), and below, so does each
     * offset in data in code, compact unwind and S_INIT_FUNC_OFFSETS. Section
     * file offsets were bumped in the walk above, so these read from their
     * new home. The pre-mutation audit proved none of this can overflow. */
    if (!mg_trie_needs_rebuild) {
        /* The common case (measured: zero widening entries across all 670
         * exports of Claude Code 2.1.263 at 4K/8K/16K grows): every address
         * re-encodes in its ORIGINAL byte width, so the trie -- and every
         * __LINKEDIT offset after it -- keeps its size. */
        if (mg_trie_walk(buf, final_size, grow, 1, 0, NULL, NULL, NULL, 0) != 0) {
            fprintf(stderr, "ERROR: internal error re-basing the export trie after "
                            "passing the pre-check\n");
            mg_snapshot_free(&snap);
            return -1;
        }
    } else {
        /* At least one address widened. mg_new_trie/mg_new_trie_size (built
         * during the pre-mutation audit, from the SAME bytes -- content is
         * unchanged by the memmove above, only position moved) replace the
         * trie outright. */
        uint32_t toff, tsize;
        if (!mg_find_trie(buf, final_size, &toff, &tsize)) {
            fprintf(stderr, "ERROR: internal error -- the export trie load command "
                            "vanished after growing\n");
            free(mg_new_trie);
            mg_snapshot_free(&snap);
            return -1;
        }
        if (mg_new_trie_size <= tsize) {
            /* Rebuilding from scratch, with everything minimally encoded, can
             * still fit the original space even though an in-place patch of
             * ONE entry's fixed width could not: nothing else in __LINKEDIT
             * moves. Original datasize is kept (not shrunk), with the unused
             * tail zeroed -- a trie's traversal is driven entirely by child
             * offsets from the root, so trailing zero bytes past the last
             * reachable node are simply never read. */
            memcpy(buf + toff, mg_new_trie, mg_new_trie_size);
            memset(buf + toff + mg_new_trie_size, 0, tsize - mg_new_trie_size);
        } else {
            /* Does not fit: __LINKEDIT itself must grow. Append the rebuilt
             * trie right after __LINKEDIT's current end. On every binary this
             * has been checked against (including a real code-signed 10.9
             * binary), that is also the end of the FILE -- __LINKEDIT is the
             * last segment, and a code signature (if any) lives INSIDE
             * __LINKEDIT's declared filesize, so `append_off != final_size`
             * below cannot happen just because a signature is present.
             * Refuse, rather than guess, if it turns out not so anyway.
             * (Appending here strands any existing signature before the new
             * end without extending it to cover the appended bytes, so the
             * signature no longer verifies -- but growing the header pad
             * ALREADY invalidates any signature, for the same reason every
             * other rewriter in this toolkit does: this transform edits file
             * bytes a signature covers. That is a pre-existing, documented
             * limitation (`-strip-lc codesig`), not something new here.) */
            long linkedit_lc_off = -1;
            {
                /* mi_find_segment already IS "first (and only well-formed)
                 * match" -- same finder every other converted walk in this
                 * toolkit uses. Its offset (not a pointer: the realloc just
                 * below can move buf) is what this path actually needs. */
                mi_image le_im;
                if (mi_wrap(buf, final_size, &le_im) == 0) {
                    struct segment_command_64 *le = mi_find_segment(&le_im, "__LINKEDIT");
                    if (le) linkedit_lc_off = (uint8_t *)le - buf;
                }
            }
            /* The export LC is looked up through mg_find_trie_lc, the same
             * function mg_find_trie used just above to locate toff/tsize --
             * not a second hand-rolled scan that could disagree with it
             * about which load command "the" export trie means. */
            long export_lc_off = -1; uint32_t export_lc_cmd = 0;
            mg_find_trie_lc(buf, final_size, &export_lc_off, &export_lc_cmd);
            if (linkedit_lc_off < 0 || export_lc_off < 0) {
                fprintf(stderr, "ERROR: no __LINKEDIT segment (or no export-trie load "
                                "command) to grow the rebuilt export trie into; refusing\n");
                free(mg_new_trie);
                mg_snapshot_free(&snap);
                return -1;
            }
            /* dataoff/export_off/datasize/export_size and this segment's
             * fileoff/filesize are all 32-bit fields; refuse rather than
             * silently wrap if this file is implausibly large. */
            struct segment_command_64 *linkedit =
                (struct segment_command_64 *)(buf + linkedit_lc_off);
            uint64_t append_off = linkedit->fileoff + linkedit->filesize;
            if (append_off != final_size) {
                fprintf(stderr, "ERROR: export trie widened, but __LINKEDIT (ending at "
                                "%llu) is not the last thing in the file (file is %zu bytes); "
                                "appending would overwrite unknown data or leave a hole, so "
                                "refusing rather than guess\n",
                        (unsigned long long)append_off, final_size);
                free(mg_new_trie);
                mg_snapshot_free(&snap);
                return -1;
            }
            if (append_off > UINT32_MAX || mg_new_trie_size > UINT32_MAX - append_off) {
                fprintf(stderr, "ERROR: rebuilt export trie would land past a 32-bit "
                                "file-offset field; refusing\n");
                free(mg_new_trie);
                mg_snapshot_free(&snap);
                return -1;
            }
            uint64_t new_total = final_size + mg_new_trie_size;
            uint8_t *g = (uint8_t *)realloc(buf, (size_t)new_total);
            if (!g) {
                fprintf(stderr, "ERROR: realloc failed growing __LINKEDIT for the "
                                "rebuilt export trie\n");
                free(mg_new_trie);
                mg_snapshot_free(&snap);
                return -1;
            }
            buf = g; *pbuf = buf; hdr = (struct mach_header_64 *)buf;
            memset(buf + final_size, 0, mg_new_trie_size);
            memcpy(buf + append_off, mg_new_trie, mg_new_trie_size);
            final_size = (size_t)new_total;

            /* Re-derive every pointer from its saved BYTE OFFSET, not a raw
             * pointer taken before the realloc just above -- which may have
             * moved the buffer, same reasoning as the segment-patch loop's
             * own comment about this earlier in this function. */
            linkedit = (struct segment_command_64 *)(buf + linkedit_lc_off);
            uint64_t new_le_filesize = (append_off + mg_new_trie_size) - linkedit->fileoff;
            linkedit->filesize = new_le_filesize;
            uint64_t new_le_vmsize = (new_le_filesize + MG_PAGE - 1) & ~(MG_PAGE - 1);
            if (new_le_vmsize > linkedit->vmsize) linkedit->vmsize = new_le_vmsize;

            struct load_command *elc = (struct load_command *)(buf + export_lc_off);
            if (export_lc_cmd == LC_DYLD_INFO || export_lc_cmd == LC_DYLD_INFO_ONLY) {
                struct dyld_info_command *d = (struct dyld_info_command *)elc;
                d->export_off = (uint32_t)append_off;
                d->export_size = mg_new_trie_size;
            } else {
                struct linkedit_data_command *d = (struct linkedit_data_command *)elc;
                d->dataoff = (uint32_t)append_off;
                d->datasize = mg_new_trie_size;
            }
        }
    }
    free(mg_new_trie);
    mg_new_trie = NULL;
    if (mg_dice_walk(buf, final_size, grow, 1, 0, NULL, NULL, NULL, 0) != 0) {
        fprintf(stderr, "ERROR: internal error re-basing LC_DATA_IN_CODE after passing "
                        "the pre-check\n");
        mg_snapshot_free(&snap);
        return -1;
    }
    if (mg_unwind_walk(buf, final_size, grow, 1, 0, NULL, NULL, NULL, 0) != 0) {
        fprintf(stderr, "ERROR: internal error re-basing __TEXT,__unwind_info after "
                        "passing the pre-check\n");
        mg_snapshot_free(&snap);
        return -1;
    }
    if (mg_init_offsets_pass(buf, final_size, grow, 1) != 0) {
        fprintf(stderr, "ERROR: internal error patching S_INIT_FUNC_OFFSETS after "
                        "passing the pre-check\n");
        mg_snapshot_free(&snap);
        return -1;
    }

    mg_repair_refs(buf, &snap, grow);

    if (mg_move_symbols(buf, final_size, snap.base, insert, grow, raise, 1) != 0) {
        fprintf(stderr, "ERROR: internal error moving the symbols after passing the "
                        "pre-check\n");
        mg_snapshot_free(&snap);
        return -1;
    }

    if (raise) {
        mg_raise_rebased(buf, &snap, grow);
    } else {
        char why[256];
        if (mg_header_pointers(buf, final_size, snap.base, insert, 0, grow, why, sizeof why) < 0) {
            fprintf(stderr, "ERROR: internal error moving the pointers after passing the "
                            "pre-check: %s\n", why);
            mg_snapshot_free(&snap);
            return -1;
        }
    }

    /* Re-encode the base-relative LC_FUNCTION_STARTS leading delta: every
     * function now lies `grow` further from the base (a lowering drops the
     * base, a raise moves the functions up), so the first delta gains `grow`
     * and the later ones, between functions, stay. The blob moved with the
     * memmove; it now lives at fs_dataoff+grow. The pre-mutation check above
     * already proved the width is preserved, so this cannot widen — a nonzero
     * return is a bug. */
    if (fs_dataoff && fs_datasize) {
        int r = mg_reencode_funcstarts_base(buf + fs_dataoff + grow, fs_datasize, grow);
        if (r != 1) {
            fprintf(stderr, "ERROR: internal error re-encoding function-starts "
                            "leading delta (r=%d) after passing the width pre-check\n", r);
            mg_snapshot_free(&snap);
            return -1;
        }
    }

    /* Phase 4: prove it. Every base-relative structure must resolve where it
     * did before, moved by the route's delta (0 lowering, `grow` raising). A
     * mismatch means a handler did not run, ran twice, or ran with the wrong
     * delta -- all of which produce a binary that loads and is wrong, so this
     * is the last chance to catch it. */
    if (mg_verify(buf, final_size, &snap) != 0) {
        mg_snapshot_free(&snap);
        /* The buffer has been transformed and is NOT safe to write. *pbuf already
         * points at it (set right after the realloc) so the caller can free it;
         * the nonzero return says: discard it. */
        return -1;
    }
    mg_snapshot_free(&snap);

    /* And separately: do the results still name plausible targets? mg_verify
     * proves each collected structure moved exactly as the route moves it
     * (not at all, lowering). This asks a different question of the finished
     * file -- do initializers and unwind entries still land on function
     * starts -- so the two fail for different reasons. It collects through
     * the same walkers, so it cannot see an entry they miss. */
    if (mg_plausible(buf, final_size) != 0) {
        fprintf(stderr, "ERROR: the grown image does not pass its own plausibility "
                        "check; refusing. Discard this buffer.\n");
        return -1;
    }

    *pfsize = final_size;   /* *pbuf was set right after the (last) realloc */
    return 0;
}

