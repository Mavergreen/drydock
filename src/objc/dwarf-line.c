/* DWARF 2-5 .debug_line: every row of a section's line programs (report.h's objc_dwarf_lines), or a .dSYM's units'
 * rows and file MD5s, each from its own table (dwarf-info.h's objc_dwarf_unit_lines). */
#include "report.h"
#include "dwarf-rd.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---- DWARF .debug_line ------------------------------------------------------------------------ */

static const char *rd_str(Rd *r) {
    const uint8_t *s = r->p;
    while (!r->bad && r->p < r->end && *r->p) r->p++;
    if (r->bad || r->p >= r->end) { r->bad = 1; return NULL; }
    r->p++;
    return (const char *)s;
}

typedef struct { char **v; size_t n; } Strs;
static int strs_add(Strs *s, char *x) {
    char **g;
    if (!x || !(g = realloc(s->v, (s->n + 1) * sizeof *g))) { free(x); return -1; }
    s->v = g; s->v[s->n++] = x;
    return 0;
}
static void strs_free(Strs *s) { size_t i; for (i = 0; s->v && i < s->n; i++) free(s->v[i]); free(s->v); memset(s, 0, sizeof *s); }
static char *dup_join(const char *dir, const char *name) {
    size_t a = dir ? strlen(dir) : 0, b = strlen(name);
    char *r = malloc(a + b + 2);
    if (!r) return NULL;
    if (name[0] == '/' || !a) memcpy(r, name, b + 1);
    else { memcpy(r, dir, a); r[a] = '/'; memcpy(r + a + 1, name, b + 1); }
    return r;
}

/* What one table is read for when it isn't for names: then its names are only counted, so a long one that many entries
 * share costs nothing. md5 points at the MD5s in the section; bare counts the DWARF 5 files with none. */
typedef struct { unsigned version; size_t nfiles, bare, nmd5, cap; const uint8_t **md5, *first; } Files;
static int add_file(Files *f, const uint8_t *md5) {
    const uint8_t **g;
    if (!f->nfiles++) f->first = md5;
    if (!md5) { f->bare++; return 0; }
    if (f->nmd5 == f->cap) {
        if (!(g = realloc(f->md5, (f->cap = f->cap ? f->cap * 2 : 16) * sizeof *g))) return -1;
        f->md5 = g;
    }
    f->md5[f->nmd5++] = md5;
    return 0;
}

/* One DWARF 5 entry-format list: path, directory index and, for f, MD5 only (timestamps and sizes skipped). */
static int v5_entries(Rd *r, const uint8_t *ls, size_t lsz, const Strs *dirs, Strs *out, int is_dir, Files *f, char *why, size_t whysz) {
    uint64_t fmt[16][2], count, i;
    unsigned nfmt = (unsigned)rd_n(r, 1), k, j;
    if (nfmt > 16) { snprintf(why, whysz, "a DWARF 5 entry format with %u fields", nfmt); return -1; }
    for (k = 0; k < nfmt; k++) { fmt[k][0] = rd_uleb(r); fmt[k][1] = rd_uleb(r); }
    for (k = 0; f && k < nfmt; k++)
        for (j = 0; j < k; j++)
            if (fmt[j][0] == fmt[k][0] && (fmt[k][0] == 1 || fmt[k][0] == 2 || fmt[k][0] == 5)) {
                snprintf(why, whysz, "a DWARF 5 entry format with two fields of type %llu", (unsigned long long)fmt[k][0]);
                return -1;
            }
    count = rd_uleb(r);
    if (r->bad || count > 100000) { snprintf(why, whysz, "truncated DWARF 5 entry formats"); return -1; }
    for (i = 0; i < count; i++) {
        const char *path = NULL;
        const uint8_t *md5 = NULL;
        uint64_t dir = 0;
        for (k = 0; k < nfmt; k++) {
            uint64_t ct = fmt[k][0], form = fmt[k][1], v = 0;
            const char *s = NULL;
            if (ct == 5 && form == 0x1e) md5 = r->p;
            switch (form) {
            case 0x08: s = rd_str(r); break;                                  /* DW_FORM_string */
            case 0x1f: v = rd_n(r, 4);                                        /* DW_FORM_line_strp */
                if (!ls || v >= lsz || (ls[lsz - 1] && !memchr(ls + v, 0, lsz - v))) { snprintf(why, whysz, "a line_strp outside __debug_line_str"); return -1; }
                s = (const char *)ls + v; break;
            case 0x0f: v = rd_uleb(r); break;                                 /* DW_FORM_udata */
            case 0x0b: v = rd_n(r, 1); break;
            case 0x05: v = rd_n(r, 2); break;
            case 0x06: v = rd_n(r, 4); break;
            case 0x07: v = rd_n(r, 8); break;
            case 0x1e: rd_n(r, 8); rd_n(r, 8); break;                         /* DW_FORM_data16 (MD5) */
            case 0x09: { uint64_t n = rd_uleb(r); if ((uint64_t)(r->end - r->p) < n) r->bad = 1; else r->p += n; break; }
            default: snprintf(why, whysz, "DWARF 5 form 0x%llx in a file table", (unsigned long long)form); return -1;
            }
            if (ct == 1) path = s;
            else if (ct == 2) dir = v;
        }
        if (r->bad || !path) { snprintf(why, whysz, "a DWARF 5 %s entry without a path", is_dir ? "directory" : "file"); return -1; }
        if (is_dir) { if (f) out->n++; else if (strs_add(out, strdup(path))) return -1; }
        else {
            if (dir >= dirs->n) { snprintf(why, whysz, "a file entry naming directory %llu of %zu", (unsigned long long)dir, dirs->n); return -1; }
            if (f) { out->n++; if (add_file(f, md5)) return -1; }
            else if (strs_add(out, dup_join(dirs->v[dir], path))) return -1;
        }
    }
    return 0;
}

