/* A bounded little-endian reader for DWARF sections (dwarf-line.c's .debug_line, dwarf-info.c's .debug_info):
 * a read past `end` sets `bad` and yields 0. */
#ifndef DRYDOCK_OBJC_DWARF_RD_H
#define DRYDOCK_OBJC_DWARF_RD_H

#include <stdint.h>

typedef struct { const uint8_t *p, *end; int bad; } Rd;
static inline uint64_t rd_n(Rd *r, int n) {
    uint64_t v = 0;
    int i;
    if (r->bad || r->end - r->p < n) { r->bad = 1; return 0; }
    for (i = 0; i < n; i++) v |= (uint64_t)r->p[i] << (8 * i);
    r->p += n;
    return v;
}
static inline uint64_t rd_uleb(Rd *r) {
    uint64_t v = 0;
    int shift = 0;
    while (!r->bad) {
        uint8_t b;
        if (r->p >= r->end || shift > 63) { r->bad = 1; return 0; }
        b = *r->p++;
        v |= (uint64_t)(b & 0x7f) << shift;
        shift += 7;
        if (!(b & 0x80)) break;
    }
    return v;
}
static inline int64_t rd_sleb(Rd *r) {
    uint64_t v = 0;
    int shift = 0;
    uint8_t b = 0;
    while (!r->bad) {
        if (r->p >= r->end || shift > 63) { r->bad = 1; return 0; }
        b = *r->p++;
        v |= (uint64_t)(b & 0x7f) << shift;
        shift += 7;
        if (!(b & 0x80)) break;
    }
    if (shift < 64 && (b & 0x40)) v |= UINT64_MAX << shift;
    return (int64_t)v;
}

#endif
