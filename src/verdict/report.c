#include "report.h"
#include "jcs.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const char RECIPE_NOTE[] = "derived from static findings, never tested";

static jcs *str(const char *s) { return s ? jcs_str(s, strlen(s)) : jcs_null(); }

static jcs *hex(const unsigned char *d) {
    char h[65];
    if (!d) return jcs_null();
    for (int i = 0; i < 32; i++) snprintf(h + 2 * i, 3, "%02x", d[i]);
    return jcs_str(h, 64);
}

static int set(jcs *o, const char *k, jcs *v, int *bad) {
    if (jcs_set(o, k, v)) *bad = 1;
    return 0;
}

static jcs *strings(char *const *v, size_t n, int *bad) {
    jcs *a = jcs_arr();
    if (!a) { *bad = 1; return NULL; }
    for (size_t i = 0; i < n; i++)
        if (jcs_push(a, str(v[i]))) *bad = 1;
    return a;
}

static jcs *remedy(const vd_remedy_t *r, int *bad) {
    jcs *o = jcs_obj();
    if (!o) { *bad = 1; return NULL; }
    set(o, "kind", str(vd_remedy_name(r->kind)), bad);
    set(o, "lines", strings(r->lines, r->nlines, bad), bad);
    set(o, "provider", str(r->provider), bad);
    set(o, "speculative", jcs_bool(r->speculative), bad);
    set(o, "text", str(r->text), bad);
    set(o, "tool", str(r->tool), bad);
    return o;
}

static jcs *finding(const vd_finding *f, int *bad) {
    jcs *o = jcs_obj(), *ev = jcs_obj(), *alts = jcs_arr();
    if (!o || !ev || !alts) { jcs_free(o); jcs_free(ev); jcs_free(alts); *bad = 1; return NULL; }
    for (size_t i = 0; i < f->nev; i++)
        if (!f->ev[i].unreported)
            set(ev, f->ev[i].key, f->ev[i].list ? strings(f->ev[i].values, f->ev[i].n, bad) : str(f->ev[i].values[0]), bad);
    for (size_t i = 1; i < f->nrem; i++)
        if (jcs_push(alts, remedy(&f->rem[i], bad))) *bad = 1;
    set(o, "address", str(f->address), bad);
    set(o, "alternatives", alts, bad);
    set(o, "check", str(f->check), bad);
    set(o, "evidence", ev, bad);
    set(o, "lowered", jcs_bool(f->lowered), bad);
    set(o, "remedy", f->nrem && f->rem[0].kind != VD_R_NONE ? remedy(&f->rem[0], bad) : jcs_null(), bad);
    set(o, "severity", str(vd_severity_name(f->severity)), bad);
    set(o, "subject", str(f->subject), bad);
    return o;
}

static const vd_remedy_t *recipe_of(const vd_finding *f) {
    return f->nrem && f->rem[0].kind == VD_R_RECIPE && f->rem[0].nlines ? &f->rem[0] : NULL;
}

int vd_report_json(const vd_inventory *inv, const vd_findings *fs, const vd_report_meta *meta, uint8_t **out, size_t *n) {
    int bad = 0;
    jcs *top = jcs_obj(), *inputs = jcs_arr(), *findings = jcs_arr(), *draft = jcs_arr();
    jcs *options = jcs_obj(), *refs = jcs_obj();
    if (!top || !inputs || !findings || !draft || !options || !refs) bad = 1;
    for (size_t i = 0; i < inv->ninputs && !bad; i++) {
        const vd_member *m = &inv->m[inv->inputs[i]];
        jcs *o = jcs_obj();
        if (!o) { bad = 1; break; }
        set(o, "address", str(m->address), &bad);
        set(o, "kind", str(mw_kind_name(m->kind)), &bad);
        set(o, "sha256", m->kind == MW_DIR || m->kind == MW_LINK ? jcs_null() : hex(m->sha256), &bad);
        if (jcs_push(inputs, o)) bad = 1;
    }
    jcs *group = NULL;
    const char *group_addr = NULL;
    for (size_t i = 0; i < vd_findings_n(fs) && !bad; i++) {
        const vd_finding *f = vd_finding_at(fs, i);
        if (jcs_push(findings, finding(f, &bad))) bad = 1;
        const vd_remedy_t *r = recipe_of(f);
        if (!r) continue;
        if (!group_addr || strcmp(group_addr, f->address)) {
            jcs *g = jcs_obj();
            group = jcs_arr();
            set(g, "address", str(f->address), &bad);
            set(g, "lines", group, &bad);
            if (jcs_push(draft, g)) bad = 1;
            group_addr = f->address;
        }
        for (size_t k = 0; k < r->nlines; k++)
            if (jcs_push(group, str(r->lines[k]))) bad = 1;
    }
    set(options, "depth", str(meta->full ? "full" : "light"), &bad);
    if (meta->executable_name) {
        jcs *e = jcs_obj();
        set(e, "name", str(meta->executable_name), &bad);
        set(e, "sha256", hex(meta->executable_sha256), &bad);
        set(options, "executable", e, &bad);
    } else
        set(options, "executable", jcs_null(), &bad);
    if (meta->recaulk_exports_sha256) {
        jcs *r = jcs_obj();
        set(r, "dylibs", jcs_int((int64_t)meta->recaulk_dylibs), &bad);
        set(r, "exports_sha256", str(meta->recaulk_exports_sha256), &bad);
        set(options, "recaulk", r, &bad);
    } else
        set(options, "recaulk", jcs_null(), &bad);
    set(refs, "floor_sha256", hex(meta->floor_sha256), &bad);
    set(refs, "exports_sha256", hex(meta->exports_sha256), &bad);
    set(refs, "objc_manifest_sha256", hex(meta->objc_manifest_sha256), &bad);
    set(top, "schema", jcs_int(1), &bad);
    set(top, "tool", str(meta->tool), &bad);
    set(top, "result", str(vd_count(fs, VD_BLOCKER) ? "blockers" : "ready-to-try"), &bad);
    set(top, "inputs", inputs, &bad);
    set(top, "options", options, &bad);
    set(top, "references", refs, &bad);
    set(top, "findings", findings, &bad);
    set(top, "draft_recipe", draft, &bad);
    set(top, "draft_recipe_note", str(RECIPE_NOTE), &bad);
    int rc = bad ? -1 : jcs_write(top, out, n);
    jcs_free(top);
    return rc;
}

