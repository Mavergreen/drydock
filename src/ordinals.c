/* ordinals.c -- the library-ordinal map. See ordinals.h. */
#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <mach-o/loader.h>
#include <mach-o/nlist.h>

#include "ordinals.h"
#include "uleb.h"
#include "mach_compat.h"

int mo_is_ordinal_lc(uint32_t cmd) {
    return cmd == LC_LOAD_DYLIB || cmd == LC_LOAD_WEAK_DYLIB ||
           cmd == LC_REEXPORT_DYLIB || cmd == LC_LOAD_UPWARD_DYLIB;
}

static const struct { const char *name; uint32_t cmd; } MO_KINDS[] = {
    { "load",     LC_LOAD_DYLIB },
    { "weak",     LC_LOAD_WEAK_DYLIB },
    { "reexport", LC_REEXPORT_DYLIB },
    { "upward",   LC_LOAD_UPWARD_DYLIB },
};

uint32_t mo_kind_from_name(const char *name) {
    if (!name) return 0;
    for (size_t i = 0; i < sizeof MO_KINDS / sizeof MO_KINDS[0]; i++)
        if (strcmp(name, MO_KINDS[i].name) == 0) return MO_KINDS[i].cmd;
    return 0;
}

const char *mo_kind_name(uint32_t cmd) {
    for (size_t i = 0; i < sizeof MO_KINDS / sizeof MO_KINDS[0]; i++)
        if (cmd == MO_KINDS[i].cmd) return MO_KINDS[i].name;
    return NULL;
}

const char *mo_lc_str_at(const struct load_command *lc, uint32_t offset) {
    if (offset >= lc->cmdsize || !memchr((const char *)lc + offset, 0, lc->cmdsize - offset))
        return NULL;
    return (const char *)lc + offset;
}

int mo_map_build(const uint8_t *buf, uint32_t ncmds, int base,
                  int (*is_deleted)(const char *name, void *ctx), void *ctx,
                  mo_map *map, int *out_nnew) {
    int nold = 0, nnew = base;
    const uint8_t *p = buf + sizeof(struct mach_header_64);

    /* Walks buf/ncmds directly, not via mi_each_lc: buf is the raw pre-rewrite
     * buffer mr_process_thin (src/rewrite.c) owns and passes straight through, not an
     * mi_image, so there is nothing here for mi_each_lc to iterate. */
    for (uint32_t i = 0; i < ncmds; i++) {
        const struct load_command *lc = (const struct load_command *)p;
        /* LC_LAZY_LOAD_DYLIB (0x20, the legacy -lazy_library form) carries a
         * library ordinal exactly like LC_LOAD_DYLIB does -- undefined
         * symbols can bind against it by index -- but mo_is_ordinal_lc()
         * deliberately does not treat it as ordinal-bearing (see its own
         * comment: only the four dylib kinds this codebase has actually
         * tested renumbering for). Silently skipping it here would leave it
         * out of the map entirely, so any symbol bound to it -- or to a
         * dylib load command AFTER it -- gets a wrong or stale ordinal once
         * mo_map_apply runs: a renumbering that is silently wrong, not one
         * that fails loudly. Teaching mo_is_ordinal_lc to count it instead
         * would fix that, but would also be new, untested renumbering
         * semantics (does LC_LAZY_LOAD_DYLIB slot into the ordinal sequence
         * at the same position LC_LOAD_DYLIB would? nothing here has ever
         * exercised that). This codebase's rule for "we don't know" is to
         * refuse, not guess -- so refuse explicitly, with a clear reason,
         * rather than either of those. */
        if (lc->cmd == LC_LAZY_LOAD_DYLIB) {
            fprintf(stderr, "ERROR: LC_LAZY_LOAD_DYLIB present (this binary was linked "
                            "with the legacy -lazy_library flag); refusing rather than "
                            "renumbering library ordinals. It carries an ordinal like "
                            "LC_LOAD_DYLIB does, but this codebase has never exercised "
                            "renumbering it, so guessing at the semantics is not safe -- "
                            "re-link without -lazy_library, or leave this binary's "
                            "dylib/rpath load commands untouched.\n");
            return -1;
        }
        if (mo_is_ordinal_lc(lc->cmd)) {
            const struct dylib_command *dc = (const struct dylib_command *)p;
            const char *name = mo_lc_str_at(lc, dc->dylib.name.offset);
            if (!name) {
                fprintf(stderr, "ERROR: malformed dylib load command (no name from offset %u "
                                "to cmdsize %u); refusing\n",
                        dc->dylib.name.offset, lc->cmdsize);
                return -1;
            }
            if (++nold > MO_MAX_DYLIBS) {
                fprintf(stderr, "ERROR: more than %d dylibs\n", MO_MAX_DYLIBS);
                return -1;
            }
            map->old_to_new[nold] = is_deleted(name, ctx) ? 0 : ++nnew;
            if (map->cmd) map->cmd[nold] = lc->cmd;
        }
        p += lc->cmdsize;
    }

    map->n = nold;
    *out_nnew = nnew;
    return 0;
}

