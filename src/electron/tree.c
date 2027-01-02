#include "electron/tree.h"
#include "arch_names.h"
#include "electron/hfsname.h"

#include <fcntl.h>
#include <jansson.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>

#define MISSING "unpacked file missing"
#define PACKAGE_MAX ((size_t)4 << 20)
#define PACKAGES_MAX ((size_t)256 << 20)

/* An ASAR, a zip, a jar, a .a or a fat file, while the walk is inside it. */
typedef struct { size_t member, len; char *address; } box;
typedef struct { box *box; size_t nbox, cap_box, cap_m, cap_slice, app_len, packages, visits; int oom; } walk_state;

static int is_box(mw_kind k) { return k == MW_ASAR || k == MW_ZIP || k == MW_AR || k == MW_FAT; }
static int is_shut(mw_kind k) { return k == MW_ZIP || k == MW_AR; }

/* Pinned IPC channel spellings from @electron/remote@2.1.4
 * dist/src/common/ipc-messages.d.ts (tarball sha256 8c6e07b6c0b43494faaa39240e2d9c845e252af6d019e25217056a40bf12a497). */
static const char *const REMOTE_CHANNELS[] = {
    "REMOTE_BROWSER_CONSTRUCTOR",
    "REMOTE_BROWSER_CONTEXT_RELEASE",
    "REMOTE_BROWSER_DEREFERENCE",
    "REMOTE_BROWSER_FUNCTION_CALL",
    "REMOTE_BROWSER_GET_BUILTIN",
    "REMOTE_BROWSER_GET_CURRENT_WEB_CONTENTS",
    "REMOTE_BROWSER_GET_CURRENT_WINDOW",
    "REMOTE_BROWSER_GET_GLOBAL",
    "REMOTE_BROWSER_MEMBER_CALL",
    "REMOTE_BROWSER_MEMBER_CONSTRUCTOR",
    "REMOTE_BROWSER_MEMBER_GET",
    "REMOTE_BROWSER_MEMBER_SET",
    "REMOTE_BROWSER_REQUIRE",
    "REMOTE_BROWSER_WRONG_CONTEXT_ERROR",
    "REMOTE_RENDERER_CALLBACK",
    "REMOTE_RENDERER_RELEASE_CALLBACK",
};
enum { REMOTE_CHANNEL_COUNT = (int)(sizeof REMOTE_CHANNELS / sizeof *REMOTE_CHANNELS) };

const char *et_remote_channel_name(unsigned index) {
    return index < (unsigned)REMOTE_CHANNEL_COUNT ? REMOTE_CHANNELS[index] : "unknown";
}

static int match_utf16le(const uint8_t *p, size_t rem, const char *s, size_t len) {
    if (rem < len * 2) return 0;
    for (size_t i = 0; i < len; i++)
        if (p[i * 2] != (uint8_t)s[i] || p[i * 2 + 1] != 0) return 0;
    return 1;
}

static int scan_remote_channels(const uint8_t *data, size_t n,
                                unsigned char *chan, unsigned char *utf16, uint64_t *offset) {
    /* Shortest channel is REMOTE_BROWSER_REQUIRE (22 bytes; 44 bytes UTF-16LE). */
    const uint8_t *p = data, *end = data + n;
    while (p < end && (size_t)(end - p) >= 22) {
        const uint8_t *hit = memchr(p, 'R', (size_t)(end - p));
        if (!hit) break;
        size_t rem = (size_t)(end - hit);
        if (rem >= 22 && !memcmp(hit, "REMOTE_", 7)) {
            for (unsigned i = 0; i < (unsigned)REMOTE_CHANNEL_COUNT; i++) {
                size_t len = strlen(REMOTE_CHANNELS[i]);
                if (rem >= len && !memcmp(hit + 7, REMOTE_CHANNELS[i] + 7, len - 7)) {
                    *chan = (unsigned char)i;
                    *utf16 = 0;
                    *offset = (uint64_t)(hit - data);
                    return 1;
                }
            }
        }
        if (rem >= 44 && match_utf16le(hit, rem, "REMOTE_", 7)) {
            for (unsigned i = 0; i < (unsigned)REMOTE_CHANNEL_COUNT; i++) {
                size_t len = strlen(REMOTE_CHANNELS[i]);
                if (match_utf16le(hit + 14, rem - 14, REMOTE_CHANNELS[i] + 7, len - 7)) {
                    *chan = (unsigned char)i;
                    *utf16 = 1;
                    *offset = (uint64_t)(hit - data);
                    return 1;
                }
            }
        }
        p = hit + 1;
    }
    return 0;
}

