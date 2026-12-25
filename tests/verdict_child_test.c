/*
 * tests/verdict_child_test.c -- the verdict's forked child (vd_child_run), and how one drydock-objc run's wait status
 * and report become findings (vd_objc_ingest): every outcome but a clean report, or the run's own failure, is one `examined` blocker.
 * The same for one drydock-resources check of a root's nibs (vd_resources_ingest): an `examined` blocker at each nib.
 */
/* platform: mkdtemp under -std=c99: _XOPEN_SOURCE on glibc, _DARWIN_C_SOURCE keeps it visible on a Mac */
#define _XOPEN_SOURCE 700
#define _DARWIN_C_SOURCE
#include "verdict/checks.h"
#include "verdict/child.h"

#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

static int fails = 0;
static char dir[512];

static void check(const char *name, int ok, const char *why) {
    if (ok) printf("PASS %s\n", name);
    else { printf("FAIL %s: %s\n", name, why); fails++; }
}

static int killed(int argc, char **argv) { (void)argc; (void)argv; raise(SIGKILL); return 0; }
static int usage2(int argc, char **argv) { (void)argc; printf("out %s\n", argv[1]); fprintf(stderr, "err\n"); return 2; }
static int exits(int argc, char **argv) { (void)argc; return atoi(argv[1]); }

static char *path(const char *name) {
    static char b[4][700];
    static int k;
    char *p = b[k++ % 4];
    snprintf(p, 700, "%s/%s", dir, name);
    return p;
}

static void write_file(const char *name, const char *s) {
    FILE *f = fopen(path(name), "w");
    if (!f || fputs(s, f) < 0 || fclose(f)) { perror(name); exit(1); }
}

static char *slurp(const char *p) {
    static char b[4096];
    FILE *f = fopen(p, "r");
    size_t n = f ? fread(b, 1, sizeof b - 1, f) : 0;
    if (f) fclose(f);
    b[n] = 0;
    return b;
}

/* vd_child_run with its output to a new file NAME; the status is never -1. */
static int run(int (*fn)(int, char **), int argc, char **argv, const char *name) {
    unlink(path(name));
    int st = vd_child_run(fn, argc, argv, path(name));
    if (st == -1) { printf("FAIL %s: vd_child_run gave -1\n", name); fails++; }
    return st;
}

static int status_of(int code) {
    char arg[8], *argv[] = { "exits", arg, NULL };
    snprintf(arg, sizeof arg, "%d", code);
    return run(exits, 2, argv, "status.out");
}

/* Ingests (STATUS, REPORT) at "a.dylib" into fresh findings: N of them, the first copied to *F's fields. */
typedef struct { size_t n; char check[64], subject[512], subject2[512], ev[2048]; vd_severity sev; } got;
static got ingest(int status, const char *report, int *rc) {
    got g;
    memset(&g, 0, sizeof g);
    vd_inventory inv;
    memset(&inv, 0, sizeof inv);
    inv.stage = dir;
    vd_ctx c;
    memset(&c, 0, sizeof c);
    c.inv = &inv;
    c.fs = vd_findings_new();
    c.full = 1;
    c.references = dir;
    *rc = vd_objc_ingest(&c, "a.dylib", status, report);
    g.n = vd_findings_n(c.fs);
    if (g.n) {
        const vd_finding *f = vd_finding_at(c.fs, 0);
        snprintf(g.check, sizeof g.check, "%s", f->check);
        snprintf(g.subject, sizeof g.subject, "%s", f->subject);
        g.sev = f->severity;
        if (g.n > 1) snprintf(g.subject2, sizeof g.subject2, "%s", vd_finding_at(c.fs, 1)->subject);
        for (size_t i = 0; i < f->nev; i++)
            if (!f->ev[i].list) {
                size_t l = strlen(g.ev);
                snprintf(g.ev + l, sizeof g.ev - l, "%s=%s;", f->ev[i].key, f->ev[i].values[0]);
            }
    }
    vd_findings_free(c.fs);
    return g;
}

