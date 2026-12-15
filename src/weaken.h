#ifndef DRYDOCK_WEAKEN_H
#define DRYDOCK_WEAKEN_H
/*
 * mwk_ -- `import weaken SYMBOL LIB`: one import made optional on 10.9.
 *
 *   - Every BIND-stream entry of SYMBOL whose ordinal names LIB gets
 *     BIND_SYMBOL_FLAGS_WEAK_IMPORT.
 *   - Every LAZY entry of SYMBOL from LIB gets BIND_SYMBOL_FLAGS_WEAK_IMPORT
 *     on its SET_SYMBOL_TRAILING_FLAGS_IMM, the one byte changed in the lazy
 *     stream: dyld reads it when it binds lazy pointers up front, for
 *     dlopen(RTLD_NOW) and DYLD_BIND_AT_LAUNCH. A symbol opcode that also
 *     serves a bind that stays is refused.
 *   - Each is also copied into the bind stream as a weak bind of the same
 *     slot, so dyld binds it at launch: 10.9's lazy binder, run when a stub is
 *     first called, ignores the weak flag.
 *   - Undefined symbol-table entries of SYMBOL from LIB gain N_WEAK_REF.
 *   - The WEAK-bind stream names no library; its entries of SYMBOL are counted.
 *
 * The bind stream is decoded, edited as a list, re-encoded and placed by
 * src/binddata.h, in place when it fits and at the end of __LINKEDIT when it
 * does not. Before it hands the image back it decodes the stream again and
 * requires the list it meant, the lazy stream changed only by those flags, and
 * the weak-bind stream unchanged.
 *
 * mwk_flatten -- `import flatten SYMBOL LIB`: one import any loaded image can
 * supply, by flat lookup.
 *
 *   - Every BIND-stream entry of SYMBOL from LIB gets ordinal MO_ORD_FLAT,
 *     re-encoded and placed as above.
 *   - Every LAZY entry of SYMBOL from LIB has its ordinal opcode rewritten in
 *     place, as import redirect does (src/redirect.h): it must be one byte,
 *     to hold SET_DYLIB_SPECIAL_IMM flat, and serve no other symbol.
 *   - Undefined symbol-table entries of SYMBOL from LIB get library ordinal
 *     DYNAMIC_LOOKUP_ORDINAL.
 *
 * A slice that does not load LIB matches nothing, for either statement.
 */
#include <stddef.h>
#include <stdint.h>

typedef struct { int lib; long bind, lazy_moved, lazy_flagged, lazy_flat, nlist, weak;
                 uint32_t bind_before, bind_after; uint64_t linkedit_before, linkedit_after; } mwk_report;

/* As mrd_redirect (src/redirect.h): 0 with *rep filled -- nothing matched is
 * not a refusal -- or MR_REFUSED / MR_FAIL with the reason on stderr and the
 * image as it was. */
int mwk_weaken(uint8_t **pbuf, size_t *psize, const char *symbol, const char *lib, mwk_report *rep);
int mwk_flatten(uint8_t **pbuf, size_t *psize, const char *symbol, const char *lib, mwk_report *rep);

#endif
