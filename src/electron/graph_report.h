/* graph_report.h -- canonical, deterministic JSON emitter for Piece 3 graph + summary.
 * Distinct from electron/report.h (ea_report / RFC 8785 JCS analyzer output).
 * Uses a fixed schema key order (not JCS), pure C99 with zero global state.
 * Sorts sources, edges, candidates, unknown roots, and origins canonically
 * (independent of insertion order), maps source references to canonical sorted
 * indices, escapes all control bytes (< 0x20, 0x7f), and replaces invalid UTF-8
 * byte sequences with U+FFFD (\ufffd). */
#ifndef DRYDOCK_ELECTRON_GRAPH_REPORT_H
#define DRYDOCK_ELECTRON_GRAPH_REPORT_H

#include "electron/pipeline.h"

/* Emit canonical JSON for G (and optional SUMMARY; NULL emits summary as null)
 * into a heap-allocated NUL-terminated buffer (*OUT_JSON, length *OUT_LEN
 * excluding trailing NUL). Caller releases *OUT_JSON with free().
 * Returns EG_ACCEPT, EG_INVALID, or EG_NOMEM. */
int epr_emit_json(const eg_graph *g, const epl_summary *summary,
                  char **out_json, size_t *out_len);

#endif
