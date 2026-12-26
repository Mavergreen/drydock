/* DWARF 2-5 .debug_info: every DW_TAG_subprogram with code and every DW_TAG_inlined_subroutine, with
 * address ranges and linkage names, as an inline map (dwarf-info.h). One pass per unit; 32-bit DWARF
 * with 8-byte addresses only. Anything malformed refuses the whole map; ranges that do not nest as the DIE tree
 * does only make the addresses they cover ambiguous. The same pass can record the compile units. */
#include "dwarf-info.h"
#include "dwarf-rd.h"
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define DEPTH_MAX 1024
#define HOPS_MAX 16

enum {
    TAG_INLINED = 0x1d, TAG_COMPILE_UNIT = 0x11, TAG_SUBPROGRAM = 0x2e, TAG_PARTIAL_UNIT = 0x3c, TAG_TYPE_UNIT = 0x41,
    AT_NAME = 0x03, AT_STMT_LIST = 0x10, AT_LANGUAGE = 0x13, AT_APPLE_FLAGS = 0x3fe2,
    AT_LOW_PC = 0x11, AT_HIGH_PC = 0x12, AT_ABSTRACT_ORIGIN = 0x31, AT_SPECIFICATION = 0x47, AT_RANGES = 0x55,
    AT_LINKAGE_NAME = 0x6e, AT_STR_OFFSETS_BASE = 0x72, AT_ADDR_BASE = 0x73, AT_RNGLISTS_BASE = 0x74,
    AT_MIPS_LINKAGE_NAME = 0x2007
};

static void rd_skip(Rd *r, uint64_t n) {
    if (r->bad || (uint64_t)(r->end - r->p) < n) r->bad = 1;
    else r->p += n;
}

static int wraps(uint64_t a, uint64_t b) { return b > UINT64_MAX - a; }

typedef struct { uint64_t attr, form; int64_t ic; } Spec;
typedef struct { uint64_t code, tag; int children; size_t first, n; } Abbrev;
typedef struct { uint64_t off; Abbrev *v; size_t n; Spec *specs; } Table;
typedef struct { uint64_t off; const char *linkage; uint64_t ref; } DieRef;
typedef struct { uint64_t form, u; const uint8_t *s; } Val;
typedef struct {
    uint64_t off, end;
    unsigned version, addr_size;
    uint64_t str_base, addr_base, rng_base, base_pc;
    int has_str_base, has_addr_base, has_rng_base;
} Unit;

typedef struct {
    const ObjcDwarfSections *s;
    char *why;
    size_t whysz;
    Table *tables;
    size_t ntables;
    DieRef *refs;
    size_t nrefs, caprefs, capnodes, capranges;
    ObjcInlineMap *m;
    ObjcDsymUnit *units;
    size_t nunits, capunits;
    int want_units;
} Ctx;

static int refuse(Ctx *c, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(c->why, c->whysz, fmt, ap);
    va_end(ap);
    return -1;
}

static int cmp_abbrev(const void *x, const void *y) {
    const Abbrev *a = x, *b = y;
    return a->code < b->code ? -1 : a->code > b->code;
}

static int known_form(uint64_t f) { return (f >= 0x01 && f <= 0x2c && f != 0x02); }

