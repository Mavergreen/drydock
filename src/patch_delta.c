#include "patch_delta.h"
#include "sha256hex.h"
#include "bzlib.h"

#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Required when vendor/bzip2 is compiled with -DBZ_NO_STDIO. */
void bz_internal_error(int errcode) {
    (void)errcode;
    abort();
}

static uint64_t read_u64le(const uint8_t *p) {
    uint64_t v = 0;
    int i;
    for (i = 0; i < 8; i++) v |= ((uint64_t)p[i]) << (8 * i);
    return v;
}

/* Strict BSDIFF40 sign-magnitude 64-bit decoder.
 * Returns 1 (positive/zero), -1 (negative), or 0 (negative zero, refused). */
static int read_offt(const uint8_t *p, uint64_t *mag_out) {
    uint64_t mag = read_u64le(p) & 0x7FFFFFFFFFFFFFFFull;
    int neg = (p[7] & 0x80u) != 0;
    if (neg && mag == 0) return 0;
    *mag_out = mag;
    return neg ? -1 : 1;
}

static int has_bz_magic(const uint8_t *p, size_t len) {
    return len >= 4 && p[0] == 'B' && p[1] == 'Z' && p[2] == 'h' && p[3] >= '1' && p[3] <= '9';
}

static void set_err(char *err, size_t errsz, const char *msg) {
    if (err && errsz) snprintf(err, errsz, "%s", msg);
}

typedef struct {
    size_t used;
    size_t cap;
    size_t live;
    int cap_hit;
    int oom_hit;
    dp_delta_opts opts;
} agg_meter;

typedef struct {
    agg_meter *agg;
    size_t used;
    size_t cap;
} stream_meter;

static void *bz_reserve(void *ctx, int n, int size) {
    stream_meter *sm = ctx;
    agg_meter *am = sm->agg;
    size_t un, us, total;
    void *p;
    if (n <= 0 || size <= 0) {
        am->cap_hit = 1;
        return NULL;
    }
    un = (size_t)n;
    us = (size_t)size;
    if (un > (sm->cap - sm->used) / us || un > (am->cap - am->used) / us) {
        am->cap_hit = 1;
        return NULL;
    }
    total = un * us;
    if (am->opts.alloc)
        p = am->opts.alloc(am->opts.ctx, un, us);
    else
        p = calloc(un, us);
    if (!p) {
        am->oom_hit = 1;
        return NULL;
    }
    sm->used += total;
    am->used += total;
    am->live++;
    return p;
}

static void bz_release(void *ctx, void *p) {
    stream_meter *sm = ctx;
    agg_meter *am = sm->agg;
    if (!p) return;
    if (!am->live) abort();
    am->live--;
    if (am->opts.dealloc)
        am->opts.dealloc(am->opts.ctx, p);
    else
        free(p);
}

typedef struct {
    const char *name;
    bz_stream zs;
    stream_meter meter;
    const uint8_t *src;
    size_t src_len;
    uint8_t buf[DP_V2_CHUNK_BYTES];
    size_t bpos;
    size_t blen;
    size_t decoded_total;
    size_t decoded_cap;
    int eof_seen;
    int active;
} sreader;

static int sreader_init(sreader *sr, const char *name, agg_meter *am,
                        const uint8_t *src, size_t src_len, size_t decoded_cap,
                        char *err, size_t errsz) {
    int rc;
    memset(sr, 0, sizeof *sr);
    sr->name = name;
    sr->meter.agg = am;
    sr->meter.cap = am->opts.stream_cap;
    sr->src = src;
    sr->src_len = src_len;
    sr->decoded_cap = decoded_cap;
    if (src_len > (size_t)UINT_MAX) {
        set_err(err, errsz, "compressed sub-stream exceeds decoder length limit");
        return 1;
    }
    sr->zs.bzalloc = bz_reserve;
    sr->zs.bzfree = bz_release;
    sr->zs.opaque = &sr->meter;
    /* Approved policy: small=1 (reduced memory mode). */
    rc = BZ2_bzDecompressInit(&sr->zs, 0, 1);
    if (rc == BZ_MEM_ERROR) {
        if (am->oom_hit) {
            set_err(err, errsz, "out of memory initializing bzip2 decoder");
            return 2;
        }
        set_err(err, errsz, "bzip2 decoder allocation cap exceeded");
        return 1;
    }
    if (rc != BZ_OK) {
        set_err(err, errsz, "failed to initialize bzip2 decoder");
        return 2;
    }
    sr->zs.next_in = (char *)src;
    sr->zs.avail_in = (unsigned int)src_len;
    sr->active = 1;
    return 0;
}