/* ROOM for one more in array P of N things of SIZE bytes. NULL out of memory, P as it was. */
static void *room(void *p, size_t n, size_t *cap, size_t size) {
    size_t more = *cap ? *cap * 2 : 64;
    void *q;
    if (n < *cap) return p;
    if (more > (size_t)-1 / size || !(q = realloc(p, more * size))) return NULL;
    *cap = more;
    return q;
}

static char *joined(const char *a, const char *sep, const char *b) {
    size_t n = strlen(a) + strlen(sep) + strlen(b) + 1;
    char *s = malloc(n);
    if (s) snprintf(s, n, "%s%s%s", a, sep, b);
    return s;
}

/* The walker writes a name's ! twice, and one before what a container holds. */
static char *under(const char *dir, const char *names) {
    char *s = joined(dir, *dir && *names ? "/" : "", names), *o;
    if (!s) return NULL;
    o = s + strlen(s) - strlen(names);
    for (const char *p = o; *p; p++) {
        *o++ = *p;
        if (p[0] == '!' && p[1] == '!') p++;
    }
    *o = 0;
    return s;
}

static int in_box(const box *b, const char *address) {
    return !strncmp(address, b->address, b->len) && strspn(address + b->len, "!") % 2;
}

const char *et_name(const et_member *m) {
    const char *slash = strrchr(m->path, '/');
    return slash ? slash + 1 : m->path;
}

/* --- what a file is --- */

static int ends(const char *s, const char *with) {
    size_t n = strlen(s), k = strlen(with);
    return n > k && !strcmp(s + n - k, with);
}

static int runs_node(const uint8_t *p, size_t n) {
    const uint8_t *end;
    if (n < 2 || p[0] != '#' || p[1] != '!') return 0;
    if (n > 512) n = 512;
    end = memchr(p, '\n', n);
    if (end) n = (size_t)(end - p);
    for (size_t i = 2; i < n;) {
        size_t j = i;
        while (j < n && p[j] != ' ' && p[j] != '\t' && p[j] != '/' && p[j] != '\r') j++;
        if (j - i == 4 && !memcmp(p + i, "node", 4)) return 1;
        i = j + 1;
    }
    return 0;
}

static const char *unknown_json(const json_error_t *e) {
    /* JavaScript takes half of a surrogate pair */
    if (!strncmp(e->text, "invalid Unicode", 15)) return "has text that this program can't read";
    switch (json_error_code(e)) {
    case json_error_invalid_syntax: case json_error_premature_end_of_input: case json_error_end_of_input_expected:
        return NULL;
    case json_error_stack_overflow: return "is nested too deep";
    case json_error_numeric_overflow: return "has a number that is too large";
    case json_error_invalid_utf8: return "isn't UTF-8";
    default: return "has text that this program can't read";
    }
}

