/* tests/patch_delta_test.c -- dp_materialize over synthetic BSDIFF40, replace, and add cases. */
#include "patch_delta.h"
#include "sha256hex.h"
#include "bzlib.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int fails;
#define CHECK(c) do { if (!(c)) { fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #c); fails++; } } while (0)

static void put_u64le(uint8_t *p, uint64_t v) {
    int i;
    for (i = 0; i < 8; i++) p[i] = (uint8_t)((v >> (8 * i)) & 0xffu);
}

static void put_offt(uint8_t *p, int64_t v) {
    uint64_t mag;
    int neg = 0;
    if (v < 0) { neg = 1; mag = (uint64_t)(-(v + 1)) + 1u; }
    else mag = (uint64_t)v;
    put_u64le(p, mag);
    if (neg) p[7] |= 0x80u;
}

static uint8_t *bz_compress(const uint8_t *src, size_t len, int level, size_t *out_len) {
    unsigned int dlen = (unsigned int)(len + len / 100u + 600u);
    uint8_t *dst = malloc(dlen);
    int rc;
    if (!dst) abort();
    rc = BZ2_bzBuffToBuffCompress((char *)dst, &dlen, (char *)src, (unsigned int)len, level, 0, 30);
    if (rc != BZ_OK) { fprintf(stderr, "compress failed: %d\n", rc); abort(); }
    *out_len = dlen;
    return dst;
}

typedef struct {
    int64_t diff_n, extra_n, seek_n;
} triple;

static uint8_t *make_bsdiff(const triple *ts, int nts,
                            const uint8_t *diff_raw, size_t diff_raw_len,
                            const uint8_t *extra_raw, size_t extra_raw_len,
                            uint64_t new_len, int level,
                            size_t *out_len, size_t *ctrl_c_off, size_t *diff_c_off, size_t *extra_c_off) {
    size_t ctrl_raw_len = (size_t)nts * 24u;
    uint8_t *ctrl_raw = malloc(ctrl_raw_len ? ctrl_raw_len : 1);
    uint8_t *cb, *db, *eb, *blob;
    size_t cl, dl, el, total;
    int i;
    if (!ctrl_raw) abort();
    for (i = 0; i < nts; i++) {
        put_offt(ctrl_raw + (size_t)i * 24u, ts[i].diff_n);
        put_offt(ctrl_raw + (size_t)i * 24u + 8, ts[i].extra_n);
        put_offt(ctrl_raw + (size_t)i * 24u + 16, ts[i].seek_n);
    }
    cb = bz_compress(ctrl_raw, ctrl_raw_len, level, &cl);
    db = bz_compress(diff_raw, diff_raw_len, level, &dl);
    eb = bz_compress(extra_raw, extra_raw_len, level, &el);
    free(ctrl_raw);
    total = 32u + cl + dl + el;
    blob = malloc(total);
    if (!blob) abort();
    memcpy(blob, "BSDIFF40", 8);
    put_u64le(blob + 8, cl);
    put_u64le(blob + 16, dl);
    put_u64le(blob + 24, new_len);
    memcpy(blob + 32, cb, cl);
    memcpy(blob + 32 + cl, db, dl);
    memcpy(blob + 32 + cl + dl, eb, el);
    if (ctrl_c_off) *ctrl_c_off = 32;
    if (diff_c_off) *diff_c_off = 32 + cl;
    if (extra_c_off) *extra_c_off = 32 + cl + dl;
    free(cb); free(db); free(eb);
    *out_len = total;
    return blob;
}

static void fill_delta_op(dp_op *op, const uint8_t *base, size_t base_len,
                          const uint8_t *res, size_t res_len,
                          const uint8_t *fwd, size_t fwd_len,
                          const uint8_t *rev, size_t rev_len) {
    memset(op, 0, sizeof *op);
    op->id = "op-delta";
    op->target = "/usr/lib/synthetic.dylib";
    op->kind = DP_OP_DELTA;
    op->base_bytes = base_len;
    op->result_bytes = res_len;
    dd_sha256_hex(base, base_len, op->base);
    dd_sha256_hex(res, res_len, op->result);
    op->fwd.present = 1;
    op->fwd.name = "fwd.bsdiff";
    op->fwd.bytes = fwd_len;
    dd_sha256_hex(fwd, fwd_len, op->fwd.sha256);
    if (rev) {
        op->rev.present = 1;
        op->rev.name = "rev.bsdiff";
        op->rev.bytes = rev_len;
        dd_sha256_hex(rev, rev_len, op->rev.sha256);
    }
}

