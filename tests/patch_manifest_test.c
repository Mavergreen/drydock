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
    REFUSED("format drydock-patch 3\n", 1, "format");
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
    CHECK(m.version == 1 && m.nops == 0 && m.set_id == NULL);
    dp_free(&m);

    /* v1 must refuse v2-only directives. */
    REFUSED(FMT REST "set myset\n", 7, "v2");
    REFUSED(FMT REST "op delta\n", 7, "v2");
    REFUSED(FMT REST "payload forward a.bsdiff 10 " H64A "\n", 7, "v2");
    REFUSED(FMT REST "dyld_cache_member yes\n", 7, "v2");
    REFUSED(FMT REST "signature refresh\n", 7, "signature");

    /* Valid v2 manifest covering delta, replace, and add with DAG predecessor ordering. */
    {
        static const char V2_GOOD[] =
            "# v2 synthetic set (no Apple binaries)\n"
            "format drydock-patch 2\n"
            "set synthetic-set.1\n"
            "source owner/repo@deadbeef notes.txt:1-3\n"
            "build 13F1911\n"
            "\n"
            "target /usr/lib/libfoo.dylib\n"
            "id foo-delta\n"
            "op delta\n"
            "base sha256 " H64A " 1024\n"
            "result sha256 " H64B " 2048\n"
            "signature stale\n"
            "entitlements keep\n"
            "dyld_cache_member yes\n"
            "payload forward foo-fwd.bsdiff 512 " H64A "\n"
            "payload reverse foo-rev.bsdiff 256 " H64B "\n"
            "labels synth 'group one'\n"
            "\n"
            "target /System/Library/Spotlight/Demo.mdimporter/Contents/MacOS/libhelper.dylib\n"
            "id helper-add\n"
            "op add\n"
            "base absent\n"
            "result sha256 " H64B " 4096\n"
            "signature refresh\n"
            "entitlements none\n"
            "dyld_cache_member no\n"
            "ownership dev.mavergreen.drogue\n"
            "payload forward libhelper.dylib 4096 " H64B "\n"
            "\n"
            "target /System/Library/Spotlight/Demo.mdimporter/Contents/MacOS/Demo after=helper-add\n"
            "id demo-replace\n"
            "op replace\n"
            "base sha256 " H64A " 2000\n"
            "result sha256 " H64B " 2000\n"
            "signature removed\n"
            "dyld_cache_member no\n"
            "payload forward demo-new 2000 " H64B "\n"
            "payload reverse demo-old 2000 " H64A "\n";

        char sympath[1120], badpayload[1120];
        snprintf(badpayload, sizeof badpayload, "%s/foo-fwd.bsdiff", dir);
        unlink(badpayload);
        CHECK(symlink("/nonexistent/never-read", badpayload) == 0);

        /* Zero reads of target or payload files during dp_load (even symlinked payload name). */
        put(V2_GOOD);
        rc = dp_load(path, &m, err, sizeof err);
        CHECK(rc == 0);
        if (rc == 0) {
            CHECK(m.version == 2);
            CHECK(m.ngroups == 0 && m.nhunks == 0);
            CHECK(!strcmp(m.set_id, "synthetic-set.1"));
            CHECK(!strcmp(m.source, "owner/repo@deadbeef"));
            CHECK(!strcmp(m.terms, "notes.txt:1-3"));
            CHECK(!strcmp(m.build, "13F1911"));
            CHECK(m.nops == 3);

            CHECK(!strcmp(m.ops[0].id, "foo-delta"));
            CHECK(!strcmp(m.ops[0].target, "/usr/lib/libfoo.dylib"));
            CHECK(m.ops[0].after_id == NULL && m.ops[0].after_idx == -1);
            CHECK(m.ops[0].kind == DP_OP_DELTA);
            CHECK(!m.ops[0].base_absent && m.ops[0].base_bytes == 1024);
            CHECK(m.ops[0].result_bytes == 2048);
            CHECK(m.ops[0].sig == DP_SIG_STALE);
            CHECK(m.ops[0].ent == DP_ENT_KEEP);
            CHECK(m.ops[0].dyld_cache_member == 1);
            CHECK(m.ops[0].owner == NULL);
            CHECK(m.ops[0].fwd.present && !strcmp(m.ops[0].fwd.name, "foo-fwd.bsdiff") && m.ops[0].fwd.bytes == 512);
            CHECK(m.ops[0].rev.present && !strcmp(m.ops[0].rev.name, "foo-rev.bsdiff") && m.ops[0].rev.bytes == 256);
            CHECK(m.ops[0].nlabels == 2 && !strcmp(m.ops[0].labels[1], "group one"));

            CHECK(!strcmp(m.ops[1].id, "helper-add"));
            CHECK(m.ops[1].kind == DP_OP_ADD);
            CHECK(m.ops[1].base_absent && m.ops[1].base_bytes == 0);
            CHECK(m.ops[1].result_bytes == 4096);
            CHECK(m.ops[1].sig == DP_SIG_REFRESH);
            CHECK(m.ops[1].ent == DP_ENT_NONE);
            CHECK(m.ops[1].dyld_cache_member == 0);
            CHECK(!strcmp(m.ops[1].owner, "dev.mavergreen.drogue"));
            CHECK(m.ops[1].fwd.present && !m.ops[1].rev.present);

            CHECK(!strcmp(m.ops[2].id, "demo-replace"));
            CHECK(m.ops[2].kind == DP_OP_REPLACE);
            CHECK(!strcmp(m.ops[2].after_id, "helper-add") && m.ops[2].after_idx == 1);
            CHECK(m.ops[2].ent == DP_ENT_UNSPECIFIED);
            CHECK(m.ops[2].fwd.bytes == 2000 && m.ops[2].rev.bytes == 2000);
        }
        dp_free(&m);
        dp_free(&m);
        unlink(badpayload);

        /* Manifest path itself as a symlink must be refused before reading. */
        snprintf(sympath, sizeof sympath, "%s/sym.txt", dir);
        unlink(sympath);
        CHECK(symlink(path, sympath) == 0);
        rc = dp_load(sympath, &m, err, sizeof err);
        CHECK(rc == 1 && strstr(err, "symlink") != NULL);
        dp_free(&m);
        unlink(sympath);
    }

