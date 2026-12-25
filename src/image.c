/* image.c — open, validate, iterate a 64-bit Mach-O. See image.h. */

#include "image.h"
#include "mach_compat.h"

#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

/* Segment and section names are char[16] and are NOT required to be
 * NUL-terminated -- a name of exactly 16 characters fills the field. strcmp
 * would run off the end of one; strncmp against the field width is the
 * comparison the format actually calls for. */
static int name_eq(const char *field, const char *want) {
    return strncmp(field, want, 16) == 0;
}

/* The least cmdsize a command of kind `cmd` may have: the size of the struct
 * a reader here casts it to, and of a bare load_command for any other. */
static uint32_t mi_min_cmdsize(uint32_t cmd) {
    switch (cmd) {
    case LC_SEGMENT_64:
        return sizeof(struct segment_command_64);
    case LC_SYMTAB:
        return sizeof(struct symtab_command);
    case LC_DYSYMTAB:
        return sizeof(struct dysymtab_command);
    case LC_LOAD_DYLIB: case LC_ID_DYLIB: case LC_LOAD_WEAK_DYLIB: case LC_REEXPORT_DYLIB:
    case LC_LOAD_UPWARD_DYLIB: case LC_LAZY_LOAD_DYLIB:
        return sizeof(struct dylib_command);
    case LC_ROUTINES_64:
        return sizeof(struct routines_command_64);
    case LC_TWOLEVEL_HINTS:
        return sizeof(struct twolevel_hints_command);
    case LC_UUID:
        return sizeof(struct uuid_command);
    case LC_RPATH:
        return sizeof(struct rpath_command);
    case LC_CODE_SIGNATURE: case LC_SEGMENT_SPLIT_INFO: case LC_FUNCTION_STARTS:
    case LC_DATA_IN_CODE: case LC_DYLIB_CODE_SIGN_DRS: case LC_LINKER_OPTIMIZATION_HINT:
    case LC_DYLD_EXPORTS_TRIE: case LC_DYLD_CHAINED_FIXUPS:
        return sizeof(struct linkedit_data_command);
    case LC_ENCRYPTION_INFO:
        return sizeof(struct encryption_info_command);
    case LC_ENCRYPTION_INFO_64:
        return sizeof(struct encryption_info_command_64);
    case LC_DYLD_INFO: case LC_DYLD_INFO_ONLY:
        return sizeof(struct dyld_info_command);
    case LC_VERSION_MIN_MACOSX:
        return sizeof(struct version_min_command);
    case LC_MAIN:
        return sizeof(struct entry_point_command);
    case LC_BUILD_VERSION:
        return sizeof(struct mc_build_version);
    }
    return sizeof(struct load_command);
}

/* Shared by mi_open_slack and mi_wrap: is `buf[0..size)` a 64-bit Mach-O whose
 * load commands fit inside it? The load commands must fit in the buffer, each
 * must be as long as its kind's struct (mi_min_cmdsize) and not stride past
 * the end of the region, AND -- the part a bare cmdsize/sizeofcmds bound misses -- an
 * LC_SEGMENT_64's own cmdsize must actually cover its trailing section_64
 * array, since nsects is what every section walk (mi_find_section,
 * mg_first_sect_off) trusts. A rewriter that trusts one of these without
 * checking is the failure this prevents, and it is why every caller gets to
 * drop its own bounds check. Returns 0 and sets *hdr_out on success, non-zero
 * otherwise. */
static int mi_validate(const uint8_t *buf, size_t size, struct mach_header_64 **hdr_out) {
    if (size < sizeof(struct mach_header_64)) return 1;

    struct mach_header_64 *hdr = (struct mach_header_64 *)buf;
    if (hdr->magic != MH_MAGIC_64) return 1;

    size_t region = sizeof(*hdr) + (size_t)hdr->sizeofcmds;
    if (region > size) return 1;

    size_t off = 0;
    for (uint32_t i = 0; i < hdr->ncmds; i++) {
        if (off + sizeof(struct load_command) > (size_t)hdr->sizeofcmds) return 1;
        const struct load_command *lc =
            (const struct load_command *)(buf + sizeof(*hdr) + off);
        if (lc->cmdsize < mi_min_cmdsize(lc->cmd)) return 1;
        /* 64-bit Mach-O requires every load command to be a multiple of 8
         * bytes (so 64-bit fields inside later commands stay naturally
         * aligned); an unaligned cmdsize is malformed, not merely unusual.
         * Without this check one is silently accepted and walked -- every
         * `p += lc->cmdsize` in this file and every caller that trusts this
         * validation (mg_first_sect_off and friends in src/grow.c,
         * rewrite.c's mr_build_lcs_lc, ordinals.c's mo_map_build) inherits
         * whatever misalignment this let through. */
        if (lc->cmdsize % 8 != 0) return 1;
        if (off + lc->cmdsize > (size_t)hdr->sizeofcmds) return 1;

        if (lc->cmd == LC_SEGMENT_64) {
            const struct segment_command_64 *seg = (const struct segment_command_64 *)lc;
            /* nsects is a full uint32_t; widen to uint64_t before multiplying
             * so the bound check itself can never overflow -- the maximum
             * product (UINT32_MAX * sizeof(section_64)) fits easily in 64
             * bits, so this is an exact check, not a heuristic one. */
            uint64_t want = (uint64_t)sizeof(struct segment_command_64) +
                            (uint64_t)seg->nsects * sizeof(struct section_64);
            if (lc->cmdsize != want) return 1;
        }

        off += lc->cmdsize;
    }

    *hdr_out = hdr;
    return 0;
}

