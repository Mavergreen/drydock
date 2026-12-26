/* fat.c — validate and read a fat (universal) Mach-O's arch table. See fat.h. */

#include "fat.h"
#include "mach_compat.h"

#include <mach-o/fat.h>
#include <libkern/OSByteOrder.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static uint32_t mfat_swap32(uint32_t v) { return OSSwapInt32(v); }

/* `swap` set: the field is big-endian on disk and this host is not. */
static uint32_t mfat_rd32(const uint8_t *p, int swap) {
    uint32_t v;
    memcpy(&v, p, 4);
    return swap ? mfat_swap32(v) : v;
}

static uint64_t mfat_rd64(const uint8_t *p, int swap) {
    uint64_t v;
    memcpy(&v, p, 8);
    return swap ? ((uint64_t)mfat_swap32((uint32_t)v) << 32) | mfat_swap32((uint32_t)(v >> 32)) : v;
}

typedef struct { uint64_t start, end; } mfat_range;

/* Do any two slices overlap: does each start before the other ends? An empty slice then overlaps one that holds it
 * strictly inside, and nothing at an edge. 1, 0, or -1 for no memory. A merge sort, because the table is the file's
 * and qsort promises no bound; then, while no two overlap, only the last non-empty slice can reach the next one. */
static int mfat_overlaps(const mfat_arch64 *t, uint32_t n) {
    if (n < 2) return 0;
    mfat_range *from = (mfat_range *)calloc(n, sizeof *from), *to = (mfat_range *)calloc(n, sizeof *to);
    mfat_range last = { 0, 0 };
    int found = from && to ? 0 : -1;
    for (uint32_t i = 0; found == 0 && i < n; i++) {
        from[i].start = t[i].offset;
        from[i].end = t[i].offset + t[i].size;
    }
    for (size_t run = 1; found == 0 && run < n; run *= 2) {
        for (size_t lo = 0; lo < n; lo += 2 * run) {
            size_t mid = lo + run < n ? lo + run : n, hi = mid + run < n ? mid + run : n, a = lo, b = mid;
            for (size_t k = lo; k < hi; k++)
                to[k] = b == hi || (a < mid && from[a].start <= from[b].start) ? from[a++] : from[b++];
        }
        mfat_range *swap = from; from = to; to = swap;
    }
    for (uint32_t i = 0; found == 0 && i < n; i++) {
        int empty = from[i].start == from[i].end;
        if (from[i].start < last.end && (!empty || last.start < from[i].start)) found = 1;
        if (!empty) last = from[i];
    }
    free(from);
    free(to);
    return found;
}

/* One validator for both container widths; `allow64` admits FAT_MAGIC_64/
 * FAT_CIGAM_64. Entries are checked in 64 bits throughout, so a wide offset
 * or size cannot wrap. On success *tab (if non-NULL) receives a malloc'd
 * table of the decoded entries (NULL when narch is 0). */
static int mfat_validate(const uint8_t *buf, size_t size, int allow64, uint32_t *narch_out,
                         int *swapped_out, mfat_arch64 **tab) {
    if (size < sizeof(struct fat_header)) return MFAT_MALFORMED;

    uint32_t magic = mfat_rd32(buf, 0);
    int wide = allow64 && (magic == FAT_MAGIC_64 || magic == FAT_CIGAM_64);
    if (magic != FAT_MAGIC && magic != FAT_CIGAM && !wide) return MFAT_MALFORMED;
    int swap = (magic == FAT_CIGAM || magic == FAT_CIGAM_64);
    size_t entsz = wide ? 32 : sizeof(struct fat_arch);

    uint32_t narch = mfat_rd32(buf + 4, swap);

    /* Widen to uint64_t before multiplying, same reasoning as image.c's
     * LC_SEGMENT_64/nsects check: the maximum product fits easily in 64
     * bits, so this bound can never itself overflow. */
    uint64_t region = (uint64_t)sizeof(struct fat_header) +
                       (uint64_t)narch * entsz;
    if (region > size) return MFAT_MALFORMED;

    /* Collect every entry's offset+size, validating each individually
     * against the file and the header/table region as before, so a second
     * pass can also check that no two DECLARED slices overlap EACH OTHER.
     * That is a read-side malformation independent of what any caller
     * intends to do with the file: two arch entries that already alias the
     * same bytes describe an ill-formed fat file, and catching that here is
     * cheaper than every writer having to reason about what a rewrite of it
     * should mean (this is exactly what let change_dylib's reassembly
     * silently place two REWRITTEN slices at the same output offset --
     * closed on the write side in process_fat, and closed here too so a
     * malformed INPUT is refused before either tool does anything with it). */
    mfat_arch64 *t = NULL;
    if (narch) {
        t = (mfat_arch64 *)malloc((size_t)narch * sizeof *t);
        if (!t) return MFAT_IO_ERROR;
    }

    for (uint32_t i = 0; i < narch; i++) {
        const uint8_t *e = buf + sizeof(struct fat_header) + (size_t)i * entsz;
        mfat_arch64 *a = &t[i];
        a->cputype = mfat_rd32(e, swap);
        a->cpusubtype = mfat_rd32(e + 4, swap);
        if (wide) {
            a->offset = mfat_rd64(e + 8, swap);
            a->size = mfat_rd64(e + 16, swap);
            a->align = mfat_rd32(e + 24, swap);
        } else {
            a->offset = mfat_rd32(e + 8, swap);
            a->size = mfat_rd32(e + 12, swap);
            a->align = mfat_rd32(e + 16, swap);
        }
        /* A slice cannot start before the region that describes it -- that
         * would let it alias the fat header/arch table itself. */
        if (a->offset < region || a->size > size || a->offset > size - a->size) {
            free(t); return MFAT_MALFORMED;
        }
    }

    int overlap = mfat_overlaps(t, narch);
    if (overlap) { free(t); return overlap < 0 ? MFAT_IO_ERROR : MFAT_MALFORMED; }
    if (tab) *tab = t; else free(t);

    *narch_out = narch;
    *swapped_out = swap;
    return 0;
}

