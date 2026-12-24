/* Check 8: drydock-objc's strict analysis of each staged image, in a forked child, and its report read back. */
/* platform: realpath and strdup under -std=c99: _XOPEN_SOURCE on glibc, _DARWIN_C_SOURCE keeps the rest visible on
 * a Mac */
#define _XOPEN_SOURCE 700
#define _DARWIN_C_SOURCE
#include "checks.h"
#include "child.h"
#include "objc/json.h"

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#ifndef DRYDOCK_OBJC_ANALYZER_ID
#error "DRYDOCK_OBJC_ANALYZER_ID is computed by CMakeLists.txt"
#endif

int objc_compat_main(int argc, char **argv);

#define REPORT_MAX ((size_t)256 << 20)
/* objc_fail formats a detail into 1024 bytes: one this long may have been cut, anywhere, a host path included. */
#define DETAIL_CUT 1023

/* drydock-objc reads every path by its real path into PATH_MAX buffers, and says a dependency too long for one is
 * "too long", so its analysis would depend on the stage's length, which is TMPDIR's: images are analysed from a
 * directory of a fixed short name in /tmp instead, whatever TMPDIR is. */
static const char ROOT_TEMPLATE[] = "/tmp/drydock-verdict-objc.XXXXXX";
/* The image sits this deep in it, so a dependency up to eight ".." above the image is looked for in empty directories
 * of the verdict's own, never in /tmp, and is missing on every host. */
static const char DEEP[] = "/d/d/d/d/d/d/d/d";
static char *g_root;   /* that directory's real path, while vd_check_objc runs */

static const char SEND_REMEDY[] = "no tool here closes an open Objective-C send";
static const char ERROR_REMEDY[] = "drydock-objc could not measure the image";

/* The length of a stage file's name at S: what follows the stage directory's '/'. */
static size_t name_len(const char *s) {
    size_t n = 0;
    while (s[n] && (s[n] == '.' || s[n] == '_' || s[n] == '-' || (s[n] >= '0' && s[n] <= '9') ||
                    (s[n] >= 'a' && s[n] <= 'z') || (s[n] >= 'A' && s[n] <= 'Z')))
        n++;
    return n;
}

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

/* TEXT, from drydock-objc's report, with no host path: a staged image's path is said as its address, any other
 * stage path as "(stage)", and the reference set as "(references)". A text drydock-objc may have cut short is not
 * shown at all, as where it was cut depends on how long those paths were. NULL out of memory. */
static char *scrub(const vd_ctx *c, const char *text, const char *refs_real) {
    if (strlen(text) >= DETAIL_CUT) return strdup("(cut short by drydock-objc; not shown)");
    const char *stage = c->inv ? c->inv->stage : NULL;
    const char *dirs[2] = { stage, g_root };
    const char *refs[2] = { refs_real, c->references };
    sbuf s = { NULL, 0, 0, 0 };
    put(&s, "", 0);
    for (const char *p = text; *p && !s.bad;) {
        int hit = 0;
        for (int k = 0; k < 2 && !hit && !s.bad; k++) {
            size_t l = dirs[k] ? strlen(dirs[k]) : 0;
            if (!l || strncmp(p, dirs[k], l) || (p[l] != '/' && p[l])) continue;
            const char *name = p[l] == '/' ? p + l + 1 : p + l;
            size_t nl = name_len(name), hl = (stage ? strlen(stage) : 0) + nl + 2;
            char *host = malloc(hl), addr[PATH_MAX];
            const char *a = NULL;
            if (!host) { s.bad = 1; break; }
            snprintf(host, hl, "%s/%.*s", stage ? stage : "", (int)nl, name);
            if (nl && stage && c->inv->index) a = vd_address_of(c->inv, host, addr, sizeof addr);
            free(host);
            put(&s, a ? a : "(stage)", strlen(a ? a : "(stage)"));
            p = name + nl;
            hit = 1;
        }
        if (hit) continue;
        for (int k = 0; k < 2 && !hit; k++) {
            size_t rl = refs[k] ? strlen(refs[k]) : 0;
            if (rl && !strncmp(p, refs[k], rl)) {
                put(&s, "(references)", 12);
                p += rl;
                hit = 1;
            }
        }
        if (!hit) put(&s, p++, 1);
    }
    if (s.bad) { free(s.b); return NULL; }
    return s.b;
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
    if (!strcmp(v, "unsupported") || !strcmp(v, "unresolved")) return json_object_get(f, "deviation") ? 0 : 1;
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

/* A finding SUBJECT built from PARTS, each scrubbed, at ADDRESS. NULL out of memory. */
static vd_finding *add(vd_ctx *c, const char *address, const char *const *parts, size_t n, const char *refs_real) {
    sbuf s = { NULL, 0, 0, 0 };
    put(&s, "", 0);
    for (size_t i = 0; i < n && !s.bad; i++) {
        char *p = scrub(c, parts[i], refs_real);
        if (!p) { s.bad = 1; break; }
        put(&s, p, strlen(p));
        free(p);
    }
    vd_finding *f = s.bad ? NULL : vd_add(c->fs, address, "objc", s.b, VD_BLOCKER);
    free(s.b);
    return f;
}

static int send_finding(vd_ctx *c, const char *address, const json_t *x, const char *refs_real) {
    const char *sel = jstr(x, "selector"), *recv = jstr(x, "receiver"), *site = jstr(x, "site");
    const char *parts[] = { sel ? sel : "(unknown selector)", recv ? " on " : "", recv ? recv : "", site ? " @" : "",
                            site ? site : "" };
    vd_finding *f = add(c, address, parts, sizeof parts / sizeof *parts, refs_real);
    if (!f || ev(c, f, "function", jstr(x, "function"), refs_real) || ev(c, f, "proof", jstr(x, "proof"), refs_real) ||
        ev(c, f, "verdict", jstr(x, "verdict"), refs_real) || vd_remedy(f, VD_R_NONE_KNOWN, SEND_REMEDY, 0))
        return 4;
    return 0;
}

static int error_finding(vd_ctx *c, const char *address, const json_t *x, const char *refs_real) {
    const char *at = jstr(x, "address");
    const char *parts[] = { jstr(x, "code"), at ? " @" : "", at ? at : "" };
    vd_finding *f = add(c, address, parts, sizeof parts / sizeof *parts, refs_real);
    if (!f || ev(c, f, "detail", jstr(x, "detail"), refs_real) || vd_remedy(f, VD_R_NONE_KNOWN, ERROR_REMEDY, 0)) return 4;
    return 0;
}

/* Why the outcome is not one to read findings from, or NULL; the exit status in *code. */
static const char *refusal(int st, int *code, char buf[64]) {
    if (st == -1) return "the analysis could not be started";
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
    int code = 0;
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
        if (code == 1) {
            json_array_foreach(fs, i, x)
                if (!rc && open_verdict(x) == 1) rc = send_finding(c, address, x, refs_real);
        } else {
            json_array_foreach(es, i, x)
                if (!rc) rc = error_finding(c, address, x, refs_real);
        }
    }
    json_decref(r);
    return rc;
}