static const Table *abbrevs(Ctx *c, uint64_t off) {
    Table t = {0}, *g;
    Rd r;
    size_t i, capv = 0, caps = 0, nspecs = 0;
    for (i = 0; i < c->ntables; i++) if (c->tables[i].off == off) return &c->tables[i];
    t.off = off;
    if (off >= c->s->abbrev.n) { refuse(c, "an abbreviation table at 0x%llx, past .debug_abbrev", (unsigned long long)off); return NULL; }
    r.p = c->s->abbrev.p + off; r.end = c->s->abbrev.p + c->s->abbrev.n; r.bad = 0;
    for (;;) {
        Abbrev a = {0};
        a.code = rd_uleb(&r);
        if (r.bad || !a.code) break;
        a.tag = rd_uleb(&r);
        a.children = (int)rd_n(&r, 1);
        a.first = nspecs;
        for (;;) {
            Spec sp = {0};
            sp.attr = rd_uleb(&r); sp.form = rd_uleb(&r);
            if (r.bad || (!sp.attr && !sp.form)) break;
            if (!known_form(sp.form)) {
                refuse(c, "abbreviation %llu at 0x%llx uses unknown form 0x%llx", (unsigned long long)a.code,
                       (unsigned long long)off, (unsigned long long)sp.form);
                goto fail;
            }
            if (sp.form == 0x21) sp.ic = rd_sleb(&r);
            if (nspecs == caps) {
                Spec *gs = realloc(t.specs, (caps = caps ? caps * 2 : 64) * sizeof *gs);
                if (!gs) { refuse(c, "out of memory"); goto fail; }
                t.specs = gs;
            }
            t.specs[nspecs++] = sp;
            a.n++;
        }
        if (r.bad) break;
        if (t.n == capv) {
            Abbrev *ga = realloc(t.v, (capv = capv ? capv * 2 : 64) * sizeof *ga);
            if (!ga) { refuse(c, "out of memory"); goto fail; }
            t.v = ga;
        }
        t.v[t.n++] = a;
    }
    if (r.bad) { refuse(c, "the abbreviation table at 0x%llx is truncated", (unsigned long long)off); goto fail; }
    if (t.n) qsort(t.v, t.n, sizeof *t.v, cmp_abbrev);
    for (i = 1; i < t.n; i++)
        if (t.v[i].code == t.v[i - 1].code) {
            refuse(c, "abbreviation code %llu is defined twice at 0x%llx", (unsigned long long)t.v[i].code, (unsigned long long)off);
            goto fail;
        }
    if (!(g = realloc(c->tables, (c->ntables + 1) * sizeof *g))) { refuse(c, "out of memory"); goto fail; }
    c->tables = g;
    c->tables[c->ntables] = t;
    return &c->tables[c->ntables++];
fail:
    free(t.v); free(t.specs);
    return NULL;
}

static const Abbrev *abbrev_of(const Table *t, uint64_t code) {
    size_t lo = 0, hi = t->n;
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        if (t->v[mid].code == code) return &t->v[mid];
        if (t->v[mid].code < code) lo = mid + 1; else hi = mid;
    }
    return NULL;
}

/* One attribute value; a reference is made absolute in .debug_info. 0, or -1 refused. */
static int read_val(Ctx *c, Rd *r, const Unit *u, uint64_t form, int64_t ic, Val *v) {
    int hops = 0;
    while (form == 0x16) {   /* DW_FORM_indirect */
        form = rd_uleb(r);
        if (++hops > 4 || !known_form(form)) return refuse(c, "an unknown indirect form 0x%llx", (unsigned long long)form);
    }
    v->form = form; v->u = 0; v->s = NULL;
    switch (form) {
    case 0x01: v->u = rd_n(r, 8); break;                                       /* addr */
    case 0x03: rd_skip(r, rd_n(r, 2)); break;                                  /* block2 */
    case 0x04: rd_skip(r, rd_n(r, 4)); break;                                  /* block4 */
    case 0x05: v->u = rd_n(r, 2); break;
    case 0x06: v->u = rd_n(r, 4); break;
    case 0x07: v->u = rd_n(r, 8); break;
    case 0x08:                                                                 /* string */
        v->s = r->p;
        while (!r->bad && r->p < r->end && *r->p) r->p++;
        if (r->p >= r->end) r->bad = 1; else r->p++;
        break;
    case 0x09: case 0x18: rd_skip(r, rd_uleb(r)); break;                       /* block, exprloc */
    case 0x0a: rd_skip(r, rd_n(r, 1)); break;                                  /* block1 */
    case 0x0b: case 0x0c: v->u = rd_n(r, 1); break;                            /* data1, flag */
    case 0x0d: v->u = (uint64_t)rd_sleb(r); break;
    case 0x0e: case 0x17: case 0x1d: case 0x1f: case 0x1c: v->u = rd_n(r, 4); break;
    case 0x0f: case 0x1a: case 0x1b: case 0x22: case 0x23: v->u = rd_uleb(r); break;
    case 0x10: v->u = rd_n(r, u->version == 2 ? (int)u->addr_size : 4); break;  /* ref_addr */
    case 0x11: v->u = rd_n(r, 1); break;                                       /* ref1..ref_udata, unit-relative */
    case 0x12: v->u = rd_n(r, 2); break;
    case 0x13: v->u = rd_n(r, 4); break;
    case 0x14: v->u = rd_n(r, 8); break;
    case 0x15: v->u = rd_uleb(r); break;
    case 0x19: break;                                                          /* flag_present */
    case 0x1e: rd_skip(r, 16); break;                                          /* data16 */
    case 0x20: case 0x24: v->u = rd_n(r, 8); break;                            /* ref_sig8, ref_sup8 */
    case 0x21: v->u = (uint64_t)ic; break;                                     /* implicit_const */
    case 0x25: case 0x29: v->u = rd_n(r, 1); break;                            /* strx1, addrx1 */
    case 0x26: case 0x2a: v->u = rd_n(r, 2); break;
    case 0x27: case 0x2b: v->u = rd_n(r, 3); break;
    case 0x28: case 0x2c: v->u = rd_n(r, 4); break;
    default: return refuse(c, "unknown form 0x%llx", (unsigned long long)form);
    }
    if (form >= 0x11 && form <= 0x15) {
        if (wraps(u->off, v->u)) return refuse(c, "a reference in the unit at 0x%llx wraps", (unsigned long long)u->off);
        v->u += u->off;
    }
    return 0;
}

