/* page.c -- fail-closed adapter from raw HTML byte spans into eg_graph. */
#include "electron/page.h"

#include <CommonCrypto/CommonDigest.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

enum { EPG_MAX_URL = 4096, EPG_MAX_SPEC = 4096, EPG_MAX_CANDIDATES = 4096 };

static int valid_utf8(const unsigned char *s, size_t len) {
    for (size_t i = 0; i < len;) {
        unsigned a = s[i++];
        if (a == 0) return 0; /* refuse embedded NUL (BOM-less UTF-16 or truncated spec) */
        if (a < 0x80) continue;
        if (a < 0xc2 || a > 0xf4) return 0;
        unsigned count = a < 0xe0 ? 1 : a < 0xf0 ? 2 : 3;
        if (len - i < count) return 0;
        unsigned b = s[i];
        if ((a == 0xe0 && b < 0xa0) || (a == 0xed && b >= 0xa0) ||
            (a == 0xf0 && b < 0x90) || (a == 0xf4 && b >= 0x90)) return 0;
        while (count--) if ((s[i++] & 0xc0) != 0x80) return 0;
    }
    return 1;
}

static int fail_page(eg_graph *g, size_t page_index, epg_result *out,
                     const char *reason, const char *place) {
    int rc;
    out->fail_closed = 1;
    if (!out->reason)
        out->reason = reason;
    g->source[page_index].edges_complete = 0;
    g->graph_incomplete = 1;
    rc = eg_add_unknown_root(g, EG_ROOT_PAGE, ET_NONE, 0, 0, out->reason, place);
    return rc == EG_NOMEM ? EG_NOMEM : EG_ACCEPT;
}

static int add_external_unknown(eg_graph *g, size_t page_index,
                                const ej_loaded *page_bytes,
                                const epg_candidate *c, const char *spec) {
    eg_candidate cand;
    eg_fact fact;
    size_t span_start = c->tag_start;
    size_t span_end = c->value_end > c->tag_end ? c->value_end : c->tag_end;
    size_t target_view = ET_NONE;
    if (span_end <= span_start || span_end > page_bytes->n) return EG_INVALID;
    cand.specifier = spec;
    cand.member = ET_NONE;
    cand.binding = EG_BIND_UNKNOWN;
    memset(&fact, 0, sizeof fact);
    fact.start = span_start;
    fact.end = span_end;
    fact.call = EG_PAGE;
    fact.candidate = &cand;
    fact.n = 1;
    return eg_add_context_fact(g, page_index, page_bytes, &fact, &target_view, 1);
}

