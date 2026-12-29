/* platform: realpath under -std=c99: _XOPEN_SOURCE on glibc, _DARWIN_C_SOURCE keeps the rest visible on a Mac */
#define _XOPEN_SOURCE 700
#define _DARWIN_C_SOURCE
#include "run.h"

#include <CommonCrypto/CommonDigest.h>
#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#ifdef __APPLE__
#include <mach-o/dyld.h>
#endif

#include "recaulk.h"

#ifndef DRYDOCK_VERDICT_VERSION
#define DRYDOCK_VERDICT_VERSION "0"
#endif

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

void vd_run_free(vd_run_result *r) {
    if (!r) return;
    vd_deps_free(&r->deps);
    vd_inventory_free(&r->inv);
    vd_findings_free(r->fs);
    mld_exports_free(r->exports);
    mld_floor_free(r->floor);
    vd_recaulk_free(r->recaulk);
    free(r->tool_str);
    free(r->exe_name);
    free(r->digests);
    memset(r, 0, sizeof *r);
}

int vd_run(const char *const *inputs, int n, const mw_limits *lim, const vd_run_opts *o, vd_run_result *out) {
    vd_run_opts dflt;
    if (!o) { memset(&dflt, 0, sizeof dflt); o = &dflt; }
    if (!lim) lim = &MW_DEFAULT_LIMITS;
    const char *tool = o->tool && *o->tool ? o->tool : "drydock-verdict";
    memset(out, 0, sizeof *out);
    if (!(out->digests = calloc(1, sizeof *out->digests))) {
        fprintf(stderr, "%s: out of memory\n", tool);
        return 4;
    }

    char where[PATH_MAX], beside[PATH_MAX], refs_where[PATH_MAX], manifest[PATH_MAX], res_where[PATH_MAX];
    struct stat st;
    const char *refs = o->references;
    if (o->full) {
        if (!refs && !(refs = default_references("objc", refs_where, sizeof refs_where))) {
            fprintf(stderr, "%s: no Objective-C reference set beside this binary "
                            "(share/drydock/objc/reference); name one with --references\n", tool);
            vd_run_free(out);
            return 4;
        }
        if (stat(refs, &st) != 0 || !S_ISDIR(st.st_mode) ||
            (size_t)snprintf(manifest, sizeof manifest, "%s/manifest.json", refs) >= sizeof manifest ||
            sha256_file(manifest, out->digests->manifest) != 0) {
            fprintf(stderr, "%s: --references %s: not a reference set that can be read (its manifest.json)\n", tool, refs);
            vd_run_free(out);
            return 4;
        }
    } else if (!refs)
        refs = default_references("objc", refs_where, sizeof refs_where);   /* for nibs, when there are any */
    const char *resrefs = o->resource_references ? o->resource_references
                                                 : default_references("resources", res_where, sizeof res_where);
    if (o->executable) {
        if (mld_too_many_links(o->executable)) {
            fprintf(stderr, "%s: --executable %s: it resolves through more than 32 links, so it cannot be read\n",
                    tool, o->executable);
            vd_run_free(out);
            return 4;
        }
        if (sha256_file(o->executable, out->digests->exe) != 0) {
            fprintf(stderr, "%s: --executable %s: cannot be read\n", tool, o->executable);
            vd_run_free(out);
            return 4;
        }
        const char *base = strrchr(o->executable, '/') ? strrchr(o->executable, '/') + 1 : o->executable;
        if (!(out->exe_name = strdup(base))) {
            fprintf(stderr, "%s: out of memory\n", tool);
            vd_run_free(out);
            return 4;
        }
    }
    const char *floor_path = o->floor, *exports_path = o->exports;
    if (!floor_path && !(floor_path = mld_default_floor(where, sizeof where))) {
        fprintf(stderr, "%s: no floor table beside this binary "
                        "(share/drydock/loads/reference/floor.tsv); name one with --floor\n", tool);
        vd_run_free(out);
        return 4;
    }
    if (!exports_path) {
        const char *slash = strrchr(floor_path, '/');
        int dir = slash ? (int)(slash - floor_path) + 1 : 0;
        if ((size_t)snprintf(beside, sizeof beside, "%.*sexports.tsv.gz", dir, floor_path) >= sizeof beside) {
            fprintf(stderr, "%s: %s: the path is too long\n", tool, floor_path);
            vd_run_free(out);
            return 4;
        }
        exports_path = beside;
    }
    if (sha256_file(floor_path, out->digests->floor) != 0) {
        fprintf(stderr, "%s: --floor %s: cannot be read\n", tool, floor_path);
        vd_run_free(out);
        return 4;
    }
    if (sha256_file(exports_path, out->digests->exports) != 0) {
        fprintf(stderr, "%s: --exports %s: cannot be read\n", tool, exports_path);
        vd_run_free(out);
        return 4;
    }
    size_t tl = strlen(tool) + 1 + sizeof DRYDOCK_VERDICT_VERSION;
    if (!(out->tool_str = malloc(tl))) {
        fprintf(stderr, "%s: out of memory\n", tool);
        vd_run_free(out);
        return 4;
    }
    snprintf(out->tool_str, tl, "%s %s", tool, DRYDOCK_VERDICT_VERSION);
    if (o->recaulk && vd_recaulk_open_tool(o->recaulk, tool, &out->recaulk) != 0) { vd_run_free(out); return 4; }
    if (mld_floor_open(floor_path, &out->floor) != MLD_OK) { vd_run_free(out); return 4; }
    if (mld_exports_open(exports_path, out->floor, &out->exports) != MLD_OK) { vd_run_free(out); return 4; }

    vd_inventory_opts io = { tool, o->electron_left_out, o->also, o->also_ctx, o->replace, o->nreplace };
    out->fs = vd_findings_new();
    int rc = out->fs ? vd_inventory_build_opts(inputs, n, lim, &io, &out->inv) : MW_NOMEM;
    if (rc == MW_UNREADABLE) {
        fprintf(stderr, "%s: %s: cannot be read\n", tool, inputs[out->inv.bad_input]);
        vd_run_free(out);
        return 4;
    }
    if (rc == MW_NOMEM) {
        fprintf(stderr, "%s: out of memory\n", tool);
        vd_run_free(out);
        return 4;
    }
    if (rc != MW_OK) {
        vd_run_free(out);
        return 4;
    }

    vd_ctx c;
    memset(&c, 0, sizeof c);
    c.inv = &out->inv;
    c.fs = out->fs;
    c.floor = out->floor;
    c.ex = out->exports;
    c.full = o->full;
    c.recaulk = out->recaulk;
    c.executable = o->executable;
    c.references = refs;
    c.resource_references = resrefs;
    c.tool = tool;
    c.electron_left_out = o->electron_left_out;
    int (*const checks[])(vd_ctx *) = { vd_check_arch, vd_check_image, vd_check_loads, vd_electron_mark, vd_check_objc,
                                        vd_check_runtimes, vd_check_members, vd_check_examined, vd_check_skipped,
                                        vd_check_electron, vd_mark_lowered };
    int crc = 0;
    for (size_t k = 0; k < sizeof checks / sizeof *checks && !crc; k++) crc = checks[k](&c);
    vd_electron_free(&c);
    out->deps = c.deps;
    free(c.judged);
    free(c.promoted);
    if (!crc && vd_findings_sort(out->fs)) crc = 4;
    if (crc) {
        if (crc == 4) fprintf(stderr, "%s: out of memory\n", tool);
        vd_run_free(out);
        return 4;
    }

    out->meta.tool = out->tool_str;
    out->meta.full = o->full;
    out->meta.executable_name = out->exe_name;
    out->meta.executable_sha256 = out->exe_name ? out->digests->exe : NULL;
    out->meta.floor_sha256 = out->digests->floor;
    out->meta.exports_sha256 = out->digests->exports;
    out->meta.objc_manifest_sha256 = o->full ? out->digests->manifest : NULL;
    out->meta.recaulk_exports_sha256 = out->recaulk ? vd_recaulk_exports_sha256(out->recaulk) : NULL;
    out->meta.recaulk_dylibs = out->recaulk ? vd_recaulk_dylibs(out->recaulk) : 0;
    return 0;
}
