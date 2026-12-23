/*
 * tests/inflate_test.c -- the vendored puff and src/gz.c: the committed gzip
 * fixture (printf 'hello, puff\n' | gzip -9n) decodes to its text, and
 * mgz_gunzip rejects what does not match its trailer.
 */
#include "gz.h"
#include "puff.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int fails = 0;
#define CHECK(cond, msg, ...) do { if (!(cond)) { \
    printf("FAIL: " msg "\n", ##__VA_ARGS__); fails++; } } while (0)

static const char *HELLO = "hello, puff\n";

static uint8_t *slurp(const char *path, size_t *n) {
    FILE *f = fopen(path, "rb");
    uint8_t *b;
    long len;
    if (!f) { printf("FAIL: cannot open %s\n", path); exit(1); }
    fseek(f, 0, SEEK_END);
    len = ftell(f);
    fseek(f, 0, SEEK_SET);
    b = malloc((size_t)len);
    if (fread(b, 1, (size_t)len, f) != (size_t)len) exit(1);
    fclose(f);
    *n = (size_t)len;
    return b;
}

static uint32_t le32(const uint8_t *p) {
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

static void test_crc32(void) {
    CHECK(mgz_crc32(0, (const uint8_t *)"123456789", 9) == 0xcbf43926u, "crc32 of the check string");
    CHECK(mgz_crc32(mgz_crc32(0, (const uint8_t *)"1234", 4), (const uint8_t *)"56789", 5) == 0xcbf43926u,
          "crc32 chains");
    CHECK(mgz_crc32(0, NULL, 0) == 0, "crc32 of nothing is 0");
}

static void test_puff_directly(const uint8_t *gz, size_t n) {
    unsigned char dest[64];
    unsigned long dlen = sizeof dest, slen = (unsigned long)(n - 18);
    int rc = puff(dest, &dlen, gz + 10, &slen);
    CHECK(rc == 0, "puff returned %d", rc);
    CHECK(dlen == strlen(HELLO) && memcmp(dest, HELLO, dlen) == 0, "puff output is the text");
    CHECK(mgz_crc32(0, dest, dlen) == le32(gz + n - 8), "puff output matches the trailer's CRC-32");
    CHECK(le32(gz + n - 4) == dlen, "the trailer's ISIZE is the length");
}

static void test_gunzip(const uint8_t *gz, size_t n) {
    uint8_t *out = NULL, *bad;
    size_t outn = 0, i;
    int rc = mgz_gunzip(gz, n, &out, &outn);
    CHECK(rc == 0 && outn == strlen(HELLO) && memcmp(out, HELLO, outn) == 0, "gunzip of the fixture (rc %d)", rc);
    free(out);

    bad = malloc(n + 1);
    memcpy(bad, gz, n);
    bad[n - 8] ^= 1;
    CHECK(mgz_gunzip(bad, n, &out, &outn) < 0, "a corrupted CRC is rejected");
    memcpy(bad, gz, n);
    bad[n - 4] ^= 1;
    CHECK(mgz_gunzip(bad, n, &out, &outn) < 0, "a corrupted ISIZE is rejected");
    memcpy(bad, gz, n);
    bad[0] = 0;
    CHECK(mgz_gunzip(bad, n, &out, &outn) < 0, "a bad magic is rejected");
    for (i = 0; i < n; i++)
        CHECK(mgz_gunzip(gz, i, &out, &outn) < 0, "a copy truncated to %zu bytes is rejected", i);
    memcpy(bad, gz, n);
    bad[n] = 0;
    CHECK(mgz_gunzip(bad, n + 1, &out, &outn) < 0, "a byte after the member is rejected");
    free(bad);
}

static void test_optional_header_fields(const uint8_t *gz, size_t n) {
    /* FEXTRA (xlen 3), FNAME "a", FCOMMENT "bc" and FHCRC, built by hand around the fixture's body. */
    static const uint8_t extra[] = { 3, 0, 'x', 'y', 'z' };
    size_t body = n - 10, m = 0, h;
    uint8_t *g = malloc(n + 64), *out = NULL;
    size_t outn = 0;
    uint32_t hc;
    int rc;
    memcpy(g, gz, 10);
    g[3] = 0x02 | 0x04 | 0x08 | 0x10;
    m = 10;
    memcpy(g + m, extra, sizeof extra); m += sizeof extra;
    g[m++] = 'a'; g[m++] = 0;
    g[m++] = 'b'; g[m++] = 'c'; g[m++] = 0;
    hc = mgz_crc32(0, g, m);
    g[m++] = (uint8_t)hc; g[m++] = (uint8_t)(hc >> 8);
    h = m;
    memcpy(g + m, gz + 10, body);
    m += body;
    rc = mgz_gunzip(g, m, &out, &outn);
    CHECK(rc == 0 && outn == strlen(HELLO) && memcmp(out, HELLO, outn) == 0, "gunzip with every optional field (rc %d)", rc);
    free(out);
    g[h - 1] ^= 1;
    CHECK(mgz_gunzip(g, m, &out, &outn) < 0, "a bad header CRC is rejected");
    g[h - 1] ^= 1;
    g[3] |= 0x20;
    CHECK(mgz_gunzip(g, m, &out, &outn) < 0, "a reserved flag is rejected");
    free(g);
}

int main(int argc, char **argv) {
    size_t n;
    uint8_t *gz = slurp(argc > 1 ? argv[1] : "tests/fixtures/inflate/hello.gz", &n);
    test_crc32();
    test_puff_directly(gz, n);
    test_gunzip(gz, n);
    test_optional_header_fields(gz, n);
    free(gz);
    if (!fails) printf("inflate_test OK\n");
    return fails ? 1 : 0;
}
