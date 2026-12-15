#ifndef DRYDOCK_RESPELL_H
#define DRYDOCK_RESPELL_H
/*
 * mrs_ -- library-ordinal opcodes set to a new ordinal, at whatever width it
 * takes. SET_DYLIB_ORDINAL_IMM holds 1..15; 16 and above take
 * SET_DYLIB_ORDINAL_ULEB, which is longer, so an opcode that cannot keep its
 * width changes the stream's length.
 *
 *   - An opcode whose new ordinal fits its own width is rewritten in place.
 *   - Otherwise the stream is rebuilt around it in the shortest form, and
 *     placed where it was when it fits there, else at the end of __LINKEDIT,
 *     which grows to cover it (src/binddata.h's mbd_place).
 *   - The lazy stream is the one whose positions are addressed from outside:
 *     each x86_64 stub-helper entry pushes its lazy program's offset. Every
 *     program a change moves has its entry re-pointed, found through the
 *     slot its program binds, whose initial value is that entry's address;
 *     an entry that does not push the program's old offset, and a lazy
 *     stream that would move in an image that is not x86_64, are refused.
 *
 * Before it hands the image back it walks the stream again and requires every
 * bind to be what it was, with the ordinals the opcodes now set, each lazy
 * program where the edits put it, and the other two streams unchanged. For
 * each program that moved it follows the slot its bind names afresh, and
 * requires the entry there to push the offset at which that walk found the
 * program. Any difference refuses.
 */
#include <stddef.h>
#include <stdint.h>

#include "ordinals.h"

typedef struct {
    uint32_t off_before, off_after, size_before, size_after;
    uint64_t linkedit_before, linkedit_after;
    long     widened;     /* opcodes that changed width */
    long     repointed;   /* stub-helper entries re-pointed */
} mrs_report;

/* Sets each of `ops` (stream-relative, as mo_respell describes) in stream
 * `which` (MBD_BIND, MBD_WEAK or MBD_LAZY, src/binddata.h). 0 with *rep
 * filled, or MR_REFUSED / MR_FAIL with the reason on stderr prefixed by
 * `what` and the image as it was. *pbuf is malloc'd and may be replaced. */
int mrs_respell(const char *what, uint8_t **pbuf, size_t *psize, int which,
                const mo_respell *ops, size_t n, mrs_report *rep);

#endif
