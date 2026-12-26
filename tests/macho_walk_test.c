/* tests/macho_walk_test.c -- mw_read and mw_place_of over images built in memory. */
#include "macho_walk.h"
#include "mach_compat.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int fails;
#define CHECK(c) do { if (!(c)) { fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #c); fails++; } } while (0)

#define N 0x400
#define TEXT_OFF 0x140   /* __TEXT,__text file range [0x140,0x1c0); past the 64-bit load commands (0x110) */
#define LINK_OFF 0x300   /* __LINKEDIT [0x300,0x400), signature at 0x340 */

static void put(uint8_t *b, size_t at, const void *p, size_t n) { memcpy(b + at, p, n); }

/* One __TEXT (with __text), one __LINKEDIT, optionally LC_CODE_SIGNATURE. */
static uint8_t *build(int is64, int with_sig, size_t *sizeofcmds_out, size_t *hdrsz_out) {
    uint8_t *b = calloc(1, N);
    size_t hdrsz = is64 ? sizeof(struct mach_header_64) : sizeof(struct mach_header);
    size_t segsz = is64 ? sizeof(struct segment_command_64) : sizeof(struct segment_command);
    size_t sectsz = is64 ? sizeof(struct section_64) : sizeof(struct section);
    size_t at = hdrsz;
    uint32_t ncmds = 0;

    size_t text_cmd = segsz + sectsz;
    if (is64) {
        struct segment_command_64 s; struct section_64 t;
        memset(&s, 0, sizeof s); memset(&t, 0, sizeof t);
        s.cmd = LC_SEGMENT_64; s.cmdsize = (uint32_t)text_cmd; strcpy(s.segname, "__TEXT");
        s.fileoff = 0; s.filesize = 0x200; s.nsects = 1;
        strcpy(t.sectname, "__text"); strcpy(t.segname, "__TEXT");
        t.offset = TEXT_OFF; t.size = 0x80;
        put(b, at, &s, sizeof s); put(b, at + sizeof s, &t, sizeof t);
    } else {
        struct segment_command s; struct section t;
        memset(&s, 0, sizeof s); memset(&t, 0, sizeof t);
        s.cmd = LC_SEGMENT; s.cmdsize = (uint32_t)text_cmd; strcpy(s.segname, "__TEXT");
        s.fileoff = 0; s.filesize = 0x200; s.nsects = 1;
        strcpy(t.sectname, "__text"); strcpy(t.segname, "__TEXT");
        t.offset = TEXT_OFF; t.size = 0x80;
        put(b, at, &s, sizeof s); put(b, at + sizeof s, &t, sizeof t);
    }
    at += text_cmd; ncmds++;

    if (is64) {
        struct segment_command_64 s; memset(&s, 0, sizeof s);
        s.cmd = LC_SEGMENT_64; s.cmdsize = sizeof s; strcpy(s.segname, "__LINKEDIT");
        s.fileoff = LINK_OFF; s.filesize = 0x100; put(b, at, &s, sizeof s);
    } else {
        struct segment_command s; memset(&s, 0, sizeof s);
        s.cmd = LC_SEGMENT; s.cmdsize = sizeof s; strcpy(s.segname, "__LINKEDIT");
        s.fileoff = LINK_OFF; s.filesize = 0x100; put(b, at, &s, sizeof s);
    }
    at += segsz; ncmds++;

    if (with_sig) {
        struct linkedit_data_command l = { LC_CODE_SIGNATURE, sizeof l, 0x340, 0x40 };
        put(b, at, &l, sizeof l); at += sizeof l; ncmds++;
    }

    if (is64) {
        struct mach_header_64 h; memset(&h, 0, sizeof h);
        h.magic = MH_MAGIC_64; h.cputype = CPU_TYPE_X86_64; h.cpusubtype = 3;
        h.ncmds = ncmds; h.sizeofcmds = (uint32_t)(at - hdrsz); put(b, 0, &h, sizeof h);
    } else {
        struct mach_header h; memset(&h, 0, sizeof h);
        h.magic = MH_MAGIC; h.cputype = CPU_TYPE_I386; h.cpusubtype = 3;
        h.ncmds = ncmds; h.sizeofcmds = (uint32_t)(at - hdrsz); put(b, 0, &h, sizeof h);
    }
    *sizeofcmds_out = at - hdrsz; *hdrsz_out = hdrsz;
    return b;
}