/* spec: Electron takes a byte order mark off a package.json, and `main || 'index.js'`. */
static et_package *read_package(const uint8_t *p, size_t n, size_t *budget) {
    et_package *k = calloc(1, sizeof *k);
    const json_t *main, *type;
    json_error_t e;
    json_t *j;
    if (!k) return NULL;
    k->state = ET_PKG_UNKNOWN;
    if (n > PACKAGE_MAX) { k->why = "is larger than 4 MiB"; return k; }
    if (n > *budget) { k->why = "is past the first 256 MiB of the app's package.json files, and no more are read"; return k; }
    *budget -= n;
    if (n >= 3 && !memcmp(p, "\xef\xbb\xbf", 3)) { p += 3; n -= 3; }
    if (!(j = json_loadb((const char *)p, n, JSON_DECODE_ANY | JSON_ALLOW_NUL | JSON_DECODE_INT_AS_REAL, &e))) {
        if (json_error_code(&e) == json_error_out_of_memory) { free(k); return NULL; }
        if (!(k->why = unknown_json(&e))) k->state = ET_PKG_BAD;
        return k;
    }
    k->state = json_is_object(j) ? ET_PKG_OBJECT : ET_PKG_NOT_OBJECT;
    main = json_object_get(j, "main");
    type = json_object_get(j, "type");
    k->module = json_is_string(type) && json_string_length(type) == 6 && !strcmp(json_string_value(type), "module");
    if (json_is_string(main) && strlen(json_string_value(main)) != json_string_length(main)) {
        k->state = ET_PKG_UNKNOWN;
        k->why = "has a main that holds a NUL";
    } else if (json_is_string(main) && json_string_length(main)) {
        k->main_kind = ET_MAIN_TEXT;
        if (!(k->main = strdup(json_string_value(main)))) { json_decref(j); free(k); return NULL; }
    } else if (main && !json_is_string(main) && !json_is_null(main) && !json_is_false(main)
               && !(json_is_real(main) && json_real_value(main) == 0)) {
        k->main_kind = ET_MAIN_OTHER;
    }
    json_decref(j);
    return k;
}

static void free_package(et_package *p) {
    if (p) free(p->main);
    free(p);
}

/* --- the walk --- */

static int add_slice(et_tree *t, walk_state *w, size_t member, const char *arch, const unsigned char *sha256) {
    et_slice *s = room(t->slice, t->nslice, &w->cap_slice, sizeof *s);
    if (!s) return -1;
    t->slice = s;
    s += t->nslice++;
    s->member = member;
    snprintf(s->arch, sizeof s->arch, "%s", arch);
    memcpy(s->sha256, sha256, 32);
    return 0;
}

static uint32_t word(const uint8_t *p, int big) {
    return big ? (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]
               : (uint32_t)p[3] << 24 | (uint32_t)p[2] << 16 | (uint32_t)p[1] << 8 | p[0];
}

static int enter(walk_state *w, size_t member, const char *address) {
    box *b = room(w->box, w->nbox, &w->cap_box, sizeof *b);
    if (!b) return -1;
    w->box = b;
    b += w->nbox;
    b->member = member;
    b->len = strlen(address);
    if (!(b->address = strdup(address))) return -1;
    w->nbox++;
    return 0;
}

static void record_remote(et_member *k, const uint8_t *data, uint64_t size) {
    if (k->remote_hit || size > SIZE_MAX) return;
    unsigned char chan = 0, utf16 = 0;
    uint64_t off = 0;
    if (scan_remote_channels(data, (size_t)size, &chan, &utf16, &off)) {
        k->remote_hit = 1;
        k->remote_channel = chan;
        k->remote_utf16 = utf16;
        k->remote_offset = off;
    }
}

