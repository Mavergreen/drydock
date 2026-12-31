/* page.h -- parser-neutral HTML page/script/resource ingestion into eg_graph.
 * Accepts raw UTF-8 byte-span candidates (e.g. from Lexbor v3.0.0), enforces
 * encoding safety and all 14 risk flags, and fails closed on any ambiguity. */
#ifndef DRYDOCK_ELECTRON_PAGE_H
#define DRYDOCK_ELECTRON_PAGE_H

#include "electron/graph.h"

typedef enum {
    EPG_BOM_NONE = 0,
    EPG_BOM_UTF8 = 1,
    EPG_BOM_UTF16 = 2,
    EPG_BOM_OTHER = 3
} epg_bom;

enum {
    EPG_FLAG_NOSCRIPT             = 1u << 0,
    EPG_FLAG_IFRAME_SRCDOC        = 1u << 1,
    EPG_FLAG_BASE                 = 1u << 2,
    EPG_FLAG_META_REFRESH         = 1u << 3,
    EPG_FLAG_EVENT_ATTR           = 1u << 4,
    EPG_FLAG_JS_URL               = 1u << 5,
    EPG_FLAG_OBJECT_EMBED         = 1u << 6,
    EPG_FLAG_TEMPLATE             = 1u << 7,
    EPG_FLAG_WEBVIEW              = 1u << 8,
    EPG_FLAG_MALFORMED_SCRIPT_END = 1u << 9,
    EPG_FLAG_UNCLOSED_SCRIPT      = 1u << 10,
    EPG_FLAG_FOREIGN_CONTENT      = 1u << 11,
    EPG_FLAG_META_CONTENT_TYPE    = 1u << 12,
    EPG_FLAG_DUPLICATE_SRC        = 1u << 13,
    EPG_FLAG_ALL                  = (1u << 14) - 1u
};

typedef enum {
    EPG_CAND_INLINE = 0,
    EPG_CAND_EXTERNAL = 1
} epg_cand_kind;

typedef enum {
    EPG_SCRIPT_CLASSIC = 0,
    EPG_SCRIPT_MODULE  = 1,
    EPG_SCRIPT_UNKNOWN = 2
} epg_script_type;

typedef struct {
    epg_cand_kind kind;
    epg_script_type script_type;
    size_t tag_start;
    /* External candidate spans (must lie in verified page_bytes). */
    size_t tag_end;
    size_t name_start, name_end;
    size_t value_start, value_end;
    /* Inline candidate spans (must lie in verified page_bytes). */
    size_t body_start, body_end;
} epg_candidate;

typedef struct {
    epg_bom bom;
    int charset_safe;   /* 1 only if prescan/header verified UTF-8 or absent+valid UTF-8 */
    int ok;             /* 1 only if parser completed without error */
    int truncated;      /* 1 if candidate/tag limit exceeded */
    unsigned flags;     /* bitmask of EPG_FLAG_* */
    const epg_candidate *candidates;
    size_t n;
} epg_extraction;

typedef struct {
    size_t inline_added;
    size_t external_added;
    int fail_closed;    /* 1 if encoding, flags, parser state, or unknown type prevented closure */
    const char *reason; /* static summary when fail_closed */
} epg_result;

/* Ingest verified page bytes and raw byte-span candidates into G.
 * Always leaves page coverage incomplete unless every safety gate is clear
 * AND the caller explicitly passes QUALIFIED != 0 (tree-builder + encoding +
 * URL resolution certified). Returns EG_ACCEPT, EG_INVALID, or EG_NOMEM. */
int epg_ingest(eg_graph *g, size_t page_member, const char *page_url,
               const ej_loaded *page_bytes, const epg_extraction *ex,
               int qualified, epg_result *out);

#endif
