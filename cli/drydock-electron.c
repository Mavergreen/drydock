/*
 * drydock-electron -- what an Electron app is, and what stands in the way of converting it for OS X 10.9.
 *
 *   drydock-electron analyze [--mode strict] [--oxc-gate FILE] [--report NEW_FILE] [--] APP
 *     prints a summary, and with --report writes everything as RFC 8785 JSON to a new file. Exit 0 the app was
 *     inspected; 1 strict analysis blocked; 2 usage; 4 it couldn't be; 5 inspection work failed or output couldn't be written.
 */
/* platform: realpath and link under -std=c99: _XOPEN_SOURCE on glibc, _DARWIN_C_SOURCE keeps the rest visible on a Mac */
#define _XOPEN_SOURCE 700
#define _DARWIN_C_SOURCE
#include "atomic_write.h"
#include "electron/analyze.h"
#include "electron/content_digests.h"

#include <errno.h>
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

#ifndef DRYDOCK_ELECTRON_VERSION
#define DRYDOCK_ELECTRON_VERSION "0"
#endif

static int usage(void) {
    fputs("usage: drydock-electron analyze [--mode strict] [--oxc-gate FILE] [--report NEW_FILE] [--replace PATH=FILE]... [--] APP\n", stderr);
    return 2;
}

static int bundle_path(const char *p) {
    if (!p || !*p || *p == '/') return 0;
    for (const char *s = p; *s;) {
        const char *e = strchr(s, '/');
        size_t n = e ? (size_t)(e - s) : strlen(s);
        if (!n || (n == 1 && s[0] == '.') || (n == 2 && s[0] == '.' && s[1] == '.')) return 0;
        s = e ? e + 1 : s + n;
        if (e && !*s) return 0;
    }
    return 1;
}

static int macho_file(const char *p) {
    unsigned char h[8];
    struct stat st;
    int fd = open(p, O_RDONLY | O_NONBLOCK);
    if (fd < 0) return 0;
    ssize_t got = !fstat(fd, &st) && S_ISREG(st.st_mode) ? read(fd, h, sizeof h) : -1;
    close(fd);
    if (got < 4) return 0;
    unsigned m = (unsigned)h[0] << 24 | (unsigned)h[1] << 16 | (unsigned)h[2] << 8 | h[3];
    if (m == 0xfeedface || m == 0xcefaedfe || m == 0xfeedfacf || m == 0xcffaedfe) return 1;
    if (got < 8) return 0;
    unsigned next = (unsigned)h[4] << 24 | (unsigned)h[5] << 16 | (unsigned)h[6] << 8 | h[7];
    unsigned next_le = (unsigned)h[4] | (unsigned)h[5] << 8 | (unsigned)h[6] << 16 | (unsigned)h[7] << 24;
    return m == 0xcafebabf || m == 0xbfbafeca || (m == 0xcafebabe && next < 45) ||
           (m == 0xbebafeca && next_le < 45);
}

static int replacement_order(const void *a, const void *b) {
    return strcmp(((const mw_replacement *)a)->address, ((const mw_replacement *)b)->address);
}

/* <realpath(this program)>/../../share/drydock/electron/reference. */
static int content_dir(char *out, size_t n) {
    char self[PATH_MAX], real[PATH_MAX];
#ifdef __APPLE__
    uint32_t len = sizeof self;
    if (_NSGetExecutablePath(self, &len)) return -1;
#else
    /* platform: Linux names the running binary in /proc. */
    ssize_t len = readlink("/proc/self/exe", self, sizeof self - 1);
    if (len <= 0) return -1;
    self[len] = 0;
#endif
    if (!realpath(self, real)) return -1;
    for (int up = 0; up < 2; up++) {
        char *slash = strrchr(real, '/');
        if (!slash) return -1;
        *slash = 0;
    }
    return (size_t)snprintf(out, n, "%s/share/drydock/electron/reference", real) < n ? 0 : -1;
}

static int write_report(const char *path, const uint8_t *b, size_t n) {
    struct wa_staged s;
    int rc = 0;
    if (wa_stage(path, b, n, &s)) {
        fprintf(stderr, "drydock-electron: %s: it can't be written there.\n", path);
        return 5;
    }
    if (link(s.tmp, s.target)) {
        fprintf(stderr, "drydock-electron: %s: it can't be written: %s\n", path, strerror(errno));
        rc = 5;
    }
    wa_abort(&s);
    return rc;
}

