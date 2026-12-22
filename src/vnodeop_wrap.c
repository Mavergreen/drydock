/* vnodeop_wrap.c -- see vnodeop_wrap.h. */
#include <stdlib.h>
#include <string.h>
#include <mach-o/loader.h>
#include <mach-o/nlist.h>
#include <mach-o/stab.h>

#include "vnodeop_wrap.h"
#include "vnodeop.h"
#include "vnodeop_entries.h"
#include "mach_compat.h"

#define MVW_SECT "__drydock_wrap"
#define MVW_STUB 16
#define MVW_LEA_LEN 7
#define MVW_RELOC_BRANCH 2
#define MVW_PAGE 0x1000
#define MVW_FLAGS (S_REGULAR | S_ATTR_PURE_INSTRUCTIONS | S_ATTR_SOME_INSTRUCTIONS)

const char *mvw_reason(int rc) {
    switch (rc) {
    case MVW_UNMATCHED:       return "no symbol is named OP, or no vnode-op entry names it";
    case MVW_NOT_X86_64_KEXT: return "the input is not an x86_64 kext (MH_KEXT_BUNDLE)";
    case MVW_NOT_UNDEFINED:   return "OP is not exactly one undefined symbol";
    case MVW_BAD_ENTRY:       return "a relocation naming OP is not the only external UNSIGNED quad at a 16-byte entry's "
                                     "descriptor slot, in a table ending in a {NULL, NULL} entry";
    case MVW_BAD_IMPL:        return "an OP entry's implementation is not one local UNSIGNED quad pointing into a __TEXT "
                                     "section of pure instructions";
    case MVW_NO_ROOM:         return "the header pad before __TEXT's first section cannot hold the grown load commands "
                                     "and the stubs";
    case MVW_PAD_NOT_ZERO:    return "the header pad the grown load commands or the stubs would take is not all zero";
    case MVW_TOO_MANY_SECTS:  return "__drydock_wrap would make more than 255 sections";
    case MVW_SYMBOL_DEFINED:  return "SYMBOL is defined in the kext, or named by more than one symbol";
    case MVW_ALREADY_WRAPPED: return "an OP entry already reaches SYMBOL through a __drydock_wrap stub";
    case MVW_DYSYMTAB_SHAPE:  return "there is no LC_DYSYMTAB, ntoc, nmodtab, nextrefsyms or nindirectsyms is nonzero, "
                                     "the undefined symbols are not last, or a section relocation or LC_TWOLEVEL_HINTS "
                                     "indexes the symbol table";
    case MVW_LINKEDIT_SHAPE:  return "a load command other than segments, LC_SYMTAB, LC_DYSYMTAB, LC_UUID and version "
                                     "commands is present, or __LINKEDIT is not last in the file and holding only the "
                                     "symbol, string and relocation tables";
    case MVW_VERIFY:          return "the rewrite did not verify against the input";
    case MVW_MALFORMED:       return "the load commands, symbol or relocation tables, or the __drydock_wrap section "
                                     "and its stubs, are malformed";
    case MVW_NOMEM:           return "out of memory";
    default:                  return "";
    }
}

/* The load commands wrap reads, by file offset of each command. */
typedef struct {
    struct mach_header_64 h;
    uint64_t base;
    size_t text_at, le_at, st_at, dy_at;
    struct segment_command_64 text, le;
    struct section_64 first;   /* __TEXT's first section */
    struct symtab_command st;
    struct dysymtab_command dy;
    unsigned k;                /* __TEXT's first section's ordinal */
    unsigned nsect;
    int wrapped, other_lc;
} mvw_img;

