/* The other members: Info.plist, a bundle's executable link, nibs, Assets.car and Electron apps. */
/* platform: link, mkdir and fstat under -std=c99: _XOPEN_SOURCE on glibc, _DARWIN_C_SOURCE keeps the rest visible
 * on a Mac */
#define _XOPEN_SOURCE 700
#define _DARWIN_C_SOURCE
#include "checks.h"
#include "child.h"
#include "xmlplist.h"
#include "resources/asciiplist.h"
#include "resources/bplist.h"
#include "resources/findings.h"
#include "script.h"
#include "lookup.h"

#include <errno.h>
#include <fcntl.h>
#include <jansson.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

int resources_main(int argc, char **argv);

#define READ_MAX ((size_t)64 << 20)
/* vd_child_run's exit when it cannot set the child up: drydock-resources itself exits 0, 1, 2 or 4. */
#define SETUP_FAILED 127
/* 10.9.5's LaunchServices launched an app whose LSMinimumSystemVersion was 10.9.5 and refused one of 10.9.6. */
#define LAST_10_9 0x000A0905u

static const char NONE_KNOWN[] = "the member could not be examined";
static const char PLIST_REMEDY[] = "set LSMinimumSystemVersion to 10.9 by hand: no Drydock statement edits Info.plist in this release";
static const char ELECTRON_REMEDY[] = "convert with drydock-electron convert, which does not exist yet (phase 7)";
static const char CONVERT_ARCHIVE[] = "drydock-resources convert rewrites it as a keyed archive 10.9 reads";
static const char CONVERT_ADAPT[] = "drydock-resources convert adapts it for 10.9";
static const char NIB_NONE_KNOWN[] = "drydock-resources cannot adapt this for 10.9";

static const char *base_name(const char *address) {
    const char *b = address;
    for (const char *p = address; *p; p++)
        if (*p == '/' || *p == '!') b = p + 1;
    return b;
}

static char *dup_n(const char *s, size_t n) {
    char *d = malloc(n + 1);
    if (d) { memcpy(d, s, n); d[n] = '\0'; }
    return d;
}

static char *fmt2(const char *a, const char *b) {
    size_t n = strlen(a) + strlen(b) + 1;
    char *d = malloc(n);
    if (d) snprintf(d, n, "%s%s", a, b);
    return d;
}

/* The staged file PATH, whole: 0, 1 when it is larger than READ_MAX, -1 when it cannot be read (errno set). */
static int read_staged(const char *path, uint8_t **out, size_t *n) {
    int fd = open(path, O_RDONLY);
    struct stat st;
    *out = NULL;
    if (fd < 0) return -1;
    if (fstat(fd, &st) != 0) { int e = errno; close(fd); errno = e; return -1; }
    if ((uint64_t)st.st_size > READ_MAX) { close(fd); return 1; }
    size_t want = (size_t)st.st_size, got = 0;
    uint8_t *b = malloc(want ? want : 1);
    if (!b) { close(fd); errno = ENOMEM; return -1; }
    while (got < want) {
        ssize_t r = read(fd, b + got, want - got);
        if (r < 0 && errno == EINTR) continue;
        if (r <= 0) { int e = r ? errno : EIO; free(b); close(fd); errno = e; return -1; }
        got += (size_t)r;
    }
    close(fd);
    *out = b;
    *n = got;
    return 0;
}

static int said_stage(void) {
    fprintf(stderr, "drydock-verdict: cannot read the stage: %s\n", strerror(errno));
    return VD_SAID;
}

/* A property list in any of its three forms: binary, XML or the old ASCII one. */
static int read_plist(const uint8_t *b, size_t n, BpNode **root, char *why, size_t whysz) {
    if (n >= 6 && !memcmp(b, "bplist", 6)) return bp_read(b, n, root, why, whysz);
    size_t k = n >= 3 && !memcmp(b, "\xef\xbb\xbf", 3) ? 3 : 0;
    while (k < n && (b[k] == ' ' || b[k] == '\t' || b[k] == '\n' || b[k] == '\r')) k++;
    if (k < n && b[k] == '<') return vd_xmlplist_read(b, n, root, why, whysz);
    return ap_read(b, n, root, why, whysz);
}

/* The value of KEY in DICT, its last entry as CoreFoundation keeps it, or NULL. */
static BpNode *last_get(const BpNode *dict, const char *key) {
    BpNode *v = NULL;
    size_t kl = strlen(key);
    for (size_t i = 0; i < bp_count(dict); i++) {
        size_t l;
        const uint8_t *k = bp_bytes(bp_key_at(dict, i), &l);
        if (l == kl && !memcmp(k, key, l)) v = bp_value_at(dict, i);
    }
    return v;
}