static int keep(et_tree *t, walk_state *w, const mw_member *m, const box *in) {
    et_member *k = room(t->m, t->n, &w->cap_m, sizeof *k);
    const char *name, *prefix;
    size_t at = t->n;
    if (!k) return -1;
    t->m = k;
    k += t->n++;
    memset(k, 0, sizeof *k);
    k->walk_index = w->visits - 1;
    k->parent = k->twin = k->source = ET_NONE;
    k->archive = in ? in->member : ET_NONE;
    prefix = in ? t->m[in->member].path : "";
    k->path = in ? under(prefix, m->address + in->len + 1) : at ? under("", m->address + w->app_len + 1) : strdup("");
    if (m->raw_name && !(k->raw = strdup(m->raw_name))) return -1;
    if (m->link_text && !(k->link_text = strdup(m->link_text))) return -1;
    if (m->link_target) {
        k->target = in ? under(prefix, m->link_target + in->len + 1)
                       : under("", m->link_target + w->app_len + (m->link_target[w->app_len] == '/'));
        if (!k->target) return -1;
    }
    if (!k->path) return -1;
    k->problem = m->problem && is_shut(m->kind) ? "unreadable" : m->problem;
    k->kind = m->kind;
    k->size = m->size;
    k->asar_offset = m->asar_offset;
    k->asar_data_start = m->asar_data_start;
    k->asar_declared_size = m->asar_declared_size;
    memcpy(k->sha256, m->sha256, 32);
    k->unpacked = m->unpacked != 0;
    k->odd = at && (!k->raw || !*k->raw || !strcmp(k->raw, ".") || !strcmp(k->raw, "..") || strchr(k->raw, '/'));
    if (m->problem || !m->data) return 0;
    if (!is_box(m->kind) && m->kind != MW_DIR && m->kind != MW_LINK && m->kind != MW_SLICE)
        record_remote(k, m->data, m->size);
    name = et_name(k);
    k->node_shebang = runs_node(m->data, (size_t)m->size);
    k->js = ends(name, ".js") || ends(name, ".mjs") || ends(name, ".cjs") || k->node_shebang;
    if (!strcasecmp(name, "package.json") && !(k->package = read_package(m->data, (size_t)m->size, &w->packages)))
        return -1;
    if (m->kind == MW_MACHO) {
        int big = m->data[0] == 0xfe;
        char arch[32];
        ma_describe(word(m->data + 4, big), word(m->data + 8, big), arch);
        return add_slice(t, w, at, arch, m->sha256);
    }
    return is_box(m->kind) ? enter(w, at, m->address) : 0;
}

int et_visit(const mw_member *m, void *ctx) {
    et_tree *t = ctx;
    walk_state *w = t->walk;
    const box *in;
    w->visits++;
    if (m->problem && !strcmp(m->problem, "too many members in the input")) {
        t->truncated = 1;
        return 1;
    }
    if (!t->n) w->app_len = strlen(m->address);
    while (w->nbox && !in_box(&w->box[w->nbox - 1], m->address)) free(w->box[--w->nbox].address);
    in = w->nbox ? &w->box[w->nbox - 1] : NULL;
    if (in && is_shut(t->m[in->member].kind)) {
        t->m[in->member].packed += m->kind != MW_SLICE;
        return 0;
    }
    if (in && t->m[in->member].kind == MW_FAT) {
        if (!m->problem && m->kind == MW_SLICE && m->data)
            record_remote(&t->m[in->member], m->data, m->size);
        w->oom = m->problem ? 0 : add_slice(t, w, in->member, m->address + in->len + 1, m->sha256);
    } else
        w->oom = keep(t, w, m, in);
    return w->oom;
}

/* --- finding one --- */

static int holds(mw_kind k) { return k == MW_DIR || k == MW_ASAR; }

typedef struct { const char *path; int kind; size_t i; } path_key;
static int by_path(const void *a, const void *b) {
    const path_key *x = a, *y = b;
    int r = strcmp(x->path, y->path);
    if (!r) r = x->kind - y->kind;
    return r ? r : (x->i > y->i) - (x->i < y->i);
}

static int sort_paths(et_tree *t) {
    path_key *k = malloc(t->n * sizeof *k);
    if (!k || !(t->by_path = malloc(t->n * sizeof *t->by_path))) { free(k); return -1; }
    for (size_t i = 0; i < t->n; i++) k[i] = (path_key){t->m[i].path, !holds(t->m[i].kind), i};
    qsort(k, t->n, sizeof *k, by_path);
    for (size_t i = 0; i < t->n; i++) t->by_path[i] = k[i].i;
    free(k);
    return 0;
}

