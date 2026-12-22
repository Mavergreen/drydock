/* vnodeop_wrap.h -- point a kext's vnode-op entries for one op at stubs that hand the original to a wrapper. */

#ifndef DRYDOCK_VNODEOP_WRAP_H
#define DRYDOCK_VNODEOP_WRAP_H

#include <stdint.h>
#include <stddef.h>

enum { MVW_OK = 0, MVW_UNMATCHED, MVW_NOT_X86_64_KEXT, MVW_NOT_UNDEFINED, MVW_BAD_ENTRY, MVW_BAD_IMPL,
       MVW_NO_ROOM, MVW_PAD_NOT_ZERO, MVW_TOO_MANY_SECTS, MVW_SYMBOL_DEFINED, MVW_ALREADY_WRAPPED,
       MVW_DYSYMTAB_SHAPE, MVW_LINKEDIT_SHAPE, MVW_VERIFY, MVW_MALFORMED };
#define MVW_NOMEM (-1)

typedef struct { unsigned entries, stubs, sym_index; int sym_added; uint64_t section_addr; } mvw_report;

/* *buf: one thin x86_64 MH_KEXT_BUNDLE, malloc'd. Every vnode-op entry for the descriptor `op` gets, in
 * place of its implementation, a stub in __TEXT,__drydock_wrap: `lea original(%rip),%rsi; jmp symbol`.
 * *buf may be reallocated and *size grows; on any nonzero return both are unchanged. */
int mvw_wrap(uint8_t **buf, size_t *size, const char *op, const char *symbol, mvw_report *r);

/* MVW_OK if `after` is exactly what wrapping `before` must produce; MVW_VERIFY (or the refusal for
 * `before`) otherwise. mvw_wrap runs it on its own result. */
int mvw_check(const uint8_t *before, size_t bsize, const uint8_t *after, size_t asize,
              const char *op, const char *symbol);

/* One line, saying OP and SYMBOL where names go, as mvn_reason does. */
const char *mvw_reason(int rc);

#endif
