/* What was not examined, what no check covers, and what this run skipped. */
#include "checks.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const char NONE_KNOWN[] = "the member could not be examined";

int vd_not_examined(vd_ctx *c, const char *address, const char *check, const char *why) {
    return vd_not_examined_at(c, address, check, why, NULL);
}

int vd_not_examined_at(vd_ctx *c, const char *address, const char *check, const char *why, const char *at) {
    size_t n = strlen(check) + strlen(why) + 3;
    char *subject = malloc(n);
    if (!subject) return 4;
    snprintf(subject, n, "%s: %s", check, why);
    vd_finding *f = vd_add(c->fs, address, "examined", subject, VD_BLOCKER);
    free(subject);
    if (!f || vd_ev_str(f, "check", check) || vd_ev_str(f, "why", why) || (at && vd_ev_unreported(f, "why_at", at)) ||
        vd_remedy(f, VD_R_NONE_KNOWN, NONE_KNOWN, 0))
        return 4;
    return 0;
}

/* The member's name: what follows the last '/' or '!' of its address. */
static const char *base_name(const char *address) {
    const char *b = address;
    for (const char *p = address; *p; p++)
        if (*p == '/' || *p == '!') b = p + 1;
    return b;
}

/* The lowercased extension of NAME, "(none)", or "(other)" for one not printable ASCII, into out. */
static void extension(const char *name, char out[40]) {
    const char *dot = strrchr(name, '.');
    if (!dot || dot == name || !dot[1]) { strcpy(out, "(none)"); return; }
    size_t l = strlen(dot + 1);
    if (l > 32) { strcpy(out, "(other)"); return; }
    for (size_t i = 0; i <= l; i++) {
        unsigned char ch = (unsigned char)dot[1 + i];
        if (i < l && (ch <= 0x20 || ch >= 0x7f)) { strcpy(out, "(other)"); return; }
        out[i] = (char)(ch >= 'A' && ch <= 'Z' ? ch - 'A' + 'a' : ch);
    }
}

/* A kind a check reads, by its content, or by its name when its bytes were not read. */
static int checked_kind(const vd_member *m) {
    if (m->in_ar || vd_bundle_out_of_scope(m->address)) return 0;
    switch (m->kind) {
    case MW_DIR: case MW_ZIP: case MW_ASAR: case MW_FAT: case MW_MACHO: case MW_SLICE: return 1;
    case MW_OPAQUE: break;
    default: return 0;
    }
    static const char *const by_name[] = { "zip", "jar", "asar", "dylib", "so", "node", "bundle", "jnilib", "plist", "nib" };
    char ext[40];
    extension(base_name(m->address), ext);
    for (size_t i = 0; i < sizeof by_name / sizeof *by_name; i++)
        if (!strcmp(ext, by_name[i])) return 1;
    return 0;
}

/* What the out-of-scope note counts a member under, or NULL when a check covers it. */
static const char *scope_label(const vd_inventory *inv, const vd_member *m, char buf[48]) {
    const char *bundle = vd_bundle_out_of_scope(m->address);
    if (m->in_ar) {
        if (m->kind == MW_MACHO || m->kind == MW_FAT || m->kind == MW_SLICE) return "object";
    } else if (bundle) {
        return bundle;
    }
    switch (m->kind) {
    case MW_DIR: case MW_LINK: case MW_ZIP: case MW_ASAR: return NULL;
    case MW_MACHO: case MW_FAT:
        if (m->filetype == 0x1) return "object";
        if (m->filetype == 0xa) return "dsym";
        if (m->filetype == 0xb) return "kext";
        return NULL;
    case MW_SLICE: {
        const vd_member *fat = &inv->m[m->parent];
        const char *name = m->address + strlen(fat->address) + 1;
        if (!vd_is_image(fat) || !strcmp(name, "x86_64") || !strcmp(name, "x86_64h")) return NULL;
        snprintf(buf, 48, "slice:%s", name);
        for (char *p = buf; *p; p++)
            if ((unsigned char)*p < 0x20 || (unsigned char)*p >= 0x7f) return "slice:(other)";
        return buf;
    }
    default:
        extension(base_name(m->address), buf);
        return buf;
    }
}

static int in_list(const char *s, size_t n, const char *const *list) {
    for (; *list; list++)
        if (strlen(*list) == n && !strncmp(s, *list, n)) return 1;
    return 0;
}

/* The path component of ADDRESS naming another platform or arch than darwin x86_64, as node's
   prebuilds/<platform>-<arch>[+<arch>...]/ does, into out; 0 if none does. */
static int other_platform(const char *address, char out[64]) {
    static const char *const os[] = {"darwin", "linux", "win32", "freebsd", "openbsd", "netbsd", "android",
                                     "sunos", "aix", NULL};
    static const char *const arch[] = {"x64", "ia32", "arm", "arm64", "armv7", "ppc64", "ppc64le", "s390x",
                                       "riscv64", "loong64", "mips64el", "universal", NULL};
    for (const char *c = address; *c;) {
        const char *e = c + strcspn(c, "/!");
        const char *dash = memchr(c, '-', (size_t)(e - c));
        if (*e && dash && in_list(c, (size_t)(dash - c), os) && (size_t)(e - c) < 64) {
            int ok = 1, ours = 0;
            for (const char *a = dash + 1; ok && a <= e;) {
                const char *ae = a + strcspn(a, "+/!");
                if (ae > e) ae = e;
                ok = in_list(a, (size_t)(ae - a), arch);
                if (ok && ((ae - a == 3 && !strncmp(a, "x64", 3)) || (ae - a == 9 && !strncmp(a, "universal", 9)))) ours = 1;
                a = ae + 1;
            }
            if (ok) {
                if (!strncmp(c, "darwin", 6) && dash - c == 6 && ours) return 0;
                memcpy(out, c, (size_t)(e - c));
                out[e - c] = 0;
                return 1;
            }
        }
        c = *e ? e + 1 : e;
    }
    return 0;
}