/* A string node's text, NULL when it is not a string or holds NUL. */
static const char *string_of(const BpNode *v) {
    size_t l;
    const char *s = v && bp_type(v) == BP_STRING ? (const char *)bp_bytes(v, &l) : NULL;
    return s && strlen(s) == l ? s : NULL;
}

static vd_finding *add(vd_ctx *c, const char *address, const char *check, const char *subject, vd_severity sev) {
    return vd_add(c->fs, address, check, subject, sev);
}

static int by_arch(vd_ctx *c, const char *address, const BpNode *a) {
    int strings = bp_type(a) == BP_DICT;
    for (size_t i = 0; strings && i < bp_count(a); i++) strings = string_of(bp_value_at(a, i)) != NULL;
    if (!strings)
        return add(c, address, "info-plist", "LSMinimumSystemVersionByArchitecture is not a dictionary of strings", VD_NOTE) ? 0 : 4;
    const char *v = string_of(last_get(a, "x86_64"));
    uint32_t ver;
    if (!v) return 0;
    if (ms_parse_version(v, &ver, NULL) != 0)
        return add(c, address, "info-plist", "LSMinimumSystemVersionByArchitecture x86_64 is not a version", VD_NOTE) ? 0 : 4;
    if (ver <= LAST_10_9) return 0;
    char *subject = fmt2("LSMinimumSystemVersionByArchitecture x86_64 ", v);
    vd_finding *f = subject ? add(c, address, "info-plist", subject, VD_NOTE) : NULL;
    free(subject);
    return !f || vd_ev_str(f, "value", v) ? 4 : 0;
}

static int addr_cmp(const void *a, const void *b) {
    const vd_member *const *x = a, *const *y = b;
    return strcmp((*x)->address, (*y)->address);
}

/* A bundle's executable, Contents/MacOS/<CFBundleExecutable> beside the Info.plist at ADDRESS, that is a link with a
 * problem: that link's note becomes this blocker. */
static int bundle_executable(vd_ctx *c, const vd_member **sorted, const char *address, const BpNode *root) {
    static const char contents[] = "/Contents/";
    const char *e = string_of(last_get(root, "CFBundleExecutable"));
    size_t dl = (size_t)(base_name(address) - address), cl = sizeof contents - 1;   /* through Contents/ */
    if (!e || !*e || strchr(e, '/') || dl <= cl || strncmp(address + dl - cl, contents, cl)) return 0;
    size_t n = dl + 6 + strlen(e) + 1;
    char *x = malloc(n);
    if (!x) return 4;
    snprintf(x, n, "%.*sMacOS/%s", (int)dl, address, e);
    vd_member key;
    key.address = x;
    const vd_member *kp = &key, **hit = bsearch(&kp, sorted, c->inv->n, sizeof *sorted, addr_cmp);
    free(x);
    if (!hit || (*hit)->kind != MW_LINK || !(*hit)->problem || c->promoted[*hit - c->inv->m]) return 0;   /* once */
    c->promoted[*hit - c->inv->m] = 1;
    vd_finding *f = add(c, (*hit)->address, "examined", "the bundle's executable", VD_BLOCKER);
    return !f || vd_ev_str(f, "problem", (*hit)->problem) || vd_remedy(f, VD_R_NONE_KNOWN, NONE_KNOWN, 0) ? 4 : 0;
}

int vd_bundle_plist(const vd_inventory *inv, vd_lookup *l, size_t mi, size_t *from, const char **why) {
    const vd_member *m = &inv->m[mi];
    *from = VD_NONE;
    *why = NULL;
    if (m->in_ar || vd_bundle_out_of_scope(m->address) || !vd_info_plist_entry(inv, mi)) return 0;
    if (m->kind != MW_LINK) {
        if (m->problem) return 0;   /* the walk could not read it: vd_check_examined blocks it */
        if (m->kind != MW_OPAQUE || !m->staged) { *why = "it is not a property list"; return 2; }
        *from = mi;
        return 1;
    }
    char *name = vd_lookup_name(l, mi), *file = NULL;
    size_t tm = VD_NONE;
    int folded = 0;
    if (!name) { *why = "its link cannot be placed"; return 2; }
    int r = vd_lookup_fn(l, name, &file);
    free(file);
    if (r >= 0 && !vd_lookup_seen(l, name, &tm, &folded)) tm = VD_NONE;
    free(name);
    if (r < 0) return -1;
    if (r == MLD_LOOKUP_OUTSIDE) *why = "its link leaves the input";
    else if (r == MLD_LOOKUP_CYCLE) *why = "its link is a cycle";
    else if (tm == VD_NONE) *why = "its link ends at nothing in the input";
    else if (inv->m[tm].kind != MW_OPAQUE || !inv->m[tm].staged || inv->m[tm].problem)
        *why = "its link ends at a member not read as a property list";
    if (*why) return 2;
    *from = tm;
    return 1;
}

