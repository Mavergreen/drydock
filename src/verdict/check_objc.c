/* Check 8: drydock-objc's strict analysis of each staged image, in a forked child, and its report read back. */
/* platform: realpath and strdup under -std=c99: _XOPEN_SOURCE on glibc, _DARWIN_C_SOURCE keeps the rest visible on
 * a Mac */
#define _XOPEN_SOURCE 700
#define _DARWIN_C_SOURCE
#include "checks.h"
#include "child.h"
#include "jcs.h"
#include "objc/json.h"

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

#ifndef DRYDOCK_OBJC_ANALYZER_ID
#error "DRYDOCK_OBJC_ANALYZER_ID is computed by CMakeLists.txt"
#endif

int objc_compat_main(int argc, char **argv);

#define REPORT_MAX ((size_t)256 << 20)
/* objc_fail formats a detail into 1024 bytes: one this long may have been cut, anywhere, a host path included. */
#define DETAIL_CUT 1023

/* What check 8 writes in the stage, beside the staged images: the map, and each run's report and output. */
static const char MAP_NAME[] = "objc-map.tsv";
/* The child's exit when it cannot enter the stage, and vd_child_run's when it cannot set the child up: drydock-objc
 * itself exits 0, 1, 2 or 4. */
#define CHDIR_FAILED 125
#define SETUP_FAILED 127

static const char SEND_REMEDY[] = "no tool here closes an open Objective-C send";
static const char ERROR_REMEDY[] = "drydock-objc could not measure the image";
static const char CONTEXT_REMEDY[] = "the loading host is outside the input; name it with --executable";
static const char OUTSIDE_REMEDY[] = "drydock-objc reads no library outside the input";
static const char MISSING_REMEDY[] = "the loads finding for this library says how to supply it; drydock-verdict then reads it";

typedef struct { char *b; size_t n, cap; int bad; } sbuf;

static void put(sbuf *s, const char *p, size_t n) {
    if (s->bad) return;
    if (s->n + n + 1 > s->cap) {
        size_t cap = (s->n + n + 1) * 2;
        char *b = realloc(s->b, cap);
        if (!b) { s->bad = 1; return; }
        s->b = b;
        s->cap = cap;
    }
    memcpy(s->b + s->n, p, n);
    s->n += n;
    s->b[s->n] = '\0';
}

/* Where in TEXT the first host path starts, the stage's or the reference set's, or NULL; *kind the placeholder that
 * says it. A text drydock-objc cut at DETAIL_CUT bytes may end in part of one. */
static const char *host_path(const vd_ctx *c, const char *text, const char *refs_real, const char **kind) {
    const char *dirs[3] = { c->inv ? c->inv->stage : NULL, refs_real, c->references };
    size_t tl = strlen(text);
    for (const char *p = text; *p; p++)
        for (int k = 0; k < 3; k++) {
            size_t l = dirs[k] ? strlen(dirs[k]) : 0, rest = tl - (size_t)(p - text);
            if (!l || *p != dirs[k][0]) continue;
            if (!strncmp(p, dirs[k], l) || (tl >= DETAIL_CUT && rest < l && !strncmp(p, dirs[k], rest))) {
                *kind = k ? "(references)" : "(stage)";
                return p;
            }
        }
    return NULL;
}

/* TEXT, from drydock-objc's report, with no host path: up to its first one, then "(stage)" or "(references)", and
 * nothing after it, as where drydock-objc cut a text at DETAIL_CUT bytes depends on how long that path is. A text
 * that long with no host path in it is not shown. NULL out of memory. */
static char *scrub(const vd_ctx *c, const char *text, const char *refs_real) {
    const char *kind = NULL, *at = host_path(c, text, refs_real, &kind);
    if (!at) return strdup(strlen(text) >= DETAIL_CUT ? "(cut short by drydock-objc; not shown)" : text);
    size_t n = (size_t)(at - text), kl = strlen(kind);
    char *o = malloc(n + kl + 1);
    if (!o) return NULL;
    memcpy(o, text, n);
    memcpy(o + n, kind, kl + 1);
    return o;
}

static const char *jstr(const json_t *o, const char *k) {
    json_t *v = json_object_get(o, k);
    return json_is_string(v) ? json_string_value(v) : NULL;
}

