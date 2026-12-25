/* macho_walk.h -- a read-only walk of one thin Mach-O slice, 32- or 64-bit.
 *
 * Why separate from image.h: mi_image is 64-bit only and built for rewriting.
 * drydock-patch must also name the segment and section an i386 slice's hunk
 * lands in, and tell whether a slice carries LC_CODE_SIGNATURE. Nothing here
 * writes, grows or reorders anything.
 *
 * Little-endian images only (every image this tool patches is x86, x86_64 or
 * arm64). A byte-swapped magic is reported as malformed, like any unknown magic.
 */
#ifndef DRYDOCK_MACHO_WALK_H
#define DRYDOCK_MACHO_WALK_H

#include <stddef.h>
#include <stdint.h>

typedef struct {
    char segname[17], sectname[17];
} mw_place;

typedef struct {
    int      has_sig;               /* LC_CODE_SIGNATURE present */
    uint32_t dataoff, datasize;     /* its blob; 0 when has_sig is 0 */
    uint32_t cputype, cpusubtype;
    int      is64;
} mw_facts;

/* Validates slice[0..n) and fills *out. Returns 0, or -1 when malformed: not a
 * little-endian MH_MAGIC/MH_MAGIC_64, header or sizeofcmds past n, a load
 * command whose cmdsize is short, misaligned (4 bytes for 32-bit, 8 for
 * 64-bit) or past sizeofcmds, a segment whose cmdsize is not exactly its
 * struct plus nsects sections, a segment with fileoff+filesize past n, or a
 * code-signature blob past n. */
int mw_read(const uint8_t *slice, size_t n, mw_facts *out);

/* Names where file offset `off` lands. Returns -1 when the slice is malformed
 * (as mw_read) or off >= n. Otherwise 0, with:
 *   - segname "-", sectname "": inside the header or load commands, i.e.
 *     off < sizeof(header) + sizeofcmds, even though __TEXT usually maps them;
 *   - the segment's name and the section's name: inside a section;
 *   - the segment's name, sectname "": inside a segment's file range but in no
 *     section (padding, or a segment with no sections such as __LINKEDIT);
 *   - segname "", sectname "": inside the slice but in no segment's file range
 *     (e.g. an unmapped tail). The empty name cannot collide with a real one.
 * A segment or section with zero file size, or a section of type S_ZEROFILL,
 * S_GB_ZEROFILL or S_THREAD_LOCAL_ZEROFILL, occupies no file bytes and never
 * matches. The first match in load-command order wins. */
int mw_place_of(const uint8_t *slice, size_t n, uint64_t off, mw_place *out);

#endif