static void happy(int is64) {
    size_t soc, hdrsz;
    uint8_t *b = build(is64, 1, &soc, &hdrsz);
    mw_facts f; mw_place p;
    CHECK(mw_read(b, N, &f) == 0);
    CHECK(f.has_sig == 1 && f.dataoff == 0x340 && f.datasize == 0x40);
    CHECK(f.is64 == is64);
    CHECK(f.cputype == (uint32_t)(is64 ? CPU_TYPE_X86_64 : CPU_TYPE_I386) && f.cpusubtype == 3);

    CHECK(mw_place_of(b, N, 0, &p) == 0 && !strcmp(p.segname, "-") && !strcmp(p.sectname, ""));
    CHECK(mw_place_of(b, N, hdrsz + soc - 1, &p) == 0 && !strcmp(p.segname, "-"));
    /* First byte past the load commands but before __text: in __TEXT, no section. */
    CHECK(mw_place_of(b, N, hdrsz + soc, &p) == 0 && !strcmp(p.segname, "__TEXT") && !strcmp(p.sectname, ""));
    CHECK(mw_place_of(b, N, TEXT_OFF, &p) == 0 && !strcmp(p.segname, "__TEXT") && !strcmp(p.sectname, "__text"));
    CHECK(mw_place_of(b, N, TEXT_OFF + 0x7f, &p) == 0 && !strcmp(p.sectname, "__text"));
    CHECK(mw_place_of(b, N, TEXT_OFF + 0x80, &p) == 0 && !strcmp(p.segname, "__TEXT") && !strcmp(p.sectname, ""));
    CHECK(mw_place_of(b, N, 0x250, &p) == 0 && !strcmp(p.segname, "") && !strcmp(p.sectname, ""));
    CHECK(mw_place_of(b, N, 0x340, &p) == 0 && !strcmp(p.segname, "__LINKEDIT") && !strcmp(p.sectname, ""));
    CHECK(mw_place_of(b, N, N - 1, &p) == 0 && !strcmp(p.segname, "__LINKEDIT"));
    CHECK(mw_place_of(b, N, N, &p) == -1);

    /* No signature: has_sig 0, offsets 0. */
    free(b);
    b = build(is64, 0, &soc, &hdrsz);
    CHECK(mw_read(b, N, &f) == 0 && f.has_sig == 0 && f.dataoff == 0 && f.datasize == 0);
    free(b);
}

