/*
 * drydock-patch -- apply and remove hash-verified, same-size byte patches to Apple system Mach-O files, from
 * per-target manifests.
 *
 *   drydock-patch [--root DIR] status|verify|apply|remove MANIFEST...
 *     status prints each target as base, patched or other; verify checks everything and writes nothing; apply and
 *     remove replace each target whole, after every target is checked and staged. --root DIR prefixes every
 *     target. Exit 0 done or nothing to do; 1 refused (status: a target is other); 2 usage, or an input that
 *     cannot be read.
 *
 *   drydock-patch --version
 */
/* platform: the same feature macros as the other tools, so a header's POSIX declarations stay visible under
 * -std=c99 on glibc and on a Mac */
#define _XOPEN_SOURCE 700
#define _DARWIN_C_SOURCE
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "patch_engine.h"
#include "patch_manifest.h"

#ifndef DRYDOCK_PATCH_VERSION
#define DRYDOCK_PATCH_VERSION "0"
#endif

static int usage(void) {
    fprintf(stderr, "usage: drydock-patch [--root DIR] status|verify|apply|remove MANIFEST...\n"
                    "       drydock-patch [--root DIR] --provenance status MANIFEST...\n"
                    "       drydock-patch --version\n");
    return 2;
}

int main(int argc, char **argv) {
    const char *root = NULL;
    dp_verb verb;
    dp_manifest *ms;
    dp_opts o;
    int i, n, rc = 0, a = 1;

    if (argc == 2 && !strcmp(argv[1], "--version")) { printf("drydock-patch %s\n", DRYDOCK_PATCH_VERSION); return 0; }
    if (a + 1 < argc && !strcmp(argv[a], "--root")) { root = argv[a + 1]; a += 2; }
    if (a >= argc) return usage();
    if (!strcmp(argv[a], "--provenance")) {
        if (++a >= argc || strcmp(argv[a], "status")) return usage();
        verb = DP_PROVENANCE;
        signal(SIGPIPE, SIG_IGN); /* Report a closed reader as an output failure. */
    } else if (!strcmp(argv[a], "status")) verb = DP_STATUS;
    else if (!strcmp(argv[a], "verify")) verb = DP_VERIFY;
    else if (!strcmp(argv[a], "apply")) verb = DP_APPLY;
    else if (!strcmp(argv[a], "remove")) verb = DP_REMOVE;
    else return usage();
    a++;
    n = argc - a;
    if (n < 1) return usage();

    ms = calloc((size_t)n, sizeof *ms);
    if (!ms) { fprintf(stderr, "drydock-patch: out of memory\n"); return 2; }
    /* Every manifest is loaded before any target is read, so a bad manifest changes and reads nothing. */
    for (i = 0; i < n; i++) {
        char err[1200];
        int r = dp_load(argv[a + i], &ms[i], err, sizeof err);
        if (r) {
            if (verb == DP_PROVENANCE)
                fprintf(stderr, "drydock-patch: input %d: %s\n", i + 1,
                        r == 1 ? "invalid manifest" : "cannot load manifest");
            else
                fprintf(stderr, "drydock-patch: %s\n", err);
            if (r > rc) rc = r;
        } else if (ms[i].version == 2) {
            if (verb == DP_PROVENANCE)
                fprintf(stderr, "drydock-patch: input %d: unsupported manifest version\n", i + 1);
            else
                fprintf(stderr, "drydock-patch: %s: format drydock-patch 2 is not yet supported by this CLI\n",
                        argv[a + i]);
            if (1 > rc) rc = 1;
        }
    }
    if (!rc) {
        memset(&o, 0, sizeof o);
        o.root = root; o.out = stdout; o.err = stderr;
        rc = dp_run(verb, ms, n, &o);
    }
    for (i = 0; i < n; i++) dp_free(&ms[i]);
    free(ms);
    if (fflush(stdout) != 0 && rc == 0) rc = 2;
    return rc;
}
