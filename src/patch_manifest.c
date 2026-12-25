#include "patch_manifest.h"
#include "arch_names.h"
#include "script.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define FIELD_MAX 256

void dp_free(dp_manifest *m) {
    int i, j;
    if (!m) return;
    free(m->path); free(m->target); free(m->source); free(m->build);
    for (i = 0; i < m->ngroups; i++) {
        free(m->groups[i].from);
        for (j = 0; j < m->groups[i].nlabels; j++) free(m->groups[i].labels[j]);
        free(m->groups[i].labels);
    }
    free(m->groups);
    for (i = 0; i < m->nhunks; i++) { free(m->hunks[i].expect); free(m->hunks[i].replace); }
    free(m->hunks);
    memset(m, 0, sizeof *m);
}

static char *dup(const char *s) {
    size_t n = strlen(s) + 1;
    char *p = malloc(n);
    if (p) memcpy(p, s, n);
    return p;
}

static int hexval(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    return -1;
}

static int is_hex64(const char *s) {
    size_t i;
    if (strlen(s) != 64) return 0;
    for (i = 0; i < 64; i++) if (hexval(s[i]) < 0) return 0;
    return 1;
}

/* 0 ok, 1 malformed (bad char, odd length, empty), 2 out of memory. */
static int decode_hex(const char *s, uint8_t **out, size_t *len) {
    size_t n = strlen(s), i;
    uint8_t *p;
    if (n == 0 || (n & 1)) return 1;
    for (i = 0; i < n; i++) if (hexval(s[i]) < 0) return 1;
    p = malloc(n / 2);
    if (!p) return 2;
    for (i = 0; i < n; i += 2) p[i / 2] = (uint8_t)(hexval(s[i]) * 16 + hexval(s[i + 1]));
    *out = p; *len = n / 2;
    return 0;
}

static int parse_off(const char *s, uint64_t *out) {
    size_t n, i;
    uint64_t v = 0;
    if (s[0] != '0' || s[1] != 'x') return 0;
    n = strlen(s + 2);
    if (n == 0 || n > 16) return 0;   /* more than 16 digits cannot fit uint64 */
    for (i = 0; i < n; i++) {
        int d = hexval(s[2 + i]);
        if (d < 0) return 0;
        v = (v << 4) | (uint64_t)d;
    }
    *out = v;
    return 1;
}

static const dp_hunk *cmp_hunks;
static int cmp_idx(const void *a, const void *b) {
    const dp_hunk *x = &cmp_hunks[*(const int *)a], *y = &cmp_hunks[*(const int *)b];
    if (x->arch != y->arch) return x->arch < y->arch ? -1 : 1;
    if (x->off != y->off) return x->off < y->off ? -1 : 1;
    return x->line < y->line ? -1 : x->line > y->line;
}

static void refuse(char *err, size_t errsz, const char *path, int line, const char *why) {
    snprintf(err, errsz, "%s:%d: %s", path, line, why);
}

static int slurp(const char *path, char **buf, size_t *len) {
    FILE *f = fopen(path, "rb");
    size_t cap = 4096, n = 0;
    char *b;
    if (!f) return 2;
    b = malloc(cap);
    if (!b) { fclose(f); return 2; }
    for (;;) {
        size_t got;
        if (n == cap) {
            char *nb = realloc(b, cap * 2);
            if (!nb) { free(b); fclose(f); return 2; }
            b = nb; cap *= 2;
        }
        got = fread(b + n, 1, cap - n, f);
        n += got;
        if (got == 0) break;
    }
    if (ferror(f)) { free(b); fclose(f); return 2; }
    fclose(f);
    *buf = b; *len = n;
    return 0;
}

enum { SEEN_FORMAT = 1, SEEN_TARGET = 2, SEEN_SOURCE = 4, SEEN_BASE = 8, SEEN_RESULT = 16, SEEN_SIG = 32 };

static int grow(void **arr, int n, size_t elt) {
    if (n % 16 == 0) {
        void *p = realloc(*arr, (size_t)(n + 16) * elt);
        if (!p) return 0;
        *arr = p;
    }
    return 1;
}