static int is_const(uint64_t f) { return f == 0x05 || f == 0x06 || f == 0x07 || f == 0x0b || f == 0x0d || f == 0x0f || f == 0x21; }
static int is_addrx(uint64_t f) { return f == 0x1b || (f >= 0x29 && f <= 0x2c); }
static int is_strx(uint64_t f) { return f == 0x1a || (f >= 0x25 && f <= 0x28); }
static int is_local_ref(uint64_t f) { return f >= 0x11 && f <= 0x15; }

static int addr_index(Ctx *c, const Unit *u, uint64_t idx, uint64_t *out) {
    const ObjcBytes *a = &c->s->addr;
    Rd r;
    if (!u->has_addr_base) return refuse(c, "an address index in the unit at 0x%llx, which has no DW_AT_addr_base", (unsigned long long)u->off);
    if (u->addr_base > a->n || idx > (a->n - u->addr_base) / 8) return refuse(c, "address index %llu is past .debug_addr", (unsigned long long)idx);
    r.p = a->p + u->addr_base + idx * 8; r.end = a->p + a->n; r.bad = 0;
    *out = rd_n(&r, 8);
    return r.bad ? refuse(c, "address index %llu is past .debug_addr", (unsigned long long)idx) : 0;
}

static int addr_of(Ctx *c, const Unit *u, const Val *v, uint64_t *out) {
    if (v->form == 0x01) { *out = v->u; return 0; }
    if (is_addrx(v->form)) return addr_index(c, u, v->u, out);
    return refuse(c, "an address of form 0x%llx", (unsigned long long)v->form);
}

static int str_of(Ctx *c, const Unit *u, const Val *v, const char **out) {
    const ObjcBytes *st = &c->s->str;
    uint64_t off = v->u;
    if (v->form == 0x08) { *out = (const char *)v->s; return 0; }
    if (is_strx(v->form)) {
        const ObjcBytes *so = &c->s->str_offsets;
        Rd r;
        if (!u->has_str_base) return refuse(c, "a string index in the unit at 0x%llx, which has no DW_AT_str_offsets_base", (unsigned long long)u->off);
        if (u->str_base > so->n || v->u > (so->n - u->str_base) / 4) return refuse(c, "string index %llu is past .debug_str_offsets", (unsigned long long)v->u);
        r.p = so->p + u->str_base + v->u * 4; r.end = so->p + so->n; r.bad = 0;
        off = rd_n(&r, 4);
        if (r.bad) return refuse(c, "string index %llu is past .debug_str_offsets", (unsigned long long)v->u);
    } else if (v->form != 0x0e) {
        return refuse(c, "a name of form 0x%llx", (unsigned long long)v->form);
    }
    if (off >= st->n || (st->p[st->n - 1] && !memchr(st->p + off, 0, st->n - off))) return refuse(c, "string offset 0x%llx is past .debug_str", (unsigned long long)off);
    *out = (const char *)st->p + off;
    return 0;
}

static int add_range(Ctx *c, uint64_t lo, uint64_t hi, uint32_t node, uint64_t die) {
    ObjcInlineMap *m = c->m;
    if (hi < lo) return refuse(c, "DIE 0x%llx has a range ending before it begins", (unsigned long long)die);
    if (hi == lo) return 0;
    if (m->nranges == c->capranges) {
        ObjcInlineRange *g = realloc(m->ranges, (c->capranges = c->capranges ? c->capranges * 2 : 256) * sizeof *g);
        if (!g) return refuse(c, "out of memory");
        m->ranges = g;
    }
    m->ranges[m->nranges].lo = lo; m->ranges[m->nranges].hi = hi; m->ranges[m->nranges].node = node;
    m->nranges++;
    return 0;
}

