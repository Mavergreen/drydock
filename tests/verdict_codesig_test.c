/*
 * tests/verdict_codesig_test.c -- which CodeDirectory shapes the verdict's code-signature check recognises, and how
 * it reads one from a signature's bytes.
 *
 * The recognised shapes are every one measured on the Apple-signed images of reference/loads/floor.tsv present on
 * a 10.9.5 host: CodeDirectory version 0x20100 (all but one) or 0x20200 (iTunesAccess), SHA-1 (hash type 1),
 * 4096-byte pages (page_log2 12), one CodeDirectory. What `-Wl,-adhoc_codesign` writes, version 0x20400 with
 * SHA-256 (hash type 2), is not among them. `drydock-codesign sign` writes a SHA-1 directory with one SHA-256
 * alternate, which is recognised too: 10.9.5 enforces it by the first (tests/codesig_host_test.sh).
 */
#include "verdict/checks.h"

#include <stdint.h>
#include <stdio.h>
#include <string.h>

static int fails = 0;

static void expect_recognised(const char *name, vd_cd_shape s, int want) {
    int got = vd_codesig_recognised(&s);
    if (got == want) printf("PASS %s: %d\n", name, got);
    else { printf("FAIL %s: got %d, wanted %d\n", name, got, want); fails++; }
}

static void be32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v >> 24); p[1] = (uint8_t)(v >> 16); p[2] = (uint8_t)(v >> 8); p[3] = (uint8_t)v;
}

/* A SuperBlob of NCD CodeDirectories, the first at slot 0 and the rest at 0x1000 on, each 44 bytes, plus one
 * requirements blob (slot 2) that is not a CodeDirectory. Returns its length. */
static size_t superblob(uint8_t *b, size_t ncd, uint32_t version, uint8_t hash_type, uint8_t page_log2) {
    size_t count = ncd + 1, off = 12 + 8 * count;
    memset(b, 0, 1024);
    be32(b, 0xfade0cc0);
    be32(b + 8, (uint32_t)count);
    be32(b + 12, 2);
    be32(b + 16, (uint32_t)off);
    be32(b + off, 0xfade0c01);
    be32(b + off + 4, 12);
    off += 12;
    for (size_t i = 0; i < ncd; i++) {
        be32(b + 20 + 8 * i, i ? 0x1000 + (uint32_t)i - 1 : 0);
        be32(b + 24 + 8 * i, (uint32_t)off);
        be32(b + off, 0xfade0c02);
        be32(b + off + 4, 44);
        be32(b + off + 8, version);
        b[off + 37] = hash_type;
        b[off + 39] = page_log2;
        off += 44;
    }
    be32(b + 4, (uint32_t)off);
    return off;
}

static void expect_shape(const char *name, const uint8_t *b, size_t n, int want_rc, vd_cd_shape want) {
    vd_cd_shape s;
    memset(&s, 0xa5, sizeof s);
    int rc = vd_codesig_shape(b, n, &s);
    if (rc != want_rc || (rc == 0 && memcmp(&s, &want, sizeof s))) {
        printf("FAIL %s: rc %d (wanted %d), version 0x%x hash %u page_log2 %u ncd %u\n", name, rc, want_rc, s.version,
               s.hash_type, s.page_log2, s.ncd);
        fails++;
    } else
        printf("PASS %s\n", name);
}

