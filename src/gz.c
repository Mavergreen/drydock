#include "gz.h"
#include "puff.h"
#include <stdlib.h>

#define FHCRC    0x02
#define FEXTRA   0x04
#define FNAME    0x08
#define FCOMMENT 0x10
#define FRESERVED 0xe0

/* Deflate cannot give more than 1032 bytes for one input byte; the slack covers the block headers. */
#define MAX_RATIO 1100u
#define RATIO_SLACK 64u

uint32_t mgz_crc32(uint32_t crc, const uint8_t *p, size_t n) {
    static uint32_t table[256];
    static int made;
    size_t i;
    if (!made) {
        uint32_t k, j;
        for (k = 0; k < 256; k++) {
            uint32_t c = k;
            for (j = 0; j < 8; j++) c = (c & 1) ? 0xedb88320u ^ (c >> 1) : c >> 1;
            table[k] = c;
        }
        made = 1;
    }
    crc = ~crc;
    for (i = 0; i < n; i++) crc = table[(crc ^ p[i]) & 0xff] ^ (crc >> 8);
    return ~crc;
}

static uint32_t le32(const uint8_t *p) {
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

/* Skips a NUL-terminated field starting at *pos. */
static int skip_z(const uint8_t *in, size_t n, size_t *pos) {
    while (*pos < n) if (in[(*pos)++] == 0) return MGZ_OK;
    return MGZ_ETRUNCATED;
}

int mgz_gunzip(const uint8_t *in, size_t n, uint8_t **out, size_t *outn) {
    size_t pos = 10, bodylen;
    uint32_t isize;
    uint8_t flags;
    unsigned long dlen, slen;
    uint8_t *buf;
    int rc;

    if (n >= 1 && in[0] != 0x1f) return MGZ_EMALFORMED;
    if (n >= 2 && in[1] != 0x8b) return MGZ_EMALFORMED;
    if (n >= 3 && in[2] != 8) return MGZ_EMALFORMED;
    if (n < 10) return MGZ_ETRUNCATED;
    flags = in[3];
    if (flags & FRESERVED) return MGZ_EMALFORMED;
    if (flags & FEXTRA) {
        size_t xlen;
        if (n - pos < 2) return MGZ_ETRUNCATED;
        xlen = (size_t)in[pos] | (size_t)in[pos + 1] << 8;
        pos += 2;
        if (n - pos < xlen) return MGZ_ETRUNCATED;
        pos += xlen;
    }
    if (flags & FNAME) { rc = skip_z(in, n, &pos); if (rc) return rc; }
    if (flags & FCOMMENT) { rc = skip_z(in, n, &pos); if (rc) return rc; }
    if (flags & FHCRC) {
        if (n - pos < 2) return MGZ_ETRUNCATED;
        if ((mgz_crc32(0, in, pos) & 0xffff) != ((uint32_t)in[pos] | (uint32_t)in[pos + 1] << 8))
            return MGZ_EMALFORMED;
        pos += 2;
    }
    if (n - pos < 8) return MGZ_ETRUNCATED;

    /* The trailer is the last 8 bytes; puff must end exactly where it starts. */
    bodylen = n - pos - 8;
    isize = le32(in + n - 4);
    if ((uint64_t)isize > (uint64_t)bodylen * MAX_RATIO + RATIO_SLACK) return MGZ_EMALFORMED;
    buf = malloc(isize ? isize : 1);
    if (!buf) return MGZ_ENOMEM;
    dlen = isize;
    slen = (unsigned long)bodylen;
    rc = puff(buf, &dlen, in + pos, &slen);
    if (rc == 2) { free(buf); return MGZ_ETRUNCATED; }
    if (rc != 0 || dlen != isize || slen != bodylen
        || mgz_crc32(0, buf, isize) != le32(in + n - 8)) {
        free(buf);
        return MGZ_EMALFORMED;
    }
    *out = buf;
    *outn = isize;
    return MGZ_OK;
}
