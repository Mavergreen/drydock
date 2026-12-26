/*
 * tests/codesig_test.c -- hermetic tests for src/codesig.c and for the SHA-1
 * that linux/include supplies. Expected bytes are written out here, and page
 * hashes are recomputed here, never taken from what src/codesig.c wrote. Every image mcs_read is given ends at a
 * PROT_NONE page, and so does its signature: a read past either faults.
 */
#define _DARWIN_C_SOURCE
#define _DEFAULT_SOURCE
#include "codesig.h"
#include "codesig_image.h"
#include "grow.h"
#include "rewrite.h"
#include "uuid.h"
#include <CommonCrypto/CommonDigest.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

void linux_sha1(const unsigned char *data, size_t len, size_t step, unsigned char *md);

static int fails = 0;
#define CHECK(cond, msg, ...) do { if (!(cond)) { \
    printf("FAIL: " msg "\n", ##__VA_ARGS__); fails++; } } while (0)

static uint32_t be32(const uint8_t *p) {
    return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
}

static uint64_t be64(const uint8_t *p) { return (uint64_t)be32(p) << 32 | be32(p + 4); }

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
        { "abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq", 0,     /* 56 bytes: the padding takes a second block */
                         "84983e441c3bd26ebaae4aa1f95129e5e54670f1" },
    };
    static const size_t pieces[] = { 1, 63, 64, 65 };
    unsigned char md[20], *million = malloc(1000000);
    CC_SHA1_CTX c;
    size_t i, at, k;
    memset(million, 'a', 1000000);
    for (i = 0; i < sizeof v / sizeof *v; i++) {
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

/* Every field of the CodeDirectory at `d`, for identifier "a.b". `exec` is arm64's executable segment: its offset, its
 * size and its flags; NULL for x86_64. */
static void check_directory(const uint8_t *d, const uint8_t *code, size_t limit, const char *plist,
                            const uint8_t *req, size_t reqlen, int type, const uint64_t *exec) {
    size_t hs = type == 1 ? 20 : 32, np = (limit + 4095) / 4096, head = exec ? 88 : 48, i;
    uint8_t md[32];
    CHECK(be32(d) == 0xfade0c02, "type %d: directory magic %08x", type, be32(d));
    CHECK(be32(d + 4) == head + 4 + hs * (2 + np), "type %d: directory length %u", type, be32(d + 4));
    CHECK(be32(d + 8) == (exec ? 0x20400 : 0x20100), "type %d: version %x", type, be32(d + 8));
    CHECK(be32(d + 12) == 2, "type %d: flags %x", type, be32(d + 12));
    CHECK(be32(d + 16) == head + 4 + 2 * hs, "type %d: hashOffset %u", type, be32(d + 16));
    CHECK(be32(d + 20) == head, "type %d: identOffset %u", type, be32(d + 20));
    CHECK(be32(d + 24) == 2, "type %d: nSpecialSlots %u", type, be32(d + 24));
    CHECK(be32(d + 28) == np, "type %d: nCodeSlots %u", type, be32(d + 28));
    CHECK(be32(d + 32) == limit, "type %d: codeLimit %u", type, be32(d + 32));
    CHECK(d[36] == hs && d[37] == type, "type %d: hashSize %d, hashType %d", type, d[36], d[37]);
    CHECK(d[38] == 0 && d[39] == 12, "type %d: platform %d, pageSize %d", type, d[38], d[39]);
    CHECK(be32(d + 40) == 0 && be32(d + 44) == 0, "type %d: spare2 or scatterOffset not zero", type);
    if (exec) {
        CHECK(all_zero(d + 48, 16), "type %d: a team, a spare field or a 64-bit limit", type);
        for (i = 0; i < 3; i++) CHECK(be64(d + 64 + 8 * i) == exec[i], "type %d: executable segment field %d is %llx, not %llx",
                                      type, (int)i, (unsigned long long)be64(d + 64 + 8 * i), (unsigned long long)exec[i]);
    }
    CHECK(memcmp(d + head, "a.b", 4) == 0, "type %d: identifier", type);

    if (type == 1) CC_SHA1(req, (CC_LONG)reqlen, md); else CC_SHA256(req, (CC_LONG)reqlen, md);
    CHECK(memcmp(d + head + 4, md, hs) == 0, "type %d: the requirements' slot", type);
    if (plist) {
        if (type == 1) CC_SHA1(plist, (CC_LONG)strlen(plist), md); else CC_SHA256(plist, (CC_LONG)strlen(plist), md);
        CHECK(memcmp(d + head + 4 + hs, md, hs) == 0, "type %d: Info.plist's slot", type);
    } else {
        CHECK(all_zero(d + head + 4 + hs, hs), "type %d: Info.plist's slot without an Info.plist is not zero", type);
    }
    for (i = 0; i < np; i++) {
        size_t n = limit - 4096 * i < 4096 ? limit - 4096 * i : 4096;
        if (type == 1) CC_SHA1(code + 4096 * i, (CC_LONG)n, md); else CC_SHA256(code + 4096 * i, (CC_LONG)n, md);
        CHECK(memcmp(d + head + 4 + (2 + i) * hs, md, hs) == 0, "type %d: hash of page %d", type, (int)i);
    }
}

static const uint8_t empty_requirements[12] = { 0xfa, 0xde, 0x0c, 0x01, 0, 0, 0, 12, 0, 0, 0, 0 };
static const uint8_t wrapper[8] = { 0xfa, 0xde, 0x0b, 0x01, 0, 0, 0, 8 };

/* The superblob at `out`: its index in the stated order, every part back to back. With `exec`, arm64's: SHA-256 alone. */
static void check_superblob(const uint8_t *out, const uint8_t *code, size_t limit, const char *plist,
                            const uint8_t *req, size_t reqlen, int dual, const uint64_t *exec) {
    size_t np = (limit + 4095) / 4096;
    size_t one = exec ? 92 + 32 * (2 + np) : 52 + 20 * (2 + np), two = dual ? 52 + 32 * (2 + np) : 0;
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
    check_directory(out + at, code, limit, plist, req, reqlen, exec ? 2 : 1, exec);
    CHECK(memcmp(out + at + one, req, reqlen) == 0, "the requirements blob");
    if (dual) check_directory(out + at + one + reqlen, code, limit, plist, req, reqlen, 2, NULL);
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
                      int sha1_only, const uint64_t *exec) {
    mcs_params p = { "a.b" };
    uint8_t out[1024];
    size_t n;
    p.info_plist = (const uint8_t *)plist;
    p.info_plist_len = plist ? strlen(plist) : 0;
    p.requirements = req;
    p.requirements_len = reqlen;
    p.sha1_only = sha1_only;
    if (exec) { p.arm64 = 1; p.exec_base = exec[0]; p.exec_limit = exec[1]; p.exec_flags = exec[2]; }
    n = mcs_reserved(limit, &p);
    CHECK(n > 0 && n <= sizeof out, "reserved %d", (int)n);
    if (n == 0 || n > sizeof out) return;
    memset(out, 0xff, sizeof out);
    mcs_build(code, limit, &p, out);
    check_superblob(out, code, limit, plist, req ? req : empty_requirements, req ? reqlen : 12, !sha1_only && !exec, exec);
}

static void build_layout(void) {
    uint8_t code[5000], *pages = pattern(9000), req[64];
    size_t reqlen = mcs_requirement_identifier("a.b", req, sizeof req);
    memset(code, 'x', sizeof code);
    build_one(code, 5000, "plist", NULL, 0, 1, NULL);
    build_one(pages, 9000, "plist", NULL, 0, 1, NULL);
    build_one(pages, 4096, NULL, NULL, 0, 1, NULL);
    build_one(pages, 8192, NULL, req, reqlen, 1, NULL);
    free(pages);
}

static void build_dual(void) {
    uint8_t code[5000], *pages = pattern(9000), req[64];
    size_t reqlen = mcs_requirement_identifier("a.b", req, sizeof req);
    memset(code, 'x', sizeof code);
    build_one(code, 5000, "plist", NULL, 0, 0, NULL);
    build_one(pages, 9000, NULL, req, reqlen, 0, NULL);
    free(pages);
}

static void build_arm64(void) {
    static const uint64_t exec[3] = { 0x0102030405060708ULL, 0x1112131415161718ULL, 0x2122232425262728ULL };
    uint8_t *pages = pattern(20000), req[64];
    size_t reqlen = mcs_requirement_identifier("a.b", req, sizeof req);
    build_one(pages, 20000, "plist", NULL, 0, 0, exec);
    build_one(pages, 16384, NULL, req, reqlen, 0, exec);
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
    mcs_build(code, 36864, &p, out);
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
    mcs_build(code, 9000, &p, a);
    mcs_build(code, 9000, &p, b);
    CHECK(n <= sizeof a && memcmp(a, b, n) == 0, "two builds differ");
    free(code);
}

/* ---- mcs_read ---- */

static void put32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v >> 24); p[1] = (uint8_t)(v >> 16); p[2] = (uint8_t)(v >> 8); p[3] = (uint8_t)v;
}

