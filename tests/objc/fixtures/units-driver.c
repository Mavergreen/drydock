/* Test-only harness for a .dSYM's compile units, their line rows and objc_dsym_line (objc-own-source-test.sh).
 *
 *   units-driver DSYM [ADDR...]
 *   units-driver --sections DIR [ADDR...]
 *   units-driver --bound RECEIPT DSYM
 *   units-driver --bound RECEIPT --sections DIR      (an x86_64 slice)
 *
 * DIR holds raw sections as files named info, abbrev, str, str_offsets, addr, ranges, rnglists, line and line_str (a
 * missing one is empty), read as one slice of arch "-". With no ADDR, tab-separated lines: "unit ARCH INDEX NAME
 * VERSION NFILES MD5 LANGUAGE FLAGS LO HI" (what is absent is "-"), after it "row ARCH INDEX ADDR LINE COL [end]" for each
 * row, and after a slice's units "function ARCH ADDR" for each function and "locals ARCH HAS_LOCALS". With ADDRs, one line per slice per ADDR:
 * "line ARCH ADDR INDEX LINE COL", or "none" or "ambiguous" after ADDR. With --bound, "bound ARCH NAME LABEL" for
 * each unit, LABEL the receipt unit that objc_own_unit gives, or "-", as if the artifact had every slice of the .dSYM.
 * Exit 0, 2 usage, 4 refused (stderr says why). */
#include "own-source.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void dump(const ObjcDsymSlice *s, const char *arch, int nq, char **q) {
    size_t i, k;
    int j;
    for (j = 0; j < nq; j++) {
        unsigned long long va = strtoull(q[j], NULL, 16);
        const ObjcDsymUnit *u;
        const ObjcDwarfRow *w;
        int rc = objc_dsym_line(s, va, &u, &w);
        printf("line\t%s\t0x%llx\t", arch, va);
        if (rc == 1) printf("%zu\t%u\t%u\n", (size_t)(u - s->units), w->line, w->col);
        else puts(rc ? "ambiguous" : "none");
    }
    if (nq) return;
    for (i = 0; i < s->nunits; i++) {
        const ObjcDsymUnit *u = &s->units[i];
        printf("unit\t%s\t%zu\t%s\t%u\t%zu\t", arch, i, u->name ? u->name : "-", u->line_version, u->nfiles);
        for (k = 0; u->has_md5 && k < 16; k++) printf("%02x", u->md5[k]);
        printf("%s\t0x%x\t%s\t0x%llx\t0x%llx\n", u->has_md5 ? "" : "-", u->language, u->flags ? u->flags : "-",
               (unsigned long long)u->lo, (unsigned long long)u->hi);
        for (k = 0; k < u->nrows; k++)
            printf("row\t%s\t%zu\t0x%llx\t%u\t%u%s\n", arch, i, (unsigned long long)u->rows[k].addr, u->rows[k].line,
                   u->rows[k].col, u->rows[k].end ? "\tend" : "");
    }
    for (i = 0; i < s->nfunctions; i++) printf("function\t%s\t0x%llx\n", arch, (unsigned long long)s->functions[i]);
    printf("locals\t%s\t%d\n", arch, s->has_locals);
}

static int slurp(const char *dir, const char *name, ObjcBytes *b) {
    char p[4096];
    FILE *f;
    long n;
    uint8_t *buf;
    snprintf(p, sizeof p, "%s/%s", dir, name);
    if (!(f = fopen(p, "rb"))) return 0;
    if (fseek(f, 0, SEEK_END) || (n = ftell(f)) < 0 || fseek(f, 0, SEEK_SET) || !(buf = malloc(n ? (size_t)n : 1)) ||
        fread(buf, 1, (size_t)n, f) != (size_t)n) { fclose(f); return -1; }
    fclose(f);
    b->p = buf; b->n = (size_t)n;
    return 0;
}