typedef struct { char label[48]; size_t n; } tally;

static int addr_cmp(const void *a, const void *b) { return strcmp(*(char *const *)a, *(char *const *)b); }

int vd_check_examined(vd_ctx *c) {
    const vd_inventory *inv = c->inv;
    char **sorted = malloc((inv->n ? inv->n : 1) * sizeof *sorted);
    tally *t = NULL;
    size_t nt = 0, cap = 0;
    int rc = sorted ? 0 : 4;
    for (size_t i = 0; i < inv->n && !rc; i++) sorted[i] = inv->m[i].address;
    if (!rc) qsort(sorted, inv->n, sizeof *sorted, addr_cmp);
    for (size_t in = 0; in < inv->ninputs && !rc; in++) {
        nt = 0;
        for (size_t i = 0; i < inv->n && !rc; i++) {
            const vd_member *m = &inv->m[i];
            char buf[48];
            const char *label = NULL;
            if (m->input != in) continue;
            if (c->promoted && c->promoted[i]) continue;   /* vd_check_members made its note a blocker */
            if (m->problem && m->kind == MW_LINK) {
                vd_finding *f = vd_add(c->fs, m->address, "examined", m->problem, VD_NOTE);
                if (!f || vd_ev_str(f, "kind", "link") || vd_ev_str(f, "problem", m->problem)) rc = 4;
                continue;
            }
            if (m->problem && checked_kind(m)) {
                char *sib = NULL;
                const vd_member *p = m->parent != VD_NONE ? &inv->m[m->parent] : NULL;
                if (!strcmp(m->problem, "unpacked file not reachable") && p && p->kind == MW_ASAR) {
                    size_t pl = strlen(p->address);
                    if (!(sib = malloc(strlen(m->address) + 11))) { rc = 4; break; }
                    snprintf(sib, strlen(m->address) + 11, "%s.unpacked/%s", p->address, m->address + pl + 1);
                    const char *key = sib;
                    if (!bsearch(&key, sorted, inv->n, sizeof *sorted, addr_cmp)) { free(sib); sib = NULL; }
                }
                char plat[64];
                int other = !sib && p && p->kind == MW_ASAR && (!strcmp(m->problem, "unpacked file not reachable") ||
                                                       !strcmp(m->problem, "unpacked file missing")) &&
                            other_platform(m->address + strlen(p->address), plat);
                vd_finding *f = vd_add(c->fs, m->address, "examined", m->problem, sib || other ? VD_NOTE : VD_BLOCKER);
                if (!f || vd_ev_str(f, "kind", mw_kind_name(m->kind)) || vd_ev_str(f, "problem", m->problem) ||
                    (sib && vd_ev_str(f, "sibling", sib)) || (other && vd_ev_str(f, "platform", plat)) ||
                    (!sib && !other && vd_remedy(f, VD_R_NONE_KNOWN, NONE_KNOWN, 0)))
                    rc = 4;
                free(sib);
                continue;
            }
            if (vd_resource_kind(inv, i) || !(label = scope_label(inv, m, buf))) continue;
            size_t k = 0;
            while (k < nt && strcmp(t[k].label, label)) k++;
            if (k == nt) {
                if (nt == cap) {
                    tally *nt2 = realloc(t, (cap = cap ? 2 * cap : 16) * sizeof *t);
                    if (!nt2) { rc = 4; break; }
                    t = nt2;
                }
                snprintf(t[nt].label, sizeof t[nt].label, "%s", label);
                t[nt++].n = 0;
            }
            t[k].n++;
        }
        if (rc || !nt) continue;
        vd_finding *f = vd_add(c->fs, inv->m[inv->inputs[in]].address, "out-of-scope", "members of kinds no check covers",
                               VD_NOTE);
        if (!f) rc = 4;
        for (size_t k = 0; k < nt && !rc; k++) {
            char num[24];
            snprintf(num, sizeof num, "%zu", t[k].n);
            if (vd_ev_str(f, t[k].label, num)) rc = 4;
        }
    }
    free(t);
    free(sorted);
    return rc;
}

int vd_check_skipped(vd_ctx *c) {
    const vd_inventory *inv = c->inv;
    for (size_t i = 0; i < inv->n && !c->full; i++) {
        const vd_member *m = &inv->m[i];
        if (m->problem || !vd_is_image(m)) continue;
        if (c->electron_left_out && m->only_electron == VD_EL_YES) continue;
        for (int h = 0; h < 2; h++) {
            if (!(h ? m->staged_h : m->staged)) continue;
            size_t need = strlen(m->address) + sizeof "!x86_64h";
            char *addr = malloc(need);
            vd_finding *f = addr && vd_image_address(inv, i, h, addr, need)
                                ? vd_add(c->fs, addr, "objc", "not checked at light depth", VD_SPECULATIVE) : NULL;
            free(addr);
            if (!f || vd_ev_str(f, "depth", "light")) return 4;
        }
    }
    if (!c->recaulk) {
        if (!vd_add(c->fs, "", "recaulk", "Recaulk remedies were not checked", VD_NOTE)) return 4;
    }
    return 0;
}
