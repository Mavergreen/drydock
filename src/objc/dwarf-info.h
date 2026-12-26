/* DWARF 2-5 .debug_info inline records and compile units (dwarf-info.c), the units' .debug_line rows (dwarf-line.c),
 * and the .dSYM that carries them (dsym.c). */
#ifndef DRYDOCK_OBJC_DWARF_INFO_H
#define DRYDOCK_OBJC_DWARF_INFO_H

#include <stddef.h>
#include <stdint.h>

typedef struct { const uint8_t *p; size_t n; } ObjcBytes;
typedef struct { ObjcBytes info, abbrev, str, str_offsets, addr, ranges, rnglists, line, line_str; } ObjcDwarfSections;

/* A DW_TAG_subprogram with code (parent UINT32_MAX) or a DW_TAG_inlined_subroutine. linkage is the
 * DW_AT_linkage_name reached directly or through abstract_origin/specification, verbatim, or NULL;
 * die is the DIE's .debug_info offset. */
typedef struct { char *linkage; uint32_t parent; uint64_t die; } ObjcInlineNode;
typedef struct { uint64_t lo, hi; uint32_t node; } ObjcInlineRange;   /* [lo, hi) */
/* segs, the index objc_inline_chain searches: disjoint [lo, hi) in address order, each with the deepest node holding
 * it, or UINT32_MAX where the ranges holding it do not nest as the DIE tree does. */
typedef struct {
    ObjcInlineNode *nodes; size_t nnodes; ObjcInlineRange *ranges; size_t nranges;
    ObjcInlineRange *segs; size_t nsegs;
} ObjcInlineMap;

/* 0, or -1 with why set and *m empty. */
int objc_dwarf_inline_map(const ObjcDwarfSections *s, ObjcInlineMap *m, char *why, size_t whysz);
/* The node chain holding addr, outermost first: its subprogram, then each inlined copy down to the deepest. Its
 * length, of which the outermost max are written; 0 when no subprogram holds addr; OBJC_INLINE_AMBIGUOUS, nothing
 * written, when the ranges holding addr do not nest as the DIE tree does (two subprograms, as identical-code folding
 * makes; a copy outside its parent; overlapping sibling copies). */
#define OBJC_INLINE_AMBIGUOUS ((size_t)-1)
size_t objc_inline_chain(const ObjcInlineMap *m, uint64_t addr, uint32_t *chain, size_t max);
void objc_inline_map_free(ObjcInlineMap *m);

/* One row of a line table. file is heap-owned by objc_dwarf_lines's caller, and NULL in an ObjcDsymUnit's rows. */
typedef struct { uint64_t addr; char *file; uint32_t line, col; int end; } ObjcDwarfRow;

/* A DW_TAG_compile_unit. Its strings point into the .debug_info or .debug_str it was read from. A line table that is
 * absent, malformed or shared with another unit gives no files and no rows. */
typedef struct {
    char *name;                 /* DW_AT_name, for messages only, or NULL */
    char *flags;                /* DW_AT_APPLE_flags, or NULL */
    uint64_t lo, hi;            /* its .debug_info offsets, [lo, hi): an ObjcInlineNode whose die is in them is its own */
    uint64_t table;             /* DW_AT_stmt_list, or UINT64_MAX */
    uint32_t language;          /* DW_AT_language, or 0 */
    uint16_t line_version;      /* the line table's, or 0 */
    size_t nfiles;              /* files in its line table, the DWARF 5 file 0 included, distinct by MD5; each one with no
                                 * MD5 counts as one more */
    int has_md5; uint8_t md5[16];   /* the first file's */
    ObjcDwarfRow *rows; size_t nrows;   /* linked addresses, sorted, an end_sequence before the others at its address and
                                         * those in emission order; without the rows that cover no address */
} ObjcDsymUnit;
/* [lo, hi) that one sequence of units[unit]'s rows covers, or more than one sequence where unit is SIZE_MAX. */
typedef struct { uint64_t lo, hi; size_t unit; } ObjcLineSpan;
/* The inline map, and with units s's compile units but for what their line tables give. 0, or -1 with why set and both empty. */
int objc_dwarf_units(const ObjcDwarfSections *s, ObjcInlineMap *m, ObjcDsymUnit **units, size_t *nunits, char *why, size_t whysz);
/* Fills each unit from its line table; spans, disjoint and in order, index the rows. 0, or -1 when out of memory. */
int objc_dwarf_unit_lines(const ObjcDwarfSections *s, ObjcDsymUnit *units, size_t nunits, ObjcLineSpan **spans, size_t *nspans);

typedef struct {
    char arch[16]; uint8_t uuid[16]; ObjcInlineMap map;
    /* The rest only when units were asked for. functions: every defined, non-stab symbol in a section of code, its
     * address, sorted, duplicates kept. */
    ObjcDsymUnit *units; size_t nunits;
    ObjcLineSpan *spans; size_t nspans;
    uint64_t *functions; size_t nfunctions;
    /* Whether the symbol table holds any defined, non-stab symbol that is local. 0: folding can't be ruled out, as a
     * linker's -x drops a static function folded into a global one. A strip of chosen locals only is not detected. */
    int has_locals;
} ObjcDsymSlice;
typedef struct { ObjcDsymSlice *slices; size_t nslices; char sha256[65]; uint8_t *buf; } ObjcDsym;
/* A .dSYM bundle directory or its Contents/Resources/DWARF Mach-O, thin or fat: each 64-bit slice's
 * arch, LC_UUID and inline map, and the DWARF file's SHA-256; with units, its compile units and functions too, whose
 * strings live in buf. 0, or -1 with why set. */
int objc_dsym_open(const char *path, ObjcDsym *d, int units, char *why, size_t whysz);
/* The map, units and spans of one slice's sections, which must outlive it. 0, or -1 with why set. */
int objc_dsym_units(const ObjcDwarfSections *s, ObjcDsymSlice *out, char *why, size_t whysz);
/* The unit and row governing va: 1; 0 for none; -1 when rows of two units, or of two sequences of one, cover it, or
 * may. *unit and *row are NULL but for 1. A unit whose line table gave no rows makes no address ambiguous: check that
 * the inline map's node for va is in the same unit. */
int objc_dsym_line(const ObjcDsymSlice *s, uint64_t va, const ObjcDsymUnit **unit, const ObjcDwarfRow **row);
void objc_dsym_slice_free(ObjcDsymSlice *s);
void objc_dsym_free(ObjcDsym *d);

#endif