int mo_count_ordinal_lcs(const uint8_t *lcs, uint32_t ncmds) {
    const uint8_t *p = lcs;
    int count = 0;
    /* Walks lcs/ncmds directly, not via mi_each_lc: lcs is a freshly-emitted,
     * headerless load-command table (e.g. build_lcs's own scratch output,
     * see ordinals.h), not preceded by a mach_header_64 -- so there is no
     * mi_image to wrap it in. */
    for (uint32_t i = 0; i < ncmds; i++) {
        const struct load_command *lc = (const struct load_command *)p;
        if (mo_is_ordinal_lc(lc->cmd)) count++;
        p += lc->cmdsize;
    }
    return count;
}

int mo_map_validate(const mo_map *map, int base, int max_new, int nadds,
                     const uint8_t *new_lcs, uint32_t new_ncmds) {
    if (map->n < 0 || map->n > MO_MAX_DYLIBS) {
        fprintf(stderr, "ERROR: ordinal map: n=%d out of range\n", map->n);
        return -1;
    }

    /* Survivors must be exactly base+1, base+2, ... in the same order their
     * old ordinals appear -- that is what "renumber by a single left-to-right
     * pass" means. A gap, a repeat, or a value out of that sequence is proof
     * the map didn't come from one such pass. */
    int expect = base + 1, survivors = 0;
    for (int i = 1; i <= map->n; i++) {
        int v = map->old_to_new[i];
        if (v == 0) continue;
        if (v != expect) {
            fprintf(stderr, "ERROR: ordinal map: old_to_new[%d]=%d is not "
                            "dense/increasing (expected %d)\n", i, v, expect);
            return -1;
        }
        expect++;
        survivors++;
    }
    if (expect - 1 != max_new) {
        fprintf(stderr, "ERROR: ordinal map: %d survivors + base %d != "
                        "max_new %d\n", survivors, base, max_new);
        return -1;
    }

    /* Cross-check against what the caller's rewrite actually produced, when
     * it's given one to check against. This is the check that catches the
     * map and the emitted load-command table independently disagreeing about
     * which dylib survived -- the historical bug class. */
    if (new_lcs) {
        int actual = mo_count_ordinal_lcs(new_lcs, new_ncmds);
        int expected_total = max_new + nadds;
        if (actual != expected_total) {
            fprintf(stderr, "ERROR: ordinal map disagrees with the rewritten "
                            "load commands: map implies %d ordinal-bearing "
                            "dylibs (%d survivors + %d inserted + %d added), "
                            "but the new table has %d\n",
                    expected_total, survivors, base, nadds, actual);
            return -1;
        }
    }
    return 0;
}

/* A truncated operand ends the walk rather than refusing, as skipping it
 * always did (tests/relations_test.c test_bind_walk_observes). */
