/*
 * drydock-verdict -- whether a file, bundle or directory runs on OS X 10.9, or everything that stands in the way.
 *
 *   drydock-verdict [--depth light|full] [--recaulk DIR] [--executable FILE] [--report NEW_FILE] [--floor FLOOR]
 *                   [--exports TABLE] [--references DIR] [--resource-references DIR] [--limits L] [--] INPUT...
 *     prints a summary, a line per INPUT and a line per finding, and with --report writes the findings as RFC 8785
 *     JSON to a new file. Exit 0 ready to try; 1 blockers; 2 usage; 4 a required input cannot be measured.
 *
 *   drydock-verdict --walk [--limits DEPTH,MEMBERS,MEMBER_BYTES,TOTAL_BYTES,RATIO] [--] INPUT
 *     prints every member of INPUT, one TSV row each under the header "address kind size sha256 problem".
 *     Exit 0 no member has a problem; 1 some member has one; 2 usage, or malformed --limits; 4 INPUT cannot be
 *     read, the output cannot be written, or out of memory.
 */
/* platform: realpath, chdir and link under -std=c99: _XOPEN_SOURCE on glibc, _DARWIN_C_SOURCE keeps the rest
 * visible on a Mac */
#define _XOPEN_SOURCE 700
#define _DARWIN_C_SOURCE
#include <CommonCrypto/CommonDigest.h>
#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#ifdef __APPLE__
#include <mach-o/dyld.h>
#endif

#include "atomic_write.h"
#include "loads.h"
#include "verdict/checks.h"
#include "verdict/inventory.h"
#include "verdict/recaulk.h"
#include "verdict/report.h"
#include "walk.h"

#ifndef DRYDOCK_VERDICT_VERSION
#define DRYDOCK_VERDICT_VERSION "0"
#endif

static int usage(void) {
    fprintf(stderr, "usage: drydock-verdict [--depth light|full] [--recaulk DIR] [--executable FILE] [--report NEW_FILE]\n"
                    "                       [--floor FLOOR] [--exports TABLE] [--references DIR] [--resource-references DIR]\n"
                    "                       [--limits L] [--] INPUT...\n"
                    "       drydock-verdict --walk [--limits DEPTH,MEMBERS,MEMBER_BYTES,TOTAL_BYTES,RATIO] [--] INPUT\n");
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

static int walk(const char *input, const mw_limits *lim) {
    char *buf;
    const char *dir, *name;
    walk_out o = { 0, 0 };
    int rc = vd_split_input(input, &buf, &dir, &name);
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

/* 1 when INPUT names the filesystem root. */
static int names_root(const char *input) {
    char *buf;
    const char *dir, *name;
    if (vd_split_input(input, &buf, &dir, &name) != 0) return 0;
    int root = !strcmp(name, "/");
    free(buf);
    return root;
}

/* 1 when INPUT is a file whose content is a gzip stream or a ustar archive. */
static int is_tarball(const char *input) {
    unsigned char b[512];
    struct stat st;
    int fd = open(input, O_RDONLY | O_NONBLOCK);
    if (fd < 0) return 0;
    ssize_t n = fstat(fd, &st) == 0 && S_ISREG(st.st_mode) ? read(fd, b, sizeof b) : 0;
    close(fd);
    return (n >= 2 && b[0] == 0x1f && b[1] == 0x8b) || (n >= 262 && !memcmp(b + 257, "ustar", 5));
}

/* The SHA-256 of a regular file's bytes. 0, or -1 when it cannot be read. */
static int sha256_file(const char *path, unsigned char out[32]) {
    int fd = open(path, O_RDONLY | O_NONBLOCK);
    struct stat st;
    if (fd < 0) return -1;
    if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode)) { close(fd); return -1; }
    CC_SHA256_CTX c;
    CC_SHA256_Init(&c);
    unsigned char b[65536];
    ssize_t r;
    while ((r = read(fd, b, sizeof b)) > 0) CC_SHA256_Update(&c, b, (CC_LONG)r);
    close(fd);
    if (r < 0) return -1;
    CC_SHA256_Final(out, &c);
    return 0;
}