static int info_plist_read(vd_ctx *c, const vd_member **sorted, size_t mi, size_t from) {
    const vd_member *m = &c->inv->m[mi];
    uint8_t *b;
    size_t n = 0;
    int r = read_staged(c->inv->m[from].staged, &b, &n);
    if (r < 0) return said_stage();
    if (r > 0) return vd_not_examined(c, m->address, "info-plist", "larger than 64 MiB");
    BpNode *root;
    char why[256];
    r = read_plist(b, n, &root, why, sizeof why);
    free(b);
    if (r) return !strcmp(why, "out of memory") ? 4 : vd_not_examined(c, m->address, "info-plist", why);
    if (bp_type(root) != BP_DICT) { bp_free(root); return vd_not_examined(c, m->address, "info-plist", "the property list is not a dictionary"); }
    int rc = bundle_executable(c, sorted, m->address, root);
    BpNode *v = last_get(root, "LSMinimumSystemVersion"), *a = last_get(root, "LSMinimumSystemVersionByArchitecture");
    const char *s = string_of(v);
    uint32_t ver = 0;
    if (rc) ;
    else if (v && bp_type(v) != BP_STRING) rc = vd_not_examined(c, m->address, "info-plist", "LSMinimumSystemVersion is not a string");
    else if (v && (!s || ms_parse_version(s, &ver, NULL) != 0))
        rc = vd_not_examined(c, m->address, "info-plist", "LSMinimumSystemVersion is not a version");
    else if (v && ver > LAST_10_9) {
        char *subject = fmt2("LSMinimumSystemVersion ", s);
        vd_finding *f = subject ? add(c, m->address, "info-plist", subject, VD_BLOCKER) : NULL;
        free(subject);
        rc = !f || vd_ev_str(f, "value", s) || vd_remedy(f, VD_R_NONE_KNOWN, PLIST_REMEDY, 0) ? 4 : 0;
    }
    if (!rc && a) rc = by_arch(c, m->address, a);
    bp_free(root);
    return rc;
}

/* The Info.plist entry MI, its bytes read from member FROM: each finding at MI names FROM when it is another. */
static int info_plist(vd_ctx *c, const vd_member **sorted, size_t mi, size_t from) {
    size_t n0 = vd_findings_n(c->fs);
    int rc = info_plist_read(c, sorted, mi, from);
    for (size_t i = n0; !rc && from != mi && i < vd_findings_n(c->fs); i++) {
        vd_finding *f = vd_finding_edit(c->fs, i);
        if (!strcmp(f->address, c->inv->m[mi].address) && vd_ev_str(f, "target", c->inv->m[from].address)) rc = 4;
    }
    return rc;
}

/* Whether member M is an executable image the load graph can read. */
static int main_image(const vd_member *m) {
    return !m->problem && (m->kind == MW_MACHO || m->kind == MW_FAT) && !m->in_ar && m->filetype == 0x2 &&
           (m->staged || m->img[0].graph_copy);
}

size_t vd_bundle_main(const vd_ctx *c, vd_lookup *l, const char *b, size_t bl, size_t *disagree) {
    const vd_inventory *inv = c->inv;
    static const char macos[] = "/Contents/MacOS/";
    size_t ml = sizeof macos - 1, only = VD_NONE, nexec = 0, ncand = 0;
    char *first = NULL;   /* the first candidate's executable, "" when it names none */
    int unreadable = 0;
    *disagree = VD_NONE;
    for (size_t i = 0; i < inv->n; i++) {
        const vd_member *m = &inv->m[i];
        if (strncmp(m->address, b, bl)) continue;
        const char *r = m->address + bl;
        size_t from;
        const char *unread;
        int in_contents = !strncmp(r, "/Contents/", 10) && !strpbrk(r + 10, "/!");
        int p = in_contents ? vd_bundle_plist(inv, l, i, &from, &unread) : 0;
        if (p < 0 || p == 2) unreadable = 1;
        if (p == 1) {
            uint8_t *buf;
            size_t n = 0;
            BpNode *root;
            char why[256];
            if (read_staged(inv->m[from].staged, &buf, &n) != 0) { unreadable = 1; continue; }
            int bad = read_plist(buf, n, &root, why, sizeof why);
            free(buf);
            if (bad) { unreadable = 1; continue; }
            const char *e = bp_type(root) == BP_DICT ? string_of(last_get(root, "CFBundleExecutable")) : NULL;
            if (!e || !*e || strchr(e, '/')) e = "";
            if (!ncand++) {
                if (!(first = strdup(e))) unreadable = 1;
            } else if (first && strcmp(first, e) && *disagree == VD_NONE) {
                *disagree = i;
            }
            bp_free(root);
        } else if (!strncmp(r, macos, ml) && !strchr(r + ml, '/') && main_image(m)) {
            only = i;
            nexec++;
        }
    }
    size_t mx = VD_NONE;
    if (unreadable || *disagree != VD_NONE) ;
    else if (first && *first) {
        for (size_t j = 0; j < inv->n && mx == VD_NONE; j++) {
            const char *a = inv->m[j].address;
            if (!strncmp(a, b, bl) && !strncmp(a + bl, macos, ml) && !strcmp(a + bl + ml, first))
                mx = main_image(&inv->m[j]) ? j : VD_NONE;
        }
    } else if (nexec == 1) mx = only;
    free(first);
    return mx;
}