/* DWARF 2-4 .debug_ranges, base the unit's low_pc. */
static int ranges_v4(Ctx *c, const Unit *u, uint64_t off, uint32_t node, uint64_t die) {
    const ObjcBytes *rs = &c->s->ranges;
    uint64_t base = u->base_pc;
    Rd r;
    if (off >= rs->n) return refuse(c, "DIE 0x%llx: range list 0x%llx is past .debug_ranges", (unsigned long long)die, (unsigned long long)off);
    r.p = rs->p + off; r.end = rs->p + rs->n; r.bad = 0;
    for (;;) {
        uint64_t b = rd_n(&r, 8), e = rd_n(&r, 8);
        if (r.bad) return refuse(c, "DIE 0x%llx: range list 0x%llx is truncated", (unsigned long long)die, (unsigned long long)off);
        if (!b && !e) return 0;
        if (b == UINT64_MAX) { base = e; continue; }
        if (wraps(base, b) || wraps(base, e))
            return refuse(c, "DIE 0x%llx: range list 0x%llx wraps", (unsigned long long)die, (unsigned long long)off);
        if (add_range(c, base + b, base + e, node, die)) return -1;
    }
}

/* DWARF 5 .debug_rnglists. */
static int ranges_v5(Ctx *c, const Unit *u, const Val *v, uint32_t node, uint64_t die) {
    const ObjcBytes *rl = &c->s->rnglists;
    uint64_t off = v->u, base = u->base_pc;
    Rd r;
    if (v->form == 0x23) {   /* rnglistx */
        uint64_t count;
        if (!u->has_rng_base || u->rng_base < 12 || u->rng_base > rl->n)
            return refuse(c, "DIE 0x%llx: a range list index with no usable DW_AT_rnglists_base", (unsigned long long)die);
        r.p = rl->p + u->rng_base - 4; r.end = rl->p + rl->n; r.bad = 0;
        count = rd_n(&r, 4);
        if (v->u >= count) return refuse(c, "DIE 0x%llx: range list index %llu is past its table", (unsigned long long)die, (unsigned long long)v->u);
        rd_skip(&r, v->u * 4);
        off = rd_n(&r, 4);
        if (r.bad) return refuse(c, "DIE 0x%llx: range list index %llu is past .debug_rnglists", (unsigned long long)die, (unsigned long long)v->u);
        off += u->rng_base;
    } else if (v->form != 0x17) {
        return refuse(c, "DIE 0x%llx: DW_AT_ranges of form 0x%llx", (unsigned long long)die, (unsigned long long)v->form);
    }
    if (off >= rl->n) return refuse(c, "DIE 0x%llx: range list 0x%llx is past .debug_rnglists", (unsigned long long)die, (unsigned long long)off);
    r.p = rl->p + off; r.end = rl->p + rl->n; r.bad = 0;
    for (;;) {
        uint64_t kind = rd_n(&r, 1), a = 0, b = 0, d1, d2;
        int add = 1;
        switch (kind) {
        case 0: if (!r.bad) return 0; break;                                        /* end_of_list */
        case 1: if (addr_index(c, u, rd_uleb(&r), &base)) return -1; add = 0; break; /* base_addressx */
        case 2: if (addr_index(c, u, rd_uleb(&r), &a) || addr_index(c, u, rd_uleb(&r), &b)) return -1; break;
        case 3: if (addr_index(c, u, rd_uleb(&r), &a)) return -1; d1 = rd_uleb(&r); if (wraps(a, d1)) goto wrap; b = a + d1; break;
        case 4: d1 = rd_uleb(&r); d2 = rd_uleb(&r); if (wraps(base, d1) || wraps(base, d2)) goto wrap; a = base + d1; b = base + d2; break;
        case 5: base = rd_n(&r, 8); add = 0; break;
        case 6: a = rd_n(&r, 8); b = rd_n(&r, 8); break;
        case 7: a = rd_n(&r, 8); d1 = rd_uleb(&r); if (wraps(a, d1)) goto wrap; b = a + d1; break;
        default: return refuse(c, "DIE 0x%llx: range list entry kind 0x%llx", (unsigned long long)die, (unsigned long long)kind);
        }
        if (r.bad) return refuse(c, "DIE 0x%llx: range list 0x%llx is truncated", (unsigned long long)die, (unsigned long long)off);
        if (add && add_range(c, a, b, node, die)) return -1;
    }
wrap:
    return refuse(c, "DIE 0x%llx: range list 0x%llx wraps", (unsigned long long)die, (unsigned long long)off);
}