/* The first of by_path whose path isn't before PATH. */
static size_t lower(const et_tree *t, const char *path) {
    size_t lo = 0, hi = t->n;
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        if (strcmp(t->m[t->by_path[mid]].path, path) < 0) lo = mid + 1;
        else hi = mid;
    }
    return lo;
}

size_t et_find(const et_tree *t, const char *path) {
    size_t i = lower(t, path);
    return i < t->n && !strcmp(t->m[t->by_path[i]].path, path) ? t->by_path[i] : ET_NONE;
}

int et_below(const et_tree *t, const char *path, size_t *lo, size_t *hi) {
    char *from, *to;
    if (!*path) { *lo = 1; *hi = t->n; return 0; }
    from = joined(path, "/", "");
    to = joined(path, "0", "");         /* the character after / */
    if (from && to) { *lo = lower(t, from); *hi = lower(t, to); }
    free(from);
    free(to);
    return from && to ? 0 : -1;
}

static int by_kid(const void *a, const void *b, const et_member *m) {
    const et_kid *x = a, *y = b;
    int r = (x->parent > y->parent) - (x->parent < y->parent);
    if (!r) r = strcmp(x->fold, y->fold);
    if (!r) r = strcmp(m[x->member].raw, m[y->member].raw);
    return r ? r : (x->member > y->member) - (x->member < y->member);
}

/* A merge sort, since qsort can't be given the members. */
static void sort_kids(et_kid *k, et_kid *spare, size_t n, const et_member *m) {
    size_t half = n / 2, i = 0, j = half, o = 0;
    if (n < 2) return;
    sort_kids(k, spare, half, m);
    sort_kids(k + half, spare, n - half, m);
    memcpy(spare, k, n * sizeof *k);
    while (o < n) k[o++] = j == n || (i < half && by_kid(&spare[i], &spare[j], m) <= 0) ? spare[i++] : spare[j++];
}

/* The first kid of PARENT whose fold and, with RAW, whose raw name isn't before these. */
static size_t lower_kid(const et_tree *t, size_t parent, const char *fold, const char *raw) {
    size_t lo = 0, hi = t->nkid;
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        const et_kid *k = &t->kid[mid];
        int r = (k->parent > parent) - (k->parent < parent);
        if (!r) r = strcmp(k->fold, fold);
        if (!r && raw) r = strcmp(t->m[k->member].raw, raw);
        if (r < 0) lo = mid + 1;
        else hi = mid;
    }
    return lo;
}

int et_child(const et_tree *t, size_t parent, const char *name, int folded, size_t *out) {
    int exact = !folded && (t->m[parent].kind == MW_ASAR || t->m[parent].archive != ET_NONE);
    char *fold = hn_fold(t->content, name);
    size_t i;
    *out = ET_NONE;
    if (!fold) return -1;
    i = lower_kid(t, parent, fold, name);
    if (i < t->nkid && t->kid[i].parent == parent && !strcmp(t->kid[i].fold, fold)
        && !strcmp(t->m[t->kid[i].member].raw, name)) {
        *out = t->kid[i].member;
    } else if (!exact) {
        i = lower_kid(t, parent, fold, NULL);
        if (i < t->nkid && t->kid[i].parent == parent && !strcmp(t->kid[i].fold, fold)) *out = t->kid[i].member;
    }
    free(fold);
    return 0;
}

static int said(const et_member *m, const char *problem) { return m->problem && !strcmp(m->problem, problem); }