static const uint8_t *mo_uleb_read(const uint8_t *p, const uint8_t *end, uint64_t *v) {
    int s = 0;
    *v = 0;
    while (p < end) {
        uint8_t b = *p++;
        if (s < 64) *v |= (uint64_t)(b & 0x7f) << s;
        s += 7;
        if (!(b & 0x80)) break;
    }
    return p;
}

static const uint8_t *mo_sleb_read(const uint8_t *p, const uint8_t *end, int64_t *v) {
    uint64_t r = 0;
    int s = 0;
    uint8_t b = 0;
    while (p < end) {
        b = *p++;
        if (s < 64) r |= (uint64_t)(b & 0x7f) << s;
        s += 7;
        if (!(b & 0x80)) break;
    }
    if (s < 64 && (b & 0x40)) r |= ~(uint64_t)0 << s;
    *v = (int64_t)r;
    return p;
}

int mo_respells_add(mo_respells *r, uint32_t at, uint32_t len, int ord) {
    if (r->n == r->cap) {
        size_t cap = r->cap ? r->cap * 2 : 16;
        mo_respell *v = realloc(r->v, cap * sizeof *v);
        if (!v) return -1;
        r->v = v; r->cap = cap;
    }
    r->v[r->n].at = at; r->v[r->n].len = len; r->v[r->n].ord = ord;
    r->n++;
    return 0;
}

/* `wide`, when not NULL, takes each renumbered opcode that cannot keep its
 * width, which is otherwise a refusal. */
