#include "patch_provenance.h"
#include "arch_names.h"

static void field(FILE *out, const char *s) {
    fputc('\t', out);
    while (*s) {
        unsigned char c = (unsigned char)*s++;
        if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
            (c >= '0' && c <= '9') || c == '.' || c == '_' || c == '/' || c == '-')
            fputc(c, out);
        else
            fprintf(out, "%%%02X", (unsigned)c);
    }
}

int dp_describe(FILE *out, const dp_manifest *m, const char *hash, dp_state state) {
    int g, first = 0;
    if (!m || m->version == 2 || !m->target) return 1;
    fputs("drydock-patch-provenance\t1\ntarget", out);
    field(out, m->target);
    fprintf(out, "\nmanifest_sha256\t%s\nsource", m->manifest_sha256);
    field(out, m->source);
    fputs("\nterms", out); field(out, m->terms);
    fputs("\nbuild", out); field(out, m->build);
    fprintf(out, "\nbase_sha256\t%s\nresult_sha256\t%s\nsignature\t%s\n", m->base, m->result,
            m->sig == DP_SIG_REMOVED ? "removed" : m->sig == DP_SIG_STALE ? "stale" : "unchanged");

    /* Hunks are contiguous by group. Scan just this group's range for
     * each architecture, so the order is independent of hunk order. */
    for (g = 0; g < m->ngroups; g++) {
        const dp_group *group = &m->groups[g];
        int i, row, end = first;
        const char *name;
        uint32_t type, subtype;
        fprintf(out, "group\t%d", g + 1);
        for (i = 0; i < group->nlabels; i++) field(out, group->labels[i]);
        fputc('\n', out);
        while (end < m->nhunks && m->hunks[end].group == g) end++;
        for (row = 0; ma_row(row, &name, &type, &subtype); row++) {
            int count = 0;
            for (i = first; i < end; i++) if (m->hunks[i].arch == row) count++;
            if (count) fprintf(out, "hunks\t%d\t%s\t%d\n", g + 1, name, count);
        }
        first = end;
    }
    fprintf(out, "observed_sha256\t%s\nstate\t%s\nend\n", hash,
            state == DP_AT_BASE ? "base" : state == DP_AT_RESULT ? "patched" : "other");
    return fflush(out) || ferror(out) ? 2 : 0;
}