static int add_row_(ObjcDwarfRow **rows, size_t *n, size_t *cap, uint64_t addr, const Strs *files, uint64_t file, int v5,
                    uint64_t line, uint64_t col, int end, char *why, size_t whysz) {
    ObjcDwarfRow *g;
    uint64_t fi = v5 ? file : file - 1;
    if ((!v5 && !file) || fi >= files->n) { snprintf(why, whysz, "a row naming file %llu of %zu", (unsigned long long)file, files->n); return -1; }
    if (!files->v && (line > UINT32_MAX || col > UINT32_MAX)) { snprintf(why, whysz, "a row at line %llu, column %llu", (unsigned long long)line, (unsigned long long)col); return -1; }
    if (*n == *cap) {
        if (!(g = realloc(*rows, (*cap = *cap ? *cap * 2 : 256) * sizeof *g))) return -1;
        *rows = g;
    }
    g = &(*rows)[(*n)++];
    g->addr = addr; g->line = (uint32_t)line; g->col = (uint32_t)col; g->end = end;
    g->file = NULL;
    if (files->v && !(g->file = strdup(files->v[fi]))) { (*n)--; return -1; }
    return 0;
}

/* objc_dwarf_lines; or, with f, one table's rows, their file NULL, and its files. -2 when out of memory. */
static int read_lines(const uint8_t *sect, size_t size, const uint8_t *line_str, size_t line_str_size,
                      int (*reloc)(void *ctx, uint64_t off, uint64_t *addr), void *ctx,
                      ObjcDwarfRow **rows, size_t *nrows, Files *f, char *why, size_t whysz) {
    size_t off = 0, cap = 0;
    why[0] = 0;
    *rows = NULL; *nrows = 0;
    while (off < size) {
        Rd r, prog;
        uint64_t len, hlen, version;
        unsigned min_inst, line_range, opcode_base, k;
        int line_base, have_addr = 0;
        uint8_t std_len[256];
        Strs dirs = {0}, files = {0};
        uint64_t addr = 0, file = 1, line = 1, col = 0;
        r.p = sect + off; r.end = sect + size; r.bad = 0;
        len = rd_n(&r, 4);
        if (r.bad || len == 0xffffffff || len > (uint64_t)(r.end - r.p)) { snprintf(why, whysz, "a line program unit at 0x%zx is truncated or 64-bit DWARF", off); goto refuse; }
        r.end = r.p + len;
        off = (size_t)(r.end - sect);
        version = rd_n(&r, 2);
        if (f) f->version = (unsigned)version;
        if (version < 2 || version > 5) { snprintf(why, whysz, "DWARF line table version %llu", (unsigned long long)version); goto refuse; }
        if (version == 5 && (rd_n(&r, 1) != 8 || rd_n(&r, 1) != 0)) { snprintf(why, whysz, "a DWARF 5 line table not for 8-byte addresses"); goto refuse; }
        hlen = rd_n(&r, 4);
        if (r.bad || hlen > (uint64_t)(r.end - r.p)) { snprintf(why, whysz, "a line table header past its unit"); goto refuse; }
        prog = r; prog.p = r.p + hlen;
        min_inst = (unsigned)rd_n(&r, 1);
        if (version >= 4 && rd_n(&r, 1) != 1) { snprintf(why, whysz, "a VLIW line table"); goto refuse; }
        rd_n(&r, 1);   /* default_is_stmt */
        line_base = (int8_t)rd_n(&r, 1);
        line_range = (unsigned)rd_n(&r, 1);
        opcode_base = (unsigned)rd_n(&r, 1);
        if (r.bad || !line_range || !opcode_base) { snprintf(why, whysz, "a malformed line table header"); goto refuse; }
        for (k = 1; k < opcode_base; k++) std_len[k] = (uint8_t)rd_n(&r, 1);
        if (version < 5) {
            const char *s;
            while ((s = rd_str(&r)) && *s) { if (f) dirs.n++; else if (strs_add(&dirs, strdup(s))) goto refuse; }
            while ((s = rd_str(&r)) && *s) {
                uint64_t d = rd_uleb(&r);
                rd_uleb(&r); rd_uleb(&r);
                if (d > dirs.n) { snprintf(why, whysz, "a file entry naming directory %llu", (unsigned long long)d); goto refuse; }
                if (f) files.n++;
                else if (strs_add(&files, dup_join(d ? dirs.v[d - 1] : NULL, s))) goto refuse;
            }
            if (r.bad) { snprintf(why, whysz, "a truncated file table"); goto refuse; }
        } else if (v5_entries(&r, line_str, line_str_size, NULL, &dirs, 1, f, why, whysz) ||
                   v5_entries(&r, line_str, line_str_size, &dirs, &files, 0, f, why, whysz))
            goto refuse;
        if (f && r.p != prog.p) { snprintf(why, whysz, "a line table header that does not end with its files"); goto refuse; }
        file = version == 5 ? 0 : 1;
        while (prog.p < prog.end && !prog.bad) {
            unsigned op = (unsigned)rd_n(&prog, 1);
            if (op >= opcode_base) {
                unsigned adj = op - opcode_base;
                addr += (uint64_t)(adj / line_range) * min_inst;
                line += (uint64_t)(int64_t)(line_base + (int)(adj % line_range));
                if (!have_addr) { snprintf(why, whysz, "a row before any DW_LNE_set_address"); goto refuse; }
                if (add_row_(rows, nrows, &cap, addr, &files, file, version == 5, line, col, 0, why, whysz)) goto refuse;
                continue;
            }
            switch (op) {
            case 0: {
                uint64_t n = rd_uleb(&prog);
                const uint8_t *next;
                unsigned sub;
                if (prog.bad || !n || n > (uint64_t)(prog.end - prog.p)) { snprintf(why, whysz, "a truncated extended opcode"); goto refuse; }
                next = prog.p + n;
                sub = (unsigned)rd_n(&prog, 1);
                if (sub == 1) {
                    if (!have_addr) { snprintf(why, whysz, "a sequence without DW_LNE_set_address"); goto refuse; }
                    if (add_row_(rows, nrows, &cap, addr, &files, file, version == 5, line, col, 1, why, whysz)) goto refuse;
                    addr = 0; file = version == 5 ? 0 : 1; line = 1; col = 0; have_addr = 0;
                } else if (sub == 2) {
                    uint64_t at = (uint64_t)(prog.p - sect);
                    if (n != 9) { snprintf(why, whysz, "a DW_LNE_set_address not of 8 bytes"); goto refuse; }
                    rd_n(&prog, 8);
                    if (reloc(ctx, at, &addr)) { snprintf(why, whysz, "the DW_LNE_set_address at 0x%llx has no supported relocation", (unsigned long long)at); goto refuse; }
                    have_addr = 1;
                } else if (sub == 3 && version < 5) {
                    const char *s = rd_str(&prog);
                    uint64_t d = rd_uleb(&prog);
                    if (f && s && d <= dirs.n) files.n++;
                    else if (!s || d > dirs.n || strs_add(&files, dup_join(d ? dirs.v[d - 1] : NULL, s))) { snprintf(why, whysz, "a bad DW_LNE_define_file"); goto refuse; }
                }
                prog.p = next;
                break;
            }
            case 1:
                if (!have_addr) { snprintf(why, whysz, "a row before any DW_LNE_set_address"); goto refuse; }
                if (add_row_(rows, nrows, &cap, addr, &files, file, version == 5, line, col, 0, why, whysz)) goto refuse;
                break;
            case 2: addr += rd_uleb(&prog) * min_inst; break;
            case 3: line += (uint64_t)rd_sleb(&prog); break;
            case 4: file = rd_uleb(&prog); break;
            case 5: col = rd_uleb(&prog); break;
            case 8: addr += (uint64_t)((255 - opcode_base) / line_range) * min_inst; break;
            case 9: addr += rd_n(&prog, 2); break;
            case 6: case 7: case 10: case 11: break;
            default:
                for (k = 0; op < opcode_base && k < std_len[op]; k++) rd_uleb(&prog);
                break;
            }
        }
        if (prog.bad) { snprintf(why, whysz, "a truncated line program"); goto refuse; }
        if (f && version < 5) f->bare = files.n;
        strs_free(&dirs); strs_free(&files);
        continue;
    refuse:
        strs_free(&dirs); strs_free(&files);
        { size_t i; for (i = 0; i < *nrows; i++) free((*rows)[i].file); }
        free(*rows); *rows = NULL; *nrows = 0;
        if (why[0]) return -1;
        snprintf(why, whysz, "out of memory");   /* the one failure that gives no reason above */
        return -2;
    }
    return 0;
}

