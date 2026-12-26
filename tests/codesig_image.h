/* tests/codesig_image.h -- a small x86_64 Mach-O, unsigned or signed by src/codesig.c, for codesig_test.c and
 * codesign_image.c; and an unsigned one, x86_64 or arm64, whose header can grow where grow.c grows it. Nothing here is ever run. */
#ifndef CODESIG_IMAGE_H
#define CODESIG_IMAGE_H
#include "codesig.h"
#include "mach_compat.h"
#include <mach-o/loader.h>
#include <mach-o/nlist.h>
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

#define GI_DYLIB      1     /* else a PIE program */
#define GI_ROOM       2     /* space after the load commands for one more */
#define GI_STAMPED    4     /* a UUID that Drydock stamped */
#define GI_NO_ZERO    8     /* a program without __PAGEZERO, which cannot grow */
#define GI_BAD_INIT  16     /* an initializer that is no function: mg_plausible refuses it */
#define GI_AFTER     32     /* a zero-fill segment one page past __LINKEDIT */
#define GI_PLIST     64     /* a __TEXT,__info_plist section that holds GI_PLIST_TEXT */
#define GI_ARM64    128     /* arm64, with pages of 16 KB; its header cannot grow */
#define GI_PLIST_TEXT "<plist/>"

static void *gi_command(uint8_t *b, uint32_t cmd, uint32_t size) {
    struct mach_header_64 *h = (struct mach_header_64 *)(void *)b;
    struct load_command *lc = (struct load_command *)(void *)(b + sizeof *h + h->sizeofcmds);
    lc->cmd = cmd;
    lc->cmdsize = size;
    h->ncmds++;
    h->sizeofcmds += size;
    return lc;
}

static struct segment_command_64 *gi_segment(uint8_t *b, const char *name, uint64_t vm, uint64_t vmsize, uint64_t off,
                                             uint64_t size, uint32_t sections) {
    struct segment_command_64 *g = gi_command(b, LC_SEGMENT_64, (uint32_t)(sizeof *g + sections * sizeof(struct section_64)));
    strcpy(g->segname, name);
    g->vmaddr = vm; g->vmsize = vmsize; g->fileoff = off; g->filesize = size;
    g->maxprot = 7; g->initprot = 5;
    g->nsects = sections;
    return g;
}

/* An unsigned image: __TEXT of one page, whose __text starts straight after the load commands, and __LINKEDIT. */
static uint8_t *gi_image(int opts, size_t *size) {
    static const char strings[] = "\0_f";
    uint64_t base = opts & GI_DYLIB ? 0 : 0x100000000ULL, first;
    uint32_t page = opts & GI_ARM64 ? 0x4000 : 0x1000;
    size_t total = page + 8 + sizeof(struct nlist_64) + sizeof strings;
    uint8_t *b = calloc(1, total);
    struct mach_header_64 *h = (struct mach_header_64 *)(void *)b;
    struct segment_command_64 *text;
    struct section_64 *s;
    struct symtab_command *st;
    struct dysymtab_command *ds;
    struct uuid_command *u;
    struct linkedit_data_command *fs;
    struct nlist_64 *n;
    int i;
    if (!b) abort();
    h->magic = MH_MAGIC_64;
    h->cputype = opts & GI_ARM64 ? CPU_TYPE_ARM64 : CPU_TYPE_X86_64;
    h->cpusubtype = opts & GI_ARM64 ? 0 : 3;
    h->filetype = opts & GI_DYLIB ? MH_DYLIB : MH_EXECUTE;
    h->flags = MH_NOUNDEFS | MH_DYLDLINK | MH_TWOLEVEL | (opts & GI_DYLIB ? 0 : MH_PIE);
    if (!(opts & (GI_DYLIB | GI_NO_ZERO))) gi_segment(b, "__PAGEZERO", 0, base, 0, 0, 0);
    text = gi_segment(b, "__TEXT", base, page, 0, page, opts & GI_PLIST ? 3 : 2);
    gi_segment(b, "__LINKEDIT", base + page, page, page, total - page, 0);
    if (opts & GI_AFTER) gi_segment(b, "__AFTER", base + 3 * page, page, 0, 0, 0);
    if (opts & GI_DYLIB) {
        struct dylib_command *id = gi_command(b, LC_ID_DYLIB, sizeof *id + 16);
        id->dylib.name.offset = sizeof *id;
        strcpy((char *)(id + 1), "/libgi.dylib");
    }
    gi_command(b, LC_DYLD_INFO_ONLY, sizeof(struct dyld_info_command));     /* nothing to rebase or bind */
    st = gi_command(b, LC_SYMTAB, sizeof *st);
    st->symoff = page + 8; st->nsyms = 1;
    st->stroff = (uint32_t)(st->symoff + sizeof *n); st->strsize = sizeof strings;
    ds = gi_command(b, LC_DYSYMTAB, sizeof *ds);
    ds->nextdefsym = 1;
    ds->iundefsym = 1;
    u = gi_command(b, LC_UUID, sizeof *u);
    for (i = 0; i < 16; i++) u->uuid[i] = (uint8_t)(0x10 + i);
    if (opts & GI_STAMPED) { u->uuid[0] = 0xdd; u->uuid[1] = 0x0c; u->uuid[6] = 0x46; u->uuid[8] = 0x88; }
    fs = gi_command(b, LC_FUNCTION_STARTS, sizeof *fs);
    fs->dataoff = page; fs->datasize = 8;

    first = sizeof *h + h->sizeofcmds + (opts & GI_ROOM ? 64 : 0);
    s = (struct section_64 *)(text + 1);
    strcpy(s[0].sectname, "__text");
    strcpy(s[1].sectname, "__init_offsets");
    if (opts & GI_PLIST) {
        strcpy(s[2].sectname, "__info_plist");
        s[2].size = strlen(GI_PLIST_TEXT);
        memcpy(b + first + 0x40, GI_PLIST_TEXT, strlen(GI_PLIST_TEXT));
    }
    for (i = 0; i < (int)text->nsects; i++) {
        strcpy(s[i].segname, "__TEXT");
        s[i].offset = (uint32_t)first + 0x20 * i;
        s[i].addr = base + s[i].offset;
    }
    s[0].size = 0x20;
    s[0].flags = S_ATTR_PURE_INSTRUCTIONS | S_ATTR_SOME_INSTRUCTIONS;
    s[1].size = 4;
    s[1].flags = S_INIT_FUNC_OFFSETS;
    memset(b + first, 0x90, 0x20);
    b[first + 0x1f] = 0xc3;
    { uint32_t init = (uint32_t)first + (opts & GI_BAD_INIT ? 4 : 0); memcpy(b + first + 0x20, &init, 4); }
    b[page] = (uint8_t)(0x80 | (first & 0x7f));       /* the one function start, a ULEB128 */
    b[page + 1] = (uint8_t)(first >> 7);
    n = (struct nlist_64 *)(void *)(b + page + 8);
    n->n_un.n_strx = 1; n->n_type = N_SECT | N_EXT; n->n_sect = 1; n->n_value = base + first;
    memcpy(b + st->stroff, strings, sizeof strings);
    *size = total;
    return b;
}
#endif
