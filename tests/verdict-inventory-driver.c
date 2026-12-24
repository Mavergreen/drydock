/* verdict-inventory-driver.c -- test tool, never installed: what vd_inventory_build staged for INPUT..., a TSV row
 * per member: address, kind, root, staged path (from the stage), its cpusubtype (a staged link's text), staged_h
 * path, its cpusubtype, filetype; "-" for each absent. Then, for each staged path, vd_address_of and vd_keep, as "map PATH ADDRESS KEEP".
 *   verdict-inventory-driver INPUT... */
#define _XOPEN_SOURCE 700
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include "verdict/inventory.h"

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
    vd_inventory inv;
    int rc = vd_inventory_build((const char *const *)argv + 1, argc - 1, &MW_DEFAULT_LIMITS, &inv);
    if (rc != MW_OK) { fprintf(stderr, "vd_inventory_build: %d\n", rc); vd_inventory_free(&inv); return 1; }
    for (size_t i = 0; i < inv.n; i++) {
        const vd_member *m = &inv.m[i];
        printf("%s\t%s\t%zu", m->address, mw_kind_name(m->kind), m->root);
        put_rel(&inv, m->staged);
        char text[4096];
        ssize_t k = m->kind == MW_LINK && m->staged ? readlink(m->staged, text, sizeof text - 1) : -1;
        if (k >= 0) printf("\t%.*s", (int)k, text);
        else sub(m->kind == MW_DIR ? NULL : m->staged);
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
            printf("map\t%s\t%s\t%d\n", p + strlen(inv.stage) + 1, a ? a : "-", vd_keep(&inv, p));
        }
    for (size_t i = 0; i < inv.n; i++) {   /* each member's copy in its root's twin */
        const vd_member *m = &inv.m[i];
        size_t t = inv.roots[m->root].twin;
        char twin[4096];
        if (!m->staged || m->staged_h || t == VD_NONE) continue;
        snprintf(twin, sizeof twin, "%s%s", inv.roots[t].stage_dir, m->staged + strlen(inv.roots[m->root].stage_dir));
        const char *a = vd_address_of(&inv, twin, buf, sizeof buf);
        printf("map\t%s\t%s\t%d\n", twin + strlen(inv.stage) + 1, a ? a : "-", vd_keep(&inv, twin));
    }
    vd_inventory_free(&inv);
    return 0;
}