int vd_plist_dyld_env(const vd_member *m) {
    uint8_t *buf;
    size_t n = 0;
    BpNode *root;
    char why[256];
    if (!m->staged || read_staged(m->staged, &buf, &n) != 0) return -1;
    int bad = read_plist(buf, n, &root, why, sizeof why), r = 0;
    free(buf);
    if (bad) return -1;
    const BpNode *env = bp_type(root) == BP_DICT ? last_get(root, "LSEnvironment") : NULL;
    for (size_t i = 0; env && bp_type(env) == BP_DICT && i < bp_count(env) && !r; i++) {
        size_t l;
        const uint8_t *k = bp_bytes(bp_key_at(env, i), &l);
        r = k && l >= 5 && !memcmp(k, "DYLD_", 5);
    }
    bp_free(root);
    return r;
}

/* ---- Electron ---- */

typedef struct { char *bundle; char **found; size_t nfound; size_t images, resources; } eapp;
typedef struct { eapp *v; size_t n; } eapps;

static eapp *app_of(eapps *e, const char *bundle, size_t bl) {
    for (size_t k = 0; k < e->n; k++)
        if (strlen(e->v[k].bundle) == bl && !strncmp(e->v[k].bundle, bundle, bl)) return &e->v[k];
    eapp *v = realloc(e->v, (e->n + 1) * sizeof *v);
    if (!v) return NULL;
    e->v = v;
    memset(&v[e->n], 0, sizeof *v);
    if (!(v[e->n].bundle = dup_n(bundle, bl))) return NULL;
    return &v[e->n++];
}

static int found(eapp *a, const char *s, size_t l) {
    for (size_t k = 0; k < a->nfound; k++)
        if (strlen(a->found[k]) == l && !strncmp(a->found[k], s, l)) return 0;
    char **v = realloc(a->found, (a->nfound + 1) * sizeof *v);
    if (!v) return -1;
    a->found = v;
    if (!(v[a->nfound] = dup_n(s, l))) return -1;
    a->nfound++;
    return 0;
}

static int str_cmp(const void *a, const void *b) { return strcmp(*(char *const *)a, *(char *const *)b); }

/* The bundle an app.asar at ADDRESS belongs to: the outermost directory holding a Contents it lies in, else the
 * directory or container it is in, else itself. Its length. */
static size_t asar_bundle(const char *address) {
    const char *p = strstr(address, "/Contents/");
    if (p && p != address) return (size_t)(p - address);
    const char *b = base_name(address);
    return b > address ? (size_t)(b - address - 1) : strlen(address);
}