static mcs_info read_image(const uint8_t *image, size_t size) {
    static uint8_t *guard;      /* the PROT_NONE page */
    static size_t span;
    mi_image im;
    mcs_info got;
    if (!guard) {
        size_t page = (size_t)sysconf(_SC_PAGESIZE);
        uint8_t *m;
        span = 65536 > page ? 65536 : page;
        m = mmap(NULL, span + page, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
        if (m == MAP_FAILED || mprotect(m + span, page, PROT_NONE) != 0) { perror("codesig_test: mmap"); exit(1); }
        guard = m + span;
    }
    memset(&got, 0xff, sizeof got);
    if (size > span || size % 8) { printf("FAIL: an image of %d bytes\n", (int)size); exit(1); }
    memcpy(guard - size, image, size);
    if (mi_wrap(guard - size, size, &im) != 0) { printf("FAIL: the image is no Mach-O\n"); exit(1); }
    mcs_read(&im, &got);
    CHECK(memchr(got.why, 0, sizeof got.why) && memchr(got.identifier, 0, sizeof got.identifier), "a string without its NUL");
    return got;
}

typedef struct { uint8_t *b, *sig, *one, *req, *two, *cms; size_t size; } image;

static image new_image(int sha1_only) {
    static uint8_t req[64];
    mcs_params p = { "a.b" };
    image m;
    p.requirements = req;
    p.requirements_len = mcs_requirement_identifier("a.b", req, sizeof req);
    p.sha1_only = sha1_only;
    m.b = ci_image(&p, &m.size);
    m.sig = m.b + CI_LIMIT;
    m.one = m.sig + be32(m.sig + 16);
    m.req = m.sig + be32(m.sig + 24);
    m.two = sha1_only ? NULL : m.sig + be32(m.sig + 32);
    m.cms = m.sig + be32(m.sig + (sha1_only ? 32 : 40));
    return m;
}

/* Reads m, wants `state` with `why` in its reason, and frees m. */
#define EXPECT(m, want, reason, label) do { \
    mcs_info g_ = read_image((m).b, (m).size); \
    CHECK(g_.state == (want), "%s: state %d (%s), not %d", label, g_.state, g_.why, (int)(want)); \
    CHECK((want) != g_.state || strstr(g_.why, reason), "%s: the reason is '%s', not '%s'", label, g_.why, reason); \
    free((m).b); } while (0)

static void read_valid(void) {
    static const char plist[] = "plist";
    size_t size, i;
    uint8_t *b = ci_image(NULL, &size);
    mcs_info got = read_image(b, size);
    CHECK(got.state == MCS_NONE && !got.identifier[0] && !got.why[0] && !got.sha1 && !got.sha256 && !got.cms,
          "an unsigned image: state %d", got.state);
    free(b);
    for (i = 0; i < 16; i++) {
        mcs_params p = { "org.example.t" };
        uint8_t req[64];
        if (i & 1) p.sha1_only = 1;
        if (i & 2) { p.info_plist = (const uint8_t *)plist; p.info_plist_len = 5; }
        if (i & 4) p.room = 9000;
        if (i & 8) { p.requirements = req; p.requirements_len = mcs_requirement_identifier("org.example.t", req, sizeof req); }
        b = ci_image(&p, &size);
        got = read_image(b, size);
        CHECK(got.state == MCS_VALID && !got.why[0], "signature %d: state %d (%s)", (int)i, got.state, got.why);
        CHECK(got.sha1 == 1 && got.sha256 == !(i & 1), "signature %d: sha1 %d, sha256 %d", (int)i, got.sha1, got.sha256);
        CHECK(got.slot0 == 1, "signature %d: slot 0 is of hash type %d", (int)i, got.slot0);
        CHECK(got.flags == 2 && !got.cms && !got.entitlements, "signature %d: flags %x, cms %d", (int)i, got.flags, got.cms);
        CHECK(strcmp(got.identifier, "org.example.t") == 0, "signature %d: identifier %s", (int)i, got.identifier);
        free(b);
    }
}

static void read_longest_identifier(void) {
    char id[MCS_ID_MAX + 1], longer[MCS_ID_MAX + 2];
    mcs_params p = { id };
    size_t size;
    uint8_t *b;
    mcs_info got;
    memset(id, 'i', MCS_ID_MAX);
    id[MCS_ID_MAX] = 0;
    b = ci_image(&p, &size);
    got = read_image(b, size);
    CHECK(got.state == MCS_VALID && strcmp(got.identifier, id) == 0, "an identifier of 255 bytes: %s", got.why);
    free(b);
    p.identifier = longer;
    memset(longer, 'i', sizeof longer - 1);
    longer[sizeof longer - 1] = 0;
    b = ci_image(&p, &size);
    got = read_image(b, size);
    CHECK(got.state == MCS_MALFORMED && strstr(got.why, "over 255 bytes"), "an identifier of 256 bytes: state %d (%s)", got.state, got.why);
    free(b);
}

/* The SHA-256 directory in slot 0 and no other. */
static image sha256_alone(void) {
    image m = new_image(0);
    memcpy(m.sig + 16, m.sig + 32, 4);
    put32(m.sig + 28, 0x20000);         /* a slot that means nothing here */
    return m;
}

static void read_sha256_alone(void) {
    image m = sha256_alone();
    mcs_info got = read_image(m.b, m.size);
    CHECK(got.state == MCS_VALID && !got.sha1 && got.sha256, "SHA-256 alone: state %d (%s), sha1 %d, sha256 %d",
          got.state, got.why, got.sha1, got.sha256);
    CHECK(got.slot0 == 2, "SHA-256 alone: slot 0 is of hash type %d", got.slot0);
    free(m.b);
    m = new_image(0);                   /* the two directories swapped */
    memcpy(m.sig + 16, m.sig + 32, 4);
    put32(m.sig + 32, (uint32_t)(m.one - m.sig));
    got = read_image(m.b, m.size);
    CHECK(got.state == MCS_VALID && got.sha1 && got.sha256 && got.slot0 == 2,
          "swapped: state %d (%s), slot 0 is of hash type %d", got.state, got.why, got.slot0);
    free(m.b);
}

static void read_stale(void) {
    int alone;
    for (alone = 0; alone < 2; alone++) {
        image m = new_image(alone);
        mcs_info got;
        m.b[2 * 4096 + 17] ^= 1;
        got = read_image(m.b, m.size);
        CHECK(got.state == MCS_STALE && strcmp(got.why, "page 2") == 0, "a byte in page 2: state %d (%s)", got.state, got.why);
        CHECK(strcmp(got.identifier, "a.b") == 0 && got.flags == 2 && got.sha1 && got.sha256 == !alone,
              "a stale signature is still described: %s, flags %x", got.identifier, got.flags);
        free(m.b);
    }
    { image m = new_image(0); m.b[CI_LIMIT - 1] ^= 1; EXPECT(m, MCS_STALE, "page 3", "the last byte signed"); }
    { image m = new_image(0); m.two[be32(m.two + 16) + 32] ^= 1; EXPECT(m, MCS_STALE, "page 1", "a SHA-256 page hash alone"); }
    { image m = new_image(0); m.req[be32(m.req + 4) - 1] ^= 1; EXPECT(m, MCS_STALE, "requirements", "a changed requirements blob"); }
    { image m = new_image(0); m.two[be32(m.two + 16) - 64] ^= 1; EXPECT(m, MCS_STALE, "requirements", "a SHA-256 requirements hash alone"); }
}

static void set_both(image *m, size_t field, uint32_t v) {
    put32(m->one + field, v);
    put32(m->two + field, v);
}

static void read_coverage(void) {
    { image m = new_image(0); set_both(&m, 32, 4096); set_both(&m, 28, 1);
      EXPECT(m, MCS_STALE, "covers 4096 of 12544 bytes", "a directory of the first page"); }
    { image m = new_image(0); set_both(&m, 32, 0); set_both(&m, 28, 0); EXPECT(m, MCS_STALE, "covers 0 of", "a directory of nothing"); }
    { image m = new_image(0); set_both(&m, 28, 3); EXPECT(m, MCS_MALFORMED, "3 page hashes", "a page hash too few"); }
    { image m = new_image(0); put32(m.two + 28, 3); EXPECT(m, MCS_MALFORMED, "3 page hashes", "a page hash too few, SHA-256 alone"); }
}

static void read_page_size(void) {
    static const uint8_t sizes[] = { 0, 14, 31 };
    size_t i;
    for (i = 0; i < 3; i++) {       /* each makes one page of the whole code */
        image m = new_image(1);
        m.one[39] = sizes[i];
        put32(m.one + 28, 1);
        CC_SHA1(m.b, CI_LIMIT, m.one + be32(m.one + 16));
        EXPECT(m, MCS_VALID, "", "one page for the whole file");
    }
    { image m = new_image(1); m.one[39] = 0; put32(m.one + 28, 1); EXPECT(m, MCS_STALE, "page 0", "one page for the whole file, its hash wrong"); }
    { image m = new_image(1); m.one[39] = 0; EXPECT(m, MCS_MALFORMED, "4 page hashes", "one page, four hashes"); }
    { image m = new_image(1); m.one[39] = 32; EXPECT(m, MCS_MALFORMED, "page size", "a page size of 2^32"); }
    { image m = new_image(1); m.one[39] = 0xff; EXPECT(m, MCS_MALFORMED, "page size", "a page size of 2^255"); }
}

