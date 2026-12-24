/*
 * md_ -- see declassify.h. This is compat/patch_macho.c's former main(),
 * moved here unchanged in what it did to an image: every bounds check,
 * refusal, message and opcode it emitted there, it emitted here. Since the
 * move it has gained refusals of its own -- the opcode buffers' bound, the
 * append slack's, and the header pad's -- each commented where it fires. Only
 * the driver (parse two arguments, open the output, write it, decide an exit
 * code) stayed behind in that tool. The static helpers below kept their
 * bodies too; the pm_ ones took this module's md_ prefix on the way in, and
 * ob_ stayed as it was -- it is the opcode buffer's own prefix, not the
 * tool's.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <mach-o/loader.h>

#include "declassify.h"
#include "image.h"
#include "mach_compat.h"
#include "uleb.h"
#include "version_min.h"

/* Chained fixups structures (not in 10.9 headers) */
struct cf_header {
    uint32_t fixups_version;
    uint32_t starts_offset;
    uint32_t imports_offset;
    uint32_t symbols_offset;
    uint32_t imports_count;
    uint32_t imports_format;
    uint32_t symbols_format;
};

struct cf_starts_image {
    uint32_t seg_count;
    uint32_t seg_info_offset[];
};

struct cf_starts_seg {
    uint32_t size;
    uint16_t page_size;
    uint16_t pointer_format;
    uint64_t segment_offset;
    uint32_t max_valid_pointer;
    uint16_t page_count;
    uint16_t page_start[];
};

struct cf_import {
    uint32_t bits; /* lib_ordinal:8, weak_import:1, name_offset:23 */
};

#define CF_PTR_64        2
#define CF_PTR_64_OFFSET 6
#define CF_START_NONE    0xFFFF

/* platform: https://github.com/apple-oss-distributions/dyld/blob/main/include/mach-o/fixup-chains.h,
 * struct dyld_chained_ptr_64_rebase: target:36, high8:8, reserved:7, next:12,
 * bind:1. DYLD_CHAINED_PTR_64_OFFSET reuses the same layout; its target is an
 * offset from image base rather than a vmaddr, added in before high8 is
 * OR'd on top. The conversion (md_declassify_buf) and the verifier
 * (md_verify) both call this so their decodes cannot drift apart. */
static uint64_t md_cf_rebase_target(uint64_t raw, int is_offset_fmt, uint64_t image_base) {
    uint64_t target = raw & 0xFFFFFFFFFULL; /* bits [35:0] */
    uint64_t high8 = (raw >> 36) & 0xFF;    /* bits [43:36] */
    if (is_offset_fmt) target += image_base;
    return target | (high8 << 56);
}

/* Dynamic buffer for opcodes.
 *
 * OB_CAP is a fixed allocation, not a growing one, and `cap` is now the bound
 * it always looked like: before this it was written by ob_init and read
 * NOWHERE, while ob_byte indexed `data` with no check at all. A binary whose
 * __DATA_CONST carries more fixups than this holds -- rebase emission is about
 * 5 bytes per fixup, so roughly 200k of them -- wrote straight past the
 * allocation. That is not a hypothetical input class: the Node-based binary
 * install.sh fetches and runs this conversion over is exactly the shape that
 * gets there.
 *
 * The refusal is DEFERRED rather than immediate: ob_byte drops the byte and
 * sets a sticky `overflow`, and md_declassify_buf turns that into MDCL_REFUSED
 * once the walk is over. Deferring keeps the bound out of the hot path's
 * control flow (ob_uleb/ob_str emit through ob_byte and would each need their
 * own abort otherwise) and keeps the diagnostic in one place; nothing is
 * written to disk on that path, so a truncated stream can never escape.
 * ob_init's malloc is checked the same way, with `cap = 0` making every
 * subsequent ob_byte a no-op -- but md_declassify_buf checks for it immediately,
 * because an allocation failure is not the same kind of answer as "this file
 * needs more opcodes than we buffer" (see MDCL_ERROR vs MDCL_REFUSED). */
#define OB_CAP (1024*1024)

struct opbuf {
    uint8_t *data;
    size_t len, cap;
    int overflow;   /* sticky: set by a byte that did not fit, or a failed malloc */
};

static void ob_init(struct opbuf *b) {
    b->data = malloc(OB_CAP);
    b->len = 0;
    b->cap = b->data ? OB_CAP : 0;
    b->overflow = b->data ? 0 : 1;
}
static void ob_byte(struct opbuf *b, uint8_t v) {
    if (b->len >= b->cap) { b->overflow = 1; return; }
    b->data[b->len++] = v;
}
static void ob_uleb(struct opbuf *b, uint64_t v) {
    do { uint8_t byte = v & 0x7F; v >>= 7; if (v) byte |= 0x80; ob_byte(b, byte); } while (v);
}
static void ob_str(struct opbuf *b, const char *s) {
    while (*s) ob_byte(b, *s++);
    ob_byte(b, 0);
}