int objc_dwarf_lines(const uint8_t *sect, size_t size, const uint8_t *line_str, size_t line_str_size,
                     int (*reloc)(void *ctx, uint64_t off, uint64_t *addr), void *ctx,
                     ObjcDwarfRow **rows, size_t *nrows, char *why, size_t whysz) {
    return read_lines(sect, size, line_str, line_str_size, reloc, ctx, rows, nrows, NULL, why, whysz) ? -1 : 0;
}

/* ---- a .dSYM's units -------------------------------------------------------------------------- */

static int linked_address(void *ctx, uint64_t off, uint64_t *addr) {
    const ObjcBytes *t = ctx;
    Rd r;
    if (off > t->n) return -1;
    r.p = t->p + off; r.end = t->p + t->n; r.bad = 0;
    *addr = rd_n(&r, 8);
    return r.bad ? -1 : 0;
}

static int cmp_md5(const void *x, const void *y) { return memcmp(*(const uint8_t *const *)x, *(const uint8_t *const *)y, 16); }
static size_t distinct(Files *f) {
    size_t i, n = f->nmd5 != 0;
    if (n) qsort(f->md5, f->nmd5, sizeof *f->md5, cmp_md5);
    for (i = 1; i < f->nmd5; i++) if (memcmp(f->md5[i - 1], f->md5[i], 16)) n++;
    return n + f->bare;
}

