/* macho_walk.c -- see macho_walk.h. Read-only; the bounds checks mirror image.c's
 * mi_validate but cover 32-bit images too, and nothing here is shared with it so
 * the rewriter's validation stays untouched. */
#include "macho_walk.h"
#include "mach_compat.h"

#include <string.h>

#ifndef LC_CODE_SIGNATURE
#define LC_CODE_SIGNATURE 0x1d
#endif
#ifndef S_GB_ZEROFILL
#define S_GB_ZEROFILL 0xc
#endif
#ifndef S_THREAD_LOCAL_ZEROFILL
#define S_THREAD_LOCAL_ZEROFILL 0x12
#endif

/* Fields are read with memcpy: a slice inside a fat file need not be aligned. */
static uint32_t rd32(const uint8_t *p) { uint32_t v; memcpy(&v, p, 4); return v; }
static uint64_t rd64(const uint8_t *p) { uint64_t v; memcpy(&v, p, 8); return v; }

/* spec: segname/sectname are 16 bytes, not necessarily NUL-terminated. */
static void name16(char dst[17], const uint8_t *src) { memcpy(dst, src, 16); dst[16] = 0; }

/* Header facts plus where the load commands sit. */
typedef struct { mw_facts f; size_t hdrsz; uint32_t ncmds, sizeofcmds; } hdr_info;

typedef struct { uint64_t fileoff, filesize; uint32_t nsects; const uint8_t *sects; } seg_view;

static size_t segsz(int is64)  { return is64 ? sizeof(struct segment_command_64) : sizeof(struct segment_command); }
static size_t sectsz(int is64) { return is64 ? sizeof(struct section_64) : sizeof(struct section); }

static int read_hdr(const uint8_t *s, size_t n, hdr_info *h) {
    if (n < 4) return -1;
    uint32_t magic = rd32(s);
    int is64;
    if (magic == MH_MAGIC_64) is64 = 1;
    else if (magic == MH_MAGIC) is64 = 0;
    else return -1;   /* unknown, or a byte-swapped (big-endian) image */
    h->hdrsz = is64 ? sizeof(struct mach_header_64) : sizeof(struct mach_header);
    if (n < h->hdrsz) return -1;
    memset(&h->f, 0, sizeof h->f);
    h->f.is64 = is64;
    h->f.cputype = rd32(s + 4);
    h->f.cpusubtype = rd32(s + 8);
    h->ncmds = rd32(s + 16);
    h->sizeofcmds = rd32(s + 20);
    if ((size_t)h->sizeofcmds > n - h->hdrsz) return -1;   /* n >= hdrsz, checked above */
    return 0;
}

/* Validates the command at `off` (relative to the first command) and returns
 * its cmdsize, or 0 when malformed. */
static uint32_t lc_at(const uint8_t *s, const hdr_info *h, size_t off) {
    if (off + sizeof(struct load_command) > h->sizeofcmds) return 0;
    const uint8_t *p = s + h->hdrsz + off;
    uint32_t cmd = rd32(p), size = rd32(p + 4);
    if (size < sizeof(struct load_command)) return 0;
    /* spec: load commands are a multiple of 4 bytes in a 32-bit image, 8 in 64-bit. */
    if (size % (h->f.is64 ? 8 : 4) != 0) return 0;
    if (size > h->sizeofcmds - off) return 0;
    if (cmd == (h->f.is64 ? LC_SEGMENT_64 : LC_SEGMENT)) {
        /* nsects is a full uint32_t; widen before multiplying so the check is exact. */
        uint64_t want = (uint64_t)segsz(h->f.is64) + (uint64_t)rd32(p + (h->f.is64 ? 64 : 48)) * sectsz(h->f.is64);
        if (size != want) return 0;
    } else if (cmd == LC_CODE_SIGNATURE) {
        if (size < sizeof(struct linkedit_data_command)) return 0;
    }
    return size;
}

static void seg_of(const uint8_t *p, int is64, seg_view *g) {
    if (is64) {
        g->fileoff = rd64(p + 40); g->filesize = rd64(p + 48); g->nsects = rd32(p + 64);
    } else {
        g->fileoff = rd32(p + 32); g->filesize = rd32(p + 36); g->nsects = rd32(p + 48);
    }
    g->sects = p + segsz(is64);
}

/* Validates everything mw_read promises. Fills h->f. */
static int scan(const uint8_t *s, size_t n, hdr_info *h) {
    if (read_hdr(s, n, h) != 0) return -1;
    size_t off = 0;
    for (uint32_t i = 0; i < h->ncmds; i++) {
        uint32_t size = lc_at(s, h, off);
        if (!size) return -1;
        const uint8_t *p = s + h->hdrsz + off;
        uint32_t cmd = rd32(p);
        if (cmd == (h->f.is64 ? LC_SEGMENT_64 : LC_SEGMENT)) {
            seg_view g;
            seg_of(p, h->f.is64, &g);
            if (g.fileoff > n || g.filesize > n - g.fileoff) return -1;
        } else if (cmd == LC_CODE_SIGNATURE) {
            uint32_t dataoff = rd32(p + 8), datasize = rd32(p + 12);
            /* A second signature command is as malformed as a blob past the end. */
            if (h->f.has_sig) return -1;
            if (dataoff > n || datasize > n - dataoff) return -1;
            h->f.has_sig = 1; h->f.dataoff = dataoff; h->f.datasize = datasize;
        }
        off += size;
    }
    return 0;
}

int mw_read(const uint8_t *slice, size_t n, mw_facts *out) {
    hdr_info h;
    if (scan(slice, n, &h) != 0) return -1;
    *out = h.f;
    return 0;
}

static int occupies_file(uint32_t flags, uint64_t size) {
    uint32_t type = flags & 0xff;   /* SECTION_TYPE */
    if (type == S_ZEROFILL || type == S_GB_ZEROFILL || type == S_THREAD_LOCAL_ZEROFILL) return 0;
    return size != 0;
}

int mw_place_of(const uint8_t *s, size_t n, uint64_t off, mw_place *out) {
    hdr_info h;
    if (scan(s, n, &h) != 0 || off >= n) return -1;
    memset(out, 0, sizeof *out);
    if (off < h.hdrsz + (uint64_t)h.sizeofcmds) { out->segname[0] = '-'; return 0; }

    int is64 = h.f.is64;
    size_t at = 0;
    for (uint32_t i = 0; i < h.ncmds; i++) {
        uint32_t size = lc_at(s, &h, at);   /* already proved by scan */
        const uint8_t *p = s + h.hdrsz + at;
        at += size;
        if (rd32(p) != (is64 ? LC_SEGMENT_64 : LC_SEGMENT)) continue;
        seg_view g;
        seg_of(p, is64, &g);
        if (g.filesize == 0 || off < g.fileoff || off - g.fileoff >= g.filesize) continue;
        name16(out->segname, p + 8);
        for (uint32_t k = 0; k < g.nsects; k++) {
            const uint8_t *t = g.sects + (size_t)k * sectsz(is64);
            uint64_t soff, ssize; uint32_t flags;
            if (is64) { ssize = rd64(t + 40); soff = rd32(t + 48); flags = rd32(t + 64); }
            else      { ssize = rd32(t + 36); soff = rd32(t + 40); flags = rd32(t + 56); }
            if (!occupies_file(flags, ssize)) continue;
            if (off >= soff && off - soff < ssize) { name16(out->sectname, t); return 0; }
        }
        return 0;
    }
    return 0;   /* inside the slice, in no segment: segname "" */
}
