/*
 * The walker's ASAR reader. Bytes 0-15 are four uint32 LE: 4, the header
 * pickle's size H, its payload's size, and the JSON index's length J; the
 * index follows, and file data starts at 8 + H. A member marked unpacked is
 * read from NAME.unpacked beside the archive, only when the archive is a
 * file in a directory input, and never through a link.
 */
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "walk_int.h"

#define ASAR_MAX_NESTING 256
#define ASAR_PATH_BYTES_PER_INDEX_BYTE 32

static uint32_t le32(const uint8_t *p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }

int mwi_is_asar(const uint8_t *p, size_t n) {
    if (n < 18 || le32(p) != 4) return 0;
    uint64_t h = le32(p + 4), pl = le32(p + 8), j = le32(p + 12);
    return h + 8 <= n && pl + 4 <= h && j + 4 <= pl && j >= 2 && p[16] == '{';
}

/* A bounded JSON reader: objects, arrays, strings, integers, true, false and
 * null, nested at most ASAR_MAX_NESTING deep. Each returns 0, J_BAD, or
 * MW_NOMEM. */
enum { J_BAD = 1 };
typedef struct { const uint8_t *s, *e; unsigned depth; } jr;

static int j_peek(jr *r) {
    while (r->s < r->e && (*r->s == ' ' || *r->s == '\t' || *r->s == '\n' || *r->s == '\r')) r->s++;
    return r->s < r->e ? *r->s : -1;
}

static int j_eat(jr *r, int c) {
    if (j_peek(r) != c) return 0;
    r->s++;
    return 1;
}

static int j_open(jr *r, int c) {
    if (!j_eat(r, c) || ++r->depth > ASAR_MAX_NESTING) return J_BAD;
    return 0;
}

static int j_hex4(const uint8_t **s, const uint8_t *e, unsigned *v) {
    if (e - *s < 4) return J_BAD;
    *v = 0;
    for (int i = 0; i < 4; i++) {
        int c = *(*s)++;
        int d = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
        if (d < 0) return J_BAD;
        *v = *v << 4 | (unsigned)d;
    }
    return 0;
}

/* A string, decoded to UTF-8 into *out (NUL-terminated; *len bytes, which may
 * include NULs). Decoding never lengthens it. */
static int j_string(jr *r, char **out, size_t *len) {
    *out = NULL;
    if (!j_eat(r, '"')) return J_BAD;
    const uint8_t *s = r->s, *e = s;
    while (e < r->e && *e != '"') {
        if (*e == '\\') {
            if (r->e - e < 2) return J_BAD;
            e += 2;
        } else {
            e++;
        }
    }
    if (e >= r->e) return J_BAD;
    r->s = e + 1;
    char *b = malloc((size_t)(e - s) + 1), *o = b;
    if (!b) return MW_NOMEM;
    while (s < e) {
        unsigned c = *s++;
        if (c < 0x20) goto bad;
        if (c != '\\') { *o++ = (char)c; continue; }
        switch (c = *s++) {
        case '"': case '\\': case '/': *o++ = (char)c; continue;
        case 'b': *o++ = '\b'; continue;
        case 'f': *o++ = '\f'; continue;
        case 'n': *o++ = '\n'; continue;
        case 'r': *o++ = '\r'; continue;
        case 't': *o++ = '\t'; continue;
        case 'u': break;
        default: goto bad;
        }
        if (j_hex4(&s, e, &c)) goto bad;
        if (c >= 0xdc00 && c <= 0xdfff) goto bad;
        if (c >= 0xd800 && c <= 0xdbff) {
            unsigned lo;
            if (e - s < 6 || s[0] != '\\' || s[1] != 'u') goto bad;
            s += 2;
            if (j_hex4(&s, e, &lo) || lo < 0xdc00 || lo > 0xdfff) goto bad;
            c = 0x10000 + ((c - 0xd800) << 10) + (lo - 0xdc00);
        }
        if (c < 0x80) {
            *o++ = (char)c;
        } else if (c < 0x800) {
            *o++ = (char)(0xc0 | c >> 6);
            *o++ = (char)(0x80 | (c & 0x3f));
        } else if (c < 0x10000) {
            *o++ = (char)(0xe0 | c >> 12);
            *o++ = (char)(0x80 | (c >> 6 & 0x3f));
            *o++ = (char)(0x80 | (c & 0x3f));
        } else {
            *o++ = (char)(0xf0 | c >> 18);
            *o++ = (char)(0x80 | (c >> 12 & 0x3f));
            *o++ = (char)(0x80 | (c >> 6 & 0x3f));
            *o++ = (char)(0x80 | (c & 0x3f));
        }
    }
    *o = '\0';
    *out = b;
    *len = (size_t)(o - b);
    return 0;
bad:
    free(b);
    return J_BAD;
}

