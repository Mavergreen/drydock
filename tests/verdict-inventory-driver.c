/* verdict-inventory-driver.c -- test tool, never installed: what vd_inventory_build staged for INPUT..., a TSV row
 * per member: address, kind, root, staged path (from the stage), its cpusubtype, staged_h path, its cpusubtype,
 * filetype; "-" for each absent. Then, for each staged path, vd_address_of, as "map PATH ADDRESS".
 *   verdict-inventory-driver INPUT...
 * With --loads, the load graph of the image at ADDRESS read by name through the verdict's lookup (MLD_EXEC_SELF),
 * a row "INSTALL_NAME STATUS" per load, STATUS "found-folded" for one found only case-insensitively:
 *   verdict-inventory-driver --loads ADDRESS FLOOR INPUT...
 * With --why-at, "ADDRESS CHECK SUBJECT WHY_AT" for each finding of the loads and runtimes checks that has the
 * unreported evidence why_at:
 *   verdict-inventory-driver --why-at FLOOR EXPORTS INPUT... */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "loads.h"
#include "verdict/checks.h"
#include "verdict/inventory.h"
#include "verdict/lookup.h"

static void load_row(const mld_row *r, void *ctx) {
    size_t mi;
    int folded = 0;
    if (r->depth > 0 && !strcmp(r->status, "found") && r->path[0] == '/') vd_lookup_seen(ctx, r->path, &mi, &folded);
    if (r->depth > 0) printf("%s\t%s%s\n", r->install_name, r->status, folded ? "-folded" : "");
}

static int loads(const char *address, const char *floor_path, const char *const *inputs, int n) {
    vd_inventory inv;
    mld_floor *floor;
    vd_lookup *l = NULL;
    if (mld_floor_open(floor_path, &floor) != MLD_OK) return 1;
    int rc = vd_inventory_build(inputs, n, &MW_DEFAULT_LIMITS, &inv);
    if (rc != MW_OK) { fprintf(stderr, "vd_inventory_build: %d\n", rc); vd_inventory_free(&inv); mld_floor_free(floor); return 1; }
    size_t mi = 0;
    while (mi < inv.n && strcmp(inv.m[mi].address, address)) mi++;
    char root[4096];
    snprintf(root, sizeof root, "%s/root", inv.stage);
    char *name = NULL;
    if (mi == inv.n || mkdir(root, 0700) != 0 || vd_lookup_new(&inv, &l) != 0 || !(name = vd_lookup_name(l, mi))) {
        fprintf(stderr, "verdict-inventory-driver: %s: no such image, or out of memory\n", address);
        rc = 1;
    } else {
        mld_opts o = { root, NULL, MLD_EXEC_SELF, NULL, NULL, vd_lookup_fn, l, 0, NULL };
        rc = mld_resolve_opts(name, floor, &o, load_row, l) == MLD_OK ? 0 : 1;
    }
    free(name);
    rmdir(root);
    vd_lookup_free(l);
    vd_inventory_free(&inv);
    mld_floor_free(floor);
    return rc;
}

static int why_at(const char *floor_path, const char *exports_path, const char *const *inputs, int n) {
    vd_inventory inv;
    vd_ctx c;
    mld_floor *floor;
    mld_exports *ex;
    memset(&c, 0, sizeof c);
    if (mld_floor_open(floor_path, &floor) != MLD_OK || mld_exports_open(exports_path, floor, &ex) != MLD_OK) return 1;
    if (vd_inventory_build(inputs, n, &MW_DEFAULT_LIMITS, &inv) != MW_OK || !(c.fs = vd_findings_new())) return 1;
    c.inv = &inv;
    c.floor = floor;
    c.ex = ex;
    int rc = vd_check_loads(&c) || vd_check_runtimes(&c) || vd_findings_sort(c.fs);
    for (size_t i = 0; !rc && i < vd_findings_n(c.fs); i++) {
        const vd_finding *f = vd_finding_at(c.fs, i);
        for (size_t k = 0; k < f->nev; k++)
            if (!strcmp(f->ev[k].key, "why_at")) printf("%s\t%s\t%s\t%s\n", f->address, f->check, f->subject, f->ev[k].values[0]);
    }
    vd_deps_free(&c.deps);
    free(c.judged);
    vd_findings_free(c.fs);
    vd_inventory_free(&inv);
    mld_exports_free(ex);
    mld_floor_free(floor);
    return rc;
}

static void sub(const char *path) {
    unsigned char h[12];
    FILE *f = path ? fopen(path, "rb") : NULL;
    if (f && fread(h, 1, sizeof h, f) == sizeof h)
        printf("\t%u", (unsigned)(h[8] | h[9] << 8 | h[10] << 16));
    else
        printf("\t-");
    if (f) fclose(f);
}

static void put_rel(const vd_inventory *inv, const char *path) {
    printf("\t%s", path ? path + strlen(inv->stage) + 1 : "-");
}

int main(int argc, char **argv) {
    if (argc >= 5 && !strcmp(argv[1], "--loads")) return loads(argv[2], argv[3], (const char *const *)argv + 4, argc - 4);
    if (argc >= 5 && !strcmp(argv[1], "--why-at")) return why_at(argv[2], argv[3], (const char *const *)argv + 4, argc - 4);
    vd_inventory inv;
    int rc = vd_inventory_build((const char *const *)argv + 1, argc - 1, &MW_DEFAULT_LIMITS, &inv);
    if (rc != MW_OK) { fprintf(stderr, "vd_inventory_build: %d\n", rc); vd_inventory_free(&inv); return 1; }
    for (size_t i = 0; i < inv.n; i++) {
        const vd_member *m = &inv.m[i];
        printf("%s\t%s\t%zu", m->address, mw_kind_name(m->kind), m->root);
        put_rel(&inv, m->staged);
        sub(m->staged);
        put_rel(&inv, m->staged_h);
        sub(m->staged_h);
        if (m->filetype) printf("\t%u\n", m->filetype);
        else printf("\t-\n");
    }
    char buf[4096];
    for (size_t i = 0; i < inv.n; i++)
        for (int h = 0; h < 2; h++) {
            const char *p = h ? inv.m[i].staged_h : inv.m[i].staged;
            if (!p) continue;
            const char *a = vd_address_of(&inv, p, buf, sizeof buf);
            printf("map\t%s\t%s\n", p + strlen(inv.stage) + 1, a ? a : "-");
        }
    vd_inventory_free(&inv);
    return 0;
}
