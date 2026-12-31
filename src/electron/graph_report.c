/* graph_report.c -- canonical, deterministic JSON emitter for Piece 3 graph + summary. */
#include "electron/graph_report.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    char *data;
    size_t len;
    size_t cap;
} epr_buf;

static int buf_reserve(epr_buf *b, size_t extra) {
    size_t need, ncap;
    char *tmp;
    if (extra > SIZE_MAX - b->len - 1) return EG_NOMEM;
    need = b->len + extra + 1;
    if (need <= b->cap) return EG_ACCEPT;
    ncap = b->cap ? b->cap : 256;
    while (ncap < need) {
        if (ncap > SIZE_MAX / 2) { ncap = need; break; }
        ncap *= 2;
    }
    tmp = realloc(b->data, ncap);
    if (!tmp) return EG_NOMEM;
    b->data = tmp;
    b->cap = ncap;
    return EG_ACCEPT;
}

static int buf_put(epr_buf *b, const char *s, size_t n) {
    int rc = buf_reserve(b, n);
    if (rc != EG_ACCEPT) return rc;
    if (n) memcpy(b->data + b->len, s, n);
    b->len += n;
    b->data[b->len] = '\0';
    return EG_ACCEPT;
}

static int buf_puts(epr_buf *b, const char *s) {
    return buf_put(b, s, strlen(s));
}

static int buf_putc(epr_buf *b, char c) {
    return buf_put(b, &c, 1);
}

static int buf_put_u64(epr_buf *b, uint64_t v) {
    char tmp[32];
    int n = snprintf(tmp, sizeof tmp, "%llu", (unsigned long long)v);
    if (n < 0 || (size_t)n >= sizeof tmp) return EG_INVALID;
    return buf_put(b, tmp, (size_t)n);
}

static int buf_put_bool(epr_buf *b, int v) {
    return v ? buf_put(b, "true", 4) : buf_put(b, "false", 5);
}

static int buf_put_hex32(epr_buf *b, const unsigned char h[32]) {
    static const char hex[] = "0123456789abcdef";
    char tmp[66];
    tmp[0] = '"';
    for (size_t i = 0; i < 32; i++) {
        tmp[1 + i * 2] = hex[(h[i] >> 4) & 0xf];
        tmp[2 + i * 2] = hex[h[i] & 0xf];
    }
    tmp[65] = '"';
    return buf_put(b, tmp, 66);
}

/* Return valid UTF-8 sequence length at s[0..rem-1], or 0 if invalid.
 * Rejects overlong encodings, UTF-16 surrogates (U+D800..U+DFFF), and > U+10FFFF. */
static size_t valid_utf8_len(const unsigned char *s, size_t rem) {
    unsigned a = s[0];
    if (a < 0x80) return 1;
    if (a < 0xc2 || a > 0xf4) return 0;
    if (a < 0xe0) {
        if (rem < 2 || (s[1] & 0xc0) != 0x80) return 0;
        return 2;
    }
    if (a < 0xf0) {
        if (rem < 3 || (s[1] & 0xc0) != 0x80 || (s[2] & 0xc0) != 0x80) return 0;
        if (a == 0xe0 && s[1] < 0xa0) return 0;
        if (a == 0xed && s[1] >= 0xa0) return 0;
        return 3;
    }
    if (rem < 4 || (s[1] & 0xc0) != 0x80 ||
        (s[2] & 0xc0) != 0x80 || (s[3] & 0xc0) != 0x80) return 0;
    if (a == 0xf0 && s[1] < 0x90) return 0;
    if (a == 0xf4 && s[1] >= 0x90) return 0;
    return 4;
}