static int mo_bind_walk_ev(uint8_t *base, uint32_t size, const int *map,
                           int nold, const char *what, long *changed,
                           mo_bind_obs obs, void *ctx, int symbols,
                           const uint8_t **first_done, mo_respells *wide) {
    uint8_t *p = base, *end = base + size;
    mo_bind_state st;
    memset(&st, 0, sizeof st);
    while (p < end) {
        uint8_t op = *p & BIND_OPCODE_MASK, imm = *p & BIND_IMMEDIATE_MASK;
        uint8_t *op_at = p;
        st.at = p;
        st.event = MO_EV_BIND;
        st.count = 1;
        st.skip = 0;
        switch (op) {
        case BIND_OPCODE_DONE:
            if (first_done && !*first_done) *first_done = p;
            st.done_at = p;
            p++;
            break;
        case BIND_OPCODE_SET_TYPE_IMM:
            st.type = imm;
            p++;
            break;
        case BIND_OPCODE_SET_DYLIB_SPECIAL_IMM: {
            /* imm is a 4-bit SIGNED field (self/exe/flat -- no ordinal to
             * renumber, so this never writes). Sign-extend from 4 bits, then
             * map the three defined values onto MO_ORD_*. */
            int v = (int)imm;
            if (v & 0x8) v -= 16;
            switch (v) {
            case  0: st.ordinal = MO_ORD_SELF;    break;
            case -1: st.ordinal = MO_ORD_EXE;     break;
            case -2: st.ordinal = MO_ORD_FLAT;    break;
            case -3: st.ordinal = MO_ORD_WEAK_LOOKUP; break;
            default: st.ordinal = MO_ORD_UNKNOWN; break;
            }
            st.ord_at = p; st.ord_len = 1;
            p++;
            break;
        }
        case BIND_OPCODE_DO_BIND:
        case BIND_OPCODE_DO_BIND_ADD_ADDR_IMM_SCALED:
            st.len = 1;
            if (obs) obs(&st, ctx);
            st.offset += 8 + (op == BIND_OPCODE_DO_BIND ? 0 : (uint64_t)imm * 8);
            p++;
            break;
        case BIND_OPCODE_SET_DYLIB_ORDINAL_IMM: {
            int old = imm, neu = old;
            if (map) {
                if (old < 1 || old > nold) {
                    fprintf(stderr, "ERROR: %s: ordinal %d out of range\n", what, old);
                    return -1;
                }
                neu = map[old];
                if (neu == 0) {
                    fprintf(stderr, "ERROR: %s binds a symbol to the dylib being "
                                    "deleted; refusing\n", what);
                    return -1;
                }
                if (neu > BIND_IMMEDIATE_MASK && !wide) {
                    fprintf(stderr, "ERROR: %s: ordinal %d no longer fits the 4-bit "
                                    "immediate form (would need a stream rebuild)\n", what, neu);
                    return -1;
                }
                if (neu > BIND_IMMEDIATE_MASK) {
                    if (mo_respells_add(wide, (uint32_t)(p - base), 1, neu) != 0) {
                        fprintf(stderr, "ERROR: %s: out of memory\n", what);
                        return -1;
                    }
                } else {
                    *p = (uint8_t)(BIND_OPCODE_SET_DYLIB_ORDINAL_IMM | (neu & BIND_IMMEDIATE_MASK));
                }
                if (neu != old && changed) (*changed)++;
            }
            st.ordinal = (!map && old == 0) ? MO_ORD_SELF : neu;
            st.ord_at = p; st.ord_len = 1;
            p++;
            break;
        }
        case BIND_OPCODE_SET_DYLIB_ORDINAL_ULEB: {
            uint64_t v = 0;
            int len = mu_decode(p + 1, end, &v);
            int neu;
            if (len <= 0) { fprintf(stderr, "ERROR: %s: bad ULEB\n", what); return -1; }
            if (map) {
                if (v < 1 || v > (uint64_t)nold) {
                    fprintf(stderr, "ERROR: %s: ordinal %llu out of range\n",
                            what, (unsigned long long)v);
                    return -1;
                }
                neu = map[v];
                if (neu == 0) {
                    fprintf(stderr, "ERROR: %s binds a symbol to the dylib being "
                                    "deleted; refusing\n", what);
                    return -1;
                }
                /* Rewrite in place, padded to the old width when the new
                 * value is shorter; growing the stream would shift all of
                 * LINKEDIT, so a longer one goes to `wide` or is refused. */
                if (mu_minlen((uint64_t)neu) > len && !wide) {
                    fprintf(stderr, "ERROR: %s: ULEB ordinal %d changes width "
                                    "(would need a stream rebuild)\n", what, neu);
                    return -1;
                }
                if (mu_minlen((uint64_t)neu) > len) {
                    if (mo_respells_add(wide, (uint32_t)(p - base), (uint32_t)(1 + len), neu) != 0) {
                        fprintf(stderr, "ERROR: %s: out of memory\n", what);
                        return -1;
                    }
                } else {
                    mu_encode_fixed(p + 1, (uint64_t)neu, len);
                }
                if ((uint64_t)neu != v && changed) (*changed)++;
            } else {
                /* Observe-only: no map, so no MAP-range check against
                 * `nold`. An ENCODING-range check still applies -- `v` came
                 * straight from the file, so bound it against the format's
                 * own ceiling (MO_MAX_DYLIBS) before trusting it as an
                 * `int`; an out-of-range v cast to int is, per C99
                 * 6.3.1.3p3, implementation-defined at best. */
                if (v < 1 || v > (uint64_t)MO_MAX_DYLIBS) {
                    fprintf(stderr, "ERROR: %s: ordinal %llu out of range\n",
                            what, (unsigned long long)v);
                    return -1;
                }
                neu = (int)v;
            }
            st.ordinal = neu;
            st.ord_at = p; st.ord_len = (uint32_t)(1 + len);
            p += 1 + len;
            break;
        }
        case BIND_OPCODE_SET_SYMBOL_TRAILING_FLAGS_IMM: {
            uint8_t *name = p + 1;
            p++;
            while (p < end && *p) p++;      /* NUL-terminated symbol name */
            if (p < end) {
                /* NUL found within `end`: `name` is a valid, in-bounds C
                 * string, safe to hand an observer. */
                if (!map) {
                    st.symbol = (const char *)name;
                    st.weak = (imm & BIND_SYMBOL_FLAGS_WEAK_IMPORT) != 0;
                    st.flags = imm;
                }
                p++;
                if (symbols && obs) {
                    st.len = (uint32_t)(p - op_at);
                    st.event = MO_EV_SYMBOL;
                    obs(&st, ctx);
                    st.event = MO_EV_BIND;
                }
            } else if (!map) {
                /* Observe-only, and the trailing symbol name runs off the
                 * end of the stream with no NUL: refuse rather than hand
                 * the observer a pointer that is not a valid C string --
                 * this module's stance throughout is to refuse malformed
                 * input, not guess at it (see e.g. mo_map_build's refusal
                 * of LC_LAZY_LOAD_DYLIB). The renumbering path has never
                 * needed to make this call: it only skips past the name,
                 * never reads it as a string, so it is untouched here. */
                fprintf(stderr, "ERROR: %s: unterminated symbol name\n", what);
                return -1;
            }
            break;
        }
        case BIND_OPCODE_SET_ADDEND_SLEB:
            p = (uint8_t *)mo_sleb_read(p + 1, end, &st.addend);
            break;
        case BIND_OPCODE_SET_SEGMENT_AND_OFFSET_ULEB:
            st.seg = imm;
            p = (uint8_t *)mo_uleb_read(p + 1, end, &st.offset);
            break;
        case BIND_OPCODE_ADD_ADDR_ULEB: {
            uint64_t v;
            p = (uint8_t *)mo_uleb_read(p + 1, end, &v);
            st.offset += v;
            break;
        }
        case BIND_OPCODE_DO_BIND_ADD_ADDR_ULEB: {
            uint64_t v;
            p = (uint8_t *)mo_uleb_read(p + 1, end, &v);
            st.len = (uint32_t)(p - op_at);
            if (obs) obs(&st, ctx);
            st.offset += 8 + v;
            break;
        }
        case BIND_OPCODE_DO_BIND_ULEB_TIMES_SKIPPING_ULEB: {
            uint64_t n, skip;
            p = (uint8_t *)mo_uleb_read(p + 1, end, &n);
            p = (uint8_t *)mo_uleb_read(p, end, &skip);
            st.len = (uint32_t)(p - op_at);
            st.count = n;
            st.skip = skip;
            if (obs) obs(&st, ctx);
            st.offset += n * (8 + skip);
            break;
        }
        default:
            fprintf(stderr, "ERROR: %s: unknown bind opcode 0x%02x\n", what, op);
            return -1;
        }
    }
    return 0;
}

