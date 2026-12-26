/*
 * tests/codesig_test.c -- hermetic tests for src/codesig.c and for the SHA-1
 * that linux/include supplies. Expected bytes are written out here, and page
 * hashes are recomputed here, never taken from what src/codesig.c wrote.
 */
#include "codesig.h"
#include <CommonCrypto/CommonDigest.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

void linux_sha1(const unsigned char *data, size_t len, size_t step, unsigned char *md);

static int fails = 0;
#define CHECK(cond, msg, ...) do { if (!(cond)) { \
    printf("FAIL: " msg "\n", ##__VA_ARGS__); fails++; } } while (0)

static uint32_t be32(const uint8_t *p) {
    return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
}

static int all_zero(const uint8_t *p, size_t n) {
    while (n--) if (*p++) return 0;
    return 1;
}

static const char *hex(const unsigned char *md) {
    static char s[41];
    int i;
    for (i = 0; i < 20; i++) snprintf(s + 2 * i, 3, "%02x", md[i]);
    return s;
}

static void sha1_vectors(void) {
    static const struct { const char *text; size_t repeat; const char *want; } v[] = {
        { "",    0,       "da39a3ee5e6b4b0d3255bfef95601890afd80709" },
        { "abc", 0,       "a9993e364706816aba3e25717850c26c9cd0d89d" },
        { "a",   1000000, "34aa973cd4c4daa4f61eeb2bdbad27316534016f" },
    };
    static const size_t pieces[] = { 1, 63, 64, 65 };
    unsigned char md[20], *million = malloc(1000000);
    CC_SHA1_CTX c;
    size_t i, at, k;
    memset(million, 'a', 1000000);
    for (i = 0; i < 3; i++) {
        const unsigned char *data = v[i].repeat ? million : (const unsigned char *)v[i].text;
        size_t len = v[i].repeat ? v[i].repeat : strlen(v[i].text);
        CC_SHA1(data, (CC_LONG)len, md);
        CHECK(strcmp(hex(md), v[i].want) == 0, "sha1 of vector %d is %s", (int)i, hex(md));
        linux_sha1(data, len, 0, md);
        CHECK(strcmp(hex(md), v[i].want) == 0, "linux/include sha1 of vector %d is %s", (int)i, hex(md));
    }
    CC_SHA1_Init(&c);
    for (at = 0, k = 0; at < 1000000; k++) {
        size_t n = pieces[k % 4] < 1000000 - at ? pieces[k % 4] : 1000000 - at;
        CC_SHA1_Update(&c, million + at, (CC_LONG)n);
        at += n;
    }
    CC_SHA1_Final(md, &c);
    CHECK(strcmp(hex(md), v[2].want) == 0, "sha1 in pieces is %s", hex(md));
    for (k = 0; k < 4; k++) {
        linux_sha1(million, 1000000, pieces[k], md);
        CHECK(strcmp(hex(md), v[2].want) == 0, "linux/include sha1 in pieces of %d is %s", (int)pieces[k], hex(md));
    }
    /* every length across the padding's two-block boundary, against the platform's */
    for (i = 0; i <= 200; i++) {
        unsigned char theirs[20];
        CC_SHA1(million, (CC_LONG)i, theirs);
        linux_sha1(million, i, 7, md);
        CHECK(memcmp(md, theirs, 20) == 0, "linux/include sha1 of %d bytes differs", (int)i);
    }
    free(million);
}

static void requirement_identifier(void) {
    static const uint8_t ls[52] = {
        0xfa, 0xde, 0x0c, 0x01, 0, 0, 0, 0x34, 0, 0, 0, 1, 0, 0, 0, 3, 0, 0, 0, 0x14,
        0xfa, 0xde, 0x0c, 0x00, 0, 0, 0, 0x20, 0, 0, 0, 1, 0, 0, 0, 2, 0, 0, 0, 0x0c,
        'c', 'o', 'm', '.', 'a', 'p', 'p', 'l', 'e', '.', 'l', 's' };
    static const uint8_t abcde[48] = {
        0xfa, 0xde, 0x0c, 0x01, 0, 0, 0, 0x30, 0, 0, 0, 1, 0, 0, 0, 3, 0, 0, 0, 0x14,
        0xfa, 0xde, 0x0c, 0x00, 0, 0, 0, 0x1c, 0, 0, 0, 1, 0, 0, 0, 2, 0, 0, 0, 5,
        'a', 'b', 'c', 'd', 'e', 0, 0, 0 };
    uint8_t out[64];
    size_t n;

    memset(out, 0xff, sizeof out);
    n = mcs_requirement_identifier("com.apple.ls", out, sizeof out);
    CHECK(n == 52 && memcmp(out, ls, 52) == 0, "requirement for com.apple.ls (length %d)", (int)n);

    memset(out, 0xff, sizeof out);
    n = mcs_requirement_identifier("abcde", out, 48);
    CHECK(n == 48 && memcmp(out, abcde, 48) == 0 && out[48] == 0xff, "requirement for abcde (length %d)", (int)n);

    memset(out, 0xff, sizeof out);
    n = mcs_requirement_identifier("abcde", out, 47);
    CHECK(n == 0 && out[0] == 0xff && out[47] == 0xff, "a cap one byte short returned %d or wrote", (int)n);
}

/* Every field of the CodeDirectory at `d`, for identifier "a.b". */
static void check_directory(const uint8_t *d, const uint8_t *code, size_t limit, const char *plist,
                            const uint8_t *req, size_t reqlen, int type) {
    size_t hs = type == 1 ? 20 : 32, np = (limit + 4095) / 4096, i;
    uint8_t md[32];
    CHECK(be32(d) == 0xfade0c02, "type %d: directory magic %08x", type, be32(d));
    CHECK(be32(d + 4) == 48 + 4 + hs * (2 + np), "type %d: directory length %u", type, be32(d + 4));
    CHECK(be32(d + 8) == 0x20100, "type %d: version %x", type, be32(d + 8));
    CHECK(be32(d + 12) == 2, "type %d: flags %x", type, be32(d + 12));
    CHECK(be32(d + 16) == 48 + 4 + 2 * hs, "type %d: hashOffset %u", type, be32(d + 16));
    CHECK(be32(d + 20) == 48, "type %d: identOffset %u", type, be32(d + 20));
    CHECK(be32(d + 24) == 2, "type %d: nSpecialSlots %u", type, be32(d + 24));
    CHECK(be32(d + 28) == np, "type %d: nCodeSlots %u", type, be32(d + 28));
    CHECK(be32(d + 32) == limit, "type %d: codeLimit %u", type, be32(d + 32));
    CHECK(d[36] == hs && d[37] == type, "type %d: hashSize %d, hashType %d", type, d[36], d[37]);
    CHECK(d[38] == 0 && d[39] == 12, "type %d: platform %d, pageSize %d", type, d[38], d[39]);
    CHECK(be32(d + 40) == 0 && be32(d + 44) == 0, "type %d: spare2 or scatterOffset not zero", type);
    CHECK(memcmp(d + 48, "a.b", 4) == 0, "type %d: identifier", type);

    if (type == 1) CC_SHA1(req, (CC_LONG)reqlen, md); else CC_SHA256(req, (CC_LONG)reqlen, md);
    CHECK(memcmp(d + 52, md, hs) == 0, "type %d: the requirements' slot", type);
    if (plist) {
        if (type == 1) CC_SHA1(plist, (CC_LONG)strlen(plist), md); else CC_SHA256(plist, (CC_LONG)strlen(plist), md);
        CHECK(memcmp(d + 52 + hs, md, hs) == 0, "type %d: Info.plist's slot", type);
    } else {
        CHECK(all_zero(d + 52 + hs, hs), "type %d: Info.plist's slot without an Info.plist is not zero", type);
    }
    for (i = 0; i < np; i++) {
        size_t n = limit - 4096 * i < 4096 ? limit - 4096 * i : 4096;
        if (type == 1) CC_SHA1(code + 4096 * i, (CC_LONG)n, md); else CC_SHA256(code + 4096 * i, (CC_LONG)n, md);
        CHECK(memcmp(d + 52 + (2 + i) * hs, md, hs) == 0, "type %d: hash of page %d", type, (int)i);
    }
}

static const uint8_t empty_requirements[12] = { 0xfa, 0xde, 0x0c, 0x01, 0, 0, 0, 12, 0, 0, 0, 0 };
static const uint8_t wrapper[8] = { 0xfa, 0xde, 0x0b, 0x01, 0, 0, 0, 8 };

/* The superblob at `out`: its index in the stated order, every part back to back. */
static void check_superblob(const uint8_t *out, const uint8_t *code, size_t limit, const char *plist,
                            const uint8_t *req, size_t reqlen, int dual) {
    size_t np = (limit + 4095) / 4096;
    size_t one = 52 + 20 * (2 + np), two = dual ? 52 + 32 * (2 + np) : 0;
    uint32_t count = dual ? 4 : 3, i = 0;
    size_t at = 12 + 8 * count;
    CHECK(be32(out) == 0xfade0cc0, "superblob magic %08x", be32(out));
    CHECK(be32(out + 4) == at + one + reqlen + two + 8, "superblob length %u", be32(out + 4));
    CHECK(be32(out + 8) == count, "%u index entries", be32(out + 8));
#define ENTRY(slot, size) do { \
    CHECK(be32(out + 12 + 8 * i) == (slot), "entry %u is slot %x", i, be32(out + 12 + 8 * i)); \
    CHECK(be32(out + 16 + 8 * i) == at, "entry %u is at %u, not %u", i, be32(out + 16 + 8 * i), (unsigned)at); \
    i++; at += (size); } while (0)
    ENTRY(0, one);
    ENTRY(2, reqlen);
    if (dual) ENTRY(0x1000, two);
    ENTRY(0x10000, 8);
#undef ENTRY
    at = 12 + 8 * count;
    check_directory(out + at, code, limit, plist, req, reqlen, 1);
    CHECK(memcmp(out + at + one, req, reqlen) == 0, "the requirements blob");
    if (dual) check_directory(out + at + one + reqlen, code, limit, plist, req, reqlen, 2);
    CHECK(memcmp(out + at + one + reqlen + two, wrapper, 8) == 0, "the CMS wrapper");
}