/* mi_each_lc's collecting-walk context for the pass below: gathers every
 * LC_SEGMENT_64 (needed afterward to translate a chained-fixups segment
 * index into a file offset), locates LC_DYLD_EXPORTS_TRIE/LC_DYLD_CHAINED_
 * FIXUPS/LC_DYLD_INFO_ONLY/LC_BUILD_VERSION, and records which commands the
 * rest of this conversion will strip. Read-only w.r.t. the chain itself (never
 * touches lc->cmd, lc->cmdsize, or ncmds) except for the early stops below --
 * both of the fixed-size arrays here (segs[32], to_remove[16]) refuse rather
 * than overflow when a malformed or pathological input would fill them past
 * capacity, which is exactly what the stop-capable mi_each_lc exists for.
 *
 * to_remove[16], not [4]: an ORDINARY modern binary carries at most one each
 * of LC_DYLD_EXPORTS_TRIE/LC_DYLD_CHAINED_FIXUPS/LC_BUILD_VERSION (3 total),
 * but a ZIPPERED (Mac Catalyst) binary carries TWO LC_BUILD_VERSION commands
 * -- one per platform -- for 1+1+2 = 4. This conversion's entire purpose is
 * converting modern-toolchain binaries for 10.9, so a zippered binary is
 * squarely in its real input class, not a pathological one; a cap of exactly
 * 4 would refuse it with zero margin. 16 keeps the refusal for what it is
 * actually for -- a genuinely absurd file -- without sitting one command away
 * from a legitimate one. */
struct md_collect_ctx {
    struct segment_command_64 *segs[32];
    int nsegs;
    uint32_t exports_off, exports_size;
    uint32_t fixups_off, fixups_size;
    int has_dyld_info_only;
    int has_version_min;
    int n_macos_bv;
    uint32_t bv_minos, bv_sdk;   /* the macOS LC_BUILD_VERSION's */
    struct { uint8_t *pos; uint32_t size; uint32_t cmd; } to_remove[MDCL_MAX_STRIP];
    int n_remove;
};

/* Push one command onto ctx->to_remove, refusing rather than overflowing the
 * fixed-size array if there is no room. All three LC_DYLD_EXPORTS_TRIE/
 * LC_DYLD_CHAINED_FIXUPS/LC_BUILD_VERSION call sites below route through
 * here rather than each writing `ctx->to_remove[ctx->n_remove++] = ...`
 * with its own copy of the bound check -- three independent copies drifting
 * apart over time is exactly the "two places independently decide one
 * thing" bug class this conversion exists to retire, and it is also the
 * shape of bug that put this fix here in the first place: the nsegs >= 32
 * bound just above was applied to ONE fixed-size array in this struct;
 * to_remove[], ten lines away in the same struct, was moved here without
 * the matching treatment. n_remove is declared immediately after to_remove[]
 * -- when the array was still sized [4], an unbounded 5th push wrote
 * element [4], one past the array, directly over n_remove itself (the low
 * bits of a heap pointer, since the write reads as a pointer-sized `pos`
 * first), and every following write then walked off the struct into
 * main()'s locals. A hand-built fixture with 5+ LC_BUILD_VERSION commands
 * reproduced this as "pointer being freed was not allocated" (n_remove
 * corrupted to something that still looked small) or SIGSEGV (corrupted to
 * something that didn't); see tests/leaf-tool-crashes.sh (which now targets
 * the current [16] boundary, not the original [4] one this incident found
 * it at). Returns 1 (stop the walk) on overflow, 0 on success. */
static int md_remove_push(struct md_collect_ctx *ctx, uint8_t *pos, uint32_t size,
                          uint32_t cmd) {
    int cap = (int)(sizeof ctx->to_remove / sizeof ctx->to_remove[0]);
    if (ctx->n_remove >= cap) {
        fprintf(stderr, "ERROR: more than %d load commands to strip (LC_DYLD_EXPORTS_TRIE/"
                        "LC_DYLD_CHAINED_FIXUPS/LC_BUILD_VERSION); refusing rather than "
                        "overflowing the removal table\n", cap);
        return 1;
    }
    ctx->to_remove[ctx->n_remove++] = (typeof(ctx->to_remove[0])){pos, size, cmd};
    return 0;
}

static int md_collect_lc(const struct load_command *lc_, void *ctx_) {
    struct md_collect_ctx *ctx = ctx_;
    /* Cast away const as segname.c's mseg_rename_lc and swift_retag.c's
     * find_section_lc do -- see image.h's contract comment.
     * segs[] keeps a MUTABLE pointer because the fixups-translation pass
     * further down writes through segs[si] (a segment's file data, not its
     * load command). */
    struct load_command *lc = (struct load_command *)lc_;
    if (lc->cmd == LC_SEGMENT_64) {
        struct segment_command_64 *seg = (struct segment_command_64 *)lc;
        /* Refuse rather than guess (the global rule -grow's own comment
         * states): silently dropping a 33rd segment here would leave si
         * (this segment's index into segs[]) referring to the WRONG segment
         * for every chained-fixups entry from here on, an unnoticed
         * reordering of which fixups apply to which segment. No 10.9-era
         * binary plausibly has this many segments; refusing costs nothing
         * real. Returning 1 stops mi_each_lc immediately -- the caller must
         * not trust ctx beyond this point, same as mr_build_lcs's early exits
         * in rewrite.c. */
        if (ctx->nsegs >= 32) {
            fprintf(stderr, "ERROR: more than 32 LC_SEGMENT_64 commands; refusing "
                            "rather than silently dropping one from the "
                            "chained-fixups translation\n");
            return 1;
        }
        ctx->segs[ctx->nsegs++] = seg;
    } else if (lc->cmd == LC_DYLD_EXPORTS_TRIE) {
        memcpy(&ctx->exports_off, (const uint8_t *)lc + 8, 4);
        memcpy(&ctx->exports_size, (const uint8_t *)lc + 12, 4);
        if (md_remove_push(ctx, (uint8_t *)lc, lc->cmdsize, lc->cmd)) return 1;
        printf("Exports trie: off=%u size=%u\n", ctx->exports_off, ctx->exports_size);
    } else if (lc->cmd == LC_DYLD_CHAINED_FIXUPS) {
        memcpy(&ctx->fixups_off, (const uint8_t *)lc + 8, 4);
        memcpy(&ctx->fixups_size, (const uint8_t *)lc + 12, 4);
        if (md_remove_push(ctx, (uint8_t *)lc, lc->cmdsize, lc->cmd)) return 1;
        printf("Chained fixups: off=%u size=%u\n", ctx->fixups_off, ctx->fixups_size);
    } else if (lc->cmd == LC_DYLD_INFO_ONLY) {
        ctx->has_dyld_info_only = 1;
    } else if (lc->cmd == LC_BUILD_VERSION) {
        const struct mc_build_version *bv = (const struct mc_build_version *)lc;
        if (bv->platform == MV_PLATFORM_MACOS &&
            ctx->n_macos_bv++ == 0) {
            ctx->bv_minos = bv->minos;
            ctx->bv_sdk = bv->sdk;
        }
        if (md_remove_push(ctx, (uint8_t *)lc, lc->cmdsize, lc->cmd)) return 1;
    } else if (lc->cmd == LC_VERSION_MIN_MACOSX) {
        ctx->has_version_min = 1;
    }
    return 0;
}