static int electron(vd_ctx *c) {
    const vd_inventory *inv = c->inv;
    eapps e = { NULL, 0 };
    int rc = 0;
    for (size_t i = 0; i < inv->n && !rc; i++) {
        const vd_member *m = &inv->m[i];
        const char *a = m->address, *p = strstr(a, VD_ELECTRON_FRAMEWORK);
        char end = p ? p[sizeof VD_ELECTRON_FRAMEWORK - 1] : 0;
        eapp *x;
        if (p && p != a && (!end || end == '/')) {
            size_t bl = (size_t)(p - a);
            if (!(x = app_of(&e, a, bl)) || found(x, a, bl + sizeof VD_ELECTRON_FRAMEWORK - 1)) rc = 4;
        }
        if (!rc && !m->electron && !strcmp(base_name(a), "app.asar")) {
            if (!(x = app_of(&e, a, asar_bundle(a))) || found(x, a, strlen(a))) rc = 4;
        }
        if (!rc && m->electron) {
            if (!(x = app_of(&e, a, m->electron))) { rc = 4; break; }
            if ((m->kind == MW_MACHO || m->kind == MW_FAT) && !m->in_ar && m->filetype != 0x1 && m->filetype != 0xa &&
                m->filetype != 0xb)
                x->images++;
            else if (vd_resource_kind(inv, i)) x->resources++;
        }
    }
    for (size_t k = 0; k < e.n && !rc; k++) {
        eapp *x = &e.v[k];
        char num[24];
        if (x->nfound) {
            qsort(x->found, x->nfound, sizeof *x->found, str_cmp);
            vd_finding *f = add(c, x->bundle, "electron", "Electron app", VD_BLOCKER);
            if (!f || vd_ev_list(f, "found", (const char *const *)x->found, x->nfound) ||
                vd_remedy(f, VD_R_NONE_KNOWN, ELECTRON_REMEDY, 0))
                rc = 4;
        }
        if (!rc && x->images + x->resources) {
            vd_finding *f = add(c, x->bundle, "electron", "the Electron runtime, not judged member by member", VD_NOTE);
            snprintf(num, sizeof num, "%zu", x->images);
            if (!f || vd_ev_str(f, "images", num)) rc = 4;
            snprintf(num, sizeof num, "%zu", x->resources);
            if (!rc && vd_ev_str(f, "resources", num)) rc = 4;
        }
    }
    for (size_t k = 0; k < e.n; k++) {
        for (size_t j = 0; j < e.v[k].nfound; j++) free(e.v[k].found[j]);
        free(e.v[k].found);
        free(e.v[k].bundle);
    }
    free(e.v);
    return rc;
}

/* ---- nibs ---- */

/* Root R's nib tree: each file it links, a nib's part, and each directory, by the path relative to the root that its
 * address has and the path it has in the tree. Names in the tree are its own (dK, fI) but for the suffixes .nib and
 * .storyboardc, which drydock-resources reads, and a nib directory's keyedobjects.nib and keyedobjects-NNN.nib. */
typedef struct { size_t mi; char *path; } nfile;
typedef struct { char *rel, *path; } ndir;
typedef struct { nfile *f; size_t nf; ndir *d; size_t nd; size_t *bins; size_t nb; const char *prefix; } nplan;

static void plan_free(nplan *p) {
    for (size_t i = 0; i < p->nf; i++) free(p->f[i].path);
    for (size_t i = 0; i < p->nd; i++) { free(p->d[i].rel); free(p->d[i].path); }
    free(p->f);
    free(p->d);
    free(p->bins);
    memset(p, 0, sizeof *p);
}

static int ends(const char *s, size_t l, const char *suf) {
    size_t k = strlen(suf);
    return l > k && !memcmp(s + l - k, suf, k);
}

/* keyedobjects-NNN.nib, as drydock-resources picks a nib directory's variant. */
static int variant(const char *s, size_t l) {
    if (l < 18 || l > 64 || strncmp(s, "keyedobjects-", 13) || !ends(s, l, ".nib")) return 0;
    for (size_t i = 13; i < l - 4; i++)
        if (s[i] < '0' || s[i] > '9') return 0;
    return 1;
}

static char *child_path(const char *dir, const char *name) {
    if (!dir) return fmt2("", name);
    size_t n = strlen(dir) + strlen(name) + 2;
    char *p = malloc(n);
    if (p) snprintf(p, n, "%s/%s", dir, name);
    return p;
}

/* The tree path of the directory REL[0..L), made when new. NULL out of memory. */
static const char *plan_dir(nplan *p, const char *rel, size_t l, const char *parent) {
    for (size_t k = 0; k < p->nd; k++)
        if (strlen(p->d[k].rel) == l && !strncmp(p->d[k].rel, rel, l)) return p->d[k].path;
    const char *comp = rel + l;
    while (comp > rel && comp[-1] != '/') comp--;
    size_t cl = (size_t)(rel + l - comp);
    char name[48];
    snprintf(name, sizeof name, "d%zu%s", p->nd, ends(comp, cl, ".nib") ? ".nib" : ends(comp, cl, ".storyboardc") ? ".storyboardc" : "");
    ndir *v = realloc(p->d, (p->nd + 1) * sizeof *v);
    if (!v) return NULL;
    p->d = v;
    v[p->nd].rel = dup_n(rel, l);
    v[p->nd].path = child_path(parent, name);
    if (!v[p->nd].rel || !v[p->nd].path) { free(v[p->nd].rel); free(v[p->nd].path); return NULL; }
    return v[p->nd++].path;
}

