/* loads-opts-driver.c -- test tool, never installed: prints the `loads` or `symbols` TSV of one FILE through
 * mld_resolve_opts or mld_symbols_opts, with the confinement and executable options of mld_opts.
 *   loads-opts-driver [--confine DIR] [--exec self|unknown|FILE --exec-confine DIR] [--symbols]
 *                     [--root DIR] --floor F [--exports E] FILE */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../src/loads.h"

static void loads_row(const mld_row *r, void *ctx) {
    int *printed = ctx;
    if (!*printed) printf("depth\tloader\tkind\tinstall_name\tpath\tstatus\tvia\n");
    *printed = 1;
    printf("%d\t%s\t%s\t%s\t%s\t%s\t%s\n", r->depth, r->loader, r->kind, r->install_name, r->path, r->status, r->via);
}

static void symbols_header(int *printed) {
    if (!*printed) printf("arch\tinstall_name\tsymbol\tweak\tstatus\n");
    *printed = 1;
}

static void symbols_row(const mld_sym_row *r, void *ctx) {
    symbols_header(ctx);
    printf("%s\t%s\t%s\t%d\t%s\n", r->arch, r->install_name, r->symbol, r->weak, r->status);
}

int main(int argc, char **argv) {
    mld_opts o = { NULL, NULL, MLD_EXEC_SELF, NULL, NULL };
    const char *floor_path = NULL, *exports_path = NULL, *file = NULL;
    int symbols = 0;
    for (int i = 1; i < argc; i++) {
        const char *a = argv[i];
        int more = i + 1 < argc;
        if (!strcmp(a, "--symbols")) symbols = 1;
        else if (!strcmp(a, "--confine") && more) o.confine = argv[++i];
        else if (!strcmp(a, "--root") && more) o.root = argv[++i];
        else if (!strcmp(a, "--exec-confine") && more) o.exec_confine = argv[++i];
        else if (!strcmp(a, "--floor") && more) floor_path = argv[++i];
        else if (!strcmp(a, "--exports") && more) exports_path = argv[++i];
        else if (!strcmp(a, "--exec") && more) {
            const char *m = argv[++i];
            if (!strcmp(m, "self")) o.exec_mode = MLD_EXEC_SELF;
            else if (!strcmp(m, "unknown")) o.exec_mode = MLD_EXEC_UNKNOWN;
            else { o.exec_mode = MLD_EXEC_FILE; o.executable = m; }
        } else if (a[0] != '-' && !file) file = a;
        else { fprintf(stderr, "loads-opts-driver: bad argument %s\n", a); return 2; }
    }
    if (!file || !floor_path) { fprintf(stderr, "usage: loads-opts-driver [options] --floor F FILE\n"); return 2; }
    mld_floor *floor;
    if (mld_floor_open(floor_path, &floor) != MLD_OK) return 3;
    int printed = 0, rc;
    if (!symbols) {
        rc = mld_resolve_opts(file, floor, &o, loads_row, &printed);
    } else {
        mld_exports *ex;
        if (!exports_path || mld_exports_open(exports_path, floor, &ex) != MLD_OK) { mld_floor_free(floor); return 3; }
        rc = mld_symbols_opts(file, floor, ex, &o, symbols_row, &printed);
        if (rc == MLD_OK) symbols_header(&printed);
        mld_exports_free(ex);
    }
    mld_floor_free(floor);
    return rc == MLD_OK ? 0 : 3;
}