static int mvw_parse(const uint8_t *b, size_t size, mvw_img *m) {
    memset(m, 0, sizeof *m);
    if (size < sizeof m->h) return MVW_MALFORMED;
    memcpy(&m->h, b, sizeof m->h);
    size_t at = sizeof m->h;
    if (m->h.sizeofcmds > size - at) return MVW_MALFORMED;
    size_t end = at + m->h.sizeofcmds;
    int have_base = 0, have_text = 0, have_le = 0, have_st = 0, have_dy = 0;
    uint64_t data_end = 0;   /* the end of every segment's file range but __LINKEDIT's */
    for (uint32_t i = 0; i < m->h.ncmds; i++) {
        struct load_command lc;
        if (end - at < sizeof lc) return MVW_MALFORMED;
        memcpy(&lc, b + at, sizeof lc);
        if (lc.cmdsize < sizeof lc || lc.cmdsize > end - at || lc.cmdsize % 8) return MVW_MALFORMED;
        if (lc.cmd == LC_SEGMENT_64) {
            struct segment_command_64 sg;
            if (lc.cmdsize < sizeof sg) return MVW_MALFORMED;
            memcpy(&sg, b + at, sizeof sg);
            if ((uint64_t)sg.nsects * sizeof(struct section_64) != lc.cmdsize - sizeof sg) return MVW_MALFORMED;
            if (sg.fileoff > size || sg.filesize > size - sg.fileoff) return MVW_MALFORMED;
            if (!have_base) { m->base = sg.vmaddr; have_base = 1; }
            if (strncmp(sg.segname, SEG_TEXT, 16) == 0 && !have_text) {
                if (sg.nsects == 0) return MVW_MALFORMED;
                have_text = 1; m->text = sg; m->text_at = at; m->k = m->nsect + 1;
                memcpy(&m->first, b + at + sizeof sg, sizeof m->first);
                for (uint32_t j = 0; j < sg.nsects; j++)
                    if (strncmp((const char *)b + at + sizeof sg + j * sizeof(struct section_64), MVW_SECT, 16) == 0)
                        m->wrapped = 1;
            } else if (strncmp(sg.segname, SEG_LINKEDIT, 16) == 0 && !have_le) {
                have_le = 1; m->le = sg; m->le_at = at;
            } else if (sg.filesize && sg.fileoff + sg.filesize > data_end) {
                data_end = sg.fileoff + sg.filesize;
            }
            if (sg.nsects > 255 - m->nsect) return MVW_MALFORMED;
            m->nsect += sg.nsects;
        } else if (lc.cmd == LC_SYMTAB && !have_st && lc.cmdsize >= sizeof m->st) {
            have_st = 1; memcpy(&m->st, b + at, sizeof m->st); m->st_at = at;
        } else if (lc.cmd == LC_DYSYMTAB && !have_dy && lc.cmdsize >= sizeof m->dy) {
            have_dy = 1; memcpy(&m->dy, b + at, sizeof m->dy); m->dy_at = at;
        } else if (lc.cmd != LC_UUID && lc.cmd != LC_SOURCE_VERSION && lc.cmd != LC_VERSION_MIN_MACOSX
                   && lc.cmd != LC_BUILD_VERSION) {
            m->other_lc = 1;
        }
        at += lc.cmdsize;
    }
    if (!have_text || !have_st) return MVW_MALFORMED;
    if (!have_dy) return MVW_DYSYMTAB_SHAPE;
    if (m->other_lc || !have_le || m->le.fileoff + m->le.filesize != size || data_end > m->le.fileoff
        || m->text.fileoff + m->text.filesize > m->le.fileoff)
        return MVW_LINKEDIT_SHAPE;
    return MVW_OK;
}

/* __LINKEDIT's pieces, in file order. */
enum { MVW_P_LOC, MVW_P_SYM, MVW_P_EXT, MVW_P_STR, MVW_NPIECES };
typedef struct { uint64_t off, len; int kind; } mvw_piece;

static int mvw_piece_cmp(const void *x, const void *y) {
    const mvw_piece *a = x, *b = y;
    return a->off < b->off ? -1 : a->off > b->off;
}

static int mvw_pieces(const mvw_img *m, mvw_piece *p) {
    p[0] = (mvw_piece){ m->dy.locreloff, (uint64_t)m->dy.nlocrel * 8, MVW_P_LOC };
    p[1] = (mvw_piece){ m->st.symoff, (uint64_t)m->st.nsyms * sizeof(struct nlist_64), MVW_P_SYM };
    p[2] = (mvw_piece){ m->dy.extreloff, (uint64_t)m->dy.nextrel * 8, MVW_P_EXT };
    p[3] = (mvw_piece){ m->st.stroff, m->st.strsize, MVW_P_STR };
    qsort(p, MVW_NPIECES, sizeof *p, mvw_piece_cmp);
    uint64_t at = m->le.fileoff, end = m->le.fileoff + m->le.filesize;
    for (int i = 0; i < MVW_NPIECES; i++) {
        if (p[i].len == 0 && p[i].kind != MVW_P_LOC) return MVW_LINKEDIT_SHAPE;
        if (p[i].len == 0) continue;
        if (p[i].off < at || p[i].len > end - p[i].off) return MVW_LINKEDIT_SHAPE;
        at = p[i].off + p[i].len;
    }
    return MVW_OK;
}

/* Packs p's nonempty pieces first, in order; how many. */
static int mvw_nonempty(mvw_piece *p) {
    int n = 0;
    for (int i = 0; i < MVW_NPIECES; i++)
        if (p[i].len) p[n++] = p[i];
    return n;
}

static uint8_t mvw_renumber(uint8_t sect, unsigned k) { return k && sect >= k ? (uint8_t)(sect + 1) : sect; }

/* Stabs whose n_sect is a section ordinal; ld64 puts constants in N_SO's and N_OSO's. */
static int mvw_stab_has_sect(uint8_t type) {
    return type == N_FUN || type == N_STSYM || type == N_LCSYM || type == N_BNSYM || type == N_ENSYM;
}