struct md_vctx {
    uint64_t seg_off[32];
    int nsegs;
    const struct dyld_info_command *di;
};

static int md_vcollect(const struct load_command *lc, void *ctx_) {
    struct md_vctx *c = ctx_;
    if (lc->cmd == LC_SEGMENT_64 && c->nsegs < 32)
        c->seg_off[c->nsegs++] = ((const struct segment_command_64 *)lc)->fileoff;
    else if (lc->cmd == LC_DYLD_INFO_ONLY)
        c->di = (const struct dyld_info_command *)lc;
    return 0;
}

struct md_op {
    const uint8_t *p, *end;
    uint64_t seg, off;
    unsigned times;
    int64_t ord;
    unsigned flags;
    const char *sym;
};

static int md_op_uleb(struct md_op *o, uint64_t *v) {
    int n = mu_decode(o->p, o->end, v);
    o->p += n;
    return n;
}

static int md_next_rebase(struct md_op *o) {
    while (!o->times) {
        if (o->p >= o->end) return -1;
        uint8_t b = *o->p++, imm = b & REBASE_IMMEDIATE_MASK;
        switch (b & REBASE_OPCODE_MASK) {
        case REBASE_OPCODE_DONE: return 0;
        case REBASE_OPCODE_SET_TYPE_IMM:
            if (imm != REBASE_TYPE_POINTER) return -1;
            break;
        case REBASE_OPCODE_SET_SEGMENT_AND_OFFSET_ULEB:
            o->seg = imm;
            if (!md_op_uleb(o, &o->off)) return -1;
            break;
        case REBASE_OPCODE_DO_REBASE_IMM_TIMES:
            o->times = imm;
            break;
        default: return -1;
        }
    }
    o->times--;
    return 1;
}

static int md_next_bind(struct md_op *o) {
    for (;;) {
        if (o->p >= o->end) return -1;
        uint8_t b = *o->p++, imm = b & BIND_IMMEDIATE_MASK;
        uint64_t v;
        switch (b & BIND_OPCODE_MASK) {
        case BIND_OPCODE_DONE: return 0;
        case BIND_OPCODE_SET_TYPE_IMM:
            if (imm != BIND_TYPE_POINTER) return -1;
            break;
        case BIND_OPCODE_SET_DYLIB_ORDINAL_IMM: o->ord = imm; break;
        case BIND_OPCODE_SET_DYLIB_ORDINAL_ULEB:
            if (!md_op_uleb(o, &v)) return -1;
            o->ord = (int64_t)v;
            break;
        case BIND_OPCODE_SET_DYLIB_SPECIAL_IMM:
            o->ord = imm ? (int8_t)(BIND_OPCODE_MASK | imm) : 0;
            break;
        case BIND_OPCODE_SET_SYMBOL_TRAILING_FLAGS_IMM:
            o->flags = imm;
            o->sym = (const char *)o->p;
            while (o->p < o->end && *o->p) o->p++;
            if (o->p++ >= o->end) return -1;
            break;
        case BIND_OPCODE_SET_SEGMENT_AND_OFFSET_ULEB:
            o->seg = imm;
            if (!md_op_uleb(o, &o->off)) return -1;
            break;
        case BIND_OPCODE_DO_BIND: return 1;
        default: return -1;
        }
    }
}

static int md_verify_fail(const char *what, uint32_t si, uint64_t off) {
    fprintf(stderr, "ERROR: verifying the conversion: %s (segment %u, offset 0x%llx); "
                    "refusing rather than writing a binary whose fixups are wrong\n",
            what, si, (unsigned long long)off);
    return -1;
}

