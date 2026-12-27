#include "electron/framework.h"
#include "arch_names.h"
#include "fat.h"
#include "mach_compat.h"
#include "sha256hex.h"

#include <mach-o/fat.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { MAX_SEEN = 8, MAX_SLICES = 8, MAX_SHOWN = 112 };

typedef struct { const uint8_t *p; size_t n; } span;

/* --- the reasons --- */

typedef struct { char *s; size_t n, room; int failed; } text;

static void put(text *t, const char *format, ...) {
    char piece[256];
    int n;
    va_list a;
    va_start(a, format);
    n = vsnprintf(piece, sizeof piece, format, a);
    va_end(a);
    if (n < 0 || (size_t)n >= sizeof piece) n = (int)strlen(piece);
    if (t->room - t->n <= (size_t)n) {
        size_t room = t->room * 2 + sizeof piece;
        char *s = t->failed ? NULL : realloc(t->s, room);
        if (!s) { t->failed = 1; return; }
        t->s = s;
        t->room = room;
    }
    memcpy(t->s + t->n, piece, (size_t)n + 1);
    t->n += (size_t)n;
}

static void put_value(text *t, span v) {
    put(t, "\"");
    for (size_t i = 0; i < v.n && i < MAX_SHOWN; i++)
        put(t, v.p[i] < ' ' || v.p[i] > '~' || v.p[i] == '"' || v.p[i] == '\\' ? "\\x%02x" : "%c", v.p[i]);
    put(t, v.n > MAX_SHOWN ? "...\"" : "\"");
    if (v.n > MAX_SHOWN) {
        char sha[65];
        dd_sha256_hex(v.p, v.n, sha);
        put(t, " (%zu bytes, SHA-256 %s)", v.n, sha);
    }
}

static void put_fuses(text *t, span v) {
    if (v.n) put(t, "version %d, ", v.p[0]);
    if (v.n < 2) { put(t, "cut off"); return; }
    put(t, "count %d, ", v.p[1]);
    put_value(t, (span){v.p + 2, v.n - 2});
}

/* --- what a slice holds --- */

/* The different values found, the first MAX_SEEN of them, and how often any was. */
typedef struct { span v[MAX_SEEN]; size_t n, times; int more; } seen;
enum { PAIR, NODE, FUSES, NKINDS };
typedef struct { char arch[32]; seen of[NKINDS]; } slice;

static int same(span a, span b) { return a.n == b.n && !memcmp(a.p, b.p, a.n); }

static void add(seen *s, span v) {
    s->times++;
    for (size_t i = 0; i < s->n; i++) if (same(s->v[i], v)) return;
    if (s->n < MAX_SEEN) s->v[s->n++] = v;
    else s->more = 1;
}

/* Horspool's search: where WHAT next starts in S, from AT on; S.n when it doesn't. */
typedef struct { const char *what; size_t n, skip[256]; } needle;

static void needle_init(needle *d, const char *what) {
    d->what = what;
    d->n = strlen(what);
    for (int i = 0; i < 256; i++) d->skip[i] = d->n;
    for (size_t i = 0; i + 1 < d->n; i++) d->skip[(unsigned char)what[i]] = d->n - 1 - i;
}

static size_t find(const needle *d, span s, size_t at) {
    while (at < s.n && s.n - at >= d->n) {
        uint8_t last = s.p[at + d->n - 1];
        if (last == (uint8_t)d->what[d->n - 1] && !memcmp(s.p + at, d->what, d->n)) return at;
        at += d->skip[last];
    }
    return s.n;
}

static size_t digits(const char *s) { return strspn(s, "0123456789"); }

/* S, which a NUL ends, is all of "Chrome/A.B.C.D Electron/V". */
static const char *after_chrome(const char *s) {
    s += strlen("Chrome/");
    for (int i = 0; i < 4; i++) {
        size_t n = digits(s);
        if (!n) return NULL;
        s += n;
        if (i < 3 && *s++ != '.') return NULL;
    }
    return !strncmp(s, " Electron/", 10) && s[10] ? s : NULL;
}