static void read_identifier(void) {
    { image m = new_image(0); m.one[49] = '\n'; EXPECT(m, MCS_MALFORMED, "control byte", "a newline in the identifier"); }
    { image m = new_image(0); m.one[49] = 0x7f; EXPECT(m, MCS_MALFORMED, "control byte", "a DEL in the identifier"); }
    { image m = new_image(0); m.one[48] = 0; EXPECT(m, MCS_MALFORMED, "empty identifier", "no identifier"); }
    { image m = new_image(0); m.two[48] = 'z'; EXPECT(m, MCS_MALFORMED, "identifiers differ", "two identifiers"); }
    { image m = new_image(0); memset(m.one + 48, 'a', be32(m.one + 4) - 48);
      EXPECT(m, MCS_MALFORMED, "identifier does not end", "an identifier without its NUL"); }
    {
        mcs_params p = { "a.b" };
        image m;
        uint8_t *d;
        p.room = 0;
        m.b = ci_image(&p, &m.size);
        d = m.b + CI_LIMIT + be32(m.b + CI_LIMIT + 16);
        put32(d + 20, 47);
        EXPECT(m, MCS_MALFORMED, "lies in the fixed header or past", "an identifier inside the fixed header");
    }
}

static void read_unsupported(void) {
    { image m = new_image(1); m.one[37] = 3; EXPECT(m, MCS_MALFORMED, "unsupported hash type 3", "SHA-256 cut to 20 bytes"); }
    { image m = new_image(1); m.one[36] = 32; EXPECT(m, MCS_MALFORMED, "hash size 32", "a SHA-1 of 32 bytes"); }
    { image m = new_image(1); put32(m.one + 44, 48); EXPECT(m, MCS_MALFORMED, "unsupported scatter vector", "a scatter vector"); }
    { image m = new_image(1); put32(m.one + 8, 0x20400); EXPECT(m, MCS_MALFORMED, "fixed header", "a longer header claimed"); }
    { image m = new_image(1); put32(m.one + 8, 0x30000); EXPECT(m, MCS_MALFORMED, "unsupported version", "version 0x30000"); }
    { image m = new_image(1); put32(m.one + 8, 0); EXPECT(m, MCS_MALFORMED, "unsupported version", "version 0"); }
}

static void read_index(void) {
    { image m = new_image(0); put32(m.sig + 8, 0xffffffffu); EXPECT(m, MCS_MALFORMED, "index", "an index of 2^32 - 1"); }
    { image m = new_image(0); put32(m.sig, 0xfade0cc1u); EXPECT(m, MCS_MALFORMED, "superblob", "a detached signature's magic"); }
    { image m = new_image(0); put32(m.sig + 12, 0x20000); EXPECT(m, MCS_MALFORMED, "no CodeDirectory in slot 0", "only an alternate"); }
    { image m = new_image(0); put32(m.sig + 28, 0); EXPECT(m, MCS_MALFORMED, "slot 0x0 twice", "two directories in slot 0"); }
    { image m = new_image(0); put32(m.sig + 28, 0x10000); memcpy(m.sig + 32, m.sig + 40, 4);
      EXPECT(m, MCS_MALFORMED, "slot 0x10000 twice", "two CMS wrappers"); }
    { image m = new_image(0); put32(m.sig + 24, 12); EXPECT(m, MCS_MALFORMED, "slot 0x2 lies outside", "a blob in the index"); }
    { image m = new_image(0); put32(m.one + 32, 4096); put32(m.one + 28, 1); put32(m.two + 8, 0);
      EXPECT(m, MCS_MALFORMED, "unsupported version", "a stale directory and a malformed one"); }
    { image m = new_image(0); put32(m.sig + 20, 0x20000); EXPECT(m, MCS_MALFORMED, "slot 0x2 has a hash and no blob", "requirements left out"); }
    { image m = new_image(0); put32(m.sig + 36, 5); EXPECT(m, MCS_MALFORMED, "slot 0x5 has a blob and no hash", "entitlements nothing covers"); }
    { image m = new_image(0); put32(m.one, 0xfade0c03u); EXPECT(m, MCS_MALFORMED, "CodeDirectory", "a directory's magic"); }
    { image m = new_image(0); put32(m.one + 12, 0); EXPECT(m, MCS_MALFORMED, "neither ad hoc nor", "no ad hoc flag and no certificate"); }
    { image m = new_image(0); put32(m.cms, 0xfade0b02u); EXPECT(m, MCS_MALFORMED, "CMS", "the wrapper's magic"); }
}

/* A signature written out here: ad hoc, SHA-1 alone, no requirements, and entitlements when `ents` is given. The
 * CodeDirectory is the image's last bytes, so a read past it faults. */
static image hand_image(uint32_t version, size_t head, const char *ents) {
    size_t specials = ents ? 5 : 0, blob = ents ? 8 + strlen(ents) : 0, length = head + 4 + 20 * (specials + 4);
    size_t at = 28 + blob, i;
    uint8_t b[1024], *d, *hashes;
    image m;
    while ((at + length) % 8) at++;
    memset(b, 0, sizeof b);
    m.b = ci_image(NULL, &m.size);
    m.size += at + length;
    m.b = realloc(m.b, m.size);
    m.sig = m.b + CI_LIMIT;
    m.one = d = b + at;
    {
        struct linkedit_data_command lc = { LC_CODE_SIGNATURE, sizeof lc, CI_LIMIT, 0 };
        struct mach_header_64 *h = (struct mach_header_64 *)(void *)m.b;
        lc.datasize = (uint32_t)(at + length);
        memcpy(m.b + CI_SIGNATURE_LC, &lc, sizeof lc);
        h->ncmds++;
        h->sizeofcmds += sizeof lc;
    }
    put32(b, 0xfade0cc0u); put32(b + 4, (uint32_t)(at + length)); put32(b + 8, ents ? 2 : 1);
    put32(b + 16, (uint32_t)at);
    if (ents) {
        put32(b + 20, 5); put32(b + 24, 28);
        put32(b + 28, 0xfade7171u); put32(b + 32, (uint32_t)blob);
        memcpy(b + 36, ents, strlen(ents));
    }
    hashes = d + head + 4 + 20 * specials;
    put32(d, 0xfade0c02u); put32(d + 4, (uint32_t)length); put32(d + 8, version); put32(d + 12, 2);
    put32(d + 16, (uint32_t)(hashes - d)); put32(d + 20, (uint32_t)head); put32(d + 24, (uint32_t)specials);
    put32(d + 28, 4); put32(d + 32, CI_LIMIT);
    d[36] = 20; d[37] = 1; d[39] = 12;
    memcpy(d + head, "a.b", 4);
    if (ents) CC_SHA1(b + 28, (CC_LONG)blob, hashes - 100);
    for (i = 0; i < 4; i++) CC_SHA1(m.b + 4096 * i, i < 3 ? 4096 : CI_LIMIT - 3 * 4096, hashes + 20 * i);
    memcpy(m.sig, b, at + length);
    m.one = m.sig + at;
    m.req = m.two = m.cms = NULL;
    return m;
}

static void read_hand_written(void) {
    static const uint32_t versions[][2] = { { 0x20001, 44 }, { 0x20100, 48 }, { 0x20200, 52 }, { 0x20300, 64 },
                                            { 0x20400, 88 }, { 0x20500, 96 }, { 0x20600, 108 } };
    size_t i;
    for (i = 0; i < 7; i++) {
        image m = hand_image(versions[i][0], versions[i][1], NULL);
        EXPECT(m, MCS_VALID, "", "a header of each version");
        m = hand_image(versions[i][0], versions[i][1], NULL);
        put32(m.one + 20, versions[i][1] - 1);
        EXPECT(m, MCS_MALFORMED, "lies in the fixed header or past", "an identifier in each version's header");
    }
#define HAND(field, value, reason, label) do { \
        image m = hand_image(0x20100, 48, NULL); \
        put32(m.one + (field), (value)); \
        EXPECT(m, MCS_MALFORMED, reason, label); } while (0)
    HAND(20, be32(m.one + 4), "lies in the fixed header or past", "an identifier just past the CodeDirectory");
    HAND(16, 4, "special slots lie", "page hashes in the fixed header");
    HAND(24, 1, "special slots lie", "a special slot in the fixed header");
    HAND(24, 32, "unsupported count of 32", "32 special slots");
    HAND(16, 56, "page hashes end past", "page hashes that end past the image");