static int buf_put_json_bytes(epr_buf *b, const char *s, size_t len) {
    static const char hex[] = "0123456789abcdef";
    const unsigned char *p = (const unsigned char *)s;
    size_t i = 0;
    int rc = buf_putc(b, '"');
    if (rc != EG_ACCEPT) return rc;
    while (i < len) {
        unsigned char c = p[i];
        if (c == '"') { rc = buf_put(b, "\\\"", 2); i++; }
        else if (c == '\\') { rc = buf_put(b, "\\\\", 2); i++; }
        else if (c == '\b') { rc = buf_put(b, "\\b", 2); i++; }
        else if (c == '\f') { rc = buf_put(b, "\\f", 2); i++; }
        else if (c == '\n') { rc = buf_put(b, "\\n", 2); i++; }
        else if (c == '\r') { rc = buf_put(b, "\\r", 2); i++; }
        else if (c == '\t') { rc = buf_put(b, "\\t", 2); i++; }
        else if (c < 0x20 || c == 0x7f) {
            char esc[6];
            esc[0] = '\\'; esc[1] = 'u'; esc[2] = '0'; esc[3] = '0';
            esc[4] = hex[(c >> 4) & 0xf];
            esc[5] = hex[c & 0xf];
            rc = buf_put(b, esc, 6);
            i++;
        } else if (c < 0x80) {
            rc = buf_putc(b, (char)c);
            i++;
        } else {
            size_t ulen = valid_utf8_len(p + i, len - i);
            if (ulen) {
                rc = buf_put(b, s + i, ulen);
                i += ulen;
            } else {
                rc = buf_put(b, "\\ufffd", 6);
                i++;
            }
        }
        if (rc != EG_ACCEPT) return rc;
    }
    return buf_putc(b, '"');
}

static int buf_put_json_str(epr_buf *b, const char *s) {
    if (!s) return buf_put(b, "null", 4);
    return buf_put_json_bytes(b, s, strlen(s));
}

static int buf_put_opt_size(epr_buf *b, size_t v) {
    return v == ET_NONE ? buf_put(b, "null", 4) : buf_put_u64(b, (uint64_t)v);
}

static const char *call_name(eg_call c) {
    switch (c) {
    case EG_REQUIRE: return "require";
    case EG_STATIC_IMPORT: return "static_import";
    case EG_DYNAMIC_IMPORT: return "dynamic_import";
    case EG_PRELOAD: return "preload";
    case EG_PAGE: return "page";
    case EG_WORKER: return "worker";
    case EG_CHILD: return "child";
    default: return "unknown";
    }
}

static const char *subtype_name(eg_loader_subtype s) {
    switch (s) {
    case EG_SUB_NONE: return "none";
    case EG_SUB_REQUIRE: return "require";
    case EG_SUB_REQUIRE_RESOLVE: return "require_resolve";
    case EG_SUB_REQUIRE_RESOLVE_OPTS: return "require_resolve_opts";
    case EG_SUB_CREATE_REQUIRE: return "create_require";
    case EG_SUB_IMPORT: return "import";
    case EG_SUB_EXPORT_FROM: return "export_from";
    case EG_SUB_DYNAMIC_IMPORT: return "dynamic_import";
    case EG_SUB_WORKER: return "worker";
    case EG_SUB_IMPORT_SCRIPTS: return "import_scripts";
    case EG_SUB_SERVICE_WORKER: return "service_worker";
    case EG_SUB_EVAL: return "eval";
    case EG_SUB_FUNCTION_CTOR: return "function_ctor";
    case EG_SUB_WITH_STMT: return "with_stmt";
    case EG_SUB_COMPUTED_REQUIRE: return "computed_require";
    default: return "unknown";
    }
}

static const char *binding_name(eg_binding b) {
    switch (b) {
    case EG_BIND_MEMBER: return "member";
    case EG_BIND_BUILTIN: return "builtin";
    case EG_BIND_EXTERNAL_UNREAD: return "external_unread";
    case EG_BIND_UNKNOWN: return "unknown";
    default: return "unknown";
    }
}

static const char *context_name(eg_context_kind c) {
    switch (c) {
    case EG_CTX_UNKNOWN: return "unknown";
    case EG_CTX_COMMONJS: return "commonjs";
    case EG_CTX_MODULE: return "module";
    case EG_CTX_PAGE_SCRIPT: return "page_script";
    case EG_CTX_PAGE_MODULE: return "page_module";
    case EG_CTX_PRELOAD: return "preload";
    case EG_CTX_WORKER: return "worker";
    case EG_CTX_CHILD: return "child";
    default: return "unknown";
    }
}

static const char *mode_name(ej_mode m) {
    switch (m) {
    case EJ_SCRIPT: return "script";
    case EJ_MODULE: return "module";
    case EJ_UNKNOWN: return "unknown";
    case EJ_PAGE_BYTES: return "page_bytes";
    default: return "unknown";
    }
}

static const char *state_name(ej_state s) {
    switch (s) {
    case EJ_READY: return "ready";
    case EJ_TOO_LARGE: return "too_large";
    case EJ_UNREADABLE: return "unreadable";
    case EJ_UNKNOWN_MODE: return "unknown_mode";
    default: return "unknown";
    }
}

