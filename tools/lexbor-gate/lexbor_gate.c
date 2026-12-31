/* Vendored Lexbor 3.0.0 HTML5 raw-span & tree-builder gate.
 * Measures BOTH tokenizer raw UTF-8 byte spans AND encoding prescan validation
 * (lxb_encoding_data_prescan_validate) across foreign content, template,
 * noscript, base, meta content-type/charset mismatch, entities, duplicate src,
 * malformed closing tags, and unclosed scripts.
 * Never claims complete coverage (coverage:false always). */
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>

#undef LEXBOR_STATIC
#ifdef _POSIX_C_SOURCE
#undef _POSIX_C_SOURCE
#endif
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wall"
#pragma GCC diagnostic ignored "-Wextra"
#ifndef __clang__
#pragma GCC diagnostic ignored "-Wcpp"
#pragma GCC diagnostic ignored "-Wunused-parameter"
#pragma GCC diagnostic ignored "-Wmaybe-uninitialized"
#endif
#include "lexbor_amalg.c"
#pragma GCC diagnostic pop

enum { LIMIT = 4 * 1024 * 1024 };

static const lxb_char_t *g_base;
static size_t g_len;
static int g_in_script;
static size_t g_script_tag_start;
static int g_script_has_src;
static int g_script_has_body;
static size_t g_script_body_start;
static const char *g_script_type;
static int g_first;
static int g_saw_noscript;
static int g_saw_iframe_srcdoc;
static int g_saw_base;
static int g_saw_meta_refresh;
static int g_saw_event_attr;
static int g_saw_js_url;
static int g_saw_object_embed;
static int g_saw_template;
static int g_saw_webview;
static int g_saw_malformed_script_end;
static int g_saw_foreign_content;
static int g_saw_meta_content_type;
static int g_saw_duplicate_src;
static int g_meta_charset_count;
static int g_meta_charset_non_utf8;

static int in_buf(const lxb_char_t *p) {
    if (!p || !g_base) return 0;
    uintptr_t up = (uintptr_t)p;
    uintptr_t ub = (uintptr_t)g_base;
    return up >= ub && up <= ub + g_len;
}

static int span_ok(const lxb_char_t *b, const lxb_char_t *e) {
    return in_buf(b) && in_buf(e) && (uintptr_t)e >= (uintptr_t)b;
}

static int is_utf16_label(const lxb_char_t *s, size_t n) {
    static const char *const aliases[] = {
        "utf-16", "utf-16le", "utf-16be",
        "utf16", "utf16le", "utf16be",
        "ucs-2", "csunicode", "iso-10646-ucs-2",
        "unicode", "unicodefeff", "unicodefffe"
    };
    while (n > 0 && (s[0] == ' ' || s[0] == '\t' || s[0] == '\n' || s[0] == '\f' || s[0] == '\r')) {
        s++;
        n--;
    }
    while (n > 0 && (s[n - 1] == ' ' || s[n - 1] == '\t' || s[n - 1] == '\n' || s[n - 1] == '\f' || s[n - 1] == '\r'))
        n--;
    for (size_t i = 0; i < sizeof(aliases) / sizeof(aliases[0]); i++) {
        size_t alen = strlen(aliases[i]);
        if (n == alen && strncasecmp((const char *)s, aliases[i], alen) == 0)
            return 1;
    }
    if (n >= 6 && strncasecmp((const char *)s, "utf-16", 6) == 0) return 1;
    if (n >= 5 && strncasecmp((const char *)s, "utf16", 5) == 0) return 1;
    return 0;
}

static int is_strict_utf8_label(const lxb_char_t *s, size_t n) {
    if (is_utf16_label(s, n)) return 0;
    const lxb_encoding_data_t *ed_raw = lxb_encoding_data_by_pre_name(s, n);
    if (ed_raw && ed_raw->encoding != LXB_ENCODING_UTF_8) return 0;
    const lxb_encoding_data_t *ed = lxb_encoding_data_prescan_validate(s, n);
    return ed != NULL && ed->encoding == LXB_ENCODING_UTF_8;
}