/* An integer; *ok is cleared when it is negative or past uint64. */
static int j_int(jr *r, uint64_t *v, int *ok) {
    int neg = j_eat(r, '-');
    *v = 0;
    if (r->s >= r->e || *r->s < '0' || *r->s > '9') return J_BAD;
    while (r->s < r->e && *r->s >= '0' && *r->s <= '9') {
        unsigned d = (unsigned)(*r->s++ - '0');
        if (*v > (UINT64_MAX - d) / 10) *ok = 0;
        else *v = *v * 10 + d;
    }
    if (r->s < r->e && (*r->s == '.' || *r->s == 'e' || *r->s == 'E')) return J_BAD;
    if (neg) *ok = 0;
    return 0;
}

static int j_word(jr *r, const char *w) {
    size_t k = strlen(w);
    j_peek(r);
    if ((size_t)(r->e - r->s) < k || memcmp(r->s, w, k) != 0) return J_BAD;
    r->s += k;
    return 0;
}

static int j_skip(jr *r);

/* The rest of an object or array whose opening r has passed: each member is
 * read by `each` (keys first, for an object). */
static int j_members(jr *r, int close, int (*each)(jr *r, void *arg, char *key, size_t klen), void *arg) {
    int rc = 0;
    if (j_eat(r, close)) { r->depth--; return 0; }
    for (;;) {
        char *key = NULL;
        size_t klen = 0;
        if (close == '}') {
            if ((rc = j_string(r, &key, &klen)) != 0) return rc;
            if (!j_eat(r, ':')) { free(key); return J_BAD; }
        }
        rc = each(r, arg, key, klen);
        if (rc) return rc;
        if (j_eat(r, ',')) continue;
        if (!j_eat(r, close)) return J_BAD;
        r->depth--;
        return 0;
    }
}

static int j_skip_each(jr *r, void *arg, char *key, size_t klen) {
    (void)arg; (void)klen;
    free(key);
    return j_skip(r);
}

static int j_skip(jr *r) {
    uint64_t v;
    int ok = 1, c = j_peek(r), rc;
    char *s;
    size_t n;
    switch (c) {
    case '{': case '[':
        if ((rc = j_open(r, c)) != 0) return rc;
        return j_members(r, c == '{' ? '}' : ']', j_skip_each, NULL);
    case '"':
        rc = j_string(r, &s, &n);
        free(s);
        return rc;
    case 't': return j_word(r, "true");
    case 'f': return j_word(r, "false");
    case 'n': return j_word(r, "null");
    default: return j_int(r, &v, &ok);
    }
}

enum { E_FILE, E_DIR, E_LINK };

typedef struct asar asar;
typedef struct {
    asar *a;
    char *path;             /* the keys from the root, joined by '/' */
    size_t plen, klen;      /* klen: the last key's own bytes, which end path */
    const char *problem;
    int kind, unpacked, executable;
    uint64_t size, offset;
    char *link, *target;    /* E_LINK: as recorded, and the target's address */
    size_t llen;
} asar_ent;

