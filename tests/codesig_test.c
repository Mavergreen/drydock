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

int main(void) {
    sha1_vectors();
    requirement_identifier();
    build_layout();
    build_dual();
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
    if (fails) { printf("%d failure(s)\n", fails); return 1; }
    printf("codesig: ok\n");
    return 0;
}