/* A known verdict that leaves the send open, 0 a known one that closes it, -1 one this build does not know. */
static int open_verdict(const json_t *f) {
    static const char *const closed[] = { "floor-supported", "provided", "guarded" };
    const char *v = json_is_object(f) ? jstr(f, "verdict") : NULL;
    if (!v) return -1;
    if (!strcmp(v, "unsupported") || !strcmp(v, "unresolved") || !strcmp(v, "spi")) return json_object_get(f, "deviation") ? 0 : 1;
    for (size_t i = 0; i < sizeof closed / sizeof *closed; i++)
        if (!strcmp(v, closed[i])) return 0;
    return -1;
}

/* Evidence KEY, TEXT scrubbed, when TEXT is not NULL. 0, or 4 out of memory. */
static int ev(const vd_ctx *c, vd_finding *f, const char *key, const char *text, const char *refs_real) {
    if (!text) return 0;
    char *s = scrub(c, text, refs_real);
    int rc = !s || vd_ev_str(f, key, s) ? 4 : 0;
    free(s);
    return rc;
}

/* A finding of severity SEV whose subject is PARTS, each scrubbed, at ADDRESS. NULL out of memory. */
static vd_finding *add(vd_ctx *c, const char *address, const char *const *parts, size_t n, const char *refs_real, vd_severity sev) {
    sbuf s = { NULL, 0, 0, 0 };
    put(&s, "", 0);
    for (size_t i = 0; i < n && !s.bad; i++) {
        char *p = scrub(c, parts[i], refs_real);
        if (!p) { s.bad = 1; break; }
        put(&s, p, strlen(p));
        free(p);
    }
    vd_finding *f = s.bad ? NULL : vd_add(c->fs, address, "objc", s.b, sev);
    free(s.b);
    return f;
}

static int send_finding(vd_ctx *c, const char *address, const json_t *x, const char *refs_real) {
    const char *sel = jstr(x, "selector"), *recv = jstr(x, "receiver"), *site = jstr(x, "site");
    const char *parts[] = { sel ? sel : "(unknown selector)", recv ? " on " : "", recv ? recv : "", site ? " @" : "",
                            site ? site : "" };
    vd_finding *f = add(c, address, parts, sizeof parts / sizeof *parts, refs_real, VD_BLOCKER);
    if (!f || ev(c, f, "function", jstr(x, "function"), refs_real) || ev(c, f, "proof", jstr(x, "proof"), refs_real) ||
        ev(c, f, "verdict", jstr(x, "verdict"), refs_real) || vd_remedy(f, VD_R_NONE_KNOWN, SEND_REMEDY, 0))
        return 4;
    return 0;
}

/* An error: CODE and the library it is about, from drydock-objc's "dependency", else CODE @ADDRESS. One a dependency
 * map left out of the analysis (outside the input, or loaded in a context the input does not say) is speculative. */
static int error_finding(vd_ctx *c, const char *address, const json_t *x, const char *refs_real) {
    const char *code = jstr(x, "code"), *at = jstr(x, "address"), *dep = jstr(x, "dependency");
    const char *parts[] = { code, dep ? " " : at ? " @" : "", dep ? dep : at ? at : "" };
    int context = !strcmp(code, "unknown-context-dependency"), outside = !strcmp(code, "outside-dependency");
    int missing = dep && !strcmp(code, "missing-dependency");   /* the loads check's blocker at its loader says it first */
    vd_finding *f = add(c, address, parts, sizeof parts / sizeof *parts, refs_real,
                        context || outside || missing ? VD_SPECULATIVE : VD_BLOCKER);
    if (!f || ev(c, f, "detail", jstr(x, "detail"), refs_real)) return 4;
    if (missing)
        return ev(c, f, "loads_finding_at", jstr(x, "loader"), refs_real) || vd_remedy(f, VD_R_TOOL, MISSING_REMEDY, 0) ||
               vd_remedy_tool(f, "drydock-verdict") ? 4 : 0;
    if (context) return vd_remedy(f, VD_R_TOOL, CONTEXT_REMEDY, 0) || vd_remedy_tool(f, "drydock-verdict") ? 4 : 0;
    return vd_remedy(f, VD_R_NONE_KNOWN, outside ? OUTSIDE_REMEDY : ERROR_REMEDY, 0) ? 4 : 0;
}