static int add_ref(Ctx *c, uint64_t off, const char *linkage, uint64_t ref) {
    if (c->nrefs == c->caprefs) {
        DieRef *g = realloc(c->refs, (c->caprefs = c->caprefs ? c->caprefs * 2 : 256) * sizeof *g);
        if (!g) return refuse(c, "out of memory");
        c->refs = g;
    }
    c->refs[c->nrefs].off = off; c->refs[c->nrefs].linkage = linkage; c->refs[c->nrefs].ref = ref;
    c->nrefs++;
    return 0;
}

static int add_node(Ctx *c, uint64_t die, uint32_t parent, uint32_t *idx) {
    ObjcInlineMap *m = c->m;
    if (m->nnodes >= UINT32_MAX - 1) return refuse(c, "too many subprograms and inlined copies");
    if (m->nnodes == c->capnodes) {
        ObjcInlineNode *g = realloc(m->nodes, (c->capnodes = c->capnodes ? c->capnodes * 2 : 256) * sizeof *g);
        if (!g) return refuse(c, "out of memory");
        m->nodes = g;
    }
    m->nodes[m->nnodes].linkage = NULL; m->nodes[m->nnodes].parent = parent; m->nodes[m->nnodes].die = die;
    *idx = (uint32_t)m->nnodes++;
    return 0;
}

static int add_unit(Ctx *c, const Unit *u, const Val *name, const Val *flags, const Val *table, const Val *language) {
    ObjcDsymUnit *x;
    const char *s;
    if (c->nunits == c->capunits) {
        ObjcDsymUnit *g = realloc(c->units, (c->capunits = c->capunits ? c->capunits * 2 : 64) * sizeof *g);
        if (!g) return refuse(c, "out of memory");
        c->units = g;
    }
    x = &c->units[c->nunits];
    memset(x, 0, sizeof *x);
    if (name->form) { if (str_of(c, u, name, &s)) return -1; x->name = (char *)s; }
    if (flags->form) { if (str_of(c, u, flags, &s)) return -1; x->flags = (char *)s; }
    x->lo = u->off; x->hi = u->end;
    x->table = table->form ? table->u : UINT64_MAX;
    if (language->u <= UINT32_MAX) x->language = (uint32_t)language->u;
    c->nunits++;
    return 0;
}

