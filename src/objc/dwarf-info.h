/* DWARF 2-5 .debug_info inline records (dwarf-info.c), and the .dSYM that carries them (dsym.c). */
#ifndef DRYDOCK_OBJC_DWARF_INFO_H
#define DRYDOCK_OBJC_DWARF_INFO_H

#include <stddef.h>
#include <stdint.h>

typedef struct { const uint8_t *p; size_t n; } ObjcBytes;
typedef struct { ObjcBytes info, abbrev, str, str_offsets, addr, ranges, rnglists; } ObjcDwarfSections;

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

typedef struct { char arch[16]; uint8_t uuid[16]; ObjcInlineMap map; } ObjcDsymSlice;
typedef struct { ObjcDsymSlice *slices; size_t nslices; char sha256[65]; } ObjcDsym;
/* A .dSYM bundle directory or its Contents/Resources/DWARF Mach-O, thin or fat: each 64-bit slice's
 * arch, LC_UUID and inline map, and the DWARF file's SHA-256. 0, or -1 with why set. */
int objc_dsym_open(const char *path, ObjcDsym *d, char *why, size_t whysz);
void objc_dsym_free(ObjcDsym *d);

#endif
