#include "patch_manifest.h"
#include "arch_names.h"
#include "script.h"
#include "sha256hex.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define FIELD_MAX 256

static void free_op(dp_op *op) {
    int j;
    free(op->id);
    free(op->target);
    free(op->after_id);
    free(op->owner);
    free(op->fwd.name);
    free(op->rev.name);
    for (j = 0; j < op->nlabels; j++) free(op->labels[j]);
    free(op->labels);
}

void dp_free(dp_manifest *m) {
    int i, j;
    if (!m) return;
    free(m->path); free(m->set_id); free(m->target); free(m->source); free(m->terms); free(m->build);
    for (i = 0; i < m->ngroups; i++) {
        free(m->groups[i].from);
        for (j = 0; j < m->groups[i].nlabels; j++) free(m->groups[i].labels[j]);
        free(m->groups[i].labels);
    }
    free(m->groups);
    for (i = 0; i < m->nhunks; i++) { free(m->hunks[i].expect); free(m->hunks[i].replace); }
    free(m->hunks);
    for (i = 0; i < m->nops; i++) free_op(&m->ops[i]);
    free(m->ops);
    memset(m, 0, sizeof *m);
}

static char *sdup(const char *s) {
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

static int is_safe_token(const char *s) {
    size_t i;
    if (!s[0]) return 0;
    for (i = 0; s[i]; i++) {
        unsigned char c = (unsigned char)s[i];
        if (!((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
              (c >= '0' && c <= '9') || c == '.' || c == '_' || c == ':' || c == '-'))
            return 0;
    }
    return 1;
}

static int is_safe_basename(const char *s) {
    size_t i;
    if (!s[0] || !strcmp(s, ".") || !strcmp(s, "..")) return 0;
    for (i = 0; s[i]; i++) {
        unsigned char c = (unsigned char)s[i];
        if (c == '/' || c == '\\' || c < 0x20 || c == 0x7f) return 0;
    }
    return 1;
}

/* 1 ok, 0 malformed (not unsigned decimal), -1 overflow. */
static int parse_u64(const char *s, uint64_t *out) {
    size_t i;
    uint64_t v = 0;
    if (!s[0]) return 0;
    for (i = 0; s[i]; i++) {
        uint64_t d;
        if (s[i] < '0' || s[i] > '9') return 0;
        d = (uint64_t)(s[i] - '0');
        if (v > (UINT64_MAX - d) / 10u) return -1;
        v = v * 10u + d;
    }
    *out = v;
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

/* 0 ok, 1 refused (symlink or non-regular file), 2 I/O or OOM. */
static int slurp(const char *path, char **buf, size_t *len, char *err, size_t errsz) {
    struct stat st;
    int fd;
    size_t cap = 4096, n = 0;
    char *b;

    if (lstat(path, &st) != 0) {
        snprintf(err, errsz, "%s: cannot read: %s", path, strerror(errno));
        return 2;
    }
    if (S_ISLNK(st.st_mode)) {
        refuse(err, errsz, path, 1, "manifest path must not be a symlink");
        return 1;
    }
    if (!S_ISREG(st.st_mode)) {
        refuse(err, errsz, path, 1, "manifest path must be a regular file");
        return 1;
    }
    fd = open(path, O_RDONLY | O_NOFOLLOW);
    if (fd < 0) {
        if (errno == ELOOP) {
            refuse(err, errsz, path, 1, "manifest path must not be a symlink");
            return 1;
        }
        snprintf(err, errsz, "%s: cannot read: %s", path, strerror(errno));
        return 2;
    }
    if (fstat(fd, &st) != 0) {
        int e = errno;
        close(fd);
        snprintf(err, errsz, "%s: cannot read: %s", path, strerror(e));
        return 2;
    }
    if (!S_ISREG(st.st_mode)) {
        close(fd);
        refuse(err, errsz, path, 1, "manifest path must be a regular file");
        return 1;
    }
    b = malloc(cap);
    if (!b) {
        close(fd);
        snprintf(err, errsz, "%s: out of memory", path);
        return 2;
    }
    for (;;) {
        ssize_t got;
        if (n == cap) {
            char *nb = realloc(b, cap * 2);
            if (!nb) {
                free(b); close(fd);
                snprintf(err, errsz, "%s: out of memory", path);
                return 2;
            }
            b = nb; cap *= 2;
        }
        got = read(fd, b + n, cap - n);
        if (got < 0) {
            if (errno == EINTR) continue;
            snprintf(err, errsz, "%s: cannot read: %s", path, strerror(errno));
            free(b); close(fd);
            return 2;
        }
        if (got == 0) break;
        n += (size_t)got;
    }
    close(fd);
    *buf = b; *len = n;
    return 0;
}

enum {
    SEEN_FORMAT = 1, SEEN_TARGET = 2, SEEN_SOURCE = 4, SEEN_BASE = 8,
    SEEN_RESULT = 16, SEEN_SIG = 32, SEEN_SET = 64, SEEN_BUILD = 128
};

enum {
    OP_SEEN_ID = 1, OP_SEEN_OP = 2, OP_SEEN_BASE = 4, OP_SEEN_RESULT = 8,
    OP_SEEN_SIG = 16, OP_SEEN_ENT = 32, OP_SEEN_CACHE = 64, OP_SEEN_OWNER = 128,
    OP_SEEN_FWD = 256, OP_SEEN_REV = 512, OP_SEEN_LABELS = 1024
};

static int grow(void **arr, int n, size_t elt) {
    if (n % 16 == 0) {
        void *p = realloc(*arr, (size_t)(n + 16) * elt);
        if (!p) return 0;
        *arr = p;
    }
    return 1;
}

static int finalize_op(const dp_op *op, int op_seen, const char *path, int at_line,
                       char *err, size_t errsz) {
    static const struct { int bit; const char *name; } req[] = {
        { OP_SEEN_ID, "id" }, { OP_SEEN_OP, "op" }, { OP_SEEN_BASE, "base" },
        { OP_SEEN_RESULT, "result" }, { OP_SEEN_SIG, "signature" },
        { OP_SEEN_CACHE, "dyld_cache_member" }
    };
    int i;
    char why[200];
    for (i = 0; i < 6; i++) {
        if (!(op_seen & req[i].bit)) {
            snprintf(why, sizeof why, "target '%s': missing %s", op->target, req[i].name);
            refuse(err, errsz, path, at_line, why);
            return 1;
        }
    }
    if (op->kind == DP_OP_ADD) {
        if (!op->base_absent) {
            refuse(err, errsz, path, at_line, "op add requires base absent");
            return 1;
        }
        if (!(op_seen & OP_SEEN_OWNER)) {
            refuse(err, errsz, path, at_line, "op add requires ownership");
            return 1;
        }
        if (!op->fwd.present) {
            refuse(err, errsz, path, at_line, "op add requires payload forward");
            return 1;
        }
        if (op->rev.present) {
            refuse(err, errsz, path, op->rev.line, "op add must not have payload reverse");
            return 1;
        }
        if (op->fwd.bytes != op->result_bytes) {
            refuse(err, errsz, path, op->fwd.line, "op add payload forward length must match result bytes");
            return 1;
        }
    } else {
        if (op->base_absent) {
            refuse(err, errsz, path, at_line, "op delta/replace cannot have base absent");
            return 1;
        }
        if (op_seen & OP_SEEN_OWNER) {
            refuse(err, errsz, path, at_line, "ownership is only allowed for op add");
            return 1;
        }
        if (!strcmp(op->base, op->result)) {
            refuse(err, errsz, path, at_line, "base and result are the same hash; nothing would change");
            return 1;
        }
        if (!op->fwd.present) {
            refuse(err, errsz, path, at_line, "missing payload forward");
            return 1;
        }
        if (!op->rev.present) {
            refuse(err, errsz, path, at_line, "missing payload reverse");
            return 1;
        }
        if (op->kind == DP_OP_DELTA) {
            if (op->fwd.bytes > DP_V2_MAX_DELTA_BYTES) {
                refuse(err, errsz, path, op->fwd.line, "delta payload exceeds 2 MiB ceiling");
                return 1;
            }
            if (op->rev.bytes > DP_V2_MAX_DELTA_BYTES) {
                refuse(err, errsz, path, op->rev.line, "delta payload exceeds 2 MiB ceiling");
                return 1;
            }
        } else {
            if (op->fwd.bytes != op->result_bytes) {
                refuse(err, errsz, path, op->fwd.line, "op replace payload forward length must match result bytes");
                return 1;
            }
            if (op->rev.bytes != op->base_bytes) {
                refuse(err, errsz, path, op->rev.line, "op replace payload reverse length must match base bytes");
                return 1;
            }
        }
    }
    return 0;
}

static int check_dag(dp_manifest *m, const char *path, char *err, size_t errsz) {
    int i, j;
    unsigned char *color;
    int *stack;

    for (i = 0; i < m->nops; i++) {
        m->ops[i].after_idx = -1;
        if (!m->ops[i].after_id) continue;
        for (j = 0; j < m->nops; j++) {
            if (!strcmp(m->ops[i].after_id, m->ops[j].id)) {
                m->ops[i].after_idx = j;
                break;
            }
        }
        if (m->ops[i].after_idx < 0) {
            refuse(err, errsz, path, m->ops[i].line, "unknown predecessor in after=");
            return 1;
        }
        if (m->ops[i].after_idx == i) {
            refuse(err, errsz, path, m->ops[i].line, "cyclic dependency: target depends on itself");
            return 1;
        }
    }

    if (m->nops <= 0) return 0;
    color = calloc((size_t)m->nops, 1);
    stack = malloc((size_t)m->nops * sizeof *stack);
    if (!color || !stack) {
        free(color); free(stack);
        snprintf(err, errsz, "%s: out of memory", path);
        return 2;
    }
    for (i = 0; i < m->nops; i++) {
        int cur = i, top = 0;
        if (color[cur] != 0) continue;
        while (cur >= 0 && color[cur] == 0) {
            color[cur] = 1;
            stack[top++] = cur;
            cur = m->ops[cur].after_idx;
        }
        if (cur >= 0 && color[cur] == 1) {
            int at = m->ops[stack[top - 1]].line;
            if (m->ops[cur].line > at) at = m->ops[cur].line;
            free(color); free(stack);
            refuse(err, errsz, path, at, "cyclic dependency in after= chain");
            return 1;
        }
        while (top > 0) color[stack[--top]] = 2;
    }
    free(color); free(stack);
    return 0;
}

static int is_v1_only(const char *d) {
    return !strcmp(d, "group") || !strcmp(d, "hunk");
}

static int is_v2_only(const char *d) {
    return !strcmp(d, "set") || !strcmp(d, "build") || !strcmp(d, "id") ||
           !strcmp(d, "op") || !strcmp(d, "dyld_cache_member") ||
           !strcmp(d, "ownership") || !strcmp(d, "payload") ||
           !strcmp(d, "entitlements") || !strcmp(d, "labels");
}

int dp_load(const char *path, dp_manifest *m, char *err, size_t errsz) {
    char *buf = NULL, *line, *argv[FIELD_MAX], serr[160];
    size_t len, pos = 0;
    int lineno = 0, seen = 0, op_seen = 0, first = 1, rc = 1, argc, i;
    char why[200];

    memset(m, 0, sizeof *m);
    if (errsz) err[0] = '\0';
    rc = slurp(path, &buf, &len, err, errsz);
    if (rc) return rc;
    rc = 1;
    dd_sha256_hex(buf, len, m->manifest_sha256);
    m->path = sdup(path);
    if (!m->path) { free(buf); snprintf(err, errsz, "%s: out of memory", path); return 2; }

    while (pos < len) {
        size_t end = pos, k;
        const char *d;
        lineno++;
        while (end < len && buf[end] != '\n') end++;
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
#define OP_ONCE(bit, name) do { if (op_seen & (bit)) { refuse(err, errsz, path, lineno, "duplicate " name); goto fail; } op_seen |= (bit); } while (0)

        if (!strcmp(d, "format")) {
            NEED(3, "format drydock-patch 1|2");
            ONCE(SEEN_FORMAT, "format");
            if (strcmp(argv[1], "drydock-patch")) {
                refuse(err, errsz, path, lineno, "unsupported format; expected: format drydock-patch 1|2"); goto fail;
            }
            if (!strcmp(argv[2], "1")) m->version = 1;
            else if (!strcmp(argv[2], "2")) m->version = 2;
            else {
                refuse(err, errsz, path, lineno, "unsupported format version; expected: format drydock-patch 1|2"); goto fail;
            }
        } else if (m->version == 1) {
            if (is_v2_only(d)) {
                refuse(err, errsz, path, lineno, "v2 directive not allowed in format 1"); goto fail;
            }
            if (!strcmp(d, "target")) {
                NEED(2, "target ABSPATH");
                ONCE(SEEN_TARGET, "target");
                if (argv[1][0] != '/') { refuse(err, errsz, path, lineno, "target must be an absolute path"); goto fail; }
                if (!(m->target = sdup(argv[1]))) { rc = 2; goto oom; }
            } else if (!strcmp(d, "source")) {
                NEED(3, "source AUTHOR TERMS");
                ONCE(SEEN_SOURCE, "source");
                if (!argv[1][0] || !argv[2][0]) { refuse(err, errsz, path, lineno, "empty source field"); goto fail; }
                m->source = sdup(argv[1]);
                m->terms = sdup(argv[2]);
                if (!m->source || !m->terms) { rc = 2; goto oom; }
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
                if (!(m->build = sdup(argv[3]))) { rc = 2; goto oom; }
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
                    if (!(g->from = sdup(argv[1] + 5))) { rc = 2; goto oom; }
                    a0 = 2;
                }
                if (argc > a0) {
                    g->labels = calloc((size_t)(argc - a0), sizeof *g->labels);
                    if (!g->labels) { rc = 2; goto oom; }
                    for (i = a0; i < argc; i++) {
                        if (!(g->labels[g->nlabels] = sdup(argv[i]))) { rc = 2; goto oom; }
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
        } else {
            /* format drydock-patch 2 */
            dp_op *op = m->nops > 0 ? &m->ops[m->nops - 1] : NULL;
            if (is_v1_only(d)) {
                refuse(err, errsz, path, lineno, "v1 directive not allowed in format 2"); goto fail;
            }
            if (!strcmp(d, "set")) {
                NEED(2, "set ID");
                ONCE(SEEN_SET, "set");
                if (m->nops > 0) { refuse(err, errsz, path, lineno, "set must appear before targets"); goto fail; }
                if (!is_safe_token(argv[1])) { refuse(err, errsz, path, lineno, "invalid set id"); goto fail; }
                if (!(m->set_id = sdup(argv[1]))) { rc = 2; goto oom; }
            } else if (!strcmp(d, "source")) {
                NEED(3, "source AUTHOR TERMS");
                ONCE(SEEN_SOURCE, "source");
                if (m->nops > 0) { refuse(err, errsz, path, lineno, "source must appear before targets"); goto fail; }
                if (!argv[1][0] || !argv[2][0]) { refuse(err, errsz, path, lineno, "empty source field"); goto fail; }
                m->source = sdup(argv[1]);
                m->terms = sdup(argv[2]);
                if (!m->source || !m->terms) { rc = 2; goto oom; }
            } else if (!strcmp(d, "build")) {
                NEED(2, "build BUILD");
                ONCE(SEEN_BUILD, "build");
                if (m->nops > 0) { refuse(err, errsz, path, lineno, "build must appear before targets"); goto fail; }
                if (!argv[1][0]) { refuse(err, errsz, path, lineno, "empty build"); goto fail; }
                if (!(m->build = sdup(argv[1]))) { rc = 2; goto oom; }
            } else if (!strcmp(d, "target")) {
                dp_op *nop;
                if (argc < 2 || argc > 3) {
                    refuse(err, errsz, path, lineno, "wrong field count; expected: target ABSPATH [after=ID]"); goto fail;
                }
                if (argv[1][0] != '/') { refuse(err, errsz, path, lineno, "target must be an absolute path"); goto fail; }
                for (i = 0; i < m->nops; i++) {
                    if (!strcmp(m->ops[i].target, argv[1])) {
                        refuse(err, errsz, path, lineno, "duplicate target"); goto fail;
                    }
                }
                if (op && finalize_op(op, op_seen, path, lineno - 1, err, errsz)) goto fail;
                if (!grow((void **)&m->ops, m->nops, sizeof *m->ops)) { rc = 2; goto oom; }
                nop = &m->ops[m->nops];
                memset(nop, 0, sizeof *nop);
                nop->after_idx = -1;
                nop->line = lineno;
                m->nops++;
                op_seen = 0;
                if (!(nop->target = sdup(argv[1]))) { rc = 2; goto oom; }
                if (argc == 3) {
                    if (strncmp(argv[2], "after=", 6) != 0) {
                        refuse(err, errsz, path, lineno, "expected after=ID"); goto fail;
                    }
                    if (!is_safe_token(argv[2] + 6)) {
                        refuse(err, errsz, path, lineno, "invalid after= predecessor id"); goto fail;
                    }
                    if (!(nop->after_id = sdup(argv[2] + 6))) { rc = 2; goto oom; }
                }
            } else if (!strcmp(d, "id") || !strcmp(d, "op") || !strcmp(d, "base") ||
                       !strcmp(d, "result") || !strcmp(d, "signature") ||
                       !strcmp(d, "entitlements") || !strcmp(d, "dyld_cache_member") ||
                       !strcmp(d, "ownership") || !strcmp(d, "payload") || !strcmp(d, "labels")) {
                if (!op) {
                    snprintf(why, sizeof why, "%s before any target", d);
                    refuse(err, errsz, path, lineno, why);
                    goto fail;
                }
                if (!strcmp(d, "id")) {
                    NEED(2, "id ID");
                    OP_ONCE(OP_SEEN_ID, "id");
                    if (!is_safe_token(argv[1])) { refuse(err, errsz, path, lineno, "invalid target id"); goto fail; }
                    for (i = 0; i < m->nops - 1; i++) {
                        if (m->ops[i].id && !strcmp(m->ops[i].id, argv[1])) {
                            refuse(err, errsz, path, lineno, "duplicate id"); goto fail;
                        }
                    }
                    if (!(op->id = sdup(argv[1]))) { rc = 2; goto oom; }
                } else if (!strcmp(d, "op")) {
                    NEED(2, "op delta|replace|add");
                    OP_ONCE(OP_SEEN_OP, "op");
                    if (!strcmp(argv[1], "delta")) op->kind = DP_OP_DELTA;
                    else if (!strcmp(argv[1], "replace")) op->kind = DP_OP_REPLACE;
                    else if (!strcmp(argv[1], "add")) op->kind = DP_OP_ADD;
                    else { refuse(err, errsz, path, lineno, "op must be delta, replace or add"); goto fail; }
                } else if (!strcmp(d, "base")) {
                    OP_ONCE(OP_SEEN_BASE, "base");
                    if (argc == 2 && !strcmp(argv[1], "absent")) {
                        op->base_absent = 1;
                        op->base_bytes = 0;
                    } else if (argc == 4) {
                        uint64_t sz;
                        int pr;
                        if (strcmp(argv[1], "sha256")) { refuse(err, errsz, path, lineno, "base hash must be sha256"); goto fail; }
                        if (!is_hex64(argv[2])) { refuse(err, errsz, path, lineno, "base hash must be 64 lowercase hex digits"); goto fail; }
                        pr = parse_u64(argv[3], &sz);
                        if (pr < 0) { refuse(err, errsz, path, lineno, "base length overflow"); goto fail; }
                        if (pr == 0) { refuse(err, errsz, path, lineno, "base length must be unsigned decimal bytes"); goto fail; }
                        if (sz == 0) { refuse(err, errsz, path, lineno, "base length out of range"); goto fail; }
                        if (sz > DP_V2_MAX_TARGET_BYTES) { refuse(err, errsz, path, lineno, "base length exceeds 16 MiB ceiling"); goto fail; }
                        memcpy(op->base, argv[2], 65);
                        op->base_bytes = sz;
                    } else {
                        refuse(err, errsz, path, lineno, "wrong field count; expected: base sha256 HEX64 BYTES or base absent"); goto fail;
                    }
                } else if (!strcmp(d, "result")) {
                    uint64_t sz;
                    int pr;
                    NEED(4, "result sha256 HEX64 BYTES");
                    OP_ONCE(OP_SEEN_RESULT, "result");
                    if (strcmp(argv[1], "sha256")) { refuse(err, errsz, path, lineno, "result hash must be sha256"); goto fail; }
                    if (!is_hex64(argv[2])) { refuse(err, errsz, path, lineno, "result hash must be 64 lowercase hex digits"); goto fail; }
                    pr = parse_u64(argv[3], &sz);
                    if (pr < 0) { refuse(err, errsz, path, lineno, "result length overflow"); goto fail; }
                    if (pr == 0) { refuse(err, errsz, path, lineno, "result length must be unsigned decimal bytes"); goto fail; }
                    if (sz == 0) { refuse(err, errsz, path, lineno, "result length out of range"); goto fail; }
                    if (sz > DP_V2_MAX_TARGET_BYTES) { refuse(err, errsz, path, lineno, "result length exceeds 16 MiB ceiling"); goto fail; }
                    memcpy(op->result, argv[2], 65);
                    op->result_bytes = sz;
                } else if (!strcmp(d, "signature")) {
                    NEED(2, "signature removed|stale|unchanged|refresh");
                    OP_ONCE(OP_SEEN_SIG, "signature");
                    if (!strcmp(argv[1], "removed")) op->sig = DP_SIG_REMOVED;
                    else if (!strcmp(argv[1], "stale")) op->sig = DP_SIG_STALE;
                    else if (!strcmp(argv[1], "unchanged")) op->sig = DP_SIG_UNCHANGED;
                    else if (!strcmp(argv[1], "refresh")) op->sig = DP_SIG_REFRESH;
                    else { refuse(err, errsz, path, lineno, "signature must be removed, stale, unchanged or refresh"); goto fail; }
                } else if (!strcmp(d, "entitlements")) {
                    NEED(2, "entitlements keep|strip|refresh|none");
                    OP_ONCE(OP_SEEN_ENT, "entitlements");
                    if (!strcmp(argv[1], "keep")) op->ent = DP_ENT_KEEP;
                    else if (!strcmp(argv[1], "strip")) op->ent = DP_ENT_STRIP;
                    else if (!strcmp(argv[1], "refresh")) op->ent = DP_ENT_REFRESH;
                    else if (!strcmp(argv[1], "none")) op->ent = DP_ENT_NONE;
                    else { refuse(err, errsz, path, lineno, "entitlements must be keep, strip, refresh or none"); goto fail; }
                } else if (!strcmp(d, "dyld_cache_member")) {
                    NEED(2, "dyld_cache_member yes|no");
                    OP_ONCE(OP_SEEN_CACHE, "dyld_cache_member");
                    if (!strcmp(argv[1], "yes")) op->dyld_cache_member = 1;
                    else if (!strcmp(argv[1], "no")) op->dyld_cache_member = 0;
                    else { refuse(err, errsz, path, lineno, "dyld_cache_member must be yes or no"); goto fail; }
                } else if (!strcmp(d, "ownership")) {
                    NEED(2, "ownership OWNER");
                    OP_ONCE(OP_SEEN_OWNER, "ownership");
                    if (!is_safe_token(argv[1])) { refuse(err, errsz, path, lineno, "invalid ownership token"); goto fail; }
                    if (!(op->owner = sdup(argv[1]))) { rc = 2; goto oom; }
                } else if (!strcmp(d, "payload")) {
                    dp_payload *pl;
                    uint64_t sz;
                    int pr;
                    NEED(5, "payload forward|reverse BASENAME LEN HEX64");
                    if (!strcmp(argv[1], "forward")) {
                        OP_ONCE(OP_SEEN_FWD, "payload forward");
                        pl = &op->fwd;
                    } else if (!strcmp(argv[1], "reverse")) {
                        OP_ONCE(OP_SEEN_REV, "payload reverse");
                        pl = &op->rev;
                    } else {
                        refuse(err, errsz, path, lineno, "payload direction must be forward or reverse"); goto fail;
                    }
                    if (!is_safe_basename(argv[2])) {
                        refuse(err, errsz, path, lineno, "payload name must be a safe relative basename"); goto fail;
                    }
                    pr = parse_u64(argv[3], &sz);
                    if (pr < 0) { refuse(err, errsz, path, lineno, "payload length overflow"); goto fail; }
                    if (pr == 0) { refuse(err, errsz, path, lineno, "payload length must be unsigned decimal bytes"); goto fail; }
                    if (sz == 0) { refuse(err, errsz, path, lineno, "payload length out of range"); goto fail; }
                    if (sz > DP_V2_MAX_TARGET_BYTES) { refuse(err, errsz, path, lineno, "payload length exceeds 16 MiB ceiling"); goto fail; }
                    if (!is_hex64(argv[4])) { refuse(err, errsz, path, lineno, "payload hash must be 64 lowercase hex digits"); goto fail; }
                    if (!(pl->name = sdup(argv[2]))) { rc = 2; goto oom; }
                    pl->bytes = sz;
                    memcpy(pl->sha256, argv[4], 65);
                    pl->line = lineno;
                    pl->present = 1;
                } else {
                    /* labels */
                    if (argc < 2) { refuse(err, errsz, path, lineno, "wrong field count; expected: labels LABEL..."); goto fail; }
                    OP_ONCE(OP_SEEN_LABELS, "labels");
                    op->labels = calloc((size_t)(argc - 1), sizeof *op->labels);
                    if (!op->labels) { rc = 2; goto oom; }
                    for (i = 1; i < argc; i++) {
                        if (!(op->labels[op->nlabels] = sdup(argv[i]))) { rc = 2; goto oom; }
                        op->nlabels++;
                    }
                }
            } else {
                snprintf(why, sizeof why, "unknown directive '%.40s'", d);
                refuse(err, errsz, path, lineno, why);
                goto fail;
            }
        }
    }

    if (!(seen & SEEN_FORMAT)) {
        refuse(err, errsz, path, lineno ? lineno : 1, "missing format");
        goto fail;
    }

    if (m->version == 1) {
        static const struct { int bit; const char *name; } req[] = {
            { SEEN_TARGET, "target" }, { SEEN_SOURCE, "source" },
            { SEEN_BASE, "base" }, { SEEN_RESULT, "result" }, { SEEN_SIG, "signature" }
        };
        for (i = 0; i < 5; i++)
            if (!(seen & req[i].bit)) {
                snprintf(why, sizeof why, "missing %s", req[i].name);
                refuse(err, errsz, path, lineno ? lineno : 1, why);
                goto fail;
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
    } else {
        static const struct { int bit; const char *name; } req[] = {
            { SEEN_SET, "set" }, { SEEN_SOURCE, "source" }, { SEEN_BUILD, "build" }
        };
        for (i = 0; i < 3; i++)
            if (!(seen & req[i].bit)) {
                snprintf(why, sizeof why, "missing %s", req[i].name);
                refuse(err, errsz, path, lineno ? lineno : 1, why);
                goto fail;
            }
        if (m->nops == 0) {
            refuse(err, errsz, path, lineno ? lineno : 1, "incomplete set: no target");
            goto fail;
        }
        if (finalize_op(&m->ops[m->nops - 1], op_seen, path, lineno, err, errsz)) goto fail;
        rc = check_dag(m, path, err, errsz);
        if (rc) goto fail;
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