int mfat_parse(const uint8_t *buf, size_t size, uint32_t *narch_out, int *swapped_out) {
    return mfat_validate(buf, size, 0, narch_out, swapped_out, NULL);
}

int mfat_parse_any(const uint8_t *buf, size_t size, mfat_arch64 **archs, uint32_t *n) {
    int swapped;
    mfat_arch64 *t = NULL;
    uint32_t cnt;
    *archs = NULL;
    int rc = mfat_validate(buf, size, 1, &cnt, &swapped, &t);
    if (rc != 0) return rc;
    *archs = t;
    *n = cnt;
    return 0;
}

void mfat_get(const uint8_t *buf, int swapped, uint32_t idx, mfat_arch *out) {
    const uint8_t *a = buf + sizeof(struct fat_header) + (size_t)idx * sizeof(struct fat_arch);
    out->cputype     = mfat_rd32(a, swapped);
    out->cpusubtype  = mfat_rd32(a + 4, swapped);
    out->offset      = mfat_rd32(a + 8, swapped);
    out->size        = mfat_rd32(a + 12, swapped);
    out->align       = mfat_rd32(a + 16, swapped);
}

int mfat_rewrite(uint8_t **pbuf, size_t *psize, uint32_t narch, int swapped,
                 mfat_slice_fn fn, mfat_placed_fn placed, void *ctx, int *modified) {
    *modified = 0;
    const uint8_t *buf = *pbuf;
    size_t n = narch ? narch : 1;
    uint8_t   **sbuf  = (uint8_t **)calloc(n, sizeof *sbuf);
    size_t     *ssize = (size_t *)calloc(n, sizeof *ssize);
    mfat_arch  *arch  = (mfat_arch *)calloc(n, sizeof *arch);
    uint64_t   *noff  = (uint64_t *)calloc(n, sizeof *noff);
    uint8_t    *newbuf = NULL;
    uint32_t    held = 0;   /* how many sbuf[] entries are allocated */
    int rc = 0;

    if (!sbuf || !ssize || !arch || !noff) {
        fprintf(stderr, "ERROR: out of memory\n");
        rc = MFAT_IO_ERROR;
        goto out;
    }
    for (uint32_t i = 0; i < narch; i++) {
        mfat_get(buf, swapped, i, &arch[i]);
        sbuf[i] = (uint8_t *)malloc(arch[i].size ? arch[i].size : 1);
        if (!sbuf[i]) { fprintf(stderr, "ERROR: out of memory\n"); rc = MFAT_IO_ERROR; goto out; }
        held = i + 1;
        memcpy(sbuf[i], buf + arch[i].offset, arch[i].size);
        ssize[i] = arch[i].size;
        int changed = 0;
        int frc = fn(&sbuf[i], &ssize[i], &arch[i], i, &changed, ctx);
        if (frc != 0) { rc = frc; goto out; }
        if (changed) *modified = 1;
    }
    if (!*modified) goto out;

    /* Reassemble: each slice keeps its original offset until some earlier
     * slice's size actually changed; from then on later slices pack
     * sequentially, honoring each slice's own (preserved) alignment.
     *
     * `cursor` tracks where the NEXT slice may start, which only means
     * "the end of the file" when the arch table happens to be in ascending
     * offset order -- nothing in the fat format requires that (lipo merely
     * happens to emit it that way). A fat file with, say, arch[0] at a
     * HIGHER offset than arch[1] is legal and both entries can independently
     * pass the offset+size-in-bounds check in mfat_parse. Sizing the output
     * buffer from `cursor` (the LAST slice processed) instead of the
     * MAXIMUM end across every slice undersizes the allocation whenever the
     * table isn't ascending, and the memcpy below then writes past it --
     * heap corruption in the best case, and an exit-0 write of a truncated,
     * silently-corrupted file in the worst, since the caller would then write
     * exactly `newbuf`'s (too-small) size back over the real input. Track
     * the true maximum explicitly so the allocation is never smaller than
     * every slice it has to hold, regardless of table order. */
    int shift = 0;
    uint64_t cursor = 0, max_end = 0;
    for (uint32_t j = 0; j < narch; j++) {
        uint64_t want;
        if (!shift) {
            want = arch[j].offset;
        } else {
            uint32_t shift_amt = arch[j].align > 31 ? 31 : arch[j].align;  /* hostile input guard */
            uint64_t a = (uint64_t)1 << shift_amt;
            want = (cursor + a - 1) & ~(a - 1);
        }
        noff[j] = want;
        cursor = want + ssize[j];
        if (cursor > max_end) max_end = cursor;
        if (ssize[j] != arch[j].size) shift = 1;
    }

    /* Refuse rather than guess: an unshifted slice keeps its ORIGINAL offset
     * unconditionally (see above), but a later, SHIFTED slice's sequential
     * packing has no idea where that still-fixed slice sits -- on a
     * non-ascending table it can walk a shifted slice's new range right on
     * top of a still-fixed one's. That is silent data loss with an exit 0
     * (the final memcpy below would just overwrite one slice's bytes with
     * another's) -- exactly the failure class the previous fix closed the
     * memory-safety half of; this closes the correctness half. Check every
     * pair -- not just neighbors in table order, since the colliding pair
     * need not be adjacent -- BEFORE allocating or writing anything, so a
     * refusal here leaves the input completely untouched. */
    for (uint32_t a = 0; a < narch; a++) {
        uint64_t a0 = noff[a], a1 = a0 + ssize[a];
        for (uint32_t b = a + 1; b < narch; b++) {
            uint64_t b0 = noff[b], b1 = b0 + ssize[b];
            if (a0 < b1 && b0 < a1) {
                fprintf(stderr, "ERROR: reassembly would place arch %u [%llu,%llu) and "
                                "arch %u [%llu,%llu) at overlapping offsets; refusing "
                                "rather than guess a different layout\n",
                        a, (unsigned long long)a0, (unsigned long long)a1,
                        b, (unsigned long long)b0, (unsigned long long)b1);
                rc = MFAT_MALFORMED;
                goto out;
            }
        }
    }

    newbuf = (uint8_t *)calloc(1, (size_t)max_end);
    if (!newbuf) {
        fprintf(stderr, "ERROR: out of memory reassembling the fat file\n");
        rc = MFAT_IO_ERROR;
        goto out;
    }
    struct fat_header *nfh = (struct fat_header *)newbuf;
    nfh->magic = swapped ? mfat_swap32(FAT_MAGIC) : FAT_MAGIC;
    nfh->nfat_arch = swapped ? mfat_swap32(narch) : narch;
    struct fat_arch *nar = (struct fat_arch *)(newbuf + sizeof(struct fat_header));
    for (uint32_t j = 0; j < narch; j++) {
        uint32_t o = (uint32_t)noff[j], s = (uint32_t)ssize[j];
        nar[j].cputype    = (cpu_type_t)(swapped ? mfat_swap32(arch[j].cputype) : arch[j].cputype);
        nar[j].cpusubtype = (cpu_subtype_t)(swapped ? mfat_swap32(arch[j].cpusubtype) : arch[j].cpusubtype);
        nar[j].offset = swapped ? mfat_swap32(o) : o;
        nar[j].size   = swapped ? mfat_swap32(s) : s;
        nar[j].align  = swapped ? mfat_swap32(arch[j].align) : arch[j].align;
        memcpy(newbuf + noff[j], sbuf[j], ssize[j]);
        if (placed) placed(&arch[j], j, noff[j], ssize[j], ctx);
    }
    free(*pbuf);
    *pbuf = newbuf;
    *psize = (size_t)max_end;   /* NOT cursor -- see the comment above the layout loop */

out:
    for (uint32_t j = 0; j < held; j++) free(sbuf[j]);
    free(sbuf); free(ssize); free(arch); free(noff);
    return rc;
}
