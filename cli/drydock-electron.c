/*
 * drydock-electron -- what an Electron app is, and what stands in the way of converting it for OS X 10.9.
 *
 *   drydock-electron analyze [--report NEW_FILE] [--] APP
 *     prints a summary, and with --report writes everything as RFC 8785 JSON to a new file. Exit 0 the app was
 *     inspected; 2 usage; 4 it couldn't be; 5 the summary or the report couldn't be written.
 */
/* platform: realpath and link under -std=c99: _XOPEN_SOURCE on glibc, _DARWIN_C_SOURCE keeps the rest visible on a Mac */
#define _XOPEN_SOURCE 700
#define _DARWIN_C_SOURCE
#include "atomic_write.h"
#include "electron/analyze.h"
#include "electron/content_digests.h"

#include <errno.h>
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
    fputs("usage: drydock-electron analyze [--report NEW_FILE] [--] APP\n", stderr);
    return 2;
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

static int analyze(const char *app, const char *report) {
    char dir[PATH_MAX], why[512];
    ec_content *content;
    ea_report r;
    ea_opts o = {app, NULL, "drydock-electron " DRYDOCK_ELECTRON_VERSION};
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
    free(json);
    ea_free(&r);
    ec_free(content);
    return rc;
}

int main(int argc, char **argv) {
    const char *report = NULL;
    int i = 2;
    if (argc < 2 || strcmp(argv[1], "analyze")) return usage();
    for (; i < argc && argv[i][0] == '-'; i++) {
        if (!strcmp(argv[i], "--")) { i++; break; }
        if (strcmp(argv[i], "--report") || report || i + 1 == argc) return usage();
        report = argv[++i];
    }
    return i + 1 == argc && *argv[i] ? analyze(argv[i], report) : usage();
}