static int md_verify(uint8_t *out, size_t out_len, uint32_t fixups_off,
                     const uint8_t *snap, uint64_t snap_lo, uint64_t snap_hi) {
    mi_image im;
    struct md_vctx vc;
    memset(&vc, 0, sizeof vc);
    uint64_t base = 0;
    if (mi_wrap(out, out_len, &im) != 0 || !mi_each_lc(&im, md_vcollect, &vc) || !vc.di ||
        (uint64_t)vc.di->rebase_off + vc.di->rebase_size > out_len ||
        (uint64_t)vc.di->bind_off + vc.di->bind_size > out_len)
        return md_verify_fail("the output has no readable LC_DYLD_INFO_ONLY", 0, 0);
    int has_base = mi_image_base(&im, &base) == 0;

    struct md_op rb, bd;
    memset(&rb, 0, sizeof rb); memset(&bd, 0, sizeof bd);
    rb.p = out + vc.di->rebase_off; rb.end = rb.p + vc.di->rebase_size;
    bd.p = out + vc.di->bind_off;   bd.end = bd.p + vc.di->bind_size;

    const struct cf_header *cfh = (const struct cf_header *)(out + fixups_off);
    const struct cf_starts_image *csi = (const struct cf_starts_image *)((const uint8_t *)cfh + cfh->starts_offset);
    const struct cf_import *imports = (const struct cf_import *)((const uint8_t *)cfh + cfh->imports_offset);
    const char *sympool = (const char *)cfh + cfh->symbols_offset;
    int rebases = 0, binds = 0;

    for (uint32_t si = 0; si < csi->seg_count; si++) {
        if (csi->seg_info_offset[si] == 0) continue;
        if (si >= (uint32_t)vc.nsegs) return md_verify_fail("fixups name a segment the output lacks", si, 0);
        const struct cf_starts_seg *ss = (const struct cf_starts_seg *)((const uint8_t *)csi + csi->seg_info_offset[si]);
        int fmt = ss->pointer_format;
        if (fmt != CF_PTR_64 && fmt != CF_PTR_64_OFFSET) return md_verify_fail("unknown pointer format", si, 0);
        for (uint16_t pg = 0; pg < ss->page_count; pg++) {
            if (ss->page_start[pg] == CF_START_NONE) continue;
            uint64_t off = (uint64_t)pg * ss->page_size + ss->page_start[pg];
            for (;;) {
                uint64_t pos = vc.seg_off[si] + off, raw, now;
                if (pos < snap_lo || pos + 8 > snap_hi || pos + 8 > out_len)
                    return md_verify_fail("a chain link lies outside the fixed-up segments", si, off);
                memcpy(&raw, snap + (pos - snap_lo), 8);
                memcpy(&now, out + pos, 8);
                if (raw >> 63) {
                    uint32_t ordinal = raw & 0xFFFFFF;
                    if (ordinal >= cfh->imports_count)
                        return md_verify_fail("a bind names an import the table lacks", si, off);
                    uint32_t bits = imports[ordinal].bits;
                    int64_t ord = (int8_t)(bits & 0xFF);
                    unsigned weak = (bits >> 8) & 1;
                    if (ord == -3) { ord = BIND_SPECIAL_DYLIB_FLAT_LOOKUP; weak = 1; }
                    if (md_next_bind(&bd) != 1 || bd.seg != si || bd.off != off)
                        return md_verify_fail("a bind was not emitted where the chain has it", si, off);
                    if (bd.ord != ord || !bd.sym || strcmp(bd.sym, sympool + (bits >> 9)) != 0 ||
                        ((bd.flags & BIND_SYMBOL_FLAGS_WEAK_IMPORT) != 0) != weak || now != 0)
                        return md_verify_fail("an emitted bind differs from the chain's", si, off);
                    bd.off += 8;
                    binds++;
                } else {
                    if (fmt == CF_PTR_64_OFFSET && !has_base)
                        return md_verify_fail("no image base for an offset rebase", si, off);
                    uint64_t want = md_cf_rebase_target(raw, fmt == CF_PTR_64_OFFSET, base);
                    if (md_next_rebase(&rb) != 1 || rb.seg != si || rb.off != off)
                        return md_verify_fail("a rebase was not emitted where the chain has it", si, off);
                    if (now != want)
                        return md_verify_fail("a rebased pointer holds the wrong target", si, off);
                    rb.off += 8;
                    rebases++;
                }
                uint64_t next = ((raw >> 51) & 0xFFF) * 4;
                if (!next) break;
                off += next;
            }
        }
    }
    if (md_next_rebase(&rb) != 0 || md_next_bind(&bd) != 0)
        return md_verify_fail("more fixups were emitted than the chains hold", 0, 0);
    printf("Verified %d rebases, %d binds against the chained fixups\n", rebases, binds);
    return 0;
}

int md_declassify(const char *path, uint8_t **out_buf, size_t *out_len) {
    /* Read file. The MDCL_SLACK of headroom is this conversion's own
     * requirement: it appends the rebuilt rebase/bind streams into the tail
     * of the buffer rather than reallocating, so the headroom has to be there
     * from the start. That is why mi_open alone could not serve this caller,
     * and it is why the read lives in here rather than in either front-end
     * -- the requirement travels with the code that depends on it (and
     * md_declassify_buf's other caller, src/edit.c, makes the same room with
     * a realloc of the image it already holds). */
    mi_image im;
    {
        int mo_rc = mi_open_slack(path, MDCL_SLACK, &im);
        if (mo_rc == MI_IO_ERROR) {
            /* An operational failure (couldn't open/read/allocate for the
             * file itself), not a judgement about its content -- MDCL_ERROR,
             * matching this conversion's other operational failures, not
             * MDCL_NOT_MACHO. MDCL_ERROR's own contract requires this
             * function to have already printed something; MDCL_NOT_MACHO's
             * requires the opposite (see declassify.h), so this is the one
             * place that boundary is decided. */
            fprintf(stderr, "%s: cannot open or read\n", path);
            return MDCL_ERROR;
        }
        if (mo_rc != 0) return MDCL_NOT_MACHO;
    }
    /* The allocation's real size is captured before mi_release empties the
     * image: it is the budget the appended rebase/bind streams have to fit
     * inside. This function, not the image, owns the buffer from here, and
     * hands it to the caller (or frees it) according to the conversion's
     * answer. */
    size_t fsize = im.size, cap = im.cap;
    uint8_t *buf = mi_release(&im);
    size_t len = 0;
    int rc = md_declassify_buf(buf, fsize, cap, &len, NULL);
    if (rc == MDCL_CONVERTED || rc == MDCL_PASSTHROUGH) {
        *out_buf = buf;
        *out_len = len;
    } else {
        free(buf);
    }
    return rc;
}

