/* tests/patch_mkbsdiff.c -- build a minimal synthetic single-triple BSDIFF40
 * file from OLD and NEW for patch_cli_test.sh and patch_set_equivalence_test.sh.
 * Not a general diff tool; emits one diff block over min(|OLD|,|NEW|) and an
 * extra block for any trailing growth. */
#include "bzlib.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

void bz_internal_error(int errcode) { (void)errcode; abort(); }

static void put_u64le(uint8_t *p, uint64_t v) {
    int i;
    for (i = 0; i < 8; i++) p[i] = (uint8_t)((v >> (8 * i)) & 0xffu);
}

static uint8_t *slurp(const char *path, size_t *len_out) {
    FILE *f = fopen(path, "rb");
    size_t cap = 4096, n = 0;
    uint8_t *b;
    if (!f) { perror(path); exit(2); }
    b = malloc(cap);
    if (!b) abort();
    for (;;) {
        size_t got;
        if (n == cap) { cap *= 2; b = realloc(b, cap); if (!b) abort(); }
        got = fread(b + n, 1, cap - n, f);
        n += got;
        if (!got) break;
    }
    if (ferror(f)) { perror(path); exit(2); }
    fclose(f);
    *len_out = n;
    return b;
}

static uint8_t *bz_comp(const uint8_t *src, size_t len, size_t *out_len) {
    unsigned int dlen = (unsigned int)(len + len / 100u + 600u);
    uint8_t *dst = malloc(dlen);
    int rc;
    if (!dst) abort();
    rc = BZ2_bzBuffToBuffCompress((char *)dst, &dlen, (char *)src, (unsigned int)len, 1, 0, 30);
    if (rc != BZ_OK) { fprintf(stderr, "BZ2 compress failed: %d\n", rc); exit(2); }
    *out_len = dlen;
    return dst;
}

int main(int argc, char **argv) {
    size_t olen, nlen, dlen, elen, cl, dl, el, i;
    uint8_t *ob, *nb, *diff, *cb, *db, *eb, ctrl[24];
    FILE *out;
    uint8_t hdr[32];

    if (argc != 4) {
        fprintf(stderr, "usage: patch_mkbsdiff OLD NEW OUT\n");
        return 2;
    }
    ob = slurp(argv[1], &olen);
    nb = slurp(argv[2], &nlen);
    dlen = olen < nlen ? olen : nlen;
    elen = nlen > dlen ? nlen - dlen : 0;
    diff = malloc(dlen ? dlen : 1);
    if (!diff) abort();
    for (i = 0; i < dlen; i++) diff[i] = (uint8_t)(nb[i] - ob[i]);
    memset(ctrl, 0, sizeof ctrl);
    put_u64le(ctrl, (uint64_t)dlen);
    put_u64le(ctrl + 8, (uint64_t)elen);
    put_u64le(ctrl + 16, 0);
    cb = bz_comp(ctrl, 24, &cl);
    db = bz_comp(diff, dlen, &dl);
    eb = bz_comp(elen ? nb + dlen : (const uint8_t *)"", elen, &el);
    memcpy(hdr, "BSDIFF40", 8);
    put_u64le(hdr + 8, cl);
    put_u64le(hdr + 16, dl);
    put_u64le(hdr + 24, nlen);
    out = fopen(argv[3], "wb");
    if (!out || fwrite(hdr, 1, 32, out) != 32 ||
        fwrite(cb, 1, cl, out) != cl ||
        fwrite(db, 1, dl, out) != dl ||
        fwrite(eb, 1, el, out) != el ||
        fclose(out) != 0) {
        perror(argv[3]);
        return 2;
    }
    free(ob); free(nb); free(diff); free(cb); free(db); free(eb);
    return 0;
}