static const char *root_kind_name(eg_root r) {
    switch (r) {
    case EG_ROOT_MAIN: return "main";
    case EG_ROOT_PRELOAD: return "preload";
    case EG_ROOT_PAGE: return "page";
    case EG_ROOT_WORKER: return "worker";
    case EG_ROOT_CHILD: return "child";
    default: return "unknown";
    }
}

static const char *origin_kind_name(eg_origin_kind k) {
    switch (k) {
    case EG_ORIGIN_MAIN: return "main";
    case EG_ORIGIN_SOURCE: return "source";
    case EG_ORIGIN_EDGE: return "edge";
    case EG_ORIGIN_ROOT: return "root";
    default: return "unknown";
    }
}

static int cmp_str_opt(const char *a, const char *b) {
    if (a == b) return 0;
    if (!a) return -1;
    if (!b) return 1;
    return strcmp(a, b);
}

static int cmp_size(size_t a, size_t b) {
    return a < b ? -1 : a > b ? 1 : 0;
}

static int cmp_opt_size(size_t a, size_t b) {
    /* Sort real indices before ET_NONE. */
    if (a == b) return 0;
    if (a == ET_NONE) return 1;
    if (b == ET_NONE) return -1;
    return a < b ? -1 : 1;
}

typedef struct {
    size_t old_idx;
    const eg_source *s;
} epr_src_row;

static int cmp_src_row(const void *va, const void *vb) {
    const eg_source *a = ((const epr_src_row *)va)->s;
    const eg_source *b = ((const epr_src_row *)vb)->s;
    int r;
    if ((r = cmp_opt_size(a->member, b->member)) != 0) return r;
    if ((r = cmp_size((size_t)a->context, (size_t)b->context)) != 0) return r;
    if ((r = cmp_str_opt(a->context_key, b->context_key)) != 0) return r;
    if ((r = cmp_opt_size(a->page_member, b->page_member)) != 0) return r;
    if ((r = cmp_size(a->page_start, b->page_start)) != 0) return r;
    if ((r = cmp_size(a->page_end, b->page_end)) != 0) return r;
    if ((r = cmp_str_opt(a->page_url, b->page_url)) != 0) return r;
    if ((r = cmp_size((size_t)a->mode, (size_t)b->mode)) != 0) return r;
    if ((r = cmp_size((size_t)a->state, (size_t)b->state)) != 0) return r;
    if ((r = cmp_size(a->size, b->size)) != 0) return r;
    if ((r = memcmp(a->sha256, b->sha256, 32)) != 0) return r;
    if ((r = cmp_size(a->root, b->root)) != 0) return r;
    if ((r = cmp_size(a->has_other_root, b->has_other_root)) != 0) return r;
    if ((r = cmp_size(a->edges_complete, b->edges_complete)) != 0) return r;
    if ((r = cmp_size(a->may_reach, b->may_reach)) != 0) return r;
    return cmp_str_opt(a->why, b->why);
}

typedef struct {
    const char *specifier;
    eg_binding binding;
    size_t canon_target;
} epr_cand_row;

static int cmp_cand_row(const void *va, const void *vb) {
    const epr_cand_row *a = (const epr_cand_row *)va;
    const epr_cand_row *b = (const epr_cand_row *)vb;
    int r;
    if ((r = cmp_str_opt(a->specifier, b->specifier)) != 0) return r;
    if ((r = cmp_size((size_t)a->binding, (size_t)b->binding)) != 0) return r;
    return cmp_opt_size(a->canon_target, b->canon_target);
}

typedef struct {
    size_t canon_src;
    size_t start;
    size_t end;
    eg_call call;
    eg_loader_subtype subtype;
    unsigned unknown;
    unsigned resource_limited;
    unsigned external_unread;
    size_t total;
    epr_cand_row *cands;
    size_t ncand;
} epr_edge_row;

static int cmp_edge_row(const void *va, const void *vb) {
    const epr_edge_row *a = (const epr_edge_row *)va;
    const epr_edge_row *b = (const epr_edge_row *)vb;
    int r;
    size_t min_n;
    if ((r = cmp_opt_size(a->canon_src, b->canon_src)) != 0) return r;
    if ((r = cmp_size(a->start, b->start)) != 0) return r;
    if ((r = cmp_size(a->end, b->end)) != 0) return r;
    if ((r = cmp_size((size_t)a->call, (size_t)b->call)) != 0) return r;
    if ((r = cmp_size((size_t)a->subtype, (size_t)b->subtype)) != 0) return r;
    if ((r = cmp_size(a->unknown, b->unknown)) != 0) return r;
    if ((r = cmp_size(a->resource_limited, b->resource_limited)) != 0) return r;
    if ((r = cmp_size(a->external_unread, b->external_unread)) != 0) return r;
    if ((r = cmp_opt_size(a->total, b->total)) != 0) return r;
    min_n = a->ncand < b->ncand ? a->ncand : b->ncand;
    for (size_t i = 0; i < min_n; i++) {
        if ((r = cmp_cand_row(&a->cands[i], &b->cands[i])) != 0) return r;
    }
    return cmp_size(a->ncand, b->ncand);
}

