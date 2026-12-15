#ifndef DRYDOCK_REDIRECT_H
#define DRYDOCK_REDIRECT_H
/*
 * mrd_ -- `import redirect SYMBOL FROM-LIB TO-LIB`: every bind of SYMBOL that
 * names FROM-LIB, in the bind and lazy-bind streams and the symbol table, is
 * made to name TO-LIB instead. Nothing else changes. The design is
 * Wowfunhappy's bake-mavericks-shim.py; compat/README.md
 * "bake-mavericks-shim" has the wrapper's side.
 *
 * One 64-bit slice at a time, in memory, like the other cores src/edit.c
 * lowers statements to.
 *
 *   - The LAZY stream has each redirected bind's ordinal opcode set by
 *     src/respell.h: in place when TO-LIB's ordinal fits its width, else a
 *     byte or more longer, with every lazy program after it moved and its
 *     stub-helper entry re-pointed. A redirect whose opcode also serves a
 *     bind that stays is refused.
 *   - The BIND stream is rewritten opcode for opcode: an ordinal opcode that
 *     serves only redirected binds is replaced, and a redirected bind that
 *     shares one gets its own ordinal before it and the old one restored after.
 *     It stays in place when that fits; when it does not, it moves to the end
 *     of __LINKEDIT, which grows to cover it -- the same room
 *     `fixups set classic` appends into.
 *   - The WEAK-bind stream is left alone: it names no library. A weak bind of
 *     SYMBOL is counted and reported.
 *
 * Before it hands the image back it walks both streams again and requires
 * every redirected bind to name TO-LIB and every other bind to be what it was;
 * any difference refuses.
 */
#include <stddef.h>
#include <stdint.h>
#include <mach-o/loader.h>
#include <mach-o/nlist.h>

#include "ordinals.h"
#include "respell.h"

typedef struct {
    int      from, to;
    long     bind, lazy, nlist, weak;
    uint32_t bind_before, bind_after, bind_off_before, bind_off_after;
    uint64_t linkedit_before, linkedit_after;
    mrs_report lazy_respelled;   /* the lazy stream's ordinal opcodes */
} mrd_report;

/* Returns 0 with *rep filled -- rep->bind + rep->lazy == 0 when nothing in
 * this slice matched, which is not a refusal -- or MR_REFUSED / MR_FAIL
 * (src/rewrite.h) with the reason on stderr. *pbuf and *psize name the image
 * afterwards either way; on a refusal it is the image as it was. */
int mrd_redirect(uint8_t **pbuf, size_t *psize, const char *symbol,
                 const char *from, const char *to, mrd_report *rep);

/* What `import weaken` (src/weaken.c) shares. mrd_lc is an mi_each_lc
 * callback filling an mrd_slice that starts zeroed. */
typedef struct {
    const char *names[MO_MAX_DYLIBS + 1];
    int n, lazy_load, chained;
    struct dyld_info_command *di;
    struct symtab_command *st;
    struct segment_command_64 *linkedit;
} mrd_slice;
int mrd_lc(const struct load_command *lc, void *ctx);

/* SYMBOL, and the ordinals 1..n whose `from` byte is set. */
typedef struct {
    const char *symbol;
    const unsigned char *from;
    int n;
} mrd_sel;
/* Is `n` an undefined or prebound entry of the selection's symbol from one of
 * its ordinals? `buf` holds the string table `st` names. */
int mrd_nlist_selected(const uint8_t *buf, const struct symtab_command *st,
                       const struct nlist_64 *n, const mrd_sel *sel);

/* Every bind of one stream, as mo_bind_observe sees it. `who` prefixes an
 * out-of-memory line; free `v`. 0, MR_REFUSED or MR_FAIL. */
typedef struct { mo_bind_state *v; size_t n, cap; int oom; } mrd_events;
int mrd_walk(const char *who, const uint8_t *buf, uint32_t off, uint32_t size,
             const char *what, mrd_events *e);

/* Can every lazy bind of the selection have its own ordinal opcode rewritten
 * to name `to`? 0, or MR_REFUSED with the reason on stderr; `verb` and
 * `verbing` name the statement's action. An ordinal passes at any width:
 * redirect re-spells the stream through respell.h, which moves programs and
 * re-points their stub-helper entries when an opcode grows. MO_ORD_FLAT must
 * fit each opcode's own width, because flatten rewrites in place only:
 * mrd_lazy_patch, which flatten alone calls, writes them into `nb`, a copy of
 * `buf`, whose lazy stream is where the events found it. */
int mrd_lazy_patchable(const char *who, const char *verb, const char *verbing,
                       const mrd_events *lazy, const mrd_sel *sel, int to);
void mrd_lazy_patch(uint8_t *nb, const uint8_t *buf, const mrd_events *lazy,
                    const mrd_sel *sel, int to);

#endif
