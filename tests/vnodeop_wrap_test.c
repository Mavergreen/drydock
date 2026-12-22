/*
 * tests/vnodeop_wrap_test.c -- hermetic tests for src/vnodeop_wrap.c, on kexts from
 * tests/kext_fixture.h.
 */
#include "vnodeop_wrap.h"
#include "kext_fixture.h"

#include <mach-o/loader.h>
#include <mach-o/nlist.h>
#include <mach-o/reloc.h>
#include <mach-o/stab.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int fails = 0;
#define CHECK(cond, msg, ...) do { if (!(cond)) { \
    printf("FAIL: " msg "\n", ##__VA_ARGS__); fails++; } } while (0)

#define RENAME "_vnop_rename_desc"
#define RENAMEX KF_OLD
#define WRAPPER "_wrapper"

static const char *const undefs[] = { "_a", RENAME, RENAMEX, "_z" };

static kf_spec pad_spec(const kf_entry *t1, const kf_entry *t2) {
    kf_spec s;
    memset(&s, 0, sizeof s);
    s.tables[0] = t1; s.tables[1] = t2; s.ntables = t2 ? 2 : 1;
    s.undefs = undefs; s.nundefs = 4; s.ndefs = 3;
    s.text_off = 0x400;
    return s;
}

static void *find_lc(uint8_t *b, uint32_t cmd, unsigned nth) {
    struct mach_header_64 *h = (struct mach_header_64 *)b;
    uint8_t *p = b + sizeof *h;
    for (uint32_t i = 0; i < h->ncmds; i++) {
        struct load_command *lc = (struct load_command *)p;
        if (lc->cmd == cmd && nth-- == 0) return lc;
        p += lc->cmdsize;
    }
    return NULL;
}
static struct segment_command_64 *segment(uint8_t *b, const char *name) {
    struct segment_command_64 *sg;
    for (unsigned i = 0; (sg = find_lc(b, LC_SEGMENT_64, i)); i++)
        if (strncmp(sg->segname, name, 16) == 0) return sg;
    return NULL;
}
static struct section_64 *section(uint8_t *b, const char *seg, const char *sect) {
    struct segment_command_64 *sg = segment(b, seg);
    struct section_64 *s = (struct section_64 *)(sg + 1);
    for (uint32_t i = 0; i < sg->nsects; i++)
        if (strncmp(s[i].sectname, sect, 16) == 0) return &s[i];
    return NULL;
}
static struct symtab_command *symtab(uint8_t *b) { return find_lc(b, LC_SYMTAB, 0); }
static struct dysymtab_command *dysymtab(uint8_t *b) { return find_lc(b, LC_DYSYMTAB, 0); }
static struct nlist_64 *nlist_at(uint8_t *b, uint32_t i) { return (struct nlist_64 *)(b + symtab(b)->symoff) + i; }
static const char *sym_name(uint8_t *b, uint32_t i) { return (const char *)b + symtab(b)->stroff + nlist_at(b, i)->n_un.n_strx; }
static struct relocation_info *ext_reloc(uint8_t *b, uint32_t i) {
    return (struct relocation_info *)(b + dysymtab(b)->extreloff) + i;
}
static struct relocation_info *loc_reloc(uint8_t *b, uint32_t i) {
    return (struct relocation_info *)(b + dysymtab(b)->locreloff) + i;
}

static uint8_t *dup(const uint8_t *b, size_t size) {
    uint8_t *c = malloc(size);
    if (!c) abort();
    memcpy(c, b, size);
    return c;
}

/* The wrap must leave a refused buffer, and its size, exactly as they were. */
static void refuses_spec(const char *what, const kf_spec *s, const char *op, const char *sym, int want) {
    size_t size, size0;
    uint8_t *b = kf_build(s, &size), *copy = dup(b, size), *b0 = b;
    size0 = size;
    mvw_report r;
    int rc = mvw_wrap(&b, &size, op, sym, &r);
    CHECK(rc == want, "%s: rc %d (%s), want %d (%s)", what, rc, mvw_reason(rc), want, mvw_reason(want));
    CHECK(b == b0 && size == size0 && memcmp(b, copy, size) == 0, "%s: buffer changed", what);
    free(copy); free(b);
}

static uint8_t *wrapped(const kf_spec *s, const char *op, const char *sym, uint8_t **before, size_t *bsize,
                        size_t *size, mvw_report *r) {
    uint8_t *b = kf_build(s, bsize);
    *before = dup(b, *bsize);
    *size = *bsize;
    int rc = mvw_wrap(&b, size, op, sym, r);
    CHECK(rc == MVW_OK, "wrap: rc %d (%s)", rc, mvw_reason(rc));
    if (rc != MVW_OK) { free(b); return NULL; }
    return b;
}

static void check_stub(uint8_t *b, uint64_t at, uint64_t target, const char *what) {
    static const uint8_t tail[] = { 0xe9, 0, 0, 0, 0, 0xcc, 0xcc, 0xcc, 0xcc };
    uint8_t *p = b + at;   /* base 0: address == file offset */
    int32_t disp;
    memcpy(&disp, p + 3, 4);
    CHECK(p[0] == 0x48 && p[1] == 0x8d && p[2] == 0x35, "%s: lea opcode %02x %02x %02x", what, p[0], p[1], p[2]);
    CHECK((int64_t)at + 7 + disp == (int64_t)target, "%s: lea reaches %llx, want %llx", what,
          (unsigned long long)(at + 7 + disp), (unsigned long long)target);
    CHECK(memcmp(p + 7, tail, sizeof tail) == 0, "%s: jmp and padding bytes", what);
}

static int jmp_relocs(uint8_t *b, uint64_t disp_at, const char *sym) {
    int n = 0;
    struct dysymtab_command *dy = dysymtab(b);
    for (uint32_t i = 0; i < dy->nextrel; i++) {
        struct relocation_info *r = ext_reloc(b, i);
        if ((uint64_t)r->r_address != disp_at) continue;
        if (r->r_pcrel == 1 && r->r_length == 2 && r->r_extern == 1 && r->r_type == 2
            && strcmp(sym_name(b, r->r_symbolnum), sym) == 0) n++;
        else n += 100;
    }
    return n;
}

static void test_wraps_one_table(void) {
    static const kf_entry t[] = { { RENAME, 0x10 }, { RENAMEX, 0x20 }, { NULL, 0 } };
    kf_spec s = pad_spec(t, NULL);
    uint8_t *before;
    size_t bsize, size;
    mvw_report r;
    uint8_t *b = wrapped(&s, RENAMEX, WRAPPER, &before, &bsize, &size, &r);
    if (!b) { free(before); return; }
    CHECK(r.entries == 1 && r.stubs == 1 && r.sym_added == 1 && r.section_addr == 0x3f0,
          "one table: entries %u stubs %u added %d at %llx", r.entries, r.stubs, r.sym_added,
          (unsigned long long)r.section_addr);

    struct segment_command_64 *text = segment(b, SEG_TEXT);
    struct section_64 *first = (struct section_64 *)(text + 1);
    CHECK(text->nsects == 2 && strncmp(first->sectname, "__drydock_wrap", 16) == 0
          && strncmp(first->segname, SEG_TEXT, 16) == 0, "one table: __TEXT's first section");
    CHECK(first->addr == 0x3f0 && first->size == 16 && first->offset == 0x3f0 && first->align == 4
          && first->flags == (S_REGULAR | S_ATTR_PURE_INSTRUCTIONS | S_ATTR_SOME_INSTRUCTIONS) && first->nreloc == 0,
          "one table: section header addr %llx size %llu offset %x align %u flags %x",
          (unsigned long long)first->addr, (unsigned long long)first->size, first->offset, first->align, first->flags);
    check_stub(b, 0x3f0, 0x420, "one table");

    struct dysymtab_command *dy0 = dysymtab(before), *dy = dysymtab(b);
    CHECK(dy->nextrel == dy0->nextrel + 1, "one table: nextrel %u", dy->nextrel);
    CHECK(jmp_relocs(b, 0x3f8, WRAPPER) == 1, "one table: jmp relocation");
    uint32_t wi = symtab(b)->nsyms - 1;
    CHECK(r.sym_index == wi && strcmp(sym_name(b, wi), WRAPPER) == 0 && nlist_at(b, wi)->n_type == (N_UNDF | N_EXT)
          && nlist_at(b, wi)->n_desc == 0xfe00 && nlist_at(b, wi)->n_value == 0, "one table: SYMBOL appended");
    CHECK(dy->nundefsym == dy0->nundefsym + 1 && dy->iundefsym == dy0->iundefsym, "one table: nundefsym");

    struct section_64 *data = section(b, SEG_DATA, SECT_DATA);
    uint64_t slot = data->offset + 16 + 8, q;
    memcpy(&q, b + slot, 8);
    CHECK(q == 0x3f0, "one table: slot holds %llx", (unsigned long long)q);
    CHECK(dy->nlocrel == dy0->nlocrel, "one table: nlocrel");
    for (uint32_t i = 0; i < dy->nlocrel; i++) {
        struct relocation_info *o = loc_reloc(before, i), *n = loc_reloc(b, i);
        unsigned want = (uint64_t)o->r_address == slot ? 1 : (o->r_symbolnum >= 1 ? o->r_symbolnum + 1 : o->r_symbolnum);
        CHECK(n->r_address == o->r_address && n->r_symbolnum == want && !n->r_extern,
              "one table: local reloc %u symbolnum %u, want %u", i, n->r_symbolnum, want);
    }
    for (uint32_t i = 0; i < symtab(before)->nsyms; i++) {
        struct nlist_64 *o = nlist_at(before, i), *n = nlist_at(b, i);
        unsigned want = (o->n_type & N_TYPE) == N_SECT && !(o->n_type & N_STAB) ? o->n_sect + 1u : o->n_sect;
        CHECK(n->n_sect == want && n->n_type == o->n_type && n->n_value == o->n_value
              && strcmp(sym_name(b, i), sym_name(before, i)) == 0, "one table: symbol %u", i);
    }
    struct section_64 *tx = section(b, SEG_TEXT, SECT_TEXT), *tx0 = section(before, SEG_TEXT, SECT_TEXT);
    CHECK(tx->offset == tx0->offset && memcmp(b + tx->offset, before + tx0->offset, tx->size) == 0, "one table: __text");
    for (uint64_t i = 0; i < data->size; i++)
        if (data->offset + i < slot || data->offset + i >= slot + 8)
            CHECK(b[data->offset + i] == before[data->offset + i], "one table: __data byte %llu", (unsigned long long)i);
    free(before); free(b);
}

static void test_shared_impl_one_stub(void) {
    static const kf_entry t[] = { { RENAMEX, 0x20 }, { NULL, 0 } };
    kf_spec s = pad_spec(t, t);
    uint8_t *before;
    size_t bsize, size;
    mvw_report r;
    uint8_t *b = wrapped(&s, RENAMEX, WRAPPER, &before, &bsize, &size, &r);
    if (!b) { free(before); return; }
    CHECK(r.entries == 2 && r.stubs == 1, "shared: entries %u stubs %u", r.entries, r.stubs);
    struct section_64 *data = section(b, SEG_DATA, SECT_DATA);
    uint64_t q0, q1;
    memcpy(&q0, b + data->offset + 8, 8);
    memcpy(&q1, b + data->offset + 32 + 8, 8);
    CHECK(q0 == 0x3f0 && q1 == 0x3f0, "shared: slots %llx %llx", (unsigned long long)q0, (unsigned long long)q1);
    free(before); free(b);
}

static void test_two_impls_two_stubs(void) {
    static const kf_entry t1[] = { { RENAMEX, 0x30 }, { NULL, 0 } };
    static const kf_entry t2[] = { { RENAMEX, 0x10 }, { NULL, 0 } };
    kf_spec s = pad_spec(t1, t2);
    uint8_t *before;
    size_t bsize, size;
    mvw_report r;
    uint8_t *b = wrapped(&s, RENAMEX, WRAPPER, &before, &bsize, &size, &r);
    if (!b) { free(before); return; }
    CHECK(r.entries == 2 && r.stubs == 2 && r.section_addr == 0x3e0, "two impls: entries %u stubs %u at %llx",
          r.entries, r.stubs, (unsigned long long)r.section_addr);
    check_stub(b, 0x3e0, 0x410, "two impls, lower original first");
    check_stub(b, 0x3f0, 0x430, "two impls, higher original second");
    CHECK(jmp_relocs(b, 0x3e8, WRAPPER) == 1 && jmp_relocs(b, 0x3f8, WRAPPER) == 1, "two impls: jmp relocations");
    struct section_64 *data = section(b, SEG_DATA, SECT_DATA);
    uint64_t q0, q1;
    memcpy(&q0, b + data->offset + 8, 8);
    memcpy(&q1, b + data->offset + 32 + 8, 8);
    CHECK(q0 == 0x3f0 && q1 == 0x3e0, "two impls: slots %llx %llx", (unsigned long long)q0, (unsigned long long)q1);
    free(before); free(b);
}

static void test_symbol_already_undefined(void) {
    static const kf_entry t[] = { { RENAMEX, 0x20 }, { NULL, 0 } };
    static const char *const with[] = { "_a", RENAME, RENAMEX, WRAPPER, "_z" };
    kf_spec s = pad_spec(t, NULL);
    s.undefs = with; s.nundefs = 5;
    uint8_t *before;
    size_t bsize, size;
    mvw_report r;
    uint8_t *b = wrapped(&s, RENAMEX, WRAPPER, &before, &bsize, &size, &r);
    if (!b) { free(before); return; }
    CHECK(r.sym_added == 0 && r.sym_index == 3 + 3, "reuse: added %d index %u", r.sym_added, r.sym_index);
    CHECK(symtab(b)->nsyms == symtab(before)->nsyms && symtab(b)->strsize == symtab(before)->strsize, "reuse: symtab grew");
    CHECK(jmp_relocs(b, 0x3f8, WRAPPER) == 1, "reuse: jmp relocation");
    free(before); free(b);
}

/* ld64 writes a section ordinal in N_FUN's and N_STSYM's n_sect, and constants in N_SO's and N_OSO's
 * (macFUSE 5.5.0: every closing N_SO has 1, every N_OSO 3). */
static void test_stabs(void) {
    static const kf_entry t[] = { { RENAMEX, 0x20 }, { NULL, 0 } };
    kf_spec s = pad_spec(t, NULL);
    size_t size, size0;
    uint8_t *b = kf_build(&s, &size);
    size0 = size;
    nlist_at(b, 0)->n_type = N_FUN; nlist_at(b, 0)->n_sect = 1;
    nlist_at(b, 1)->n_type = N_SO; nlist_at(b, 1)->n_sect = 1;
    nlist_at(b, 2)->n_type = N_OSO; nlist_at(b, 2)->n_sect = 3;
    mvw_report r;
    int rc = mvw_wrap(&b, &size, RENAMEX, WRAPPER, &r);
    CHECK(rc == MVW_OK && size > size0, "stabs: rc %d (%s)", rc, mvw_reason(rc));
    if (rc == MVW_OK)
        CHECK(nlist_at(b, 0)->n_sect == 2 && nlist_at(b, 1)->n_sect == 1 && nlist_at(b, 2)->n_sect == 3,
              "stabs: N_FUN %u N_SO %u N_OSO %u, want 2 1 3", nlist_at(b, 0)->n_sect, nlist_at(b, 1)->n_sect,
              nlist_at(b, 2)->n_sect);
    free(b);
}

static void test_refusals(void) {
    static const kf_entry t[] = { { RENAMEX, 0x20 }, { NULL, 0 } };
    static const kf_entry null_impl[] = { { RENAMEX, 0 }, { NULL, 0 } };
    kf_spec s = pad_spec(null_impl, NULL);
    refuses_spec("NULL implementation", &s, RENAMEX, WRAPPER, MVW_BAD_IMPL);
    s = pad_spec(t, NULL); s.impl_reloc_kind_differs = 1;
    refuses_spec("external implementation", &s, RENAMEX, WRAPPER, MVW_BAD_IMPL);
    s = pad_spec(t, NULL); s.text_off = 0;   /* KF_TEXT_OFF: the load commands fill the pad */
    refuses_spec("no room", &s, RENAMEX, WRAPPER, MVW_NO_ROOM);
    s = pad_spec(t, NULL); s.text_off = 0x200 + 80;   /* room for the section_64, none for a stub */
    refuses_spec("room for the section header only", &s, RENAMEX, WRAPPER, MVW_NO_ROOM);
    s = pad_spec(t, NULL); s.dirty_pad_at = 0x3ff;
    refuses_spec("dirty pad under the stub", &s, RENAMEX, WRAPPER, MVW_PAD_NOT_ZERO);
    s = pad_spec(t, NULL); s.dirty_pad_at = 0x200 + 79;
    refuses_spec("dirty pad under the grown load commands", &s, RENAMEX, WRAPPER, MVW_PAD_NOT_ZERO);
    {   /* __TEXT mapping none of the file: the stubs' offset would lie past its end */
        s = pad_spec(t, NULL);
        size_t size, size0;
        uint8_t *b = kf_build(&s, &size), *copy, *b0;
        struct segment_command_64 *text = segment(b, SEG_TEXT);
        text->filesize = 0; text->fileoff = segment(b, SEG_LINKEDIT)->fileoff;
        copy = dup(b, size); b0 = b; size0 = size;
        mvw_report r;
        int rc = mvw_wrap(&b, &size, RENAMEX, WRAPPER, &r);
        CHECK(rc == MVW_MALFORMED, "__TEXT maps no file: rc %d (%s)", rc, mvw_reason(rc));
        CHECK(b == b0 && size == size0 && memcmp(b, copy, size) == 0, "__TEXT maps no file: buffer changed");
        free(copy); free(b);
    }
    {   /* __text's offset is not its address's */
        s = pad_spec(t, NULL);
        size_t size, size0;
        uint8_t *b = kf_build(&s, &size), *b0, *copy;
        section(b, SEG_TEXT, SECT_TEXT)->offset += 16;
        copy = dup(b, size); b0 = b; size0 = size;
        mvw_report r;
        int rc = mvw_wrap(&b, &size, RENAMEX, WRAPPER, &r);
        CHECK(rc == MVW_MALFORMED && b == b0 && size == size0 && memcmp(b, copy, size) == 0,
              "__text offset off its address: rc %d (%s)", rc, mvw_reason(rc));
        free(copy); free(b);
    }
    {   /* SYMBOL undefined, but among the symbols before iundefsym */
        static const char *const with[] = { WRAPPER, "_a", RENAME, RENAMEX, "_z" };
        s = pad_spec(t, NULL); s.undefs = with; s.nundefs = 5;
        size_t size, size0;
        uint8_t *b = kf_build(&s, &size), *b0, *copy;
        dysymtab(b)->iundefsym++; dysymtab(b)->nundefsym--; dysymtab(b)->nextdefsym++;
        copy = dup(b, size); b0 = b; size0 = size;
        mvw_report r;
        int rc = mvw_wrap(&b, &size, RENAMEX, WRAPPER, &r);
        CHECK(rc == MVW_DYSYMTAB_SHAPE && b == b0 && size == size0 && memcmp(b, copy, size) == 0,
              "SYMBOL undefined below iundefsym: rc %d (%s)", rc, mvw_reason(rc));
        free(copy); free(b);
    }
    s = pad_spec(t, NULL); s.function_starts = 1;
    refuses_spec("LC_FUNCTION_STARTS", &s, RENAMEX, WRAPPER, MVW_LINKEDIT_SHAPE);
    s = pad_spec(t, NULL);
    refuses_spec("SYMBOL defined", &s, RENAMEX, "_def0", MVW_SYMBOL_DEFINED);
    refuses_spec("unknown OP", &s, "_vnop_nope_desc", WRAPPER, MVW_UNMATCHED);
    s.filetype = MH_BUNDLE;
    refuses_spec("not a kext", &s, RENAMEX, WRAPPER, MVW_NOT_X86_64_KEXT);
}

static void test_linkedit_grows(void) {
    static const kf_entry t[] = { { RENAME, 0x10 }, { RENAMEX, 0x20 }, { NULL, 0 } };
    kf_spec s = pad_spec(t, t);
    uint8_t *before;
    size_t bsize, size;
    mvw_report r;
    uint8_t *b = wrapped(&s, RENAMEX, WRAPPER, &before, &bsize, &size, &r);
    if (!b) { free(before); return; }
    struct symtab_command *st0 = symtab(before), *st = symtab(b);
    struct dysymtab_command *dy0 = dysymtab(before), *dy = dysymtab(b);
    CHECK(memcmp(b + st->stroff, before + st0->stroff, st0->strsize) == 0 && st->strsize > st0->strsize
          && st->strsize % 8 == 0, "linkedit: string table");
    CHECK(memcmp(b + dy->extreloff, before + dy0->extreloff, (size_t)dy0->nextrel * 8) == 0
          && dy->nextrel == dy0->nextrel + r.stubs, "linkedit: external relocations");
    CHECK(st->nsyms == st0->nsyms + 1, "linkedit: nsyms");
    for (uint32_t i = 0; i < dy->nlocrel; i++)
        CHECK(loc_reloc(b, i)->r_address == loc_reloc(before, i)->r_address, "linkedit: local reloc %u", i);
    struct segment_command_64 *le = segment(b, SEG_LINKEDIT), *le0 = segment(before, SEG_LINKEDIT);
    CHECK(le->fileoff == le0->fileoff && le->fileoff + le->filesize == size && le->vmsize % 0x1000 == 0
          && le->vmsize >= le->filesize, "linkedit: segment fileoff %llu filesize %llu vmsize %llu size %zu",
          (unsigned long long)le->fileoff, (unsigned long long)le->filesize, (unsigned long long)le->vmsize, size);
    CHECK(size == bsize + 8 * r.stubs + 16 + (st->strsize - st0->strsize), "linkedit: file grew by %zu", size - bsize);
    struct mach_header_64 *h = (struct mach_header_64 *)b, *h0 = (struct mach_header_64 *)before;
    CHECK(h->sizeofcmds == h0->sizeofcmds + 80 && h->ncmds == h0->ncmds, "linkedit: sizeofcmds");
    free(before); free(b);
}

/* mvw_check must refuse a wrap result with any one thing wrong. */
static void test_check_catches(void) {
    static const kf_entry t[] = { { RENAME, 0x10 }, { RENAMEX, 0x20 }, { NULL, 0 } };
    kf_spec s = pad_spec(t, NULL);
    s.linkedit_gap = 16;
    uint8_t *before;
    size_t bsize, size;
    mvw_report r;
    uint8_t *b = wrapped(&s, RENAMEX, WRAPPER, &before, &bsize, &size, &r);
    if (!b) { free(before); return; }
    CHECK(mvw_check(before, bsize, b, size, RENAMEX, WRAPPER) == MVW_OK, "check: the wrap itself");
    struct {
        const char *what;
        size_t at;
    } breaks[] = {
        { "stub lea", 0x3f0 + 3 },
        { "stub padding", 0x3f0 + 15 },
        { "jmp relocation's symbol", dysymtab(b)->extreloff + 8 * (dysymtab(b)->nextrel - 1) + 4 },
        { "a renumbered symbol's n_sect", symtab(b)->symoff + offsetof(struct nlist_64, n_sect) },
        { "a renumbered local relocation", dysymtab(b)->locreloff + 4 },
        { "a __data byte", section(b, SEG_DATA, SECT_DATA)->offset + 48 },
        { "a __text byte", section(b, SEG_TEXT, SECT_TEXT)->offset },
        { "an old string", symtab(b)->stroff + 3 },
        { "an old external relocation", dysymtab(b)->extreloff },
        { "the __LINKEDIT gap", dysymtab(b)->extreloff - 1 },
        { "the appended nlist's n_desc", symtab(b)->symoff + (symtab(b)->nsyms - 1) * sizeof(struct nlist_64)
                                         + offsetof(struct nlist_64, n_desc) + 1 },
        { "the appended nlist's n_value", symtab(b)->symoff + (symtab(b)->nsyms - 1) * sizeof(struct nlist_64)
                                          + offsetof(struct nlist_64, n_value) },
        { "the appended name's padding", symtab(b)->stroff + symtab(b)->strsize - 1 },
    };
    CHECK(memcmp(b + dysymtab(b)->extreloff - 16, before + dysymtab(before)->extreloff - 16, 16) == 0
          && b[dysymtab(b)->extreloff - 1] == 0x5a, "check: the __LINKEDIT gap kept its bytes");
    for (size_t i = 0; i < sizeof breaks / sizeof breaks[0]; i++) {
        uint8_t *x = dup(b, size);
        x[breaks[i].at] ^= 0x01;
        CHECK(mvw_check(before, bsize, x, size, RENAMEX, WRAPPER) == MVW_VERIFY, "check: missed %s", breaks[i].what);
        free(x);
    }
    free(before); free(b);
}

/* Wraps b again, checking the refusal leaves it alone. */
static int rewrap(uint8_t **b, size_t *size, const char *op, const char *sym, mvw_report *r) {
    uint8_t *copy = dup(*b, *size), *b0 = *b;
    size_t size0 = *size;
    int rc = mvw_wrap(b, size, op, sym, r);
    if (rc != MVW_OK)
        CHECK(*b == b0 && *size == size0 && memcmp(*b, copy, size0) == 0, "rewrap %s %s: buffer changed", op, sym);
    free(copy);
    return rc;
}

static void test_second_wrap_extends(void) {
    static const kf_entry t[] = { { RENAME, 0x10 }, { RENAMEX, 0x20 }, { NULL, 0 } };
    kf_spec s = pad_spec(t, NULL);
    uint8_t *before;
    size_t bsize, size;
    mvw_report r;
    uint8_t *b = wrapped(&s, RENAMEX, WRAPPER, &before, &bsize, &size, &r);
    if (!b) { free(before); return; }
    uint8_t *once = dup(b, size);
    size_t once_size = size;
    int rc = rewrap(&b, &size, RENAMEX, "_wrapper2", &r);
    CHECK(rc == MVW_OK && r.entries == 1 && r.stubs == 1 && r.sym_added == 1 && r.section_addr == 0x3e0,
          "second wrap: rc %d (%s) entries %u stubs %u at %llx", rc, mvw_reason(rc), r.entries, r.stubs,
          (unsigned long long)r.section_addr);
    if (rc == MVW_OK) {
        CHECK(mvw_check(once, once_size, b, size, RENAMEX, "_wrapper2") == MVW_OK, "second wrap: mvw_check");
        struct segment_command_64 *text = segment(b, SEG_TEXT);
        struct section_64 *first = (struct section_64 *)(text + 1);
        CHECK(text->nsects == 2 && strncmp(first->sectname, "__drydock_wrap", 16) == 0 && first->addr == 0x3e0
              && first->size == 32 && first->offset == 0x3e0, "second wrap: the section grew down");
        CHECK(((struct mach_header_64 *)b)->sizeofcmds == ((struct mach_header_64 *)once)->sizeofcmds,
              "second wrap: no new load command bytes");
        CHECK(memcmp(b + 0x3f0, once + 0x3f0, 16) == 0, "second wrap: the first stub kept its bytes");
        check_stub(b, 0x3e0, 0x3f0, "second wrap, chained to the first stub");
        CHECK(jmp_relocs(b, 0x3e8, "_wrapper2") == 1 && jmp_relocs(b, 0x3f8, WRAPPER) == 1, "second wrap: jmp relocations");
        struct section_64 *data = section(b, SEG_DATA, SECT_DATA);
        uint64_t q;
        memcpy(&q, b + data->offset + 16 + 8, 8);
        CHECK(q == 0x3e0, "second wrap: slot holds %llx", (unsigned long long)q);
        for (uint32_t i = 0; i < symtab(once)->nsyms; i++)
            CHECK(nlist_at(b, i)->n_sect == nlist_at(once, i)->n_sect, "second wrap: symbol %u renumbered again", i);
        for (uint32_t i = 0; i < dysymtab(b)->nlocrel; i++)
            CHECK(loc_reloc(b, i)->r_symbolnum == loc_reloc(once, i)->r_symbolnum, "second wrap: local reloc %u", i);

        rc = rewrap(&b, &size, RENAMEX, WRAPPER, &r);
        CHECK(rc == MVW_ALREADY_WRAPPED, "third wrap, first SYMBOL again through the chain: rc %d (%s)", rc, mvw_reason(rc));
        rc = rewrap(&b, &size, RENAME, WRAPPER, &r);
        CHECK(rc == MVW_OK && r.sym_added == 0 && r.stubs == 1 && r.section_addr == 0x3d0,
              "another OP, same SYMBOL: rc %d (%s) added %d at %llx", rc, mvw_reason(rc), r.sym_added,
              (unsigned long long)r.section_addr);
    }
    free(once); free(before); free(b);
}

static void test_same_symbol_refused(void) {
    static const kf_entry t[] = { { RENAMEX, 0x20 }, { NULL, 0 } };
    kf_spec s = pad_spec(t, NULL);
    uint8_t *before;
    size_t bsize, size;
    mvw_report r;
    uint8_t *b = wrapped(&s, RENAMEX, WRAPPER, &before, &bsize, &size, &r);
    if (!b) { free(before); return; }
    int rc = rewrap(&b, &size, RENAMEX, WRAPPER, &r);
    CHECK(rc == MVW_ALREADY_WRAPPED, "same SYMBOL again: rc %d (%s)", rc, mvw_reason(rc));
    free(before); free(b);
}

static void test_second_wrap_needs_zero_room(void) {
    static const kf_entry t[] = { { RENAMEX, 0x20 }, { NULL, 0 } };
    kf_spec s = pad_spec(t, NULL);
    s.dirty_pad_at = 0x3ef;   /* just below the first stub */
    uint8_t *before;
    size_t bsize, size;
    mvw_report r;
    uint8_t *b = wrapped(&s, RENAMEX, WRAPPER, &before, &bsize, &size, &r);
    if (!b) { free(before); return; }
    int rc = rewrap(&b, &size, RENAMEX, "_wrapper2", &r);
    CHECK(rc == MVW_PAD_NOT_ZERO, "second wrap over a dirty pad: rc %d (%s)", rc, mvw_reason(rc));
    free(before); free(b);
}

/* A __drydock_wrap that is not first in __TEXT, or not in 16-byte slots, is not one this tool made. */
static void test_malformed_existing(void) {
    static const kf_entry t[] = { { RENAMEX, 0x20 }, { NULL, 0 } };
    kf_spec s = pad_spec(t, NULL);
    uint8_t *before;
    size_t bsize, size;
    mvw_report r;
    uint8_t *b = wrapped(&s, RENAMEX, WRAPPER, &before, &bsize, &size, &r);
    if (!b) { free(before); return; }
    struct section_64 *first = (struct section_64 *)(segment(b, SEG_TEXT) + 1);
    memcpy(first[0].sectname, "__drydock_wrop", 15);
    memcpy(first[1].sectname, "__drydock_wrap", 15);
    CHECK(rewrap(&b, &size, RENAMEX, "_wrapper2", &r) == MVW_MALFORMED, "__drydock_wrap not first");
    memcpy(first[0].sectname, "__drydock_wrap", 15);
    memcpy(first[1].sectname, "__text\0\0\0\0\0\0\0\0", 15);
    first->size = 8;
    CHECK(rewrap(&b, &size, RENAMEX, "_wrapper2", &r) == MVW_MALFORMED, "__drydock_wrap not in 16-byte slots");
    first->size = 16;
    first->flags = S_REGULAR | S_ATTR_PURE_INSTRUCTIONS;
    CHECK(rewrap(&b, &size, RENAMEX, "_wrapper2", &r) == MVW_MALFORMED, "__drydock_wrap with other flags");
    first->flags = S_REGULAR | S_ATTR_PURE_INSTRUCTIONS | S_ATTR_SOME_INSTRUCTIONS; first->align = 2;
    CHECK(rewrap(&b, &size, RENAMEX, "_wrapper2", &r) == MVW_MALFORMED, "__drydock_wrap with another alignment");
    first->align = 4; first->offset += 16;
    CHECK(rewrap(&b, &size, RENAMEX, "_wrapper2", &r) == MVW_MALFORMED, "__drydock_wrap's offset is not its address's");
    free(before); free(b);
}

static void test_reasons(void) {
    for (int rc = MVW_UNMATCHED; rc <= MVW_MALFORMED; rc++)
        CHECK(mvw_reason(rc)[0] != '\0', "reason %d is empty", rc);
    CHECK(mvw_reason(MVW_NOMEM)[0] != '\0', "reason NOMEM is empty");
}

int main(void) {
    test_wraps_one_table();
    test_shared_impl_one_stub();
    test_two_impls_two_stubs();
    test_symbol_already_undefined();
    test_stabs();
    test_refusals();
    test_linkedit_grows();
    test_check_catches();
    test_second_wrap_extends();
    test_same_symbol_refused();
    test_second_wrap_needs_zero_room();
    test_malformed_existing();
    test_reasons();
    if (fails) { printf("%d failure(s)\n", fails); return 1; }
    printf("vnodeop_wrap_test: ok\n");
    return 0;
}
