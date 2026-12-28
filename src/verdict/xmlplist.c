/* An XML property list into bplist.h's tree: a recursive descent over the bytes, bounded by VD_XMLPLIST_MAX_DEPTH. */
#include "xmlplist.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "resources/asciiplist.h"

typedef struct {
    const uint8_t *b;
    size_t n, i;
    char *why;
    size_t whysz;
    int failed, entitlement;
} px;

/* Text being decoded: a string's, a key's or a number's content. */
typedef struct { char *s; size_t n, cap; } tbuf;

static int bad(px *p, const char *what) {
    if (!p->failed) snprintf(p->why, p->whysz, "malformed-xml-plist: %s at %zu", what, p->i);
    p->failed = 1;
    return -1;
}

static int oom(px *p) {
    if (!p->failed) snprintf(p->why, p->whysz, "out of memory");
    p->failed = 1;
    return -1;
}

static int put(px *p, tbuf *t, const void *s, size_t n) {
    if (t->n + n + 1 > t->cap) {
        size_t cap = t->cap ? t->cap : 64;
        while (cap < t->n + n + 1) cap *= 2;
        char *x = realloc(t->s, cap);
        if (!x) return oom(p);
        t->s = x;
        t->cap = cap;
    }
    memcpy(t->s + t->n, s, n);
    t->n += n;
    t->s[t->n] = '\0';
    return 0;
}

static int at(const px *p, const char *lit) {
    size_t l = strlen(lit);
    return p->n - p->i >= l && !memcmp(p->b + p->i, lit, l);
}

