/*
 * tests/electron_addon_driver.c -- test-only driver for en_read.
 *
 *   electron-addon-driver CONTENT_DIR FLOOR EXPORTS MAJOR THIN [INSTALL=FILE | INSTALL ...]
 *
 * Prints key=value lines for the en_addon result:
 *   kind=not-addon|napi|modules|unreadable|refused
 *   napi=N
 *   modules=N
 *   cxx=none|system|libcxx22|static|several
 *   dlopen=0|1
 *   keychain=0|1
 *   refused=SYM1,SYM2,...
 *   why=...
 */
#include "electron/addon.h"
#include "electron/content.h"
#include "electron/content_digests.h"
#include "loads.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int read_whole(const char *path, uint8_t **out, size_t *n) {
    FILE *f = fopen(path, "rb");
    long sz;
    *out = NULL;
    *n = 0;
    if (!f) return -1;
    if (fseek(f, 0, SEEK_END) != 0 || (sz = ftell(f)) < 0 || fseek(f, 0, SEEK_SET) != 0) {
        fclose(f);
        return -1;
    }
    *out = malloc(sz ? (size_t)sz : 1);
    if (!*out) { fclose(f); return -1; }
    if (sz && fread(*out, 1, (size_t)sz, f) != (size_t)sz) {
        free(*out);
        *out = NULL;
        fclose(f);
        return -1;
    }
    fclose(f);
    *n = (size_t)sz;
    return 0;
}

static const char *kind_str(en_kind k) {
    switch (k) {
    case EN_NOT_ADDON:  return "not-addon";
    case EN_NAPI:       return "napi";
    case EN_MODULES:    return "modules";
    case EN_UNREADABLE: return "unreadable";
    case EN_REFUSED:    return "refused";
    }
    return "unknown";
}

static const char *cxx_str(en_cxx c) {
    switch (c) {
    case EN_CXX_NONE:     return "none";
    case EN_CXX_SYSTEM:   return "system";
    case EN_CXX_LIBCXX22: return "libcxx22";
    case EN_CXX_STATIC:   return "static";
    case EN_CXX_SEVERAL:  return "several";
    }
    return "unknown";
}

int main(int argc, char **argv) {
    if (argc < 6) {
        fprintf(stderr, "usage: electron-addon-driver CONTENT_DIR FLOOR EXPORTS MAJOR THIN [INSTALL[=FILE]...]\n");
        return 2;
    }
    char why[512];
    ec_content *c = NULL;
    if (ec_open(argv[1], ec_digests, sizeof ec_digests / sizeof *ec_digests, &c, why, sizeof why) != 0) {
        fprintf(stderr, "ec_open: %s\n", why);
        return 1;
    }
    mld_floor *fl = NULL;
    mld_exports *ex = NULL;
    if (mld_floor_open(argv[2], &fl) != MLD_OK || mld_exports_open(argv[3], fl, &ex) != MLD_OK) {
        ec_free(c);
        mld_floor_free(fl);
        return 1;
    }
    int major = atoi(argv[4]);
    const ec_node *node = major > 0 ? ec_node_for(c, major) : NULL;

    uint8_t *thin = NULL;
    size_t thin_n = 0;
    if (read_whole(argv[5], &thin, &thin_n) != 0) {
        fprintf(stderr, "cannot read %s\n", argv[5]);
        mld_exports_free(ex); mld_floor_free(fl); ec_free(c);
        return 1;
    }

    size_t nlinked = (size_t)(argc - 6);
    en_linked *linked = calloc(nlinked ? nlinked : 1, sizeof *linked);
    uint8_t **bufs = calloc(nlinked ? nlinked : 1, sizeof *bufs);
    if (!linked || !bufs) return 1;
    for (size_t i = 0; i < nlinked; i++) {
        char *eq = strchr(argv[6 + i], '=');
        if (eq) {
            *eq = '\0';
            linked[i].install = argv[6 + i];
            if (read_whole(eq + 1, &bufs[i], &linked[i].n) != 0) {
                fprintf(stderr, "cannot read linked %s\n", eq + 1);
                return 1;
            }
            linked[i].thin = bufs[i];
        } else {
            linked[i].install = argv[6 + i];
        }
    }

    en_addon out;
    int rc = en_read(node, c, thin, thin_n, linked, nlinked, ex, &out);
    if (rc != 0) {
        fprintf(stderr, "en_read returned %d\n", rc);
        return 1;
    }
    printf("kind=%s\n", kind_str(out.kind));
    printf("napi=%d\n", out.napi);
    printf("modules=%d\n", out.modules);
    printf("cxx=%s\n", cxx_str(out.cxx));
    printf("dlopen=%d\n", out.imports_dlopen);
    printf("keychain=%d\n", out.imports_keychain);
    printf("refused=");
    for (size_t i = 0; i < out.nrefused; i++)
        printf("%s%s", i ? "," : "", out.refused[i]);
    putchar('\n');
    printf("why=%s\n", out.why ? out.why : "");

    en_free(&out);
    for (size_t i = 0; i < nlinked; i++) free(bufs[i]);
    free(bufs);
    free(linked);
    free(thin);
    mld_exports_free(ex);
    mld_floor_free(fl);
    ec_free(c);
    return 0;
}