#undef HAND
    { image m = hand_image(0x20100, 48, NULL); put32(m.sig + 8, (be32(m.sig + 4) - 4) / 8);
      EXPECT(m, MCS_MALFORMED, "index ends past", "an index one entry too long"); }
    { image m = hand_image(0x20300, 64, NULL); put32(m.one + 60, CI_LIMIT); EXPECT(m, MCS_VALID, "", "the same length of code twice"); }
    { image m = hand_image(0x20300, 64, NULL); put32(m.one + 60, 4096); EXPECT(m, MCS_MALFORMED, "two lengths", "two lengths of code"); }
    { image m = hand_image(0x20400, 88, NULL); put32(m.one + 72, 1); EXPECT(m, MCS_VALID, "", "an executable segment, judged only for arm64"); }
    { image m = hand_image(0x20300, 64, NULL); put32(m.one + 56, 1); EXPECT(m, MCS_MALFORMED, "two lengths", "code over 4 GiB"); }
    {   /* the image ends 8 bytes into the CodeDirectory */
        image m = hand_image(0x20100, 48, NULL);
        size_t at = (size_t)(m.one - m.sig);
        struct linkedit_data_command *lc = (struct linkedit_data_command *)(void *)(m.b + CI_SIGNATURE_LC);
        while ((at + 8) % 8) at++;
        memmove(m.sig + at, m.one, 8);
        put32(m.sig + 16, (uint32_t)at);
        put32(m.sig + 4, (uint32_t)at + 8);
        put32(m.sig + at + 4, 8);
        lc->datasize = (uint32_t)at + 8;
        m.size = CI_LIMIT + at + 8;
        EXPECT(m, MCS_MALFORMED, "a slot for a CodeDirectory holds none", "a CodeDirectory of 8 bytes");
    }
    {
        image m = hand_image(0x20100, 48, "<plist/>");
        mcs_info got = read_image(m.b, m.size);
        CHECK(got.state == MCS_VALID && got.entitlements, "entitlements: state %d (%s), %d", got.state, got.why, got.entitlements);
        m.sig[36] ^= 1;
        got = read_image(m.b, m.size);
        CHECK(got.state == MCS_STALE && strcmp(got.why, "entitlements") == 0 && got.entitlements,
              "changed entitlements: state %d (%s), %d", got.state, got.why, got.entitlements);
        free(m.b);
    }
}

static void read_certificate(void) {
    image m = new_image(1);
    mcs_info got;
    put32(m.cms + 4, 9);
    put32(m.sig + 4, be32(m.sig + 4) + 1);
    got = read_image(m.b, m.size);
    CHECK(got.state == MCS_VALID && got.cms, "a CMS wrapper with a body: state %d (%s), cms %d", got.state, got.why, got.cms);
    m.b[0x1000] ^= 1;
    got = read_image(m.b, m.size);
    CHECK(got.state == MCS_STALE && got.cms, "... and a changed page: state %d (%s), cms %d", got.state, got.why, got.cms);
    free(m.b);
}

static void read_place(void) {
    struct linkedit_data_command *lc;
#define PLACE(off, len, reason, label) do { \
        image m = new_image(0); \
        lc = (struct linkedit_data_command *)(void *)(m.b + CI_SIGNATURE_LC); \
        lc->dataoff = (uint32_t)(off); lc->datasize = (uint32_t)(len); \
        EXPECT(m, MCS_MALFORMED, reason, label); } while (0)
    PLACE(m.size + 1, 0, "past the end", "dataoff past the end");
    PLACE(m.size, 0, "superblob", "an empty signature at the end");
    PLACE(m.size - 4, 4, "superblob", "a signature of 4 bytes");
    PLACE(m.size - 8, 0xffffffffu, "past the end", "a datasize that wraps");
    PLACE(0, 16, "load commands", "a signature at the header");
#undef PLACE
    {   /* the file cut, and datasize with it: every blob after the cut is out of bounds */
        size_t cut;
        for (cut = 0; cut < 400; cut += 8) {
            image m = new_image(0);
            mcs_info got;
            lc = (struct linkedit_data_command *)(void *)(m.b + CI_SIGNATURE_LC);
            lc->datasize = (uint32_t)cut;
            got = read_image(m.b, CI_LIMIT + cut);
            CHECK(got.state == MCS_MALFORMED, "a signature cut to %d bytes: state %d", (int)cut, got.state);
            free(m.b);
        }
    }
    {
        mcs_params p = { "a.b" };
        image m;
        p.room = 16;
        m.b = ci_image(&p, &m.size);
        lc = (struct linkedit_data_command *)(void *)(m.b + CI_SIGNATURE_LC);
        lc->datasize -= 8;
        EXPECT(m, MCS_STALE, "8 bytes follow it", "bytes after the signature");
    }
    {   /* a second LC_CODE_SIGNATURE */
        image m = new_image(0);
        struct mach_header_64 *h = (struct mach_header_64 *)(void *)m.b;
        memcpy(m.b + CI_SIGNATURE_LC + 16, m.b + CI_SIGNATURE_LC, 16);
        h->ncmds++;
        h->sizeofcmds += 16;
        EXPECT(m, MCS_MALFORMED, "two LC_CODE_SIGNATURE", "two signatures");
    }
}

/* Every length, count and offset, at its extremes: never valid, never a read outside the image. */
static void read_hostile_fields(void) {
    static const uint32_t values[] = { 0, 1, 0x7fffffff, 0xffffffffu };
    static const size_t directory[] = { 4, 16, 20, 24, 28, 32, 44 };
    size_t at[40], n = 0, i, k;
    int tried = 0;
    image m = new_image(0);
#define FIELD(p) (at[n++] = (size_t)((p) - m.b))
    FIELD(m.sig + 4); FIELD(m.sig + 8);
    for (i = 0; i < 4; i++) FIELD(m.sig + 16 + 8 * i);
    for (i = 0; i < 7; i++) { FIELD(m.one + directory[i]); FIELD(m.two + directory[i]); }
    FIELD(m.req + 4); FIELD(m.req + 8); FIELD(m.cms + 4);
    FIELD(m.b + CI_SIGNATURE_LC + 8); FIELD(m.b + CI_SIGNATURE_LC + 12);
#undef FIELD
    free(m.b);
    for (i = 0; i < n; i++) {
        for (k = 0; k < 4; k++) {
            uint8_t v[4], *p;
            mcs_info got;
            m = new_image(0);
            p = m.b + at[i];
            if (p < m.sig) memcpy(v, &values[k], 4); else put32(v, values[k]);
            if (memcmp(p, v, 4) != 0) {
                memcpy(p, v, 4);
                got = read_image(m.b, m.size);
                CHECK(got.state == MCS_MALFORMED || got.state == MCS_STALE, "offset %d as %08x: state %d", (int)at[i], values[k], got.state);
                CHECK(got.why[0], "offset %d as %08x: no reason", (int)at[i], values[k]);
                tried++;
            }
            free(m.b);
        }
    }
    CHECK(tried >= 80, "only %d hostile fields tried", tried);
}

/* Every byte of the signature, flipped: anything but its zero padding is noticed, and nothing is read outside. */
static void read_flipped_bytes(void) {
    image m = new_image(0);
    size_t i, used = be32(m.sig + 4);
    int missed = 0;
    for (i = 0; i < m.size - CI_LIMIT; i++) {
        mcs_info got;
        m.sig[i] ^= 0xff;
        got = read_image(m.b, m.size);
        if (got.state == MCS_VALID) {
            size_t one = (size_t)(m.one - m.sig), two = (size_t)(m.two - m.sig);
            size_t in = i >= two ? i - two : i - one;
            /* Not judged: an alternate or a wrapper made a slot of no meaning, the version's low byte, every flag but
             * slot 0's ad hoc one, platform, the spare field, and Info.plist's hash. */
            int known = i >= used || (i >= 28 && i < 32) || (i >= 36 && i < 40) || in == 11 || (in >= 12 && in < 16) || in == 38 || (in >= 40 && in < 44) ||
                        (i >= two ? in >= 84 && in < 116 : in >= 72 && in < 92);
            if (!known) { missed++; printf("byte %d of the signature is not judged\n", (int)i); }
        }
        m.sig[i] ^= 0xff;
    }
    CHECK(!missed, "%d byte(s) of the signature can change unseen", missed);
    free(m.b);
}

/* ---- mcs_sign_image ---- */

typedef struct { uint8_t *b; size_t size; int rc; uint64_t dropped; char why[256]; } outcome;
#define UNSET UINT64_MAX

/* Signs a copy of the image. */
static outcome sign(const uint8_t *image, size_t size, const mcs_params *p) {
    outcome o;
    memset(&o, 0, sizeof o);
    o.b = malloc(size);
    o.size = size;
    memcpy(o.b, image, size);
    o.dropped = UNSET;
    o.rc = mcs_sign_image(&o.b, &o.size, p, &o.dropped, o.why, sizeof o.why);
    return o;
}

static outcome sign_new(int opts, const mcs_params *p) {
    size_t size;
    uint8_t *b = gi_image(opts, &size);
    outcome o = sign(b, size, p);
    free(b);
    return o;
}

typedef struct { uint32_t cmd; size_t at; int n; const uint8_t *buf; } finding;
static int find_command(const struct load_command *lc, void *ctx) {
    finding *f = ctx;
    if (lc->cmd == f->cmd) { f->at = (size_t)((const uint8_t *)lc - f->buf); f->n++; }
    return 0;
}