static int analyze(const char *app, const char *report, const char *gate, mw_replacement *replace, size_t nreplace, int strict) {
    char dir[PATH_MAX], why[512];
    ec_content *content;
    ea_report r;
    ea_opts o = {app, NULL, "drydock-electron " DRYDOCK_ELECTRON_VERSION, replace, nreplace, gate};
    struct stat st;
    uint8_t *json = NULL;
    size_t n = 0;
    int rc;
    if (report && !lstat(report, &st)) {
        fprintf(stderr, "drydock-electron: %s: it exists already, and --report writes a new file.\n", report);
        return 2;
    }
    if (!stat(app, &st) && !S_ISDIR(st.st_mode)) {
        fprintf(stderr, "drydock-electron: %s: it isn't an app's folder. If it is an archive or a disk image, unpack it "
                        "and give the app that is in it.\n", app);
        return 2;
    }
    if (content_dir(dir, sizeof dir)) {
        fputs("drydock-electron: it can't tell where it is, so it can't find its tables.\n", stderr);
        return 4;
    }
    if ((rc = ec_open(dir, ec_digests, sizeof ec_digests / sizeof *ec_digests, &content, why, sizeof why))) {
        if (rc < 0) fputs("drydock-electron: out of memory.\n", stderr);
        else fprintf(stderr, "drydock-electron: its tables in %s can't be used. Install Drydock again. (%s)\n", dir, why);
        return 4;
    }
    o.content = content;
    rc = ea_analyze(&o, &r);
    if (!rc && report) {
        if (ea_json(&r, &json, &n)) { fputs("drydock-electron: out of memory.\n", stderr); rc = 4; }
        else rc = write_report(report, json, n);
    }
    if (!rc) {
        ea_summary(&r, stdout);
        if (fflush(stdout) || ferror(stdout)) {
            fputs("drydock-electron: the summary can't be written.\n", stderr);
            rc = 5;
        }
    }
    if (!rc && strict && ea_strict_blocked(&r)) rc = 1;
    free(json);
    ea_free(&r);
    ec_free(content);
    return rc;
}

int main(int argc, char **argv) {
    char gate_path[PATH_MAX];
    const char *report = NULL, *gate = NULL;
    mw_replacement *replace = calloc((size_t)argc, sizeof *replace);
    size_t nreplace = 0;
    int i = 2, strict = 0;
    if (!replace) return 4;
    if (argc < 2 || strcmp(argv[1], "analyze")) { free(replace); return usage(); }
    for (; i < argc && argv[i][0] == '-'; i++) {
        if (!strcmp(argv[i], "--")) { i++; break; }
        if (!strcmp(argv[i], "--mode") && !strict && i + 1 < argc && !strcmp(argv[i + 1], "strict")) {
            strict = 1;
            i++;
            continue;
        }
        if (!strcmp(argv[i], "--oxc-gate") && !gate && i + 1 < argc) {
            struct stat st;
            if (!realpath(argv[++i], gate_path) || stat(gate_path, &st) ||
                !S_ISREG(st.st_mode) || access(gate_path, X_OK)) goto bad;
            gate = gate_path;
            continue;
        }
        if (!strcmp(argv[i], "--report") && !report && i + 1 < argc) { report = argv[++i]; continue; }
        if (!strcmp(argv[i], "--replace") && i + 1 < argc) {
            char *arg = strdup(argv[++i]), *eq = arg ? strchr(arg, '=') : NULL;
            if (!eq) { free(arg); goto bad; }
            *eq++ = 0;
            if (!bundle_path(arg) || !*eq) { free(arg); goto bad; }
            for (size_t j = 0; j < nreplace; j++)
                if (!strcmp(arg, replace[j].address)) { free(arg); goto bad; }
            char *file = strdup(eq);
            if (!file || !macho_file(file)) { free(file); free(arg); goto bad; }
            replace[nreplace].address = arg;
            replace[nreplace++].file = file;
            continue;
        }
        goto bad;
    }
    if (i + 1 == argc && *argv[i]) {
        qsort(replace, nreplace, sizeof *replace, replacement_order);
        int rc = analyze(argv[i], report, gate, replace, nreplace, strict);
        for (size_t j = 0; j < nreplace; j++) { free((char *)replace[j].address); free((char *)replace[j].file); }
        free(replace);
        return rc;
    }
bad:
    for (size_t j = 0; j < nreplace; j++) { free((char *)replace[j].address); free((char *)replace[j].file); }
    free(replace);
    return usage();
}
