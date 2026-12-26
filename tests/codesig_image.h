/* tests/codesig_image.h -- a small x86_64 Mach-O, unsigned or signed by src/codesig.c, for codesig_test.c and
 * codesign_image.c. Nothing here is ever run. */
#ifndef CODESIG_IMAGE_H
#define CODESIG_IMAGE_H
#include "codesig.h"
#include <mach-o/loader.h>
#include <stdlib.h>
#include <string.h>

#define CI_LIMIT 0x3100     /* four pages, the last one short */
#define CI_SIGNATURE_LC (sizeof(struct mach_header_64) + 2 * sizeof(struct segment_command_64))

/* CI_LIMIT bytes, then the signature `p` asks for, or none when p is NULL. */
static uint8_t *ci_image(const mcs_params *p, size_t *size) {
    size_t reserved = p ? mcs_reserved(CI_LIMIT, p) : 0, i;
    uint8_t *b = malloc(CI_LIMIT + reserved);
    struct mach_header_64 h = { MH_MAGIC_64, CPU_TYPE_X86_64, 3, MH_EXECUTE, 2, 0, MH_NOUNDEFS, 0 };
    struct segment_command_64 text, link;
    struct linkedit_data_command sig = { LC_CODE_SIGNATURE, sizeof sig, CI_LIMIT, (uint32_t)reserved };
    if (!b) abort();
    memset(&text, 0, sizeof text);
    memset(&link, 0, sizeof link);
    text.cmd = link.cmd = LC_SEGMENT_64;
    text.cmdsize = link.cmdsize = sizeof text;
    strcpy(text.segname, "__TEXT");
    strcpy(link.segname, "__LINKEDIT");
    text.vmaddr = 0x100000000ULL; text.vmsize = 0x3000; text.filesize = 0x3000; text.maxprot = 7; text.initprot = 5;
    link.vmaddr = 0x100003000ULL; link.vmsize = 0x4000; link.fileoff = 0x3000; link.filesize = CI_LIMIT - 0x3000 + reserved;
    link.maxprot = 7; link.initprot = 1;
    h.sizeofcmds = sizeof text + sizeof link;
    if (p) { h.ncmds++; h.sizeofcmds += sizeof sig; }
    for (i = 0; i < CI_LIMIT; i++) b[i] = (uint8_t)(i + i / 4096);
    memset(b + CI_SIGNATURE_LC, 0, 0x400 - CI_SIGNATURE_LC);
    memcpy(b, &h, sizeof h);
    memcpy(b + sizeof h, &text, sizeof text);
    memcpy(b + sizeof h + sizeof text, &link, sizeof link);
    if (p) memcpy(b + CI_SIGNATURE_LC, &sig, sizeof sig);
    if (p && mcs_build(b, CI_LIMIT, p, b + CI_LIMIT)) abort();
    *size = CI_LIMIT + reserved;
    return b;
}
#endif