static uint8_t mvw_sym_sect(uint8_t type, uint8_t sect, unsigned k) {   /* k: as mvw_renumber's */
    if (sect == NO_SECT) return sect;
    if (type & N_STAB) return mvw_stab_has_sect(type) ? mvw_renumber(sect, k) : sect;
    return (type & N_TYPE) == N_SECT ? mvw_renumber(sect, k) : sect;
}

static int mvw_map(int mvn) {
    switch (mvn) {
    case MVN_OK:                 return MVW_OK;
    case MVN_UNMATCHED:
    case MVN_UNREFERENCED:       return MVW_UNMATCHED;
    case MVN_NOT_X86_64_KEXT:    return MVW_NOT_X86_64_KEXT;
    case MVN_NOT_ONE_SYMBOL:
    case MVN_NOT_UNDEFINED:      return MVW_NOT_UNDEFINED;
    case MVN_BAD_RELOC:
    case MVN_NOT_IN_TABLE:
    case MVN_NO_TERMINATOR:      return MVW_BAD_ENTRY;
    case MVN_DYSYMTAB_SHAPE:
    case MVN_UNDEF_NOT_LAST:     return MVW_DYSYMTAB_SHAPE;
    case MVN_NOMEM:              return MVW_NOMEM;
    default:                     return MVW_MALFORMED;
    }
}

static int mvw_u64_cmp(const void *x, const void *y) {
    uint64_t a = *(const uint64_t *)x, b = *(const uint64_t *)y;
    return a < b ? -1 : a > b;
}

/* Everything both mvw_wrap and mvw_check derive from the input alone. */
typedef struct {
    mvw_img m;
    mvn_entry *e;
    size_t n;
    uint64_t *impl;     /* distinct originals, ascending: stub i reaches impl[i] */
    size_t nstubs;
    uint64_t sect_addr, sect_off;   /* the new stubs' start */
    int extend;                     /* 1: __drydock_wrap exists and grows down; nothing is renumbered */
    unsigned rk;                    /* ordinals from rk on go up by one; 0: none */
    uint32_t sym_index;
    int sym_added;
    size_t name_len, str_add;
} mvw_plan;

static void mvw_plan_free(mvw_plan *p) { free(p->e); free(p->impl); }

static int mvw_name_is(const uint8_t *b, const mvw_img *m, uint32_t i, const char *name, int *bad) {
    uint32_t strx;
    memcpy(&strx, b + m->st.symoff + (size_t)i * sizeof(struct nlist_64), 4);
    if (strx >= m->st.strsize) { *bad = 1; return 0; }
    const char *s = (const char *)b + m->st.stroff + strx;
    size_t room = m->st.strsize - strx, len = strlen(name);
    if (!memchr(s, 0, room)) { *bad = 1; return 0; }
    return len < room && memcmp(s, name, len + 1) == 0;
}

static uint64_t mvw_stub_at(const mvw_plan *p, uint64_t impl) {
    for (size_t i = 0; i < p->nstubs; i++)
        if (p->impl[i] == impl) return p->sect_addr + i * MVW_STUB;
    return 0;
}

static int mvw_zero(const uint8_t *b, uint64_t off, uint64_t len) {
    for (uint64_t i = 0; i < len; i++)
        if (b[off + i]) return 0;
    return 1;
}

static uint32_t mvw_word_at(const uint8_t *b, size_t at) { uint32_t w; memcpy(&w, b + at + 4, 4); return w; }

/* Does any OP entry already reach SYMBOL: is any stub on the chain of leas from its implementation one whose
 * jmp names SYMBOL? */
static int mvw_chain_check(const uint8_t *b, size_t size, const mvw_plan *p, const char *symbol) {
    const mvw_img *m = &p->m;
    uint64_t lo = m->first.addr, hi = m->first.addr + m->first.size;
    (void)size;
    for (size_t i = 0; i < p->n; i++) {
        uint64_t at = p->e[i].impl;
        for (unsigned depth = 0; at >= lo && at < hi; depth++) {
            if ((at - lo) % MVW_STUB || depth > m->first.size / MVW_STUB) return MVW_MALFORMED;
            uint64_t off = m->first.offset + (at - lo);
            int32_t disp;
            memcpy(&disp, b + off + 3, 4);
            unsigned named = 0;
            int bad = 0;
            for (uint32_t r = 0; r < m->dy.nextrel; r++) {
                size_t ra = m->dy.extreloff + (size_t)r * 8;
                int32_t addr;
                memcpy(&addr, b + ra, 4);
                if (m->base + (uint64_t)(int64_t)addr != at + MVW_LEA_LEN + 1) continue;
                uint32_t w = mvw_word_at(b, ra), sym = w & 0xffffff;
                if (!(w >> 27 & 1) || sym >= m->st.nsyms) return MVW_MALFORMED;
                named++;
                if (mvw_name_is(b, m, sym, symbol, &bad)) return MVW_ALREADY_WRAPPED;
            }
            if (bad || named != 1 || b[off] != 0x48 || b[off + 1] != 0x8d || b[off + 2] != 0x35) return MVW_MALFORMED;
            at = at + MVW_LEA_LEN + (uint64_t)(int64_t)disp;
        }
    }
    return MVW_OK;
}