/* The offset of the image's one `cmd`, or 0. */
static size_t command_at(uint8_t *b, size_t size, uint32_t cmd) {
    finding f = { cmd, 0, 0, b };
    mi_image im;
    if (mi_wrap(b, size, &im) == 0) mi_each_lc(&im, find_command, &f);
    return f.n == 1 ? f.at : 0;
}

/* Signed, valid, and __LINKEDIT ends with the signature. */
static void check_signed(outcome *o, const mcs_params *p, const char *label) {
    struct segment_command_64 link;
    struct linkedit_data_command sig;
    mcs_params with = *p;
    mi_image im;
    mcs_info got;
    size_t at, page;
    CHECK(o->rc == 0, "%s: %d (%s)", label, o->rc, o->why);
    if (o->rc) return;
    with.arm64 = ((struct mach_header_64 *)(void *)o->b)->cputype == CPU_TYPE_ARM64;
    page = with.arm64 ? 0x4000 : 0x1000;
    got = read_image(o->b, o->size);
    CHECK(got.state == MCS_VALID, "%s: state %d (%s)", label, got.state, got.why);
    CHECK(!strcmp(got.identifier, p->identifier) && got.flags == 2 && got.slot0 == (with.arm64 ? 2 : 1) && got.sha1 == !with.arm64 &&
          got.sha256 == !p->sha1_only, "%s: identifier %s, flags %x, slot 0 of type %d, sha256 %d", label, got.identifier, got.flags, got.slot0, got.sha256);
    at = command_at(o->b, o->size, LC_CODE_SIGNATURE);
    CHECK(at, "%s: not one LC_CODE_SIGNATURE", label);
    if (!at || mi_wrap(o->b, o->size, &im) != 0) return;
    memcpy(&sig, o->b + at, sizeof sig);
    memcpy(&link, mi_find_segment(&im, "__LINKEDIT"), sizeof link);
    CHECK(sig.dataoff % 16 == 0 && sig.dataoff + (size_t)sig.datasize == o->size, "%s: a signature at %u of %u bytes", label, sig.dataoff, sig.datasize);
    CHECK(sig.datasize == mcs_reserved(sig.dataoff, &with) && got.reserved == sig.datasize, "%s: reserved %u, read as %u", label, sig.datasize, got.reserved);
    CHECK(got.length == be32(o->b + sig.dataoff + 4), "%s: length read as %u", label, got.length);
    CHECK(link.fileoff + link.filesize == o->size, "%s: __LINKEDIT does not end the file", label);
    CHECK(link.vmsize == ((link.filesize + page - 1) & ~(uint64_t)(page - 1)), "%s: vmsize %llx for filesize %llx", label,
          (unsigned long long)link.vmsize, (unsigned long long)link.filesize);
}

static int same(const outcome *a, const outcome *b) { return a->size == b->size && !memcmp(a->b, b->b, a->size); }

/* `opts`' image signed with *p; signed again; and signed after another signature, larger or smaller: all one file. */
static void sign_one(int opts, const mcs_params *p, const char *label) {
    const mcs_params small = { "z", .sha1_only = !(opts & GI_ARM64) }, large = { "org.example.another", .room = 9000 };
    outcome once = sign_new(opts, p), other, again;
    check_signed(&once, p, label);
    if (once.rc == 0) {
        again = sign(once.b, once.size, p);
        CHECK(again.rc == 0 && same(&once, &again), "%s: signing twice is not signing once (%s)", label, again.why);
        free(again.b);
        other = sign(once.b, once.size, &large);
        again = sign(other.b, other.size, p);
        CHECK(again.rc == 0 && same(&once, &again), "%s: a larger signature leaves a trace (%s)", label, again.why);
        free(again.b); free(other.b);
        other = sign(once.b, once.size, &small);
        again = sign(other.b, other.size, p);
        CHECK(again.rc == 0 && same(&once, &again), "%s: a smaller signature leaves a trace (%s)", label, again.why);
        free(again.b); free(other.b);
    }
    free(once.b);
}

static void sign_images(void) {
    static const uint8_t plist[] = "plist";
    uint8_t req[64];
    mcs_params plain = { "org.example.t" }, full = { "org.example.t", plist, 5 };
    full.requirements = req;
    full.requirements_len = mcs_requirement_identifier("org.example.t", req, sizeof req);
    full.room = 5000;
    full.sha1_only = 1;
    sign_one(GI_ROOM, &plain, "a program");
    sign_one(GI_ROOM, &full, "a program, every parameter");
    sign_one(GI_ROOM | GI_DYLIB, &plain, "a dylib");
    sign_one(0, &plain, "a program that grows");
    sign_one(GI_DYLIB, &plain, "a dylib that grows");
    full.sha1_only = 0;
    sign_one(GI_ARM64 | GI_ROOM, &plain, "an arm64 program");
    sign_one(GI_ARM64 | GI_ROOM, &full, "an arm64 program, every parameter");
    sign_one(GI_ARM64 | GI_ROOM | GI_DYLIB, &plain, "an arm64 dylib");
}

static struct segment_command_64 *segment(uint8_t *b, size_t size, const char *name) {
    mi_image im;
    if (mi_wrap(b, size, &im) != 0) { printf("FAIL: the image is no Mach-O\n"); exit(1); }
    return mi_find_segment(&im, name);
}

/* __LINKEDIT that ends exactly with a page takes no other. */
static void sign_fills_a_page(void) {
    int i;
    for (i = 0; i < 2; i++) {
        mcs_params p = { "a.b" };
        uint64_t page = i ? 0x4000 : 0x1000;
        outcome o = sign_new(GI_ROOM | (i ? GI_ARM64 : 0), &p);
        p.room = (size_t)(page - segment(o.b, o.size, "__LINKEDIT")->filesize);
        free(o.b);
        o = sign_new(GI_ROOM | (i ? GI_ARM64 : 0), &p);
        check_signed(&o, &p, "a full page");
        CHECK(segment(o.b, o.size, "__LINKEDIT")->vmsize == page, "a full page of %d bytes is more than one", (int)page);
        free(o.b);
    }
}

/* The executable segment is __TEXT's range in the file, not in memory. */
static void sign_describes_arm64(void) {
    static const struct { int opts, filetype; uint64_t off, size, flags; } v[] = {
        { 0, MH_EXECUTE, 0, 0x4000, 1 }, { GI_DYLIB, MH_DYLIB, 0, 0x4000, 0 }, { GI_DYLIB, MH_BUNDLE, 0, 0x4000, 0 },
        { 0, MH_EXECUTE, 0, 0x3ff0, 1 }, { 0, MH_EXECUTE, 8, 0x3ff0, 1 } };
    mcs_params p = { "a.b" };
    size_t i;
    for (i = 0; i < sizeof v / sizeof *v; i++) {
        const uint64_t exec[3] = { v[i].off, v[i].size, v[i].flags };
        size_t size, at;
        uint8_t *b = gi_image(GI_ARM64 | GI_ROOM | v[i].opts, &size);
        struct segment_command_64 *text = segment(b, size, "__TEXT");
        struct linkedit_data_command sig;
        outcome o;
        text->fileoff = v[i].off;
        text->filesize = v[i].size;
        ((struct mach_header_64 *)(void *)b)->filetype = (uint32_t)v[i].filetype;
        o = sign(b, size, &p);
        check_signed(&o, &p, "an arm64 image");
        if (!o.rc && (at = command_at(o.b, o.size, LC_CODE_SIGNATURE))) {
            memcpy(&sig, o.b + at, sizeof sig);
            check_superblob(o.b + sig.dataoff, o.b, sig.dataoff, NULL, empty_requirements, 12, 0, exec);
        }
        free(b); free(o.b);
    }
}