static size_t valid_utf8_seq(const unsigned char *s, size_t n, uint32_t *out_cp) {
    if (n == 0) return 0;
    unsigned char b0 = s[0];
    if (b0 < 0x80) { *out_cp = b0; return 1; }
    if (b0 >= 0xC2 && b0 <= 0xDF && n >= 2) {
        unsigned char b1 = s[1];
        if ((b1 & 0xC0) == 0x80) {
            *out_cp = ((uint32_t)(b0 & 0x1F) << 6) | (uint32_t)(b1 & 0x3F);
            return 2;
        }
    } else if (b0 >= 0xE0 && b0 <= 0xEF && n >= 3) {
        unsigned char b1 = s[1], b2 = s[2];
        if ((b1 & 0xC0) == 0x80 && (b2 & 0xC0) == 0x80) {
            uint32_t cp = ((uint32_t)(b0 & 0x0F) << 12) | ((uint32_t)(b1 & 0x3F) << 6) | (uint32_t)(b2 & 0x3F);
            if (cp >= 0x800 && !(cp >= 0xD800 && cp <= 0xDFFF)) {
                *out_cp = cp;
                return 3;
            }
        }
    } else if (b0 >= 0xF0 && b0 <= 0xF4 && n >= 4) {
        unsigned char b1 = s[1], b2 = s[2], b3 = s[3];
        if ((b1 & 0xC0) == 0x80 && (b2 & 0xC0) == 0x80 && (b3 & 0xC0) == 0x80) {
            uint32_t cp = ((uint32_t)(b0 & 0x07) << 18) | ((uint32_t)(b1 & 0x3F) << 12) |
                          ((uint32_t)(b2 & 0x3F) << 6) | (uint32_t)(b3 & 0x3F);
            if (cp >= 0x10000 && cp <= 0x10FFFF) {
                *out_cp = cp;
                return 4;
            }
        }
    }
    return 0;
}

static void json_str(const unsigned char *s, size_t n) {
    putchar('"');
    for (size_t i = 0; i < n; ) {
        unsigned char c = s[i];
        if (c == '"' || c == '\\') { putchar('\\'); putchar((int)c); i++; }
        else if (c == '\n') { fputs("\\n", stdout); i++; }
        else if (c == '\r') { fputs("\\r", stdout); i++; }
        else if (c == '\t') { fputs("\\t", stdout); i++; }
        else if (c < 0x20 || c == 0x7f) { printf("\\u%04x", c); i++; }
        else if (c < 0x80) { putchar((int)c); i++; }
        else {
            uint32_t cp = 0;
            size_t adv = valid_utf8_seq(s + i, n - i, &cp);
            if (adv == 0) {
                printf("\\u%04x", c);
                i++;
            } else if (cp >= 0x80 && cp <= 0x9F) {
                printf("\\u%04x", (unsigned)cp);
                i += adv;
            } else {
                fwrite(s + i, 1, adv, stdout);
                i += adv;
            }
        }
    }
    putchar('"');
}

static int eq_ci(const lxb_char_t *a, size_t alen, const char *lit) {
    size_t blen = strlen(lit);
    return alen == blen && strncasecmp((const char *)a, lit, blen) == 0;
}

static int is_js_mime_essence(const lxb_char_t *s, size_t n) {
    static const char *const mimes[] = {
        "application/ecmascript", "application/javascript",
        "application/x-ecmascript", "application/x-javascript",
        "text/ecmascript", "text/javascript",
        "text/javascript1.0", "text/javascript1.1", "text/javascript1.2",
        "text/javascript1.3", "text/javascript1.4", "text/javascript1.5",
        "text/jscript", "text/livescript",
        "text/x-ecmascript", "text/x-javascript"
    };
    for (size_t i = 0; i < sizeof(mimes) / sizeof(mimes[0]); i++) {
        size_t mlen = strlen(mimes[i]);
        if (n == mlen && strncasecmp((const char *)s, mimes[i], mlen) == 0)
            return 1;
    }
    return 0;
}