static void find_pairs(span s, seen *out) {
    needle d;
    needle_init(&d, "Chrome/");
    for (size_t at = 0; (at = find(&d, s, at)) < s.n; at += d.n) {
        const uint8_t *p = s.p + at, *end;
        if (at && p[-1]) continue;
        if (!(end = memchr(p, 0, s.n - at))) return;
        if (after_chrome((const char *)p)) add(out, (span){p, (size_t)(end - p)});
    }
}

static int in_version(uint8_t b) {
    return (b >= '0' && b <= '9') || (b >= 'A' && b <= 'Z') || (b >= 'a' && b <= 'z') || b == '.' || b == '-';
}

static void find_nodes(span s, seen *out) {
    static const char middle[] = "/node-v", tail[] = "-headers.tar.gz";
    enum { MIDDLE = sizeof middle - 1, TAIL = sizeof tail - 1 };
    needle d;
    needle_init(&d, "https://nodejs.org/download/release/v");
    for (size_t at = 0; (at = find(&d, s, at)) < s.n;) {
        const uint8_t *v = s.p + (at += d.n), *rest;
        size_t n = 0, left = s.n - at;
        while (n < left && in_version(v[n])) n++;
        rest = v + n;
        left -= n;
        if (n && left >= MIDDLE && left - MIDDLE >= n && left - MIDDLE - n >= TAIL && !memcmp(rest, middle, MIDDLE)
            && !memcmp(rest + MIDDLE, v, n) && !memcmp(rest + MIDDLE + n, tail, TAIL))
            add(out, (span){v, n});
    }
}

/* A value is what follows the sentinel: the version byte, the count and the states, as far as the slice goes. */
static void find_fuses(span s, seen *out) {
    needle d;
    needle_init(&d, "dL7pKGdnNz796PbbjQWNKmHXBZaB9tsX");
    for (size_t at = 0; (at = find(&d, s, at)) < s.n;) {
        span v;
        size_t whole;
        at += d.n;
        v = (span){s.p + at, s.n - at};
        whole = v.n < 2 ? 2 : (size_t)2 + v.p[1];
        if (v.n > whole) v.n = whole;
        add(out, v);
    }
}

static void read_slice(slice *out, uint32_t cpu, uint32_t sub, span s) {
    memset(out, 0, sizeof *out);
    ma_describe(cpu, sub, out->arch);
    find_pairs(s, &out->of[PAIR]);
    find_nodes(s, &out->of[NODE]);
    find_fuses(s, &out->of[FUSES]);
}

/* 64, 32, or 0 for what isn't Mach-O. */
static int width(span s) {
    uint32_t magic;
    if (s.n < sizeof(struct mach_header)) return 0;
    memcpy(&magic, s.p, sizeof magic);
    if (magic == MH_MAGIC_64 || magic == MH_CIGAM_64) return s.n < sizeof(struct mach_header_64) ? 0 : 64;
    return magic == MH_MAGIC || magic == MH_CIGAM ? 32 : 0;
}

/* The 64-bit slices of FILE. 0; 1 with WHY when they can't be told; -1 out of memory. */
static int read_slices(span file, slice *out, size_t *count, text *why) {
    mfat_arch64 *arch = NULL;
    uint32_t magic = 0, n = 0, wide = 0;
    int rc = 1;
    *count = 0;
    if (file.n >= sizeof magic) memcpy(&magic, file.p, sizeof magic);
    if (magic != FAT_MAGIC && magic != FAT_CIGAM && magic != FAT_MAGIC_64 && magic != FAT_CIGAM_64) {
        struct mach_header h;
        int w = width(file);
        if (w == 64) {
            memcpy(&h, file.p, sizeof h);
            read_slice(&out[(*count)++], (uint32_t)h.cputype, (uint32_t)h.cpusubtype, file);
            return 0;
        }
        put(why, w ? "the framework has no 64-bit slice" : "the framework isn't a Mach-O file");
        return 1;
    }
    switch (mfat_parse_any(file.p, file.n, &arch, &n)) {
    case 0: break;
    case MFAT_IO_ERROR: return -1;
    default: put(why, "the framework's table of slices is damaged, or one leaves the file"); return 1;
    }
    for (uint32_t i = 0; i < n; i++) {
        int w = width((span){file.p + arch[i].offset, (size_t)arch[i].size});
        if (!w || (w == 32 && arch[i].cputype & CPU_ARCH_ABI64)) {
            char name[32];
            ma_describe(arch[i].cputype, arch[i].cpusubtype, name);
            put(why, "the framework's slice %u (%s) isn't Mach-O of its kind", i + 1, name);
            goto done;
        }
        wide += w == 64;
    }
    if (!wide) put(why, "the framework has no 64-bit slice");
    else if (wide > MAX_SLICES) put(why, "the framework has %u 64-bit slices, and more than %d aren't read", wide, MAX_SLICES);
    else {
        for (uint32_t i = 0; i < n; i++) {
            span s = {file.p + arch[i].offset, (size_t)arch[i].size};
            if (width(s) == 64) read_slice(&out[(*count)++], arch[i].cputype, arch[i].cpusubtype, s);
        }
        rc = 0;
    }
done:
    free(arch);
    return rc;
}