static int unit(Ctx *c, uint64_t off, uint64_t *next) {
    const ObjcBytes *info = &c->s->info;
    Unit u = {0};
    Rd r;
    uint64_t len, aoff, utype = 1;
    const Table *t;
    uint32_t encl[DEPTH_MAX];
    int level = 0, first = 1;
    r.p = info->p + off; r.end = info->p + info->n; r.bad = 0;
    len = rd_n(&r, 4);
    if (r.bad || len >= 0xfffffff0 || len > (uint64_t)(r.end - r.p))
        return refuse(c, "the unit at 0x%llx is truncated or 64-bit DWARF", (unsigned long long)off);
    r.end = r.p + len;
    u.off = off; u.end = *next = (uint64_t)(r.end - info->p);
    u.version = (unsigned)rd_n(&r, 2);
    if (u.version < 2 || u.version > 5) return refuse(c, "the unit at 0x%llx is DWARF version %u", (unsigned long long)off, u.version);
    if (u.version == 5) {
        utype = rd_n(&r, 1);
        u.addr_size = (unsigned)rd_n(&r, 1);
        aoff = rd_n(&r, 4);
        if (utype == 2) rd_skip(&r, 12);   /* DW_UT_type: signature, type offset */
        else if (utype != 1 && utype != 3)
            return refuse(c, "the unit at 0x%llx is of type %llu", (unsigned long long)off, (unsigned long long)utype);
    } else {
        aoff = rd_n(&r, 4);
        u.addr_size = (unsigned)rd_n(&r, 1);
    }
    if (r.bad) return refuse(c, "the unit at 0x%llx has a truncated header", (unsigned long long)off);
    if (u.addr_size != 8) return refuse(c, "the unit at 0x%llx is not for 8-byte addresses", (unsigned long long)off);
    if (!(t = abbrevs(c, aoff))) return -1;
    while (r.p < r.end) {
        uint64_t die = (uint64_t)(r.p - info->p), code = rd_uleb(&r);
        const Abbrev *a;
        Val low = {0}, high = {0}, rng = {0}, origin = {0}, spec = {0}, link = {0};
        Val name = {0}, flags = {0}, table = {0}, language = {0};
        int has_low = 0, has_high = 0, has_rng = 0, has_origin = 0, has_spec = 0, has_link = 0;
        uint32_t cur = level ? encl[level - 1] : UINT32_MAX, self = UINT32_MAX;
        const char *linkage = NULL;
        uint64_t ref = UINT64_MAX;
        size_t k;
        if (r.bad) return refuse(c, "the unit at 0x%llx is truncated at DIE 0x%llx", (unsigned long long)off, (unsigned long long)die);
        if (!code) { if (level) level--; continue; }
        if (!(a = abbrev_of(t, code)))
            return refuse(c, "DIE 0x%llx uses abbreviation code %llu, which its table lacks", (unsigned long long)die, (unsigned long long)code);
        for (k = 0; k < a->n; k++) {
            const Spec *sp = &t->specs[a->first + k];
            Val v;
            if (read_val(c, &r, &u, sp->form, sp->ic, &v)) return -1;
            switch (sp->attr) {
            case AT_LOW_PC: low = v; has_low = 1; break;
            case AT_HIGH_PC: high = v; has_high = 1; break;
            case AT_RANGES: rng = v; has_rng = 1; break;
            case AT_ABSTRACT_ORIGIN: origin = v; has_origin = 1; break;
            case AT_SPECIFICATION: spec = v; has_spec = 1; break;
            case AT_LINKAGE_NAME: case AT_MIPS_LINKAGE_NAME: link = v; has_link = 1; break;
            case AT_STR_OFFSETS_BASE: if (first) { u.str_base = v.u; u.has_str_base = 1; } break;
            case AT_ADDR_BASE: if (first) { u.addr_base = v.u; u.has_addr_base = 1; } break;
            case AT_RNGLISTS_BASE: if (first) { u.rng_base = v.u; u.has_rng_base = 1; } break;
            case AT_NAME: name = v; break;
            case AT_APPLE_FLAGS: flags = v; break;
            case AT_STMT_LIST: table = v; break;
            case AT_LANGUAGE: language = v; break;
            }
        }
        if (r.bad) return refuse(c, "the unit at 0x%llx is truncated at DIE 0x%llx", (unsigned long long)off, (unsigned long long)die);
        if (first) {
            if (a->tag != TAG_COMPILE_UNIT && a->tag != TAG_PARTIAL_UNIT && a->tag != TAG_TYPE_UNIT)
                return refuse(c, "the unit at 0x%llx starts with tag 0x%llx", (unsigned long long)off, (unsigned long long)a->tag);
            if (has_low && addr_of(c, &u, &low, &u.base_pc)) return -1;
            if (c->want_units && a->tag == TAG_COMPILE_UNIT && add_unit(c, &u, &name, &flags, &table, &language)) return -1;
            first = 0;
        } else {
            const Val *rv = has_origin ? &origin : has_spec ? &spec : NULL;
            int code_ranges = has_rng || (has_low && has_high);
            if (rv) {
                if (rv->form != 0x10 && !is_local_ref(rv->form))
                    return refuse(c, "DIE 0x%llx refers by form 0x%llx", (unsigned long long)die, (unsigned long long)rv->form);
                if (is_local_ref(rv->form) ? rv->u >= u.end : rv->u >= info->n)
                    return refuse(c, "DIE 0x%llx refers to 0x%llx, outside its %s", (unsigned long long)die,
                                  (unsigned long long)rv->u, is_local_ref(rv->form) ? "unit" : ".debug_info");
                ref = rv->u;
            }
            if (has_link && str_of(c, &u, &link, &linkage)) return -1;
            if (linkage || rv) { if (add_ref(c, die, linkage, ref)) return -1; }
            if ((a->tag == TAG_SUBPROGRAM && code_ranges) || (a->tag == TAG_INLINED && cur != UINT32_MAX)) {
                if (add_node(c, die, a->tag == TAG_SUBPROGRAM ? UINT32_MAX : cur, &self)) return -1;
            } else if (a->tag == TAG_INLINED && code_ranges) {
                return refuse(c, "inlined DIE 0x%llx is outside any subprogram with code", (unsigned long long)die);
            }
            if (self != UINT32_MAX && code_ranges) {
                if (has_rng && u.version < 5) {
                    if (rng.form != 0x17 && rng.form != 0x06 && rng.form != 0x07)
                        return refuse(c, "DIE 0x%llx: DW_AT_ranges of form 0x%llx", (unsigned long long)die, (unsigned long long)rng.form);
                    if (ranges_v4(c, &u, rng.u, self, die)) return -1;
                } else if (has_rng) {
                    if (ranges_v5(c, &u, &rng, self, die)) return -1;
                } else {
                    uint64_t lo, hi;
                    if (addr_of(c, &u, &low, &lo)) return -1;
                    if (is_const(high.form)) {
                        if (wraps(lo, high.u)) return refuse(c, "DIE 0x%llx: its high_pc wraps", (unsigned long long)die);
                        hi = lo + high.u;
                    } else if (addr_of(c, &u, &high, &hi)) return -1;
                    if (add_range(c, lo, hi, self, die)) return -1;
                }
            }
        }
        if (a->children) {
            if (level >= DEPTH_MAX) return refuse(c, "DIE 0x%llx is nested deeper than %d", (unsigned long long)die, DEPTH_MAX);
            encl[level++] = self != UINT32_MAX ? self : cur;
        }
    }
    return 0;
}