/* Distinct pages, so that a hash of the wrong page is seen. */
static uint8_t *pattern(size_t n) {
    uint8_t *p = malloc(n);
    size_t i;
    for (i = 0; i < n; i++) p[i] = (uint8_t)(i + i / 4096);
    return p;
}

static void build_one(const uint8_t *code, size_t limit, const char *plist, const uint8_t *req, size_t reqlen,
                      int sha1_only) {
    mcs_params p = { "a.b" };
    uint8_t out[1024];
    size_t n;
    p.info_plist = (const uint8_t *)plist;
    p.info_plist_len = plist ? strlen(plist) : 0;
    p.requirements = req;
    p.requirements_len = reqlen;
    p.sha1_only = sha1_only;
    n = mcs_reserved(limit, &p);
    CHECK(n > 0 && n <= sizeof out, "reserved %d", (int)n);
    if (n == 0 || n > sizeof out) return;
    memset(out, 0xff, sizeof out);
    CHECK(mcs_build(code, limit, &p, out) == 0, "mcs_build");
    check_superblob(out, code, limit, plist, req ? req : empty_requirements, req ? reqlen : 12, !sha1_only);
}

static void build_layout(void) {
    uint8_t code[5000], *pages = pattern(9000), req[64];
    size_t reqlen = mcs_requirement_identifier("a.b", req, sizeof req);
    memset(code, 'x', sizeof code);
    build_one(code, 5000, "plist", NULL, 0, 1);
    build_one(pages, 9000, "plist", NULL, 0, 1);
    build_one(pages, 4096, NULL, NULL, 0, 1);
    build_one(pages, 8192, NULL, req, reqlen, 1);
    free(pages);
}

