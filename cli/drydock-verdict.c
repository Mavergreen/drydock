/*
 * drydock-verdict -- what a file, bundle or directory holds, member by member, on the way to whether it runs on
 * OS X 10.9.
 *
 *   drydock-verdict --walk [--limits DEPTH,MEMBERS,MEMBER_BYTES,TOTAL_BYTES,RATIO] INPUT
 *     prints every member of INPUT (a directory and what it holds, a fat or thin Mach-O, a static archive, a zip or
 *     jar, an ASAR, nested in any of these), one TSV row each under the header "address kind size sha256 problem".
 *     Addresses start at INPUT's own name, wherever INPUT is and however it is named.
 *
 * Exit 0 no member has a problem; 1 some member has one; 2 usage, or malformed --limits; 4 INPUT cannot be read, the
 * output cannot be written, or out of memory.
 */
/* platform: realpath and chdir under -std=c99: _XOPEN_SOURCE on glibc, _DARWIN_C_SOURCE keeps the rest visible on a Mac */
#define _XOPEN_SOURCE 700
#define _DARWIN_C_SOURCE
#include <inttypes.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "walk.h"

static int usage(void) {
    fprintf(stderr, "usage: drydock-verdict --walk [--limits DEPTH,MEMBERS,MEMBER_BYTES,TOTAL_BYTES,RATIO] INPUT\n");
    return 2;
}

/* One decimal field of --limits, no sign, no space, at most max. */
static int limit_field(const char **s, uint64_t max, uint64_t *out) {
    const char *p = *s;
    uint64_t v = 0;
    if (*p < '0' || *p > '9') return -1;
    for (; *p >= '0' && *p <= '9'; p++) {
        unsigned d = (unsigned)(*p - '0');
        if (v > (max - d) / 10) return -1;
        v = v * 10 + d;
    }
    *s = p;
    *out = v;
    return 0;
}

static int parse_limits(const char *s, mw_limits *lim) {
    uint64_t v[5];
    const uint64_t max[5] = { UINT_MAX, UINT64_MAX, UINT64_MAX, UINT64_MAX, UINT_MAX };
    for (int i = 0; i < 5; i++) {
        if (limit_field(&s, max[i], &v[i])) return -1;
        if (*s != (i < 4 ? ',' : '\0')) return -1;
        if (i < 4) s++;
    }
    lim->max_depth = (unsigned)v[0];
    lim->max_members = v[1];
    lim->max_member_bytes = v[2];
    lim->max_total_bytes = v[3];
    lim->max_ratio = (unsigned)v[4];
    return 0;
}

/* A field with no tab or line break in it: backslash, tab, newline and carriage return as \\ \t \n \r, any other
 * control byte as \xHH. */
static void put_field(const char *s) {
    for (const unsigned char *p = (const unsigned char *)s; *p; p++) {
        switch (*p) {
        case '\\': fputs("\\\\", stdout); break;
        case '\t': fputs("\\t", stdout); break;
        case '\n': fputs("\\n", stdout); break;
        case '\r': fputs("\\r", stdout); break;
        default:
            if (*p < 0x20 || *p == 0x7f) printf("\\x%02x", *p);
            else putchar(*p);
        }
    }
}

typedef struct { int header, problems; } walk_out;

static void put_header(walk_out *o) {
    if (!o->header) fputs("address\tkind\tsize\tsha256\tproblem\n", stdout);
    o->header = 1;
}

static int put_row(const mw_member *m, void *ctx) {
    walk_out *o = ctx;
    put_header(o);
    put_field(m->address);
    printf("\t%s\t%" PRIu64 "\t", mw_kind_name(m->kind), m->size);
    if (m->data)
        for (int i = 0; i < 32; i++) printf("%02x", m->sha256[i]);
    else
        putchar('-');
    putchar('\t');
    if (m->problem) {
        put_field(m->problem);
        o->problems++;
    } else
        putchar('-');
    putchar('\n');
    return ferror(stdout) ? 1 : 0;
}

/* The directory to walk INPUT from (NULL: here) and the name to walk, which becomes the root address: INPUT's last
 * component, or for one that is "." or "..", its real directory's name. Both point into *buf. */
static int split_input(const char *input, char **buf, const char **dir, const char **name) {
    size_t n = strlen(input);
    char *s, *slash;
    while (n > 1 && input[n - 1] == '/') n--;
    if (!(s = malloc(n + 1))) return -1;
    memcpy(s, input, n);
    s[n] = '\0';
    slash = strrchr(s, '/');
    const char *last = slash ? slash + 1 : s;
    if (!strcmp(last, ".") || !strcmp(last, "..")) {
        char *real = realpath(s, NULL);
        free(s);
        if (!real) { *buf = NULL; return 1; }
        s = real;
        slash = strrchr(s, '/');
    }
    *buf = s;
    if (!slash || slash[1] == '\0') {   /* a bare name, or "/" itself */
        *dir = NULL;
        *name = s;
    } else if (slash == s) {
        *dir = "/";
        *name = slash + 1;
    } else {
        *slash = '\0';
        *dir = s;
        *name = slash + 1;
    }
    return 0;
}

static int walk(const char *input, const mw_limits *lim) {
    char *buf;
    const char *dir, *name;
    walk_out o = { 0, 0 };
    int rc = split_input(input, &buf, &dir, &name);
    if (rc < 0) { fprintf(stderr, "drydock-verdict: out of memory\n"); return 4; }
    if (rc > 0 || (dir && chdir(dir) != 0)) {
        free(buf);
        fprintf(stderr, "drydock-verdict: %s: cannot be read\n", input);
        return 4;
    }
    rc = mw_walk(name, lim, put_row, &o);
    free(buf);
    if (rc == MW_UNREADABLE) { fprintf(stderr, "drydock-verdict: %s: cannot be read\n", input); return 4; }
    if (rc == MW_NOMEM) { fprintf(stderr, "drydock-verdict: out of memory\n"); return 4; }
    if (rc == MW_OK) put_header(&o);
    if (fflush(stdout) || ferror(stdout) || rc != MW_OK) {
        fprintf(stderr, "drydock-verdict: cannot write the output\n");
        return 4;
    }
    return o.problems ? 1 : 0;
}

int main(int argc, char **argv) {
    const char *input = NULL, *limits = NULL;
    int mode_walk = 0, options = 1;
    mw_limits lim = MW_DEFAULT_LIMITS;
    for (int i = 1; i < argc; i++) {
        const char *a = argv[i];
        if (options && !strcmp(a, "--")) options = 0;
        else if (options && !strcmp(a, "--walk") && !mode_walk) mode_walk = 1;
        else if (options && !strcmp(a, "--limits") && !limits && i + 1 < argc) limits = argv[++i];
        else if (options && a[0] == '-' && a[1]) return usage();
        else if (input) return usage();
        else input = a;
    }
    if (!mode_walk || !input) return usage();
    if (limits && parse_limits(limits, &lim)) {
        fprintf(stderr, "drydock-verdict: malformed --limits: '%s' is not DEPTH,MEMBERS,MEMBER_BYTES,TOTAL_BYTES,RATIO, "
                        "five decimal numbers\n", limits);
        return 2;
    }
    return walk(input, &lim);
}
