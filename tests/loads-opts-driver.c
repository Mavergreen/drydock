/* loads-opts-driver.c -- test tool, never installed: prints the `loads`, `symbols` or `cxx-runtimes` TSV of one
 * FILE through mld_resolve_opts, mld_symbols_opts or mld_cxx_runtimes_opts, with the options of mld_opts.
 *   loads-opts-driver [--confine DIR] [--exec self|unknown|FILE --exec-confine DIR] [--symbols|--cxx]
 *                     [--root DIR] [--lookup MAP [--exec-name NAME]] --floor F [--exports E] FILE
 * --exec-name: MLD_EXEC_FILE, the executable NAME a name of the input, read through the lookup.
 * MAP is the lookup, a TSV of NAME OUTCOME FILE (found, missing, outside, cycle or noslice; FILE - for none);
 * a name it does not hold is missing, and every name asked is logged to stderr as "lookup NAME". */
#define _XOPEN_SOURCE 700
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../src/loads.h"

typedef struct { char *name, *outcome, *file; } map_row;
typedef struct { map_row *r; size_t n; } map;

static int map_read(const char *path, map *m) {
    FILE *f = fopen(path, "r");
    char line[4096];
    if (!f) return -1;
    while (fgets(line, sizeof line, f)) {
        char *t1 = strchr(line, '\t'), *t2 = t1 ? strchr(t1 + 1, '\t') : NULL;
        if (!t2) continue;
        *t1 = *t2 = '\0';
        t2[1 + strcspn(t2 + 1, "\n")] = '\0';
        map_row *nr = realloc(m->r, (m->n + 1) * sizeof *nr);
        if (!nr) { fclose(f); return -1; }
        m->r = nr;
        m->r[m->n].name = strdup(line);
        m->r[m->n].outcome = strdup(t1 + 1);
        m->r[m->n].file = strdup(t2 + 1);
        m->n++;
    }
    fclose(f);
    return 0;
}

static int map_lookup(void *ctx, const char *name, char **file) {
    const map *m = ctx;
    *file = NULL;
    fprintf(stderr, "lookup %s\n", name);
    for (size_t i = 0; i < m->n; i++) {
        if (strcmp(m->r[i].name, name)) continue;
        static const char *const outcomes[] = { "found", "missing", "outside", "cycle", "noslice" };
        int o = 0;
        while (o < 5 && strcmp(outcomes[o], m->r[i].outcome)) o++;
        if (o == 5) return MLD_LOOKUP_MISSING;
        if (strcmp(m->r[i].file, "-") && !(*file = strdup(m->r[i].file))) return -1;
        return o;
    }
    return MLD_LOOKUP_MISSING;
}

static void cxx_row(const mld_cxx_row *r, void *ctx) {
    int *printed = ctx;
    if (!*printed) printf("entry\troot_kind\trole\tinstall_name\tpath\tmachinery\tloaded_by\n");
    *printed = 1;
    printf("%s\t%s\t%s\t%s\t%s\t%s\t%s\n", r->entry, r->root_kind, r->role, r->install_name, r->path, r->machinery,
           r->loaded_by);
}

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
    mld_opts o = { NULL, NULL, MLD_EXEC_SELF, NULL, NULL, NULL, NULL, 0, NULL };
    const char *floor_path = NULL, *exports_path = NULL, *file = NULL;
    int symbols = 0, cxx = 0;
    map m = { NULL, 0 };
    for (int i = 1; i < argc; i++) {
        const char *a = argv[i];
        int more = i + 1 < argc;
        if (!strcmp(a, "--symbols")) symbols = 1;
        else if (!strcmp(a, "--cxx")) cxx = 1;
        else if (!strcmp(a, "--exec-name") && more) { o.exec_mode = MLD_EXEC_FILE; o.executable = argv[++i]; o.exec_in_input = 1; }
        else if (!strcmp(a, "--lookup") && more) {
            if (map_read(argv[++i], &m)) { fprintf(stderr, "loads-opts-driver: cannot read %s\n", argv[i]); return 2; }
            o.lookup = map_lookup;
            o.lookup_ctx = &m;
        }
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
    if (cxx) {
        rc = mld_cxx_runtimes_opts(file, floor, &o, cxx_row, &printed);
    } else if (!symbols) {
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