struct asar {
    walker *w;
    const uint8_t *data;    /* the file data after the header */
    size_t dlen;
    const char *host;       /* the archive's host path, when it is a file in a directory input */
    asar_ent *e;
    size_t k, cap;
    uint64_t path_bytes, path_cap;  /* every recorded path's bytes, and their bound */
};

typedef struct { asar *a; const char *prefix; size_t plen; int record; } dir_ctx;

typedef struct {
    asar *a;
    size_t idx;             /* the entry's index, or SIZE_MAX when it is not recorded */
    int record_kids, has_files, has_size, has_offset, has_link, bad;
} ent_ctx;

static int parse_files(jr *r, asar *a, const char *prefix, size_t plen, int record);

static int ent_each(jr *r, void *arg, char *key, size_t klen) {
    ent_ctx *c = arg;
    asar_ent *e = c->idx == SIZE_MAX ? NULL : &c->a->e[c->idx];
    int rc = 0, ok = 1;
    uint64_t v = 0;
    if (klen == 5 && memcmp(key, "files", 5) == 0) {
        c->has_files = 1;
        if (j_peek(r) == '{') rc = parse_files(r, c->a, e ? e->path : "", e ? e->plen : 0, c->record_kids && e);
        else { c->bad = 1; rc = j_skip(r); }
    } else if (klen == 4 && memcmp(key, "size", 4) == 0) {
        int t = j_peek(r);
        if (t == '-' || (t >= '0' && t <= '9')) rc = j_int(r, &v, &ok);
        else { ok = 0; rc = j_skip(r); }
        if (!ok) c->bad = 1;
        else if (e) e->size = v;
        c->has_size = 1;
    } else if (klen == 6 && memcmp(key, "offset", 6) == 0) {
        int t = j_peek(r);
        if (t == '"') {
            char *s;
            size_t n;
            if ((rc = j_string(r, &s, &n)) == 0) {
                ok = n > 0;
                for (size_t i = 0; i < n && ok; i++) {
                    unsigned d = (unsigned)(s[i] - '0');
                    if (s[i] < '0' || s[i] > '9' || v > (UINT64_MAX - d) / 10) ok = 0;
                    else v = v * 10 + d;
                }
                free(s);
            }
        } else if (t == '-' || (t >= '0' && t <= '9')) {
            rc = j_int(r, &v, &ok);
        } else {
            ok = 0;
            rc = j_skip(r);
        }
        if (!ok) c->bad = 1;
        else if (e) e->offset = v;
        c->has_offset = 1;
    } else if (klen == 8 && memcmp(key, "unpacked", 8) == 0) {
        if (j_peek(r) == 't') { rc = j_word(r, "true"); if (e) e->unpacked = 1; }
        else rc = j_skip(r);
    } else if (klen == 10 && memcmp(key, "executable", 10) == 0) {
        if (j_peek(r) == 't') { rc = j_word(r, "true"); if (e) e->executable = 1; }
        else rc = j_skip(r);
    } else if (klen == 4 && memcmp(key, "link", 4) == 0) {
        if (j_peek(r) == '"') {
            char *s;
            size_t n;
            if ((rc = j_string(r, &s, &n)) == 0) {
                e = c->idx == SIZE_MAX ? NULL : &c->a->e[c->idx];
                if (e && !e->link) { e->link = s; e->llen = n; }
                else free(s);
                c->has_link = 1;
            }
        } else {
            c->bad = 1;
            rc = j_skip(r);
        }
    } else {
        rc = j_skip(r);
    }
    free(key);
    return rc;
}