int dp_load(const char *path, dp_manifest *m, char *err, size_t errsz) {
    char *buf = NULL, *line, *argv[FIELD_MAX], serr[160];
    size_t len, pos = 0;
    int lineno = 0, seen = 0, first = 1, rc = 1, argc, i;
    char why[200];

    memset(m, 0, sizeof *m);
    if (errsz) err[0] = '\0';
    if (slurp(path, &buf, &len)) {
        snprintf(err, errsz, "%s: cannot read: %s", path, errno ? strerror(errno) : "out of memory");
        return 2;
    }
    m->path = dup(path);
    if (!m->path) { free(buf); snprintf(err, errsz, "%s: out of memory", path); return 2; }

    while (pos < len) {
        size_t end = pos, k;
        const char *d;
        lineno++;
        while (end < len && buf[end] != '\n') end++;
        /* Terminate in place; the buffer's own spare byte is not needed since
         * a final line with no newline is terminated by realloc'ing below. */
        if (end == len) {
            char *nb = realloc(buf, len + 1);
            if (!nb) { rc = 2; snprintf(err, errsz, "%s: out of memory", path); goto fail; }
            buf = nb;
        }
        if (memchr(buf + pos, '\0', end - pos)) { refuse(err, errsz, path, lineno, "unexpected character: NUL"); goto fail; }
        buf[end] = '\0';
        line = buf + pos;
        pos = end + 1;
        for (k = 0; line[k]; k++)
            if (line[k] == '\r') { refuse(err, errsz, path, lineno, "unexpected character: carriage return"); goto fail; }
        argc = ms_split(line, argv, FIELD_MAX, serr, sizeof serr);
        if (argc < 0) { snprintf(why, sizeof why, "%s", serr); refuse(err, errsz, path, lineno, why); goto fail; }
        if (argc == 0) continue;
        d = argv[0];

        if (first) {
            first = 0;
            if (strcmp(d, "format") != 0) { refuse(err, errsz, path, lineno, "the first directive must be format"); goto fail; }
        }

#define NEED(n_, usage) do { if (argc != (n_)) { refuse(err, errsz, path, lineno, "wrong field count; expected: " usage); goto fail; } } while (0)
#define ONCE(bit, name) do { if (seen & (bit)) { refuse(err, errsz, path, lineno, "duplicate " name); goto fail; } seen |= (bit); } while (0)

        if (!strcmp(d, "format")) {
            NEED(3, "format drydock-patch 1");
            ONCE(SEEN_FORMAT, "format");
            if (strcmp(argv[1], "drydock-patch") || strcmp(argv[2], "1")) {
                refuse(err, errsz, path, lineno, "unsupported format; expected: format drydock-patch 1"); goto fail;
            }
        } else if (!strcmp(d, "target")) {
            NEED(2, "target ABSPATH");
            ONCE(SEEN_TARGET, "target");
            if (argv[1][0] != '/') { refuse(err, errsz, path, lineno, "target must be an absolute path"); goto fail; }
            if (!(m->target = dup(argv[1]))) { rc = 2; goto oom; }
        } else if (!strcmp(d, "source")) {
            NEED(3, "source AUTHOR TERMS");
            ONCE(SEEN_SOURCE, "source");
            if (!argv[1][0] || !argv[2][0]) { refuse(err, errsz, path, lineno, "empty source field"); goto fail; }
            {
                size_t a = strlen(argv[1]), b = strlen(argv[2]);
                m->source = malloc(a + b + 2);
                if (!m->source) { rc = 2; goto oom; }
                memcpy(m->source, argv[1], a); m->source[a] = ' ';
                memcpy(m->source + a + 1, argv[2], b + 1);
            }
        } else if (!strcmp(d, "base")) {
            NEED(4, "base sha256 HEX64 BUILD");
            ONCE(SEEN_BASE, "base");
            if (strcmp(argv[1], "sha256")) { refuse(err, errsz, path, lineno, "base hash must be sha256"); goto fail; }
            if (!is_hex64(argv[2])) { refuse(err, errsz, path, lineno, "base hash must be 64 lowercase hex digits"); goto fail; }
            if (!argv[3][0]) { refuse(err, errsz, path, lineno, "empty build"); goto fail; }
            memcpy(m->base, argv[2], 65);
            if ((seen & SEEN_RESULT) && !strcmp(m->base, m->result)) {
                refuse(err, errsz, path, lineno, "base and result are the same hash; nothing would change"); goto fail;
            }
            if (!(m->build = dup(argv[3]))) { rc = 2; goto oom; }
        } else if (!strcmp(d, "result")) {
            NEED(3, "result sha256 HEX64");
            ONCE(SEEN_RESULT, "result");
            if (strcmp(argv[1], "sha256")) { refuse(err, errsz, path, lineno, "result hash must be sha256"); goto fail; }
            if (!is_hex64(argv[2])) { refuse(err, errsz, path, lineno, "result hash must be 64 lowercase hex digits"); goto fail; }
            memcpy(m->result, argv[2], 65);
            if ((seen & SEEN_BASE) && !strcmp(m->base, m->result)) {
                refuse(err, errsz, path, lineno, "base and result are the same hash; nothing would change"); goto fail;
            }
        } else if (!strcmp(d, "signature")) {
            NEED(2, "signature removed|stale|unchanged");
            ONCE(SEEN_SIG, "signature");
            if (!strcmp(argv[1], "removed")) m->sig = DP_SIG_REMOVED;
            else if (!strcmp(argv[1], "stale")) m->sig = DP_SIG_STALE;
            else if (!strcmp(argv[1], "unchanged")) m->sig = DP_SIG_UNCHANGED;
            else { refuse(err, errsz, path, lineno, "signature must be removed, stale or unchanged"); goto fail; }
        } else if (!strcmp(d, "group")) {
            dp_group *g;
            int a0 = 1;
            if (!grow((void **)&m->groups, m->ngroups, sizeof *m->groups)) { rc = 2; goto oom; }
            g = &m->groups[m->ngroups];
            memset(g, 0, sizeof *g);
            m->ngroups++;
            if (argc > 1 && !strncmp(argv[1], "from=", 5)) {
                if (!argv[1][5]) { refuse(err, errsz, path, lineno, "empty from="); goto fail; }
                if (!(g->from = dup(argv[1] + 5))) { rc = 2; goto oom; }
                a0 = 2;
            }
            if (argc > a0) {
                g->labels = calloc((size_t)(argc - a0), sizeof *g->labels);
                if (!g->labels) { rc = 2; goto oom; }
                for (i = a0; i < argc; i++) {
                    if (!(g->labels[g->nlabels] = dup(argv[i]))) { rc = 2; goto oom; }
                    g->nlabels++;
                }
            }
        } else if (!strcmp(d, "hunk")) {
            dp_hunk *h;
            size_t elen, rlen;
            int r;
            NEED(5, "hunk ARCH 0xOFF EXPECTHEX REPLACEHEX");
            if (m->ngroups == 0) { refuse(err, errsz, path, lineno, "hunk before any group"); goto fail; }
            if (!grow((void **)&m->hunks, m->nhunks, sizeof *m->hunks)) { rc = 2; goto oom; }
            h = &m->hunks[m->nhunks];
            memset(h, 0, sizeof *h);
            m->nhunks++;
            h->line = lineno;
            h->group = m->ngroups - 1;
            if ((h->arch = ma_lookup(argv[1])) < 0) { refuse(err, errsz, path, lineno, "unknown arch"); goto fail; }
            if (!parse_off(argv[2], &h->off)) { refuse(err, errsz, path, lineno, "offset must be 0x and at most 16 lowercase hex digits"); goto fail; }
            if ((r = decode_hex(argv[3], &h->expect, &elen))) {
                if (r == 2) { rc = 2; goto oom; }
                refuse(err, errsz, path, lineno, "expected bytes must be non-empty, even-length lowercase hex"); goto fail;
            }
            if ((r = decode_hex(argv[4], &h->replace, &rlen))) {
                if (r == 2) { rc = 2; goto oom; }
                refuse(err, errsz, path, lineno, "replacement bytes must be non-empty, even-length lowercase hex"); goto fail;
            }
            if (elen != rlen) { refuse(err, errsz, path, lineno, "expected and replacement bytes differ in length"); goto fail; }
            h->len = elen;
            if (!memcmp(h->expect, h->replace, elen)) {
                refuse(err, errsz, path, lineno, "expected and replacement bytes are the same; the hunk changes nothing"); goto fail;
            }
            if (h->off + (uint64_t)elen < h->off) { refuse(err, errsz, path, lineno, "offset plus length overflows"); goto fail; }
        } else {
            snprintf(why, sizeof why, "unknown directive '%.40s'", d);
            refuse(err, errsz, path, lineno, why);
            goto fail;
        }
    }

    {
        static const struct { int bit; const char *name; } req[] = {
            { SEEN_FORMAT, "format" }, { SEEN_TARGET, "target" }, { SEEN_SOURCE, "source" },
            { SEEN_BASE, "base" }, { SEEN_RESULT, "result" }, { SEEN_SIG, "signature" } };
        for (i = 0; i < 6; i++)
            if (!(seen & req[i].bit)) {
                snprintf(why, sizeof why, "missing %s", req[i].name);
                refuse(err, errsz, path, lineno ? lineno : 1, why);
                goto fail;
            }
    }

    /* Overlap is per arch on [off, off+len); adjacent hunks are fine. Sorted
     * copy of indices, so m->hunks stays in file order. */
    if (m->nhunks > 1) {
        int *idx = malloc((size_t)m->nhunks * sizeof *idx);
        if (!idx) { rc = 2; goto oom; }
        for (i = 0; i < m->nhunks; i++) idx[i] = i;
        cmp_hunks = m->hunks;
        qsort(idx, (size_t)m->nhunks, sizeof *idx, cmp_idx);
        for (i = 1; i < m->nhunks; i++) {
            const dp_hunk *p = &m->hunks[idx[i - 1]], *c = &m->hunks[idx[i]];
            if (p->arch == c->arch && p->off + p->len > c->off) {
                int at = p->line > c->line ? p->line : c->line;
                free(idx);
                refuse(err, errsz, path, at, "hunk overlaps another hunk on the same arch");
                goto fail;
            }
        }
        free(idx);
    }

    free(buf);
    return 0;

oom:
    snprintf(err, errsz, "%s: out of memory", path);
fail:
    free(buf);
    dp_free(m);
    return rc;
}
