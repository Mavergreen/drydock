/*
 * drydock-xcode -- reads Xcode projects.
 *
 *   drydock-xcode plist-dump FILE
 *     prints the OpenStep ASCII plist FILE (a project.pbxproj, say) one line per leaf, PATH<TAB>TYPE<TAB>VALUE,
 *     keys sorted by their bytes (see src/xcode/plist_dump.h). An XML or binary plist is refused, naming it.
 *
 * Exit status: 0 printed; 1 refused or failed, the reason on stderr; 2 usage.
 */
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "asciiplist.h"
#include "plist_dump.h"

#define PLIST_MAX ((size_t)1 << 28)

static int usage(void) {
    fprintf(stderr, "usage: drydock-xcode plist-dump FILE\n");
    return 2;
}

/* The whole file; NULL with a reason printed. */
static uint8_t *read_file(const char *path, size_t *outn) {
    FILE *f;
    uint8_t *buf = NULL, *more;
    size_t n = 0, cap = 1 << 16;
    if (!(f = fopen(path, "rb"))) {
        fprintf(stderr, "drydock-xcode: %s: cannot read: %s\n", path, strerror(errno));
        return NULL;
    }
    for (;;) {
        if (!(more = realloc(buf, cap))) { fprintf(stderr, "drydock-xcode: out of memory\n"); goto fail; }
        buf = more;
        n += fread(buf + n, 1, cap - n, f);
        if (n < cap) break;
        if (cap >= PLIST_MAX) {
            fprintf(stderr, "drydock-xcode: %s: larger than %lu bytes\n", path, (unsigned long)PLIST_MAX);
            goto fail;
        }
        cap *= 2;
    }
    if (ferror(f)) { fprintf(stderr, "drydock-xcode: %s: cannot read: %s\n", path, strerror(errno)); goto fail; }
    fclose(f);
    *outn = n;
    return buf;
fail:
    free(buf);
    fclose(f);
    return NULL;
}

static int plist_dump_file(const char *path) {
    uint8_t *buf;
    size_t n;
    BpNode *root;
    char why[512];
    int rc;
    if (!(buf = read_file(path, &n))) return 1;
    rc = ap_read(buf, n, &root, why, sizeof why);
    free(buf);
    if (rc) { fprintf(stderr, "drydock-xcode: %s: %s\n", path, why); return 1; }
    rc = plist_dump(root, stdout);
    bp_free(root);
    if (rc == -2) { fprintf(stderr, "drydock-xcode: out of memory\n"); return 1; }
    if (rc) { fprintf(stderr, "drydock-xcode: cannot write the dump\n"); return 1; }
    return 0;
}

int main(int argc, char **argv) {
    if (argc != 3 || strcmp(argv[1], "plist-dump") || (argv[2][0] == '-' && argv[2][1])) return usage();
    return plist_dump_file(argv[2]);
}