static const DieRef *find_ref(const Ctx *c, uint64_t off) {
    size_t lo = 0, hi = c->nrefs;
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        if (c->refs[mid].off == off) return &c->refs[mid];
        if (c->refs[mid].off < off) lo = mid + 1; else hi = mid;
    }
    return NULL;
}

static int link_names(Ctx *c) {
    size_t i;
    for (i = 0; i < c->m->nnodes; i++) {
        ObjcInlineNode *n = &c->m->nodes[i];
        const DieRef *d = find_ref(c, n->die);
        int hops = 0;
        while (d && !d->linkage && d->ref != UINT64_MAX) {
            if (++hops > HOPS_MAX)
                return refuse(c, "DIE 0x%llx: its abstract_origin/specification chain loops or exceeds %d", (unsigned long long)n->die, HOPS_MAX);
            d = find_ref(c, d->ref);
        }
        if (d && d->linkage && !(n->linkage = strdup(d->linkage))) return refuse(c, "out of memory");
    }
    return 0;
}

typedef struct { ObjcInlineRange r; uint32_t depth; } Sorted;
static int cmp_sorted(const void *x, const void *y) {
    const Sorted *a = x, *b = y;
    if (a->r.lo != b->r.lo) return a->r.lo < b->r.lo ? -1 : 1;
    if (a->r.hi != b->r.hi) return a->r.hi > b->r.hi ? -1 : 1;
    if (a->depth != b->depth) return a->depth < b->depth ? -1 : 1;
    return a->r.node < b->r.node ? -1 : a->r.node > b->r.node;
}

typedef struct { uint64_t at; int add; uint32_t node; } Edge;
static int cmp_edge(const void *x, const void *y) {
    const Edge *a = x, *b = y;
    if (a->at != b->at) return a->at < b->at ? -1 : 1;
    return a->add - b->add;
}

/* The deepest of the n distinct nodes in `on` (each count[] > 0), or UINT32_MAX when they are not one node and its
 * ancestors, or an ancestor with ranges of its own is not among them. */
static uint32_t deepest(const ObjcInlineMap *m, const uint32_t *depth, const uint8_t *ranged, const uint32_t *count,
                        const uint32_t *on, size_t n) {
    uint32_t d = on[0], x;
    size_t i, line = 0;
    for (i = 1; i < n; i++) if (depth[on[i]] > depth[d]) d = on[i];
    for (x = d; x != UINT32_MAX; x = m->nodes[x].parent) {
        if (count[x]) line++;
        else if (ranged[x]) return UINT32_MAX;
    }
    return line == n ? d : UINT32_MAX;
}