static const char *classify_script_type(const lxb_html_token_t *tok) {
    int type_count = 0;
    const lxb_html_token_attr_t *type_attr = NULL;
    for (lxb_html_token_attr_t *a = tok->attr_first; a; a = a->next) {
        if (!span_ok(a->name_begin, a->name_end)) return "unknown";
        size_t nlen = (size_t)(a->name_end - a->name_begin);
        if (!eq_ci(a->name_begin, nlen, "type")) continue;
        type_count++;
        if (type_count > 1) return "unknown";
        type_attr = a;
    }
    if (type_count == 0) return "classic";
    if (!type_attr->value_begin && !type_attr->value_end) return "classic";
    if (!span_ok(type_attr->value_begin, type_attr->value_end)) return "unknown";
    const lxb_char_t *s = type_attr->value_begin;
    size_t n = (size_t)(type_attr->value_end - type_attr->value_begin);
    /* Only truly empty type="" defaults to classic; whitespace-only is unknown per WHATWG. */
    if (n == 0) return "classic";
    /* Fail closed on HTML character references inside type=. */
    if (memchr(s, '&', n) != NULL) return "unknown";
    while (n > 0 && (s[0] == ' ' || s[0] == '\t' || s[0] == '\n' || s[0] == '\f' || s[0] == '\r')) {
        s++;
        n--;
    }
    while (n > 0 && (s[n - 1] == ' ' || s[n - 1] == '\t' || s[n - 1] == '\n' || s[n - 1] == '\f' || s[n - 1] == '\r'))
        n--;
    if (eq_ci(s, n, "module")) return "module";
    if (is_js_mime_essence(s, n)) return "classic";
    return "unknown";
}

static int starts_js_url(const lxb_char_t *v, size_t n) {
    size_t i = 0;
    while (i < n && v[i] <= 0x20) i++;
    if (n - i < 11) return 0;
    return strncasecmp((const char *)(v + i), "javascript:", 11) == 0;
}