static int plan_root(const vd_inventory *inv, size_t root, nplan *p) {
    memset(p, 0, sizeof *p);
    p->prefix = root < inv->nroots ? inv->roots[root].address_prefix : "";
    size_t pl = strlen(p->prefix);
    for (size_t i = 0; i < inv->n; i++) {
        const vd_member *m = &inv->m[i];
        if (m->root != root) continue;
        if ((m->kind == MW_MACHO || m->kind == MW_FAT) && m->staged) {
            size_t *b = realloc(p->bins, (p->nb + 1) * sizeof *b);
            if (!b) goto oom;
            p->bins = b;
            b[p->nb++] = i;
        }
        if (m->electron || vd_resource_kind(inv, i) != VD_RES_NIB || strncmp(m->address, p->prefix, pl)) continue;
        const char *rel = m->address + pl, *dir = NULL, *comp = rel;
        size_t parent_nib = 0;
        for (const char *s = strchr(rel, '/'); s; s = strchr(s + 1, '/')) {
            dir = plan_dir(p, rel, (size_t)(s - rel), dir);
            if (!dir) goto oom;
            parent_nib = ends(comp, (size_t)(s - comp), ".nib");
            comp = s + 1;
        }
        size_t cl = strlen(comp);
        char name[80];
        if (parent_nib && ((cl == 16 && !strcmp(comp, "keyedobjects.nib")) || variant(comp, cl))) snprintf(name, sizeof name, "%s", comp);
        else snprintf(name, sizeof name, "f%zu%s", i, ends(comp, cl, ".nib") ? ".nib" : "");
        nfile *f = realloc(p->f, (p->nf + 1) * sizeof *f);
        if (!f) goto oom;
        p->f = f;
        if (!(f[p->nf].path = child_path(dir, name))) goto oom;
        f[p->nf++].mi = i;
    }
    return 0;
oom:
    plan_free(p);
    return 4;
}

/* The address a report's nib path names: a file's member, or a directory's, NULL when the plan has neither. *own set to
 * the address when it was made here, to free. */
static const char *plan_address(const vd_inventory *inv, const nplan *p, const char *path, char **own) {
    *own = NULL;
    for (size_t i = 0; i < p->nf; i++)
        if (!strcmp(p->f[i].path, path)) return inv->m[p->f[i].mi].address;
    for (size_t i = 0; i < p->nd; i++)
        if (!strcmp(p->d[i].path, path)) return *own = fmt2(p->prefix, p->d[i].rel);
    return NULL;
}

static const char *jstr(const json_t *o, const char *k) {
    json_t *v = json_object_get(o, k);
    return json_is_string(v) ? json_string_value(v) : NULL;
}

/* 1 when X is a finding of a kind and severity check reports and at a nib of the plan, *blocks when it blocks. */
static int known_finding(const vd_inventory *inv, const nplan *p, const json_t *x, int *blocks) {
    const char *kind = json_is_object(x) ? jstr(x, "kind") : NULL, *nib = kind ? jstr(x, "nib") : NULL;
    const char *sev = nib ? jstr(x, "severity") : NULL, *own;
    char *mine;
    if (!sev || !jstr(x, "item") || !rf_kind_known(kind) || !json_is_null(json_object_get(x, "deviation"))) return 0;
    if (strcmp(sev, "will-adapt") && strcmp(sev, "finding") && strcmp(sev, "blocks-write")) return 0;
    own = plan_address(inv, p, nib, &mine);
    free(mine);
    *blocks = strcmp(sev, "will-adapt") != 0;
    return own != NULL;
}

/* The storyboard finding among FS whose .storyboardc holds the nib at NIB, or NULL. */
static const char *storyboard_of(const json_t *fs, const char *nib) {
    size_t i, l;
    json_t *x;
    json_array_foreach(fs, i, x) {
        const char *k = jstr(x, "kind"), *at = jstr(x, "nib");
        if (k && at && !strcmp(k, "storyboard") && (l = strlen(at)) && !strncmp(nib, at, l) && nib[l] == '/') return at;
    }
    return NULL;
}

/* A finding at its nib. One in a .storyboardc's nib when the storyboard itself blocks, as 10.9 loads none of its nibs,
 * is speculative, citing that blocker. */