static int is_space(uint8_t c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r'; }

static void skip_space(px *p) {
    while (p->i < p->n && is_space(p->b[p->i])) p->i++;
}

/* Past the next END, or -1 when there is none. */
static int skip_past(px *p, const char *end, const char *what) {
    size_t l = strlen(end);
    for (size_t k = p->i; p->n - k >= l; k++)
        if (!memcmp(p->b + k, end, l)) { p->i = k + l; return 0; }
    return bad(p, what);
}

static int consume(px *p, const char *literal) {
    if (!at(p, literal)) return 0;
    p->i += strlen(literal);
    return 1;
}

static int skip_comment(px *p) {
    if (!p->entitlement) return skip_past(p, "-->", "a comment never closed");
    p->i += 4; /* The opener's hyphens cannot be part of the closing delimiter. */
    if (skip_past(p, "--", "a comment never closed")) return -1;
    return consume(p, ">") ? 0 : bad(p, "a double hyphen inside a comment");
}

/* For entitlements, accept familiar XML 1.0 declarations only, immediately
 * after the optional BOM. Never reinterpret a different declared encoding. */
static int entitlement_prolog(px *p) {
    /* After UTF-8 validation, XML 1.0 also excludes most C0 controls and
     * U+FFFE/U+FFFF, even in ignored text such as comments. */
    for (size_t i = p->i; i < p->n; i++) {
        if (p->b[i] < 0x20 && !is_space(p->b[i])) return -1;
        if (p->n - i >= 3 && p->b[i] == 0xef && p->b[i + 1] == 0xbf && p->b[i + 2] >= 0xbe) return -1;
    }
    if (!consume(p, "<?xml")) return 0;
    if (!consume(p, " version=\"1.0\"") && !consume(p, " version='1.0'")) return -1;
    if (consume(p, " encoding=") &&
        !consume(p, "\"UTF-8\"") && !consume(p, "'UTF-8'") &&
        !consume(p, "\"utf-8\"") && !consume(p, "'utf-8'")) return -1;
    skip_space(p);
    return consume(p, "?>") ? 0 : -1;
}

/* Whitespace, comments and, before the value, processing instructions and one DOCTYPE without an internal subset. */
static int skip_misc(px *p, int prolog) {
    int doctype = 0;
    for (;;) {
        skip_space(p);
        if (at(p, "<!--")) {
            if (skip_comment(p)) return -1;
        } else if (prolog && at(p, "<?")) {
            if (p->entitlement) return bad(p, "an unexpected processing instruction");
            if (skip_past(p, "?>", "a processing instruction never closed")) return -1;
        } else if (prolog && at(p, "<!DOCTYPE")) {
            if (p->entitlement) {
                if (doctype) return bad(p, "a second DOCTYPE");
                doctype = 1;
                if (!consume(p, "<!DOCTYPE plist>") &&
                    !consume(p, "<!DOCTYPE plist PUBLIC \"-//Apple//DTD PLIST 1.0//EN\" "
                                "\"http://www.apple.com/DTDs/PropertyList-1.0.dtd\">"))
                    return bad(p, "an unsupported entitlement DOCTYPE");
                continue;
            }
            size_t k = p->i;
            char q = 0;
            for (; k < p->n; k++) {
                char c = (char)p->b[k];
                if (q) { if (c == q) q = 0; }
                else if (c == '"' || c == '\'') q = c;
                else if (c == '[') { p->i = k; return bad(p, "a DOCTYPE with an internal subset"); }
                else if (c == '>') break;
            }
            if (k == p->n) return bad(p, "a DOCTYPE never closed");
            p->i = k + 1;
        } else
            return 0;
    }
}

static int name_char(uint8_t c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '-' || c == ':' || c == '.';
}

/* A start tag at p->i, '<' NAME attributes ('>' | '/>'): its name into name, *empty for '/>'. */
static int start_tag(px *p, char name[16], int *empty) {
    size_t k = 0;
    if (!at(p, "<")) return bad(p, "an element expected");
    p->i++;
    while (p->i < p->n && name_char(p->b[p->i])) {
        if (k == 15) return bad(p, "an element name too long");
        name[k++] = (char)p->b[p->i++];
    }
    name[k] = '\0';
    int version = 0;
    if (!k) return bad(p, "an element expected");
    for (;;) {
        skip_space(p);
        if (p->i >= p->n) return bad(p, "a tag never closed");
        if (at(p, "/>")) { p->i += 2; *empty = 1; return 0; }
        if (at(p, ">")) { p->i++; *empty = 0; return 0; }
        if (!name_char(p->b[p->i])) return bad(p, "a malformed attribute");
        size_t attr = p->i;
        while (p->i < p->n && name_char(p->b[p->i])) p->i++;
        if (p->entitlement) {
            if (strcmp(name, "plist") || version || p->i - attr != 7 || memcmp(p->b + attr, "version", 7))
                return bad(p, "an unexpected entitlement plist attribute");
            version = 1;
        }
        skip_space(p);
        if (!at(p, "=")) return bad(p, "a malformed attribute");
        p->i++;
        skip_space(p);
        if (p->i >= p->n || (p->b[p->i] != '"' && p->b[p->i] != '\'')) return bad(p, "a malformed attribute");
        uint8_t q = p->b[p->i++];
        size_t value = p->i;
        while (p->i < p->n && p->b[p->i] != q) {
            if (p->b[p->i] == '<') return bad(p, "'<' in an attribute");
            p->i++;
        }
        if (p->i >= p->n) return bad(p, "an attribute never closed");
        if (p->entitlement && (p->i - value != 3 || memcmp(p->b + value, "1.0", 3)))
            return bad(p, "an unsupported entitlement plist version");
        p->i++;
    }
}

static int end_tag(px *p, const char *name) {
    if (!at(p, "</")) return bad(p, "a close tag expected");
    p->i += 2;
    size_t l = strlen(name);
    if (p->n - p->i < l || memcmp(p->b + p->i, name, l)) return bad(p, "a close tag that does not match");
    p->i += l;
    skip_space(p);
    if (!at(p, ">")) return bad(p, "a close tag never closed");
    p->i++;
    return 0;
}

static int put_utf8(px *p, tbuf *t, unsigned long cp) {
    uint8_t o[4];
    size_t k;
    if (cp < 0x80) { o[0] = (uint8_t)cp; k = 1; }
    else if (cp < 0x800) { o[0] = (uint8_t)(0xc0 | cp >> 6); o[1] = (uint8_t)(0x80 | (cp & 0x3f)); k = 2; }
    else if (cp < 0x10000) {
        o[0] = (uint8_t)(0xe0 | cp >> 12); o[1] = (uint8_t)(0x80 | (cp >> 6 & 0x3f)); o[2] = (uint8_t)(0x80 | (cp & 0x3f)); k = 3;
    } else {
        o[0] = (uint8_t)(0xf0 | cp >> 18); o[1] = (uint8_t)(0x80 | (cp >> 12 & 0x3f)); o[2] = (uint8_t)(0x80 | (cp >> 6 & 0x3f));
        o[3] = (uint8_t)(0x80 | (cp & 0x3f)); k = 4;
    }
    return put(p, t, o, k);
}

/* An entity at p->i, '&' ... ';', decoded into t. */
static int entity(px *p, tbuf *t) {
    static const struct { const char *name, *text; } named[] = {
        { "&lt;", "<" }, { "&gt;", ">" }, { "&amp;", "&" }, { "&quot;", "\"" }, { "&apos;", "'" },
    };
    for (size_t k = 0; k < sizeof named / sizeof *named; k++)
        if (at(p, named[k].name)) { p->i += strlen(named[k].name); return put(p, t, named[k].text, 1); }
    if (!at(p, "&#")) return bad(p, "an entity that is not one of XML's five");
    size_t k = p->i + 2;
    int hex = k < p->n && p->b[k] == 'x';
    unsigned long cp = 0;
    size_t digits = 0;
    if (hex) k++;
    for (; k < p->n && p->b[k] != ';'; k++, digits++) {
        uint8_t c = p->b[k];
        unsigned d;
        if (c >= '0' && c <= '9') d = c - '0';
        else if (hex && c >= 'a' && c <= 'f') d = c - 'a' + 10;
        else if (hex && c >= 'A' && c <= 'F') d = c - 'A' + 10;
        else return bad(p, "a malformed character reference");
        cp = cp * (hex ? 16 : 10) + d;
        if (cp > 0x10ffff) return bad(p, "a character reference past U+10FFFF");
    }
    if (k >= p->n || !digits) return bad(p, "a malformed character reference");
    if (cp == 0 || (cp >= 0xd800 && cp <= 0xdfff)) return bad(p, "a character reference to NUL or a surrogate");
    if (p->entitlement && ((cp < 0x20 && !is_space((uint8_t)cp)) || cp == 0xfffe || cp == 0xffff))
        return bad(p, "an invalid XML character reference");
    p->i = k + 1;
    return put_utf8(p, t, cp);
}

/* An element's text up to its close tag, entities and CDATA decoded, comments skipped; then the close tag. */
static int text(px *p, const char *name, tbuf *t) {
    if (put(p, t, "", 0)) return -1;
    for (;;) {
        size_t s = p->i;
        while (p->i < p->n && p->b[p->i] != '<' && p->b[p->i] != '&') {
            if (p->entitlement && p->b[p->i] == ']' && at(p, "]]>")) return bad(p, "]]> outside CDATA");
            p->i++;
        }
        if (put(p, t, p->b + s, p->i - s)) return -1;
        if (p->i >= p->n) return bad(p, "an element never closed");
        if (p->b[p->i] == '&') {
            if (entity(p, t)) return -1;
        } else if (at(p, "<![CDATA[")) {
            p->i += 9;
            s = p->i;
            if (skip_past(p, "]]>", "a CDATA section never closed")) return -1;
            if (put(p, t, p->b + s, p->i - 3 - s)) return -1;
        } else if (at(p, "<!--")) {
            if (skip_comment(p)) return -1;
        } else if (at(p, "</")) {
            return end_tag(p, name);
        } else
            return bad(p, "an element inside a text element");
    }
}

/* T's text without the whitespace around it, NUL-terminated in place. */
static char *trimmed(tbuf *t) {
    char *s = t->s, *e = t->s + t->n;
    while (s < e && is_space((uint8_t)*s)) s++;
    while (e > s && is_space((uint8_t)e[-1])) e--;
    *e = '\0';
    return s;
}

static BpNode *integer(px *p, tbuf *t) {
    const char *s = trimmed(t);
    int neg = *s == '-';
    if (*s == '-' || *s == '+') s++;
    int hex = s[0] == '0' && (s[1] == 'x' || s[1] == 'X');
    if (hex) s += 2;
    unsigned long long v = 0, lim = neg ? 9223372036854775808ull : 9223372036854775807ull;
    if (!*s) { bad(p, "an integer with no digits"); return NULL; }
    for (; *s; s++) {
        unsigned d;
        if (*s >= '0' && *s <= '9') d = (unsigned)(*s - '0');
        else if (hex && *s >= 'a' && *s <= 'f') d = (unsigned)(*s - 'a' + 10);
        else if (hex && *s >= 'A' && *s <= 'F') d = (unsigned)(*s - 'A' + 10);
        else { bad(p, "an integer that is not digits"); return NULL; }
        unsigned base = hex ? 16 : 10;
        if (v > (lim - d) / base) { bad(p, "an integer past int64"); return NULL; }
        v = v * base + d;
    }
    int64_t iv = neg ? (v == 9223372036854775808ull ? INT64_MIN : -(int64_t)v) : (int64_t)v;
    BpNode *x = bp_int(iv);
    if (!x) oom(p);
    return x;
}

static BpNode *real(px *p, tbuf *t) {
    char *s = trimmed(t), *end;
    if (!*s) { bad(p, "a real with no digits"); return NULL; }
    errno = 0;
    double d = strtod(s, &end);
    if (*end || errno == ERANGE) { bad(p, "a real that is not a number"); return NULL; }
    BpNode *x = bp_real(d);
    if (!x) oom(p);
    return x;
}

static int b64(uint8_t c) {
    if (c >= 'A' && c <= 'Z') return c - 'A';
    if (c >= 'a' && c <= 'z') return c - 'a' + 26;
    if (c >= '0' && c <= '9') return c - '0' + 52;
    if (c == '+') return 62;
    if (c == '/') return 63;
    return -1;
}

static BpNode *data(px *p, tbuf *t) {
    uint8_t *o = malloc(t->n / 4 * 3 + 3);
    size_t on = 0, q = 0, pad = 0;
    unsigned long acc = 0;
    if (!o) { oom(p); return NULL; }
    for (size_t k = 0; k < t->n; k++) {
        uint8_t c = (uint8_t)t->s[k];
        if (is_space(c)) continue;
        int v = c == '=' ? 0 : b64(c);
        if (v < 0 || (pad && c != '=')) { free(o); bad(p, "data that is not base64"); return NULL; }
        if (c == '=') pad++;
        acc = acc << 6 | (unsigned long)v;
        if (++q == 4) {
            if (pad > 2) { free(o); bad(p, "data that is not base64"); return NULL; }
            o[on++] = (uint8_t)(acc >> 16);
            if (pad < 2) o[on++] = (uint8_t)(acc >> 8);
            if (pad < 1) o[on++] = (uint8_t)acc;
            q = 0;
            acc = 0;
        }
    }
    if (q) { free(o); bad(p, "data whose base64 is cut short"); return NULL; }
    BpNode *x = bp_data(o, on);
    free(o);
    if (!x) oom(p);
    return x;
}

static BpNode *value(px *p, int depth);

/* The children of an array or dict, up to its close tag. */
static BpNode *container(px *p, const char *name, int depth) {
    int dict = !strcmp(name, "dict");
    BpNode *c = dict ? bp_dict() : bp_array();
    tbuf key = { NULL, 0, 0 };
    if (!c) { oom(p); return NULL; }
    if (depth > VD_XMLPLIST_MAX_DEPTH) { bad(p, "nesting deeper than 512"); bp_free(c); return NULL; }
    for (;;) {
        if (skip_misc(p, 0)) break;
        if (p->i >= p->n) { bad(p, "an element never closed"); break; }
        if (at(p, "</")) {
            if (end_tag(p, name)) break;
            free(key.s);
            return c;
        }
        if (!at(p, "<")) { bad(p, "text inside an array or dict"); break; }
        if (dict) {
            char tag[16];
            int empty;
            if (start_tag(p, tag, &empty)) break;
            if (strcmp(tag, "key")) { bad(p, "a dict value without a key"); break; }
            key.n = 0;
            if (empty ? put(p, &key, "", 0) : text(p, "key", &key)) break;
            if (strlen(key.s) != key.n) { bad(p, "a key that holds NUL"); break; }
            if (skip_misc(p, 0)) break;
            if (at(p, "</")) { bad(p, "a key without a value"); break; }
            BpNode *v = value(p, depth);
            if (!v || bp_set(c, key.s, v)) { if (v) oom(p); break; }
        } else {
            BpNode *v = value(p, depth);
            if (!v || bp_push(c, v)) { if (v) oom(p); break; }
        }
    }
    free(key.s);
    bp_free(c);
    return NULL;
}

/* One value element at p->i. */
static BpNode *value(px *p, int depth) {
    char tag[16];
    int empty;
    tbuf t = { NULL, 0, 0 };
    BpNode *x = NULL;
    if (start_tag(p, tag, &empty)) return NULL;
    if (!strcmp(tag, "dict") || !strcmp(tag, "array")) {
        if (empty) {
            x = !strcmp(tag, "dict") ? bp_dict() : bp_array();
            if (!x) oom(p);
            return x;
        }
        return container(p, tag, depth + 1);
    }
    if (!strcmp(tag, "true") || !strcmp(tag, "false")) {
        if (!empty) {
            skip_space(p);
            if (end_tag(p, tag)) return NULL;
        }
        if (!(x = bp_bool(tag[0] == 't'))) oom(p);
        return x;
    }
    static const char *const texts[] = { "string", "integer", "real", "date", "data" };
    size_t k = 0;
    while (k < sizeof texts / sizeof *texts && strcmp(tag, texts[k])) k++;
    if (k == sizeof texts / sizeof *texts) { bad(p, "an element a property list does not have"); return NULL; }
    if (empty ? put(p, &t, "", 0) : text(p, tag, &t)) { free(t.s); return NULL; }
    switch (k) {
    case 0: case 3:
        if (!(x = bp_string(t.s, t.n))) oom(p);
        break;
    case 1: x = integer(p, &t); break;
    case 2: x = real(p, &t); break;
    default: x = data(p, &t); break;
    }
    free(t.s);
    return x;
}

static int read_plist(const uint8_t *buf, size_t n, BpNode **root, char *why, size_t whysz, int entitlement) {
    px p = { buf, n, 0, why, whysz, 0, entitlement };
    *root = NULL;
    size_t badat = ap_utf8_bad(buf, n);
    if (badat < n) { p.i = badat; return bad(&p, "bytes that are not UTF-8"), 4; }
    if (at(&p, "\xef\xbb\xbf")) p.i = 3;
    if (entitlement && entitlement_prolog(&p)) return 4;
    if (skip_misc(&p, 1)) return 4;
    char tag[16];
    int empty, wrapped = 0;
    size_t s = p.i;
    if (at(&p, "<plist") && p.i + 6 < n && !name_char(buf[p.i + 6])) {
        if (start_tag(&p, tag, &empty)) return 4;
        if (empty) return bad(&p, "a plist with no value"), 4;
        wrapped = 1;
        if (skip_misc(&p, 0)) return 4;
        if (at(&p, "</")) return bad(&p, "a plist with no value"), 4;
    } else
        p.i = s;
    BpNode *v = value(&p, 0);
    if (!v) return 4;
    if (skip_misc(&p, 0) || (wrapped && end_tag(&p, "plist")) || skip_misc(&p, 0)) { bp_free(v); return 4; }
    if (p.i != n) {
        bp_free(v);
        return bad(&p, wrapped ? "something after </plist>" : "something after the value"), 4;
    }
    *root = v;
    return 0;
}

int vd_xmlplist_read(const uint8_t *buf, size_t n, BpNode **root, char *why, size_t whysz) {
    return read_plist(buf, n, root, why, whysz, 0);
}

int vd_xmlplist_read_entitlements(const uint8_t *buf, size_t n, BpNode **root) {
    return read_plist(buf, n, root, NULL, 0, 1);
}