typedef struct { ObjcDwarfRow w; size_t seq; } Placed;
static int cmp_placed(const void *x, const void *y) {
    const Placed *a = x, *b = y;
    if (a->w.addr != b->w.addr) return a->w.addr < b->w.addr ? -1 : 1;
    if (a->w.end != b->w.end) return a->w.end ? -1 : 1;
    return a->seq < b->seq ? -1 : a->seq > b->seq;
}

typedef struct { ObjcLineSpan *v; size_t n, cap; } Spans;
static int add_span(Spans *s, uint64_t lo, uint64_t hi, size_t unit) {
    if (s->n == s->cap) {
        ObjcLineSpan *g = realloc(s->v, (s->cap = s->cap ? s->cap * 2 : 64) * sizeof *g);
        if (!g) return -1;
        s->v = g;
    }
    s->v[s->n].lo = lo; s->v[s->n].hi = hi; s->v[s->n].unit = unit;
    s->n++;
    return 0;
}

/* u's rows, in emission order, sorted, without those that cover no address: at their sequence's end, or in an empty
 * one. Each sequence is a span. 0; -1 where a sequence goes back or doesn't end; -2 when out of memory. */
static int place_rows(ObjcDsymUnit *u, size_t unit, Spans *spans) {
    ObjcDwarfRow *w = u->rows;
    size_t i, j, k, n = 0;
    Placed *v;
    if (!u->nrows) return 0;
    for (i = 0; i < u->nrows; i++)
        if (!w[i].end && (i + 1 == u->nrows || w[i + 1].addr < w[i].addr)) return -1;
    if (!(v = malloc(u->nrows * sizeof *v))) return -2;
    for (i = 0; i < u->nrows; i = j + 1) {
        for (j = i; !w[j].end; j++) {}
        if (w[i].addr == w[j].addr) continue;
        if (add_span(spans, w[i].addr, w[j].addr, unit)) { free(v); return -2; }
        for (k = i; k <= j; k++) if (w[k].end || w[k].addr < w[j].addr) { v[n].w = w[k]; v[n].seq = n; n++; }
    }
    if (n) qsort(v, n, sizeof *v, cmp_placed);
    for (i = 0; i < n; i++) w[i] = v[i].w;
    u->nrows = n;
    free(v);
    return 0;
}