static void sreader_end(sreader *sr) {
    if (sr->active) {
        (void)BZ2_bzDecompressEnd(&sr->zs);
        sr->active = 0;
    }
}

/* 0 ok, 1 content/cap refusal, 2 OOM. */
static int sreader_fill(sreader *sr, char *err, size_t errsz) {
    unsigned int in_before;
    size_t produced;
    int rc;

    if (sr->eof_seen) return 0;
    in_before = sr->zs.avail_in;
    sr->zs.next_out = (char *)sr->buf;
    sr->zs.avail_out = (unsigned int)sizeof sr->buf;
    rc = BZ2_bzDecompress(&sr->zs);
    produced = sizeof sr->buf - (size_t)sr->zs.avail_out;
    if (produced > sr->decoded_cap - sr->decoded_total) {
        if (err && errsz) snprintf(err, errsz, "decoded %s stream exceeds cap", sr->name);
        return 1;
    }
    sr->decoded_total += produced;
    sr->bpos = 0;
    sr->blen = produced;

    if (rc == BZ_STREAM_END) {
        uint64_t total_in = (((uint64_t)sr->zs.total_in_hi32) << 32) | (uint64_t)sr->zs.total_in_lo32;
        if (sr->zs.avail_in != 0 || total_in != (uint64_t)sr->src_len) {
            if (err && errsz)
                snprintf(err, errsz, "trailing or concatenated bytes in %s bzip2 stream", sr->name);
            return 1;
        }
        sr->eof_seen = 1;
        return 0;
    }
    if (rc == BZ_OK) {
        if (sr->zs.avail_in == in_before && produced == 0) {
            if (err && errsz) snprintf(err, errsz, "truncated or stalled %s bzip2 stream", sr->name);
            return 1;
        }
        return 0;
    }
    if (rc == BZ_MEM_ERROR) {
        if (sr->meter.agg->oom_hit) {
            set_err(err, errsz, "out of memory during bzip2 decompression");
            return 2;
        }
        set_err(err, errsz, "bzip2 decoder allocation cap exceeded");
        return 1;
    }
    if (err && errsz) snprintf(err, errsz, "corrupt %s bzip2 stream", sr->name);
    return 1;
}

static int sreader_read(sreader *sr, uint8_t *dst, size_t n, char *err, size_t errsz) {
    size_t got = 0;
    while (got < n) {
        size_t avail = sr->blen - sr->bpos;
        if (avail == 0) {
            int r;
            if (sr->eof_seen) {
                if (err && errsz) snprintf(err, errsz, "truncated decoded %s stream", sr->name);
                return 1;
            }
            r = sreader_fill(sr, err, errsz);
            if (r) return r;
            avail = sr->blen - sr->bpos;
            if (avail == 0) {
                if (sr->eof_seen) {
                    if (err && errsz) snprintf(err, errsz, "truncated decoded %s stream", sr->name);
                    return 1;
                }
                continue;
            }
        }
        if (avail > n - got) avail = n - got;
        memcpy(dst + got, sr->buf + sr->bpos, avail);
        sr->bpos += avail;
        got += avail;
    }
    return 0;
}