typedef struct {
    unsigned calls, fail_at;
    size_t live;
} fault_ctx;

static void *fault_alloc(void *ctx, size_t n, size_t size) {
    fault_ctx *fc = ctx;
    void *p;
    if (++fc->calls == fc->fail_at) return NULL;
    p = calloc(n, size);
    if (p) fc->live++;
    return p;
}

static void fault_free(void *ctx, void *p) {
    fault_ctx *fc = ctx;
    if (p) {
        if (!fc->live) abort();
        fc->live--;
        free(p);
    }
}

static void test_expand_contract_equal_and_reverse(void) {
    /* Synthetic non-Apple images: 200 -> 260 (expand), 260 -> 200 (contract), 200 -> 200 (equal). */
    uint8_t base[200], expanded[260], equal_res[200];
    uint8_t diff_f[200], extra_f[60], diff_r[200], diff_e[200];
    size_t i, fl, rl, el, out_len = 0;
    uint8_t *fwd, *rev, *eq, *out = NULL;
    dp_op op;
    char err[256];
    triple tf[1] = { { 200, 60, 0 } };
    triple tr[1] = { { 200, 0, 0 } };

    for (i = 0; i < sizeof base; i++) base[i] = (uint8_t)((i * 13u + 7u) & 0xffu);
    for (i = 0; i < 200; i++) {
        expanded[i] = (uint8_t)(base[i] ^ 0x5au);
        equal_res[i] = (uint8_t)(base[i] + 3u);
        diff_f[i] = (uint8_t)(expanded[i] - base[i]);
        diff_r[i] = (uint8_t)(base[i] - expanded[i]);
        diff_e[i] = 3u;
    }
    for (i = 0; i < 60; i++) extra_f[i] = (uint8_t)(0xa0u + i);
    memcpy(expanded + 200, extra_f, 60);

    fwd = make_bsdiff(tf, 1, diff_f, 200, extra_f, 60, 260, 9, &fl, NULL, NULL, NULL);
    rev = make_bsdiff(tr, 1, diff_r, 200, (const uint8_t *)"", 0, 200, 9, &rl, NULL, NULL, NULL);
    fill_delta_op(&op, base, 200, expanded, 260, fwd, fl, rev, rl);

    /* Forward expansion using BZh9 with approved small=1 defaults (3 MiB/stream, 8 MiB total). */
    CHECK(dp_materialize(&op, DP_DIR_FORWARD, base, 200, fwd, fl, NULL, &out, &out_len, err, sizeof err) == 0);
    CHECK(out && out_len == 260 && !memcmp(out, expanded, 260));
    free(out); out = NULL;

    /* Exact reverse contraction back to base. */
    CHECK(dp_materialize(&op, DP_DIR_REVERSE, expanded, 260, rev, rl, NULL, &out, &out_len, err, sizeof err) == 0);
    CHECK(out && out_len == 200 && !memcmp(out, base, 200));
    free(out); out = NULL;

    /* Equal length with negative seek test. */
    {
        uint8_t diff_s[200];
        triple ts[2] = { { 100, 0, -50 }, { 100, 0, 0 } };
        uint8_t res_s[200];
        size_t sl;
        uint8_t *sb;
        for (i = 0; i < 100; i++) {
            res_s[i] = (uint8_t)(base[i] + 1u);
            res_s[100 + i] = (uint8_t)(base[50 + i] + 2u);
            diff_s[i] = 1u;
            diff_s[100 + i] = 2u;
        }
        sb = make_bsdiff(ts, 2, diff_s, 200, (const uint8_t *)"", 0, 200, 1, &sl, NULL, NULL, NULL);
        fill_delta_op(&op, base, 200, res_s, 200, sb, sl, sb, sl);
        CHECK(dp_materialize(&op, DP_DIR_FORWARD, base, 200, sb, sl, NULL, &out, &out_len, err, sizeof err) == 0);
        CHECK(out && out_len == 200 && !memcmp(out, res_s, 200));
        free(out); out = NULL;
        free(sb);
    }

    eq = make_bsdiff(tr, 1, diff_e, 200, (const uint8_t *)"", 0, 200, 1, &el, NULL, NULL, NULL);
    fill_delta_op(&op, base, 200, equal_res, 200, eq, el, eq, el);
    CHECK(dp_materialize(&op, DP_DIR_FORWARD, base, 200, eq, el, NULL, &out, &out_len, err, sizeof err) == 0);
    CHECK(out && out_len == 200 && !memcmp(out, equal_res, 200));
    free(out); out = NULL;

    /* Allocation-failure fault injection across every bzalloc site (0 leaks, rc == 2). */
    {
        fault_ctx fc;
        dp_delta_opts opts;
        unsigned site, total_sites;
        memset(&fc, 0, sizeof fc);
        memset(&opts, 0, sizeof opts);
        opts.alloc = fault_alloc;
        opts.dealloc = fault_free;
        opts.ctx = &fc;
        CHECK(dp_materialize(&op, DP_DIR_FORWARD, base, 200, fwd, fl, &opts, &out, &out_len, err, sizeof err) == 1);
        /* Re-run with matching fwd op to count exact allocation sites. */
        fill_delta_op(&op, base, 200, expanded, 260, fwd, fl, rev, rl);
        memset(&fc, 0, sizeof fc);
        CHECK(dp_materialize(&op, DP_DIR_FORWARD, base, 200, fwd, fl, &opts, &out, &out_len, err, sizeof err) == 0);
        CHECK(fc.live == 0 && fc.calls > 0);
        free(out); out = NULL;
        total_sites = fc.calls;
        for (site = 1; site <= total_sites; site++) {
            memset(&fc, 0, sizeof fc);
            fc.fail_at = site;
            CHECK(dp_materialize(&op, DP_DIR_FORWARD, base, 200, fwd, fl, &opts, &out, &out_len, err, sizeof err) == 2);
            CHECK(out == NULL && out_len == 0 && fc.live == 0);
        }
    }

    free(fwd); free(rev); free(eq);
}

