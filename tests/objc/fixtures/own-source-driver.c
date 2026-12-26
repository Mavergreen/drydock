/* Test-only harness for own-source.c's receipt reader and flag rules (objc-own-source-test.sh).
 *
 *   own-source-driver --tool                      the tool line a receipt needs
 *   own-source-driver --flags COMMAND_LINE        "arc", "noarc", or "no: REASON"
 *   own-source-driver RECEIPT [LABEL LINE COL]... the units, members and rows; or, for each place, how many rows are there
 *                                                 and then those rows
 *
 * Exit 0, 2 usage, 4 refused ("CODE: DETAIL" on stderr). */
#include "own-source.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void show(const ObjcOwnSource *o, const ObjcOwnRow *r) {
    static const char *const STATE[] = {"blocked", "typed", "protocol"};
    printf("send %s %u:%u %s %c %s %s %s %s\n", o->units[r->unit].label, r->line, r->col, r->form, r->kind, r->selector, r->cls,
           STATE[r->state], r->type);
}

int main(int argc, char **argv) {
    ObjcAnalysis *a;
    const ObjcOwnSource *o;
    const ObjcOwnRow *r;
    char why[1024];
    size_t i, k, n;
    int arc, j;
    if (argc == 2 && !strcmp(argv[1], "--tool")) { puts("tool\t" OBJC_OWN_SOURCE_INVENTORY_SHA256); return 0; }
    if (argc == 3 && !strcmp(argv[1], "--flags")) {
        if (objc_own_flags(argv[2], &arc, why, sizeof why)) printf("no: %s\n", why); else puts(arc ? "arc" : "noarc");
        return 0;
    }
    if (argc < 2 || (argc - 2) % 3) return 2;
    if (!(a = objc_analysis_create())) return 4;
    if (objc_load_own_receipt(a, argv[1])) {
        for (i = 0; i < a->n_errors; i++) fprintf(stderr, "%s: %s\n", a->errors[i].code, a->errors[i].detail);
        objc_analysis_destroy(a);
        return 4;
    }
    o = a->own;
    for (j = 2; j < argc; j += 3) {
        for (i = 0; i < o->nunits && strcmp(o->units[i].label, argv[j]); i++) ;
        n = objc_own_rows(o, i, (uint32_t)strtoul(argv[j + 1], NULL, 10), (uint32_t)strtoul(argv[j + 2], NULL, 10), &r);
        printf("%zu\n", n);
        for (k = 0; k < n; k++) show(o, &r[k]);
    }
    if (argc == 2) {
        for (i = 0; i < o->nunits; i++) printf("unit %s %s\n", o->units[i].label, o->units[i].arc ? "arc" : "noarc");
        for (i = 0; i < o->nmembers; i++) {
            const ObjcOwnMember *m = &o->members[i];
            printf("protocol %s %s %c %s %s\n", o->units[m->unit].label, m->name, m->kind ? m->kind : ' ', m->member,
                   !m->kind ? "inherits" : m->required ? "required" : "optional");
        }
        for (i = 0; i < o->nrows; i++) show(o, &o->rows[i]);
    }
    objc_analysis_destroy(a);
    return 0;
}