/* A field with no tab or line break in it, as drydock-verdict --walk writes one. */
static void put_field(FILE *o, const char *s) {
    for (const unsigned char *p = (const unsigned char *)s; *p; p++) {
        switch (*p) {
        case '\\': fputs("\\\\", o); break;
        case '\t': fputs("\\t", o); break;
        case '\n': fputs("\\n", o); break;
        case '\r': fputs("\\r", o); break;
        default:
            if (*p < 0x20 || *p == 0x7f) fprintf(o, "\\x%02x", *p);
            else putc(*p, o);
        }
    }
}

/* ADDRESS is INPUT's, or a member's under it; "" is the whole run's, counted with every INPUT. */
static int under(const char *address, const char *input) {
    size_t l = strlen(input), run = 0;
    if (!*address) return 1;
    if (strncmp(address, input, l)) return 0;
    if (!address[l] || address[l] == '/') return 1;
    while (address[l + run] == '!') run++;
    return run % 2 == 1;
}

int vd_summary(FILE *o, const vd_inventory *inv, const vd_findings *fs) {
    size_t nf = vd_findings_n(fs);
    for (size_t i = 0; i < inv->ninputs; i++) {
        const char *ia = inv->m[inv->inputs[i]].address;
        size_t c[3] = { 0, 0, 0 };
        for (size_t k = 0; k < nf; k++) {
            const vd_finding *f = vd_finding_at(fs, k);
            if (under(f->address, ia)) c[f->severity]++;
        }
        put_field(o, ia);
        if (!c[VD_BLOCKER]) fputs(": ready to try\n", o);
        else fprintf(o, ": %zu blockers, %zu speculative, %zu notes\n", c[VD_BLOCKER], c[VD_SPECULATIVE], c[VD_NOTE]);
    }
    int recipe = 0;
    for (size_t k = 0; k < nf; k++) {
        const vd_finding *f = vd_finding_at(fs, k);
        fprintf(o, "%s\t", vd_severity_name(f->severity));
        put_field(o, f->address);
        putc('\t', o);
        put_field(o, f->check);
        putc('\t', o);
        put_field(o, f->subject);
        putc('\t', o);
        if (f->nrem && f->rem[0].kind != VD_R_NONE) {
            fprintf(o, "%s: ", vd_remedy_name(f->rem[0].kind));
            put_field(o, f->rem[0].text);
        } else
            putc('-', o);
        putc('\n', o);
        recipe |= recipe_of(f) != NULL;
    }
    if (recipe) {
        fprintf(o, "draft recipe (%s):\n", RECIPE_NOTE);
        const char *last = NULL;
        for (size_t k = 0; k < nf; k++) {
            const vd_finding *f = vd_finding_at(fs, k);
            const vd_remedy_t *r = recipe_of(f);
            if (!r) continue;
            if (!last || strcmp(last, f->address)) {
                fputs("# ", o);
                put_field(o, f->address);
                putc('\n', o);
                last = f->address;
            }
            for (size_t l = 0; l < r->nlines; l++) {
                put_field(o, r->lines[l]);
                putc('\n', o);
            }
        }
    }
    return ferror(o) ? -1 : 0;
}