static void test_replace_and_add(void) {
    uint8_t oldb[32], newb[48], *out = NULL;
    size_t i, out_len = 0;
    dp_op op;
    char err[256];

    for (i = 0; i < 32; i++) oldb[i] = (uint8_t)i;
    for (i = 0; i < 48; i++) newb[i] = (uint8_t)(0xf0u - i);

    /* replace forward + reverse */
    memset(&op, 0, sizeof op);
    op.kind = DP_OP_REPLACE;
    op.base_bytes = 32; op.result_bytes = 48;
    dd_sha256_hex(oldb, 32, op.base);
    dd_sha256_hex(newb, 48, op.result);
    op.fwd.present = 1; op.fwd.bytes = 48; dd_sha256_hex(newb, 48, op.fwd.sha256);
    op.rev.present = 1; op.rev.bytes = 32; dd_sha256_hex(oldb, 32, op.rev.sha256);
    CHECK(dp_materialize(&op, DP_DIR_FORWARD, oldb, 32, newb, 48, NULL, &out, &out_len, err, sizeof err) == 0);
    CHECK(out && out_len == 48 && !memcmp(out, newb, 48));
    free(out); out = NULL;
    CHECK(dp_materialize(&op, DP_DIR_REVERSE, newb, 48, oldb, 32, NULL, &out, &out_len, err, sizeof err) == 0);
    CHECK(out && out_len == 32 && !memcmp(out, oldb, 32));
    free(out); out = NULL;

    /* add forward succeeds; reverse or non-NULL input refused */
    memset(&op, 0, sizeof op);
    op.kind = DP_OP_ADD;
    op.base_absent = 1; op.result_bytes = 48;
    dd_sha256_hex(newb, 48, op.result);
    op.fwd.present = 1; op.fwd.bytes = 48; dd_sha256_hex(newb, 48, op.fwd.sha256);
    CHECK(dp_materialize(&op, DP_DIR_FORWARD, NULL, 0, newb, 48, NULL, &out, &out_len, err, sizeof err) == 0);
    CHECK(out && out_len == 48 && !memcmp(out, newb, 48));
    free(out); out = NULL;
    CHECK(dp_materialize(&op, DP_DIR_REVERSE, NULL, 0, newb, 48, NULL, &out, &out_len, err, sizeof err) == 1);
    CHECK(dp_materialize(&op, DP_DIR_FORWARD, oldb, 32, newb, 48, NULL, &out, &out_len, err, sizeof err) == 1);
}

