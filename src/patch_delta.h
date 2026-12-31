#ifndef DRYDOCK_PATCH_DELTA_H
#define DRYDOCK_PATCH_DELTA_H

#include "patch_manifest.h"

#include <stddef.h>
#include <stdint.h>

typedef enum { DP_DIR_FORWARD = 0, DP_DIR_REVERSE = 1 } dp_dir;

/* Optional metering and fault-injection hooks for bzip2 decoder allocations. */
typedef struct {
    void *(*alloc)(void *ctx, size_t n, size_t size);
    void (*dealloc)(void *ctx, void *ptr);
    void *ctx;
    size_t stream_cap;  /* 0 => DP_V2_BZ_STREAM_CAP (3 MiB) */
    size_t total_cap;   /* 0 => DP_V2_BZ_TOTAL_CAP (8 MiB) */
    size_t ctrl_cap;    /* 0 => DP_V2_MAX_CTRL_BYTES (1 MiB) */
} dp_delta_opts;

/* Materializes candidate output bytes for a validated drydock-patch v2 op.
 *
 * Returns:
 *   0 on success (*out_buf is malloc'd for caller to free, *out_len is set).
 *   1 on content/policy/cap refusal (*out_buf = NULL, *out_len = 0, err filled).
 *   2 on allocation or internal error (*out_buf = NULL, *out_len = 0, err filled).
 *
 * `opts` may be NULL to use the approved defaults (bzip2 1.0.8 small=1,
 * 3 MiB per-stream, 8 MiB aggregate, 1 MiB decoded control, 64 KiB/stream
 * chunk buffers, 2 MiB delta ceiling, 16 MiB target ceiling). */
int dp_materialize(const dp_op *op, dp_dir dir,
                   const uint8_t *input, size_t input_len,
                   const uint8_t *payload, size_t payload_len,
                   const dp_delta_opts *opts,
                   uint8_t **out_buf, size_t *out_len,
                   char *err, size_t errsz);

#endif /* DRYDOCK_PATCH_DELTA_H */