static int sreader_finish(sreader *sr, char *err, size_t errsz) {
    if (sr->bpos < sr->blen) {
        if (err && errsz) snprintf(err, errsz, "leftover decoded bytes in %s stream", sr->name);
        return 1;
    }
    while (!sr->eof_seen) {
        int r = sreader_fill(sr, err, errsz);
        if (r) return r;
        if (sr->blen > 0) {
            if (err && errsz) snprintf(err, errsz, "leftover decoded bytes in %s stream", sr->name);
            return 1;
        }
    }
    return 0;
}

static int materialize_copy(const uint8_t *payload, size_t payload_len,
                            const char *want_pl_sha, const char *want_res_sha,
                            size_t want_res_len,
                            uint8_t **out_buf, size_t *out_len,
                            char *err, size_t errsz) {
    char got[65];
    uint8_t *buf;
    if (!payload || payload_len == 0 || payload_len > DP_V2_MAX_TARGET_BYTES) {
        set_err(err, errsz, "payload length out of bounds");
        return 1;
    }
    if (payload_len != want_res_len) {
        set_err(err, errsz, "payload length does not match expected target length");
        return 1;
    }
    dd_sha256_hex(payload, payload_len, got);
    if (strcmp(got, want_pl_sha) != 0 || strcmp(got, want_res_sha) != 0) {
        set_err(err, errsz, "payload sha256 mismatch");
        return 1;
    }
    buf = malloc(payload_len);
    if (!buf) {
        set_err(err, errsz, "out of memory");
        return 2;
    }
    memcpy(buf, payload, payload_len);
    *out_buf = buf;
    *out_len = payload_len;
    return 0;
}