/* Takes D over. */
static int bound(const char *receipt, const ObjcDsym *d) {
    ObjcAnalysis *a = objc_analysis_create();
    size_t i, j;
    int rc;
    if (!a || !(a->dsym = malloc(sizeof *d)) || !(a->slice_uuids = calloc(d->nslices + 1, sizeof *a->slice_uuids))) return 4;
    *a->dsym = *d;
    for (i = 0; i < d->nslices; i++) snprintf(a->slice_uuids[a->n_slice_uuids++].arch, sizeof a->slice_uuids->arch, "%s", d->slices[i].arch);
    if ((rc = objc_load_own_receipt(a, receipt)) || (rc = objc_bind_own_source(a)))
        for (i = 0; i < a->n_errors && i < 5; i++) fprintf(stderr, "%s: %s\n", a->errors[i].code, a->errors[i].detail);
    for (i = 0; !rc && i < d->nslices; i++)
        for (j = 0; j < d->slices[i].nunits; j++) {
            const ObjcDsymUnit *u = &d->slices[i].units[j];
            size_t to = objc_own_unit(a, i, u);
            printf("bound\t%s\t%s\t%s\n", d->slices[i].arch, u->name ? u->name : "-", to == SIZE_MAX ? "-" : a->own->units[to].label);
        }
    objc_analysis_destroy(a);
    return rc;
}

int main(int argc, char **argv) {
    const char *receipt = NULL;
    char why[1024];
    size_t i;
    if (argc >= 4 && !strcmp(argv[1], "--bound")) { receipt = argv[2]; argv += 2; argc -= 2; }
    if (receipt && argc != (strcmp(argv[1], "--sections") ? 2 : 3)) return 2;
    if (argc >= 3 && !strcmp(argv[1], "--sections")) {
        static const char *const NAME[] = {"info", "abbrev", "str", "str_offsets", "addr", "ranges", "rnglists", "line", "line_str"};
        ObjcDwarfSections s = {{0}};
        ObjcBytes *b[] = {&s.info, &s.abbrev, &s.str, &s.str_offsets, &s.addr, &s.ranges, &s.rnglists, &s.line, &s.line_str};
        ObjcDsymSlice one = {{0}};
        int rc;
        for (i = 0; i < sizeof b / sizeof *b; i++)
            if (slurp(argv[2], NAME[i], b[i])) { fprintf(stderr, "units-driver: cannot read %s\n", argv[2]); return 2; }
        if ((rc = objc_dsym_units(&s, &one, why, sizeof why))) fprintf(stderr, "units-driver: %s\n", why);
        else if (receipt) {
            ObjcDsym d;
            memset(&d, 0, sizeof d);
            if (!(d.slices = malloc(sizeof one))) return 4;
            d.nslices = 1; d.slices[0] = one; strcpy(d.slices[0].arch, "x86_64");
            memset(&one, 0, sizeof one);
            rc = bound(receipt, &d);
        } else dump(&one, "-", argc - 3, argv + 3);
        objc_dsym_slice_free(&one);
        for (i = 0; i < sizeof b / sizeof *b; i++) free((void *)b[i]->p);
        if (rc) return 4;
    } else if (argc >= 2 && argv[1][0] != '-') {
        ObjcDsym d;
        if (objc_dsym_open(argv[1], &d, 1, why, sizeof why)) { fprintf(stderr, "units-driver: %s\n", why); return 4; }
        if (receipt) { if (bound(receipt, &d)) return 4; return fflush(stdout) || ferror(stdout) ? 4 : 0; }
        for (i = 0; i < d.nslices; i++) dump(&d.slices[i], d.slices[i].arch, argc - 2, argv + 2);
        objc_dsym_free(&d);
    } else {
        fprintf(stderr, "usage: units-driver DSYM [ADDR...] | --sections DIR [ADDR...] | --bound RECEIPT DSYM|--sections DIR\n");
        return 2;
    }
    return fflush(stdout) || ferror(stdout) ? 4 : 0;
}
