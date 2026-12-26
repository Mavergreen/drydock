/* codesig.c -- the bytes of an ad hoc code signature; see codesig.h. Every multi-byte field is big-endian. */
#include "codesig.h"
#include <CommonCrypto/CommonDigest.h>
#include <string.h>

#define PAGE_LOG2 12
#define PAGE_BYTES       ((uint64_t)1 << PAGE_LOG2)
#define DIRECTORY_HEAD   48         /* a CodeDirectory of version 0x20100, magic and length included */
#define SPECIAL_SLOTS    2          /* -2 the requirements, -1 Info.plist */
#define WRAPPER_BYTES    8

#define MAGIC_SUPERBLOB    0xfade0cc0u
#define MAGIC_DIRECTORY    0xfade0c02u
#define MAGIC_REQUIREMENTS 0xfade0c01u
#define MAGIC_REQUIREMENT  0xfade0c00u
#define MAGIC_WRAPPER      0xfade0b01u

#define SLOT_DIRECTORY    0
#define SLOT_REQUIREMENTS 2
#define SLOT_ALTERNATE    0x1000
#define SLOT_WRAPPER      0x10000

typedef struct {
    uint8_t size, type;
    void  (*hash)(const uint8_t *data, size_t len, uint8_t *md);
} digest;

static void sha1(const uint8_t *data, size_t len, uint8_t *md) { CC_SHA1(data, (CC_LONG)len, md); }
static void sha256(const uint8_t *data, size_t len, uint8_t *md) { CC_SHA256(data, (CC_LONG)len, md); }

static const digest SHA1_DIGEST = { 20, 1, sha1 };
static const digest SHA256_DIGEST = { 32, 2, sha256 };

static const uint8_t NO_REQUIREMENTS[12] = { 0xfa, 0xde, 0x0c, 0x01, 0, 0, 0, 12, 0, 0, 0, 0 };

static void put32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v >> 24); p[1] = (uint8_t)(v >> 16); p[2] = (uint8_t)(v >> 8); p[3] = (uint8_t)v;
}

static size_t page_count(uint64_t limit) { return (size_t)(limit / PAGE_BYTES + (limit % PAGE_BYTES != 0)); }

static size_t directory_size(uint64_t limit, const mcs_params *p, const digest *d) {
    return DIRECTORY_HEAD + strlen(p->identifier) + 1 + d->size * (SPECIAL_SLOTS + page_count(limit));
}

static size_t requirements_size(const mcs_params *p) {
    return p->requirements ? p->requirements_len : sizeof NO_REQUIREMENTS;
}

static uint32_t part_count(const mcs_params *p) { return p->sha1_only ? 3 : 4; }

static size_t superblob_size(uint64_t limit, const mcs_params *p) {
    size_t n = 12 + 8 * part_count(p) + directory_size(limit, p, &SHA1_DIGEST) + requirements_size(p) + WRAPPER_BYTES;
    if (!p->sha1_only) n += directory_size(limit, p, &SHA256_DIGEST);
    return n;
}

size_t mcs_reserved(uint64_t limit, const mcs_params *p) {
    return (superblob_size(limit, p) + p->room + 15) & ~(size_t)15;
}

/* Into zeroed bytes. */
static void put_directory(uint8_t *out, const uint8_t *code, uint64_t limit, const mcs_params *p, const digest *d) {
    size_t name = strlen(p->identifier) + 1, pages = page_count(limit), i;
    size_t hashes = DIRECTORY_HEAD + name + SPECIAL_SLOTS * d->size;    /* code slot 0; special slots lie below */
    put32(out, MAGIC_DIRECTORY);
    put32(out + 4, (uint32_t)directory_size(limit, p, d));
    put32(out + 8, 0x20100);                                            /* version */
    put32(out + 12, 0x2);                                               /* flags: ad hoc */
    put32(out + 16, (uint32_t)hashes);
    put32(out + 20, DIRECTORY_HEAD);                                    /* identOffset */
    put32(out + 24, SPECIAL_SLOTS);
    put32(out + 28, (uint32_t)pages);
    put32(out + 32, (uint32_t)limit);
    out[36] = d->size;
    out[37] = d->type;
    out[39] = PAGE_LOG2;
    memcpy(out + DIRECTORY_HEAD, p->identifier, name);
    d->hash(p->requirements ? p->requirements : NO_REQUIREMENTS, requirements_size(p), out + hashes - 2 * d->size);
    if (p->info_plist) d->hash(p->info_plist, p->info_plist_len, out + hashes - d->size);
    for (i = 0; i < pages; i++) {
        uint64_t at = i * PAGE_BYTES, left = limit - at;
        d->hash(code + at, (size_t)(left < PAGE_BYTES ? left : PAGE_BYTES), out + hashes + i * d->size);
    }
}

int mcs_build(const uint8_t *code, uint64_t limit, const mcs_params *p, uint8_t *out) {
    uint32_t count = part_count(p), i = 0;
    size_t at = 12 + 8 * count;

    memset(out, 0, mcs_reserved(limit, p));
    put32(out, MAGIC_SUPERBLOB);
    put32(out + 4, (uint32_t)superblob_size(limit, p));
    put32(out + 8, count);

#define PART(slot, size) (put32(out + 12 + 8 * i, (slot)), put32(out + 16 + 8 * i, (uint32_t)at), i++, at += (size))
    put_directory(out + at, code, limit, p, &SHA1_DIGEST);
    PART(SLOT_DIRECTORY, directory_size(limit, p, &SHA1_DIGEST));
    memcpy(out + at, p->requirements ? p->requirements : NO_REQUIREMENTS, requirements_size(p));
    PART(SLOT_REQUIREMENTS, requirements_size(p));
    if (!p->sha1_only) {
        put_directory(out + at, code, limit, p, &SHA256_DIGEST);
        PART(SLOT_ALTERNATE, directory_size(limit, p, &SHA256_DIGEST));
    }
    put32(out + at, MAGIC_WRAPPER);
    put32(out + at + 4, WRAPPER_BYTES);
    PART(SLOT_WRAPPER, WRAPPER_BYTES);
#undef PART
    return 0;
}

size_t mcs_requirement_identifier(const char *identifier, uint8_t *out, size_t cap) {
    size_t len = strlen(identifier);
    size_t one = 20 + ((len + 3) & ~(size_t)3), all = 20 + one;
    if (cap < all) return 0;
    memset(out, 0, all);
    put32(out, MAGIC_REQUIREMENTS);
    put32(out + 4, (uint32_t)all);
    put32(out + 8, 1);              /* one requirement: */
    put32(out + 12, 3);             /* the designated one, */
    put32(out + 16, 20);            /* at this offset */
    put32(out + 20, MAGIC_REQUIREMENT);
    put32(out + 24, (uint32_t)one);
    put32(out + 28, 1);             /* an expression: */
    put32(out + 32, 2);             /* identifier */
    put32(out + 36, (uint32_t)len);
    memcpy(out + 40, identifier, len);
    return all;
}
