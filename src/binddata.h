/* binddata.h -- bind and weak-bind streams as lists of entries: decode (on
 * mo_bind_observe_symbols, so there is one opcode decoder), re-encode in
 * ld64's opcode order, compare. */

#ifndef DRYDOCK_BINDDATA_H
#define DRYDOCK_BINDDATA_H

#include <stdint.h>
#include <stddef.h>

enum { MBD_BIND, MBD_WEAK, MBD_LAZY };

typedef struct {
    const char *symbol;  /* into the decoded stream, or caller-owned for an added entry */
    uint8_t  flags;      /* BIND_SYMBOL_FLAGS_* */
    int      ordinal;    /* as mo_bind_state; 0 in the weak stream, which names no library */
    int      type, seg;  /* seg == MBD_NO_ADDRESS: an announcement, which binds nothing */
    uint64_t offset;     /* within seg; one entry per slot (ULEB_TIMES expands) */
    int64_t  addend;
    uint32_t program;    /* MBD_LAZY: offset of the entry's program from the stream start */
} mbd_entry;
#define MBD_NO_ADDRESS (-1)

typedef struct { mbd_entry *v; size_t n, cap; } mbd_list;

/* 0, MR_REFUSED or MR_FAIL. `out` starts empty ({0}); free it with mbd_free. */
int  mbd_decode(const uint8_t *s, uint32_t size, int which, mbd_list *out);
/* MBD_BIND or MBD_WEAK only; *out is malloc'd. 0, MR_REFUSED or MR_FAIL. */
int  mbd_encode(const mbd_list *in, int which, uint8_t **out, uint32_t *len);
/* 1 when equal entry by entry; else 0, with *first_diff (if non-NULL) the
 * first differing index (the shorter length when one is a prefix). */
int  mbd_same(const mbd_list *a, const mbd_list *b, size_t *first_diff);
int  mbd_insert(mbd_list *l, size_t at, const mbd_entry *e);  /* 0 or MR_FAIL */
void mbd_free(mbd_list *l);

typedef struct { uint32_t off_before, off_after, size_before, size_after;
                 uint64_t linkedit_before, linkedit_after; } mbd_placed;
/* Writes stream `s` (`len` bytes, the first `live` of them before its DONE
 * and padding) as the image's MBD_BIND or MBD_WEAK stream: in place, zeroing
 * the rest, when `len` fits the old slot; else `live` bytes and a DONE when
 * those fit; else appended at the image's 8-aligned end, padded to 8, with
 * __LINKEDIT grown over it. A stream of size 0 is always appended. *pbuf is
 * malloc'd and may be reallocated. Refusals print to stderr prefixed by
 * `what` and leave the image as it was. `rep` may be NULL. 0, MR_REFUSED or
 * MR_FAIL. */
int  mbd_place(const char *what, uint8_t **pbuf, size_t *psize, int which, const uint8_t *s,
               uint32_t len, uint32_t live, mbd_placed *rep);
/* mbd_place for the lazy stream, which mbd_place refuses: moving a lazy
 * program breaks the stub-helper entry that names it, so only src/respell.c,
 * which re-points them, calls this. */
int  mbd_place_lazy(const char *what, uint8_t **pbuf, size_t *psize, const uint8_t *s,
                    uint32_t len, uint32_t live, mbd_placed *rep);

#endif /* DRYDOCK_BINDDATA_H */