int mi_open(const char *path, mi_image *out) {
    return mi_open_slack(path, 0, out);
}

int mi_open_slack(const char *path, size_t slack, mi_image *out) {
    int fd = open(path, O_RDONLY);
    if (fd < 0) return MI_IO_ERROR;

    struct stat st;
    if (fstat(fd, &st) != 0) { close(fd); return MI_IO_ERROR; }
    /* A decision about what the file's own size says, not a syscall failing
     * -- MI_NOT_MACHO, not MI_IO_ERROR (see that constant's own comment in
     * image.h). */
    if (st.st_size < (off_t)sizeof(struct mach_header_64)) { close(fd); return MI_NOT_MACHO; }

    size_t cap = (size_t)st.st_size + slack;
    if (cap < (size_t)st.st_size) { close(fd); return MI_IO_ERROR; }   /* overflow */
    uint8_t *buf = (uint8_t *)malloc(cap);
    if (!buf) { close(fd); return MI_IO_ERROR; }
    if (read(fd, buf, (size_t)st.st_size) != (ssize_t)st.st_size) {
        free(buf); close(fd); return MI_IO_ERROR;
    }
    close(fd);

    struct mach_header_64 *hdr;
    if (mi_validate(buf, (size_t)st.st_size, &hdr) != 0) { free(buf); return MI_NOT_MACHO; }

    out->buf   = buf;
    out->size  = (size_t)st.st_size;
    out->cap   = cap;
    out->hdr   = hdr;
    out->owned = 1;
    return 0;
}

int mi_wrap(uint8_t *buf, size_t size, mi_image *out) {
    struct mach_header_64 *hdr;
    if (mi_validate(buf, size, &hdr) != 0) return MI_NOT_MACHO;

    out->buf   = buf;
    out->size  = size;
    out->cap   = size;
    out->hdr   = hdr;
    out->owned = 0;
    return 0;
}

int mi_malformed_64(const uint8_t *buf, size_t size) {
    struct mach_header_64 *hdr;
    uint32_t magic;
    if (size < sizeof magic) return 0;
    memcpy(&magic, buf, sizeof magic);
    return magic == MH_MAGIC_64 && mi_validate(buf, size, &hdr) != 0;
}

void mi_close(mi_image *im) {
    if (!im) return;
    if (im->owned) free(im->buf);
    im->buf = NULL; im->size = 0; im->cap = 0; im->hdr = NULL; im->owned = 0;
}

uint8_t *mi_release(mi_image *im) {
    uint8_t *buf = im->buf;
    im->buf = NULL; im->size = 0; im->cap = 0; im->hdr = NULL; im->owned = 0;
    return buf;
}

int mi_each_lc(const mi_image *im, mi_lc_fn cb, void *ctx) {
    /* mi_open has already proved this walk stays in bounds. */
    const uint8_t *p = im->buf + sizeof(struct mach_header_64);
    for (uint32_t i = 0; i < im->hdr->ncmds; i++) {
        const struct load_command *lc = (const struct load_command *)p;
        if (cb(lc, ctx)) return 0;   /* callback asked to stop */
        p += lc->cmdsize;
    }
    return 1;   /* visited every command */
}

struct segment_command_64 *mi_find_segment(const mi_image *im, const char *name) {
    uint8_t *p = im->buf + sizeof(struct mach_header_64);
    for (uint32_t i = 0; i < im->hdr->ncmds; i++) {
        struct load_command *lc = (struct load_command *)p;
        if (lc->cmd == LC_SEGMENT_64) {
            struct segment_command_64 *sg = (struct segment_command_64 *)lc;
            if (name_eq(sg->segname, name)) return sg;
        }
        p += lc->cmdsize;
    }
    return NULL;
}

struct section_64 *mi_find_section(const mi_image *im, const char *seg, const char *sect) {
    struct segment_command_64 *sg = mi_find_segment(im, seg);
    if (!sg) return NULL;
    struct section_64 *s = (struct section_64 *)(sg + 1);
    for (uint32_t i = 0; i < sg->nsects; i++) {
        if (name_eq(s[i].sectname, sect)) return &s[i];
    }
    return NULL;
}

int mi_image_base(const mi_image *im, uint64_t *out) {
    /* The segment that maps the header: fileoff 0 with actual file content.
     * The filesize test is what excludes __PAGEZERO, which also has fileoff 0
     * but maps nothing -- taking its vmaddr (0) as the base would make every
     * base-relative fixup wrong by exactly the real base. */
    uint8_t *p = im->buf + sizeof(struct mach_header_64);
    for (uint32_t i = 0; i < im->hdr->ncmds; i++) {
        struct load_command *lc = (struct load_command *)p;
        if (lc->cmd == LC_SEGMENT_64) {
            struct segment_command_64 *sg = (struct segment_command_64 *)lc;
            if (sg->fileoff == 0 && sg->filesize > 0) { *out = sg->vmaddr; return 0; }
        }
        p += lc->cmdsize;
    }
    return -1;
}

uint64_t mi_text_base(const mi_image *im) {
    /* Exactly mi_image_base's search, with "not found" folded back into 0 --
     * ONE loop, not a second copy of the same fileoff/filesize rule, which is
     * this codebase's recurring bug class. Behaviour is bit-identical to what
     * this function has always returned; only the caller that needs to tell
     * a real base of 0 from "not found" calls mi_image_base instead. */
    uint64_t base;
    return mi_image_base(im, &base) == 0 ? base : 0;
}