int main(void) {
    expect_recognised("measured: 0x20100 sha1 4K one", (vd_cd_shape){ 0x20100, 1, 12, 1, 0, 0 }, 1);
    expect_recognised("measured: 0x20200 sha1 4K one", (vd_cd_shape){ 0x20200, 1, 12, 1, 0, 0 }, 1);
    expect_recognised("adhoc_codesign: 0x20400 sha256 4K one", (vd_cd_shape){ 0x20400, 2, 12, 1, 0, 0 }, 0);
    expect_recognised("0x20100 sha256", (vd_cd_shape){ 0x20100, 2, 12, 1, 0, 0 }, 0);
    expect_recognised("0x20100 sha1 16K pages", (vd_cd_shape){ 0x20100, 1, 14, 1, 0, 0 }, 0);
    expect_recognised("0x20100 sha1 two directories", (vd_cd_shape){ 0x20100, 1, 12, 2, 0, 0 }, 0);
    expect_recognised("0x20500 sha1", (vd_cd_shape){ 0x20500, 1, 12, 1, 0, 0 }, 0);
    expect_recognised("drydock-codesign: sha1, one sha256 beside it", (vd_cd_shape){ 0x20100, 1, 12, 2, 2, 12 }, 1);
    expect_recognised("sha256 first, sha1 beside it", (vd_cd_shape){ 0x20100, 2, 12, 2, 1, 12 }, 0);
    expect_recognised("sha1, sha1 beside it", (vd_cd_shape){ 0x20100, 1, 12, 2, 1, 12 }, 0);
    expect_recognised("sha1, two sha256 beside it", (vd_cd_shape){ 0x20100, 1, 12, 3, 2, 12 }, 0);
    expect_recognised("sha1, one sha256 of 16K pages beside it", (vd_cd_shape){ 0x20100, 1, 12, 2, 2, 14 }, 0);
    expect_recognised("0x20200 sha1, one sha256 beside it", (vd_cd_shape){ 0x20200, 1, 12, 2, 2, 12 }, 0);
    expect_recognised("nothing read", (vd_cd_shape){ 0, 0, 0, 0, 0, 0 }, 0);

    uint8_t b[1024];
    size_t n = superblob(b, 1, 0x20100, 1, 12);
    expect_shape("read: one directory", b, n, 0, (vd_cd_shape){ 0x20100, 1, 12, 1, 0, 0 });
    n = superblob(b, 3, 0x20400, 2, 12);
    b[n - 44 + 37] = 1;         /* the second alternate, which the shape leaves out */
    expect_shape("read: three directories, the first's shape", b, n, 0, (vd_cd_shape){ 0x20400, 2, 12, 3, 2, 12 });
    n = superblob(b, 2, 0x20100, 1, 12);
    b[n - 44 + 37] = 2;
    b[n - 44 + 39] = 14;
    expect_shape("read: two directories, each its own shape", b, n, 0, (vd_cd_shape){ 0x20100, 1, 12, 2, 2, 14 });
    be32(b + 20, 0x1000);       /* the same two, the alternate first in the index */
    be32(b + 28, 0);
    expect_shape("read: slot 0 after its alternate", b, n, 0, (vd_cd_shape){ 0x20100, 2, 14, 2, 1, 12 });
    n = superblob(b, 1, 0x20100, 1, 12);
    expect_shape("refused: cut inside the directory", b, n - 1, -1, (vd_cd_shape){ 0, 0, 0, 0, 0, 0 });
    n = superblob(b, 0, 0x20100, 1, 12);
    expect_shape("refused: no directory", b, n, -1, (vd_cd_shape){ 0, 0, 0, 0, 0, 0 });
    n = superblob(b, 1, 0x20100, 1, 12);
    be32(b + 8, 0x10000000);
    expect_shape("refused: an index past the blob", b, n, -1, (vd_cd_shape){ 0, 0, 0, 0, 0, 0 });
    n = superblob(b, 1, 0x20100, 1, 12);
    be32(b, 0xfade0cc1);
    expect_shape("refused: not a SuperBlob", b, n, -1, (vd_cd_shape){ 0, 0, 0, 0, 0, 0 });
    n = superblob(b, 1, 0x20100, 1, 12);
    be32(b + 24, 0xfffffff0);
    expect_shape("refused: a directory offset past the blob", b, n, -1, (vd_cd_shape){ 0, 0, 0, 0, 0, 0 });
    expect_shape("refused: empty", b, 0, -1, (vd_cd_shape){ 0, 0, 0, 0, 0, 0 });

    if (fails) { printf("verdict_codesig_test: %d failure(s)\n", fails); return 1; }
    printf("PASS: verdict_codesig_test\n");
    return 0;
}