static int nib_finding(vd_ctx *c, const nplan *p, const json_t *fs, const json_t *x) {
    const char *kind = jstr(x, "kind"), *item = jstr(x, "item"), *sev = jstr(x, "severity"), *sb = storyboard_of(fs, jstr(x, "nib"));
    char *mine, *sb_mine = NULL, *subject = malloc(strlen(kind) + strlen(item) + 2);
    const char *addr = plan_address(c->inv, p, jstr(x, "nib"), &mine), *sb_addr = sb ? plan_address(c->inv, p, sb, &sb_mine) : NULL;
    if (!subject) { free(mine); free(sb_mine); return 4; }
    snprintf(subject, strlen(kind) + strlen(item) + 2, "%s %s", kind, item);
    vd_finding *f = add(c, addr, "nibs", subject, sb_addr ? VD_SPECULATIVE : VD_BLOCKER);
    free(subject);
    free(mine);
    int bad = !f || vd_ev_str(f, "severity", sev) || (sb_addr && vd_ev_str(f, "storyboard_finding_at", sb_addr));
    free(sb_mine);
    if (bad) return 4;
    int archive = !strcmp(kind, "nibarchive-format");
    if (archive || !strcmp(sev, "will-adapt"))
        return vd_remedy(f, VD_R_TOOL, archive ? CONVERT_ARCHIVE : CONVERT_ADAPT, 0) || vd_remedy_tool(f, "drydock-resources convert") ? 4 : 0;
    return vd_remedy(f, VD_R_NONE_KNOWN, NIB_NONE_KNOWN, 0) ? 4 : 0;
}

static const char *refusal(int st, char buf[64]) {
    if (WIFSIGNALED(st)) return "drydock-resources was stopped by a signal";
    if (!WIFEXITED(st)) return "drydock-resources did not finish";
    int code = WEXITSTATUS(st);
    if (code == 2) return "drydock-resources refused its arguments";
    if (code == 4) return "drydock-resources could not read every nib";
    if (code != 0 && code != 1) {
        snprintf(buf, 64, "drydock-resources exited %d", code);
        return buf;
    }
    return NULL;
}

int vd_resources_ingest(vd_ctx *c, size_t root, int wait_status, const char *report_path) {
    int e = errno;
    if (wait_status == -1 || (WIFEXITED(wait_status) && WEXITSTATUS(wait_status) == SETUP_FAILED)) {
        fprintf(stderr, "drydock-verdict: cannot run the nib check in the stage%s%s\n", wait_status == -1 ? ": " : "",
                wait_status == -1 ? strerror(e) : "");
        return VD_SAID;
    }
    nplan p;
    if (plan_root(c->inv, root, &p)) return 4;
    char buf[64];
    const char *why = refusal(wait_status, buf);
    json_t *r = NULL, *fs = NULL, *x;
    struct stat st;
    size_t i, blocking = 0;
    if (!why) {
        json_error_t err;
        r = stat(report_path, &st) == 0 && (uint64_t)st.st_size <= READ_MAX ? json_load_file(report_path, 0, &err) : NULL;
        fs = r ? json_object_get(r, "findings") : NULL;
        if (!json_is_array(fs)) why = "its report cannot be read";
    }
    json_array_foreach(why ? NULL : fs, i, x) {
        int blocks = 0;
        if (!known_finding(c->inv, &p, x, &blocks)) { why = "its report holds a finding this build does not know"; break; }
        blocking += (size_t)blocks;
    }
    if (!why && (WEXITSTATUS(wait_status) == 1) != (blocking > 0)) why = "its report does not match its exit status";
    int rc = 0;
    for (i = 0; why && i < p.nf && !rc; i++) rc = vd_not_examined(c, c->inv->m[p.f[i].mi].address, "nibs", why);
    json_array_foreach(why ? NULL : fs, i, x)
        if (!rc) rc = nib_finding(c, &p, fs, x);
    json_decref(r);
    plan_free(&p);
    return rc;
}

static int dir_ok(const char *path) {
    struct stat st;
    return path && stat(path, &st) == 0 && S_ISDIR(st.st_mode);
}