/* Every page signed, the last byte of each, and what the header says of __TEXT. */
static void read_arm64(void) {
    static const struct { int at; uint8_t v; int state; const char *why, *label; } v[] = {
        { 71, 1, MCS_MALFORMED, "executable segment", "another offset" },
        { 79, 1, MCS_MALFORMED, "executable segment", "another size" },
        { 64, 0x80, MCS_MALFORMED, "executable segment", "an offset past 2^63" },
        { 87, 0, MCS_MALFORMED, "executable segment", "a program not said to be one" },
        { 87, 3, MCS_VALID, "", "another flag beside the program's" } };
    mcs_params p = { "a.b" };
    outcome o = sign_new(GI_ARM64 | GI_ROOM, &p), dylib = sign_new(GI_ARM64 | GI_ROOM | GI_DYLIB, &p);
    size_t i, limit;
    uint8_t *d;
    mcs_info got;
    CHECK(o.rc == 0 && dylib.rc == 0, "an arm64 image is not signed: %s%s", o.why, dylib.why);
    if (o.rc || dylib.rc) return;
    limit = ((struct linkedit_data_command *)(void *)(o.b + command_at(o.b, o.size, LC_CODE_SIGNATURE)))->dataoff;
    for (i = 4095; i < limit; i += 4096) {
        char want[24];
        snprintf(want, sizeof want, "page %d", (int)(i / 4096));
        o.b[i] ^= 1;
        got = read_image(o.b, o.size);
        CHECK(got.state == MCS_STALE && !strcmp(got.why, want), "arm64 byte %d: state %d (%s)", (int)i, got.state, got.why);
        o.b[i] ^= 1;
    }
    d = o.b + limit + be32(o.b + limit + 16);
    for (i = 0; i < sizeof v / sizeof *v; i++) {
        uint8_t was = d[v[i].at];
        d[v[i].at] = v[i].v;
        got = read_image(o.b, o.size);
        CHECK(got.state == v[i].state && strstr(got.why, v[i].why), "arm64, %s: state %d (%s)", v[i].label, got.state, got.why);
        d[v[i].at] = was;
    }
    memcpy(segment(o.b, o.size, "__TEXT")->segname, "__TEXX", 6);
    got = read_image(o.b, o.size);
    CHECK(got.state == MCS_MALFORMED && strstr(got.why, "executable segment"), "arm64 without __TEXT: state %d (%s)", got.state, got.why);
    memcpy(segment(o.b, o.size, "__TEXX")->segname, "__TEXT", 6);
    memset(d + 64, 0, 24);          /* nothing said */
    got = read_image(o.b, o.size);
    CHECK(got.state == MCS_VALID, "arm64, no executable segment: state %d (%s)", got.state, got.why);
    limit = ((struct linkedit_data_command *)(void *)(dylib.b + command_at(dylib.b, dylib.size, LC_CODE_SIGNATURE)))->dataoff;
    d = dylib.b + limit + be32(dylib.b + limit + 16);
    d[87] = 1;
    got = read_image(dylib.b, dylib.size);
    CHECK(got.state == MCS_MALFORMED && strstr(got.why, "executable segment"), "a dylib said to be a program: state %d (%s)", got.state, got.why);
    free(o.b); free(dylib.b);
}

/* Every byte of an arm64 signature, flipped, and every length, count and offset of it at its extremes. */
static void read_arm64_hostile(void) {
    static const uint32_t values[] = { 0, 1, 0x7fffffff, 0xffffffffu };
    mcs_params p = { "a.b" };
    outcome o = sign_new(GI_ARM64 | GI_ROOM, &p);
    size_t i, k, used;
    uint8_t *sig;
    mcs_info got;
    CHECK(o.rc == 0, "an arm64 image is not signed: %s", o.why);
    if (o.rc) return;
    sig = o.b + ((struct linkedit_data_command *)(void *)(o.b + command_at(o.b, o.size, LC_CODE_SIGNATURE)))->dataoff;
    used = be32(sig + 4);
    CHECK(be32(sig + 16) == 36, "the CodeDirectory is at %u", be32(sig + 16));
    for (i = 0; i < used; i++) {
        size_t in = i - 36;         /* in the CodeDirectory */
        /* Not judged: the wrapper made a slot of no meaning, the version's low byte, every flag but the ad hoc one,
         * platform, two spare fields, the team, every flag of the executable segment but a program's, the identifier,
         * which nothing repeats, and Info.plist's hash. */
        int known = (i >= 28 && i < 32) || in == 11 || (in >= 12 && in < 16) || in == 38 || (in >= 40 && in < 44) ||
                    (in >= 48 && in < 56) || (in >= 80 && in < 87) || (in >= 88 && in < 91) || (in >= 124 && in < 156);
        sig[i] ^= 0xff;
        got = read_image(o.b, o.size);
        CHECK(known || got.state != MCS_VALID, "byte %d of an arm64 signature is not judged", (int)i);
        sig[i] ^= 0xff;
    }
    for (i = 0; i + 4 <= 36 + 92; i += 4) for (k = 0; k < 4; k++) {
        uint8_t was[4];
        memcpy(was, sig + i, 4);
        put32(sig + i, values[k]);
        got = read_image(o.b, o.size);      /* never a read outside the image */
        CHECK(got.state == MCS_VALID || got.why[0], "arm64 signature, %08x at %d: no reason", values[k], (int)i);
        memcpy(sig + i, was, 4);
    }
    free(o.b);
}

static void sign_keeps_the_rest(void) {
    mcs_params p = { "a.b" };
    size_t size, end;
    uint8_t *b = gi_image(GI_ROOM, &size);
    outcome o = sign(b, size, &p);
    struct mach_header_64 *h = (void *)b, *g = (void *)o.b;
    end = sizeof *h + h->sizeofcmds;
    CHECK(o.rc == 0 && command_at(o.b, o.size, LC_CODE_SIGNATURE) == end, "the load command is not last");
    CHECK(g->ncmds == h->ncmds + 1 && g->sizeofcmds == h->sizeofcmds + 16, "%u commands of %u bytes", g->ncmds, g->sizeofcmds);
    CHECK(!memcmp(b + end + 16, o.b + end + 16, size - end - 16), "a byte after the load commands changed");
    free(b); free(o.b);
}

static void sign_grows(void) {
    mcs_params p = { "a.b" };
    int i;
    for (i = 0; i < 2; i++) {
        outcome o = sign_new(i ? GI_DYLIB : 0, &p);
        CHECK(o.rc == 0 && mg_first_sect_off(o.b, o.size) > 0x1000, "image %d did not grow (%s)", i, o.why);
        CHECK(o.rc == 0 && mg_plausible(o.b, o.size) == 0, "image %d is implausible", i);
        free(o.b);
    }
}

static void sign_keeps_a_stamp(void) {
    mcs_params p = { "a.b" };
    int i;
    for (i = 0; i < 8; i++) {
        int stamped = i & 1, dylib = i & 2, room = i & 4, kept;
        unsigned major, minor;
        size_t size;
        uint8_t *b = gi_image((stamped ? GI_STAMPED : 0) | (dylib ? GI_DYLIB : 0) | (room ? GI_ROOM : 0), &size);
        size_t was = command_at(b, size, LC_UUID) + 8, now;
        outcome o = sign(b, size, &p);
        now = command_at(o.b, o.size, LC_UUID) + 8;
        kept = !memcmp(b + was, o.b + now, 16);
        CHECK(o.rc == 0 && kept == !(dylib && !room), "image %d: the UUID %s", i, kept ? "was kept" : "changed");
        CHECK(!!muu_stamped_by(o.b + now, &major, &minor) == stamped, "image %d: stamped %d", i, !stamped);
        free(b); free(o.b);
    }
}

/* As codesign does, an Info.plist inside the image is bound when no other is given. */
static void sign_binds_an_embedded_plist(void) {
    static const uint8_t text[] = GI_PLIST_TEXT, other[] = "<other/>";
    int grow;
    for (grow = 0; grow < 2; grow++) {
        int opts = GI_PLIST | (grow ? 0 : GI_ROOM);
        mcs_params p = { "a.b" }, same_one = { "a.b", text, sizeof text - 1 }, another = { "a.b", other, sizeof other - 1 };
        outcome a = sign_new(opts, &p), b = sign_new(opts, &same_one), c = sign_new(opts, &another);
        check_signed(&a, &p, "an embedded Info.plist");
        CHECK(same(&a, &b), "grow %d: the embedded Info.plist is not the one bound", grow);
        CHECK(c.rc == 0 && !same(&a, &c), "grow %d: a given Info.plist does not win", grow);
        free(a.b); free(b.b); free(c.b);
    }
}

/* What signing drops with `extra` more bytes in __LINKEDIT, all zero but byte `at`, if any. Signing again drops none. */
static uint64_t dropped(int opts, size_t extra, int at) {
    static const mcs_params old = { "org.example.old", .room = 200 };
    mcs_params p = { "a.b" };
    size_t size;
    uint64_t n;
    uint8_t *b = gi_image(opts, &size);
    outcome o;
    b = realloc(b, size + extra);
    memset(b + size, 0, extra);
    if (at >= 0) b[size + at] = 1;
    segment(b, size, "__LINKEDIT")->filesize += extra;
    o = sign(b, size + extra, &p);
    CHECK(o.rc == 0, "%d more bytes: %d (%s)", (int)extra, o.rc, o.why);
    n = o.dropped;
    if (!o.rc) {
        outcome first = sign(b, size + extra, &old), again = sign(first.b, first.size, &p);
        CHECK(again.rc == 0 && again.dropped == 0 && same(&again, &o), "signed again: %llu bytes dropped",
              (unsigned long long)again.dropped);
        free(first.b); free(again.b);
    }
    free(o.b); free(b);
    return n;
}

/* Only what no load command names counts, and not the zeros of alignment, nor the signature replaced. */
static void sign_counts_what_it_drops(void) {
    static const struct { size_t extra; int at; uint64_t want; } v[] = {
        { 0, -1, 0 }, { 15, -1, 0 }, { 16, -1, 16 }, { 1, 0, 1 }, { 15, 14, 15 }, { 1200, 700, 1200 } };
    size_t i;
    int opts;
    for (opts = 0; opts < 4; opts++)        /* a program and a dylib, with room and without */
        for (i = 0; i < sizeof v / sizeof *v; i++) {
            uint64_t n = dropped(opts, v[i].extra, v[i].at);
            CHECK(n == v[i].want, "image %d, %d more bytes: %llu dropped", opts, (int)v[i].extra, (unsigned long long)n);
        }
}