static int mvw_plan_for(const uint8_t *b, size_t size, const char *op, const char *symbol, mvw_plan *p) {
    memset(p, 0, sizeof *p);
    if (!mvn_is_x86_64_kext(b, size)) return MVW_NOT_X86_64_KEXT;
    int rc = mvw_map(mvn_find_entries(b, size, op, &p->e, &p->n));
    if (rc != MVW_OK) return rc;
    for (size_t i = 0; i < p->n; i++)
        if (!p->e[i].impl_ok) return MVW_BAD_IMPL;
    rc = mvw_parse(b, size, &p->m);
    if (rc != MVW_OK) return rc;
    const mvw_img *m = &p->m;
    /* __TEXT's first section lies in __TEXT's file range at its own address's offset, so the stubs below
     * it, at the same mapping, land inside the file. */
    if (m->first.addr < m->text.vmaddr || m->first.addr - m->text.vmaddr > m->text.filesize
        || m->first.size > m->text.filesize - (m->first.addr - m->text.vmaddr)
        || m->first.offset != m->text.fileoff + (m->first.addr - m->text.vmaddr))
        return MVW_MALFORMED;
    if (m->wrapped) {
        if (strncmp(m->first.sectname, MVW_SECT, 16) != 0 || m->first.addr % MVW_STUB || m->first.size % MVW_STUB
            || m->first.size > m->first.addr - m->text.vmaddr || m->first.align != 4 || m->first.flags != MVW_FLAGS)
            return MVW_MALFORMED;
        p->extend = 1;
    }
    p->rk = p->extend ? 0 : m->k;
    mvw_piece pc[MVW_NPIECES];
    rc = mvw_pieces(m, pc);
    if (rc != MVW_OK) return rc;

    int bad = 0, found = 0;
    for (uint32_t i = 0; i < m->st.nsyms; i++) {
        uint8_t type = b[m->st.symoff + (size_t)i * sizeof(struct nlist_64) + offsetof(struct nlist_64, n_type)];
        if (type & N_STAB || !mvw_name_is(b, m, i, symbol, &bad)) continue;
        if ((type & N_TYPE) != N_UNDF || found++) return MVW_SYMBOL_DEFINED;
        p->sym_index = i;
    }
    if (bad) return MVW_MALFORMED;
    if (found && p->sym_index < m->dy.iundefsym) return MVW_DYSYMTAB_SHAPE;
    if (!found) {
        p->sym_added = 1; p->sym_index = m->st.nsyms;
        p->name_len = strlen(symbol) + 1;
        p->str_add = (p->name_len + 7) & ~(size_t)7;
    }

    p->impl = malloc(p->n * sizeof *p->impl);
    if (!p->impl) return MVW_NOMEM;
    for (size_t i = 0; i < p->n; i++) p->impl[i] = p->e[i].impl;
    qsort(p->impl, p->n, sizeof *p->impl, mvw_u64_cmp);
    for (size_t i = 0; i < p->n; i++)
        if (i == 0 || p->impl[i] != p->impl[p->nstubs - 1]) p->impl[p->nstubs++] = p->impl[i];

    if (p->extend) {
        rc = mvw_chain_check(b, size, p, symbol);
        if (rc != MVW_OK) return rc;
    } else if (m->nsect >= 255) {
        return MVW_TOO_MANY_SECTS;
    }
    uint64_t top = m->first.addr & ~(uint64_t)(MVW_STUB - 1), len = (uint64_t)p->nstubs * MVW_STUB;
    uint64_t grow = p->extend ? 0 : sizeof(struct section_64);
    uint64_t lc_end = sizeof m->h + (uint64_t)m->h.sizeofcmds + grow;
    if (top < m->text.vmaddr || top - m->text.vmaddr < len) return MVW_NO_ROOM;
    p->sect_addr = top - len;
    p->sect_off = m->text.fileoff + (p->sect_addr - m->text.vmaddr);
    if (p->sect_off < lc_end) return MVW_NO_ROOM;
    if (!mvw_zero(b, sizeof m->h + m->h.sizeofcmds, grow) || !mvw_zero(b, p->sect_off, len))
        return MVW_PAD_NOT_ZERO;
    return MVW_OK;
}

static void mvw_put_reloc(uint8_t *at, int32_t address, uint32_t sym, unsigned pcrel, unsigned length,
                          unsigned ext, unsigned type) {
    uint32_t w = sym | pcrel << 24 | length << 25 | ext << 27 | type << 28;
    memcpy(at, &address, 4);
    memcpy(at + 4, &w, 4);
}