/* See ordinals.h for the full contract. */
int mo_bind_walk(uint8_t *base, uint32_t size, const int *map,
                 int nold, const char *what, long *changed,
                 mo_bind_obs obs, void *ctx) {
    return mo_bind_walk_ev(base, size, map, nold, what, changed, obs, ctx, 0, NULL, NULL);
}

int mo_bind_observe_symbols(const uint8_t *base, uint32_t size, const char *what,
                            mo_bind_obs obs, void *ctx, const uint8_t **first_done) {
    if (first_done) *first_done = NULL;
    return mo_bind_walk_ev((uint8_t *)base, size, NULL, 0, what, NULL, obs, ctx, 1, first_done, NULL);
}

/* Thin renumber-only call into mo_bind_walk, for mo_map_apply's three
 * streams -- keeps their call sites unchanged. */
static int mo_bind_stream(uint8_t *base, uint32_t size, const int *map,
                                int nold, const char *what, long *changed, mo_respells *wide) {
    return mo_bind_walk_ev(base, size, map, nold, what, changed, NULL, NULL, 0, NULL, wide);
}

/* Thin observe-only call into mo_bind_walk, for a caller that never wants
 * to write: the ONE place `base` stops being const, so read-only-ness is a
 * property of having called this function rather than of a `map == NULL`
 * a caller could get wrong. See ordinals.h's own comment. */