/* The entry named key, below prefix, as its value at r describes it. */
static int dir_each(jr *r, void *arg, char *key, size_t klen) {
    dir_ctx *d = arg;
    asar *a = d->a;
    ent_ctx c;
    memset(&c, 0, sizeof c);
    c.a = a;
    c.idx = SIZE_MAX;
    int bad_name = klen == 0 || memchr(key, '\0', klen) || memchr(key, '/', klen);
    if (d->record) {
        if (a->k == a->cap) {
            size_t nc = a->cap ? a->cap * 2 : 16;
            asar_ent *ne = realloc(a->e, nc * sizeof *ne);
            if (!ne) { free(key); return MW_NOMEM; }
            a->e = ne;
            a->cap = nc;
        }
        asar_ent *e = &a->e[a->k];
        memset(e, 0, sizeof *e);
        e->plen = d->plen ? d->plen + 1 + klen : klen;
        e->klen = klen;
        if ((a->path_bytes += e->plen + 1) > a->path_cap) { free(key); return J_BAD; }
        if (!(e->path = malloc(e->plen + 1))) { free(key); return MW_NOMEM; }
        if (d->plen) {
            memcpy(e->path, d->prefix, d->plen);
            e->path[d->plen] = '/';
        }
        memcpy(e->path + e->plen - klen, key, klen);
        e->path[e->plen] = '\0';
        if (bad_name) e->problem = "bad name";
        c.idx = a->k++;
    }
    free(key);
    c.record_kids = !bad_name;
    int rc;
    if (j_peek(r) == '{') {
        if ((rc = j_open(r, '{')) != 0) return rc;
        rc = j_members(r, '}', ent_each, &c);
    } else {
        c.bad = 1;
        rc = j_skip(r);
    }
    if (rc || c.idx == SIZE_MAX) return rc;
    asar_ent *e = &a->e[c.idx];
    e->a = a;
    e->kind = c.has_files ? E_DIR : c.has_link ? E_LINK : E_FILE;
    if (c.bad || (e->kind == E_FILE && (!c.has_size || (!e->unpacked && !c.has_offset))))
        if (!e->problem) e->problem = "malformed asar entry";
    return 0;
}

static int parse_files(jr *r, asar *a, const char *prefix, size_t plen, int record) {
    dir_ctx d = { a, prefix, plen, record };
    int rc = j_open(r, '{');
    return rc ? rc : j_members(r, '}', dir_each, &d);
}

typedef struct { asar *a; int has_files; } top_ctx;

static int top_each(jr *r, void *arg, char *key, size_t klen) {
    top_ctx *t = arg;
    int files = klen == 5 && memcmp(key, "files", 5) == 0;
    free(key);
    if (!files) return j_skip(r);
    t->has_files = 1;
    return j_peek(r) == '{' ? parse_files(r, t->a, "", 0, 1) : J_BAD;
}

static int parse_index(asar *a, const uint8_t *json, size_t j) {
    jr r = { json, json + j, 0 };
    top_ctx t = { a, 0 };
    int rc = j_open(&r, '{');
    if (!rc) rc = j_members(&r, '}', top_each, &t);
    if (!rc && (!t.has_files || j_peek(&r) != -1)) rc = J_BAD;
    return rc;
}

/* The components of path, '.' dropped and '..' taken back, joined by '/'
 * into out (as long as path). 0, or -1 when they climb above the start. */
static int lexical(const char *path, size_t len, char *out, size_t *olen) {
    size_t o = 0, i = 0;
    while (i < len) {
        size_t j = i;
        while (j < len && path[j] != '/') j++;
        size_t cl = j - i;
        if (cl == 2 && path[i] == '.' && path[i + 1] == '.') {
            if (!o) return -1;
            while (o && out[o - 1] != '/') o--;
            if (o) o--;
        } else if (cl && !(cl == 1 && path[i] == '.')) {
            if (o) out[o++] = '/';
            memcpy(out + o, path + i, cl);
            o += cl;
        }
        i = j + 1;
    }
    out[o] = '\0';
    *olen = o;
    return 0;
}

