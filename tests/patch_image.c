/* tests/patch_image.c -- writes a tiny thin Mach-O image for patch_cli_test.sh, so the test ships no binary blobs.
 *   usage: patch_image i386|x86_64 OUT
 * The image is 0x400 bytes: one __TEXT with __text at [0x140,0x1c0), one __LINKEDIT, no signature. Nothing here is
 * ever run. The bytes of __text depend on the arch, so the two slices of a fat file differ. */
#include "mach_compat.h"
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define N 0x400
#define TEXT_OFF 0x140

int main(int argc, char **argv) {
    uint8_t *b = calloc(1, N);
    int is64, i;
    size_t at;
    FILE *f;
    if (argc != 3 || (strcmp(argv[1], "i386") && strcmp(argv[1], "x86_64"))) {
        fprintf(stderr, "usage: patch_image i386|x86_64 OUT\n");
        return 2;
    }
    is64 = argv[1][0] == 'x';
    for (i = 0; i < 0x80; i++) b[TEXT_OFF + i] = (uint8_t)(i * 7 + (is64 ? 1 : 2));
    if (is64) {
        struct mach_header_64 h; struct segment_command_64 s; struct section_64 t;
        memset(&h, 0, sizeof h); memset(&s, 0, sizeof s); memset(&t, 0, sizeof t);
        at = sizeof h;
        s.cmd = LC_SEGMENT_64; s.cmdsize = sizeof s + sizeof t; strcpy(s.segname, "__TEXT");
        s.filesize = 0x200; s.nsects = 1;
        strcpy(t.sectname, "__text"); strcpy(t.segname, "__TEXT"); t.offset = TEXT_OFF; t.size = 0x80;
        memcpy(b + at, &s, sizeof s); memcpy(b + at + sizeof s, &t, sizeof t); at += s.cmdsize;
        memset(&s, 0, sizeof s);
        s.cmd = LC_SEGMENT_64; s.cmdsize = sizeof s; strcpy(s.segname, "__LINKEDIT");
        s.fileoff = 0x300; s.filesize = 0x100;
        memcpy(b + at, &s, sizeof s); at += sizeof s;
        h.magic = MH_MAGIC_64; h.cputype = CPU_TYPE_X86_64; h.cpusubtype = 3;
        h.ncmds = 2; h.sizeofcmds = (uint32_t)(at - sizeof h); memcpy(b, &h, sizeof h);
    } else {
        struct mach_header h; struct segment_command s; struct section t;
        memset(&h, 0, sizeof h); memset(&s, 0, sizeof s); memset(&t, 0, sizeof t);
        at = sizeof h;
        s.cmd = LC_SEGMENT; s.cmdsize = sizeof s + sizeof t; strcpy(s.segname, "__TEXT");
        s.filesize = 0x200; s.nsects = 1;
        strcpy(t.sectname, "__text"); strcpy(t.segname, "__TEXT"); t.offset = TEXT_OFF; t.size = 0x80;
        memcpy(b + at, &s, sizeof s); memcpy(b + at + sizeof s, &t, sizeof t); at += s.cmdsize;
        memset(&s, 0, sizeof s);
        s.cmd = LC_SEGMENT; s.cmdsize = sizeof s; strcpy(s.segname, "__LINKEDIT");
        s.fileoff = 0x300; s.filesize = 0x100;
        memcpy(b + at, &s, sizeof s); at += sizeof s;
        h.magic = MH_MAGIC; h.cputype = CPU_TYPE_I386; h.cpusubtype = 3;
        h.ncmds = 2; h.sizeofcmds = (uint32_t)(at - sizeof h); memcpy(b, &h, sizeof h);
    }
    f = fopen(argv[2], "wb");
    if (!f || fwrite(b, 1, N, f) != N || fclose(f) != 0) { perror(argv[2]); return 2; }
    free(b);
    return 0;
}
