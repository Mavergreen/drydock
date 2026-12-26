#ifndef DRYDOCK_LINUX_COMMONCRYPTO_COMMONDIGEST_H
#define DRYDOCK_LINUX_COMMONCRYPTO_COMMONDIGEST_H
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#define CC_SHA256_DIGEST_LENGTH 32
typedef uint32_t CC_LONG;

static inline uint32_t drydock_sha256_ror(uint32_t x, int n) { return (x >> n) | (x << (32 - n)); }

static inline void drydock_sha256_block(uint32_t h[8], const unsigned char *p) {
    static const uint32_t k[64] = {
        0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5,
        0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174,
        0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
        0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967,
        0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
        0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
        0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3,
        0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2,
    };
    uint32_t w[64], a, b, c, d, e, f, g, hh, t1, t2;
    int i;
    for (i = 0; i < 16; i++)
        w[i] = (uint32_t)p[4 * i] << 24 | (uint32_t)p[4 * i + 1] << 16 | (uint32_t)p[4 * i + 2] << 8 | p[4 * i + 3];
    for (i = 16; i < 64; i++) {
        uint32_t s0 = drydock_sha256_ror(w[i - 15], 7) ^ drydock_sha256_ror(w[i - 15], 18) ^ (w[i - 15] >> 3);
        uint32_t s1 = drydock_sha256_ror(w[i - 2], 17) ^ drydock_sha256_ror(w[i - 2], 19) ^ (w[i - 2] >> 10);
        w[i] = w[i - 16] + s0 + w[i - 7] + s1;
    }
    a = h[0]; b = h[1]; c = h[2]; d = h[3]; e = h[4]; f = h[5]; g = h[6]; hh = h[7];
    for (i = 0; i < 64; i++) {
        t1 = hh + (drydock_sha256_ror(e, 6) ^ drydock_sha256_ror(e, 11) ^ drydock_sha256_ror(e, 25))
             + ((e & f) ^ (~e & g)) + k[i] + w[i];
        t2 = (drydock_sha256_ror(a, 2) ^ drydock_sha256_ror(a, 13) ^ drydock_sha256_ror(a, 22))
             + ((a & b) ^ (a & c) ^ (b & c));
        hh = g; g = f; f = e; e = d + t1; d = c; c = b; b = a; a = t1 + t2;
    }
    h[0] += a; h[1] += b; h[2] += c; h[3] += d; h[4] += e; h[5] += f; h[6] += g; h[7] += hh;
}

typedef struct {
    uint32_t h[8];
    uint64_t len;
    unsigned char buf[64];
    size_t used;
} CC_SHA256_CTX;

static inline int CC_SHA256_Init(CC_SHA256_CTX *c) {
    static const uint32_t iv[8] = { 0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a,
                                    0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19 };
    memcpy(c->h, iv, sizeof iv);
    c->len = 0;
    c->used = 0;
    return 1;
}

static inline int CC_SHA256_Update(CC_SHA256_CTX *c, const void *data, CC_LONG len) {
    const unsigned char *p = (const unsigned char *)data;
    size_t n = len;
    c->len += n;
    while (n > 0) {
        size_t take = 64 - c->used < n ? 64 - c->used : n;
        memcpy(c->buf + c->used, p, take);
        c->used += take; p += take; n -= take;
        if (c->used == 64) { drydock_sha256_block(c->h, c->buf); c->used = 0; }
    }
    return 1;
}

static inline int CC_SHA256_Final(unsigned char *md, CC_SHA256_CTX *c) {
    uint64_t bits = c->len * 8;
    size_t i;
    c->buf[c->used++] = 0x80;
    if (c->used > 56) {
        memset(c->buf + c->used, 0, 64 - c->used);
        drydock_sha256_block(c->h, c->buf);
        c->used = 0;
    }
    memset(c->buf + c->used, 0, 56 - c->used);
    for (i = 0; i < 8; i++) c->buf[63 - i] = (unsigned char)(bits >> (8 * i));
    drydock_sha256_block(c->h, c->buf);
    for (i = 0; i < 8; i++) {
        md[4 * i] = (unsigned char)(c->h[i] >> 24); md[4 * i + 1] = (unsigned char)(c->h[i] >> 16);
        md[4 * i + 2] = (unsigned char)(c->h[i] >> 8); md[4 * i + 3] = (unsigned char)c->h[i];
    }
    return 1;
}