/* --- what the slices say together --- */

static void put_seen(text *t, const slice *s, size_t n, int kind) {
    put(t, "; found");
    for (size_t i = 0; i < n; i++) {
        const seen *of = &s[i].of[kind];
        put(t, "%s in %s: ", i ? ";" : "", s[i].arch);
        if (!of->n) put(t, "none");
        for (size_t j = 0; j < of->n; j++) {
            if (j) put(t, ", ");
            if (kind == FUSES) put_fuses(t, of->v[j]);
            else put_value(t, of->v[j]);
        }
        if (of->more) put(t, ", and more");
    }
}

/* Each slice has WHAT once (fuses), or in one spelling, and all have the same. Else WHY says what is wrong. */
static int agree(const slice *s, size_t n, int kind, const char *what, text *why) {
    int none = 0, many = 0, differ = 0;
    for (size_t i = 0; i < n; i++) {
        const seen *of = &s[i].of[kind];
        if (!of->n) none = 1;
        else if (of->n > 1 || (kind == FUSES && of->times > 1)) many = 1;
        else if (s[0].of[kind].n && !same(of->v[0], s[0].of[kind].v[0])) differ = 1;
    }
    if (many) put(why, "more than one %s", what);
    else if (none) put(why, "no %s", what);
    else if (differ) put(why, "the slices disagree on the %s", what);
    return !many && !none && !differ;
}

/* S has the form of the receipt's electron-version and node-version. */
static int is_version(const char *s) {
    if (strlen(s) < 5 || strlen(s) > 64) return 0;
    for (int i = 0; i < 3; i++) {
        size_t n = digits(s);
        if (!n || (n > 1 && *s == '0')) return 0;
        s += n;
        if (i < 2 && *s++ != '.') return 0;
    }
    if (!*s) return 1;
    if (*s != '-') return 0;
    do {
        size_t n = strspn(++s, "0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz-");
        if (!n) return 0;
        s += n;
    } while (*s == '.');
    return !*s;
}

static int is_chrome(const char *s) {
    for (;;) {
        size_t n = digits(s);
        if (!n || (n > 1 && *s == '0')) return 0;
        s += n;
        if (!*s) return 1;
        s++;
    }
}

/* V as a string in OUT; 0 if it doesn't fit. */
static int copy(char *out, size_t room, const uint8_t *v, size_t n) {
    if (n >= room) return 0;
    memcpy(out, v, n);
    out[n] = 0;
    return 1;
}

static void judge_pair(const slice *s, size_t n, const char *plist, ef_versions *v, text *why) {
    char electron[65], chrome[32];
    if (agree(s, n, PAIR, "\"Chrome/A.B.C.D Electron/V\" string", why)) {
        span p = s[0].of[PAIR].v[0];
        const uint8_t *c = p.p + strlen("Chrome/"), *space = memchr(p.p, ' ', p.n), *e = space + strlen(" Electron/");
        if (!copy(electron, sizeof electron, e, (size_t)(p.p + p.n - e)) || !is_version(electron))
            put(why, "Electron's version isn't of a release's form");
        else if (!copy(chrome, sizeof chrome, c, (size_t)(space - c)) || !is_chrome(chrome))
            put(why, "Chrome's version isn't of a release's form");
        else if (!plist || strcmp(plist, electron))
            put(why, "the framework's CFBundleVersion isn't its Electron's version");
        else {
            memcpy(v->electron, electron, sizeof electron);
            memcpy(v->chrome, chrome, sizeof chrome);
            return;
        }
    }
    put_seen(why, s, n, PAIR);
    put(why, "; CFBundleVersion: ");
    if (plist) put_value(why, (span){(const uint8_t *)plist, strlen(plist)});
    else put(why, "none");
}