static void mvw_stub(uint8_t *at, uint64_t addr, uint64_t target) {
    static const uint8_t tail[] = { 0xe9, 0, 0, 0, 0, 0xcc, 0xcc, 0xcc, 0xcc };
    int32_t disp = (int32_t)(int64_t)(target - (addr + MVW_LEA_LEN));
    at[0] = 0x48; at[1] = 0x8d; at[2] = 0x35;
    memcpy(at + 3, &disp, 4);
    memcpy(at + MVW_LEA_LEN, tail, sizeof tail);
}

/* The load commands' growth: one section_64, unless __drydock_wrap is there already. */
static uint32_t mvw_lc_grow(const mvw_plan *p) { return p->extend ? 0 : (uint32_t)sizeof(struct section_64); }

static size_t mvw_shifted(const mvw_plan *p, size_t at) {
    return at > p->m.text_at ? at + mvw_lc_grow(p) : at;
}

/* __drydock_wrap's section_64 in the output. */
static struct section_64 mvw_section_out(const mvw_plan *p) {
    struct section_64 s;
    uint64_t len = (uint64_t)p->nstubs * MVW_STUB;
    if (p->extend) {
        s = p->m.first;
        s.size += len;
    } else {
        memset(&s, 0, sizeof s);
        strncpy(s.sectname, MVW_SECT, 16); strncpy(s.segname, SEG_TEXT, 16);
        s.size = len; s.align = 4; s.flags = MVW_FLAGS;
    }
    s.addr = p->sect_addr; s.offset = (uint32_t)p->sect_off;
    return s;
}

/* Writes the wrapped image of b into out (asize bytes, zeroed). */
static void mvw_build(const uint8_t *b, size_t size, const mvw_plan *p, const char *symbol, uint8_t *out, size_t asize) {
    const mvw_img *m = &p->m;
    uint32_t sect_size = mvw_lc_grow(p);
    memcpy(out, b, m->le.fileoff);

    /* Load commands: __drydock_wrap first in __TEXT's list, new or grown down. */
    size_t from = sizeof m->h, to = sizeof m->h;
    for (uint32_t i = 0; i < m->h.ncmds; i++) {
        struct load_command lc;
        memcpy(&lc, b + from, sizeof lc);
        if (from == m->text_at) {
            struct segment_command_64 sg = m->text;
            sg.nsects += !p->extend; sg.cmdsize += sect_size;
            memcpy(out + to, &sg, sizeof sg);
            struct section_64 s = mvw_section_out(p);
            memcpy(out + to + sizeof sg, &s, sizeof s);
            size_t kept = p->extend ? sizeof s : 0;
            memcpy(out + to + sizeof sg + sizeof s, b + from + sizeof sg + kept, lc.cmdsize - sizeof sg - kept);
            to += lc.cmdsize + sect_size;
        } else {
            memcpy(out + to, b + from, lc.cmdsize);
            to += lc.cmdsize;
        }
        from += lc.cmdsize;
    }
    uint32_t sizeofcmds = m->h.sizeofcmds + sect_size;
    memcpy(out + offsetof(struct mach_header_64, sizeofcmds), &sizeofcmds, 4);

    /* __LINKEDIT, in the input's piece order, each grown piece extended at its end. */
    mvw_piece pc[MVW_NPIECES];
    mvw_pieces(m, pc);
    uint64_t newoff[MVW_NPIECES] = { m->dy.locreloff, m->st.symoff, m->dy.extreloff, m->st.stroff };
    uint64_t old_at = m->le.fileoff, new_at = m->le.fileoff;
    for (int i = 0; i < MVW_NPIECES; i++) {
        if (pc[i].len == 0) continue;
        memcpy(out + new_at, b + old_at, pc[i].off - old_at);
        new_at += pc[i].off - old_at;
        newoff[pc[i].kind] = new_at;
        memcpy(out + new_at, b + pc[i].off, pc[i].len);
        new_at += pc[i].len;
        if (pc[i].kind == MVW_P_EXT) {
            for (size_t s = 0; s < p->nstubs; s++, new_at += 8)
                mvw_put_reloc(out + new_at, (int32_t)(p->sect_addr + s * MVW_STUB + MVW_LEA_LEN + 1 - m->base),
                              p->sym_index, 1, 2, 1, MVW_RELOC_BRANCH);
        } else if (pc[i].kind == MVW_P_SYM && p->sym_added) {
            struct nlist_64 n;
            memset(&n, 0, sizeof n);
            n.n_un.n_strx = m->st.strsize; n.n_type = N_UNDF | N_EXT; n.n_desc = 0xfe00;
            memcpy(out + new_at, &n, sizeof n);
            new_at += sizeof n;
        } else if (pc[i].kind == MVW_P_STR && p->sym_added) {
            memcpy(out + new_at, symbol, p->name_len);
            new_at += p->str_add;
        }
        old_at = pc[i].off + pc[i].len;
    }
    memcpy(out + new_at, b + old_at, size - old_at);

    struct symtab_command st = m->st;
    st.symoff = (uint32_t)newoff[MVW_P_SYM]; st.stroff = (uint32_t)newoff[MVW_P_STR];
    st.nsyms += (uint32_t)p->sym_added; st.strsize += (uint32_t)p->str_add;
    memcpy(out + mvw_shifted(p, m->st_at), &st, sizeof st);
    struct dysymtab_command dy = m->dy;
    if (dy.nlocrel) dy.locreloff = (uint32_t)newoff[MVW_P_LOC];
    dy.extreloff = (uint32_t)newoff[MVW_P_EXT];
    dy.nextrel += (uint32_t)p->nstubs; dy.nundefsym += (uint32_t)p->sym_added;
    memcpy(out + mvw_shifted(p, m->dy_at), &dy, sizeof dy);
    struct segment_command_64 le = m->le;
    le.filesize = asize - le.fileoff;
    uint64_t pages = (le.filesize + MVW_PAGE - 1) & ~(uint64_t)(MVW_PAGE - 1);
    if (le.vmsize < pages) le.vmsize = pages;
    memcpy(out + mvw_shifted(p, m->le_at), &le, sizeof le);

    /* Renumber section ordinals, then point the entries at the stubs. */
    for (uint32_t i = 0; i < m->st.nsyms; i++) {
        uint8_t *n = out + st.symoff + (size_t)i * sizeof(struct nlist_64);
        n[offsetof(struct nlist_64, n_sect)] = mvw_sym_sect(n[offsetof(struct nlist_64, n_type)],
                                                            n[offsetof(struct nlist_64, n_sect)], p->rk);
    }
    for (uint32_t i = 0; i < m->dy.nlocrel; i++) {
        uint8_t *r = out + dy.locreloff + (size_t)i * 8;
        uint32_t w;
        memcpy(&w, r + 4, 4);
        uint32_t sym = w & 0xffffff;
        if (p->rk && sym >= p->rk) { w = (w & ~0xffffffu) | (sym + 1); memcpy(r + 4, &w, 4); }
    }
    for (size_t i = 0; i < p->n; i++) {
        uint64_t stub = mvw_stub_at(p, p->e[i].impl);
        memcpy(out + p->e[i].off + 8, &stub, 8);
        uint8_t *r = out + dy.locreloff + (p->e[i].impl_rel_at - m->dy.locreloff);
        uint32_t w;
        memcpy(&w, r + 4, 4);
        w = (w & ~0xffffffu) | m->k;
        memcpy(r + 4, &w, 4);
    }
    for (size_t s = 0; s < p->nstubs; s++)
        mvw_stub(out + p->sect_off + s * MVW_STUB, p->sect_addr + s * MVW_STUB, p->impl[s]);
}

