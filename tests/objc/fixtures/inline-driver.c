/* Test-only harness for objc_dsym_open, objc_dwarf_inline_map and objc_inline_chain (objc-inline-map-test.sh).
 *
 *   inline-driver DSYM [ADDR...]
 *   inline-driver --sections DIR [ADDR...]
 *
 * DSYM is a .dSYM bundle or its DWARF Mach-O; DIR holds raw sections as files named info, abbrev, str,
 * str_offsets, addr, ranges and rnglists (a missing one is empty), read as one slice of arch "-".
 * With no ADDR, one line per range per slice: "ARCH LO HI CHAIN", CHAIN the range's node and its ancestors,
 * outermost first, each NAME@DIE (NAME the linkage name or "-", DIE its .debug_info offset). With ADDRs,
 * one line per slice per ADDR: "ARCH ADDR CHAIN" by objc_inline_chain, "ARCH ADDR none", or "ARCH ADDR ambiguous".
 * Exit 0, 2 usage, 4 refused (the reason on stderr). */
#include "dwarf-info.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void put_chain(const ObjcInlineMap *m, const uint32_t *c, size_t n) {
    size_t i;
    for (i = 0; i < n; i++) {
        const ObjcInlineNode *x = &m->nodes[c[i]];
        printf(" %s@0x%llx", x->linkage ? x->linkage : "-", (unsigned long long)x->die);
    }
}

static void dump(const char *arch, const ObjcInlineMap *m, int nq, char **q) {
    uint32_t c[1024];
    size_t i, n;
    int k;
    if (!nq) {
        for (i = 0; i < m->nranges; i++) {
            uint32_t x;
            n = 0;
            for (x = m->ranges[i].node; x != UINT32_MAX && n < 1024; x = m->nodes[x].parent) c[n++] = x;
            printf("%s 0x%llx 0x%llx", arch, (unsigned long long)m->ranges[i].lo, (unsigned long long)m->ranges[i].hi);
            while (n--) put_chain(m, &c[n], 1);
            putchar('\n');
        }
        return;
    }
    for (k = 0; k < nq; k++) {
        unsigned long long a = strtoull(q[k], NULL, 16);
        n = objc_inline_chain(m, a, c, 1024);
        printf("%s 0x%llx", arch, a);
        if (n == OBJC_INLINE_AMBIGUOUS) printf(" ambiguous");
        else if (!n) printf(" none");
        else put_chain(m, c, n < 1024 ? n : 1024);
        putchar('\n');
    }
}

static int slurp(const char *dir, const char *name, ObjcBytes *b) {
    char p[4096];
    FILE *f;
    long n;
    uint8_t *buf;
    b->p = NULL; b->n = 0;
    snprintf(p, sizeof p, "%s/%s", dir, name);
    if (!(f = fopen(p, "rb"))) return 0;
    if (fseek(f, 0, SEEK_END) || (n = ftell(f)) < 0 || fseek(f, 0, SEEK_SET) || !(buf = malloc(n ? (size_t)n : 1)) ||
        fread(buf, 1, (size_t)n, f) != (size_t)n) { fclose(f); return -1; }
    fclose(f);
    b->p = buf; b->n = (size_t)n;
    return 0;
}

int main(int argc, char **argv) {
    char why[1024];
    if (argc >= 3 && !strcmp(argv[1], "--sections")) {
        ObjcDwarfSections s;
        ObjcInlineMap m;
        int rc;
        if (slurp(argv[2], "info", &s.info) || slurp(argv[2], "abbrev", &s.abbrev) || slurp(argv[2], "str", &s.str) ||
            slurp(argv[2], "str_offsets", &s.str_offsets) || slurp(argv[2], "addr", &s.addr) ||
            slurp(argv[2], "ranges", &s.ranges) || slurp(argv[2], "rnglists", &s.rnglists)) {
            fprintf(stderr, "inline-driver: cannot read %s\n", argv[2]);
            return 2;
        }
        rc = objc_dwarf_inline_map(&s, &m, why, sizeof why);
        free((void *)s.info.p); free((void *)s.abbrev.p); free((void *)s.str.p); free((void *)s.str_offsets.p);
        free((void *)s.addr.p); free((void *)s.ranges.p); free((void *)s.rnglists.p);
        if (rc) { fprintf(stderr, "inline-driver: %s\n", why); return 4; }
        dump("-", &m, argc - 3, argv + 3);
        objc_inline_map_free(&m);
    } else if (argc >= 2 && argv[1][0] != '-') {
        ObjcDsym d;
        size_t i;
        if (objc_dsym_open(argv[1], &d, 0, why, sizeof why)) { fprintf(stderr, "inline-driver: %s\n", why); return 4; }
        for (i = 0; i < d.nslices; i++) dump(d.slices[i].arch, &d.slices[i].map, argc - 2, argv + 2);
        objc_dsym_free(&d);
    } else {
        fprintf(stderr, "usage: inline-driver DSYM [ADDR...] | --sections DIR [ADDR...]\n");
        return 2;
    }
    return fflush(stdout) || ferror(stdout) ? 4 : 0;
}