/* An old signature in any state goes. */
static void sign_replaces(void) {
    static const uint32_t places[][2] = {   /* dataoff, datasize */
        { 0, 0 }, { 0, 16 }, { 0xfffffff0u, 0xfffffff0u }, { 0x2000, 0xffffffffu }, { 0x3100, 0 } };
    mcs_params p = { "a.b" }, old = { "org.example.old", .room = 200 };
    size_t size, i;
    uint8_t *b = ci_image(&old, &size);
    outcome want = sign(b, size, &p), o;
    check_signed(&want, &p, "a signed image");
    for (i = 0; i < sizeof places / sizeof *places; i++) {
        memcpy(b + CI_SIGNATURE_LC + 8, places[i], 8);
        o = sign(b, size, &p);
        CHECK(o.rc == 0 && same(&o, &want), "a signature at %x of %x bytes: %d (%s)", places[i][0], places[i][1], o.rc, o.why);
        free(o.b);
    }
    free(want.b); free(b);
}

/* Refused, the reason holding `reason`. */
static void refuses(const uint8_t *b, size_t size, const mcs_params *p, const char *reason, const char *label) {
    outcome o = sign(b, size, p);
    CHECK(o.rc == MR_REFUSED && strstr(o.why, reason), "%s: %d ('%s'), not '%s'", label, o.rc, o.why, reason);
    CHECK(o.dropped != UNSET, "%s: refused without setting *dropped", label);
    free(o.b);
}

static void refuses_new(int opts, const char *reason, const char *label) {
    mcs_params p = { "a.b" };
    size_t size;
    uint8_t *b = gi_image(opts, &size);
    refuses(b, size, &p, reason, label);
    free(b);
}

static void sign_refuses_arm64(void) {
    static const uint32_t subtypes[] = { 1, 2, 0x80000002u, 0x80000000u };
    static const uint64_t ranges[][2] = {   /* __TEXT's fileoff and filesize */
        { 0, 0x4100 }, { 0x4100, 0 }, { (uint64_t)-8, 16 }, { 8, (uint64_t)-8 }, { 0, UINT64_MAX } };
    mcs_params p = { "a.b" }, sha1_only = { "a.b", .sha1_only = 1 }, roomy = { "a.b", .room = 0x4000 };
    size_t size, i;
    uint8_t *b;
    refuses_new(GI_ARM64, "no room for the load command", "an arm64 program with a full header");
    refuses_new(GI_ARM64 | GI_DYLIB, "no room for the load command", "an arm64 dylib with a full header");

    b = gi_image(GI_ARM64 | GI_ROOM, &size);
    refuses(b, size, &sha1_only, "SHA-256", "SHA-1 alone for arm64");
    for (i = 0; i < sizeof subtypes / sizeof *subtypes; i++) {
        ((struct mach_header_64 *)(void *)b)->cpusubtype = (int)subtypes[i];
        refuses(b, size, &p, subtypes[i] & 2 ? "arm64e" : "subtype", "an arm64 image of another subtype");
    }
    free(b);

    for (i = 0; i <= sizeof ranges / sizeof *ranges; i++) {      /* mcs_sign alone: mlo_pack refuses most of these too */
        outcome o = sign_new(GI_ARM64 | GI_ROOM, &p);
        struct segment_command_64 *text;
        const char *reason = "__TEXT lies outside";
        CHECK(o.rc == 0, "an arm64 image is not signed: %s", o.why);
        text = segment(o.b, o.size, "__TEXT");
        if (i < sizeof ranges / sizeof *ranges) { text->fileoff = ranges[i][0]; text->filesize = ranges[i][1]; }
        else { memcpy(text->segname, "__TEXX", 6); reason = "no __TEXT"; }
        o.rc = mcs_sign(&o.b, &o.size, &p, o.why, sizeof o.why);
        CHECK(o.rc == MR_REFUSED && strstr(o.why, reason), "arm64 __TEXT %d: %d ('%s'), not '%s'", (int)i, o.rc, o.why, reason);
        free(o.b);
    }

    b = gi_image(GI_ARM64 | GI_ROOM | GI_AFTER, &size);
    { outcome o = sign(b, size, &roomy); check_signed(&o, &roomy, "a segment straight after an arm64 __LINKEDIT"); free(o.b); }
    segment(b, size, "__AFTER")->vmaddr -= 0x1000;      /* what is left is five pages of 4 KB, and two of 16 KB are needed */
    refuses(b, size, &roomy, "overlap", "an arm64 signature that reaches the next segment");
    free(b);
}

static void sign_refuses_images(void) {
    mcs_params p = { "a.b" }, roomy = { "a.b", .room = 0x1000 };
    size_t size, at;
    uint8_t *b;
    struct mach_header_64 *h;
    char why[256] = "";
    uint64_t dropped;

    refuses_new(GI_NO_ZERO, "no room for the load command", "a program that cannot grow");
    refuses_new(GI_BAD_INIT, "no room for the load command", "a grown program that is implausible");
    refuses_new(GI_BAD_INIT | GI_DYLIB, "no room for the load command", "a grown dylib that is implausible");
    b = ci_image(NULL, &size);
    refuses(b, size, &p, "no room for the load command", "an image without sections");
    free(b);

    b = gi_image(GI_ROOM, &size);
    h = (struct mach_header_64 *)(void *)b;
    h->filetype = MH_OBJECT;
    refuses(b, size, &p, "an object", "an object");
    h->filetype = MH_EXECUTE;
    h->cputype = 0x01000012;
    refuses(b, size, &p, "x86_64", "a ppc64 image");
    h->cputype = CPU_TYPE_X86_64;
    refuses(b, size - 8, &p, "__LINKEDIT", "an image cut short");
    h->magic = 0;
    refuses(b, size, &p, "not a readable 64-bit Mach-O", "no Mach-O");
    h->magic = MH_MAGIC_64;
    at = 0x100000000ULL;            /* never read: the size alone refuses it */
    CHECK(mcs_sign_image(&b, &at, &p, &dropped, why, sizeof why) == MR_REFUSED && strstr(why, "4 GiB"), "4 GiB of code: '%s'", why);
    free(b);

    b = gi_image(GI_ROOM | GI_AFTER, &size);
    { outcome o = sign(b, size, &roomy); check_signed(&o, &roomy, "a segment straight after __LINKEDIT"); free(o.b); }
    roomy.room = 0x2000;            /* __LINKEDIT would take three pages where two are free */
    refuses(b, size, &roomy, "overlap", "a signature that reaches the next segment");
    { mi_image im; mi_wrap(b, size, &im); mi_find_segment(&im, "__AFTER")->vmsize = 0; }
    { outcome o = sign(b, size, &roomy); check_signed(&o, &roomy, "an empty segment there"); free(o.b); }
    free(b);

    b = gi_image(GI_ROOM, &size);
    { mi_image im; mi_wrap(b, size, &im); mi_find_segment(&im, "__TEXT")->vmsize = 0x2000; }
    refuses(b, size, &p, "overlap", "a segment that reaches into __LINKEDIT");
    free(b);

    sign_refuses_arm64();

    b = gi_image(GI_ROOM | GI_PLIST, &size);
    { mi_image im; mi_wrap(b, size, &im); mi_find_section(&im, "__TEXT", "__info_plist")->size = (uint64_t)-1; }
    refuses(b, size, &p, "__info_plist lies", "an embedded Info.plist past the end");
    free(b);

    b = ci_image(&p, &size);        /* two LC_CODE_SIGNATURE */
    h = (struct mach_header_64 *)(void *)b;
    memcpy(b + CI_SIGNATURE_LC + 16, b + CI_SIGNATURE_LC, 16);
    h->ncmds++;
    h->sizeofcmds += 16;
    refuses(b, size, &p, "more than one", "two signatures");
    free(b);
}

/* The load commands' count and total size disagree, with a signature to replace and without. */
static void sign_refuses_uncounted_commands(void) {
    mcs_params p = { "a.b" };
    int i;
    for (i = 0; i < 2; i++) {
        size_t size;
        uint8_t *b = i ? ci_image(&p, &size) : gi_image(GI_ROOM, &size);
        struct mach_header_64 *h = (struct mach_header_64 *)(void *)b;
        h->ncmds--;
        refuses(b, size, &p, "do not add up", "a command that is not counted");
        h->ncmds++;
        h->sizeofcmds += 16;
        refuses(b, size, &p, "do not add up", "load commands said to be longer than they are");
        free(b);
    }
}