static int unpacked_load(walker *w, asar_ent *e, const uint8_t **p, size_t *n, uint8_t **owned, const char **problem, int *mode) {
    const asar *a = e->a;
    size_t hl = a->host ? strlen(a->host) : 0, rl;
    char *rel = malloc(e->plen + 1);
    if (!rel) return MW_NOMEM;
    if (lexical(e->path, e->plen, rel, &rl) != 0) { *problem = "unpacked file escapes its directory"; free(rel); return 0; }
    if (!a->host) { *problem = "unpacked file not reachable"; free(rel); return 0; }
    if (!rl) { *problem = "unpacked file is not a regular file"; free(rel); return 0; }
    char *h = malloc(hl + 9 + 1 + rl + 1);
    if (!h) { free(rel); return MW_NOMEM; }
    memcpy(h, a->host, hl);
    memcpy(h + hl, ".unpacked", 10);
    struct stat st;
    size_t at = hl + 9, i = 0;
    for (;;) {
        if (lstat(h, &st) != 0) { *problem = "unpacked file missing"; break; }
        if (S_ISLNK(st.st_mode)) { *problem = "unpacked file is behind a link"; break; }
        if (i > rl) {
            if (!S_ISREG(st.st_mode)) *problem = "unpacked file is not a regular file";
            break;
        }
        if (!S_ISDIR(st.st_mode)) { *problem = "unpacked file missing"; break; }
        size_t j = i;
        while (j < rl && rel[j] != '/') j++;
        h[at++] = '/';
        memcpy(h + at, rel + i, j - i);
        at += j - i;
        h[at] = '\0';
        i = j + 1;
    }
    free(rel);
    if (*problem) { free(h); return 0; }
    int fd = open(h, O_RDONLY | O_NOFOLLOW | O_NONBLOCK);
    free(h);
    struct stat fst;
    if (fd < 0 || fstat(fd, &fst) != 0 || !S_ISREG(fst.st_mode) || fst.st_dev != st.st_dev || fst.st_ino != st.st_ino) {
        if (fd >= 0) close(fd);
        *problem = "unpacked file cannot be read";
        return 0;
    }
    *mode = MWI_MODE(fst.st_mode);
    uint64_t size = (uint64_t)fst.st_size;
    const mw_limits *lim = w->lim;
    if (size > lim->max_member_bytes) *problem = "larger than the member size limit";
    else if (w->bytes > lim->max_total_bytes || size > lim->max_total_bytes - w->bytes) *problem = "past the input's total size limit";
    uint8_t *buf = NULL;
    int rr = *problem ? 0 : mwi_read_all(fd, size, &buf, n);
    close(fd);
    if (*problem) return 0;
    if (rr == MW_NOMEM) return MW_NOMEM;
    if (rr) { *problem = "unpacked file cannot be read"; return 0; }
    w->bytes += *n;
    *owned = buf;
    *p = buf;
    return 0;
}

static int asar_load(walker *w, void *arg, const uint8_t **p, size_t *n, uint8_t **owned, const char **problem, int *mode) {
    asar_ent *e = arg;
    const asar *a = e->a;
    if (e->unpacked) return unpacked_load(w, e, p, n, owned, problem, mode);
    if (e->offset > a->dlen || e->size > a->dlen - e->offset) { *problem = "member data out of range"; return 0; }
    if (e->size > w->lim->max_member_bytes) { *problem = "larger than the member size limit"; return 0; }
    *p = a->data + e->offset;
    *n = (size_t)e->size;
    return 0;
}


/* e's link target, root-relative and NFC, in *out; or NULL with the problem
 * when it is malformed or leaves the archive. Whether it reaches anything is
 * judged with the other links. */