/* Makes the tree for P at TOP, runs drydock-resources check over it, reads its report back, and removes it all. */
static int check_root(vd_ctx *c, size_t root, const nplan *p) {
    const vd_inventory *inv = c->inv;
    char name[48];
    snprintf(name, sizeof name, "/res-%zu", root);
    char *top = fmt2(inv->stage, name), *report = top ? fmt2(top, ".json") : NULL, *out = top ? fmt2(top, ".out") : NULL;
    char *cont = top ? fmt2(top, "/Contents") : NULL, *fw = cont ? fmt2(cont, "/Frameworks") : NULL;
    char **made = calloc(p->nf + p->nb + 1, sizeof *made), **dirs = calloc(p->nd + 1, sizeof *dirs);
    size_t nmade = 0, ndirs = 0;
    int rc = 0, said = 0, top_made = 0, cont_made = 0, fw_made = 0;
    if (!top || !report || !out || !cont || !fw || !made || !dirs) rc = 4;
    if (!rc && !(top_made = mkdir(top, 0700) == 0)) said = 1;
    if (!rc && !said && !(cont_made = mkdir(cont, 0700) == 0)) said = 1;
    if (!rc && !said && !(fw_made = mkdir(fw, 0700) == 0)) said = 1;
    for (size_t k = 0; k < p->nd && !rc && !said; k++) {
        if (!(dirs[ndirs] = child_path(top, p->d[k].path))) { rc = 4; break; }
        if (mkdir(dirs[ndirs], 0700) != 0) { free(dirs[ndirs]); dirs[ndirs] = NULL; said = 1; break; }
        ndirs++;
    }
    for (size_t k = 0; k < p->nf + p->nb && !rc && !said; k++) {
        char bin[40];
        const vd_member *m = &inv->m[k < p->nf ? p->f[k].mi : p->bins[k - p->nf]];
        if (k >= p->nf) snprintf(bin, sizeof bin, "b%zu", p->bins[k - p->nf]);
        if (!(made[nmade] = child_path(k < p->nf ? top : fw, k < p->nf ? p->f[k].path : bin))) { rc = 4; break; }
        if (link(m->staged, made[nmade]) != 0) { free(made[nmade]); made[nmade] = NULL; said = 1; break; }
        nmade++;
    }
    if (said) {
        fprintf(stderr, "drydock-verdict: cannot write the stage: %s\n", strerror(errno));
        rc = VD_SAID;
    }
    if (!rc) {
        char *argv[] = { "drydock-resources", "check", "--references", (char *)c->references, "--resource-references",
                         (char *)c->resource_references, "--report", report, top, NULL };
        int st = vd_child_run(resources_main, (int)(sizeof argv / sizeof *argv) - 1, argv, out);
        rc = vd_resources_ingest(c, root, st, report);
    }
    if (report) unlink(report);
    if (out) unlink(out);
    for (size_t k = 0; k < nmade; k++) { unlink(made[k]); free(made[k]); }
    for (size_t k = ndirs; k-- > 0;) { rmdir(dirs[k]); free(dirs[k]); }
    if (fw_made) rmdir(fw);
    if (cont_made) rmdir(cont);
    if (top_made) rmdir(top);
    free(made); free(dirs); free(fw); free(cont); free(out); free(report); free(top);
    return rc;
}

static int nibs(vd_ctx *c) {
    const vd_inventory *inv = c->inv;
    for (size_t r = 0; r < inv->nroots; r++) {
        nplan p;
        if (plan_root(inv, r, &p)) return 4;
        int rc = 0;
        if (p.nf && (!dir_ok(c->references) || !dir_ok(c->resource_references))) {
            fprintf(stderr, "drydock-verdict: cannot check the nibs: %s is not a reference set that can be read; name the "
                            "Objective-C one with --references and drydock-resources' with --resource-references\n",
                    !dir_ok(c->references) ? (c->references ? c->references : "(none found)")
                                           : (c->resource_references ? c->resource_references : "(none found)"));
            rc = VD_SAID;
        } else if (p.nf)
            rc = check_root(c, r, &p);
        plan_free(&p);
        if (rc) return rc;
    }
    return 0;
}

int vd_check_members(vd_ctx *c) {
    const vd_inventory *inv = c->inv;
    const vd_member **sorted = malloc((inv->n ? inv->n : 1) * sizeof *sorted);
    vd_lookup *l = NULL;
    int rc = 0;
    free(c->promoted);
    if (!sorted || !(c->promoted = calloc(inv->n ? inv->n : 1, 1)) || vd_lookup_new(inv, &l) != 0) {
        free(sorted);
        vd_lookup_free(l);
        return 4;
    }
    for (size_t i = 0; i < inv->n; i++) sorted[i] = &inv->m[i];
    qsort(sorted, inv->n, sizeof *sorted, addr_cmp);
    for (size_t i = 0; i < inv->n && !rc; i++) {
        const vd_member *m = &inv->m[i];
        size_t from;
        const char *why;
        if (m->electron) continue;
        int p = vd_bundle_plist(inv, l, i, &from, &why);
        if (p < 0) rc = 4;
        else if (p == 1) rc = info_plist(c, sorted, i, from);
        else if (p == 2) {
            if (m->kind == MW_LINK) c->promoted[i] = 1;   /* the link's note becomes this blocker */
            rc = vd_not_examined(c, m->address, "info-plist", why);
        } else if (vd_resource_kind(inv, i) == VD_RES_CAR &&
                   !add(c, m->address, "assets-car", "not checked: no check exists yet", VD_NOTE))
            rc = 4;
    }
    free(sorted);
    vd_lookup_free(l);
    if (!rc) rc = electron(c);
    if (!rc) rc = nibs(c);
    return rc;
}
