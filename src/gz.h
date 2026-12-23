#ifndef DRYDOCK_GZ_H
#define DRYDOCK_GZ_H
/*
 * mgz_ -- one gzip member (RFC 1952), inflated with the vendored puff and
 * checked against its trailer's CRC-32 and ISIZE.
 */
#include <stddef.h>
#include <stdint.h>

#define MGZ_OK         0
#define MGZ_EMALFORMED (-1)   /* not a gzip member, or its trailer disagrees */
#define MGZ_ETRUNCATED (-2)   /* ends before the member does */
#define MGZ_ENOMEM     (-3)

/* zlib's crc32(): mgz_crc32(mgz_crc32(0, a, na), b, nb) is the CRC of a then b. */
uint32_t mgz_crc32(uint32_t crc, const uint8_t *p, size_t n);

/* Inflates the one gzip member that is all of in[0..n). On success *out is a
 * malloc'd buffer (never NULL) of *outn bytes. Bytes after the member are an
 * error, as is a member that would inflate past what its compressed size can
 * give. Never reads outside in[0..n). */
int mgz_gunzip(const uint8_t *in, size_t n, uint8_t **out, size_t *outn);

#endif /* DRYDOCK_GZ_H */