int dp_materialize(const dp_op *op, dp_dir dir,
                   const uint8_t *input, size_t input_len,
                   const uint8_t *payload, size_t payload_len,
                   const dp_delta_opts *opts,
                   uint8_t **out_buf, size_t *out_len,
                   char *err, size_t errsz) {
    const dp_payload *pl;
    const char *want_in_sha, *want_res_sha;
    uint64_t want_in_len, want_res_len;
    char got_sha[65];
    uint64_t ctrl_len, diff_len, extra_len, new_len;
    agg_meter am;
    sreader ctrl_sr, diff_sr, extra_sr;
    uint8_t *out = NULL;
    uint8_t chunk[DP_V2_CHUNK_BYTES];
    size_t new_pos = 0;
    uint64_t old_pos = 0;
    int rc = 1;

    if (out_buf) *out_buf = NULL;
    if (out_len) *out_len = 0;
    if (err && errsz) err[0] = '\0';
    if (!op || !out_buf || !out_len || (dir != DP_DIR_FORWARD && dir != DP_DIR_REVERSE)) {
        set_err(err, errsz, "invalid dp_materialize arguments");
        return 1;
    }

    if (op->kind == DP_OP_ADD) {
        if (dir != DP_DIR_FORWARD) {
            set_err(err, errsz, "op add supports forward direction only");
            return 1;
        }
        if (input != NULL || input_len != 0) {
            set_err(err, errsz, "op add requires absent base input");
            return 1;
        }
        if (!op->fwd.present || op->fwd.bytes != payload_len) {
            set_err(err, errsz, "op add payload missing or length mismatch");
            return 1;
        }
        return materialize_copy(payload, payload_len, op->fwd.sha256, op->result,
                                (size_t)op->result_bytes, out_buf, out_len, err, errsz);
    }

    if (dir == DP_DIR_FORWARD) {
        pl = &op->fwd;
        want_in_sha = op->base; want_in_len = op->base_bytes;
        want_res_sha = op->result; want_res_len = op->result_bytes;
    } else {
        pl = &op->rev;
        want_in_sha = op->result; want_in_len = op->result_bytes;
        want_res_sha = op->base; want_res_len = op->base_bytes;
    }

    if (!pl->present || !input || !payload) {
        set_err(err, errsz, "missing input or payload");
        return 1;
    }
    if (input_len == 0 || input_len > DP_V2_MAX_TARGET_BYTES || (uint64_t)input_len != want_in_len) {
        set_err(err, errsz, "input length mismatch or out of bounds");
        return 1;
    }
    if (want_res_len == 0 || want_res_len > DP_V2_MAX_TARGET_BYTES) {
        set_err(err, errsz, "expected target length out of bounds");
        return 1;
    }
    dd_sha256_hex(input, input_len, got_sha);
    if (strcmp(got_sha, want_in_sha) != 0) {
        set_err(err, errsz, "input sha256 mismatch");
        return 1;
    }

    if (op->kind == DP_OP_REPLACE) {
        if ((uint64_t)payload_len != pl->bytes) {
            set_err(err, errsz, "replace payload length mismatch");
            return 1;
        }
        return materialize_copy(payload, payload_len, pl->sha256, want_res_sha,
                                (size_t)want_res_len, out_buf, out_len, err, errsz);
    }

    if (op->kind != DP_OP_DELTA) {
        set_err(err, errsz, "unknown op kind");
        return 1;
    }

    if (payload_len < 32 || payload_len > DP_V2_MAX_DELTA_BYTES || (uint64_t)payload_len != pl->bytes) {
        set_err(err, errsz, "delta payload length mismatch or exceeds 2 MiB ceiling");
        return 1;
    }
    dd_sha256_hex(payload, payload_len, got_sha);
    if (strcmp(got_sha, pl->sha256) != 0) {
        set_err(err, errsz, "delta payload sha256 mismatch");
        return 1;
    }
    if (memcmp(payload, "BSDIFF40", 8) != 0) {
        set_err(err, errsz, "delta payload is not BSDIFF40");
        return 1;
    }

    ctrl_len = read_u64le(payload + 8);
    diff_len = read_u64le(payload + 16);
    new_len = read_u64le(payload + 24);
    if (ctrl_len > (uint64_t)(payload_len - 32u) ||
        diff_len > (uint64_t)(payload_len - 32u) - ctrl_len) {
        set_err(err, errsz, "BSDIFF40 sub-stream lengths exceed payload");
        return 1;
    }
    extra_len = (uint64_t)(payload_len - 32u) - ctrl_len - diff_len;
    if (new_len == 0 || new_len > DP_V2_MAX_TARGET_BYTES || new_len != want_res_len) {
        set_err(err, errsz, "BSDIFF40 declared output length mismatch or out of bounds");
        return 1;
    }
    if (!has_bz_magic(payload + 32, (size_t)ctrl_len) ||
        !has_bz_magic(payload + 32 + (size_t)ctrl_len, (size_t)diff_len) ||
        !has_bz_magic(payload + 32 + (size_t)ctrl_len + (size_t)diff_len, (size_t)extra_len)) {
        set_err(err, errsz, "BSDIFF40 sub-stream missing valid BZh1-BZh9 header");
        return 1;
    }

    memset(&am, 0, sizeof am);
    if (opts) am.opts = *opts;
    if (am.opts.stream_cap == 0) am.opts.stream_cap = DP_V2_BZ_STREAM_CAP;
    if (am.opts.total_cap == 0) am.opts.total_cap = DP_V2_BZ_TOTAL_CAP;
    if (am.opts.ctrl_cap == 0) am.opts.ctrl_cap = DP_V2_MAX_CTRL_BYTES;
    am.cap = am.opts.total_cap;

    memset(&ctrl_sr, 0, sizeof ctrl_sr);
    memset(&diff_sr, 0, sizeof diff_sr);
    memset(&extra_sr, 0, sizeof extra_sr);

    out = malloc((size_t)new_len);
    if (!out) {
        set_err(err, errsz, "out of memory allocating output buffer");
        return 2;
    }

    rc = sreader_init(&ctrl_sr, "control", &am, payload + 32, (size_t)ctrl_len,
                      am.opts.ctrl_cap, err, errsz);
    if (rc) goto fail;
    rc = sreader_init(&diff_sr, "diff", &am, payload + 32 + (size_t)ctrl_len, (size_t)diff_len,
                      (size_t)new_len, err, errsz);
    if (rc) goto fail;
    rc = sreader_init(&extra_sr, "extra", &am,
                      payload + 32 + (size_t)ctrl_len + (size_t)diff_len, (size_t)extra_len,
                      (size_t)new_len, err, errsz);
    if (rc) goto fail;

    while (new_pos < (size_t)new_len) {
        uint8_t cbuf[24];
        uint64_t diff_n, extra_n, seek_mag;
        int ds, es, ss;
        size_t rem;

        rc = sreader_read(&ctrl_sr, cbuf, 24, err, errsz);
        if (rc) goto fail;
        ds = read_offt(cbuf, &diff_n);
        es = read_offt(cbuf + 8, &extra_n);
        ss = read_offt(cbuf + 16, &seek_mag);
        if (ds == 0 || es == 0 || ss == 0) {
            set_err(err, errsz, "control triple contains negative zero");
            rc = 1; goto fail;
        }
        if (ds < 0 || es < 0) {
            set_err(err, errsz, "control triple diff/extra length must be non-negative");
            rc = 1; goto fail;
        }
        if (diff_n > (uint64_t)((size_t)new_len - new_pos) ||
            extra_n > (uint64_t)((size_t)new_len - new_pos) - diff_n) {
            set_err(err, errsz, "control triple overflows declared output length");
            rc = 1; goto fail;
        }
        if (diff_n > 0 && (old_pos > (uint64_t)input_len || diff_n > (uint64_t)input_len - old_pos)) {
            set_err(err, errsz, "control triple reads past input bounds");
            rc = 1; goto fail;
        }

        rem = (size_t)diff_n;
        while (rem > 0) {
            size_t step = rem > sizeof chunk ? sizeof chunk : rem;
            size_t j;
            rc = sreader_read(&diff_sr, chunk, step, err, errsz);
            if (rc) goto fail;
            for (j = 0; j < step; j++)
                out[new_pos + j] = (uint8_t)(chunk[j] + input[(size_t)old_pos + j]);
            new_pos += step;
            old_pos += step;
            rem -= step;
        }

        rem = (size_t)extra_n;
        while (rem > 0) {
            size_t step = rem > sizeof chunk ? sizeof chunk : rem;
            rc = sreader_read(&extra_sr, out + new_pos, step, err, errsz);
            if (rc) goto fail;
            new_pos += step;
            rem -= step;
        }

        if (ss > 0) {
            if (seek_mag > (uint64_t)input_len - old_pos) {
                set_err(err, errsz, "control triple seek exceeds input length");
                rc = 1; goto fail;
            }
            old_pos += seek_mag;
        } else {
            if (seek_mag > old_pos) {
                set_err(err, errsz, "control triple seek underflows start of input");
                rc = 1; goto fail;
            }
            old_pos -= seek_mag;
        }
    }

    if ((rc = sreader_finish(&ctrl_sr, err, errsz)) != 0 ||
        (rc = sreader_finish(&diff_sr, err, errsz)) != 0 ||
        (rc = sreader_finish(&extra_sr, err, errsz)) != 0)
        goto fail;

    if (ctrl_sr.decoded_total % 24u != 0) {
        set_err(err, errsz, "decoded control stream length is not a multiple of 24 bytes");
        rc = 1; goto fail;
    }

    dd_sha256_hex(out, (size_t)new_len, got_sha);
    if (strcmp(got_sha, want_res_sha) != 0) {
        set_err(err, errsz, "reconstructed output sha256 mismatch");
        rc = 1; goto fail;
    }

    sreader_end(&extra_sr);
    sreader_end(&diff_sr);
    sreader_end(&ctrl_sr);
    *out_buf = out;
    *out_len = (size_t)new_len;
    return 0;

fail:
    sreader_end(&extra_sr);
    sreader_end(&diff_sr);
    sreader_end(&ctrl_sr);
    free(out);
    return rc;
}