static int link_target_of(const asar_ent *e, char **out, const char **problem) {
    char *t = malloc(e->llen + 1);
    size_t tl = 0;
    *out = NULL;
    if (!t) return MW_NOMEM;
    if (memchr(e->link, '\0', e->llen)) *problem = "malformed asar entry";
    else if (e->link[0] == '/' || lexical(e->link, e->llen, t, &tl) != 0 || !tl) *problem = "link leaves the input";
    const char *ignored = NULL;
    if (!*problem && !(*out = mwi_nfc_name(t, tl, &ignored))) { free(t); return MW_NOMEM; }
    free(t);
    return 0;
}

static void free_ents(asar *a) {
    for (size_t i = 0; i < a->k; i++) { free(a->e[i].path); free(a->e[i].link); free(a->e[i].target); }
    free(a->e);
}

int mwi_open_asar(walker *w, const char *addr, const uint8_t *p, size_t n, unsigned depth, mw_member *m) {
    size_t h = le32(p + 4);
    asar a;
    memset(&a, 0, sizeof a);
    a.w = w;
    a.data = p + 8 + h;
    a.dlen = n - 8 - h;
    a.host = depth == 0 ? w->file_host : NULL;
    a.path_cap = (uint64_t)le32(p + 12) * ASAR_PATH_BYTES_PER_INDEX_BYTE + 65536;
    int rc = parse_index(&a, p + 16, le32(p + 12));
    if (rc) {
        free_ents(&a);
        if (rc == MW_NOMEM) return MW_NOMEM;
        m->problem = "malformed asar header";
        return mwi_emit(w, m);
    }
    mw_child *kids = calloc(a.k ? a.k : 1, sizeof *kids);
    size_t i;
    if (!kids) rc = MW_NOMEM;
    for (i = 0; i < a.k && rc == 0; i++) {
        asar_ent *e = &a.e[i];
        if (!(kids[i].name = mwi_nfc_name(e->path, e->plen, &kids[i].problem))) { rc = MW_NOMEM; break; }
        if (e->problem) kids[i].problem = e->problem;
        kids[i].order = i;
        kids[i].is_dir = e->kind == E_DIR;
        kids[i].is_link = e->kind == E_LINK;
        kids[i].n = (size_t)(e->size > SIZE_MAX ? SIZE_MAX : e->size);
        kids[i].load = asar_load;
        kids[i].arg = e;
        kids[i].mode = e->kind != E_FILE || e->unpacked ? -1 : e->executable ? 0755 : 0644;
        kids[i].unpacked = e->unpacked;
        kids[i].asar_offset = e->offset;
        kids[i].asar_data_start = 8 + h;
        kids[i].asar_declared_size = e->size;
        if (e->kind == E_LINK && !memchr(e->link, '\0', e->llen)) kids[i].link_text = e->link;
        kids[i].spelled = e->path + e->plen - e->klen;
        kids[i].spelled_len = e->klen;
    }
    char **tg = calloc(a.k ? a.k : 1, sizeof *tg);
    if (!tg) rc = MW_NOMEM;
    for (i = 0; i < a.k && rc == 0; i++) {
        if (!kids[i].is_link || kids[i].problem) continue;
        rc = link_target_of(&a.e[i], &tg[i], &kids[i].problem);
    }
    if (rc == 0) rc = mwi_judge_links(kids, a.k, tg);
    for (i = 0; i < a.k && rc == 0; i++) {
        if (!kids[i].is_link || !tg[i]) continue;
        if (kids[i].problem && strcmp(kids[i].problem, "link target is missing") != 0) continue;
        if (!(a.e[i].target = mwi_addr_join(addr, "!", tg[i]))) rc = MW_NOMEM;
        kids[i].link_target = a.e[i].target;
    }
    if (tg) for (i = 0; i < a.k; i++) free(tg[i]);
    free(tg);
    if (rc == 0) rc = mwi_emit(w, m);
    if (rc == 0) rc = mwi_walk_children(w, addr, kids, a.k, depth + 1);
    else if (kids) for (i = 0; i < a.k; i++) free(kids[i].name);
    free(kids);
    free_ents(&a);
    return rc;
}
