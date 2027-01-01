/*
 * drydock-patch -- apply and remove hash-verified patches to Apple system
 * Mach-O files from per-target v1 manifests (live or --root), or staged-only
 * v2 grouped sets (--root required).
 *
 *   drydock-patch [--root DIR] status|verify|apply|remove MANIFEST...
 *   drydock-patch [--root DIR] --provenance status MANIFEST...
 *   drydock-patch --root DIR [--payload-dir DIR] [--tx FILE]
 *                 status|verify|apply|remove V2_MANIFEST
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
                    "       drydock-patch --root DIR [--payload-dir DIR] [--tx FILE] status|verify|apply|remove V2_MANIFEST\n"
                    "       drydock-patch --version\n");
    return 2;
}

static char *dirname_dup(const char *path) {
    const char *slash = strrchr(path, '/');
    size_t len;
    char *out;
    if (!slash) {
        out = malloc(2);
        if (out) { out[0] = '.'; out[1] = '\0'; }
        return out;
    }
    len = (slash == path) ? 1 : (size_t)(slash - path);
    out = malloc(len + 1);
    if (out) { memcpy(out, path, len); out[len] = '\0'; }
    return out;
}

static char *default_tx_dup(const char *root) {
    static const char suffix[] = "/.drydock-d3-tx";
    size_t rl = strlen(root);
    char *out;
    while (rl > 0 && root[rl - 1] == '/') rl--;
    out = malloc(rl + sizeof suffix);
    if (out) { memcpy(out, root, rl); memcpy(out + rl, suffix, sizeof suffix); }
    return out;
}

#ifdef DRYDOCK_TEST_INTERRUPT
static int interrupt_second_commit(int idx, void *ctx) {
    static int calls;
    (void)idx;
    (void)ctx;
    if (++calls == 2) _Exit(86);
    return 0;
}
#endif

int main(int argc, char **argv) {
    const char *root = NULL, *payload_dir = NULL, *tx_path = NULL;
    dp_verb verb;
    dp_manifest *ms;
    dp_opts o;
    int i, n, rc = 0, a = 1, any_v2 = 0, prov = 0;

    if (argc == 2 && !strcmp(argv[1], "--version")) { printf("drydock-patch %s\n", DRYDOCK_PATCH_VERSION); return 0; }
    while (a < argc) {
        if (!strcmp(argv[a], "--root")) {
            if (a + 1 >= argc) return usage();
            root = argv[a + 1]; a += 2;
        } else if (!strcmp(argv[a], "--payload-dir")) {
            if (a + 1 >= argc) return usage();
            payload_dir = argv[a + 1]; a += 2;
        } else if (!strcmp(argv[a], "--tx")) {
            if (a + 1 >= argc) return usage();
            tx_path = argv[a + 1]; a += 2;
        } else if (!strcmp(argv[a], "--provenance")) {
            prov = 1; a++;
            break;
        } else {
            break;
        }
    }
    if (a >= argc) return usage();
    if (prov) {
        if (strcmp(argv[a], "status") != 0 || payload_dir || tx_path) return usage();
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
            any_v2 = 1;
            if (verb == DP_PROVENANCE) {
                fprintf(stderr, "drydock-patch: input %d: unsupported manifest version\n", i + 1);
                if (1 > rc) rc = 1;
            }
        }
    }
    if (!rc && any_v2) {
        char *def_pl = NULL, *def_tx = NULL;
        dp_v2_opts vo;
        size_t rl;
        if (!root || !root[0]) {
            fprintf(stderr, "drydock-patch: format drydock-patch 2 requires an explicit staged --root DIR\n");
            rc = 1;
        } else {
            rl = strlen(root);
            while (rl > 0 && root[rl - 1] == '/') rl--;
            if (rl == 0) {
                fprintf(stderr, "drydock-patch: format drydock-patch 2 refuses live '/' root\n");
                rc = 1;
            } else if (n != 1) {
                fprintf(stderr, "drydock-patch: pass one format drydock-patch 2 manifest per invocation\n");
                rc = 1;
            } else {
                memset(&vo, 0, sizeof vo);
                vo.root = root;
                vo.payload_dir = payload_dir ? payload_dir : (def_pl = dirname_dup(argv[a]));
                vo.tx_path = tx_path ? tx_path : (def_tx = default_tx_dup(root));
                vo.out = stdout;
                vo.err = stderr;
                if (!vo.payload_dir || !vo.tx_path) {
                    fprintf(stderr, "drydock-patch: out of memory\n");
                    rc = 2;
                } else {
#ifdef DRYDOCK_TEST_INTERRUPT
                    vo.before_commit = interrupt_second_commit;
#endif
                    rc = dp_run_v2(verb, &ms[0], &vo);
                }
                free(def_pl);
                free(def_tx);
            }
        }
    } else if (!rc) {
        if (payload_dir || tx_path) {
            for (i = 0; i < n; i++) dp_free(&ms[i]);
            free(ms);
            return usage();
        }
        memset(&o, 0, sizeof o);
        o.root = root; o.out = stdout; o.err = stderr;
        rc = dp_run(verb, ms, n, &o);
    }
    for (i = 0; i < n; i++) dp_free(&ms[i]);
    free(ms);
    if (fflush(stdout) != 0 && rc == 0) rc = 2;
    return rc;
}