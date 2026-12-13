#include "xcconfig.h"

#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include "asciiplist.h"

#define XC_MAX_DEPTH 32
#define XC_MAX_FILE ((size_t)1 << 24)
#define XC_MAX_ASSIGNS ((size_t)1 << 20)
#define XC_MAX_LINES ((size_t)1 << 22)
#define XC_MAX_TOTAL ((size_t)1 << 26)

typedef struct {
    XcAssign *v;
    size_t n, cap, lines, read_bytes, kept_bytes;
    const char *root;
    size_t rootlen;
    char stack[XC_MAX_DEPTH][PATH_MAX];
    char *why;
    size_t whysz;
} Ctx;

static int is_ws(char c) { return c == ' ' || c == '\t' || c == '\r'; }
static int is_name(char c) { return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_'; }

static const char *rel_of(const Ctx *c, const char *real) {
    const char *r = real + c->rootlen;
    return *r == '/' ? r + 1 : r;
}

static int inside(const Ctx *c, const char *real) {
    if (strncmp(real, c->root, c->rootlen)) return 0;
    return real[c->rootlen] == '/' || real[c->rootlen] == 0 || (c->rootlen == 1 && c->root[0] == '/');
}

static int fail(Ctx *c, const char *real, unsigned line, const char *fmt, const char *arg) {
    int k = snprintf(c->why, c->whysz, "%s:%u: ", rel_of(c, real), line);
    if (k > 0 && (size_t)k < c->whysz) snprintf(c->why + k, c->whysz - (size_t)k, fmt, arg);
    return -1;
}

static char *dup_n(const char *s, size_t n) {
    char *d = malloc(n + 1);
    if (!d) return NULL;
    memcpy(d, s, n);
    d[n] = 0;
    return d;
}

static int add(Ctx *c, const char *real, unsigned line, const char *name, size_t nlen, const char *cond, size_t clen,
               const char *val, size_t vlen) {
    XcAssign *a;
    char *nm, *cd, *vl, *fl;
    if (c->kept_bytes + nlen + clen + vlen > XC_MAX_TOTAL) return fail(c, real, line, "more than 64 MiB of settings kept%s", "");
    c->kept_bytes += nlen + clen + vlen;
    if (c->n >= XC_MAX_ASSIGNS) return fail(c, real, line, "more than 1048576 assignments%s", "");
    if (c->n == c->cap) {
        size_t nc = c->cap ? c->cap * 2 : 64;
        XcAssign *nv = realloc(c->v, nc * sizeof *nv);
        if (!nv) return fail(c, real, line, "out of memory%s", "");
        c->v = nv;
        c->cap = nc;
    }
    nm = dup_n(name, nlen);
    cd = dup_n(cond, clen);
    vl = dup_n(val, vlen);
    fl = dup_n(rel_of(c, real), strlen(rel_of(c, real)));
    if (!nm || !cd || !vl || !fl) {
        free(nm); free(cd); free(vl); free(fl);
        return fail(c, real, line, "out of memory%s", "");
    }
    a = &c->v[c->n++];
    a->name = nm; a->cond = cd; a->value = vl; a->file = fl; a->line = line;
    return 0;
}

static int read_whole(Ctx *c, const char *real, char **out, size_t *len) {
    struct stat st;
    FILE *f;
    char *buf;
    size_t n;
    if (stat(real, &st)) return -1;
    if (!S_ISREG(st.st_mode)) return -2;
    if ((unsigned long long)st.st_size > XC_MAX_FILE) return -3;
    if ((unsigned long long)st.st_size + c->read_bytes > XC_MAX_TOTAL) return -5;
    c->read_bytes += (size_t)st.st_size;
    if (!(f = fopen(real, "rb"))) return -1;
    if (!(buf = malloc((size_t)st.st_size + 2))) { fclose(f); return -4; }
    n = fread(buf, 1, (size_t)st.st_size + 1, f);
    if (ferror(f) || n > (size_t)st.st_size) { fclose(f); free(buf); return -1; }
    fclose(f);
    buf[n] = 0;
    *out = buf;
    *len = n;
    return 0;
}

static int read_file(Ctx *c, const char *real, int depth);

/* `#include "F"` or `#include? "F"` at p (just past "#include"). */
static int do_include(Ctx *c, const char *real, unsigned line, char *p, int depth) {
    int optional = 0, i;
    char *q, *end, path[PATH_MAX], target[PATH_MAX];
    if (*p == '?') { optional = 1; p++; }
    if (!is_ws(*p) && *p != '"') return fail(c, real, line, "not an include, an assignment or a comment%s", "");
    while (is_ws(*p)) p++;
    if (*p != '"') return fail(c, real, line, "an include names its file in double quotes%s", "");
    q = p + 1;
    if (!(end = strchr(q, '"')) || end == q) return fail(c, real, line, "an include names its file in double quotes%s", "");
    *end++ = 0;
    while (is_ws(*end)) end++;
    if (*end && strncmp(end, "//", 2)) return fail(c, real, line, "unexpected text after the include%s", "");
    if (q[0] == '/') {
        if (strlen(q) >= sizeof path) return fail(c, real, line, "include path too long%s", "");
        strcpy(path, q);
    } else {
        const char *slash = strrchr(real, '/');
        size_t dlen = (size_t)(slash - real);
        if (dlen + 1 + strlen(q) >= sizeof path) return fail(c, real, line, "include path too long%s", "");
        memcpy(path, real, dlen);
        path[dlen] = '/';
        strcpy(path + dlen + 1, q);
    }
    {
        char *slash = strrchr(path, '/'), rdir[PATH_MAX];
        *slash = 0;
        if (!realpath(slash == path ? "/" : path, rdir)) {
            *slash = '/';
            if (optional && (errno == ENOENT || errno == ENOTDIR)) return 0;
            {
                char msg[PATH_MAX + 64];
                snprintf(msg, sizeof msg, "cannot read include \"%s\": %s", q, strerror(errno));
                return fail(c, real, line, "%s", msg);
            }
        }
        *slash = '/';
        if (!inside(c, rdir)) {
            char msg[PATH_MAX + 64];
            snprintf(msg, sizeof msg, "include \"%s\" leaves the project", q);
            return fail(c, real, line, "%s", msg);
        }
    }
    if (!realpath(path, target)) {
        if (optional && (errno == ENOENT || errno == ENOTDIR)) return 0;
        {
            char msg[PATH_MAX + 64];
            snprintf(msg, sizeof msg, "cannot read include \"%s\": %s", q, strerror(errno));
            return fail(c, real, line, "%s", msg);
        }
    }
    if (!inside(c, target)) {
        char msg[PATH_MAX + 64];
        snprintf(msg, sizeof msg, "include \"%s\" leaves the project", q);
        return fail(c, real, line, "%s", msg);
    }
    if (depth >= XC_MAX_DEPTH) return fail(c, real, line, "includes nest deeper than 32%s", "");
    for (i = 0; i < depth; i++)
        if (!strcmp(c->stack[i], target)) return fail(c, real, line, "include cycle%s", "");
    return read_file(c, target, depth + 1) ? -1 : 0;
}

/* NAME[cond]* = value at p. */
static int do_assign(Ctx *c, const char *real, unsigned line, char *p) {
    char *name = p, *cond, *val, *e;
    size_t nlen, clen;
    int inq = 0;
    while (is_name(*p)) p++;
    nlen = (size_t)(p - name);
    if (!nlen) return fail(c, real, line, "not an include, an assignment or a comment%s", "");
    if (name[0] >= '0' && name[0] <= '9') return fail(c, real, line, "a setting's name does not begin with a digit%s", "");
    cond = p;
    while (*p == '[') {
        char *close = strchr(p, ']'), *eq;
        if (!close) return fail(c, real, line, "unterminated condition%s", "");
        *close = 0;
        eq = strchr(p + 1, '=');
        if (!eq || eq == p + 1 || eq[1] == 0 || strchr(p + 1, '[')) {
            *close = ']';
            return fail(c, real, line, "a condition is [key=value]%s", "");
        }
        *close = ']';
        p = close + 1;
    }
    clen = (size_t)(p - cond);
    while (is_ws(*p)) p++;
    if (*p != '=') return fail(c, real, line, "expected = after the setting's name%s", "");
    p++;
    while (is_ws(*p)) p++;
    val = p;
    for (e = p; *e && !(e[0] == '/' && e[1] == '/'); e++)
        if (*e == '"') inq = !inq;
    if (*e && (inq || memchr(val, '"', (size_t)(e - val))))
        return fail(c, real, line, "a double quote before a // (whether it hides the // is not pinned)%s", "");
    {
        int open = 0;
        for (e = p; *e && !(e[0] == '/' && e[1] == '/'); e++) {
            if (*e == '"') open = !open;
            else if (*e == '\\' && open) return fail(c, real, line, "a backslash escape in double quotes (not pinned)%s", "");
        }
    }
    if (inq) return fail(c, real, line, "unterminated double quote%s", "");
    *e = 0;
    while (e > val && is_ws(e[-1])) *--e = 0;
    if (e > val && e[-1] == ';') {
        *--e = 0;
        while (e > val && is_ws(e[-1])) *--e = 0;
    }
    if (e > val && e[-1] == '\\') return fail(c, real, line, "a value ending in a backslash (a line continuation)%s", "");
    return add(c, real, line, name, nlen, cond, clen, val, (size_t)(e - val));
}

static int read_file(Ctx *c, const char *real, int depth) {
    char *buf, *p, *nl;
    size_t len;
    unsigned line = 0;
    int rc = 0;
    if (strlen(real) >= PATH_MAX) return fail(c, real, 1, "path too long%s", "");
    strcpy(c->stack[depth - 1], real);
    switch (read_whole(c, real, &buf, &len)) {
    case 0: break;
    case -1: { char msg[256]; snprintf(msg, sizeof msg, "cannot read: %s", strerror(errno)); return fail(c, real, 1, "%s", msg); }
    case -2: return fail(c, real, 1, "not a regular file%s", "");
    case -3: return fail(c, real, 1, "larger than 16 MiB%s", "");
    case -5: return fail(c, real, 1, "more than 64 MiB read in all%s", "");
    default: return fail(c, real, 1, "out of memory%s", "");
    }
    if (memchr(buf, 0, len)) { free(buf); return fail(c, real, 1, "a NUL byte%s", ""); }
    {
        size_t bad = ap_utf8_bad((const uint8_t *)buf, len), k;
        if (bad < len) {
            for (k = 0; k < bad; k++)
                if (buf[k] == '\n') line++;
            free(buf);
            return fail(c, real, line + 1, "not UTF-8%s", "");
        }
    }
    for (p = buf; *p && !rc; p = nl ? nl + 1 : p + strlen(p)) {
        char *s;
        line++;
        if (++c->lines > XC_MAX_LINES) { rc = fail(c, real, line, "more than 4194304 lines read in all%s", ""); break; }
        nl = strchr(p, '\n');
        if (nl) *nl = 0;
        s = p;
        while (is_ws(*s)) s++;
        if (!*s || (s[0] == '/' && s[1] == '/')) continue;
        if (!strncmp(s, "#include", 8)) rc = do_include(c, real, line, s + 8, depth);
        else rc = do_assign(c, real, line, s);
    }
    free(buf);
    return rc;
}

int xc_read(const char *path, const char *root_real, XcAssign **out, size_t *n, char *why, size_t whysz) {
    Ctx *c = calloc(1, sizeof *c);
    char real[PATH_MAX], *root;
    int rc;
    if (!c) { snprintf(why, whysz, "out of memory"); return -1; }
    c->why = why;
    c->whysz = whysz;
    if (!(root = malloc(strlen(root_real) + 1))) { free(c); snprintf(why, whysz, "out of memory"); return -1; }
    strcpy(root, root_real);
    c->rootlen = strlen(root);
    while (c->rootlen > 1 && root[c->rootlen - 1] == '/') root[--c->rootlen] = 0;
    c->root = root;
    if (!realpath(path, real)) {
        snprintf(why, whysz, "%s: cannot read: %s", path, strerror(errno));
        rc = -1;
    } else if (!inside(c, real)) {
        snprintf(why, whysz, "%s: not inside the project", path);
        rc = -1;
    } else rc = read_file(c, real, 1);
    if (rc) {
        xc_free(c->v, c->n);
        *out = NULL;
        *n = 0;
    } else {
        *out = c->v ? c->v : malloc(1);
        *n = c->n;
        if (!*out) { rc = -1; snprintf(why, whysz, "out of memory"); }
    }
    free(root);
    free(c);
    return rc;
}

void xc_free(XcAssign *v, size_t n) {
    size_t i;
    for (i = 0; i < n; i++) {
        free((char *)v[i].name);
        free((char *)v[i].cond);
        free((char *)v[i].value);
        free((char *)v[i].file);
    }
    free(v);
}