/* Why the outcome is not one to read findings from, or NULL; the exit status in *code. */
static const char *refusal(int st, int *code, char buf[64]) {
    if (WIFSIGNALED(st)) return "the analysis was stopped by a signal";
    if (!WIFEXITED(st)) return "the analysis did not finish";
    *code = WEXITSTATUS(st);
    if (*code == 2) return "drydock-objc refused its arguments";
    if (*code != 0 && *code != 1 && *code != 4) {
        snprintf(buf, 64, "drydock-objc exited %d", *code);
        return buf;
    }
    return NULL;
}

int vd_objc_ingest(vd_ctx *c, const char *address, int wait_status, const char *report_path) {
    char buf[64];
    int code = 0, e = errno;
    if (wait_status == -1 || (WIFEXITED(wait_status) && (WEXITSTATUS(wait_status) == CHDIR_FAILED || WEXITSTATUS(wait_status) == SETUP_FAILED))) {
        fprintf(stderr, "%s: cannot run the Objective-C analysis in the stage%s%s\n", VD_TOOL(c), wait_status == -1 ? ": " : "",
                wait_status == -1 ? strerror(e) : "");
        return VD_SAID;
    }
    const char *why = refusal(wait_status, &code, buf);
    if (why) return vd_not_examined(c, address, "objc", why);
    ObjcAnalysis *a = objc_analysis_create();
    if (!a) return 4;
    json_t *r = objc_read_json(a, report_path, REPORT_MAX, "report");
    objc_analysis_destroy(a);
    json_t *fs = r ? json_object_get(r, "findings") : NULL, *es = r ? json_object_get(r, "errors") : NULL;
    size_t open = 0, i;
    json_t *x;
    if (!json_is_array(fs) || !json_is_array(es)) why = "its report cannot be read";
    json_array_foreach(why ? NULL : fs, i, x) {
        int o = open_verdict(x);
        if (o < 0) { why = "its report holds a verdict this build does not know"; break; }
        open += (size_t)o;
    }
    json_array_foreach(why ? NULL : es, i, x)
        if (!json_is_object(x) || !jstr(x, "code")) { why = "its report holds a malformed error"; break; }
    if (!why && (code == 0 ? open || json_array_size(es) : code == 1 ? !open : !json_array_size(es)))
        why = "its report does not match its exit status";
    int rc = 0;
    if (why) rc = vd_not_examined(c, address, "objc", why);
    else if (code != 0) {
        char rr[PATH_MAX];
        const char *refs_real = c->references ? realpath(c->references, rr) : NULL;
        json_array_foreach(fs, i, x)   /* at exit 4 too: what was classified before it stopped still blocks */
            if (!rc && open_verdict(x) == 1) rc = send_finding(c, address, x, refs_real);
        json_array_foreach(es, i, x)
            if (!rc) rc = error_finding(c, address, x, refs_real);
    }
    json_decref(r);
    return rc;
}

static const char *g_stage;   /* the child's working directory */

static int objc_in_stage(int argc, char **argv) {
    if (chdir(g_stage) != 0) return CHDIR_FAILED;
    return objc_compat_main(argc, argv);
}

/* The base name of member MI's staged image H, as drydock-objc names it relative to the stage. */
static const char *staged_name(const vd_inventory *inv, size_t mi, int h) {
    const char *p = h ? inv->m[mi].staged_h : inv->m[mi].staged;
    return p ? strrchr(p, '/') + 1 : NULL;
}

/* A field a map line may hold: non-empty UTF-8, no control byte. */
static int map_field(const char *s) {
    if (!*s || !jcs_utf8_valid(s, strlen(s))) return 0;
    for (; *s; s++)
        if ((unsigned char)*s < 0x20 || *s == 0x7f) return 0;
    return 1;
}

/* c->deps as drydock-objc's --dependency-map, PATH. A load whose name a map cannot hold is left out: drydock-objc
 * then says it is unmapped. 0, 4 out of memory, or VD_SAID. */
