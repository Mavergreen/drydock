/* DWARF 2-5 .debug_line: every row of a section's line programs (report.h's objc_dwarf_lines). */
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
static void strs_free(Strs *s) { size_t i; for (i = 0; i < s->n; i++) free(s->v[i]); free(s->v); memset(s, 0, sizeof *s); }
static char *dup_join(const char *dir, const char *name) {
    size_t a = dir ? strlen(dir) : 0, b = strlen(name);
    char *r = malloc(a + b + 2);
    if (!r) return NULL;
    if (name[0] == '/' || !a) memcpy(r, name, b + 1);
    else { memcpy(r, dir, a); r[a] = '/'; memcpy(r + a + 1, name, b + 1); }
    return r;
}

/* One DWARF 5 entry-format list: path and directory index only (timestamps, sizes, MD5 skipped). */
static int v5_entries(Rd *r, const uint8_t *ls, size_t lsz, const Strs *dirs, Strs *out, int is_dir, char *why, size_t whysz) {
    uint64_t fmt[16][2], count, i;
    unsigned nfmt = (unsigned)rd_n(r, 1), k;
    if (nfmt > 16) { snprintf(why, whysz, "a DWARF 5 entry format with %u fields", nfmt); return -1; }
    for (k = 0; k < nfmt; k++) { fmt[k][0] = rd_uleb(r); fmt[k][1] = rd_uleb(r); }
    count = rd_uleb(r);
    if (r->bad || count > 100000) { snprintf(why, whysz, "truncated DWARF 5 entry formats"); return -1; }
    for (i = 0; i < count; i++) {
        const char *path = NULL;
        uint64_t dir = 0;
        for (k = 0; k < nfmt; k++) {
            uint64_t ct = fmt[k][0], form = fmt[k][1], v = 0;
            const char *s = NULL;
            switch (form) {
            case 0x08: s = rd_str(r); break;                                  /* DW_FORM_string */
            case 0x1f: v = rd_n(r, 4);                                        /* DW_FORM_line_strp */
                if (!ls || v >= lsz || !memchr(ls + v, 0, lsz - v)) { snprintf(why, whysz, "a line_strp outside __debug_line_str"); return -1; }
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
        if (is_dir) { if (strs_add(out, strdup(path))) return -1; }
        else {
            if (dir >= dirs->n) { snprintf(why, whysz, "a file entry naming directory %llu of %zu", (unsigned long long)dir, dirs->n); return -1; }
            if (strs_add(out, dup_join(dirs->v[dir], path))) return -1;
        }
    }
    return 0;
}

static int add_row_(ObjcDwarfRow **rows, size_t *n, size_t *cap, uint64_t addr, const Strs *files, uint64_t file, int v5,
                    uint64_t line, uint64_t col, int end, char *why, size_t whysz) {
    ObjcDwarfRow *g;
    uint64_t fi = v5 ? file : file - 1;
    if ((!v5 && !file) || fi >= files->n) { snprintf(why, whysz, "a row naming file %llu of %zu", (unsigned long long)file, files->n); return -1; }
    if (*n == *cap) {
        if (!(g = realloc(*rows, (*cap = *cap ? *cap * 2 : 256) * sizeof *g))) return -1;
        *rows = g;
    }
    g = &(*rows)[(*n)++];
    g->addr = addr; g->line = (uint32_t)line; g->col = (uint32_t)col; g->end = end;
    if (!(g->file = strdup(files->v[fi]))) { (*n)--; return -1; }
    return 0;
}

int objc_dwarf_lines(const uint8_t *sect, size_t size, const uint8_t *line_str, size_t line_str_size,
                     int (*reloc)(void *ctx, uint64_t off, uint64_t *addr), void *ctx,
                     ObjcDwarfRow **rows, size_t *nrows, char *why, size_t whysz) {
    size_t off = 0, cap = 0;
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
            while ((s = rd_str(&r)) && *s) if (strs_add(&dirs, strdup(s))) goto oom;
            while ((s = rd_str(&r)) && *s) {
                uint64_t d = rd_uleb(&r);
                rd_uleb(&r); rd_uleb(&r);
                if (d > dirs.n) { snprintf(why, whysz, "a file entry naming directory %llu", (unsigned long long)d); goto refuse; }
                if (strs_add(&files, dup_join(d ? dirs.v[d - 1] : NULL, s))) goto oom;
            }
            if (r.bad) { snprintf(why, whysz, "a truncated file table"); goto refuse; }
        } else if (v5_entries(&r, line_str, line_str_size, NULL, &dirs, 1, why, whysz) ||
                   v5_entries(&r, line_str, line_str_size, &dirs, &files, 0, why, whysz))
            goto refuse;
        file = version == 5 ? 0 : 1;
        while (prog.p < prog.end && !prog.bad) {
            unsigned op = (unsigned)rd_n(&prog, 1);
            if (op >= opcode_base) {
                unsigned adj = op - opcode_base;
                addr += (uint64_t)(adj / line_range) * min_inst;
                line = (uint64_t)((int64_t)line + line_base + (int)(adj % line_range));
                if (!have_addr) { snprintf(why, whysz, "a row before any DW_LNE_set_address"); goto refuse; }
                if (add_row_(rows, nrows, &cap, addr, &files, file, version == 5, line, col, 0, why, whysz)) goto refuse;
                continue;
            }
            switch (op) {
            case 0: {
                uint64_t n = rd_uleb(&prog);
                const uint8_t *next = prog.p + n;
                unsigned sub;
                if (prog.bad || !n || n > (uint64_t)(prog.end - prog.p)) { snprintf(why, whysz, "a truncated extended opcode"); goto refuse; }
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
                    if (!s || d > dirs.n || strs_add(&files, dup_join(d ? dirs.v[d - 1] : NULL, s))) { snprintf(why, whysz, "a bad DW_LNE_define_file"); goto refuse; }
                }
                prog.p = next;
                break;
            }
            case 1:
                if (!have_addr) { snprintf(why, whysz, "a row before any DW_LNE_set_address"); goto refuse; }
                if (add_row_(rows, nrows, &cap, addr, &files, file, version == 5, line, col, 0, why, whysz)) goto refuse;
                break;
            case 2: addr += rd_uleb(&prog) * min_inst; break;
            case 3: line = (uint64_t)((int64_t)line + rd_sleb(&prog)); break;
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
        strs_free(&dirs); strs_free(&files);
        continue;
    oom:
        snprintf(why, whysz, "out of memory");
    refuse:
        strs_free(&dirs); strs_free(&files);
        { size_t i; for (i = 0; i < *nrows; i++) free((*rows)[i].file); }
        free(*rows); *rows = NULL; *nrows = 0;
        return -1;
    }
    return 0;
}