/* FROM as TO, a new file: a hard link, or a copy where FROM's file system is another. 0, or -1. */
static int place(const char *from, const char *to) {
    if (link(from, to) == 0) return 0;
    if (errno != EXDEV && errno != EPERM && errno != ENOTSUP) return -1;
    int in = open(from, O_RDONLY), out = in < 0 ? -1 : open(to, O_WRONLY | O_CREAT | O_EXCL, 0600), rc = 0;
    char b[65536];
    ssize_t n;
    if (in < 0 || out < 0) rc = -1;
    while (!rc && (n = read(in, b, sizeof b)) != 0) {
        if (n < 0) { if (errno != EINTR) rc = -1; continue; }
        for (ssize_t w = 0, k; !rc && w < n; w += k > 0 ? k : 0)
            if ((k = write(out, b + w, (size_t)(n - w))) < 0 && errno != EINTR) rc = -1;
    }
    if (in >= 0) close(in);
    if (out >= 0 && close(out) != 0) rc = -1;
    if (rc) unlink(to);
    return rc;
}

/* Member MI's image H, analysed from the root at ADDR. 0, or 4 out of memory. */
static int analyse(vd_ctx *c, size_t mi, int h, const char *addr) {
    const vd_inventory *inv = c->inv;
    const char *staged = h ? inv->m[mi].staged_h : inv->m[mi].staged, *base = strrchr(staged, '/') + 1;
    size_t rl = strlen(g_root) + sizeof DEEP + strlen(base) + 16, ol = strlen(inv->stage) + 48;
    char *artifact = malloc(rl), *report = malloc(rl), *out = malloc(ol);
    int rc = 4;
    if (artifact && report && out) {
        snprintf(artifact, rl, "%s%s/%s", g_root, DEEP, base);
        snprintf(report, rl, "%s/%s.json", g_root, base);
        snprintf(out, ol, "%s/objc-%zu%s.out", inv->stage, mi, h ? "h" : "");
        int st = -1;
        if (place(staged, artifact) == 0) {
            char *argv[] = { "drydock-objc", "--artifact", artifact, "--root", g_root, "--references", (char *)c->references,
                             "--report", report, "--mode", "strict", "--analyzer-id", DRYDOCK_OBJC_ANALYZER_ID, NULL };
            st = vd_child_run(objc_compat_main, (int)(sizeof argv / sizeof *argv) - 1, argv, out);
        }
        rc = vd_objc_ingest(c, addr, st, report);
        unlink(artifact);
        unlink(report);
        unlink(out);
    }
    free(artifact);
    free(report);
    free(out);
    return rc;
}

int vd_check_objc(vd_ctx *c) {
    const vd_inventory *inv = c->inv;
    if (!c->full) return 0;
    char tmpl[sizeof ROOT_TEMPLATE];
    memcpy(tmpl, ROOT_TEMPLATE, sizeof tmpl);
    int made = mkdtemp(tmpl) != NULL;
    g_root = made ? realpath(tmpl, NULL) : NULL;
    int rc = made && !g_root ? 4 : 0;
    char deep[sizeof tmpl + sizeof DEEP];
    for (size_t k = 2; g_root && k <= sizeof DEEP - 1; k += 2) {   /* each "/d" in turn */
        snprintf(deep, sizeof deep, "%s%.*s", tmpl, (int)k, DEEP);
        if (mkdir(deep, 0700) != 0) { free(g_root); g_root = NULL; }
    }
    for (size_t i = 0; i < inv->n && !rc; i++) {
        const vd_member *m = &inv->m[i];
        if (m->problem || !vd_is_image(m)) continue;
        for (int h = 0; h < 2 && !rc; h++) {
            if (!(h ? m->staged_h : m->staged)) continue;
            size_t al = strlen(m->address) + sizeof "!x86_64h";
            char *addr = malloc(al);
            rc = addr && vd_image_address(inv, i, h, addr, al) ? 0 : 4;
            if (!rc) rc = g_root ? analyse(c, i, h, addr) : vd_not_examined(c, addr, "objc", "the analysis could not be started");
            free(addr);
        }
    }
    for (size_t k = sizeof DEEP - 1; made && k >= 2; k -= 2) {
        snprintf(deep, sizeof deep, "%s%.*s", tmpl, (int)k, DEEP);
        rmdir(deep);
    }
    if (made) rmdir(tmpl);
    free(g_root);
    g_root = NULL;
    return rc;
}