/* A reference set beside the real binary, <realpath(binary)>/../../share/drydock/SUB/reference as drydock-objc and
 * drydock-resources find theirs, or NULL when that is not a directory. */
static const char *default_references(const char *sub, char *out, size_t outlen) {
    char self[PATH_MAX], real[PATH_MAX];
    struct stat st;
    int found;
#ifdef __APPLE__
    uint32_t len = sizeof self;
    found = _NSGetExecutablePath(self, &len) == 0;
#else
    /* platform: Linux names the running binary in /proc. */
    ssize_t len = readlink("/proc/self/exe", self, sizeof self - 1);
    if ((found = len > 0)) self[len] = 0;
#endif
    if (!found || !realpath(self, real)) return NULL;
    for (int up = 0; up < 2; up++) {
        char *slash = strrchr(real, '/');
        if (!slash) return NULL;
        *slash = '\0';
    }
    if ((size_t)snprintf(out, outlen, "%s/share/drydock/%s/reference", real, sub) >= outlen) return NULL;
    return stat(out, &st) == 0 && S_ISDIR(st.st_mode) ? out : NULL;
}

/* Writes BUF as REPORT, a new file: never over one that exists, and never half-written. 0, or -1 said on stderr. */
static int write_report(const char *report, const uint8_t *buf, size_t n) {
    struct wa_staged s;
    if (wa_stage(report, buf, n, &s) != 0) return -1;
    if (link(s.tmp, s.target) != 0) {
        fprintf(stderr, "drydock-verdict: %s: cannot be written: %s\n", report, strerror(errno));
        wa_abort(&s);
        return -1;
    }
    wa_abort(&s);
    return 0;
}

typedef struct {
    const char *depth, *recaulk, *executable, *report, *floor, *exports, *references, *resource_references;
} verdict_opts;