typedef struct {
    eg_origin_kind kind;
    eg_root root_kind;
    size_t canon_src;
    size_t start;
    size_t end;
    const char *reason;
    const char *place;
} epr_orig_row;

static int cmp_orig_row(const void *va, const void *vb) {
    const epr_orig_row *a = (const epr_orig_row *)va;
    const epr_orig_row *b = (const epr_orig_row *)vb;
    int r;
    if ((r = cmp_size((size_t)a->kind, (size_t)b->kind)) != 0) return r;
    if ((r = cmp_size((size_t)a->root_kind, (size_t)b->root_kind)) != 0) return r;
    if ((r = cmp_opt_size(a->canon_src, b->canon_src)) != 0) return r;
    if ((r = cmp_size(a->start, b->start)) != 0) return r;
    if ((r = cmp_size(a->end, b->end)) != 0) return r;
    if ((r = cmp_str_opt(a->reason, b->reason)) != 0) return r;
    return cmp_str_opt(a->place, b->place);
}

static int emit_kv_u64(epr_buf *b, const char *key, uint64_t val, int comma) {
    int rc = comma ? buf_putc(b, ',') : EG_ACCEPT;
    if (rc != EG_ACCEPT) return rc;
    if ((rc = buf_put_json_str(b, key)) != EG_ACCEPT) return rc;
    if ((rc = buf_putc(b, ':')) != EG_ACCEPT) return rc;
    return buf_put_u64(b, val);
}

static int emit_kv_bool(epr_buf *b, const char *key, int val, int comma) {
    int rc = comma ? buf_putc(b, ',') : EG_ACCEPT;
    if (rc != EG_ACCEPT) return rc;
    if ((rc = buf_put_json_str(b, key)) != EG_ACCEPT) return rc;
    if ((rc = buf_putc(b, ':')) != EG_ACCEPT) return rc;
    return buf_put_bool(b, val);
}

static int emit_kv_str(epr_buf *b, const char *key, const char *val, int comma) {
    int rc = comma ? buf_putc(b, ',') : EG_ACCEPT;
    if (rc != EG_ACCEPT) return rc;
    if ((rc = buf_put_json_str(b, key)) != EG_ACCEPT) return rc;
    if ((rc = buf_putc(b, ':')) != EG_ACCEPT) return rc;
    return buf_put_json_str(b, val);
}

static int emit_kv_opt_size(epr_buf *b, const char *key, size_t val, int comma) {
    int rc = comma ? buf_putc(b, ',') : EG_ACCEPT;
    if (rc != EG_ACCEPT) return rc;
    if ((rc = buf_put_json_str(b, key)) != EG_ACCEPT) return rc;
    if ((rc = buf_putc(b, ':')) != EG_ACCEPT) return rc;
    return buf_put_opt_size(b, val);
}

static int emit_quirk_names(epr_buf *b, unsigned quirks) {
    static const struct { unsigned bit; const char *name; } table[] = {
        { ER_QUIRK_CROSS_HOST_CASE_AMBIGUOUS, "cross_host_case_ambiguous" },
        { ER_QUIRK_IMPORT_META_RESOLVE_NONEXISTENT, "import_meta_resolve_nonexistent" },
        { ER_QUIRK_NO_GLOBALTHIS, "no_globalthis" },
        { ER_QUIRK_NO_IMPORT_META_RESOLVE, "no_import_meta_resolve" },
        { ER_QUIRK_PRELOAD_ERROR_SILENT, "preload_error_silent" },
        { ER_QUIRK_RESOLVE_PATHS_OPT_FAILS_REL, "resolve_paths_opt_fails_rel" }
    };
    unsigned known = 0;
    int first = 1, rc = buf_putc(b, '[');
    if (rc != EG_ACCEPT) return rc;
    for (size_t i = 0; i < sizeof table / sizeof *table; i++) {
        known |= table[i].bit;
        if (!(quirks & table[i].bit)) continue;
        if (!first && (rc = buf_putc(b, ',')) != EG_ACCEPT) return rc;
        if ((rc = buf_put_json_str(b, table[i].name)) != EG_ACCEPT) return rc;
        first = 0;
    }
    if ((quirks & ~known) != 0) {
        if (!first && (rc = buf_putc(b, ',')) != EG_ACCEPT) return rc;
        if ((rc = buf_put_json_str(b, "unknown_quirk")) != EG_ACCEPT) return rc;
    }
    return buf_putc(b, ']');
}