char *et_plain(const char *dir, const char *path, int *out_of) {
    size_t n = strlen(dir) + strlen(path) + 2, o = 0;
    char *in = malloc(n), *out = malloc(n);
    *out_of = 0;
    if (!in || !out) { free(in); free(out); return NULL; }
    snprintf(in, n, "%s/%s", dir, path);
    for (char *s = in; *s && !*out_of;) {
        size_t k = strcspn(s, "/");
        if (k == 2 && !memcmp(s, "..", 2)) {
            if (!o) *out_of = 1;
            while (o && out[--o] != '/') {}
        } else if (k && !(k == 1 && *s == '.')) {
            if (o) out[o++] = '/';
            memcpy(out + o, s, k);
            o += k;
        }
        s += k + (s[k] != 0);
    }
    free(in);
    if (*out_of) { free(out); return NULL; }
    out[o] = 0;
    return out;
}

int et_open(const et_tree *t, size_t from, const char *rel, size_t *out) {
    char *rest = strdup(rel), *s = rest;
    int hops = 0, rc = ET_FOUND;
    *out = ET_NONE;
    if (!rest) return -1;
    while (rc == ET_FOUND) {
        const et_member *m;
        size_t n, child;
        char *next;
        s += strspn(s, "/");
        if (!*s) break;
        n = strcspn(s, "/");
        next = s + n + (s[n] != 0);
        s[n] = 0;
        if (!strcmp(s, ".")) { s = next; continue; }
        if (!strcmp(s, "..")) {
            if ((from = t->m[from].parent) == ET_NONE) rc = ET_OUTSIDE;
            s = next;
            continue;
        }
        if (et_child(t, from, s, 0, &child)) { rc = -1; break; }
        if (child == ET_NONE) { rc = t->m[from].problem ? ET_UNSURE : ET_MISSING; break; }
        m = &t->m[child];
        s = next;
        while (rc == ET_FOUND && m->kind == MW_LINK) {
            if (said(m, "link leaves the input")) rc = ET_OUTSIDE;
            else if (said(m, "link target is missing") || said(m, "link cycle")) rc = ET_MISSING;
            else if (m->problem || !m->target || ++hops > 2 * MW_MAX_LINKS) rc = ET_UNSURE;
            else if (m->archive != ET_NONE) break;
            else if ((child = et_find(t, m->target)) != ET_NONE) m = &t->m[child];
            else break;
        }
        if (rc != ET_FOUND) break;
        if (m->kind == MW_LINK) {   /* through another link */
            child = m->archive == ET_NONE ? 0 : m->archive;
            if (m->archive != ET_NONE) {
                int outside;
                if (!m->link_text) { rc = ET_UNSURE; break; }
                char *path = et_plain("", m->link_text, &outside);
                if (!path) { rc = outside ? ET_OUTSIDE : -1; break; }
                next = joined(path, "/", s);
                free(path);
            } else next = joined(m->target, "/", s);
            free(rest);
            s = rest = next;
            if (!rest) rc = -1;
        }
        from = child;
    }
    free(rest);
    if (rc == ET_FOUND) *out = from;
    return rc;
}

/* --- after the walk --- */

/* In the order of their paths, so that a directory comes before what is in it. */
static void find_parents(et_tree *t) {
    for (size_t i = 0; i < t->n; i++) {
        et_member *m = &t->m[t->by_path[i]];
        char *slash = strrchr(m->path, '/');
        size_t dir = 0;
        if (m == t->m || m->odd) continue;
        if (slash) {
            *slash = 0;
            dir = et_find(t, m->path);
            *slash = '/';
        }
        if (dir == ET_NONE || t->m[dir].odd || !holds(t->m[dir].kind)) m->odd = 1;
        else m->parent = dir;
    }
}

static int index_kids(et_tree *t, int nfc, et_kid **out, size_t *n) {
    et_kid *k = *out = malloc(t->n * sizeof *k), *spare = malloc(t->n * sizeof *spare);
    if (!k || !spare) { free(spare); return -1; }
    for (size_t i = 0; i < t->n; i++) {
        if (t->m[i].parent == ET_NONE) continue;
        k[*n] = (et_kid){t->m[i].parent, hn_fold(t->content, nfc ? et_name(&t->m[i]) : t->m[i].raw), i};
        if (!k[*n].fold) { free(spare); return -1; }
        ++*n;
    }
    sort_kids(k, spare, *n, t->m);
    free(spare);
    return 0;
}