static int verdict(const char *const *inputs, int ninputs, const verdict_opts *o, const mw_limits *lim) {
    char where[PATH_MAX], beside[PATH_MAX];
    struct stat st;
    for (int i = 0; i < ninputs; i++)
        if (is_tarball(inputs[i])) {
            fprintf(stderr, "drydock-verdict does not read tarballs: unpack it and name the directory\n");
            return 2;
        }
    if (o->report && lstat(o->report, &st) == 0) {
        fprintf(stderr, "drydock-verdict: %s exists: --report writes a new file\n", o->report);
        return 2;
    }
    if (o->recaulk) {
        if (stat(o->recaulk, &st) != 0) { fprintf(stderr, "drydock-verdict: --recaulk %s: cannot be read\n", o->recaulk); return 4; }
        if (!S_ISDIR(st.st_mode)) {
            fprintf(stderr, "drydock-verdict: --recaulk names a directory: unpack a standalone archive first\n");
            return 2;
        }
    }
    int full = !strcmp(o->depth, "full");
    char refs_where[PATH_MAX], manifest[PATH_MAX], res_where[PATH_MAX];
    unsigned char manifest_sha[32];
    const char *refs = o->references;
    if (full) {
        if (!refs && !(refs = default_references("objc", refs_where, sizeof refs_where))) {
            fprintf(stderr, "drydock-verdict: no Objective-C reference set beside this binary "
                            "(share/drydock/objc/reference); name one with --references\n");
            return 4;
        }
        if (stat(refs, &st) != 0 || !S_ISDIR(st.st_mode) ||
            (size_t)snprintf(manifest, sizeof manifest, "%s/manifest.json", refs) >= sizeof manifest ||
            sha256_file(manifest, manifest_sha) != 0) {
            fprintf(stderr, "drydock-verdict: --references %s: not a reference set that can be read (its manifest.json)\n", refs);
            return 4;
        }
    } else if (!refs)
        refs = default_references("objc", refs_where, sizeof refs_where);   /* for nibs, when there are any */
    const char *resrefs = o->resource_references ? o->resource_references
                                                 : default_references("resources", res_where, sizeof res_where);
    unsigned char exe_sha[32], floor_sha[32], exports_sha[32];
    const char *exe_name = NULL;
    if (o->executable) {
        if (mld_too_many_links(o->executable)) {
            fprintf(stderr, "drydock-verdict: --executable %s: it resolves through more than 32 links, so it cannot be read\n",
                    o->executable);
            return 4;
        }
        if (sha256_file(o->executable, exe_sha) != 0) {
            fprintf(stderr, "drydock-verdict: --executable %s: cannot be read\n", o->executable);
            return 4;
        }
        exe_name = strrchr(o->executable, '/') ? strrchr(o->executable, '/') + 1 : o->executable;
    }
    const char *floor_path = o->floor, *exports_path = o->exports;
    if (!floor_path && !(floor_path = mld_default_floor(where, sizeof where))) {
        fprintf(stderr, "drydock-verdict: no floor table beside this binary "
                        "(share/drydock/loads/reference/floor.tsv); name one with --floor\n");
        return 4;
    }
    if (!exports_path) {
        const char *slash = strrchr(floor_path, '/');
        int dir = slash ? (int)(slash - floor_path) + 1 : 0;
        if ((size_t)snprintf(beside, sizeof beside, "%.*sexports.tsv.gz", dir, floor_path) >= sizeof beside) {
            fprintf(stderr, "drydock-verdict: %s: the path is too long\n", floor_path);
            return 4;
        }
        exports_path = beside;
    }
    if (sha256_file(floor_path, floor_sha) != 0) { fprintf(stderr, "drydock-verdict: --floor %s: cannot be read\n", floor_path); return 4; }
    if (sha256_file(exports_path, exports_sha) != 0) {
        fprintf(stderr, "drydock-verdict: --exports %s: cannot be read\n", exports_path);
        return 4;
    }
    mld_floor *floor = NULL;
    mld_exports *ex = NULL;
    vd_recaulk *rk = NULL;
    if (o->recaulk && vd_recaulk_open(o->recaulk, &rk) != 0) return 4;
    if (mld_floor_open(floor_path, &floor) != MLD_OK) { vd_recaulk_free(rk); return 4; }
    if (mld_exports_open(exports_path, floor, &ex) != MLD_OK) { mld_floor_free(floor); vd_recaulk_free(rk); return 4; }

    vd_inventory inv;
    vd_findings *fs = vd_findings_new();
    int rc = fs ? vd_inventory_build(inputs, ninputs, lim, &inv) : MW_NOMEM;
    int exit_rc = 4;
    if (rc == MW_UNREADABLE) fprintf(stderr, "drydock-verdict: %s: cannot be read\n", inputs[inv.bad_input]);
    else if (rc == MW_NOMEM) fprintf(stderr, "drydock-verdict: out of memory\n");
    else if (rc == MW_OK) {
        vd_ctx c = { &inv, fs, floor, ex, full, rk, o->executable, refs, resrefs, NULL, { NULL, 0, 0 }, NULL };
        int (*const checks[])(vd_ctx *) = { vd_check_arch, vd_check_image, vd_check_loads, vd_check_objc,
                                            vd_check_runtimes, vd_check_members, vd_check_examined, vd_check_skipped,
                                            vd_check_electron, vd_mark_lowered };
        int crc = 0;
        for (size_t k = 0; k < sizeof checks / sizeof *checks && !crc; k++) crc = checks[k](&c);
        vd_deps_free(&c.deps);
        free(c.judged);
        free(c.promoted);
        if (!crc && vd_findings_sort(fs)) crc = 4;
        if (crc == 4) fprintf(stderr, "drydock-verdict: out of memory\n");
        else if (crc) ;   /* said */
        else {
            vd_report_meta meta = { "drydock-verdict " DRYDOCK_VERDICT_VERSION, c.full, exe_name, exe_sha, floor_sha,
                                    exports_sha, full ? manifest_sha : NULL, rk ? vd_recaulk_exports_sha256(rk) : NULL,
                                    rk ? vd_recaulk_dylibs(rk) : 0 };
            uint8_t *json = NULL;
            size_t n = 0;
            if (o->report && vd_report_json(&inv, fs, &meta, &json, &n) != 0)
                fprintf(stderr, "drydock-verdict: out of memory\n");
            else if (o->report && write_report(o->report, json, n) != 0)
                ;
            else if (vd_summary(stdout, &inv, fs) != 0 || fflush(stdout) != 0)
                fprintf(stderr, "drydock-verdict: cannot write the output\n");
            else
                exit_rc = vd_count(fs, VD_BLOCKER) ? 1 : 0;
            free(json);
        }
    }
    if (fs) vd_inventory_free(&inv);
    vd_findings_free(fs);
    mld_exports_free(ex);
    mld_floor_free(floor);
    vd_recaulk_free(rk);
    return exit_rc;
}