static void build_dual(void) {
    uint8_t code[5000], *pages = pattern(9000), req[64];
    size_t reqlen = mcs_requirement_identifier("a.b", req, sizeof req);
    memset(code, 'x', sizeof code);
    build_one(code, 5000, "plist", NULL, 0, 0);
    build_one(pages, 9000, NULL, req, reqlen, 0);
    free(pages);
}

/* 36 + (49 + 1 + 20 * (2 + 9)) + 12 + 8 = 326. */
static void build_room(void) {
    mcs_params p = { "a" };
    uint8_t *code = pattern(36864), out[9328 + 1];
    p.sha1_only = 1;
    p.room = 9000;
    CHECK(mcs_reserved(36864, &p) == 9328, "room 9000 reserves %d", (int)mcs_reserved(36864, &p));
    memset(out, 0xff, sizeof out);
    CHECK(mcs_build(code, 36864, &p, out) == 0, "mcs_build");
    CHECK(be32(out + 4) == 326, "superblob length %u", be32(out + 4));
    CHECK(all_zero(out + 326, 9328 - 326), "bytes past the superblob are not zero");
    CHECK(out[9328] == 0xff, "a byte past the reserved size was written");
    p.room = 0;
    CHECK(mcs_reserved(36864, &p) == 336, "room 0 reserves %d", (int)mcs_reserved(36864, &p));
    p.room = 10;    /* 336 exactly: no further rounding */
    CHECK(mcs_reserved(36864, &p) == 336, "room 10 reserves %d", (int)mcs_reserved(36864, &p));
    free(code);
}

static void build_is_deterministic(void) {
    mcs_params p = { "a.b" };
    uint8_t *code = pattern(9000), a[2048], b[2048];
    size_t n;
    p.room = 100;
    n = mcs_reserved(9000, &p);
    CHECK(n > 0 && n <= sizeof a, "reserved %d", (int)n);
    memset(a, 0x00, sizeof a);
    memset(b, 0xff, sizeof b);
    CHECK(mcs_build(code, 9000, &p, a) == 0 && mcs_build(code, 9000, &p, b) == 0, "mcs_build");
    CHECK(n <= sizeof a && memcmp(a, b, n) == 0, "two builds differ");
    free(code);
}

int main(void) {
    sha1_vectors();
    requirement_identifier();
    build_layout();
    build_dual();
    build_room();
    build_is_deterministic();
    if (fails) { printf("%d failure(s)\n", fails); return 1; }
    printf("codesig: ok\n");
    return 0;
}