static int emit_summary(epr_buf *b, const epl_summary *s) {
    int rc;
    if (!s) return buf_put(b, "null", 4);
    if ((rc = buf_putc(b, '{')) != EG_ACCEPT) return rc;
    if ((rc = emit_kv_u64(b, "files_indexed", s->files_indexed, 0)) != EG_ACCEPT) return rc;
    if ((rc = emit_kv_u64(b, "js_processed", s->js_processed, 1)) != EG_ACCEPT) return rc;
    if ((rc = emit_kv_u64(b, "js_complete", s->js_complete, 1)) != EG_ACCEPT) return rc;
    if ((rc = emit_kv_u64(b, "js_failed", s->js_failed, 1)) != EG_ACCEPT) return rc;
    if ((rc = emit_kv_u64(b, "js_resource_limited", s->js_resource_limited, 1)) != EG_ACCEPT) return rc;
    if ((rc = emit_kv_u64(b, "js_unread_seeds", s->js_unread_seeds, 1)) != EG_ACCEPT) return rc;
    if ((rc = emit_kv_u64(b, "js_unknown_context", s->js_unknown_context, 1)) != EG_ACCEPT) return rc;
    if ((rc = emit_kv_u64(b, "shadowed_kept_unknown", s->shadowed_kept_unknown, 1)) != EG_ACCEPT) return rc;
    if ((rc = emit_kv_u64(b, "pages_processed", s->pages_processed, 1)) != EG_ACCEPT) return rc;
    if ((rc = emit_kv_u64(b, "pages_fail_closed", s->pages_fail_closed, 1)) != EG_ACCEPT) return rc;
    if ((rc = emit_kv_u64(b, "pages_resolver_refused", s->pages_resolver_refused, 1)) != EG_ACCEPT) return rc;
    if ((rc = emit_kv_u64(b, "edges_resolved_by_rule", s->edges_resolved_by_rule, 1)) != EG_ACCEPT) return rc;
    if ((rc = emit_kv_u64(b, "edges_missing", s->edges_missing, 1)) != EG_ACCEPT) return rc;
    if ((rc = emit_kv_u64(b, "edges_resolve_load_mismatch", s->edges_resolve_load_mismatch, 1)) != EG_ACCEPT) return rc;
    if ((rc = emit_kv_u64(b, "edges_url_only_unproven", s->edges_url_only_unproven, 1)) != EG_ACCEPT) return rc;
    if ((rc = emit_kv_u64(b, "edges_ambiguous_or_unverified", s->edges_ambiguous_or_unverified, 1)) != EG_ACCEPT) return rc;
    if ((rc = emit_kv_u64(b, "inline_added", s->inline_added, 1)) != EG_ACCEPT) return rc;
    if ((rc = emit_kv_u64(b, "external_added", s->external_added, 1)) != EG_ACCEPT) return rc;
    if ((rc = emit_kv_u64(b, "resolver_quirks", s->resolver_quirks, 1)) != EG_ACCEPT) return rc;
    if ((rc = buf_puts(b, ",\"resolver_quirk_names\":")) != EG_ACCEPT) return rc;
    if ((rc = emit_quirk_names(b, s->resolver_quirks)) != EG_ACCEPT) return rc;
    if ((rc = emit_kv_bool(b, "graph_incomplete", s->graph_incomplete, 1)) != EG_ACCEPT) return rc;
    if ((rc = emit_kv_bool(b, "outside", s->outside, 1)) != EG_ACCEPT) return rc;
    if ((rc = emit_kv_u64(b, "norigin", s->norigin, 1)) != EG_ACCEPT) return rc;
    return buf_putc(b, '}');
}

static int map_src(const size_t *old_to_new, size_t nsource,
                   size_t idx, size_t *out) {
    if (idx == ET_NONE) { *out = ET_NONE; return EG_ACCEPT; }
    if (idx >= nsource) return EG_INVALID;
    *out = old_to_new[idx];
    return EG_ACCEPT;
}