static int run(int argc, char **argv, const char **inputs) {
    const char *limits = NULL;
    int ninputs = 0, mode_walk = 0, options = 1;
    verdict_opts o = { NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL };
    mw_limits lim = MW_DEFAULT_LIMITS;
    struct { const char *flag; const char **slot; } valued[] = {
        { "--limits", &limits }, { "--depth", &o.depth }, { "--recaulk", &o.recaulk }, { "--executable", &o.executable },
        { "--report", &o.report }, { "--floor", &o.floor }, { "--exports", &o.exports }, { "--references", &o.references },
        { "--resource-references", &o.resource_references },
    };
    for (int i = 1; i < argc; i++) {
        const char *a = argv[i];
        if (options && !strcmp(a, "--")) { options = 0; continue; }
        if (options && !strcmp(a, "--walk") && !mode_walk) { mode_walk = 1; continue; }
        if (options && a[0] == '-' && a[1]) {
            size_t k = 0;
            while (k < sizeof valued / sizeof *valued && strcmp(a, valued[k].flag)) k++;
            if (k == sizeof valued / sizeof *valued || *valued[k].slot || i + 1 >= argc) return usage();
            *valued[k].slot = argv[++i];
            continue;
        }
        inputs[ninputs++] = a;
    }
    if (!ninputs) return usage();
    if (mode_walk && (ninputs > 1 || o.depth || o.recaulk || o.executable || o.report || o.floor || o.exports || o.references ||
                      o.resource_references))
        return usage();
    if (!o.depth) o.depth = "light";
    if (strcmp(o.depth, "light") && strcmp(o.depth, "full")) return usage();
    if (limits && parse_limits(limits, &lim)) {
        fprintf(stderr, "drydock-verdict: malformed --limits: '%s' is not DEPTH,MEMBERS,MEMBER_BYTES,TOTAL_BYTES,RATIO, "
                        "five decimal numbers\n", limits);
        return 2;
    }
    for (int i = 0; i < ninputs; i++)
        if (names_root(inputs[i])) {
            fprintf(stderr, "drydock-verdict: %s names the filesystem root; name what to judge inside it\n", inputs[i]);
            return 2;
        }
    return mode_walk ? walk(inputs[0], &lim) : verdict(inputs, ninputs, &o, &lim);
}

int main(int argc, char **argv) {
    const char **inputs = calloc((size_t)argc, sizeof *inputs);
    if (!inputs) { fprintf(stderr, "drydock-verdict: out of memory\n"); return 4; }
    int rc = run(argc, argv, inputs);
    free(inputs);
    return rc;
}