/* E's file is on the disk by a name that a Mac takes for E's, though the disk that was walked doesn't. */
static void lend(et_tree *t, size_t from, et_member *e) {
    et_member *h = &t->m[from];
    if (h->kind == MW_DIR) return;
    if (h->kind == MW_LINK) { e->problem = "unpacked file is behind a link"; return; }
    e->problem = h->problem;
    e->kind = h->kind;
    e->size = h->size;
    e->js = h->js;
    e->node_shebang = h->node_shebang;
    e->packed = h->packed;
    e->package = h->package;
    h->package = NULL;
    memcpy(e->sha256, h->sha256, 32);
    e->remote_hit = h->remote_hit;
    e->remote_utf16 = h->remote_utf16;
    e->remote_channel = h->remote_channel;
    e->remote_offset = h->remote_offset;
    e->source = from;
    h->lent = 1;
}

static int exact_unpacked_path(const et_tree *t, size_t phys, size_t entry, size_t asar, size_t dir) {
    const char *ar = t->m[asar].raw, *dr = t->m[dir].raw;
    if (!ar || !dr) return 0;
    size_t al = strlen(ar);
    if (strlen(dr) != al + 9 || memcmp(dr, ar, al) || memcmp(dr + al, ".unpacked", 9)) return 0;
    while (phys != dir && entry != asar) {
        if (phys == ET_NONE || entry == ET_NONE) return 0;
        if (!t->m[phys].raw || !t->m[entry].raw || strcmp(t->m[phys].raw, t->m[entry].raw)) return 0;
        phys = t->m[phys].parent;
        entry = t->m[entry].parent;
    }
    return phys == dir && entry == asar;
}

static int find_twins(et_tree *t) {
    size_t kept = 0;
    for (size_t a = 0; a < t->n; a++) {
        size_t dir, lo, hi;
        char *name;
        if (t->m[a].kind != MW_ASAR || t->m[a].archive != ET_NONE || t->m[a].parent == ET_NONE) continue;
        if (!(name = joined(t->m[a].raw, ".unpacked", ""))) return -1;
        int rc = et_child(t, t->m[a].parent, name, 1, &dir);
        free(name);
        if (rc) return -1;
        if (dir == ET_NONE || t->m[dir].kind != MW_DIR) continue;
        t->m[dir].twin = a;
        if (et_below(t, t->m[dir].path, &lo, &hi)) return -1;
        for (; lo < hi; lo++) {
            size_t i = t->by_path[lo], up = t->m[i].parent, e;
            if (up == ET_NONE || (up = t->m[up].twin) == ET_NONE) continue;
            if (et_child(t, up, t->m[i].raw, 1, &e)) return -1;
            t->m[i].twin = e;
            if (e != ET_NONE) {
                if (said(&t->m[e], MISSING)) lend(t, i, &t->m[e]);
                else if (t->m[e].unpacked && t->m[e].source == ET_NONE &&
                         !t->m[e].problem && t->m[e].kind != MW_DIR && t->m[e].kind != MW_LINK &&
                         t->m[i].archive == ET_NONE && !t->m[i].problem &&
                         t->m[i].kind != MW_DIR && t->m[i].kind != MW_LINK &&
                         t->m[i].size == t->m[e].size &&
                         !memcmp(t->m[i].sha256, t->m[e].sha256, 32) &&
                         exact_unpacked_path(t, i, e, a, dir))
                    t->m[e].source = i;
            }
        }
    }
    for (size_t i = 0; i < t->nslice; i++) {
        const et_member *m = &t->m[t->slice[i].member];
        if (m->twin != ET_NONE && !m->lent) continue;
        t->slice[kept] = t->slice[i];
        if (m->lent) t->slice[kept].member = m->twin;
        kept++;
    }
    t->nslice = kept;
    return 0;
}