static int emit_origin_array(epr_buf *b, const eg_origin *arr, size_t n,
                             const size_t *old_to_new, size_t nsource,
                             int include_kind) {
    epr_orig_row *rows = NULL;
    int rc = EG_ACCEPT;
    if (n) {
        if (!arr) return EG_INVALID;
        rows = calloc(n, sizeof *rows);
        if (!rows) return EG_NOMEM;
        for (size_t i = 0; i < n; i++) {
            rows[i].kind = arr[i].kind;
            rows[i].root_kind = arr[i].root_kind;
            if ((rc = map_src(old_to_new, nsource, arr[i].source, &rows[i].canon_src)) != EG_ACCEPT)
                goto done;
            rows[i].start = arr[i].start;
            rows[i].end = arr[i].end;
            rows[i].reason = arr[i].reason;
            rows[i].place = arr[i].place;
        }
        qsort(rows, n, sizeof *rows, cmp_orig_row);
    }
    if ((rc = buf_putc(b, '[')) != EG_ACCEPT) goto done;
    for (size_t i = 0; i < n; i++) {
        int comma = 0;
        if (i && (rc = buf_putc(b, ',')) != EG_ACCEPT) goto done;
        if ((rc = buf_putc(b, '{')) != EG_ACCEPT) goto done;
        if (include_kind) {
            if ((rc = emit_kv_str(b, "kind", origin_kind_name(rows[i].kind), 0)) != EG_ACCEPT) goto done;
            comma = 1;
        }
        if ((rc = emit_kv_str(b, "root_kind", root_kind_name(rows[i].root_kind), comma)) != EG_ACCEPT) goto done;
        if ((rc = emit_kv_opt_size(b, "source_index", rows[i].canon_src, 1)) != EG_ACCEPT) goto done;
        if ((rc = emit_kv_u64(b, "start", rows[i].start, 1)) != EG_ACCEPT) goto done;
        if ((rc = emit_kv_u64(b, "end", rows[i].end, 1)) != EG_ACCEPT) goto done;
        if ((rc = emit_kv_str(b, "reason", rows[i].reason, 1)) != EG_ACCEPT) goto done;
        if ((rc = emit_kv_str(b, "place", rows[i].place, 1)) != EG_ACCEPT) goto done;
        if ((rc = buf_putc(b, '}')) != EG_ACCEPT) goto done;
    }
    rc = buf_putc(b, ']');
done:
    free(rows);
    return rc;
}