#define V2_HDR "format drydock-patch 2\n" \
               "set s1\n" \
               "source a/b@c t:1\n" \
               "build 13F1911\n"
#define V2_DELTA(tgt, id_, extra) \
               "target " tgt "\n" \
               "id " id_ "\n" \
               "op delta\n" \
               "base sha256 " H64A " 100\n" \
               "result sha256 " H64B " 120\n" \
               "signature removed\n" \
               "dyld_cache_member no\n" \
               "payload forward f.bsdiff 50 " H64A "\n" \
               "payload reverse r.bsdiff 40 " H64B "\n" extra

    /* Unrecognized versions and v1/v2 mixing. */
    REFUSED("format drydock-patch 3\n", 1, "format");
    REFUSED(V2_HDR "group\n", 5, "v1");
    REFUSED(V2_HDR "hunk x86_64 0x0 aa bb\n", 5, "v1");
    REFUSED(V2_HDR "target /x\nbase sha256 " H64A " 13F1911\n", 6, "decimal");
    REFUSED(V2_HDR "target /x\nresult sha256 " H64B "\n", 6, "field count");

    /* Incomplete sets and missing required target fields. */
    REFUSED(V2_HDR, 4, "no target");
    REFUSED("format drydock-patch 2\nsource a/b@c t:1\nbuild 13F1911\n" V2_DELTA("/x", "i1", ""), 12, "missing set");
    REFUSED(V2_HDR "target /x\nop delta\n", 6, "missing");
    REFUSED(V2_HDR "target /x\nid a\nop delta\nbase sha256 " H64A " 100\nresult sha256 " H64B " 120\n"
            "signature removed\ndyld_cache_member no\npayload forward f.bsdiff 50 " H64A "\n", 12, "reverse");
    REFUSED(V2_HDR "target /x\nid a\nop add\nbase absent\nresult sha256 " H64B " 100\n"
            "signature removed\ndyld_cache_member no\npayload forward f.bin 100 " H64B "\n", 12, "ownership");
    REFUSED(V2_HDR "id orphan\n", 5, "before any target");

    /* Duplicate fields, targets, and IDs. */
    REFUSED(V2_HDR "set s2\n", 5, "duplicate set");
    REFUSED(V2_HDR V2_DELTA("/x", "a", "") V2_DELTA("/x", "b", ""), 14, "duplicate target");
    REFUSED(V2_HDR V2_DELTA("/x", "a", "") V2_DELTA("/y", "a", ""), 15, "duplicate id");
    REFUSED(V2_HDR V2_DELTA("/x", "a", "op delta\n"), 14, "duplicate op");
    REFUSED(V2_HDR V2_DELTA("/x", "a", "payload forward f2.bsdiff 50 " H64A "\n"), 14, "duplicate payload forward");
    REFUSED(V2_HDR V2_DELTA("/x", "a", "dyld_cache_member yes\n"), 14, "duplicate dyld_cache_member");

    /* Payload basename traversal/absolute paths, direction mismatches, and add/replace rules. */
    REFUSED(V2_HDR "target /x\npayload forward /etc/passwd 10 " H64A "\n", 6, "basename");
    REFUSED(V2_HDR "target /x\npayload forward ../evil 10 " H64A "\n", 6, "basename");
    REFUSED(V2_HDR "target /x\npayload forward sub/file 10 " H64A "\n", 6, "basename");
    REFUSED(V2_HDR "target /x\npayload forward .. 10 " H64A "\n", 6, "basename");
    REFUSED(V2_HDR "target /x\npayload forward . 10 " H64A "\n", 6, "basename");
    REFUSED(V2_HDR "target /x\npayload forward 'a\\b' 10 " H64A "\n", 6, "basename");
    REFUSED(V2_HDR "target /x\npayload both f 10 " H64A "\n", 6, "direction");
    REFUSED(V2_HDR "target /x\nid a\nop add\nbase absent\nresult sha256 " H64B " 100\n"
            "signature removed\ndyld_cache_member no\nownership dev.mavergreen.drogue\n"
            "payload forward f.bin 100 " H64B "\npayload reverse r.bin 100 " H64A "\n", 14, "reverse");
    REFUSED(V2_HDR "target /x\nid a\nop add\nbase sha256 " H64A " 100\nresult sha256 " H64B " 100\n"
            "signature removed\ndyld_cache_member no\nownership dev.mavergreen.drogue\n"
            "payload forward f.bin 100 " H64B "\n", 13, "base absent");
    REFUSED(V2_HDR V2_DELTA("/x", "a", "ownership dev.mavergreen.drogue\n"), 14, "ownership");
    REFUSED(V2_HDR "target /x\nid a\nop delta\nbase absent\nresult sha256 " H64B " 100\n"
            "signature removed\ndyld_cache_member no\n"
            "payload forward f 10 " H64A "\npayload reverse r 10 " H64B "\n", 13, "base absent");
    REFUSED(V2_HDR "target /x\nid a\nop replace\nbase sha256 " H64A " 100\nresult sha256 " H64B " 120\n"
            "signature removed\ndyld_cache_member no\n"
            "payload forward f 119 " H64B "\npayload reverse r 100 " H64A "\n", 12, "length");
    REFUSED(V2_HDR "target /x\nid a\nop delta\nbase sha256 " H64A " 100\nresult sha256 " H64A " 100\n"
            "signature removed\ndyld_cache_member no\n"
            "payload forward f 10 " H64A "\npayload reverse r 10 " H64A "\n", 13, "same hash");

    /* Length overflow and approved ceiling checks. */
    REFUSED(V2_HDR "target /x\nbase sha256 " H64A " 18446744073709551616\n", 6, "overflow");
    REFUSED(V2_HDR "target /x\nbase sha256 " H64A " 0\n", 6, "range");
    REFUSED(V2_HDR "target /x\nbase sha256 " H64A " 16777217\n", 6, "16 MiB");
    REFUSED(V2_HDR "target /x\nid a\nop delta\nbase sha256 " H64A " 100\nresult sha256 " H64B " 120\n"
            "signature removed\ndyld_cache_member no\n"
            "payload forward f 2097153 " H64A "\npayload reverse r 40 " H64B "\n", 12, "2 MiB");

    /* Predecessor and cyclic dependency checks. */
    REFUSED(V2_HDR V2_DELTA("/x after=nope", "a", ""), 5, "unknown predecessor");
    REFUSED(V2_HDR "target /x after=\n", 5, "after=");
    REFUSED(V2_HDR V2_DELTA("/x after=a", "a", ""), 5, "cyclic");
    REFUSED(V2_HDR V2_DELTA("/x after=b", "a", "") V2_DELTA("/y after=a", "b", ""), 14, "cyclic");
    REFUSED(V2_HDR V2_DELTA("/x after=c", "a", "") V2_DELTA("/y after=a", "b", "") V2_DELTA("/z after=b", "c", ""), 14, "cyclic");

    /* Syntax check fires before any payload/target file access. */
    put(V2_HDR "target /definitely/nonexistent\npayload forward nonexistent.bsdiff 10 " H64A "\nunknown_v2\n");
    rc = dp_load(path, &m, err, sizeof err);
    CHECK(rc == 1 && strstr(err, ":7: unknown directive") != NULL);
    dp_free(&m);

    unlink(path);
    rmdir(dir);
    if (fails) { fprintf(stderr, "%d failure(s)\n", fails); return 1; }
    puts("patch_manifest_test ok");
    return 0;
}