static void expect_examined(const char *name, int status, const char *report) {
    int rc;
    got g = ingest(status, report, &rc);
    char why[700];
    snprintf(why, sizeof why, "rc %d, %zu findings, first %s/%s", rc, g.n, g.check, g.subject);
    check(name, rc == 0 && g.n == 1 && !strcmp(g.check, "examined") && !strncmp(g.subject, "objc: ", 6) &&
                g.sev == VD_BLOCKER && !strstr(g.subject, dir), why);
}

static const char FINDING_HEAD[] = "{\"findings\": [{\"id\": \"F1\", \"path\": \"m0\", \"site\": \"0x10\", \"function\": \"_go\", "
                                   "\"receiver\": \"NSWorkspace\", \"selector\": \"openURLs:\", ";

int main(void) {
    const char *tmp = getenv("TMPDIR");
    snprintf(dir, sizeof dir, "%s/verdict-child.XXXXXX", tmp && *tmp ? tmp : "/tmp");
    if (!mkdtemp(dir)) { perror("mkdtemp"); return 1; }
    int st;

    char *argv1[] = { "killed", NULL };
    st = run(killed, 1, argv1, "k.out");
    check("child_run: a child that raises SIGKILL is signalled", st != -1 && WIFSIGNALED(st) && WTERMSIG(st) == SIGKILL, "status");
    char *argv2[] = { "usage2", "hello", NULL };
    st = run(usage2, 2, argv2, "u.out");
    check("child_run: one returning 2 exits 2", st != -1 && WIFEXITED(st) && WEXITSTATUS(st) == 2, "status");
    check("child_run: its stdout and stderr go to the file", strstr(slurp(path("u.out")), "out hello") && strstr(slurp(path("u.out")), "err"),
          slurp(path("u.out")));
    check("child_run: an output file that cannot be made is -1", vd_child_run(exits, 1, argv2, "/nonexistent/x.out") == -1, "status");

    write_file("clean.json", "{\"findings\": [], \"errors\": []}");
    expect_examined("ingest: signalled", run(killed, 1, argv1, "k.out"), path("clean.json"));
    for (int k = 0; k < 3; k++) {   /* the run's own failure, said on stderr, never a blocker on the image */
        static const char *const what[] = { "ingest: -1, never started", "ingest: exit 125, the child cannot enter the stage",
                                            "ingest: exit 127, the child cannot be set up" };
        int rc;
        got g = ingest(k == 0 ? -1 : status_of(k == 1 ? 125 : 127), path("clean.json"), &rc);
        check(what[k], rc == VD_SAID && g.n == 0, g.subject);
    }
    expect_examined("ingest: exit 2", status_of(2), path("clean.json"));
    expect_examined("ingest: exit 3", status_of(3), path("clean.json"));
    expect_examined("ingest: exit 4, a missing report", status_of(4), path("missing.json"));
    write_file("cut.json", "{\"errors\":");
    expect_examined("ingest: exit 4, a cut report", status_of(4), path("cut.json"));
    write_file("noerr.json", "{\"findings\": [], \"errors\": []}");
    expect_examined("ingest: exit 4, no errors", status_of(4), path("noerr.json"));
    char b[2048];
    snprintf(b, sizeof b, "%s\"verdict\": \"wobbly\", \"proof\": \"p\"}], \"errors\": []}", FINDING_HEAD);
    write_file("unknown.json", b);
    expect_examined("ingest: exit 1, a finding of unknown verdict", status_of(1), path("unknown.json"));
    snprintf(b, sizeof b, "%s\"verdict\": \"unsupported\", \"proof\": \"p\"}, {\"verdict\": \"wobbly\"}], \"errors\": []}", FINDING_HEAD);
    write_file("unknown2.json", b);
    expect_examined("ingest: exit 1, one good finding then one unknown: nothing of the good one", status_of(1), path("unknown2.json"));
    expect_examined("ingest: exit 1, no open send", status_of(1), path("clean.json"));
    expect_examined("ingest: exit 0, a missing report", status_of(0), path("missing.json"));

    int rc;
    got g = ingest(status_of(0), path("clean.json"), &rc);
    check("ingest: exit 0, a clean report: nothing", rc == 0 && g.n == 0, g.subject);

    snprintf(b, sizeof b, "%s\"verdict\": \"unsupported\", \"proof\": \"absent on 10.9\"}], \"errors\": []}", FINDING_HEAD);
    write_file("open.json", b);
    g = ingest(status_of(1), path("open.json"), &rc);
    check("ingest: exit 1, an open send is an objc blocker", rc == 0 && g.n == 1 && !strcmp(g.check, "objc") &&
          !strcmp(g.subject, "openURLs: on NSWorkspace @0x10") && g.sev == VD_BLOCKER, g.subject);
    check("ingest: its evidence is drydock-objc's classification", !strcmp(g.ev, "function=_go;proof=absent on 10.9;verdict=unsupported;"), g.ev);

    snprintf(b, sizeof b, "%s\"verdict\": \"spi\", \"proof\": \"s\"}], \"errors\": []}", FINDING_HEAD);
    write_file("spi.json", b);
    g = ingest(status_of(1), path("spi.json"), &rc);
    check("ingest: exit 1, an spi send is an objc blocker", rc == 0 && g.n == 1 && !strcmp(g.check, "objc") && g.sev == VD_BLOCKER, g.subject);
    check("ingest: its evidence says spi", !strcmp(g.ev, "function=_go;proof=s;verdict=spi;"), g.ev);
    snprintf(b, sizeof b, "%s\"verdict\": \"spi\", \"proof\": \"s\", \"deviation\": \"X1\"}], \"errors\": []}", FINDING_HEAD);
    write_file("spi-excepted.json", b);
    g = ingest(status_of(0), path("spi-excepted.json"), &rc);
    check("ingest: exit 0, an excepted spi send: nothing", rc == 0 && g.n == 0, g.subject);

    snprintf(b, sizeof b, "%s\"verdict\": \"floor-supported\", \"proof\": \"ok\"}, %s\"verdict\": \"unresolved\", \"proof\": \"q\", "
             "\"deviation\": \"X1\"}], \"errors\": []}", FINDING_HEAD, strchr(FINDING_HEAD, '[') + 1);
    write_file("closed.json", b);
    g = ingest(status_of(0), path("closed.json"), &rc);
    check("ingest: exit 0, closed and excepted sends: nothing", rc == 0 && g.n == 0, g.subject);

    snprintf(b, sizeof b, "{\"findings\": [], \"errors\": [{\"code\": \"escaping-dependency\", \"slice\": \"x86_64\", \"address\": \"0x0\", "
             "\"detail\": \"@rpath/x.dylib: %s/m7 and %s/sub is outside the shipped root, %s/floor.tsv\"}]}", dir, dir, dir);
    write_file("err.json", b);
    g = ingest(status_of(4), path("err.json"), &rc);
    check("ingest: exit 4, an error is an objc blocker, CODE @ADDRESS", rc == 0 && g.n == 1 && !strcmp(g.check, "objc") &&
          !strcmp(g.subject, "escaping-dependency @0x0"), g.subject);
    check("ingest: its detail names no stage or reference path", !strstr(g.ev, dir) && strstr(g.ev, "detail=@rpath/x.dylib: "), g.ev);
    char cut[1100];
    memset(cut, 'x', sizeof cut);
    cut[1023 - strlen(dir) / 2] = 0;
    snprintf(b, sizeof b, "{\"findings\": [], \"errors\": [{\"code\": \"c\", \"address\": \"0x1\", \"detail\": \"%s%.*s\"}]}", cut,
             (int)(strlen(dir) / 2 + 1), dir);
    write_file("long.json", b);
    g = ingest(status_of(4), path("long.json"), &rc);
    char part[64];
    snprintf(part, sizeof part, "%.*s", (int)(strlen(dir) / 2 < 40 ? strlen(dir) / 2 : 40), dir);
    check("ingest: a detail cut inside a stage path keeps what precedes it, then (stage)", rc == 0 && g.n == 1 &&
          !strstr(g.ev, part) && strstr(g.ev, "xxx(stage);"), g.ev);
    cut[1030] = 0;
    memset(cut, 'y', 1030);
    snprintf(b, sizeof b, "{\"findings\": [], \"errors\": [{\"code\": \"c\", \"address\": \"0x1\", \"detail\": \"%s\"}]}", cut);
    write_file("long2.json", b);
    g = ingest(status_of(4), path("long2.json"), &rc);
    check("ingest: a detail of 1023 bytes or more with no host path is not shown", rc == 0 && g.n == 1 && !strstr(g.ev, "yyy"), g.ev);
    snprintf(b, sizeof b, "{\"findings\": [], \"errors\": [{\"code\": \"c\", \"address\": \"0x1\", \"detail\": \"read %s/m3: gone\"}]}", dir);
    write_file("mid.json", b);
    g = ingest(status_of(4), path("mid.json"), &rc);
    check("ingest: nothing after a stage path is shown, as on another host it may be cut", rc == 0 && !strcmp(g.ev, "detail=read (stage);"), g.ev);

    snprintf(b, sizeof b, "%s\"verdict\": \"unsupported\", \"proof\": \"absent on 10.9\"}], \"errors\": [{\"code\": \"unclassified-objc-runtime-import\", "
             "\"slice\": \"x86_64\", \"address\": \"0xb78\", \"detail\": \"_objc_setHook_getClass\"}]}", FINDING_HEAD);
    write_file("both.json", b);
    g = ingest(status_of(4), path("both.json"), &rc);
    check("ingest: exit 4, an open send before the error is still a blocker, beside it", rc == 0 && g.n == 2 &&
          !strcmp(g.subject, "openURLs: on NSWorkspace @0x10") && !strcmp(g.subject2, "unclassified-objc-runtime-import @0xb78"), g.subject2);

    snprintf(b, sizeof b, "{\"findings\": [], \"errors\": [{\"code\": \"missing-dependency\", \"slice\": \"x86_64\", \"address\": \"0x0\", "
             "\"detail\": \"@rpath/libB.dylib: missing, by the dependency map\", \"dependency\": \"@rpath/libB.dylib\", \"loader\": \"A.app/libA.dylib\"}]}");
    write_file("dep.json", b);
    g = ingest(status_of(4), path("dep.json"), &rc);
    check("ingest: a dependency error names the library", rc == 0 && g.n == 1 && !strcmp(g.subject, "missing-dependency @rpath/libB.dylib"), g.subject);
    check("ingest: a missing library is speculative, citing the loads finding at its loader", g.sev == VD_SPECULATIVE &&
          strstr(g.ev, "loads_finding_at=A.app/libA.dylib;"), g.ev);
    for (int k = 0; k < 2; k++) {
        const char *code = k ? "outside-dependency" : "unknown-context-dependency";
        snprintf(b, sizeof b, "{\"findings\": [], \"errors\": [{\"code\": \"%s\", \"slice\": \"x86_64\", \"address\": \"0x0\", "
                 "\"detail\": \"x\", \"dependency\": \"@executable_path/libX.dylib\"}]}", code);
        write_file("ctx.json", b);
        g = ingest(status_of(4), path("ctx.json"), &rc);
        char want[128];
        snprintf(want, sizeof want, "%s @executable_path/libX.dylib", code);
        check(k ? "ingest: a library outside the input is speculative" : "ingest: a library loaded in an unknown context is speculative",
              rc == 0 && g.n == 1 && !strcmp(g.subject, want) && g.sev == VD_SPECULATIVE, g.subject);
    }

    {   /* drydock-resources check over root 0's nibs: every outcome but a clean report is examined at each nib of it */
        vd_member m[4];
        memset(m, 0, sizeof m);
        static char a0[] = "X.app", a1[] = "X.app/Contents/Resources/A.nib", a2[] = "X.app/Contents/Resources/B.nib",
                    a3[] = "y.zip!C.nib", s[] = "staged";
        m[0].address = a0; m[0].kind = MW_DIR;
        m[1].address = a1; m[1].kind = MW_OPAQUE; m[1].staged = s;
        m[2].address = a2; m[2].kind = MW_OPAQUE; m[2].staged = s;
        m[3].address = a3; m[3].kind = MW_OPAQUE; m[3].staged = s; m[3].root = 1;
        static char p0[] = "X.app/", p1[] = "y.zip!";
        vd_root roots[2] = { { p0, a0 }, { p1, NULL } };
        vd_inventory inv;
        memset(&inv, 0, sizeof inv);
        inv.m = m; inv.n = 4; inv.roots = roots; inv.nroots = 2; inv.stage = dir;
        write_file("res-clean.json", "{\"nibs\": [], \"findings\": []}");
        write_file("res-frob.json", "{\"nibs\": [], \"findings\": [{\"kind\": \"frobnicate\", \"nib\": \"x.nib\", \"item\": \"i\", "
                                    "\"detail\": \"d\", \"severity\": \"finding\", \"deviation\": null}]}");
        write_file("res-stray.json", "{\"nibs\": [], \"findings\": [{\"kind\": \"no-nib\", \"nib\": \"elsewhere.nib\", \"item\": \"i\", "
                                     "\"detail\": \"d\", \"severity\": \"finding\", \"deviation\": null}]}");
        struct { const char *name; int status; const char *report; } cases[] = {
            { "resources_ingest: exit 2", status_of(2), "res-clean.json" },
            { "resources_ingest: exit 4", status_of(4), "res-clean.json" },
            { "resources_ingest: signalled", run(killed, 1, argv1, "k.out"), "res-clean.json" },
            { "resources_ingest: exit 1, a missing report", status_of(1), "missing.json" },
            { "resources_ingest: exit 1, a finding of kind frobnicate", status_of(1), "res-frob.json" },
            { "resources_ingest: exit 1, a finding at a nib the root does not hold", status_of(1), "res-stray.json" },
            { "resources_ingest: exit 1, no finding", status_of(1), "res-clean.json" },
        };
        for (size_t k = 0; k < sizeof cases / sizeof *cases; k++) {
            vd_ctx c;
            memset(&c, 0, sizeof c);
            c.inv = &inv;
            c.fs = vd_findings_new();
            int r = vd_resources_ingest(&c, 0, cases[k].status, path(cases[k].report));
            int good = r == 0 && vd_findings_n(c.fs) == 2;
            for (size_t i = 0; good && i < 2; i++) {
                const vd_finding *f = vd_finding_at(c.fs, i);
                good = !strcmp(f->address, i ? a2 : a1) && !strcmp(f->check, "examined") && !strncmp(f->subject, "nibs: ", 6) &&
                       f->severity == VD_BLOCKER;
            }
            char why[700];
            snprintf(why, sizeof why, "rc %d, %zu findings, first %s", r, vd_findings_n(c.fs),
                     vd_findings_n(c.fs) ? vd_finding_at(c.fs, 0)->subject : "-");
            check(cases[k].name, good, why);
            vd_findings_free(c.fs);
        }
        vd_ctx c;
        memset(&c, 0, sizeof c);
        c.inv = &inv;
        c.fs = vd_findings_new();
        int r = vd_resources_ingest(&c, 0, status_of(0), path("res-clean.json"));
        check("resources_ingest: exit 0, a clean report: nothing", r == 0 && vd_findings_n(c.fs) == 0, "findings");
        vd_findings_free(c.fs);
        for (int k = 0; k < 2; k++) {
            c.fs = vd_findings_new();
            r = vd_resources_ingest(&c, 0, k ? status_of(127) : -1, path("res-clean.json"));
            check(k ? "resources_ingest: exit 127, the child cannot be set up: the run's failure" : "resources_ingest: -1, never started",
                  r == VD_SAID && vd_findings_n(c.fs) == 0, "rc");
            vd_findings_free(c.fs);
        }
    }

    {   /* I/O: a stage check 8 cannot write is the run's failure, said, never a finding */
        vd_inventory inv;
        memset(&inv, 0, sizeof inv);
        char nowhere[700];
        snprintf(nowhere, sizeof nowhere, "%s/no-such-stage", dir);
        inv.stage = nowhere;
        vd_ctx c;
        memset(&c, 0, sizeof c);
        c.inv = &inv;
        c.fs = vd_findings_new();
        c.full = 1;
        c.references = dir;
        int r = vd_check_objc(&c);
        check("check_objc: a stage it cannot write is VD_SAID (exit 4), with no finding", r == VD_SAID && vd_findings_n(c.fs) == 0, "rc");
        vd_findings_free(c.fs);
    }

    char cmd[700];
    snprintf(cmd, sizeof cmd, "rm -rf '%s'", dir);
    if (system(cmd) != 0) fails++;
    printf("verdict_child_test: %d failure(s)\n", fails);
    if (fails) return 1;
    printf("PASS verdict_child_test\n");
    return 0;
}