int epg_ingest(eg_graph *g, size_t page_member, const char *page_url,
               const ej_loaded *page_bytes, const epg_extraction *ex,
               int qualified, epg_result *out) {
    size_t page_index;
    unsigned char digest[32];
    int rc;
    if (!g || !page_url || strlen(page_url) > EPG_MAX_URL ||
        !page_bytes || !page_bytes->bytes || page_bytes->mode != EJ_PAGE_BYTES ||
        !ex || !out || (ex->n && !ex->candidates))
        return EG_INVALID;
    memset(out, 0, sizeof *out);
    page_index = eg_find_member(g, page_member);
    if (page_index == ET_NONE || g->source[page_index].state != EJ_READY ||
        g->source[page_index].mode != EJ_PAGE_BYTES ||
        page_bytes->n > ((size_t)64 << 20))
        return EG_INVALID;
    CC_SHA256(page_bytes->bytes, (CC_LONG)page_bytes->n, digest);
    if (page_bytes->n != g->source[page_index].size ||
        memcmp(digest, g->source[page_index].sha256, 32) != 0)
        return EG_INVALID;
    g->source[page_index].edges_complete = 0;
    g->graph_incomplete = 1;

    if (!ex->ok)
        return fail_page(g, page_index, out,
                         "HTML parser did not complete cleanly.", page_url);
    if (ex->truncated || ex->n > EPG_MAX_CANDIDATES)
        return fail_page(g, page_index, out,
                         "HTML candidate enumeration exceeded the resource limit.", page_url);
    if (ex->bom != EPG_BOM_NONE && ex->bom != EPG_BOM_UTF8)
        return fail_page(g, page_index, out,
                         "HTML document uses an unsupported byte-order mark.", page_url);
    if (!ex->charset_safe || !valid_utf8(page_bytes->bytes, page_bytes->n))
        return fail_page(g, page_index, out,
                         "HTML document encoding is not proved safe UTF-8.", page_url);

    for (size_t i = 0; i < ex->n; i++) {
        const epg_candidate *c = &ex->candidates[i];
        if (c->kind == EPG_CAND_EXTERNAL) {
            size_t nlen, vlen;
            char *spec;
            if (c->tag_start >= c->tag_end || c->tag_end > c->name_start ||
                c->name_start >= c->name_end || c->name_end > c->value_start ||
                c->value_start > c->value_end || c->value_end > page_bytes->n) {
                return fail_page(g, page_index, out,
                                 "External script candidate has an invalid byte span.", page_url);
            }
            nlen = c->name_end - c->name_start;
            if (nlen != 3 || strncasecmp((const char *)(page_bytes->bytes + c->name_start), "src", 3) != 0) {
                return fail_page(g, page_index, out,
                                 "External script candidate attribute name is not src.", page_url);
            }
            vlen = c->value_end - c->value_start;
            if (vlen > EPG_MAX_SPEC) {
                return fail_page(g, page_index, out,
                                 "External script src exceeds the specifier limit.", page_url);
            }
            if (c->script_type != EPG_SCRIPT_CLASSIC &&
                c->script_type != EPG_SCRIPT_MODULE) {
                out->fail_closed = 1;
                if (!out->reason)
                    out->reason = "Script element has an unrecognized type attribute.";
            }
            if (vlen && memchr(page_bytes->bytes + c->value_start, '&', vlen) != NULL) {
                out->fail_closed = 1;
                if (!out->reason)
                    out->reason = "External script src contains an HTML character reference.";
            }
            spec = malloc(vlen + 1);
            if (!spec) return EG_NOMEM;
            if (vlen) memcpy(spec, page_bytes->bytes + c->value_start, vlen);
            spec[vlen] = '\0';
            rc = add_external_unknown(g, page_index, page_bytes, c, spec);
            free(spec);
            if (rc != EG_ACCEPT) return rc;
            out->external_added++;
            out->fail_closed = 1;
            if (!out->reason)
                out->reason = "External script URL resolution is not qualified.";
        } else if (c->kind == EPG_CAND_INLINE) {
            ej_loaded script_bytes;
            size_t inline_index;
            if (c->tag_start >= c->body_start || c->body_start > c->body_end ||
                c->body_end > page_bytes->n) {
                return fail_page(g, page_index, out,
                                 "Inline script candidate has an invalid byte span.", page_url);
            }
            if (c->script_type != EPG_SCRIPT_CLASSIC &&
                c->script_type != EPG_SCRIPT_MODULE) {
                out->fail_closed = 1;
                if (!out->reason)
                    out->reason = "Inline script has an unrecognized type attribute.";
                continue;
            }
            if (c->body_start == c->body_end) continue;
            memset(&script_bytes, 0, sizeof script_bytes);
            script_bytes.bytes = page_bytes->bytes + c->body_start;
            script_bytes.n = c->body_end - c->body_start;
            script_bytes.mode = c->script_type == EPG_SCRIPT_MODULE ? EJ_MODULE : EJ_SCRIPT;
            rc = eg_add_inline(g, page_member, c->body_start, c->body_end,
                               page_url, page_bytes, &script_bytes, &inline_index);
            if (rc != EG_ACCEPT) return rc;
            out->inline_added++;
            /* Inline script bytes are not yet parsed/covered: page stays incomplete. */
            g->source[inline_index].edges_complete = 0;
            g->graph_incomplete = 1;
            out->fail_closed = 1;
            if (!out->reason)
                out->reason = "Inline script parsing is not qualified.";
        } else {
            return fail_page(g, page_index, out,
                             "Unknown HTML script candidate kind.", page_url);
        }
    }

    if (ex->flags != 0) {
        return fail_page(g, page_index, out,
                         "HTML contains an unhandled executable or navigation construct.",
                         page_url);
    }
    if (out->fail_closed) {
        g->source[page_index].edges_complete = 0;
        g->graph_incomplete = 1;
        rc = eg_add_unknown_root(g, EG_ROOT_PAGE, ET_NONE, 0, 0,
                                 out->reason, page_url);
        return rc == EG_NOMEM ? EG_NOMEM : EG_ACCEPT;
    }
    if (!qualified) {
        g->source[page_index].edges_complete = 0;
        g->graph_incomplete = 1;
        return EG_ACCEPT;
    }
    return eg_cover_source(g, page_index, page_bytes, 1);
}