static size_t mvw_grown(size_t size, const mvw_plan *p) {
    return size + 8 * p->nstubs + (p->sym_added ? sizeof(struct nlist_64) : 0) + p->str_add;
}

/* Is file offset `at` (in the part before __LINKEDIT) one the wrap may change? */
static int mvw_changeable(const mvw_plan *p, size_t lc_end, uint64_t at) {
    if (at < lc_end) return 1;
    if (at >= p->sect_off && at - p->sect_off < p->nstubs * MVW_STUB) return 1;
    for (size_t i = 0; i < p->n; i++)
        if (at >= p->e[i].off + 8 && at < p->e[i].off + 16) return 1;
    return 0;
}

static int mvw_reloc_word(const uint8_t *r, uint32_t *w) { memcpy(w, r + 4, 4); return 0; }

static int mvw_verify(const uint8_t *b, size_t bsize, const uint8_t *a, size_t asize, const mvw_plan *p,
                      const char *op, const char *symbol) {
    const mvw_img *m = &p->m;
    mvw_img x;
    if (asize != mvw_grown(bsize, p) || mvw_parse(a, asize, &x) != MVW_OK) return MVW_VERIFY;
    size_t lc_end = sizeof x.h + x.h.sizeofcmds;

    /* The header and load commands: the same, but for the section, the counts and the moved pieces. */
    struct mach_header_64 h = m->h;
    h.sizeofcmds += mvw_lc_grow(p);
    if (memcmp(&h, &x.h, sizeof h) != 0 || x.nsect != m->nsect + !p->extend || x.k != m->k) return MVW_VERIFY;
    size_t from = sizeof m->h, to = sizeof x.h;
    for (uint32_t i = 0; i < m->h.ncmds; i++) {
        struct load_command lb, la;
        memcpy(&lb, b + from, sizeof lb);
        memcpy(&la, a + to, sizeof la);
        if (lb.cmd != la.cmd) return MVW_VERIFY;
        if (from == m->text_at) {
            struct segment_command_64 sg = m->text;
            sg.nsects += !p->extend; sg.cmdsize += mvw_lc_grow(p);
            struct section_64 s;
            memcpy(&s, a + to + sizeof sg, sizeof s);
            size_t kept = p->extend ? sizeof s : 0;
            uint64_t had = p->extend ? m->first.size : 0;
            if (memcmp(&sg, a + to, sizeof sg) != 0 || strncmp(s.sectname, MVW_SECT, 16) != 0
                || strncmp(s.segname, SEG_TEXT, 16) != 0 || s.addr != p->sect_addr
                || s.size != had + p->nstubs * MVW_STUB || s.offset != p->sect_off || s.align != 4
                || s.flags != MVW_FLAGS || s.reloff || s.nreloc || s.reserved1 || s.reserved2 || s.reserved3
                || memcmp(b + from + sizeof sg + kept, a + to + sizeof sg + sizeof s, lb.cmdsize - sizeof sg - kept) != 0)
                return MVW_VERIFY;
        } else if (from == m->le_at) {
            struct segment_command_64 le = m->le;
            le.filesize = asize - le.fileoff; le.vmsize = x.le.vmsize;
            if (memcmp(&le, a + to, sizeof le) != 0 || x.le.vmsize < le.filesize || x.le.vmsize < m->le.vmsize)
                return MVW_VERIFY;
        } else if (from == m->st_at) {
            struct symtab_command st = m->st;
            st.symoff = x.st.symoff; st.stroff = x.st.stroff;
            st.nsyms += (uint32_t)p->sym_added; st.strsize += (uint32_t)p->str_add;
            if (memcmp(&st, &x.st, sizeof st) != 0) return MVW_VERIFY;
        } else if (from == m->dy_at) {
            struct dysymtab_command dy = m->dy;
            dy.locreloff = x.dy.locreloff; dy.extreloff = x.dy.extreloff;
            dy.nextrel += (uint32_t)p->nstubs; dy.nundefsym += (uint32_t)p->sym_added;
            if (memcmp(&dy, &x.dy, sizeof dy) != 0) return MVW_VERIFY;
        } else if (lb.cmdsize != la.cmdsize || memcmp(b + from, a + to, lb.cmdsize) != 0) {
            return MVW_VERIFY;
        }
        from += lb.cmdsize; to += la.cmdsize;
    }

    /* Every byte before __LINKEDIT but the load commands, the stubs and the slots. */
    for (uint64_t i = 0; i < m->le.fileoff; i++)
        if (b[i] != a[i] && !mvw_changeable(p, lc_end, i)) return MVW_VERIFY;

    /* The entries reach their stubs, and each stub its original. */
    mvn_entry *e = NULL;
    size_t n = 0;
    int rc = mvn_find_entries(a, asize, op, &e, &n);
    int ok = rc == MVN_OK && n == p->n;
    for (size_t i = 0; ok && i < n; i++) {
        uint32_t w;
        mvw_reloc_word(a + e[i].impl_rel_at, &w);
        ok = e[i].addr == p->e[i].addr && e[i].impl_ok && e[i].impl == mvw_stub_at(p, p->e[i].impl)
            && (w & 0xffffff) == m->k
            && e[i].impl_rel_at - x.dy.locreloff == p->e[i].impl_rel_at - m->dy.locreloff;
    }
    free(e);
    if (!ok) return MVW_VERIFY;
    for (size_t s = 0; s < p->nstubs; s++) {
        uint8_t want[MVW_STUB];
        mvw_stub(want, p->sect_addr + s * MVW_STUB, p->impl[s]);
        if (memcmp(a + p->sect_off + s * MVW_STUB, want, MVW_STUB) != 0) return MVW_VERIFY;
    }

    /* Symbols: the same names and fields, ordinals renumbered; SYMBOL undefined at its index. */
    for (uint32_t i = 0; i < m->st.nsyms; i++) {
        struct nlist_64 nb, na;
        memcpy(&nb, b + m->st.symoff + (size_t)i * sizeof nb, sizeof nb);
        memcpy(&na, a + x.st.symoff + (size_t)i * sizeof na, sizeof na);
        nb.n_sect = mvw_sym_sect(nb.n_type, nb.n_sect, p->rk);
        if (memcmp(&nb, &na, sizeof nb) != 0) return MVW_VERIFY;
    }
    if (memcmp(b + m->st.stroff, a + x.st.stroff, m->st.strsize) != 0) return MVW_VERIFY;
    int bad = 0;
    struct nlist_64 ns;
    memcpy(&ns, a + x.st.symoff + (size_t)p->sym_index * sizeof ns, sizeof ns);
    if (!mvw_name_is(a, &x, p->sym_index, symbol, &bad) || (ns.n_type & (N_STAB | N_TYPE)) != N_UNDF
        || !(ns.n_type & N_EXT) || p->sym_index < x.dy.iundefsym)
        return MVW_VERIFY;
    if (p->sym_added) {
        struct nlist_64 want;
        memset(&want, 0, sizeof want);
        want.n_un.n_strx = m->st.strsize; want.n_type = N_UNDF | N_EXT; want.n_desc = 0xfe00;
        if (memcmp(&ns, &want, sizeof ns) != 0
            || !mvw_zero(a, x.st.stroff + m->st.strsize + p->name_len, p->str_add - p->name_len))
            return MVW_VERIFY;
    }

    /* __LINKEDIT's bytes outside its pieces: the input's, moved with the pieces before them. */
    mvw_piece pb[MVW_NPIECES], pa[MVW_NPIECES];
    if (mvw_pieces(m, pb) != MVW_OK || mvw_pieces(&x, pa) != MVW_OK) return MVW_VERIFY;
    int nb = mvw_nonempty(pb), na = mvw_nonempty(pa);
    if (nb != na) return MVW_VERIFY;
    uint64_t gb = m->le.fileoff, ga = x.le.fileoff;
    for (int i = 0; i <= nb; i++) {
        uint64_t eb = i < nb ? pb[i].off : bsize, ea = i < nb ? pa[i].off : asize;
        if ((i < nb && pa[i].kind != pb[i].kind) || eb - gb != ea - ga || memcmp(b + gb, a + ga, eb - gb) != 0)
            return MVW_VERIFY;
        if (i < nb) { gb = pb[i].off + pb[i].len; ga = pa[i].off + pa[i].len; }
    }

    /* Relocations: the old external ones unchanged, then one BRANCH per stub; local ones renumbered. */
    if (memcmp(b + m->dy.extreloff, a + x.dy.extreloff, (size_t)m->dy.nextrel * 8) != 0) return MVW_VERIFY;
    for (size_t s = 0; s < p->nstubs; s++) {
        uint8_t want[8];
        mvw_put_reloc(want, (int32_t)(p->sect_addr + s * MVW_STUB + MVW_LEA_LEN + 1 - m->base), p->sym_index,
                      1, 2, 1, MVW_RELOC_BRANCH);
        if (memcmp(a + x.dy.extreloff + ((size_t)m->dy.nextrel + s) * 8, want, 8) != 0) return MVW_VERIFY;
    }
    for (uint32_t i = 0; i < m->dy.nlocrel; i++) {
        size_t rb = m->dy.locreloff + (size_t)i * 8, ra = x.dy.locreloff + (size_t)i * 8;
        uint32_t wb, wa;
        mvw_reloc_word(b + rb, &wb);
        mvw_reloc_word(a + ra, &wa);
        uint32_t sym = wb & 0xffffff;
        int slot = 0;
        for (size_t j = 0; j < p->n; j++)
            if (p->e[j].impl_rel_at == rb) slot = 1;
        uint32_t want = (wb & ~0xffffffu) | (slot ? m->k : p->rk && sym >= p->rk ? sym + 1 : sym);
        if (memcmp(b + rb, a + ra, 4) != 0 || wa != want) return MVW_VERIFY;
    }
    return MVW_OK;
}