static lxb_html_token_t *on_token(lxb_html_tokenizer_t *tkz,
                                  lxb_html_token_t *tok, void *ctx) {
    (void)ctx;
    if (tok->tag_id == LXB_TAG__END_OF_FILE) return tok;
    if (tok->tag_id == LXB_TAG__TEXT) {
        if (g_in_script && span_ok(tok->begin, tok->end) && !g_script_has_body) {
            g_script_body_start = (size_t)(tok->begin - g_base);
            g_script_has_body = 1;
        }
        return tok;
    }
    if (tok->tag_id == LXB_TAG_NOSCRIPT) g_saw_noscript = 1;
    if (tok->tag_id == LXB_TAG_BASE) g_saw_base = 1;
    if (tok->tag_id == LXB_TAG_TEMPLATE) g_saw_template = 1;
    if (tok->tag_id == LXB_TAG_OBJECT || tok->tag_id == LXB_TAG_EMBED) g_saw_object_embed = 1;
    if (tok->tag_id == LXB_TAG_SVG || tok->tag_id == LXB_TAG_MATH) g_saw_foreign_content = 1;
    if (span_ok(tok->begin, tok->end) &&
        eq_ci(tok->begin, (size_t)(tok->end - tok->begin), "webview"))
        g_saw_webview = 1;
    if (tok->tag_id == LXB_TAG_META && !(tok->type & LXB_HTML_TOKEN_TYPE_CLOSE)) {
        for (lxb_html_token_attr_t *a = tok->attr_first; a; a = a->next) {
            if (!span_ok(a->name_begin, a->name_end))
                continue;
            size_t nlen = (size_t)(a->name_end - a->name_begin);
            if (eq_ci(a->name_begin, nlen, "http-equiv") && span_ok(a->value_begin, a->value_end)) {
                size_t vlen = (size_t)(a->value_end - a->value_begin);
                if (eq_ci(a->value_begin, vlen, "refresh")) g_saw_meta_refresh = 1;
                if (eq_ci(a->value_begin, vlen, "content-type")) g_saw_meta_content_type = 1;
            }
            if (eq_ci(a->name_begin, nlen, "charset")) {
                g_meta_charset_count++;
                if (!span_ok(a->value_begin, a->value_end)) {
                    g_meta_charset_non_utf8 = 1;
                } else {
                    size_t vlen = (size_t)(a->value_end - a->value_begin);
                    if (!is_strict_utf8_label(a->value_begin, vlen))
                        g_meta_charset_non_utf8 = 1;
                }
            }
        }
    }
    if (!(tok->type & LXB_HTML_TOKEN_TYPE_CLOSE)) {
        for (lxb_html_token_attr_t *a = tok->attr_first; a; a = a->next) {
            if (!span_ok(a->name_begin, a->name_end))
                continue;
            size_t nlen = (size_t)(a->name_end - a->name_begin);
            if (nlen > 2 && strncasecmp((const char *)a->name_begin, "on", 2) == 0)
                g_saw_event_attr = 1;
            if (tok->tag_id == LXB_TAG_IFRAME && eq_ci(a->name_begin, nlen, "srcdoc"))
                g_saw_iframe_srcdoc = 1;
            if (span_ok(a->value_begin, a->value_end)) {
                size_t vlen = (size_t)(a->value_end - a->value_begin);
                if (starts_js_url(a->value_begin, vlen)) g_saw_js_url = 1;
            }
        }
    }
    if (tok->tag_id == LXB_TAG_SCRIPT && !(tok->type & LXB_HTML_TOKEN_TYPE_CLOSE)) {
        size_t tag_start = span_ok(tok->begin, tok->end) ? (size_t)(tok->begin - g_base) : 0;
        size_t tag_end = span_ok(tok->begin, tok->end) ? (size_t)(tok->end - g_base) : 0;
        int src_count = 0;
        if (tag_start > 0 && g_base[tag_start - 1] == '<') tag_start--;
        if (tag_end < g_len && g_base[tag_end] == '>') tag_end++;
        g_in_script = 1;
        g_script_tag_start = tag_start;
        g_script_has_src = 0;
        g_script_has_body = 0;
        g_script_body_start = 0;
        g_script_type = classify_script_type(tok);
        for (lxb_html_token_attr_t *a = tok->attr_first; a; a = a->next) {
            if (!span_ok(a->name_begin, a->name_end))
                continue;
            size_t nlen = (size_t)(a->name_end - a->name_begin);
            if (!eq_ci(a->name_begin, nlen, "src")) continue;
            src_count++;
            if (src_count > 1) {
                g_saw_duplicate_src = 1;
                continue;
            }
            g_script_has_src = 1;
            size_t ns = (size_t)(a->name_begin - g_base);
            size_t ne = (size_t)(a->name_end - g_base);
            size_t vs = span_ok(a->value_begin, a->value_end) ? (size_t)(a->value_begin - g_base) : 0;
            size_t ve = span_ok(a->value_begin, a->value_end) ? (size_t)(a->value_end - g_base) : 0;
            printf("%s{\"kind\":\"external\",\"script_type\":\"%s\",\"tag_start\":%zu,\"tag_end\":%zu,\"name_start\":%zu,\"name_end\":%zu,\"value_start\":%zu,\"value_end\":%zu,\"raw_value\":",
                   g_first ? "" : ",", g_script_type, tag_start, tag_end, ns, ne, vs, ve);
            json_str(g_base + vs, ve >= vs ? ve - vs : 0);
            putchar('}');
            g_first = 0;
        }
        lxb_html_tokenizer_tmp_tag_id_set(tkz, LXB_TAG_SCRIPT);
        lxb_html_tokenizer_state_set(tkz, lxb_html_tokenizer_state_script_data_before);
    } else if (tok->tag_id == LXB_TAG_SCRIPT && (tok->type & LXB_HTML_TOKEN_TYPE_CLOSE)) {
        if (tok->attr_first != NULL) g_saw_malformed_script_end = 1;
        if (g_in_script && !g_script_has_src) {
            size_t end_tag_start = span_ok(tok->begin, tok->end) ? (size_t)(tok->begin - g_base) : g_len;
            if (end_tag_start >= 2 && g_base[end_tag_start - 2] == '<' && g_base[end_tag_start - 1] == '/')
                end_tag_start -= 2;
            size_t bs = g_script_has_body ? g_script_body_start : end_tag_start;
            printf("%s{\"kind\":\"inline\",\"script_type\":\"%s\",\"tag_start\":%zu,\"body_start\":%zu,\"body_end\":%zu}",
                   g_first ? "" : ",", g_script_type ? g_script_type : "unknown", g_script_tag_start, bs, end_tag_start);
            g_first = 0;
        }
        g_in_script = 0;
        g_script_has_body = 0;
        g_script_type = NULL;
    }
    return tok;
}