static void test_refusals_and_caps(void) {
    uint8_t base[64], res[64], diff[64], *out = NULL, *blob, *bad;
    size_t i, bl, out_len = 0, coff, doff, eoff;
    dp_op op;
    char err[256];
    triple t1[1] = { { 64, 0, 0 } };

    for (i = 0; i < 64; i++) { base[i] = (uint8_t)i; res[i] = (uint8_t)(i + 5u); diff[i] = 5u; }
    blob = make_bsdiff(t1, 1, diff, 64, (const uint8_t *)"", 0, 64, 9, &bl, &coff, &doff, &eoff);
    fill_delta_op(&op, base, 64, res, 64, blob, bl, blob, bl);

    /* Wrong input digest */
    {
        uint8_t wbase[64];
        memcpy(wbase, base, 64); wbase[0] ^= 1;
        CHECK(dp_materialize(&op, DP_DIR_FORWARD, wbase, 64, blob, bl, NULL, &out, &out_len, err, sizeof err) == 1);
        CHECK(out == NULL && out_len == 0);
    }

    /* Wrong payload hash */
    {
        dp_op wop = op;
        wop.fwd.sha256[0] = (wop.fwd.sha256[0] == '0') ? '1' : '0';
        CHECK(dp_materialize(&op, DP_DIR_FORWARD, base, 64, blob, bl, NULL, &out, &out_len, err, sizeof err) == 0);
        free(out); out = NULL;
        CHECK(dp_materialize(&wop, DP_DIR_FORWARD, base, 64, blob, bl, NULL, &out, &out_len, err, sizeof err) == 1);
    }

    /* Wrong end digest */
    {
        dp_op wop = op;
        wop.result[0] = (wop.result[0] == '0') ? '1' : '0';
        CHECK(dp_materialize(&wop, DP_DIR_FORWARD, base, 64, blob, bl, NULL, &out, &out_len, err, sizeof err) == 1);
    }

    /* Truncated payload */
    {
        dp_op wop = op;
        wop.fwd.bytes = bl - 1;
        dd_sha256_hex(blob, bl - 1, wop.fwd.sha256);
        CHECK(dp_materialize(&wop, DP_DIR_FORWARD, base, 64, blob, bl - 1, NULL, &out, &out_len, err, sizeof err) == 1);
    }

    /* Concatenated bzip2 stream appended to extra sub-stream */
    {
        size_t e_len = bl - eoff;
        size_t c_bl = bl + e_len;
        bad = malloc(c_bl);
        if (!bad) abort();
        memcpy(bad, blob, bl);
        memcpy(bad + bl, blob + eoff, e_len);
        fill_delta_op(&op, base, 64, res, 64, bad, c_bl, bad, c_bl);
        CHECK(dp_materialize(&op, DP_DIR_FORWARD, base, 64, bad, c_bl, NULL, &out, &out_len, err, sizeof err) == 1);
        CHECK(strstr(err, "trailing") != NULL || strstr(err, "concatenated") != NULL);
        free(bad);
    }

    /* Trailing garbage byte inside extra slice */
    {
        size_t c_bl = bl + 1;
        bad = malloc(c_bl);
        if (!bad) abort();
        memcpy(bad, blob, bl);
        bad[bl] = 0x00;
        fill_delta_op(&op, base, 64, res, 64, bad, c_bl, bad, c_bl);
        CHECK(dp_materialize(&op, DP_DIR_FORWARD, base, 64, bad, c_bl, NULL, &out, &out_len, err, sizeof err) == 1);
        free(bad);
    }

    /* Invalid declared new_len in header */
    {
        bad = malloc(bl);
        if (!bad) abort();
        memcpy(bad, blob, bl);
        put_u64le(bad + 24, 65);
        fill_delta_op(&op, base, 64, res, 64, bad, bl, bad, bl);
        CHECK(dp_materialize(&op, DP_DIR_FORWARD, base, 64, bad, bl, NULL, &out, &out_len, err, sizeof err) == 1);
        free(bad);
    }

    /* Negative zero in control triple */
    {
        uint8_t ctrl_nz[24];
        uint8_t *cb, *db, *eb, *nzb;
        size_t cl, dl, el, tot;
        memset(ctrl_nz, 0, sizeof ctrl_nz);
        put_offt(ctrl_nz, 64);
        ctrl_nz[23] = 0x80u; /* -0 seek */
        cb = bz_compress(ctrl_nz, 24, 1, &cl);
        db = bz_compress(diff, 64, 1, &dl);
        eb = bz_compress((const uint8_t *)"", 0, 1, &el);
        tot = 32 + cl + dl + el;
        nzb = malloc(tot);
        if (!nzb) abort();
        memcpy(nzb, "BSDIFF40", 8);
        put_u64le(nzb + 8, cl); put_u64le(nzb + 16, dl); put_u64le(nzb + 24, 64);
        memcpy(nzb + 32, cb, cl); memcpy(nzb + 32 + cl, db, dl); memcpy(nzb + 32 + cl + dl, eb, el);
        fill_delta_op(&op, base, 64, res, 64, nzb, tot, nzb, tot);
        CHECK(dp_materialize(&op, DP_DIR_FORWARD, base, 64, nzb, tot, NULL, &out, &out_len, err, sizeof err) == 1);
        CHECK(strstr(err, "negative zero") != NULL);
        free(cb); free(db); free(eb); free(nzb);
    }

    /* Incomplete output (control sums to 60 < 64) */
    {
        triple tshort[1] = { { 60, 0, 0 } };
        size_t sl;
        uint8_t *sb = make_bsdiff(tshort, 1, diff, 60, (const uint8_t *)"", 0, 64, 1, &sl, NULL, NULL, NULL);
        fill_delta_op(&op, base, 64, res, 64, sb, sl, sb, sl);
        CHECK(dp_materialize(&op, DP_DIR_FORWARD, base, 64, sb, sl, NULL, &out, &out_len, err, sizeof err) == 1);
        free(sb);
    }

    /* Extra leftover decoded diff byte */
    {
        size_t sl;
        uint8_t diff65[65];
        uint8_t *sb;
        memset(diff65, 5, 65);
        sb = make_bsdiff(t1, 1, diff65, 65, (const uint8_t *)"", 0, 64, 1, &sl, NULL, NULL, NULL);
        fill_delta_op(&op, base, 64, res, 64, sb, sl, sb, sl);
        CHECK(dp_materialize(&op, DP_DIR_FORWARD, base, 64, sb, sl, NULL, &out, &out_len, err, sizeof err) == 1);
        free(sb);
    }

    /* Control decoded cap breach */
    {
        dp_delta_opts opts;
        memset(&opts, 0, sizeof opts);
        opts.ctrl_cap = 23;
        fill_delta_op(&op, base, 64, res, 64, blob, bl, blob, bl);
        CHECK(dp_materialize(&op, DP_DIR_FORWARD, base, 64, blob, bl, &opts, &out, &out_len, err, sizeof err) == 1);
    }

    /* Decoder per-stream cap breach (BZh9 small=1 needs ~2.21 MiB -> 1 MiB cap refuses with rc 1) */
    {
        dp_delta_opts opts;
        memset(&opts, 0, sizeof opts);
        opts.stream_cap = 1024u * 1024u;
        opts.total_cap = 8u * 1024u * 1024u;
        fill_delta_op(&op, base, 64, res, 64, blob, bl, blob, bl);
        CHECK(dp_materialize(&op, DP_DIR_FORWARD, base, 64, blob, bl, &opts, &out, &out_len, err, sizeof err) == 1);
    }

    free(blob);
}

int main(void) {
    test_expand_contract_equal_and_reverse();
    test_replace_and_add();
    test_refusals_and_caps();
    if (fails) { fprintf(stderr, "%d failure(s)\n", fails); return 1; }
    puts("patch_delta_test ok");
    return 0;
}