static void sign_refuses_ranges_that_wrap(void) {
    static const uint32_t far[] = { 0xfffffff8u, 0xffffffffu, 0x2000 };
    mcs_params p = { "a.b" };
    size_t size, i;
    uint8_t *b = ci_image(&p, &size);       /* nothing but the signature lies in its __LINKEDIT */
    struct segment_command_64 *link = segment(b, size, "__LINKEDIT");
    link->fileoff = (uint64_t)-8;
    link->filesize = size + 8;
    refuses(b, size, &p, "does not end the file", "__LINKEDIT whose end wraps to the file's");
    free(b);
    for (i = 0; i < sizeof far / sizeof *far; i++) {
        b = gi_image(GI_DYLIB, &size);
        ((struct linkedit_data_command *)(void *)(b + command_at(b, size, LC_FUNCTION_STARTS)))->dataoff = far[i];
        refuses(b, size, &p, "no room for the load command", "function starts past the end, in a dylib that must grow");
        free(b);
    }
}

/* Every 32-bit and every 64-bit field of the header and the load commands at boundary values, over images that have
 * room, must grow, and are signed, of either CPU: refused, or signed so that mcs_read accepts it. */
static void sign_survives_any_field(void) {
    mcs_params p = { "a.b" };
    int k, tried = 0, taken = 0;
    FILE *err = stderr;
    stderr = fopen("/dev/null", "w");   /* what a grow says of itself; a sanitizer writes to descriptor 2, still open */
    for (k = 0; k < 8; k++) {
        static const int arm64[] = { GI_ROOM | GI_PLIST, GI_DYLIB | GI_ROOM | GI_AFTER, GI_ROOM };
        size_t size, end, at, width, v;
        uint8_t *b = k >= 5 ? gi_image(GI_ARM64 | arm64[k - 5], &size) :
                     k == 0 ? gi_image(GI_ROOM | GI_PLIST, &size) : k == 1 ? gi_image(0, &size) : k == 2 ? gi_image(GI_DYLIB, &size) :
                     k == 3 ? ci_image(&p, &size) : gi_image(GI_ROOM | GI_DYLIB | GI_AFTER, &size);
        if (k == 7) {
            outcome o = sign(b, size, &p);
            CHECK(o.rc == 0, "an arm64 image is not signed: %s", o.why);
            free(b);
            b = o.b;
            size = o.size;
        }
        end = sizeof(struct mach_header_64) + ((struct mach_header_64 *)(void *)b)->sizeofcmds;
        for (width = 4; width <= 8; width += 4) for (at = 0; at + width <= end; at += width) {
            uint64_t was = 0, top = width == 4 ? 0xffffffffu : UINT64_MAX;
            const uint64_t values[] = { 0, 1, 7, 8, 16, 0x1000, size, size + 8, top / 2, top / 2 + 1, top - 7, top - 0xfff, top };
            memcpy(&was, b + at, width);    /* little-endian, as the images are */
            for (v = 0; v < sizeof values / sizeof *values + 2; v++) {
                uint64_t now = v < sizeof values / sizeof *values ? values[v] : was + (v & 1 ? 1 : -1);
                outcome o;
                mi_image im;
                mcs_info got;
                memcpy(b + at, &now, width);
                o = sign(b, size, &p);
                tried++;
                if (o.rc == 0) {
                    taken++;
                    memset(&got, 0, sizeof got);
                    if (mi_wrap(o.b, o.size, &im) == 0) mcs_read(&im, &got);
                    CHECK(got.state == MCS_VALID, "image %d, %d bytes at %d as %llx: state %d (%s)", k, (int)width, (int)at,
                          (unsigned long long)now, got.state, got.why);
                } else {
                    CHECK(o.rc == MR_REFUSED && o.why[0], "image %d, %d bytes at %d as %llx: %d (%s)", k, (int)width, (int)at,
                          (unsigned long long)now, o.rc, o.why);
                }
                free(o.b);
            }
            memcpy(b + at, &was, width);
        }
        free(b);
    }
    fclose(stderr);
    stderr = err;
    CHECK(tried > 10000 && taken > 1000 && tried - taken > 1000, "%d fields tried, %d signed", tried, taken);
}

/* mcs_sign alone, on a signed image that something moved. */
static void sign_wants_its_place(void) {
    static const struct { const char *label; int off, len, link; const char *reason; } v[] = {
        { "as signed", 0, 0, 0, NULL },
        { "a signature 8 bytes on", 8, -8, 0, "last piece" },
        { "a signature that stops short", 0, -16, 0, "last piece" },
        { "a signature before __LINKEDIT", -0x1000, 0x1000, 0, "last piece" },
        { "a signature past the end", 0x10000, 0, 0, "last piece" },
        { "__LINKEDIT that stops short", 0, 0, -16, "does not end the file" },
        { "__LINKEDIT that runs on", 0, 0, 16, "does not end the file" } };
    mcs_params p = { "a.b" };
    outcome o = sign_new(GI_ROOM, &p);
    size_t i;
    for (i = 0; i < sizeof v / sizeof *v; i++) {
        outcome m = o;
        struct linkedit_data_command *sig;
        mi_image im;
        m.b = malloc(o.size);
        memcpy(m.b, o.b, o.size);
        mi_wrap(m.b, m.size, &im);
        sig = (void *)(m.b + command_at(m.b, m.size, LC_CODE_SIGNATURE));
        sig->dataoff += (uint32_t)v[i].off;
        sig->datasize += (uint32_t)v[i].len;
        mi_find_segment(&im, "__LINKEDIT")->filesize += (uint64_t)(int64_t)v[i].link;
        m.rc = mcs_sign(&m.b, &m.size, &p, m.why, sizeof m.why);
        if (!v[i].reason) CHECK(m.rc == 0 && same(&m, &o), "%s: %d (%s)", v[i].label, m.rc, m.why);
        else CHECK(m.rc == MR_REFUSED && strstr(m.why, v[i].reason), "%s: %d (%s)", v[i].label, m.rc, m.why);
        free(m.b);
    }
    free(o.b);
}

static void sign_refuses_parameters(void) {
    static const uint8_t wrong[] = { 0xfa, 0xde, 0x0c, 0x01, 0, 0, 0, 13, 0, 0, 0, 0 };
    static const uint8_t other[] = { 0xfa, 0xde, 0x0c, 0x00, 0, 0, 0, 12, 0, 0, 0, 0 };
    static const uint8_t uncounted[] = { 0xfa, 0xde, 0x0c, 0x01, 0, 0, 0, 8 };
    char longest[MCS_ID_MAX + 2];
    size_t size;
    uint8_t *b = gi_image(GI_ROOM, &size);
    memset(longest, 'i', sizeof longest - 1);
    longest[MCS_ID_MAX + 1] = 0;
#define WITH(reason, label, ...) do { mcs_params p = { __VA_ARGS__ }; refuses(b, size, &p, reason, label); } while (0)
    WITH("identifier", "no identifier", NULL);
    WITH("identifier", "an empty identifier", "");
    WITH("identifier", "an identifier of 256 bytes", longest);
    WITH("identifier", "a newline in the identifier", "a\nb");
    WITH("identifier", "a DEL in the identifier", "a\177b");
    WITH("Info.plist", "an empty Info.plist", "a.b", .info_plist = wrong);
    WITH("requirements", "a length field one too large", "a.b", .requirements = wrong, .requirements_len = 12);
    WITH("requirements", "a length field one too small", "a.b", .requirements = empty_requirements, .requirements_len = 13);
    WITH("requirements", "another blob", "a.b", .requirements = other, .requirements_len = 12);
    WITH("requirements", "no count", "a.b", .requirements = uncounted, .requirements_len = 8);
    WITH("requirements", "no whole header", "a.b", .requirements = empty_requirements, .requirements_len = 4);
    WITH("4 GiB", "a signature that ends past 4 GiB", "a.b", .room = 0xffffff00u);
    WITH("4 GiB", "room that would wrap", "a.b", .room = (size_t)-1);
#undef WITH
    longest[MCS_ID_MAX] = 0;
    { mcs_params p = { longest }; outcome o = sign(b, size, &p); check_signed(&o, &p, "an identifier of 255 bytes"); free(o.b); }
    free(b);
}

int main(void) {
    setvbuf(stdout, NULL, _IONBF, 0);   /* a crash keeps what was said before it */
    sha1_vectors();
    requirement_identifier();
    build_layout();
    build_dual();
    build_arm64();
    build_room();
    build_is_deterministic();
    read_valid();
    read_longest_identifier();
    read_sha256_alone();
    read_stale();
    read_coverage();
    read_page_size();
    read_identifier();
    read_unsupported();
    read_index();
    read_hand_written();
    read_certificate();
    read_place();
    read_hostile_fields();
    read_flipped_bytes();
    sign_images();
    sign_fills_a_page();
    sign_describes_arm64();
    read_arm64();
    read_arm64_hostile();
    sign_keeps_the_rest();
    sign_grows();
    sign_keeps_a_stamp();
    sign_binds_an_embedded_plist();
    sign_counts_what_it_drops();
    sign_replaces();
    sign_refuses_images();
    sign_refuses_uncounted_commands();
    sign_refuses_ranges_that_wrap();
    sign_survives_any_field();
    sign_wants_its_place();
    sign_refuses_parameters();
    if (fails) { printf("%d failure(s)\n", fails); return 1; }
    printf("codesig: ok\n");
    return 0;
}