static void walk_dispose(et_tree *t) {
    walk_state *w = t->walk;
    if (!w) return;
    while (w->nbox) free(w->box[--w->nbox].address);
    free(w->box);
    free(w);
    t->walk = NULL;
}

int et_begin(const char *host, const ec_content *content, et_tree *t) {
    struct stat st;
    memset(t, 0, sizeof *t);
    t->content = content;
    if (!stat(host, &st) && S_ISDIR(st.st_mode)) {
        t->root_dev = st.st_dev; t->root_ino = st.st_ino; t->root_known = 1;
    }
    if (!(t->host = strdup(host))) return -1;
    t->walk = calloc(1, sizeof(walk_state));
    if (!t->walk) return -1;
    ((walk_state *)t->walk)->packages = PACKAGES_MAX;
    return 0;
}

int et_finish(et_tree *t, int walk_result) {
    int oom = t->walk && ((walk_state *)t->walk)->oom;
    walk_dispose(t);
    if (walk_result == MW_NOMEM || oom) return -1;
    if (walk_result == MW_UNREADABLE) return 1;
    if (walk_result != MW_OK && !t->truncated) return 1;
    if (!t->root_known) return 1;
    if (t->truncated) return 0;
    if (sort_paths(t)) return -1;
    find_parents(t);
    return index_kids(t, 0, &t->kid, &t->nkid) || index_kids(t, 1, &t->named, &t->nnamed) || find_twins(t) ? -1 : 0;
}

int et_read(const char *host, const ec_content *content, et_tree *t) {
    if (et_begin(host, content, t)) return -1;
    return et_finish(t, mw_walk(host, NULL, et_visit, t));
}

void et_free(et_tree *t) {
    walk_dispose(t);
    for (size_t i = 0; i < t->n; i++) {
        free(t->m[i].path);
        free(t->m[i].raw);
        free(t->m[i].target);
        free(t->m[i].link_text);
        free_package(t->m[i].package);
    }
    for (size_t i = 0; i < t->nkid; i++) free(t->kid[i].fold);
    for (size_t i = 0; i < t->nnamed; i++) free(t->named[i].fold);
    free(t->host);
    free(t->m);
    free(t->slice);
    free(t->by_path);
    free(t->kid);
    free(t->named);
    memset(t, 0, sizeof *t);
}

int et_bytes(const et_tree *t, size_t member, size_t max, uint8_t **out, size_t *n) {
    char *path = strdup("");
    struct stat st;
    int fd, rc = 1;
    *out = NULL;
    *n = 0;
    if (t->m[member].archive != ET_NONE) { free(path); return 1; }
    for (size_t i = member; i && path; i = t->m[i].parent) {
        char *longer = t->m[i].parent == ET_NONE ? NULL : joined(t->m[i].raw, *path ? "/" : "", path);
        free(path);
        path = longer;
    }
    if (path) {
        char *whole = joined(t->host, "/", path);
        free(path);
        path = whole;
    }
    if (!path) return -1;
    fd = open(path, O_RDONLY | O_NONBLOCK | O_NOFOLLOW);
    free(path);
    if (fd < 0) return 1;
    if (!fstat(fd, &st) && S_ISREG(st.st_mode) && st.st_size >= 0 && (uint64_t)st.st_size <= max) {
        size_t size = (size_t)st.st_size;
        ssize_t got = 1;
        if (!(*out = malloc(size + 1))) rc = -1;
        while (rc > 0 && *n < size && (got = read(fd, *out + *n, size - *n > 1u << 30 ? 1u << 30 : size - *n)) > 0)
            *n += (size_t)got;
        if (rc > 0 && *n == size && got >= 0) rc = 0;
    }
    close(fd);
    if (rc) { free(*out); *out = NULL; *n = 0; }
    return rc;
}