static void judge_node(const slice *s, size_t n, ef_versions *v, text *why) {
    char node[65];
    if (agree(s, n, NODE, "address of a Node release's headers", why)) {
        span p = s[0].of[NODE].v[0];
        if (copy(node, sizeof node, p.p, p.n) && is_version(node)) {
            memcpy(v->node, node, sizeof node);
            return;
        }
        put(why, "Node's version isn't of a release's form");
    }
    put_seen(why, s, n, NODE);
}

/* 0, or -1 out of memory. */
static int judge_fuses(const ec_content *c, const slice *s, size_t n, ef_info *out, text *why) {
    const char *v = out->v.electron;
    size_t want, any = 0;
    const char *const *names = ec_fuses(c, v, &want);
    for (size_t i = 0; i < n; i++) any += s[i].of[FUSES].n;
    if (!*v) put(why, "Electron's version isn't known");
    else if (!ec_version_cmp(v, "")) put(why, "Electron %s can't be put in order among the releases", v);
    else if (!want && !any) return 0;
    else if (!want) put(why, "Drydock's table lists no fuses for Electron %s, and the framework holds some", v);
    else {
        int cut = 0, version = 0, count = 0, state = 0;
        for (size_t i = 0; i < n; i++)
            for (size_t j = 0; j < s[i].of[FUSES].n; j++) {
                span f = s[i].of[FUSES].v[j];
                if (f.n < 2 || f.n - 2 < f.p[1]) { cut = 1; continue; }
                version |= f.p[0] != 1;
                count |= f.p[1] != want;
                for (size_t k = 2; k < f.n; k++) state |= f.p[k] != '0' && f.p[k] != '1' && f.p[k] != 'r';
            }
        if (cut) put(why, "the fuses are cut off by the end of their slice");
        else if (version) put(why, "the fuses' version isn't 1");
        else if (count) put(why, "Drydock's table lists %zu fuses for Electron %s, and the framework holds another number", want, v);
        else if (state) put(why, "a fuse's state isn't 0, 1 or r");
        else if (agree(s, n, FUSES, "record of the fuses", why)) {
            if (!(out->fuse = calloc(want, sizeof *out->fuse))) return -1;
            for (; out->nfuse < want; out->nfuse++) {
                out->fuse[out->nfuse].name = names[out->nfuse];
                out->fuse[out->nfuse].state = (char)s[0].of[FUSES].v[0].p[2 + out->nfuse];
            }
            return 0;
        }
    }
    put_seen(why, s, n, FUSES);
    return 0;
}

int ef_read(const ec_content *c, const uint8_t *bytes, size_t n, const char *plist_version, ef_info *out) {
    slice s[MAX_SLICES];
    text why[4];                /* the pair's, which is Electron's and Chrome's; Node's; the fuses' */
    char **to[4] = {&out->why[0], &out->why[1], &out->why[2], &out->fuse_why};
    size_t count;
    int rc;
    memset(out, 0, sizeof *out);
    memset(why, 0, sizeof why);
    rc = read_slices((span){bytes, n}, s, &count, &why[0]);
    if (rc > 0) {
        for (int i = 1; i < 4; i++) if (why[0].s) put(&why[i], "%s", why[0].s);
        rc = 0;
    } else if (!rc) {
        judge_pair(s, count, plist_version, &out->v, &why[0]);
        /* put() takes at most 255 bytes at once */
        for (size_t i = 0; i < why[0].n; i += 200) put(&why[1], "%.200s", why[0].s + i);
        judge_node(s, count, &out->v, &why[2]);
        rc = judge_fuses(c, s, count, out, &why[3]);
    }
    for (int i = 0; i < 4; i++) {
        *to[i] = why[i].s;
        if (why[i].failed) rc = -1;
    }
    return rc;
}

void ef_free(ef_info *i) {
    for (int k = 0; k < 3; k++) free(i->why[k]);
    free(i->fuse_why);
    free(i->fuse);
    memset(i, 0, sizeof *i);
}