int main(int argc, char **argv) {
    if (argc != 2) { fprintf(stderr, "usage: drydock-lexbor-gate FILE\n"); return 2; }
    int fd = open(argv[1], O_RDONLY | O_NONBLOCK);
    struct stat st;
    if (fd < 0 || fstat(fd, &st) != 0 || !S_ISREG(st.st_mode) || st.st_size < 0 || st.st_size > LIMIT) {
        if (fd >= 0) close(fd);
        puts("{\"status\":\"resource\",\"coverage\":false,\"candidates\":[]}");
        return 2;
    }
    FILE *f = fdopen(fd, "rb");
    if (!f) {
        close(fd);
        puts("{\"status\":\"resource\",\"coverage\":false,\"candidates\":[]}");
        return 2;
    }
    size_t len = (size_t)st.st_size;
    unsigned char *buf = malloc(len + 1);
    if (!buf || (len && fread(buf, 1, len, f) != len) || fgetc(f) != EOF || ferror(f)) {
        free(buf); fclose(f);
        puts("{\"status\":\"resource\",\"coverage\":false,\"candidates\":[]}");
        return 2;
    }
    fclose(f);
    buf[len] = 0;
    g_base = buf; g_len = len; g_first = 1;

    int bom = 0;
    if (len >= 3 && buf[0] == 0xEF && buf[1] == 0xBB && buf[2] == 0xBF) bom = 8;
    else if (len >= 2 && buf[0] == 0xFE && buf[1] == 0xFF) bom = 16;
    else if (len >= 2 && buf[0] == 0xFF && buf[1] == 0xFE) bom = 16;

    lxb_html_encoding_t em;
    const lxb_char_t *enc_name = NULL;
    size_t enc_len = 0;
    int prescan_valid_utf8 = 0;
    if (lxb_html_encoding_init(&em) != LXB_STATUS_OK) {
        free(buf);
        puts("{\"status\":\"resource\",\"coverage\":false,\"candidates\":[]}");
        return 2;
    }
    int enc_ok = 1;
    enc_name = lxb_html_encoding_prescan(&em, buf, buf + len, &enc_len);
    if (!enc_name) {
        prescan_valid_utf8 = 1;
    } else {
        prescan_valid_utf8 = is_strict_utf8_label(enc_name, enc_len);
    }

    lxb_html_tokenizer_t *tkz = lxb_html_tokenizer_create();
    if (!tkz || lxb_html_tokenizer_init(tkz) != LXB_STATUS_OK) {
        if (tkz) lxb_html_tokenizer_destroy(tkz);
        if (enc_ok) lxb_html_encoding_destroy(&em, false);
        free(buf);
        puts("{\"status\":\"resource\",\"coverage\":false,\"candidates\":[]}");
        return 2;
    }
    lxb_html_tokenizer_keep_duplicate_set(tkz, true);
    lxb_html_tokenizer_callback_token_done_set(tkz, on_token, NULL);
    printf("{\"status\":\"incomplete\",\"coverage\":false,\"bytes\":%zu,\"bom\":%d,\"prescan\":", len, bom);
    if (enc_name) json_str(enc_name, enc_len); else fputs("null", stdout);
    printf(",\"prescan_valid_utf8\":%d,\"candidates\":[", prescan_valid_utf8);
    lxb_status_t st_begin = lxb_html_tokenizer_begin(tkz);
    lxb_status_t st_chunk = st_begin == LXB_STATUS_OK ? lxb_html_tokenizer_chunk(tkz, buf, len) : st_begin;
    lxb_status_t st_end = st_chunk == LXB_STATUS_OK ? lxb_html_tokenizer_end(tkz) : st_chunk;
    int charset_safe = (bom == 0 || bom == 8) && prescan_valid_utf8 &&
                       g_meta_charset_count <= 1 && !g_meta_charset_non_utf8 &&
                       !g_saw_meta_content_type;

    /* Also run the full HTML5 tree builder (stripping UTF-8 BOM first) to measure
     * script node count and quirks mode. */
    size_t tree_scripts = 0;
    int tree_ok = 0;
    const char *compat = "unknown";
    const unsigned char *doc_buf = buf;
    size_t doc_len = len;
    if (bom == 8 && doc_len >= 3) { doc_buf += 3; doc_len -= 3; }
    lxb_html_document_t *doc = lxb_html_document_create();
    if (doc && lxb_html_document_parse(doc, doc_buf, doc_len) == LXB_STATUS_OK) {
        lxb_dom_collection_t *col = lxb_dom_collection_make(&doc->dom_document, 16);
        if (col && lxb_dom_node_by_tag_name(lxb_dom_interface_node(doc), col,
                                            (const lxb_char_t *)"script", 6) == LXB_STATUS_OK) {
            tree_scripts = lxb_dom_collection_length(col);
            tree_ok = 1;
        }
        if (col) lxb_dom_collection_destroy(col, true);
        if (doc->dom_document.compat_mode == LXB_DOM_DOCUMENT_CMODE_NO_QUIRKS) compat = "no-quirks";
        else if (doc->dom_document.compat_mode == LXB_DOM_DOCUMENT_CMODE_QUIRKS) compat = "quirks";
        else if (doc->dom_document.compat_mode == LXB_DOM_DOCUMENT_CMODE_LIMITED_QUIRKS) compat = "limited-quirks";
    }
    if (doc) lxb_html_document_destroy(doc);

    printf("],\"tree\":{\"ok\":%d,\"scripts\":%zu,\"compat\":\"%s\"},\"charset_safe\":%d,\"meta_charset_count\":%d,\"flags\":{\"noscript\":%d,\"iframe_srcdoc\":%d,\"base\":%d,\"meta_refresh\":%d,\"event_attr\":%d,\"js_url\":%d,\"object_embed\":%d,\"template\":%d,\"webview\":%d,\"malformed_script_end\":%d,\"unclosed_script\":%d,\"foreign_content\":%d,\"meta_content_type\":%d,\"duplicate_src\":%d,\"ok\":%d}}\n",
           tree_ok, tree_scripts, compat, charset_safe, g_meta_charset_count,
           g_saw_noscript, g_saw_iframe_srcdoc, g_saw_base, g_saw_meta_refresh,
           g_saw_event_attr, g_saw_js_url, g_saw_object_embed, g_saw_template,
           g_saw_webview, g_saw_malformed_script_end, g_in_script,
           g_saw_foreign_content, g_saw_meta_content_type, g_saw_duplicate_src,
           st_end == LXB_STATUS_OK);
    lxb_html_tokenizer_destroy(tkz);
    if (enc_ok) lxb_html_encoding_destroy(&em, false);
    free(buf);
    return st_end == LXB_STATUS_OK ? 0 : 1;
}