int epr_emit_json(const eg_graph *g, const epl_summary *summary,
                  char **out_json, size_t *out_len) {
    epr_buf b = { NULL, 0, 0 };
    epr_src_row *srows = NULL;
    size_t *old_to_new = NULL;
    epr_edge_row *erows = NULL;
    size_t main_member = ET_NONE;
    size_t main_canon_idx = ET_NONE;
    int rc = EG_ACCEPT;

    if (!g || !out_json || !out_len) return EG_INVALID;
    *out_json = NULL;
    *out_len = 0;
    if ((g->nsource && !g->source) || (g->nedge && !g->edge) ||
        (g->ntarget && !g->target) ||
        (g->nunknown_root && !g->unknown_root) ||
        (g->norigin && !g->origin))
        return EG_INVALID;

    if (g->nsource) {
        srows = calloc(g->nsource, sizeof *srows);
        old_to_new = calloc(g->nsource, sizeof *old_to_new);
        if (!srows || !old_to_new) { rc = EG_NOMEM; goto done; }
        for (size_t i = 0; i < g->nsource; i++) {
            srows[i].old_idx = i;
            srows[i].s = &g->source[i];
        }
        qsort(srows, g->nsource, sizeof *srows, cmp_src_row);
        for (size_t i = 0; i < g->nsource; i++) {
            old_to_new[srows[i].old_idx] = i;
        }
    }
    if (g->main_source != ET_NONE) {
        if (g->main_source >= g->nsource) { rc = EG_INVALID; goto done; }
        main_member = g->source[g->main_source].member;
        main_canon_idx = old_to_new[g->main_source];
    }

    if (g->nedge) {
        erows = calloc(g->nedge, sizeof *erows);
        if (!erows) { rc = EG_NOMEM; goto done; }
        for (size_t i = 0; i < g->nedge; i++) {
            const eg_edge *e = &g->edge[i];
            if ((rc = map_src(old_to_new, g->nsource, e->source, &erows[i].canon_src)) != EG_ACCEPT)
                goto done;
            erows[i].start = e->start;
            erows[i].end = e->end;
            erows[i].call = e->call;
            erows[i].subtype = e->subtype;
            erows[i].unknown = e->unknown;
            erows[i].resource_limited = e->resource_limited;
            erows[i].external_unread = e->external_unread;
            erows[i].total = e->total;
            if (e->n) {
                if (e->first_candidate > g->ntarget ||
                    e->n > g->ntarget - e->first_candidate) {
                    rc = EG_INVALID;
                    goto done;
                }
                erows[i].cands = calloc(e->n, sizeof *erows[i].cands);
                if (!erows[i].cands) { rc = EG_NOMEM; goto done; }
                erows[i].ncand = e->n;
                for (size_t j = 0; j < e->n; j++) {
                    const eg_target *t = &g->target[e->first_candidate + j];
                    erows[i].cands[j].specifier = t->specifier;
                    erows[i].cands[j].binding = t->binding;
                    if ((rc = map_src(old_to_new, g->nsource, t->target,
                                      &erows[i].cands[j].canon_target)) != EG_ACCEPT)
                        goto done;
                }
                qsort(erows[i].cands, erows[i].ncand, sizeof *erows[i].cands, cmp_cand_row);
            }
        }
        qsort(erows, g->nedge, sizeof *erows, cmp_edge_row);
    }

    if ((rc = buf_puts(&b, "{\"schema\":\"drydock.electron.piece3.report.v1\",\"summary\":")) != EG_ACCEPT) goto done;
    if ((rc = emit_summary(&b, summary)) != EG_ACCEPT) goto done;
    if ((rc = buf_puts(&b, ",\"graph\":{")) != EG_ACCEPT) goto done;
    if ((rc = emit_kv_bool(&b, "roots_complete", g->roots_complete, 0)) != EG_ACCEPT) goto done;
    if ((rc = emit_kv_bool(&b, "missing_main", g->missing_main, 1)) != EG_ACCEPT) goto done;
    if ((rc = emit_kv_bool(&b, "root_loss", g->root_loss, 1)) != EG_ACCEPT) goto done;
    if ((rc = emit_kv_bool(&b, "graph_incomplete", g->graph_incomplete, 1)) != EG_ACCEPT) goto done;
    if ((rc = emit_kv_bool(&b, "outside", g->outside, 1)) != EG_ACCEPT) goto done;
    if ((rc = emit_kv_str(&b, "main_place", g->main_place, 1)) != EG_ACCEPT) goto done;
    if ((rc = emit_kv_opt_size(&b, "main_source_member", main_member, 1)) != EG_ACCEPT) goto done;
    if ((rc = emit_kv_opt_size(&b, "main_source_index", main_canon_idx, 1)) != EG_ACCEPT) goto done;

    if ((rc = buf_puts(&b, ",\"sources\":[")) != EG_ACCEPT) goto done;
    for (size_t i = 0; i < g->nsource; i++) {
        const eg_source *s = srows[i].s;
        if (i && (rc = buf_putc(&b, ',')) != EG_ACCEPT) goto done;
        if ((rc = buf_putc(&b, '{')) != EG_ACCEPT) goto done;
        if ((rc = emit_kv_opt_size(&b, "member", s->member, 0)) != EG_ACCEPT) goto done;
        if ((rc = emit_kv_opt_size(&b, "page_member", s->page_member, 1)) != EG_ACCEPT) goto done;
        if ((rc = emit_kv_u64(&b, "page_start", s->page_start, 1)) != EG_ACCEPT) goto done;
        if ((rc = emit_kv_u64(&b, "page_end", s->page_end, 1)) != EG_ACCEPT) goto done;
        if ((rc = emit_kv_str(&b, "page_url", s->page_url, 1)) != EG_ACCEPT) goto done;
        if ((rc = emit_kv_str(&b, "context", context_name(s->context), 1)) != EG_ACCEPT) goto done;
        if ((rc = emit_kv_str(&b, "context_key", s->context_key, 1)) != EG_ACCEPT) goto done;
        if ((rc = emit_kv_str(&b, "mode", mode_name(s->mode), 1)) != EG_ACCEPT) goto done;
        if ((rc = emit_kv_str(&b, "state", state_name(s->state), 1)) != EG_ACCEPT) goto done;
        if ((rc = emit_kv_u64(&b, "size", s->size, 1)) != EG_ACCEPT) goto done;
        if ((rc = buf_puts(&b, ",\"sha256\":")) != EG_ACCEPT) goto done;
        if ((rc = buf_put_hex32(&b, s->sha256)) != EG_ACCEPT) goto done;
        if ((rc = emit_kv_bool(&b, "root", s->root, 1)) != EG_ACCEPT) goto done;
        if ((rc = emit_kv_bool(&b, "has_other_root", s->has_other_root, 1)) != EG_ACCEPT) goto done;
        if ((rc = emit_kv_bool(&b, "edges_complete", s->edges_complete, 1)) != EG_ACCEPT) goto done;
        if ((rc = emit_kv_bool(&b, "may_reach", s->may_reach, 1)) != EG_ACCEPT) goto done;
        if ((rc = emit_kv_str(&b, "why", s->why, 1)) != EG_ACCEPT) goto done;
        if ((rc = buf_putc(&b, '}')) != EG_ACCEPT) goto done;
    }

    if ((rc = buf_puts(&b, "],\"edges\":[")) != EG_ACCEPT) goto done;
    for (size_t i = 0; i < g->nedge; i++) {
        const epr_edge_row *e = &erows[i];
        if (i && (rc = buf_putc(&b, ',')) != EG_ACCEPT) goto done;
        if ((rc = buf_putc(&b, '{')) != EG_ACCEPT) goto done;
        if ((rc = emit_kv_opt_size(&b, "source_index", e->canon_src, 0)) != EG_ACCEPT) goto done;
        if ((rc = emit_kv_u64(&b, "start", e->start, 1)) != EG_ACCEPT) goto done;
        if ((rc = emit_kv_u64(&b, "end", e->end, 1)) != EG_ACCEPT) goto done;
        if ((rc = emit_kv_str(&b, "call", call_name(e->call), 1)) != EG_ACCEPT) goto done;
        if ((rc = emit_kv_str(&b, "subtype", subtype_name(e->subtype), 1)) != EG_ACCEPT) goto done;
        if ((rc = emit_kv_bool(&b, "unknown", e->unknown, 1)) != EG_ACCEPT) goto done;
        if ((rc = emit_kv_bool(&b, "resource_limited", e->resource_limited, 1)) != EG_ACCEPT) goto done;
        if ((rc = emit_kv_bool(&b, "external_unread", e->external_unread, 1)) != EG_ACCEPT) goto done;
        if ((rc = emit_kv_opt_size(&b, "total", e->total, 1)) != EG_ACCEPT) goto done;
        if ((rc = buf_puts(&b, ",\"candidates\":[")) != EG_ACCEPT) goto done;
        for (size_t j = 0; j < e->ncand; j++) {
            const epr_cand_row *c = &e->cands[j];
            if (j && (rc = buf_putc(&b, ',')) != EG_ACCEPT) goto done;
            if ((rc = buf_putc(&b, '{')) != EG_ACCEPT) goto done;
            if ((rc = emit_kv_str(&b, "specifier", c->specifier, 0)) != EG_ACCEPT) goto done;
            if ((rc = emit_kv_str(&b, "binding", binding_name(c->binding), 1)) != EG_ACCEPT) goto done;
            if ((rc = emit_kv_opt_size(&b, "target_index", c->canon_target, 1)) != EG_ACCEPT) goto done;
            if ((rc = buf_putc(&b, '}')) != EG_ACCEPT) goto done;
        }
        if ((rc = buf_puts(&b, "]}")) != EG_ACCEPT) goto done;
    }

    if ((rc = buf_puts(&b, "],\"unknown_roots\":")) != EG_ACCEPT) goto done;
    if ((rc = emit_origin_array(&b, g->unknown_root, g->nunknown_root,
                                old_to_new, g->nsource, 0)) != EG_ACCEPT) goto done;
    if ((rc = buf_puts(&b, ",\"origins\":")) != EG_ACCEPT) goto done;
    if ((rc = emit_origin_array(&b, g->origin, g->norigin,
                                old_to_new, g->nsource, 1)) != EG_ACCEPT) goto done;
    if ((rc = buf_puts(&b, "}}\n")) != EG_ACCEPT) goto done;

done:
    if (erows) {
        for (size_t i = 0; i < g->nedge; i++) free(erows[i].cands);
        free(erows);
    }
    free(old_to_new);
    free(srows);
    if (rc != EG_ACCEPT) {
        free(b.data);
        return rc;
    }
    *out_json = b.data;
    *out_len = b.len;
    return EG_ACCEPT;
}