static void bad(int is64) {
    size_t soc, hdrsz;
    mw_facts f; mw_place p;
    uint8_t *b;
    uint32_t v;

    /* sizeofcmds past the end */
    b = build(is64, 1, &soc, &hdrsz);
    v = N; put(b, offsetof(struct mach_header, sizeofcmds), &v, 4);
    CHECK(mw_read(b, N, &f) == -1 && mw_place_of(b, N, 0, &p) == -1);
    free(b);

    /* first cmdsize 0 */
    b = build(is64, 1, &soc, &hdrsz);
    v = 0; put(b, hdrsz + 4, &v, 4);
    CHECK(mw_read(b, N, &f) == -1);
    free(b);

    /* cmdsize misaligned (sig command: 16 -> 18 is not a multiple of 4) */
    b = build(is64, 1, &soc, &hdrsz);
    v = (uint32_t)(soc + 2);
    put(b, offsetof(struct mach_header, sizeofcmds), &v, 4);
    v = 18; put(b, hdrsz + soc - 16 + 4, &v, 4);
    CHECK(mw_read(b, N, &f) == -1);
    free(b);

    /* segment past the end: __LINKEDIT filesize too big */
    b = build(is64, 1, &soc, &hdrsz);
    {
        size_t text_cmd = (is64 ? sizeof(struct segment_command_64) + sizeof(struct section_64)
                                : sizeof(struct segment_command) + sizeof(struct section));
        size_t fs = is64 ? offsetof(struct segment_command_64, filesize)
                         : offsetof(struct segment_command, filesize);
        if (is64) { uint64_t w = N; put(b, hdrsz + text_cmd + fs, &w, 8); }
        else      { v = N;          put(b, hdrsz + text_cmd + fs, &v, 4); }
    }
    CHECK(mw_read(b, N, &f) == -1 && mw_place_of(b, N, 0, &p) == -1);
    free(b);

    /* nsects far past what cmdsize covers */
    b = build(is64, 1, &soc, &hdrsz);
    v = 0xffffffffu;
    put(b, hdrsz + (is64 ? offsetof(struct segment_command_64, nsects)
                         : offsetof(struct segment_command, nsects)), &v, 4);
    CHECK(mw_read(b, N, &f) == -1);
    free(b);

    /* nsects whose product with sizeof(section_64)==80 wraps 32 bits: 0x3333334*80 = 0x100000040, so a 32-bit
     * multiply would want cmdsize 72 + 0x40 = 136. The lone segment's cmdsize IS 136 and everything else is well
     * formed, so only the exact (64-bit) check refuses it; the same image with nsects 0 and cmdsize 72 is read. */
    if (is64) {
        struct mach_header_64 h; struct segment_command_64 s;
        b = calloc(1, N);
        memset(&h, 0, sizeof h); memset(&s, 0, sizeof s);
        h.magic = MH_MAGIC_64; h.cputype = CPU_TYPE_X86_64; h.cpusubtype = 3; h.ncmds = 1;
        s.cmd = LC_SEGMENT_64; strcpy(s.segname, "__TEXT"); s.filesize = N;
        s.cmdsize = (uint32_t)sizeof s; s.nsects = 0; h.sizeofcmds = s.cmdsize;
        put(b, 0, &h, sizeof h); put(b, sizeof h, &s, sizeof s);
        CHECK(mw_read(b, N, &f) == 0);
        s.nsects = 0x03333334u;
        s.cmdsize = (uint32_t)(sizeof s + (uint32_t)(s.nsects * (uint32_t)sizeof(struct section_64)));
        CHECK(s.cmdsize == 136);
        h.sizeofcmds = s.cmdsize;
        put(b, 0, &h, sizeof h); put(b, sizeof h, &s, sizeof s);
        CHECK(mw_read(b, N, &f) == -1);
        free(b);

        /* cmdsize 20: a multiple of 4 but not of 8 */
        b = build(is64, 1, &soc, &hdrsz);
        v = (uint32_t)(soc + 4);
        put(b, offsetof(struct mach_header, sizeofcmds), &v, 4);
        v = 20; put(b, hdrsz + soc - 16 + 4, &v, 4);
        CHECK(mw_read(b, N, &f) == -1);
        free(b);
    }

    /* ncmds larger than the commands present */
    b = build(is64, 1, &soc, &hdrsz);
    v = 4; put(b, offsetof(struct mach_header, ncmds), &v, 4);
    CHECK(mw_read(b, N, &f) == -1);
    free(b);

    /* a second LC_CODE_SIGNATURE */
    b = build(is64, 1, &soc, &hdrsz);
    {
        struct linkedit_data_command l = { LC_CODE_SIGNATURE, sizeof l, 0x340, 0x40 };
        put(b, hdrsz + soc, &l, sizeof l);
        v = 4; put(b, offsetof(struct mach_header, ncmds), &v, 4);
        v = (uint32_t)(soc + 16); put(b, offsetof(struct mach_header, sizeofcmds), &v, 4);
    }
    CHECK(mw_read(b, N, &f) == -1);
    free(b);

    /* signature blob past the end */
    b = build(is64, 1, &soc, &hdrsz);
    v = 0x3f0; put(b, hdrsz + soc - 16 + 8, &v, 4);
    CHECK(mw_read(b, N, &f) == -1);
    free(b);

    /* bad magic, big-endian magic, too short */
    b = build(is64, 1, &soc, &hdrsz);
    v = 0xdeadbeef; put(b, 0, &v, 4);
    CHECK(mw_read(b, N, &f) == -1);
    v = is64 ? 0xcffaedfe : 0xcefaedfe; put(b, 0, &v, 4);
    CHECK(mw_read(b, N, &f) == -1);
    CHECK(mw_read(b, 8, &f) == -1);
    free(b);
}

static void zerofill(void) {
    /* A zero-size section and an S_ZEROFILL section take no file bytes. */
    size_t soc, hdrsz;
    uint8_t *b = build(1, 1, &soc, &hdrsz);
    mw_place p;
    struct section_64 t;
    size_t so = hdrsz + sizeof(struct segment_command_64);
    memcpy(&t, b + so, sizeof t);
    t.flags = S_ZEROFILL;
    memcpy(b + so, &t, sizeof t);
    CHECK(mw_place_of(b, N, TEXT_OFF, &p) == 0 && !strcmp(p.segname, "__TEXT") && !strcmp(p.sectname, ""));
    t.flags = 0; t.size = 0;
    memcpy(b + so, &t, sizeof t);
    CHECK(mw_place_of(b, N, TEXT_OFF, &p) == 0 && !strcmp(p.sectname, ""));
    free(b);
}

int main(void) {
    happy(0); happy(1);
    bad(0); bad(1);
    zerofill();
    if (!fails) puts("macho_walk_test: ok");
    return fails != 0;
}