static int write_map(const vd_ctx *c, const char *path) {
    const vd_inventory *inv = c->inv;
    const vd_deps *d = &c->deps;
    int fd = open(path, O_WRONLY | O_CREAT | O_EXCL, 0600);
    FILE *f = fd < 0 ? NULL : fdopen(fd, "w");
    if (!f && fd >= 0) close(fd);
    if (!f) { fprintf(stderr, "%s: cannot write the stage: %s\n", VD_TOOL(c), strerror(errno)); return VD_SAID; }
    fputs("drydock-objc dependency map 1\n", f);
    for (size_t i = 0; i < inv->n; i++)   /* each staged image, named by its address */
        for (int h = 0; h < 2; h++) {
            const char *file = staged_name(inv, i, h);
            char addr[4096];
            if (!file) continue;
            if (!vd_image_address(inv, i, h, addr, sizeof addr) || !map_field(addr))
                snprintf(addr, sizeof addr, "(an image whose address a map cannot hold)");
            fprintf(f, "image\t%s\t%s\n", file, addr);
        }
    for (size_t i = 0; i < d->n; i++) {
        const vd_dep *x = &d->d[i];
        const char *loader = staged_name(inv, x->loader, x->h), *file = "-";
        int dup = 0;
        if (!loader || !map_field(x->install)) continue;
        for (size_t k = 0; k < i && !dup; k++)
            dup = d->d[k].loader == x->loader && d->d[k].h == x->h && !strcmp(d->d[k].install, x->install);
        if (dup) continue;
        if (!strcmp(x->status, "found") && !(file = staged_name(inv, x->target, 0)) && !(file = staged_name(inv, x->target, 1)))
            continue;
        fprintf(f, "load\t%s\t%s\t%s\t%s\n", loader, x->install, x->status, file);
    }
    if (fflush(f) || ferror(f)) {
        fprintf(stderr, "%s: cannot write the stage: %s\n", VD_TOOL(c), strerror(errno));
        fclose(f);
        return VD_SAID;
    }
    return fclose(f) ? VD_SAID : 0;
}

/* Member MI's image H, analysed from the stage, at ADDR. 0, 4 out of memory, or VD_SAID. */
static int analyse(vd_ctx *c, const char *refs, size_t mi, int h, const char *addr) {
    const vd_inventory *inv = c->inv;
    char report[64], out[64], *rpath, *opath;
    snprintf(report, sizeof report, "objc-%zu%s.json", mi, h ? "h" : "");
    snprintf(out, sizeof out, "objc-%zu%s.out", mi, h ? "h" : "");
    size_t pl = strlen(inv->stage) + sizeof report + 2;
    if (!(rpath = malloc(pl)) || !(opath = malloc(pl))) { free(rpath); return 4; }
    snprintf(rpath, pl, "%s/%s", inv->stage, report);
    snprintf(opath, pl, "%s/%s", inv->stage, out);
    char *argv[] = { "drydock-objc", "--artifact", (char *)staged_name(inv, mi, h), "--root", ".", "--references", (char *)refs,
                     "--report", report, "--dependency-map", (char *)MAP_NAME, "--mode", "strict", "--analyzer-id",
                     DRYDOCK_OBJC_ANALYZER_ID, NULL };
    int st = vd_child_run(objc_in_stage, (int)(sizeof argv / sizeof *argv) - 1, argv, opath);
    int rc = vd_objc_ingest(c, addr, st, rpath);
    unlink(rpath);
    unlink(opath);
    free(rpath);
    free(opath);
    return rc;
}

int vd_check_objc(vd_ctx *c) {
    const vd_inventory *inv = c->inv;
    if (!c->full) return 0;
    char refs[PATH_MAX];
    if (!realpath(c->references, refs)) {   /* the child runs in the stage: the reference set by its absolute path */
        fprintf(stderr, "%s: --references %s: cannot be read: %s\n", VD_TOOL(c), c->references, strerror(errno));
        return VD_SAID;
    }
    size_t ml = strlen(inv->stage) + sizeof MAP_NAME + 1;
    char *map = malloc(ml);
    if (!map) return 4;
    snprintf(map, ml, "%s/%s", inv->stage, MAP_NAME);
    int rc = write_map(c, map);
    g_stage = inv->stage;
    for (size_t i = 0; i < inv->n && !rc; i++) {
        const vd_member *m = &inv->m[i];
        if (m->problem || !vd_is_image(m)) continue;
        if (c->electron_left_out && m->only_electron == VD_EL_YES) continue;
        for (int h = 0; h < 2 && !rc; h++) {
            if (!staged_name(inv, i, h)) continue;
            size_t al = strlen(m->address) + sizeof "!x86_64h";
            char *addr = malloc(al);
            rc = addr && vd_image_address(inv, i, h, addr, al) ? analyse(c, refs, i, h, addr) : 4;
            free(addr);
        }
    }
    unlink(map);
    free(map);
    return rc;
}