/* Sort the ranges, and build segs: the address line cut at every range's ends, each piece with its deepest node. */
static int index_map(Ctx *c) {
    ObjcInlineMap *m = c->m;
    uint32_t *depth = NULL, *count = NULL, *on = NULL, *pos = NULL;
    uint8_t *ranged = NULL;
    Sorted *v = NULL;
    Edge *e = NULL;
    size_t i, non = 0, ne = 2 * m->nranges;
    int rc = -1;
    if (!m->nranges) return 0;
    if (!(depth = calloc(m->nnodes, sizeof *depth)) || !(count = calloc(m->nnodes, sizeof *count)) ||
        !(on = malloc(m->nnodes * sizeof *on)) || !(pos = malloc(m->nnodes * sizeof *pos)) ||
        !(ranged = calloc(m->nnodes, 1)) || !(v = malloc(m->nranges * sizeof *v)) || !(e = malloc(ne * sizeof *e)) ||
        !(m->segs = malloc(ne * sizeof *m->segs))) { refuse(c, "out of memory"); goto out; }
    for (i = 0; i < m->nnodes; i++) depth[i] = m->nodes[i].parent == UINT32_MAX ? 0 : depth[m->nodes[i].parent] + 1;
    for (i = 0; i < m->nranges; i++) {
        const ObjcInlineRange *r = &m->ranges[i];
        v[i].r = *r; v[i].depth = depth[r->node]; ranged[r->node] = 1;
        e[2 * i].at = r->lo; e[2 * i].add = 1; e[2 * i].node = r->node;
        e[2 * i + 1].at = r->hi; e[2 * i + 1].add = 0; e[2 * i + 1].node = r->node;
    }
    qsort(v, m->nranges, sizeof *v, cmp_sorted);
    for (i = 0; i < m->nranges; i++) m->ranges[i] = v[i].r;
    qsort(e, ne, sizeof *e, cmp_edge);
    for (i = 0; i < ne;) {
        uint64_t at = e[i].at;
        for (; i < ne && e[i].at == at; i++) {
            uint32_t x = e[i].node;
            if (e[i].add) { if (!count[x]++) { pos[x] = (uint32_t)non; on[non++] = x; } }
            else if (!--count[x]) { on[pos[x]] = on[--non]; pos[on[pos[x]]] = pos[x]; }
        }
        if (non && i < ne) {
            uint32_t d = deepest(m, depth, ranged, count, on, non);
            ObjcInlineRange *last = m->nsegs ? &m->segs[m->nsegs - 1] : NULL;
            if (last && last->hi == at && last->node == d) last->hi = e[i].at;
            else { m->segs[m->nsegs].lo = at; m->segs[m->nsegs].hi = e[i].at; m->segs[m->nsegs].node = d; m->nsegs++; }
        }
    }
    rc = 0;
out:
    free(depth); free(count); free(on); free(pos); free(ranged); free(v); free(e);
    return rc;
}

int objc_dwarf_inline_map(const ObjcDwarfSections *s, ObjcInlineMap *m, char *why, size_t whysz) {
    return objc_dwarf_units(s, m, NULL, NULL, why, whysz);
}

int objc_dwarf_units(const ObjcDwarfSections *s, ObjcInlineMap *m, ObjcDsymUnit **units, size_t *nunits, char *why, size_t whysz) {
    Ctx c;
    uint64_t off = 0, next;
    size_t i;
    int rc = 0;
    memset(m, 0, sizeof *m);
    memset(&c, 0, sizeof c);
    c.s = s; c.why = why; c.whysz = whysz; c.m = m; c.want_units = units != NULL;
    if (whysz) why[0] = 0;
    while (!rc && off < s->info.n) {
        rc = unit(&c, off, &next);
        off = next;
    }
    if (!rc) rc = link_names(&c);
    if (!rc) rc = index_map(&c);
    for (i = 0; i < c.ntables; i++) { free(c.tables[i].v); free(c.tables[i].specs); }
    free(c.tables);
    free(c.refs);
    if (rc) { objc_inline_map_free(m); free(c.units); c.units = NULL; c.nunits = 0; }
    if (units) { *units = c.units; *nunits = c.nunits; }
    return rc;
}

size_t objc_inline_chain(const ObjcInlineMap *m, uint64_t addr, uint32_t *chain, size_t max) {
    size_t lo = 0, hi = m->nsegs, n = 0, k;
    uint32_t x;
    const ObjcInlineRange *s;
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        if (m->segs[mid].lo <= addr) lo = mid + 1; else hi = mid;
    }
    if (!lo || addr >= (s = &m->segs[lo - 1])->hi) return 0;
    if (s->node == UINT32_MAX) return OBJC_INLINE_AMBIGUOUS;
    for (x = s->node; x != UINT32_MAX; x = m->nodes[x].parent) n++;
    for (x = s->node, k = n; x != UINT32_MAX; x = m->nodes[x].parent) if (--k < max) chain[k] = x;
    return n;
}

void objc_inline_map_free(ObjcInlineMap *m) {
    size_t i;
    for (i = 0; i < m->nnodes; i++) free(m->nodes[i].linkage);
    free(m->nodes);
    free(m->ranges);
    free(m->segs);
    memset(m, 0, sizeof *m);
}