static inline unsigned char *CC_SHA256(const void *data, CC_LONG len, unsigned char *md) {
    CC_SHA256_CTX c;
    CC_SHA256_Init(&c);
    CC_SHA256_Update(&c, data, len);
    CC_SHA256_Final(md, &c);
    return md;
}

#define CC_SHA1_DIGEST_LENGTH 20

static inline uint32_t drydock_sha1_rol(uint32_t x, int n) { return (x << n) | (x >> (32 - n)); }

static inline void drydock_sha1_block(uint32_t h[5], const unsigned char *p) {
    uint32_t w[80], a, b, c, d, e, f, k, t;
    int i;
    for (i = 0; i < 16; i++)
        w[i] = (uint32_t)p[4 * i] << 24 | (uint32_t)p[4 * i + 1] << 16 | (uint32_t)p[4 * i + 2] << 8 | p[4 * i + 3];
    for (i = 16; i < 80; i++)
        w[i] = drydock_sha1_rol(w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16], 1);
    a = h[0]; b = h[1]; c = h[2]; d = h[3]; e = h[4];
    for (i = 0; i < 80; i++) {
        if (i < 20)      { f = (b & c) | (~b & d);          k = 0x5a827999; }
        else if (i < 40) { f = b ^ c ^ d;                   k = 0x6ed9eba1; }
        else if (i < 60) { f = (b & c) | (b & d) | (c & d); k = 0x8f1bbcdc; }
        else             { f = b ^ c ^ d;                   k = 0xca62c1d6; }
        t = drydock_sha1_rol(a, 5) + f + e + k + w[i];
        e = d; d = c; c = drydock_sha1_rol(b, 30); b = a; a = t;
    }
    h[0] += a; h[1] += b; h[2] += c; h[3] += d; h[4] += e;
}

typedef struct {
    uint32_t h[5];
    uint64_t len;
    unsigned char buf[64];
    size_t used;
} CC_SHA1_CTX;

static inline int CC_SHA1_Init(CC_SHA1_CTX *c) {
    static const uint32_t iv[5] = { 0x67452301, 0xefcdab89, 0x98badcfe, 0x10325476, 0xc3d2e1f0 };
    memcpy(c->h, iv, sizeof iv);
    c->len = 0;
    c->used = 0;
    return 1;
}

static inline int CC_SHA1_Update(CC_SHA1_CTX *c, const void *data, CC_LONG len) {
    const unsigned char *p = (const unsigned char *)data;
    size_t n = len;
    c->len += n;
    while (n > 0) {
        size_t take = 64 - c->used < n ? 64 - c->used : n;
        memcpy(c->buf + c->used, p, take);
        c->used += take; p += take; n -= take;
        if (c->used == 64) { drydock_sha1_block(c->h, c->buf); c->used = 0; }
    }
    return 1;
}

static inline int CC_SHA1_Final(unsigned char *md, CC_SHA1_CTX *c) {
    uint64_t bits = c->len * 8;
    size_t i;
    c->buf[c->used++] = 0x80;
    if (c->used > 56) {
        memset(c->buf + c->used, 0, 64 - c->used);
        drydock_sha1_block(c->h, c->buf);
        c->used = 0;
    }
    memset(c->buf + c->used, 0, 56 - c->used);
    for (i = 0; i < 8; i++) c->buf[63 - i] = (unsigned char)(bits >> (8 * i));
    drydock_sha1_block(c->h, c->buf);
    for (i = 0; i < 5; i++) {
        md[4 * i] = (unsigned char)(c->h[i] >> 24); md[4 * i + 1] = (unsigned char)(c->h[i] >> 16);
        md[4 * i + 2] = (unsigned char)(c->h[i] >> 8); md[4 * i + 3] = (unsigned char)c->h[i];
    }
    return 1;
}

static inline unsigned char *CC_SHA1(const void *data, CC_LONG len, unsigned char *md) {
    CC_SHA1_CTX c;
    CC_SHA1_Init(&c);
    CC_SHA1_Update(&c, data, len);
    CC_SHA1_Final(md, &c);
    return md;
}
#endif