int md_declassify_buf(uint8_t *buf, size_t fsize, size_t cap, size_t *out_len,
                      md_report *rep) {
    /* What the two cleanup labels at the bottom hand back. Declared here
     * because a goto may not jump over its initialization. */
    int rc;
    uint8_t *snap = NULL;
    uint64_t snap_lo = UINT64_MAX, snap_hi = 0;

    mi_image im;
    if (mi_wrap(buf, fsize, &im) != 0) return MDCL_NOT_MACHO;
    /* Writable bytes past the end of the image. It is the budget the
     * appended rebase/bind streams have to fit inside, and it used to be
     * discarded -- the two memcpys below wrote into the slack without ever
     * asking how much of it there was. */
    size_t slack = cap > fsize ? cap - fsize : 0;
    struct mach_header_64 *hdr = im.hdr;

    /* __TEXT's vmaddr: the pre-slide base. Was a strcmp inside the walk below;
     * segname is a char[16] that need not be NUL-terminated, so strcmp could run
     * off the end of a 16-character name. mi_find_segment compares against the
     * field width instead. */
    struct segment_command_64 *text_seg = mi_find_segment(&im, "__TEXT");
    uint64_t image_base_vmaddr = text_seg ? text_seg->vmaddr : 0;

    /* Collect segments and find special load commands. `im` only views the
     * caller's buffer (mi_wrap), so a refusal here has nothing to free. */
    struct md_collect_ctx cctx;
    memset(&cctx, 0, sizeof cctx);
    if (!mi_each_lc(&im, md_collect_lc, &cctx)) {
        /* md_collect_lc already printed why. */
        return MDCL_REFUSED;
    }
    struct segment_command_64 **segs = cctx.segs;
    int nsegs = cctx.nsegs;
    uint32_t exports_off = cctx.exports_off, exports_size = cctx.exports_size;
    /* fixups_size is read inside md_collect_lc's own diagnostic printf and
     * nowhere after -- no local copy here, else it would be a genuinely new
     * "set but not used" warning this conversion introduced. */
    uint32_t fixups_off = cctx.fixups_off;
    int has_dyld_info_only = cctx.has_dyld_info_only;
    typeof(cctx.to_remove) to_remove;
    memcpy(to_remove, cctx.to_remove, sizeof to_remove);
    int n_remove = cctx.n_remove;

    /* Idempotency: a binary that already has LC_DYLD_INFO_ONLY and no chained
     * fixups has been through this conversion before (or never needed
     * patching), and re-running it would error out on the missing fixups.
     * Hand the input back unchanged so driver scripts can invoke the tool
     * safely on an already-converted binary. */
    if (!fixups_off && has_dyld_info_only) {
        printf("Already patched (LC_DYLD_INFO_ONLY present, no chained fixups) — passing through.\n");
        *out_len = fsize;
        return MDCL_PASSTHROUGH;
    }
    if (!fixups_off) { fprintf(stderr, "No chained fixups found\n"); return MDCL_REFUSED; }
    if (cctx.n_macos_bv > 1) {
        fprintf(stderr, "ERROR: %d macOS LC_BUILD_VERSION commands; refusing rather than "
                        "choose whose minimum to keep\n", cctx.n_macos_bv);
        return MDCL_REFUSED;
    }
    if (mv_foreign_platform(&im, "ERROR")) return MDCL_REFUSED;
    int keep =cctx.n_macos_bv == 1 && !cctx.has_version_min;
    uint32_t keep_len = keep ? (uint32_t)sizeof(struct version_min_command) : 0;
    printf("Found %d segments\n", nsegs);

    /* Parse chained fixups */
    struct cf_header *cfh = (struct cf_header *)(buf + fixups_off);
    struct cf_starts_image *csi = (struct cf_starts_image *)(buf + fixups_off + cfh->starts_offset);
    struct cf_import *imports = (struct cf_import *)(buf + fixups_off + cfh->imports_offset);
    char *sympool = (char *)(buf + fixups_off + cfh->symbols_offset);

    printf("Fixups v%u: %u imports, %u segs in starts\n",
           cfh->fixups_version, cfh->imports_count, csi->seg_count);

    /* Generate rebase and bind opcodes */
    struct opbuf rebase, bind;
    ob_init(&rebase); ob_init(&bind);
    /* An allocation failure is an operational failure, not a judgement about
     * the input, so it is MDCL_ERROR and not MDCL_REFUSED -- cli/drydock-macho-rewrite.c's
     * EX_REFUSED comment is explicit that "a malloc that failed" must not be
     * reported as a refusal. */
    if (rebase.overflow || bind.overflow) {
        fprintf(stderr, "ERROR: could not allocate the %d-byte rebase/bind opcode buffers\n", OB_CAP);
        rc = MDCL_ERROR;
        goto fail;
    }
    ob_byte(&rebase, REBASE_OPCODE_SET_TYPE_IMM | REBASE_TYPE_POINTER);
    ob_byte(&bind, BIND_OPCODE_SET_TYPE_IMM | BIND_TYPE_POINTER);

    int total_rebases = 0, total_binds = 0;

    for (uint32_t si = 0; si < csi->seg_count && si < (uint32_t)nsegs; si++) {
        if (csi->seg_info_offset[si] == 0) continue;
        uint64_t lo = segs[si]->fileoff, hi = lo + segs[si]->filesize;
        if (hi > fsize) hi = fsize;
        if (lo < snap_lo) snap_lo = lo;
        if (hi > snap_hi) snap_hi = hi;
    }
    if (snap_hi > snap_lo) {
        snap = malloc((size_t)(snap_hi - snap_lo));
        if (!snap) {
            fprintf(stderr, "ERROR: could not allocate %llu bytes to verify the conversion against\n",
                    (unsigned long long)(snap_hi - snap_lo));
            rc = MDCL_ERROR;
            goto fail;
        }
        memcpy(snap, buf + snap_lo, (size_t)(snap_hi - snap_lo));
    }

    for (uint32_t si = 0; si < csi->seg_count && si < (uint32_t)nsegs; si++) {
        if (csi->seg_info_offset[si] == 0) continue;
        struct cf_starts_seg *ss = (struct cf_starts_seg *)((uint8_t *)csi + csi->seg_info_offset[si]);
        printf("  Seg %u (%s): fmt=%u pages=%u segoff=0x%llx\n",
               si, segs[si]->segname, ss->pointer_format, ss->page_count, ss->segment_offset);

        for (uint16_t pg = 0; pg < ss->page_count; pg++) {
            uint16_t ps = ss->page_start[pg];
            if (ps == CF_START_NONE) continue;

            uint64_t off_in_seg = (uint64_t)pg * ss->page_size + ps;

            while (1) {
                uint64_t file_pos = segs[si]->fileoff + off_in_seg;
                if (file_pos + 8 > fsize) {
                    fprintf(stderr, "Fixup out of bounds at seg %u off 0x%llx\n", si, off_in_seg);
                    break;
                }
                uint8_t *ptr = buf + file_pos;
                uint64_t raw;
                memcpy(&raw, ptr, 8);
                int is_bind = (raw >> 63) & 1;
                uint32_t next;

                if (ss->pointer_format == CF_PTR_64 || ss->pointer_format == CF_PTR_64_OFFSET) {
                    /* Both formats: next is 12 bits at position 51, stride 4 */
                    next = ((raw >> 51) & 0xFFF) * 4;
                } else {
                    /* The one refusal inside the chain walk that abandons the
                     * whole conversion rather than this chain (the two below
                     * `break` out of one chain and keep going, exactly as they
                     * did in patch_macho's main). goto, because C has no way
                     * to `return` out of three loops without one. */
                    fprintf(stderr, "Unknown ptr format %u\n", ss->pointer_format);
                    goto refuse;
                }

                if (is_bind) {
                    uint32_t ordinal = raw & 0xFFFFFF;
                    if (ordinal >= cfh->imports_count) {
                        fprintf(stderr, "Bad ordinal %u\n", ordinal);
                        break;
                    }
                    uint32_t bits = imports[ordinal].bits;
                    int lib_ord = bits & 0xFF;
                    /* Handle signed 8-bit lib ordinal */
                    if (lib_ord > 127) lib_ord -= 256;
                    int weak = (bits >> 8) & 1;
                    uint32_t name_off = bits >> 9;
                    char *sym = sympool + name_off;

                    /* Emit bind opcodes. dyld in macOS 10.9 only understands
                     * special ordinals 0 (self), -1 (main exec), -2 (flat).
                     * -3 (weak lookup) is rejected with "bad special ordinal",
                     * so remap to flat lookup + weak-import flag. */
                    int effective_weak = weak;
                    int effective_ord = lib_ord;
                    if (lib_ord == -3) {
                        effective_ord = -2;
                        effective_weak = 1;
                    }
                    if (effective_ord < 0) {
                        ob_byte(&bind, BIND_OPCODE_SET_DYLIB_SPECIAL_IMM | (effective_ord & 0x0F));
                    } else if (effective_ord < 16) {
                        ob_byte(&bind, BIND_OPCODE_SET_DYLIB_ORDINAL_IMM | effective_ord);
                    } else {
                        ob_byte(&bind, BIND_OPCODE_SET_DYLIB_ORDINAL_ULEB);
                        ob_uleb(&bind, (uint64_t)effective_ord);
                    }
                    ob_byte(&bind, BIND_OPCODE_SET_SYMBOL_TRAILING_FLAGS_IMM | (effective_weak ? BIND_SYMBOL_FLAGS_WEAK_IMPORT : 0));
                    ob_str(&bind, sym);
                    ob_byte(&bind, BIND_OPCODE_SET_SEGMENT_AND_OFFSET_ULEB | si);
                    ob_uleb(&bind, off_in_seg);
                    ob_byte(&bind, BIND_OPCODE_DO_BIND);

                    memset(ptr, 0, 8); /* dyld will fill in */
                    total_binds++;
                } else {
                    /* Rebase. CF_PTR_64 stores a full VM address (with 8 high
                     * bits packed in the chain). CF_PTR_64_OFFSET stores an
                     * offset from image base — we have to add image_base so the
                     * classic REBASE (which adds slide, not slide+image_base)
                     * ends up at the right place. md_cf_rebase_target decodes
                     * both the same way md_verify checks them. */
                    uint64_t target = md_cf_rebase_target(raw, ss->pointer_format == CF_PTR_64_OFFSET,
                                                           image_base_vmaddr);

                    ob_byte(&rebase, REBASE_OPCODE_SET_SEGMENT_AND_OFFSET_ULEB | si);
                    ob_uleb(&rebase, off_in_seg);
                    ob_byte(&rebase, REBASE_OPCODE_DO_REBASE_IMM_TIMES | 1);

                    memcpy(ptr, &target, 8);
                    total_rebases++;
                }

                if (next == 0) break;
                off_in_seg += next;
            }
        }
    }

    ob_byte(&rebase, REBASE_OPCODE_DONE);
    ob_byte(&bind, BIND_OPCODE_DONE);
    /* Each stream's size is a multiple of 8, as ld64 writes it, so the
     * pieces after it stay 8-aligned. The padding is more DONE opcodes. */
    while (rebase.len % 8 && !rebase.overflow) ob_byte(&rebase, REBASE_OPCODE_DONE);
    while (bind.len % 8 && !bind.overflow) ob_byte(&bind, BIND_OPCODE_DONE);
    printf("Processed %d rebases, %d binds\n", total_rebases, total_binds);

    /* The deferred refusal ob_byte's bound sets up. Refusing rather than
     * guessing is the global rule, and the alternative here is not a guess but
     * a LIE: a stream cut off at OB_CAP describes some of the fixups and
     * silently drops the rest, producing a binary dyld loads with a fraction
     * of its pointers rebased. */
    if (rebase.overflow || bind.overflow) {
        fprintf(stderr, "ERROR: the rebuilt %s did not fit in the %d-byte opcode buffer "
                        "(%d rebases, %d binds); refusing rather than emitting a truncated "
                        "stream\n",
                rebase.overflow ? (bind.overflow ? "rebase and bind streams" : "rebase stream")
                                : "bind stream",
                OB_CAP, total_rebases, total_binds);
        goto refuse;
    }

    /* Remove old commands from the header (process in reverse order to maintain positions) */
    /* Sort by position descending */
    for (int i = 0; i < n_remove - 1; i++) {
        for (int j = i + 1; j < n_remove; j++) {
            if (to_remove[j].pos > to_remove[i].pos) {
                typeof(to_remove[0]) tmp = to_remove[i];
                to_remove[i] = to_remove[j];
                to_remove[j] = tmp;
            }
        }
    }

    uint8_t *lcmds_end = buf + sizeof(struct mach_header_64) + hdr->sizeofcmds;
    for (int i = 0; i < n_remove; i++) {
        uint8_t *pos = to_remove[i].pos;
        uint32_t sz = to_remove[i].size;
        size_t tail = lcmds_end - (pos + sz);
        memmove(pos, pos + sz, tail);
        lcmds_end -= sz;
        hdr->ncmds--;
        hdr->sizeofcmds -= sz;
        printf("Removed cmd at %ld (size %u)\n", pos - buf, sz);
    }
    struct md_collect_ctx moved;
    memset(&moved, 0, sizeof moved);
    mi_each_lc(&im, md_collect_lc, &moved);
    segs = moved.segs;
    nsegs = moved.nsegs;

    /* Add LC_DYLD_INFO_ONLY */
    /* Append data at end of file (aligned).
     *
     * Both streams and both 8-byte alignment roundings have to fit in the
     * slack past the image -- the `cap - fsize` bytes the caller provided:
     * the worst case is 7 wasted bytes before the rebase stream and 7 more
     * before the bind stream, hence the 14. The two memcpys below had no
     * bound of any kind before this, and the per-stream OB_CAP check above
     * does NOT subsume it: that bounds each stream at 1MB, not their sum
     * against whatever room the caller gave. It is a LIVE refusal, and the
     * one declassify.h promises md_declassify_buf's callers: a caller that
     * passes less than MDCL_SLACK is refused here when the streams do not
     * fit, never written past. Through md_declassify, which always reserves
     * MDCL_SLACK (2MB), it fires only when the two streams together come
     * closer than 14 bytes to their combined 2MB cap. */
    if (rebase.len + bind.len + 14 > slack) {
        fprintf(stderr, "ERROR: the rebuilt rebase (%zu bytes) and bind (%zu bytes) streams "
                        "do not fit in the %zu bytes of slack reserved past the file; "
                        "refusing rather than writing past the buffer\n",
                rebase.len, bind.len, slack);
        goto refuse;
    }
    size_t new_end = (fsize + 7) & ~7UL;
    uint32_t rebase_foff = (uint32_t)new_end;
    memcpy(buf + new_end, rebase.data, rebase.len);
    new_end += rebase.len;
    new_end = (new_end + 7) & ~7UL;
    uint32_t bind_foff = (uint32_t)new_end;
    memcpy(buf + new_end, bind.data, bind.len);
    new_end += bind.len;

    /* Check space for new load command.
     * __TEXT segment starts at fileoff=0 (includes header), but actual section
     * data starts much later. Find first section offset: it is where the
     * header pad ends. */
    uint32_t first_sect_off = 0;
    for (int i = 0; i < nsegs; i++) {
        struct section_64 *sect = (struct section_64 *)((uint8_t *)segs[i] + sizeof(struct segment_command_64));
        for (uint32_t j = 0; j < segs[i]->nsects; j++) {
            if (sect[j].offset > 0 && (first_sect_off == 0 || sect[j].offset < first_sect_off))
                first_sect_off = sect[j].offset;
        }
    }
    /* No section has file data, so nothing in the image says where the pad
     * ends. This used to assume 4096, a guess rather than a bound. */
    if (first_sect_off == 0) {
        fprintf(stderr, "ERROR: no section data bounds the header pad; "
                        "refusing rather than guess where it ends\n");
        goto refuse;
    }
    /* The offset is read from the file (mi_wrap validates load commands, not
     * section file ranges), and past the end of the image it is no bound. */
    if (first_sect_off > fsize) {
        fprintf(stderr, "ERROR: the first section's file offset (%u) lies past the end "
                        "of the image (%zu bytes); refusing rather than guess where the "
                        "header pad ends\n", first_sect_off, fsize);
        goto refuse;
    }
    uint8_t *first_data = buf + first_sect_off;
    if (lcmds_end + keep_len + 48 > first_data) {
        fprintf(stderr, "ERROR: No room for LC_DYLD_INFO_ONLY (need %u bytes, have %ld)\n",
                48 + keep_len, first_data - lcmds_end);
        goto refuse;
    }
    if (keep) {
        struct version_min_command *vm = (struct version_min_command *)lcmds_end;
        vm->cmd = LC_VERSION_MIN_MACOSX;
        vm->cmdsize = keep_len;
        vm->version = cctx.bv_minos;
        vm->sdk = cctx.bv_sdk;
        lcmds_end += keep_len;
        hdr->ncmds++;
        hdr->sizeofcmds += keep_len;
    }

    struct dyld_info_command *di = (struct dyld_info_command *)lcmds_end;
    memset(di, 0, 48);
    di->cmd = LC_DYLD_INFO_ONLY;
    di->cmdsize = 48;
    di->rebase_off = rebase_foff;
    di->rebase_size = (uint32_t)rebase.len;
    di->bind_off = bind_foff;
    di->bind_size = (uint32_t)bind.len;
    di->export_off = exports_off;
    di->export_size = exports_size;
    hdr->ncmds++;
    hdr->sizeofcmds += 48;

    printf("Added LC_DYLD_INFO_ONLY: rebase=%u+%zu bind=%u+%zu exports=%u+%u\n",
           rebase_foff, rebase.len, bind_foff, bind.len, exports_off, exports_size);

    /* Extend __LINKEDIT segment to cover the appended opcode data — dyld only
     * accesses file ranges declared by some segment, and our new data lives
     * past the old __LINKEDIT end. */
    struct segment_command_64 *linkedit = NULL;
    for (int i = 0; i < nsegs; i++) {
        if (strcmp(segs[i]->segname, "__LINKEDIT") == 0) { linkedit = segs[i]; break; }
    }
    if (!linkedit) { fprintf(stderr, "No __LINKEDIT segment found\n"); goto refuse; }
    uint64_t needed_end = new_end;
    uint64_t new_filesize = needed_end - linkedit->fileoff;
    uint64_t new_vmsize = (new_filesize + 0xFFF) & ~0xFFFUL;
    uint64_t linkedit_before = linkedit->filesize;
    if (new_filesize > linkedit->filesize) {
        printf("Extending __LINKEDIT: filesize %llu -> %llu, vmsize %llu -> %llu\n",
               linkedit->filesize, new_filesize, linkedit->vmsize, new_vmsize);
        linkedit->filesize = new_filesize;
        linkedit->vmsize = new_vmsize;
    }

    if (md_verify(buf, new_end, fixups_off, snap, snap_lo, snap_hi) != 0) goto refuse;

    *out_len = new_end;
    if (rep) {
        /* The removal table in load-command order is md_collect_lc's own,
         * cctx.to_remove: the local copy above was sorted by position
         * descending for the removal loop. */
        memset(rep, 0, sizeof *rep);
        rep->rebases = total_rebases;
        rep->binds = total_binds;
        rep->rebase_bytes = rebase.len;
        rep->bind_bytes = bind.len;
        rep->appended = new_end - fsize;
        for (int i = 0; i < cctx.n_remove; i++) rep->stripped[i] = cctx.to_remove[i].cmd;
        rep->n_stripped = cctx.n_remove;
        rep->kept_version_min = keep;
        rep->kept_minos = cctx.bv_minos;
        rep->kept_sdk = cctx.bv_sdk;
        rep->linkedit_before = linkedit_before;
        rep->linkedit_after = linkedit->filesize;
    }
    free(rebase.data); free(bind.data); free(snap);
    return MDCL_CONVERTED;

    /* Every refusal raised after the opcode buffers exist reaches here instead
     * of returning where it stands. patch_macho's main() could just `return 1`
     * and let exit() reclaim everything; a library function has to hand back
     * the memory it took, and hand back nothing else -- *out_len is untouched
     * on every negative return, which is what declassify.h promises callers,
     * and `buf` is the caller's to free. `fail` is the same cleanup for a
     * caller that has already chosen a different code (MDCL_ERROR); it must
     * not be reached with rc unset. */
refuse:
    rc = MDCL_REFUSED;
fail:
    free(rebase.data); free(bind.data); free(snap);
    return rc;
}
