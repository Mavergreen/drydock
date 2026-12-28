/* tests/patch_manifest_test.c -- dp_load: a good manifest, and one test per refusal. */
#include "patch_manifest.h"
#include "arch_names.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static int fails;
#define CHECK(c) do { if (!(c)) { fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #c); fails++; } } while (0)

static char dir[1024], path[1100];

#define H64A "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef"
#define H64B "fedcba9876543210fedcba9876543210fedcba9876543210fedcba9876543210"

#define FMT   "format drydock-patch 1\n"
#define REST  "target /System/Library/Foo\n" \
              "source owner/repo@abc123 a/b.txt:1-4,9\n" \
              "base sha256 " H64A " 13A1\n" \
              "result sha256 " H64B "\n" \
              "signature removed\n"
#define GRP   "group\n"

static void put(const char *text) {
    FILE *f = fopen(path, "wb");
    if (!f || fwrite(text, 1, strlen(text), f) != strlen(text)) { perror(path); exit(2); }
    fclose(f);
}

/* Expects refusal (rc 1) with "FILE:LINE: " at the front of err and `want` in it. */
static void refused(int line, const char *text, int wantline, const char *want) {
    dp_manifest m; char err[300], pre[1200];
    int rc;
    put(text);
    rc = dp_load(path, &m, err, sizeof err);
    snprintf(pre, sizeof pre, "%s:%d: ", path, wantline);
    if (rc != 1 || strncmp(err, pre, strlen(pre)) || !strstr(err, want)) {
        fprintf(stderr, "FAIL (test line %d): rc=%d err=%s (want %s*%s*)\n", line, rc, err, pre, want);
        fails++;
    }
    dp_free(&m);   /* safe on whatever a failed load left */
}
#define REFUSED(text, ln, want) refused(__LINE__, text, ln, want)