static int read_unit(const uint8_t *table, size_t n, ObjcBytes line_str, ObjcDsymUnit *u, size_t unit, Spans *spans) {
    ObjcBytes t;
    Files f = {0};
    char why[256];
    int rc;
    t.p = table; t.n = n;
    rc = read_lines(table, n, line_str.p, line_str.n, linked_address, &t, &u->rows, &u->nrows, &f, why, sizeof why);
    if (!rc) rc = place_rows(u, unit, spans);
    u->line_version = (uint16_t)f.version;
    if (!rc) {
        u->nfiles = distinct(&f);
        if (f.first) { u->has_md5 = 1; memcpy(u->md5, f.first, 16); }
    } else {
        free(u->rows); u->rows = NULL; u->nrows = 0;
    }
    free(f.md5);
    return rc == -2 ? -1 : 0;
}

typedef struct { uint64_t off, end; size_t unit; int shared; } Extent;
static int cmp_extent(const void *x, const void *y) {
    const Extent *a = x, *b = y;
    if (a->off != b->off) return a->off < b->off ? -1 : 1;
    return a->unit < b->unit ? -1 : a->unit > b->unit;
}

typedef struct { uint64_t at; size_t unit; int add; } Edge;
static int cmp_edge(const void *x, const void *y) {
    const Edge *a = x, *b = y;
    return a->at < b->at ? -1 : a->at > b->at;
}

/* The address line cut at every span's ends: each piece's one unit, or SIZE_MAX where spans overlap. */
static int index_spans(const Spans *in, Spans *out) {
    size_t i, on = 0, sum = 0;
    Edge *e;
    if (!in->n) return 0;
    if (!(e = malloc(2 * in->n * sizeof *e))) return -1;
    for (i = 0; i < in->n; i++) {
        e[2 * i].at = in->v[i].lo; e[2 * i].unit = in->v[i].unit; e[2 * i].add = 1;
        e[2 * i + 1].at = in->v[i].hi; e[2 * i + 1].unit = in->v[i].unit; e[2 * i + 1].add = 0;
    }
    qsort(e, 2 * in->n, sizeof *e, cmp_edge);
    for (i = 0; i < 2 * in->n; i++) {
        /* sum is the units covering this address added up, so the one unit where it is one */
        if (e[i].add) { on++; sum += e[i].unit; } else { on--; sum -= e[i].unit; }
        if (on && i + 1 < 2 * in->n && e[i + 1].at != e[i].at && add_span(out, e[i].at, e[i + 1].at, on == 1 ? sum : SIZE_MAX)) {
            free(e);
            return -1;
        }
    }
    free(e);
    return 0;
}

int objc_dwarf_unit_lines(const ObjcDwarfSections *s, ObjcDsymUnit *units, size_t nunits, ObjcLineSpan **spans, size_t *nspans) {
    const ObjcBytes *line = &s->line;
    ObjcBytes line_str = s->line_str;
    Extent *x = NULL;
    Spans raw = {0}, out = {0};
    size_t i, n = 0, last = 0;
    int rc = -1;
    *spans = NULL; *nspans = 0;
    if (nunits && !(x = malloc(nunits * sizeof *x))) return -1;
    while (line_str.n && line_str.p[line_str.n - 1]) line_str.n--;   /* a string there has no end; none is looked for again */
    for (i = 0; i < nunits; i++) {
        uint64_t off = units[i].table;
        Rd r;
        if (off >= line->n) continue;
        r.p = line->p + off; r.end = line->p + line->n; r.bad = 0;
        x[n].end = rd_n(&r, 4);
        if (r.bad || x[n].end > (uint64_t)(r.end - r.p)) continue;
        x[n].end += off + 4; x[n].off = off; x[n].unit = i; x[n].shared = 0;
        n++;
    }
    if (n) qsort(x, n, sizeof *x, cmp_extent);
    /* Tables that overlap are read for none of their units, so that no byte is read twice. */
    for (i = 1; i < n; i++) {
        if (x[i].off < x[last].end) x[i].shared = x[last].shared = 1;
        if (x[i].end > x[last].end) last = i;
    }
    for (i = 0; i < n; i++)
        if (!x[i].shared && read_unit(line->p + x[i].off, (size_t)(x[i].end - x[i].off), line_str, &units[x[i].unit], x[i].unit, &raw)) goto out;
    if (index_spans(&raw, &out)) { free(out.v); goto out; }
    *spans = out.v; *nspans = out.n;
    rc = 0;
out:
    free(x); free(raw.v);
    return rc;
}