int mo_bind_observe(const uint8_t *base, uint32_t size, const char *what,
                    mo_bind_obs obs, void *ctx) {
    return mo_bind_walk((uint8_t *)base, size, NULL, 0, what, NULL, obs, ctx);
}

/* See ordinals.h for the full contract -- exported so other callers
 * bounds-check a bind/weak/lazy stream the same way
 * this module always has, rather than writing a second check that could
 * disagree with this one. */
int mo_fits(uint64_t off, uint64_t len, size_t size) {
    return off <= (uint64_t)size && len <= (uint64_t)size - off;
}

int mo_map_apply(uint8_t *buf, size_t size, const mo_map *m, int verbose,
                 mo_counts *counts) {
    return mo_map_apply_wide(buf, size, m, verbose, counts, NULL);
}

int mo_map_apply_wide(uint8_t *buf, size_t size, const mo_map *m, int verbose,
                      mo_counts *counts, mo_respells wide[3]) {
    const int *map = m->old_to_new;
    int nold = m->n;
    struct mach_header_64 *hdr = (struct mach_header_64 *)buf;
    uint8_t *lcp = buf + sizeof(struct mach_header_64);
    struct symtab_command *st = NULL;
    struct dyld_info_command *di = NULL;
    int chained = 0;

    /* Walks hdr->ncmds directly, not via mi_each_lc: a preliminary scan to
     * locate LC_SYMTAB/LC_DYLD_INFO, over the same raw buf/size the caller
     * owns rather than an mi_image (same reason as mo_map_build above) --
     * and unlike that one, this walk's own buffer IS mutated, just not by
     * this loop: the nsyms/bind-stream loops further down in this same
     * function overwrite n_desc/ordinal bytes in buf once st/di are found. */
    for (uint32_t i = 0; i < hdr->ncmds; i++) {
        struct load_command *lc = (struct load_command *)lcp;
        if (lc->cmd == LC_SYMTAB) st = (struct symtab_command *)lcp;
        else if (lc->cmd == LC_DYLD_INFO || lc->cmd == LC_DYLD_INFO_ONLY)
            di = (struct dyld_info_command *)lcp;
        else if (lc->cmd == LC_DYLD_CHAINED_FIXUPS) chained = 1;
        lcp += lc->cmdsize;
    }

    if (chained) {
        fprintf(stderr, "ERROR: image uses LC_DYLD_CHAINED_FIXUPS, whose import "
                        "table also carries library ordinals; renumbering it is "
                        "not implemented. Refusing rather than corrupting.\n");
        return -1;
    }
    /* Filled as each walk below goes, and handed back only once every one of
     * them has succeeded: a refused renumbering changed nothing a caller may
     * keep. */
    mo_counts c = { 0, 0, 0, 0, 0 };
    if (!(hdr->flags & MH_TWOLEVEL)) {
        if (verbose) printf("  Flat namespace: no library ordinals to renumber.\n");
        c.flat = 1;
        if (counts) *counts = c;
        return 0;
    }

    /* The nlist figure, under the name this function has always kept it by
     * -- the summary printf below reports it -- and copied into c.nlist at
     * the end. */
    long changed = 0;
    if (st) {
        /* image.h and fat.h both bound every access they make against a size
         * the caller gives them; this module read straight from st->symoff/
         * nsyms/stroff/strsize -- taken from the file, not derived -- with no
         * such check, so a malformed LC_SYMTAB could read (and, for n_desc,
         * WRITE) past the buffer. Refuse instead. */
        if (!mo_fits(st->symoff, (uint64_t)st->nsyms * sizeof(struct nlist_64), size)) {
            fprintf(stderr, "ERROR: LC_SYMTAB's symbol table (offset %u, %u entries) "
                            "does not fit within the %zu-byte image; refusing\n",
                    st->symoff, st->nsyms, size);
            return -1;
        }
        if (!mo_fits(st->stroff, st->strsize, size)) {
            fprintf(stderr, "ERROR: LC_SYMTAB's string table (offset %u, %u bytes) "
                            "does not fit within the %zu-byte image; refusing\n",
                    st->stroff, st->strsize, size);
            return -1;
        }
        struct nlist_64 *syms = (struct nlist_64 *)(buf + st->symoff);
        for (uint32_t i = 0; i < st->nsyms; i++) {
            struct nlist_64 *n = &syms[i];
            if (n->n_type & N_STAB) continue;
            uint8_t type = n->n_type & N_TYPE;
            if (type != N_UNDF && type != N_PBUD) continue;
            int old = GET_LIBRARY_ORDINAL(n->n_desc);
            if (old < 1 || old > MAX_LIBRARY_ORDINAL) continue;  /* SELF/DYNAMIC/EXECUTABLE */
            if (old > nold) {
                fprintf(stderr, "ERROR: symtab ordinal %d exceeds %d dylibs\n", old, nold);
                return -1;
            }
            if (map[old] == 0) {
                /* n_strx is itself untrusted input; only follow it into the
                 * string table already proven (above) to fit within `size`,
                 * and only if it lands inside strsize -- otherwise name the
                 * symbol by index instead of reading past the string table. */
                char nmbuf[64];
                const char *nm;
                if ((uint64_t)n->n_un.n_strx < st->strsize) {
                    nm = (const char *)(buf + st->stroff + n->n_un.n_strx);
                } else {
                    snprintf(nmbuf, sizeof nmbuf, "(symtab entry %u, bad n_strx)", i);
                    nm = nmbuf;
                }
                fprintf(stderr, "ERROR: symbol %s still binds to the dylib being "
                                "deleted; refusing\n", nm);
                return -1;
            }
            if (map[old] != old) {
                uint16_t d = n->n_desc;
                SET_LIBRARY_ORDINAL(d, (uint8_t)map[old]);
                n->n_desc = d;
                changed++;
            }
        }
    }

    if (di) {
        if (di->bind_size) {
            if (!mo_fits(di->bind_off, di->bind_size, size)) {
                fprintf(stderr, "ERROR: LC_DYLD_INFO's bind stream (offset %u, %u bytes) "
                                "does not fit within the %zu-byte image; refusing\n",
                        di->bind_off, di->bind_size, size);
                return -1;
            }
            if (mo_bind_stream(buf + di->bind_off, di->bind_size, map, nold, "bind",
                               &c.bind, wide ? &wide[0] : NULL) != 0)
                return -1;
        }
        if (di->weak_bind_size) {
            if (!mo_fits(di->weak_bind_off, di->weak_bind_size, size)) {
                fprintf(stderr, "ERROR: LC_DYLD_INFO's weak bind stream (offset %u, %u "
                                "bytes) does not fit within the %zu-byte image; refusing\n",
                        di->weak_bind_off, di->weak_bind_size, size);
                return -1;
            }
            if (mo_bind_stream(buf + di->weak_bind_off, di->weak_bind_size, map, nold,
                                "weak bind", &c.weak, wide ? &wide[1] : NULL) != 0)
                return -1;
        }
        if (di->lazy_bind_size) {
            if (!mo_fits(di->lazy_bind_off, di->lazy_bind_size, size)) {
                fprintf(stderr, "ERROR: LC_DYLD_INFO's lazy bind stream (offset %u, %u "
                                "bytes) does not fit within the %zu-byte image; refusing\n",
                        di->lazy_bind_off, di->lazy_bind_size, size);
                return -1;
            }
            if (mo_bind_stream(buf + di->lazy_bind_off, di->lazy_bind_size, map, nold,
                                "lazy bind", &c.lazy, wide ? &wide[2] : NULL) != 0)
                return -1;
        }
    }

    if (verbose)
        printf("  Renumbered library ordinals: %ld symbol entries + bind streams\n", changed);
    c.nlist = changed;
    if (counts) *counts = c;
    return 0;
}