int main(void) {
    const char *tmp = getenv("TMPDIR");
    dp_manifest m; char err[300];
    int rc;

    snprintf(dir, sizeof dir, "%s/patch_manifest_test.XXXXXX", tmp && *tmp ? tmp : "/tmp");
    if (!mkdtemp(dir)) { perror("mkdtemp"); return 2; }
    snprintf(path, sizeof path, "%s/m.txt", dir);

    /* A good one: two groups (one with from=, one with no labels), both arches. */
    put("# a comment\n" FMT REST
        "group from=/some/report.txt alpha 'beta gamma'\n"
        "hunk x86_64 0x10 0f1f 9090\n"
        "hunk arm64 0x10 1f2003d5 000080d2\n"
        "\n" GRP
        "hunk x86_64 0x12 aabb ccdd   # adjacent to the first, not overlapping\n"
        "hunk arm64 0xffffffffffffff00 00 01");   /* no trailing newline */
    rc = dp_load(path, &m, err, sizeof err);
    CHECK(rc == 0);
    if (rc == 0) {
        CHECK(!strcmp(m.path, path));
        CHECK(!strcmp(m.target, "/System/Library/Foo"));
        CHECK(!strcmp(m.source, "owner/repo@abc123"));
        CHECK(!strcmp(m.terms, "a/b.txt:1-4,9"));
        CHECK(!strcmp(m.build, "13A1"));
        CHECK(!strcmp(m.base, H64A) && !strcmp(m.result, H64B));
        CHECK(m.sig == DP_SIG_REMOVED);
        CHECK(m.ngroups == 2);
        CHECK(!strcmp(m.groups[0].from, "/some/report.txt"));
        CHECK(m.groups[0].nlabels == 2 && !strcmp(m.groups[0].labels[1], "beta gamma"));
        CHECK(m.groups[1].from == NULL && m.groups[1].nlabels == 0);
        CHECK(m.nhunks == 4);
        CHECK(m.hunks[0].arch == ma_lookup("x86_64") && m.hunks[1].arch == ma_lookup("arm64"));
        CHECK(m.hunks[0].len == 2 && m.hunks[0].expect[0] == 0x0f && m.hunks[0].replace[1] == 0x90);
        CHECK(m.hunks[0].group == 0 && m.hunks[2].group == 1 && m.hunks[3].group == 1);
        CHECK(m.hunks[3].off == 0xffffffffffffff00ull && m.hunks[3].len == 1);
        CHECK(m.hunks[2].line == 13);
    }
    dp_free(&m);
    dp_free(&m);   /* twice is fine */

    /* Unreadable is 2; the handle is still freeable. */
    snprintf(path + strlen(dir), 20, "/nope");
    rc = dp_load(path, &m, err, sizeof err);
    CHECK(rc == 2);
    dp_free(&m);
    snprintf(path, sizeof path, "%s/m.txt", dir);

    REFUSED(REST GRP, 1, "format");
    REFUSED("", 1, "missing format");
    REFUSED("target /x\n" FMT, 1, "format");
    REFUSED("format drydock-patch 2\n", 1, "format");
    REFUSED(FMT REST "base sha256 " H64A " 13A1\n", 7, "duplicate base");
    REFUSED(FMT "target /x\ntarget /y\n", 3, "duplicate target");
    REFUSED(FMT "target x\n", 2, "absolute");
    REFUSED(FMT "target /x /y\n", 2, "field count");
    REFUSED(FMT "base sha256 " H64A "\n", 2, "field count");
    REFUSED(FMT "base sha256 0123456789ABCDEF0123456789abcdef0123456789abcdef0123456789abcdef b\n", 2, "lowercase");
    REFUSED(FMT "base sha256 abcd b\n", 2, "64");
    REFUSED(FMT "result sha256 " H64A "0\n", 2, "64");
    REFUSED(FMT "signature bogus\n", 2, "signature");
    REFUSED(FMT REST GRP "hunk arm64 0x0 0A 01\n", 8, "lowercase");
    REFUSED(FMT REST GRP "hunk arm64 0x0 0 1\n", 8, "even-length");
    REFUSED(FMT REST GRP "hunk arm64 0x0 aabb cc\n", 8, "differ in length");
    REFUSED(FMT REST GRP "hunk arm64 0x0 \"\" \"\"\n", 8, "non-empty");
    REFUSED(FMT REST GRP "hunk arm64 0x10 aabb ccdd\nhunk arm64 0x11 aa bb\n", 9, "overlap");
    REFUSED(FMT REST GRP "hunk arm64 0x10 aa bb\nhunk arm64 0x8 00112233445566778899 99887766554433221100\n", 9, "overlap");
    REFUSED(FMT REST GRP "hunk ppc 0x0 aa bb\n", 8, "unknown arch");
    REFUSED(FMT REST GRP "hunk arm64 10 aa bb\n", 8, "offset");
    REFUSED(FMT REST GRP "hunk arm64 0X10 aa bb\n", 8, "offset");
    REFUSED(FMT REST GRP "hunk arm64 0x10000000000000000 aa bb\n", 8, "offset");
    REFUSED(FMT REST GRP "hunk arm64 0xffffffffffffffff aabb ccdd\n", 8, "overflows");
    REFUSED(FMT REST GRP "hunk arm64 0x0 aa\n", 8, "field count");
    REFUSED(FMT REST "hunk arm64 0x0 aa bb\n", 7, "before any group");
    REFUSED(FMT REST "group from=\n", 7, "from=");
    REFUSED("format drydock-patch 1\r\n", 1, "carriage return");
    REFUSED(FMT "target /x\r\n", 2, "carriage return");
    REFUSED(FMT "frobnicate\n", 2, "unknown directive");
    REFUSED(FMT "target '/x\n", 2, "");
    /* A manifest or hunk that would change nothing is a mistake, refused at the later of the two lines. */
    REFUSED(FMT "base sha256 " H64A " 13A1\nresult sha256 " H64A "\n", 3, "same hash");
    REFUSED(FMT "result sha256 " H64B "\nbase sha256 " H64B " 13A1\n", 3, "same hash");
    REFUSED(FMT REST GRP "hunk arm64 0x0 aabb aabb\n", 8, "changes nothing");

    /* The same arch may overlap-free alongside another arch's identical range. */
    put(FMT REST GRP "hunk arm64 0x10 aabb ccdd\nhunk x86_64 0x10 aabb ccdd\n");
    CHECK(dp_load(path, &m, err, sizeof err) == 0);
    dp_free(&m);

    unlink(path);
    rmdir(dir);
    if (fails) { fprintf(stderr, "%d failure(s)\n", fails); return 1; }
    puts("patch_manifest_test ok");
    return 0;
}
