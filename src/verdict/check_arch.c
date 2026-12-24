/* Check 1, arch: a Mach-O with neither an x86_64 nor an x86_64h slice. */
#include "checks.h"

#include <stdlib.h>
#include <string.h>

#include "arch_names.h"

#define CPU_X86_64 0x01000007u

int vd_is_image(const vd_member *m) {
    if ((m->kind != MW_MACHO && m->kind != MW_FAT) || m->in_ar || vd_bundle_out_of_scope(m->address)) return 0;
    return m->filetype != 0x1 && m->filetype != 0xa && m->filetype != 0xb;
}

static int arch_blocker(vd_ctx *c, const char *address, const char *const *names, size_t n) {
    size_t len = 1;
    for (size_t i = 0; i < n; i++) len += strlen(names[i]) + 1;
    char *subject = malloc(len), *q = subject;
    if (!subject) return 4;
    for (size_t i = 0; i < n; i++) {
        size_t l = strlen(names[i]);
        if (i) *q++ = ',';
        memcpy(q, names[i], l);
        q += l;
    }
    *q = '\0';
    vd_finding *f = vd_add(c->fs, address, "arch", n ? subject : "no slices", VD_BLOCKER);
    free(subject);
    if (!f || vd_ev_list(f, "slices", names, n) || vd_remedy(f, VD_R_REBUILD, "rebuild for x86_64", 0)) return 4;
    return 0;
}

int vd_check_arch(vd_ctx *c) {
    const vd_inventory *inv = c->inv;
    for (size_t i = 0; i < inv->n; i++) {
        const vd_member *m = &inv->m[i];
        if (m->problem || !vd_is_image(m)) continue;
        if (m->kind == MW_MACHO) {
            if (m->cputype == CPU_X86_64) continue;
            char name[32];
            ma_describe(m->cputype, m->cpusubtype, name);
            const char *names[1] = { name };
            if (arch_blocker(c, m->address, names, 1)) return 4;
            continue;
        }
        size_t al = strlen(m->address), n = 0, ok = 0;
        const char **names = NULL;
        for (size_t k = i + 1; k < inv->n && inv->m[k].parent == i; k++) {
            const char *name = inv->m[k].address + al + 1;
            if (!inv->m[k].problem && (!strcmp(name, "x86_64") || !strcmp(name, "x86_64h"))) ok = 1;
            const char **nn = realloc(names, (n + 1) * sizeof *nn);
            if (!nn) { free(names); return 4; }
            names = nn;
            names[n++] = name;
        }
        int rc = ok ? 0 : arch_blocker(c, m->address, names, n);
        free(names);
        if (rc) return rc;
    }
    return 0;
}