int mvw_check(const uint8_t *before, size_t bsize, const uint8_t *after, size_t asize,
              const char *op, const char *symbol) {
    mvw_plan p;
    int rc = mvw_plan_for(before, bsize, op, symbol, &p);
    if (rc == MVW_OK) rc = mvw_verify(before, bsize, after, asize, &p, op, symbol);
    mvw_plan_free(&p);
    return rc;
}

int mvw_wrap(uint8_t **buf, size_t *size, const char *op, const char *symbol, mvw_report *r) {
    if (r) memset(r, 0, sizeof *r);
    mvw_plan p;
    int rc = mvw_plan_for(*buf, *size, op, symbol, &p);
    uint8_t *out = NULL;
    size_t asize = 0;
    if (rc != MVW_OK) goto out;
    asize = mvw_grown(*size, &p);
    rc = MVW_NOMEM;
    if (!(out = calloc(1, asize))) goto out;
    mvw_build(*buf, *size, &p, symbol, out, asize);
    rc = mvw_verify(*buf, *size, out, asize, &p, op, symbol);
    if (rc != MVW_OK) goto out;
    if (r) {
        r->entries = (unsigned)p.n; r->stubs = (unsigned)p.nstubs; r->sym_index = p.sym_index;
        r->sym_added = p.sym_added; r->section_addr = p.sect_addr;
    }
    free(*buf);
    *buf = out; *size = asize; out = NULL;
out:
    free(out);
    mvw_plan_free(&p);
    return rc;
}
