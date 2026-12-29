/*
 * tests/walk_test.c -- src/walk.c over trees built here in a scratch
 * directory: addresses, kinds, visit order, links, digests and limits.
 * argv[1] is a thin x86_64 Mach-O (tests/fixture.macho); argv[2] is
 * tests/fixtures/walk, the zips, jars and ASARs its make.sh wrote.
 */
#include "fat.h"
#include "gz.h"
#include "walk.h"
#include "walk_int.h"

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static int fails = 0;
#define CHECK(cond, msg, ...) do { if (!(cond)) { \
    printf("FAIL: " msg "\n", ##__VA_ARGS__); fails++; } } while (0)

typedef struct {
    char *address, *link_target, *problem;
    mw_kind kind;
    uint64_t size;
    unsigned char sha256[32];
    int had_data;
    uint8_t *data;          /* a copy of the bytes, when there are at most 4096 */
    int mode, unpacked;
    char *link_text, *raw_name;
} seen;

typedef struct { int n, stop_after; seen s[64]; } log_t;

static char *dup_or_null(const char *s) { return s ? strdup(s) : NULL; }

static int record(const mw_member *m, void *ctx) {
    log_t *l = ctx;
    if (l->n < 64) {
        seen *s = &l->s[l->n];
        s->address = strdup(m->address);
        s->link_target = dup_or_null(m->link_target);
        s->problem = dup_or_null(m->problem);
        s->kind = m->kind;
        s->size = m->size;
        memcpy(s->sha256, m->sha256, 32);
        s->had_data = m->data != NULL;
        s->mode = m->mode;
        s->unpacked = m->unpacked;
        s->link_text = dup_or_null(m->link_text);
        s->raw_name = dup_or_null(m->raw_name);
        s->data = NULL;
        if (m->data && m->size <= 4096 && (s->data = malloc(m->size ? m->size : 1)))
            memcpy(s->data, m->data, m->size);
    }
    l->n++;
    return l->stop_after && l->n >= l->stop_after ? 42 : 0;
}

static void clear(log_t *l) {
    for (int i = 0; i < l->n && i < 64; i++) {
        free(l->s[i].address); free(l->s[i].link_target); free(l->s[i].problem); free(l->s[i].data);
        free(l->s[i].link_text); free(l->s[i].raw_name);
    }
    memset(l, 0, sizeof *l);
}

static const seen *find(const log_t *l, const char *addr) {
    for (int i = 0; i < l->n && i < 64; i++)
        if (strcmp(l->s[i].address, addr) == 0) return &l->s[i];
    return NULL;
}

static void put(const char *path, const void *p, size_t n) {
    FILE *f = fopen(path, "wb");
    if (!f || fwrite(p, 1, n, f) != n) { printf("FAIL: cannot write %s\n", path); exit(1); }
    fclose(f);
}

static void put_s(const char *path, const char *s) { put(path, s, strlen(s)); }

static uint8_t *slurp(const char *path, size_t *n) {
    FILE *f = fopen(path, "rb");
    if (!f) { printf("FAIL: cannot open %s\n", path); exit(1); }
    size_t cap = 4096, len = 0, k;
    uint8_t *b = malloc(cap);
    while (b && (k = fread(b + len, 1, cap - len, f)) > 0) {
        len += k;
        if (len == cap) b = realloc(b, cap *= 2);
    }
    fclose(f);
    if (!b) exit(1);
    *n = len;
    return b;
}

static void md(const char *path) {
    if (mkdir(path, 0755) != 0) { printf("FAIL: mkdir %s: %s\n", path, strerror(errno)); exit(1); }
}

static void ln(const char *target, const char *path) {
    if (symlink(target, path) != 0) { printf("FAIL: symlink %s: %s\n", path, strerror(errno)); exit(1); }
}

static void be32(uint8_t *p, uint32_t v) { p[0] = v >> 24; p[1] = v >> 16; p[2] = v >> 8; p[3] = v; }
static void be64(uint8_t *p, uint64_t v) { be32(p, (uint32_t)(v >> 32)); be32(p + 4, (uint32_t)v); }

/* A BSD archive of members named names[i] with bodies bodies[i], each name
 * inline (no #1/), bodies padded to even. */
static size_t build_ar(uint8_t *out, int n, const char **names, const uint8_t **bodies, const size_t *sizes) {
    size_t o = 0;
    memcpy(out, "!<arch>\n", 8); o = 8;
    for (int i = 0; i < n; i++) {
        char h[61];
        snprintf(h, sizeof h, "%-16s%-12s%-6s%-6s%-8s%-10zu`\n", names[i], "0", "0", "0", "100644", sizes[i]);
        memcpy(out + o, h, 60); o += 60;
        memcpy(out + o, bodies[i], sizes[i]); o += sizes[i];
        if (o % 2) out[o++] = '\n';
    }
    return o;
}

static const char *hex(const unsigned char *d, char out[65]) {
    for (int i = 0; i < 32; i++) snprintf(out + 2 * i, 3, "%02x", d[i]);
    return out;
}

static int walk_logged(const char *in, const mw_limits *lim, log_t *l) {
    clear(l);
    return mw_walk(in, lim ? lim : &MW_DEFAULT_LIMITS, record, l);
}

static void expect_order(const log_t *l, const char *test, const char *const *want, const mw_kind *kinds, int n) {
    CHECK(l->n == n, "%s: %d members visited, want %d", test, l->n, n);
    for (int i = 0; i < n && i < l->n; i++) {
        CHECK(strcmp(l->s[i].address, want[i]) == 0, "%s: member %d is '%s', want '%s'", test, i, l->s[i].address, want[i]);
        CHECK(l->s[i].kind == kinds[i], "%s: '%s' is %s, want %s", test, l->s[i].address,
              mw_kind_name(l->s[i].kind), mw_kind_name(kinds[i]));
        CHECK(l->s[i].problem == NULL, "%s: '%s' has the problem '%s'", test, l->s[i].address,
              l->s[i].problem ? l->s[i].problem : "");
    }
}

static void walk_bundle_order(const char *fixture) {
    log_t l; memset(&l, 0, sizeof l);
    size_t n; uint8_t *m = slurp(fixture, &n);
    md("X.app"); md("X.app/Contents"); md("X.app/Contents/MacOS"); md("X.app/Contents/Resources");
    put("X.app/Contents/MacOS/a", m, n);
    put_s("X.app/Contents/Info.plist", "<plist/>\n");
    put_s("X.app/Contents/Resources/e\xcc\x81.txt", "nfd\n");
    int rc = walk_logged("X.app", NULL, &l);
    CHECK(rc == MW_OK, "walk_bundle_order: returns MW_OK (got %d)", rc);
    static const char *const want[] = {
        "X.app", "X.app/Contents", "X.app/Contents/Info.plist", "X.app/Contents/MacOS",
        "X.app/Contents/MacOS/a", "X.app/Contents/Resources", "X.app/Contents/Resources/\xc3\xa9.txt",
    };
    static const mw_kind kinds[] = { MW_DIR, MW_DIR, MW_OPAQUE, MW_DIR, MW_MACHO, MW_DIR, MW_OPAQUE };
    expect_order(&l, "walk_bundle_order", want, kinds, 7);
    const seen *a = find(&l, "X.app/Contents/MacOS/a");
    CHECK(a && a->size == n && a->had_data, "walk_bundle_order: the Mach-O's size and bytes are given");
    const seen *d = find(&l, "X.app/Contents");
    static const unsigned char zero[32];
    CHECK(d && d->size == 0 && !d->had_data && memcmp(d->sha256, zero, 32) == 0,
          "walk_bundle_order: a directory has no size, bytes or digest");
    free(m);
    clear(&l);
}

static void walk_fat_slices(void) {
    log_t l; memset(&l, 0, sizeof l);
    uint8_t f[0x3000];
    memset(f, 0, sizeof f);
    be32(f, 0xcafebabfu); be32(f + 4, 2);
    be32(f + 8, 0x01000007u); be32(f + 12, 3); be64(f + 16, 0x1000); be64(f + 24, 0x800); be32(f + 32, 12);
    be32(f + 40, 0x0100000cu); be32(f + 44, 0); be64(f + 48, 0x2000); be64(f + 56, 0x400); be32(f + 64, 12);
    memset(f + 0x1000, 'X', 0x800);
    memset(f + 0x2000, 'A', 0x400);
    put("f", f, sizeof f);
    int rc = walk_logged("f", NULL, &l);
    CHECK(rc == MW_OK, "walk_fat_slices: returns MW_OK (got %d)", rc);
    static const char *const want[] = { "f", "f!arm64", "f!x86_64" };
    static const mw_kind kinds[] = { MW_FAT, MW_SLICE, MW_SLICE };
    expect_order(&l, "walk_fat_slices", want, kinds, 3);
    const seen *x = find(&l, "f!x86_64"), *a = find(&l, "f!arm64");
    CHECK(x && x->size == 0x800 && a && a->size == 0x400, "walk_fat_slices: each slice's size");

    be64(f + 56, 0x2000);
    put("g", f, sizeof f);
    rc = walk_logged("g", NULL, &l);
    CHECK(rc == MW_OK && l.n == 1 && l.s[0].kind == MW_FAT && l.s[0].problem,
          "walk_fat_slices: a slice past the end makes the fat file a problem, and nothing is read from it");

    uint8_t cls[16] = { 0xca, 0xfe, 0xba, 0xbe, 0, 0, 0, 52 };
    put("C.class", cls, sizeof cls);
    rc = walk_logged("C.class", NULL, &l);
    CHECK(rc == MW_OK && l.n == 1 && l.s[0].kind == MW_OPAQUE && !l.s[0].problem,
          "walk_fat_slices: a Java class file (cafebabe, version 52) is opaque, not fat");
    clear(&l);
}

static void walk_ar_members(void) {
    log_t l; memset(&l, 0, sizeof l);
    uint8_t mh[32] = { 0xcf, 0xfa, 0xed, 0xfe, 7, 0, 0, 1, 3, 0, 0, 0, 1 };
    const char *names[] = { "b.o", "a.o" };
    const uint8_t *bodies[] = { mh, (const uint8_t *)"plain text" };
    size_t sizes[] = { sizeof mh, 10 };
    uint8_t ar[512];
    size_t n = build_ar(ar, 2, names, bodies, sizes);
    put("lib.a", ar, n);
    int rc = walk_logged("lib.a", NULL, &l);
    CHECK(rc == MW_OK, "walk_ar_members: returns MW_OK (got %d)", rc);
    static const char *const want[] = { "lib.a", "lib.a!a.o", "lib.a!b.o" };
    static const mw_kind kinds[] = { MW_AR, MW_OPAQUE, MW_MACHO };
    expect_order(&l, "walk_ar_members", want, kinds, 3);
    const seen *a = find(&l, "lib.a!a.o");
    CHECK(a && a->size == 10, "walk_ar_members: a member's size is its own bytes'");

    put("bad.a", ar, n - 5);
    rc = walk_logged("bad.a", NULL, &l);
    CHECK(rc == MW_OK && l.n == 1 && l.s[0].kind == MW_AR && l.s[0].problem,
          "walk_ar_members: a truncated archive is one member, with a problem");

    const char *dn[] = { "a.o", "a.o" };
    n = build_ar(ar, 2, dn, bodies, sizes);
    put("dup.a", ar, n);
    rc = walk_logged("dup.a", NULL, &l);
    CHECK(rc == MW_OK && l.n == 3, "walk_ar_members: both same-named members are visited (%d)", l.n);
    if (l.n == 3)
        CHECK(!l.s[1].problem && l.s[2].problem && strcmp(l.s[2].problem, "duplicate name") == 0,
              "walk_ar_members: the second same-named member has the problem 'duplicate name'");

    const char *en[] = { "" };
    n = build_ar(ar, 1, en, bodies, sizes);
    put("empty.a", ar, n);
    rc = walk_logged("empty.a", NULL, &l);
    CHECK(rc == MW_OK && l.n == 2 && strcmp(l.s[1].address, "empty.a!") == 0 && l.s[1].problem
          && strcmp(l.s[1].problem, "empty name") == 0, "walk_ar_members: an empty name is a problem");
    clear(&l);
}

static void walk_ar_empty(void) {
    log_t l; memset(&l, 0, sizeof l);
    put_s("empty-lib.a", "!<arch>\n");
    int rc = walk_logged("empty-lib.a", NULL, &l);
    CHECK(rc == MW_OK && l.n == 1 && l.s[0].kind == MW_AR && !l.s[0].problem,
          "walk_ar_empty: a bare !<arch> is one MW_AR member, no problem (rc %d, n %d, problem '%s')",
          rc, l.n, l.n && l.s[0].problem ? l.s[0].problem : "");
    clear(&l);
}

static void walk_bang_escaped(void) {
    log_t l; memset(&l, 0, sizeof l);
    md("bang"); put_s("bang/a!b", "x");
    int rc = walk_logged("bang", NULL, &l);
    CHECK(rc == MW_OK && l.n == 2 && strcmp(l.s[1].address, "bang/a!!b") == 0,
          "walk_bang_escaped: a '!' in a name is written '!!' (got '%s')", l.n > 1 ? l.s[1].address : "");
    clear(&l);
}

static void expect_no_target(const log_t *l, const char *test, const char *addr, const char *why) {
    const seen *s = find(l, addr);
    CHECK(s != NULL, "%s: '%s' is visited", test, addr);
    if (!s) return;
    CHECK(s->kind == MW_LINK, "%s: '%s' is a link (got %s)", test, addr, mw_kind_name(s->kind));
    CHECK(s->link_target == NULL, "%s: '%s' has no target address (got '%s')", test, addr,
          s->link_target ? s->link_target : "");
    CHECK(s->problem && strcmp(s->problem, why) == 0,
          "%s: '%s' has the problem '%s' (got '%s')", test, addr, why, s->problem ? s->problem : "(none)");
    CHECK(!s->had_data, "%s: '%s' has no bytes", test, addr);
}

static void expect_link(const log_t *l, const char *test, const char *addr, const char *target, const char *problem);

static void expect_leaves(const log_t *l, const char *test, const char *addr) {
    expect_no_target(l, test, addr, "link leaves the input");
}

static void walk_symlink_escape(void) {
    log_t l; memset(&l, 0, sizeof l);
    md("esc"); md("esc/sub"); put_s("esc/sub/f", "f");
    ln("../../outside", "esc/sub/up2");
    ln("/etc/passwd", "esc/abs");
    ln("sub/../sub/f", "esc/ok");
    ln("sub", "esc/via");
    ln("via/f", "esc/chain");
    ln("nowhere", "esc/dangle");
    if (mkfifo("esc/fifo", 0644) != 0) { printf("FAIL: mkfifo: %s\n", strerror(errno)); fails++; }
    int rc = walk_logged("esc", NULL, &l);
    CHECK(rc == MW_OK, "walk_symlink_escape: the walk completes (got %d)", rc);
    expect_leaves(&l, "walk_symlink_escape", "esc/sub/up2");
    expect_leaves(&l, "walk_symlink_escape", "esc/abs");
    const seen *ok = find(&l, "esc/ok");
    CHECK(ok && ok->kind == MW_LINK && !ok->problem && ok->link_target && strcmp(ok->link_target, "esc/sub/f") == 0,
          "walk_symlink_escape: a link inside the root names its target's address (got '%s')",
          ok && ok->link_target ? ok->link_target : "");
    const seen *ch = find(&l, "esc/chain");
    CHECK(ch && !ch->problem && ch->link_target && strcmp(ch->link_target, "esc/sub/f") == 0,
          "walk_symlink_escape: a link through a link resolves inside the root (got '%s')",
          ch && ch->link_target ? ch->link_target : "");
    const seen *dg = find(&l, "esc/dangle");
    CHECK(dg && dg->problem && strcmp(dg->problem, "link target is missing") == 0 && dg->link_target
          && strcmp(dg->link_target, "esc/nowhere") == 0, "walk_symlink_escape: a dangling link names where it points, with a problem");
    const seen *ff = find(&l, "esc/fifo");
    CHECK(ff && ff->kind == MW_OPAQUE && ff->problem && !ff->had_data, "walk_symlink_escape: a FIFO is never opened");
    CHECK(find(&l, "esc/via/f") == NULL, "walk_symlink_escape: a link to a directory is not followed");
    const seen *f = find(&l, "esc/sub/f");
    CHECK(f && f->kind == MW_OPAQUE, "walk_symlink_escape: the target is visited at its own address");
    clear(&l);
}

/* A chain of more links than MW_MAX_LINKS is "too many links", as 10.9's kernel refuses it (ELOOP), not a way out;
 * one MW_MAX_LINKS long resolves. */
static void walk_symlink_budget(void) {
    log_t l; memset(&l, 0, sizeof l);
    char from[64], to[64];
    md("bud"); md("bud/c"); put_s("bud/real", "r");
    for (int i = 1; i <= 40; i++) {
        snprintf(from, sizeof from, "bud/c/c%d", i);
        if (i < 40) snprintf(to, sizeof to, "c%d", i + 1); else snprintf(to, sizeof to, "../real");
        ln(to, from);
    }
    int rc = walk_logged("bud", NULL, &l);
    CHECK(rc == MW_OK, "walk_symlink_budget: the walk completes (got %d)", rc);
    expect_no_target(&l, "walk_symlink_budget", "bud/c/c1", "too many links");   /* 40 links */
    expect_no_target(&l, "walk_symlink_budget", "bud/c/c8", "too many links");   /* 33 links */
    const seen *ok = find(&l, "bud/c/c9");                                          /* 32 links */
    CHECK(ok && !ok->problem && ok->link_target && strcmp(ok->link_target, "bud/real") == 0,
          "walk_symlink_budget: a chain of MW_MAX_LINKS links resolves (got '%s', '%s')",
          ok && ok->problem ? ok->problem : "", ok && ok->link_target ? ok->link_target : "");
    clear(&l);
}

static void walk_symlink_cycle(void) {
    log_t l; memset(&l, 0, sizeof l);
    md("cyc"); md("cyc/d");
    ln(".", "cyc/self");
    ln("..", "cyc/d/up");
    ln("b", "cyc/a");
    ln("a", "cyc/b");
    int rc = walk_logged("cyc", NULL, &l);
    CHECK(rc == MW_OK, "walk_symlink_cycle: the walk completes (got %d)", rc);
    CHECK(l.n == 6, "walk_symlink_cycle: each entry visited once (%d)", l.n);
    expect_no_target(&l, "walk_symlink_cycle", "cyc/self", "link cycle");
    expect_no_target(&l, "walk_symlink_cycle", "cyc/d/up", "link cycle");
    expect_no_target(&l, "walk_symlink_cycle", "cyc/a", "link cycle");
    expect_no_target(&l, "walk_symlink_cycle", "cyc/b", "link cycle");
    clear(&l);
}

/* a/l -> ../b and b/l -> ../a: neither link is a link to a link, yet each target
 * leads back to the other. */
static void walk_mutual_dir_links(void) {
    log_t l; memset(&l, 0, sizeof l);
    md("mut"); md("mut/a"); md("mut/b"); md("mut/c"); put_s("mut/c/f", "f");
    ln("../b", "mut/a/l");
    ln("../a", "mut/b/l");
    ln("../c", "mut/a/fine");
    int rc = walk_logged("mut", NULL, &l);
    CHECK(rc == MW_OK, "walk_mutual_dir_links: the walk completes (got %d)", rc);
    expect_no_target(&l, "walk_mutual_dir_links", "mut/a/l", "link cycle");
    expect_no_target(&l, "walk_mutual_dir_links", "mut/b/l", "link cycle");
    expect_link(&l, "walk_mutual_dir_links", "mut/a/fine", "mut/c", NULL);
    clear(&l);
}

static void walk_sha256(void) {
    log_t l; memset(&l, 0, sizeof l);
    put_s("digest.txt", "the walker digests every member\n");
    int rc = walk_logged("digest.txt", NULL, &l);
    CHECK(rc == MW_OK && l.n == 1, "walk_sha256: one member");
    FILE *p = popen("{ shasum -a 256 digest.txt || sha256sum digest.txt; } 2>/dev/null", "r");
    char line[256] = "", got[65];
    if (!p || !fgets(line, sizeof line, p)) { printf("FAIL: walk_sha256: no shasum or sha256sum\n"); fails++; }
    if (p) pclose(p);
    line[64] = '\0';
    if (l.n == 1)
        CHECK(strcmp(hex(l.s[0].sha256, got), line) == 0, "walk_sha256: digest %s, shasum says %s", got, line);
    clear(&l);
}

static void walk_unreadable_input(void) {
    log_t l; memset(&l, 0, sizeof l);
    int rc = walk_logged("no-such-input", NULL, &l);
    CHECK(rc == MW_UNREADABLE && l.n == 0, "walk_unreadable_input: MW_UNREADABLE, nothing visited (got %d, %d)", rc, l.n);
    clear(&l);
}

static void walk_visitor_stops(void) {
    log_t l; memset(&l, 0, sizeof l);
    md("stop"); put_s("stop/a", "a"); put_s("stop/b", "b");
    l.stop_after = 2;
    int rc = mw_walk("stop", &MW_DEFAULT_LIMITS, record, &l);
    CHECK(rc == 42 && l.n == 2, "walk_visitor_stops: a nonzero visit stops the walk and is returned (got %d, %d)", rc, l.n);
    clear(&l);
}

static void walk_limits(void) {
    log_t l; memset(&l, 0, sizeof l);
    CHECK(MW_DEFAULT_LIMITS.max_depth == 8 && MW_DEFAULT_LIMITS.max_members == 1000000u
          && MW_DEFAULT_LIMITS.max_member_bytes == 4ull << 30 && MW_DEFAULT_LIMITS.max_total_bytes == 64ull << 30
          && MW_DEFAULT_LIMITS.max_ratio == 1000, "walk_limits: the documented defaults");

    uint8_t in[512], mid[1024], top[2048];
    const char *nm[] = { "x.o" };
    const uint8_t *b[] = { (const uint8_t *)"leaf" };
    size_t s[] = { 4 };
    size_t n0 = build_ar(in, 1, nm, b, s);
    const char *nm1[] = { "in.a" }; const uint8_t *b1[] = { in }; size_t s1[] = { n0 };
    size_t n1 = build_ar(mid, 1, nm1, b1, s1);
    const char *nm2[] = { "mid.a", "sib" }; const uint8_t *b2[] = { mid, (const uint8_t *)"s" }; size_t s2[] = { n1, 1 };
    size_t n2 = build_ar(top, 2, nm2, b2, s2);
    put("deep.a", top, n2);
    mw_limits lim = MW_DEFAULT_LIMITS;
    lim.max_depth = 1;
    int rc = walk_logged("deep.a", &lim, &l);
    CHECK(rc == MW_OK && l.n == 4, "walk_limits: depth 1 visits deep.a, mid.a, in.a, sib (%d)", l.n);
    const seen *ina = find(&l, "deep.a!mid.a!in.a"), *sib = find(&l, "deep.a!sib");
    CHECK(ina && ina->kind == MW_AR && ina->problem && find(&l, "deep.a!mid.a!in.a!x.o") == NULL,
          "walk_limits: a container past the depth limit is not opened, and has a problem");
    CHECK(sib && !sib->problem, "walk_limits: its siblings are still visited");

    md("lim"); put_s("lim/big", "0123456789"); put_s("lim/small", "0");
    lim = MW_DEFAULT_LIMITS;
    lim.max_member_bytes = 5;
    rc = walk_logged("lim", &lim, &l);
    const seen *big = find(&l, "lim/big"), *small = find(&l, "lim/small");
    CHECK(rc == MW_OK && big && big->problem && !big->had_data && big->size == 10,
          "walk_limits: a member over the size limit has a problem and no bytes");
    CHECK(small && !small->problem, "walk_limits: a member under it is read");

    lim = MW_DEFAULT_LIMITS;
    lim.max_total_bytes = 10;
    rc = walk_logged("lim", &lim, &l);
    small = find(&l, "lim/small");
    CHECK(rc == MW_OK && small && small->problem, "walk_limits: a member past the input's total has a problem");

    lim = MW_DEFAULT_LIMITS;
    lim.max_members = 2;
    rc = walk_logged("lim", &lim, &l);
    CHECK(rc == MW_OK && l.n == 3 && !l.s[1].problem && l.s[2].problem && strcmp(l.s[2].address, "lim/small") == 0,
          "walk_limits: the first member past the count limit has a problem, and the walk ends there (%d)", l.n);
    clear(&l);
}

static char fixdir[PATH_MAX];

/* Copies tests/fixtures/walk/<name> into the scratch directory, as <as>. */
static void fixture_copy(const char *name, const char *as) {
    char path[PATH_MAX + 64];
    size_t n;
    snprintf(path, sizeof path, "%s/%s", fixdir, name);
    uint8_t *b = slurp(path, &n);
    put(as, b, n);
    free(b);
}

static int walk_fixture(const char *name, const mw_limits *lim, log_t *l) {
    fixture_copy(name, name);
    return walk_logged(name, lim, l);
}

static void expect_member(const log_t *l, const char *test, const char *addr, mw_kind kind, const char *problem,
                          const void *bytes, size_t n) {
    const seen *s = find(l, addr);
    CHECK(s != NULL, "%s: '%s' is visited", test, addr);
    if (!s) return;
    CHECK(s->kind == kind, "%s: '%s' is %s, want %s", test, addr, mw_kind_name(s->kind), mw_kind_name(kind));
    if (problem)
        CHECK(s->problem && strcmp(s->problem, problem) == 0, "%s: '%s' has the problem '%s' (got '%s')", test, addr,
              problem, s->problem ? s->problem : "(none)");
    else
        CHECK(!s->problem, "%s: '%s' has no problem (got '%s')", test, addr, s->problem ? s->problem : "");
    if (bytes) {
        CHECK(s->size == n, "%s: '%s' is %zu bytes (got %llu)", test, addr, n, (unsigned long long)s->size);
        CHECK(s->data && s->size == n && memcmp(s->data, bytes, n) == 0, "%s: '%s' has its own bytes", test, addr);
    }
}

static char *repeat(const char *s, int times) {
    size_t k = strlen(s);
    char *r = malloc(k * (size_t)times + 1);
    for (int i = 0; i < times; i++) memcpy(r + k * (size_t)i, s, k);
    r[k * (size_t)times] = '\0';
    return r;
}

static void zip_stored_and_deflate(void) {
    log_t l; memset(&l, 0, sizeof l);
    int rc = walk_fixture("stored-and-deflate.zip", NULL, &l);
    CHECK(rc == MW_OK, "zip_stored_and_deflate: returns MW_OK (got %d)", rc);
    static const char *const want[] = { "stored-and-deflate.zip", "stored-and-deflate.zip!a.txt", "stored-and-deflate.zip!b.txt" };
    static const mw_kind kinds[] = { MW_ZIP, MW_OPAQUE, MW_OPAQUE };
    expect_order(&l, "zip_stored_and_deflate", want, kinds, 3);
    char *b = repeat("deflated text, ", 40);
    strcat(b = realloc(b, strlen(b) + 2), "\n");
    expect_member(&l, "zip_stored_and_deflate", "stored-and-deflate.zip!a.txt", MW_OPAQUE, NULL, "stored text\n", 12);
    expect_member(&l, "zip_stored_and_deflate", "stored-and-deflate.zip!b.txt", MW_OPAQUE, NULL, b, strlen(b));
    free(b);
    clear(&l);
}

static void jar_nested_two_deep(const char *macho) {
    log_t l; memset(&l, 0, sizeof l);
    size_t n; uint8_t *m = slurp(macho, &n);
    put("x.dylib", m, n);
    walk_logged("x.dylib", NULL, &l);
    unsigned char want_sha[32] = { 0 };
    if (l.n == 1) memcpy(want_sha, l.s[0].sha256, 32);
    int rc = walk_fixture("outer.jar", NULL, &l);
    CHECK(rc == MW_OK, "jar_nested_two_deep: returns MW_OK (got %d)", rc);
    static const char *const want[] = {
        "outer.jar", "outer.jar!META-INF/MANIFEST.MF", "outer.jar!inner.jar", "outer.jar!inner.jar!lib",
        "outer.jar!inner.jar!lib/x.dylib",
    };
    static const mw_kind kinds[] = { MW_ZIP, MW_OPAQUE, MW_ZIP, MW_DIR, MW_MACHO };
    expect_order(&l, "jar_nested_two_deep", want, kinds, 5);
    const seen *x = find(&l, "outer.jar!inner.jar!lib/x.dylib");
    CHECK(x && x->size == n && memcmp(x->sha256, want_sha, 32) == 0, "jar_nested_two_deep: the dylib's size and digest");
    const seen *d = find(&l, "outer.jar!inner.jar!lib");
    CHECK(d && d->size == 0 && !d->had_data, "jar_nested_two_deep: a directory entry has no size or bytes");
    free(m);
    clear(&l);
}

static void zip64_member(void) {
    log_t l; memset(&l, 0, sizeof l);
    int rc = walk_fixture("zip64.zip", NULL, &l);
    CHECK(rc == MW_OK && l.n == 2, "zip64_member: the archive and its member (rc %d, n %d)", rc, l.n);
    char *z = repeat("zip64 member, ", 20);
    expect_member(&l, "zip64_member", "zip64.zip", MW_ZIP, NULL, NULL, 0);
    expect_member(&l, "zip64_member", "zip64.zip!z.txt", MW_OPAQUE, NULL, z, strlen(z));
    free(z);
    clear(&l);
}

static void zip_prefixed(void) {
    log_t l; memset(&l, 0, sizeof l);
    static const char *const files[] = { "prefixed.zip", "prefixed-adjusted.zip" };
    char *two = repeat("the second member, ", 10);
    for (int i = 0; i < 2; i++) {
        char a1[64], a2[64];
        int rc = walk_fixture(files[i], NULL, &l);
        CHECK(rc == MW_OK && l.n == 3, "zip_prefixed: %s is the archive and two members (rc %d, n %d)", files[i], rc, l.n);
        snprintf(a1, sizeof a1, "%s!one.txt", files[i]);
        snprintf(a2, sizeof a2, "%s!two.txt", files[i]);
        expect_member(&l, "zip_prefixed", files[i], MW_ZIP, NULL, NULL, 0);
        expect_member(&l, "zip_prefixed", a1, MW_OPAQUE, NULL, "the first member\n", 17);
        expect_member(&l, "zip_prefixed", a2, MW_OPAQUE, NULL, two, strlen(two));
    }
    free(two);

    int rc = walk_fixture("crossed.zip", NULL, &l);
    CHECK(rc == MW_OK && l.n == 3, "zip_prefixed: crossed.zip is the archive and two members (rc %d, n %d)", rc, l.n);
    expect_member(&l, "zip_prefixed", "crossed.zip!a.txt", MW_OPAQUE, NULL, "member a\n", 9);
    expect_member(&l, "zip_prefixed", "crossed.zip!b.txt", MW_OPAQUE, "local header disagrees with the central directory", NULL, 0);
    const seen *b = find(&l, "crossed.zip!b.txt");
    CHECK(b && !b->had_data, "zip_prefixed: an entry pointing at another member's local header gets none of its bytes");
    clear(&l);
}

static void zip_hostile_names(void) {
    log_t l; memset(&l, 0, sizeof l);
    md("h");
    if (chdir("h") != 0) { printf("FAIL: chdir h\n"); fails++; return; }
    int rc = walk_fixture("hostile.zip", NULL, &l);
    CHECK(rc == MW_OK && l.n == 6, "zip_hostile_names: the archive and its five members (rc %d, n %d)", rc, l.n);
    static const char *const want[] = { "hostile.zip", "hostile.zip!", "hostile.zip!../x", "hostile.zip!/abs",
                                        "hostile.zip!a", "hostile.zip!a!!b" };
    for (int i = 0; i < 6 && i < l.n; i++)
        CHECK(strcmp(l.s[i].address, want[i]) == 0, "zip_hostile_names: member %d is '%s', want '%s'", i, l.s[i].address, want[i]);
    expect_member(&l, "zip_hostile_names", "hostile.zip!", MW_OPAQUE, "bad name", NULL, 0);
    expect_member(&l, "zip_hostile_names", "hostile.zip!a", MW_OPAQUE, "bad name", NULL, 0);
    expect_member(&l, "zip_hostile_names", "hostile.zip!../x", MW_OPAQUE, NULL, "../x\n", 5);
    expect_member(&l, "zip_hostile_names", "hostile.zip!/abs", MW_OPAQUE, NULL, "/abs\n", 5);
    expect_member(&l, "zip_hostile_names", "hostile.zip!a!!b", MW_OPAQUE, NULL, "a!b\n", 4);
    struct stat st;
    CHECK(lstat("../x", &st) != 0 && lstat("x", &st) != 0, "zip_hostile_names: nothing is written at a member's name");
    if (chdir("..") != 0) { printf("FAIL: chdir ..\n"); fails++; }
    clear(&l);
}

static void zip_bomb_ratio(void) {
    log_t l; memset(&l, 0, sizeof l);
    int rc = walk_fixture("bomb.zip", NULL, &l);
    CHECK(rc == MW_OK && l.n == 3, "zip_bomb_ratio: the archive and both members (rc %d, n %d)", rc, l.n);
    expect_member(&l, "zip_bomb_ratio", "bomb.zip!bomb.bin", MW_OPAQUE, "compression ratio over the limit", NULL, 0);
    const seen *b = find(&l, "bomb.zip!bomb.bin");
    CHECK(b && !b->had_data && b->size == 4u << 20, "zip_bomb_ratio: the bomb is never inflated; its declared size is given");
    expect_member(&l, "zip_bomb_ratio", "bomb.zip!sib.txt", MW_OPAQUE, NULL, "a sibling\n", 10);

    mw_limits lim = MW_DEFAULT_LIMITS;
    lim.max_ratio = 10;
    rc = walk_fixture("stored-and-deflate.zip", &lim, &l);
    expect_member(&l, "zip_bomb_ratio", "stored-and-deflate.zip!b.txt", MW_OPAQUE, "compression ratio over the limit", NULL, 0);
    expect_member(&l, "zip_bomb_ratio", "stored-and-deflate.zip!a.txt", MW_OPAQUE, NULL, "stored text\n", 12);

    lim = MW_DEFAULT_LIMITS;
    lim.max_member_bytes = 600;
    rc = walk_logged("stored-and-deflate.zip", &lim, &l);
    expect_member(&l, "zip_bomb_ratio", "stored-and-deflate.zip!b.txt", MW_OPAQUE, "larger than the member size limit", NULL, 0);

    lim = MW_DEFAULT_LIMITS;
    lim.max_total_bytes = 231 + 600;
    rc = walk_logged("stored-and-deflate.zip", &lim, &l);
    expect_member(&l, "zip_bomb_ratio", "stored-and-deflate.zip!b.txt", MW_OPAQUE, "past the input's total size limit", NULL, 0);
    lim.max_total_bytes = 231 + 601;
    rc = walk_logged("stored-and-deflate.zip", &lim, &l);
    expect_member(&l, "zip_bomb_ratio", "stored-and-deflate.zip!b.txt", MW_OPAQUE, NULL, NULL, 0);
    clear(&l);
}

static void zip_depth_limit(void) {
    log_t l; memset(&l, 0, sizeof l);
    char a[256] = "deep.zip", d8[256] = "", sib[300], leaf[300];
    int rc = walk_fixture("deep.zip", NULL, &l);
    for (int k = 1; k <= 9; k++) {
        if (k == 9) strcpy(d8, a);
        snprintf(a + strlen(a), sizeof a - strlen(a), "!d%d.zip", k);
    }
    snprintf(sib, sizeof sib, "%s!sib.txt", d8);
    snprintf(leaf, sizeof leaf, "%s!leaf.txt", a);
    CHECK(rc == MW_OK && l.n == 11, "zip_depth_limit: deep.zip, d1..d9 and sib.txt (rc %d, n %d)", rc, l.n);
    expect_member(&l, "zip_depth_limit", d8, MW_ZIP, NULL, NULL, 0);
    expect_member(&l, "zip_depth_limit", a, MW_ZIP, "nested too deep", NULL, 0);
    CHECK(find(&l, leaf) == NULL, "zip_depth_limit: the zip at depth 9 is not opened");
    expect_member(&l, "zip_depth_limit", sib, MW_OPAQUE, NULL, "beside d9\n", 10);
    clear(&l);
}

static int put_excl(const char *path, const char *body) {
    int fd = open(path, O_WRONLY | O_CREAT | O_EXCL, 0644);
    if (fd < 0) return -1;
    int ok = write(fd, body, strlen(body)) == (ssize_t)strlen(body);
    close(fd);
    return ok ? 0 : -1;
}

/* Two names equal after NFC but different in bytes: the one whose bytes sort first is examined,
 * whichever readdir hands out first. A filesystem that merges the spellings (HFS+, APFS) skips this. */
static void walk_nfc_tie(void) {
    static const char *const dec = "e\xcc\x81", *const com = "\xc3\xa9";
    static const char *const dirs[2] = { "nfc_dec_first", "nfc_com_first" };
    for (int order = 0; order < 2; order++) {
        char a[64], b[64];
        md(dirs[order]);
        snprintf(a, sizeof a, "%s/%s", dirs[order], order ? com : dec);
        snprintf(b, sizeof b, "%s/%s", dirs[order], order ? dec : com);
        if (put_excl(a, order ? "C" : "D") != 0 || put_excl(b, order ? "D" : "C") != 0) {
            printf("SKIP: walk_nfc_tie: this filesystem does not hold both spellings of one name\n");
            return;
        }
    }
    for (int order = 0; order < 2; order++) {
        log_t l; memset(&l, 0, sizeof l);
        int rc = walk_logged(dirs[order], NULL, &l);
        CHECK(rc == MW_OK && l.n == 3, "walk_nfc_tie: %s: both spellings are visited (rc %d, n %d)", dirs[order], rc, l.n);
        if (l.n == 3) {
            CHECK(!l.s[1].problem && l.s[1].data && l.s[1].data[0] == 'D',
                  "walk_nfc_tie: %s: the byte-first spelling is examined, whatever the creation order", dirs[order]);
            CHECK(l.s[2].problem && strcmp(l.s[2].problem, "duplicate name") == 0,
                  "walk_nfc_tie: %s: the other has the problem 'duplicate name'", dirs[order]);
        }
        clear(&l);
    }
}

/* The tie between NFC-equal names, without a filesystem: whatever order the
 * container lists them in, the byte-first raw spelling is examined. */
static void walk_children_raw_tie(void) {
    static const char *const dec = "e\xcc\x81", *const com = "\xc3\xa9";
    for (int order = 0; order < 2; order++) {
        log_t l; memset(&l, 0, sizeof l);
        walker w; memset(&w, 0, sizeof w);
        w.lim = &MW_DEFAULT_LIMITS; w.visit = record; w.ctx = &l;
        mw_child kids[2]; memset(kids, 0, sizeof kids);
        const char *raw[2] = { order ? com : dec, order ? dec : com };
        for (int i = 0; i < 2; i++) {
            kids[i].name = strdup(com);
            kids[i].raw = raw[i];
            kids[i].order = (size_t)i;
            kids[i].p = (const uint8_t *)(raw[i] == dec ? "D" : "C");
            kids[i].n = 1;
        }
        int rc = mwi_walk_children(&w, "d", kids, 2, 1);
        CHECK(rc == MW_OK && l.n == 2, "walk_children_raw_tie: order %d: both visited (rc %d, n %d)", order, rc, l.n);
        if (l.n == 2) {
            CHECK(!l.s[0].problem && l.s[0].data && l.s[0].data[0] == 'D',
                  "walk_children_raw_tie: order %d: the byte-first spelling is examined", order);
            CHECK(l.s[1].problem && strcmp(l.s[1].problem, "duplicate name") == 0,
                  "walk_children_raw_tie: order %d: the other has the problem 'duplicate name'", order);
        }
        clear(&l);
    }
}

static void zip_duplicate_names(void) {
    log_t l; memset(&l, 0, sizeof l);
    int rc = walk_fixture("dup.zip", NULL, &l);
    CHECK(rc == MW_OK && l.n == 3, "zip_duplicate_names: both same-named members are visited (rc %d, n %d)", rc, l.n);
    if (l.n == 3) {
        CHECK(strcmp(l.s[1].address, "dup.zip!same.txt") == 0 && !l.s[1].problem && l.s[1].data
              && memcmp(l.s[1].data, "first\n", 6) == 0, "zip_duplicate_names: the first is examined");
        CHECK(strcmp(l.s[2].address, "dup.zip!same.txt") == 0 && l.s[2].problem
              && strcmp(l.s[2].problem, "duplicate name") == 0, "zip_duplicate_names: the second has the problem 'duplicate name'");
    }
    clear(&l);
}

static void zip_truncated(void) {
    log_t l; memset(&l, 0, sizeof l);
    int rc = walk_fixture("truncated.zip", NULL, &l);
    CHECK(rc == MW_OK && l.n == 1 && l.s[0].kind == MW_ZIP && l.s[0].problem,
          "zip_truncated: a zip cut mid-member is one MW_ZIP with a problem (rc %d, n %d)", rc, l.n);
    rc = walk_fixture("truncated-inside.zip", NULL, &l);
    CHECK(rc == MW_OK && l.n == 3, "zip_truncated: the walk completes past a cut zip inside (rc %d, n %d)", rc, l.n);
    const seen *c = find(&l, "truncated-inside.zip!cut.zip");
    CHECK(c && c->kind == MW_ZIP && c->problem, "zip_truncated: the cut zip inside has a problem");
    expect_member(&l, "zip_truncated", "truncated-inside.zip!ok.txt", MW_OPAQUE, NULL, "still visited\n", 14);
    clear(&l);
}

static void zip_member_problems(void) {
    log_t l; memset(&l, 0, sizeof l);
    int rc = walk_fixture("member-problems.zip", NULL, &l);
    CHECK(rc == MW_OK && l.n == 7, "zip_member_problems: the archive and its six members (rc %d, n %d)", rc, l.n);
    expect_member(&l, "zip_member_problems", "member-problems.zip!crc.txt", MW_OPAQUE, "CRC mismatch", NULL, 0);
    expect_member(&l, "zip_member_problems", "member-problems.zip!m12.bin", MW_OPAQUE, "unsupported method 12", NULL, 0);
    expect_member(&l, "zip_member_problems", "member-problems.zip!enc.bin", MW_OPAQUE, "encrypted", NULL, 0);
    expect_member(&l, "zip_member_problems", "member-problems.zip!lies.txt", MW_OPAQUE,
                  "deflate data longer than its declared size", NULL, 0);
    expect_member(&l, "zip_member_problems", "member-problems.zip!extra.txt", MW_OPAQUE, "malformed extra field", NULL, 0);
    expect_member(&l, "zip_member_problems", "member-problems.zip!ok.txt", MW_OPAQUE, NULL, "fine\n", 5);
    clear(&l);
}

static int count_only(const mw_member *m, void *ctx) { (void)m; ++*(int *)ctx; return 0; }

/* Every prefix of each fixture, and each with one byte inverted: the walk
 * completes with MW_OK. Under guard malloc a read past any buffer crashes. */
static void zip_malformed_sweep(void) {
    static const char *const files[] = { "stored-and-deflate.zip", "outer.jar", "zip64.zip", "prefixed.zip",
                                         "hostile.zip", "dup.zip", "crossed.zip", "member-problems.zip", "deep.zip" };
    for (size_t f = 0; f < sizeof files / sizeof *files; f++) {
        char path[PATH_MAX + 64];
        size_t n;
        snprintf(path, sizeof path, "%s/%s", fixdir, files[f]);
        uint8_t *b = slurp(path, &n), *c = malloc(n);
        int bad = 0;
        for (size_t i = 0; i < 2 * n && !bad; i++) {
            int seen_n = 0;
            memcpy(c, b, n);
            if (i >= n) c[i - n] ^= 0xff;
            put("sweep.zip", c, i < n ? i : n);
            int rc = mw_walk("sweep.zip", &MW_DEFAULT_LIMITS, count_only, &seen_n);
            if (rc != MW_OK || seen_n < 1) {
                CHECK(0, "zip_malformed_sweep: %s %s at %zu: rc %d, %d visited", files[f],
                      i < n ? "cut" : "inverted", i < n ? i : i - n, rc, seen_n);
                bad = 1;
            }
        }
        free(b);
        free(c);
    }
}

static void expect_link(const log_t *l, const char *test, const char *addr, const char *target, const char *problem) {
    expect_member(l, test, addr, MW_LINK, problem, NULL, 0);
    const seen *s = find(l, addr);
    if (!s) return;
    if (target)
        CHECK(s->link_target && strcmp(s->link_target, target) == 0, "%s: '%s' links to '%s' (got '%s')", test, addr,
              target, s->link_target ? s->link_target : "(NULL)");
    else
        CHECK(!s->link_target, "%s: '%s' has no link target (got '%s')", test, addr, s->link_target);
    CHECK(s->size == 0 && !s->had_data, "%s: '%s' has no size or bytes", test, addr);
}

static void asar_members(void) {
    log_t l; memset(&l, 0, sizeof l);
    int rc = walk_fixture("members.asar", NULL, &l);
    CHECK(rc == MW_OK, "asar_members: returns MW_OK (got %d)", rc);
    static const char *const want[] = {
        "members.asar", "members.asar!dir", "members.asar!dir/a.js", "members.asar!inner.zip",
        "members.asar!inner.zip!leaf.txt", "members.asar!lib.dylib", "members.asar!top.txt",
    };
    static const mw_kind kinds[] = { MW_ASAR, MW_DIR, MW_OPAQUE, MW_ZIP, MW_OPAQUE, MW_MACHO, MW_OPAQUE };
    expect_order(&l, "asar_members", want, kinds, 7);
    expect_member(&l, "asar_members", "members.asar!dir/a.js", MW_OPAQUE, NULL, "console.log(\"a\")\n", 17);
    expect_member(&l, "asar_members", "members.asar!top.txt", MW_OPAQUE, NULL, "top\n", 4);
    expect_member(&l, "asar_members", "members.asar!inner.zip!leaf.txt", MW_OPAQUE, NULL, "leaf in an asar\n", 16);
    const seen *d = find(&l, "members.asar!dir"), *m = find(&l, "members.asar!lib.dylib");
    CHECK(d && d->size == 0 && !d->had_data, "asar_members: a directory has no size or bytes");
    CHECK(m && m->size == 32, "asar_members: the Mach-O member is its 32 bytes");
    clear(&l);
}

static void asar_links(void) {
    log_t l; memset(&l, 0, sizeof l);
    int rc = walk_fixture("links.asar", NULL, &l);
    CHECK(rc == MW_OK && l.n == 14, "asar_links: the archive and its thirteen members (rc %d, n %d)", rc, l.n);
    expect_link(&l, "asar_links", "links.asar!alias", "links.asar!dir/a.js", NULL);
    expect_link(&l, "asar_links", "links.asar!dot", "links.asar!dir/a.js", NULL);
    expect_link(&l, "asar_links", "links.asar!todir", "links.asar!dir", NULL);
    expect_link(&l, "asar_links", "links.asar!gone", "links.asar!nope", "link target is missing");
    expect_link(&l, "asar_links", "links.asar!up", NULL, "link leaves the input");
    expect_link(&l, "asar_links", "links.asar!abs", NULL, "link leaves the input");
    expect_link(&l, "asar_links", "links.asar!self", NULL, "link cycle");
    expect_link(&l, "asar_links", "links.asar!dir/back", NULL, "link cycle");
    expect_link(&l, "asar_links", "links.asar!ca", NULL, "link cycle");
    expect_link(&l, "asar_links", "links.asar!cb", NULL, "link cycle");
    expect_link(&l, "asar_links", "links.asar!viaup", NULL, "link leaves the input");
    expect_member(&l, "asar_links", "links.asar!dir/a.js", MW_OPAQUE, NULL, "a\n", 2);
    clear(&l);
}

/* d/app.asar from unpacked.asar, beside the app.asar.unpacked it names. */
static void asar_unpacked_tree(const char *d, const char *node) {
    char p[256];
    md(d);
    snprintf(p, sizeof p, "%s/app.asar", d); fixture_copy("unpacked.asar", p);
    snprintf(p, sizeof p, "%s/app.asar.unpacked", d); md(p);
    snprintf(p, sizeof p, "%s/app.asar.unpacked/dir", d); md(p);
    snprintf(p, sizeof p, "%s/app.asar.unpacked/dir/u.txt", d); put_s(p, "unpacked u\n");
    snprintf(p, sizeof p, "%s/app.asar.unpacked/native.node", d); put_s(p, node);
}

static void asar_unpacked(void) {
    log_t l; memset(&l, 0, sizeof l);
    char *node = repeat("n", 4000);
    asar_unpacked_tree("u", node);
    int rc = walk_logged("u", NULL, &l);
    CHECK(rc == MW_OK, "asar_unpacked: returns MW_OK (got %d)", rc);
    expect_member(&l, "asar_unpacked", "u/app.asar", MW_ASAR, NULL, NULL, 0);
    expect_member(&l, "asar_unpacked", "u/app.asar!dir/u.txt", MW_OPAQUE, NULL, "unpacked u\n", 11);
    expect_member(&l, "asar_unpacked", "u/app.asar!p.txt", MW_OPAQUE, NULL, "packed\n", 7);
    const seen *a = find(&l, "u/app.asar!native.node"), *f = find(&l, "u/app.asar.unpacked/native.node");
    CHECK(a && !a->problem && a->size == 4000 && f && memcmp(a->sha256, f->sha256, 32) == 0,
          "asar_unpacked: an unpacked member's size and digest are its file's");

    mw_limits lim = MW_DEFAULT_LIMITS;
    lim.max_member_bytes = 3999;
    walk_logged("u", &lim, &l);
    expect_member(&l, "asar_unpacked", "u/app.asar!native.node", MW_OPAQUE, "larger than the member size limit", NULL, 0);
    expect_member(&l, "asar_unpacked", "u/app.asar!dir/u.txt", MW_OPAQUE, NULL, "unpacked u\n", 11);

    lim = MW_DEFAULT_LIMITS;
    lim.max_total_bytes = 182 + 11 + 4000 - 1;
    walk_logged("u", &lim, &l);
    expect_member(&l, "asar_unpacked", "u/app.asar!native.node", MW_OPAQUE, "past the input's total size limit", NULL, 0);
    lim.max_total_bytes++;
    walk_logged("u", &lim, &l);
    expect_member(&l, "asar_unpacked", "u/app.asar!native.node", MW_OPAQUE, NULL, NULL, 0);

    rc = walk_logged("u/app.asar", NULL, &l);
    CHECK(rc == MW_OK && l.n == 5, "asar_unpacked: an ASAR given as the input is it and its four members (rc %d, n %d)", rc, l.n);
    expect_member(&l, "asar_unpacked", "u/app.asar!native.node", MW_OPAQUE, "unpacked file not reachable", NULL, 0);

    rc = walk_fixture("asar-in.zip", NULL, &l);
    CHECK(rc == MW_OK, "asar_unpacked: asar-in.zip returns MW_OK (got %d)", rc);
    expect_member(&l, "asar_unpacked", "asar-in.zip!app.asar", MW_ASAR, NULL, NULL, 0);
    expect_member(&l, "asar_unpacked", "asar-in.zip!app.asar!native.node", MW_OPAQUE, "unpacked file not reachable", NULL, 0);
    expect_member(&l, "asar_unpacked", "asar-in.zip!app.asar!p.txt", MW_OPAQUE, NULL, "packed\n", 7);
    expect_member(&l, "asar_unpacked", "asar-in.zip!m.asar!inner.zip!leaf.txt", MW_OPAQUE, NULL, "leaf in an asar\n", 16);
    md("z"); md("z/asar-in.zip.unpacked");
    fixture_copy("asar-in.zip", "z/asar-in.zip");
    put_s("z/asar-in.zip.unpacked/native.node", "beside the zip\n");
    walk_logged("z", NULL, &l);
    expect_member(&l, "asar_unpacked", "z/asar-in.zip!app.asar!native.node", MW_OPAQUE, "unpacked file not reachable", NULL, 0);
    lim = MW_DEFAULT_LIMITS;
    lim.max_depth = 0;
    walk_logged("asar-in.zip", &lim, &l);
    expect_member(&l, "asar_unpacked", "asar-in.zip!app.asar", MW_ASAR, "nested too deep", NULL, 0);
    CHECK(!find(&l, "asar-in.zip!app.asar!p.txt"), "asar_unpacked: an ASAR past the depth limit is not opened");
    free(node);
    clear(&l);
}

static void asar_unpacked_missing(void) {
    log_t l; memset(&l, 0, sizeof l);
    md("um");
    fixture_copy("unpacked.asar", "um/app.asar");
    walk_logged("um", NULL, &l);
    expect_member(&l, "asar_unpacked_missing", "um/app.asar!native.node", MW_OPAQUE, "unpacked file missing", NULL, 0);
    expect_member(&l, "asar_unpacked_missing", "um/app.asar!p.txt", MW_OPAQUE, NULL, "packed\n", 7);

    asar_unpacked_tree("um2", "node\n");
    if (unlink("um2/app.asar.unpacked/dir/u.txt") != 0) { printf("FAIL: unlink\n"); fails++; }
    if (unlink("um2/app.asar.unpacked/native.node") != 0) { printf("FAIL: unlink\n"); fails++; }
    put_s("um2/secret", "outside\n");
    ln("../../secret", "um2/app.asar.unpacked/dir/u.txt");
    md("um2/app.asar.unpacked/native.node");
    walk_logged("um2", NULL, &l);
    expect_member(&l, "asar_unpacked_missing", "um2/app.asar!dir/u.txt", MW_OPAQUE, "unpacked file is behind a link", NULL, 0);
    expect_member(&l, "asar_unpacked_missing", "um2/app.asar!native.node", MW_OPAQUE, "unpacked file is not a regular file", NULL, 0);

    md("um3"); md("um3/real"); md("um3/real/dir");
    fixture_copy("unpacked.asar", "um3/app.asar");
    put_s("um3/real/native.node", "node\n");
    ln("real", "um3/app.asar.unpacked");
    walk_logged("um3", NULL, &l);
    expect_member(&l, "asar_unpacked_missing", "um3/app.asar!native.node", MW_OPAQUE, "unpacked file is behind a link", NULL, 0);
    clear(&l);
}

static void asar_offset_out_of_range(void) {
    log_t l; memset(&l, 0, sizeof l);
    int rc = walk_fixture("range.asar", NULL, &l);
    CHECK(rc == MW_OK && l.n == 11, "asar_offset_out_of_range: the archive and its ten members (rc %d, n %d)", rc, l.n);
    expect_member(&l, "asar_offset_out_of_range", "range.asar!ok", MW_OPAQUE, NULL, "ok\n", 3);
    expect_member(&l, "asar_offset_out_of_range", "range.asar!numoff", MW_OPAQUE, NULL, "ok\n", 3);
    expect_member(&l, "asar_offset_out_of_range", "range.asar!edge", MW_OPAQUE, NULL, "", 0);
    static const char *const out[] = { "range.asar!past", "range.asar!far", "range.asar!long" };
    for (int i = 0; i < 3; i++) {
        expect_member(&l, "asar_offset_out_of_range", out[i], MW_OPAQUE, "member data out of range", NULL, 0);
        const seen *s = find(&l, out[i]);
        CHECK(s && !s->had_data, "asar_offset_out_of_range: '%s' gets no bytes", out[i]);
    }
    static const char *const bad[] = { "range.asar!big", "range.asar!neg", "range.asar!nosize", "range.asar!notobj" };
    for (int i = 0; i < 4; i++)
        expect_member(&l, "asar_offset_out_of_range", bad[i], MW_OPAQUE, "malformed asar entry", NULL, 0);
    clear(&l);
}

static void asar_hostile_names(void) {
    log_t l; memset(&l, 0, sizeof l);
    md("hn"); md("hn/app.asar.unpacked");
    fixture_copy("hostile.asar", "hn/app.asar");
    put_s("hn/app.asar.unpacked/y", "y\n");
    put_s("hn/x", "outside\n");
    int rc = walk_logged("hn", NULL, &l);
    CHECK(rc == MW_OK, "asar_hostile_names: returns MW_OK (got %d)", rc);
    expect_member(&l, "asar_hostile_names", "hn/app.asar!..", MW_DIR, NULL, NULL, 0);
    expect_member(&l, "asar_hostile_names", "hn/app.asar!../x", MW_OPAQUE, "unpacked file escapes its directory", NULL, 0);
    const seen *x = find(&l, "hn/app.asar!../x");
    CHECK(x && !x->had_data, "asar_hostile_names: a key escaping the unpacked directory reads nothing");
    expect_member(&l, "asar_hostile_names", "hn/app.asar!d/..", MW_DIR, NULL, NULL, 0);
    expect_member(&l, "asar_hostile_names", "hn/app.asar!d/../y", MW_OPAQUE, NULL, "y\n", 2);
    expect_member(&l, "asar_hostile_names", "hn/app.asar!a!!b", MW_OPAQUE, NULL, "A", 1);
    expect_member(&l, "asar_hostile_names", "hn/app.asar!", MW_OPAQUE, "bad name", NULL, 0);
    expect_member(&l, "asar_hostile_names", "hn/app.asar!n", MW_OPAQUE, "bad name", NULL, 0);
    expect_member(&l, "asar_hostile_names", "hn/app.asar!/abs", MW_OPAQUE, "bad name", NULL, 0);
    expect_member(&l, "asar_hostile_names", "hn/app.asar!s/l", MW_OPAQUE, "bad name", NULL, 0);
    expect_member(&l, "asar_hostile_names", "hn/app.asar!\xc3\xa9", MW_OPAQUE, NULL, "B", 1);
    expect_member(&l, "asar_hostile_names", "hn/app.asar!\xf0\x9f\x98\x80", MW_OPAQUE, NULL, "C", 1);
    expect_member(&l, "asar_hostile_names", "hn/app.asar!q\"\\\t", MW_OPAQUE, NULL, "A", 1);
    expect_member(&l, "asar_hostile_names", "hn/app.asar!bad", MW_DIR, "bad name", NULL, 0);
    CHECK(!find(&l, "hn/app.asar!bad/inner"), "asar_hostile_names: a badly named directory's members are not visited");
    int dups = 0;
    for (int i = 0; i < l.n && i < 64; i++)
        if (strcmp(l.s[i].address, "hn/app.asar!dup") == 0)
            dups += l.s[i].problem && strcmp(l.s[i].problem, "duplicate name") == 0 ? 10 : 1;
    CHECK(dups == 11, "asar_hostile_names: both 'dup' keys are visited, the second with 'duplicate name' (%d)", dups);
    clear(&l);
}

/* An ASAR of index json and data: the pickles as Chromium writes them. */
static size_t asar_bytes(uint8_t *out, const char *json, const char *data) {
    size_t j = strlen(json), pl = (4 + j + 3) / 4 * 4, d = strlen(data);
    memset(out, 0, 16 + pl + d);
    uint32_t v[4] = { 4, (uint32_t)pl + 4, (uint32_t)pl, (uint32_t)j };
    for (int i = 0; i < 4; i++)
        for (int b = 0; b < 4; b++) out[4 * i + b] = (uint8_t)(v[i] >> 8 * b);
    memcpy(out + 16, json, j);
    memcpy(out + 12 + pl, data, d);
    return 12 + pl + d;
}

static void asar_malformed_header(void) {
    log_t l; memset(&l, 0, sizeof l);
    static uint8_t b[8192];
    static const char *const bad[] = {
        "{\"files\":{\"a\":{\"size\":1.5,\"offset\":\"0\"}}}",
        "{\"files\":{\"a\":{\"size\":1e1,\"offset\":\"0\"}}}",
        "{\"files\":{\"a\":",
        "{\"files\":{\"\\ud800\":{\"size\":1,\"offset\":\"0\"}}}",
        "{\"files\":{\"\\udc00x\":{\"size\":1,\"offset\":\"0\"}}}",
        "{\"files\":{\"\\x\":{\"size\":1,\"offset\":\"0\"}}}",
        "{\"files\":{\"\\u12\":{\"size\":1,\"offset\":\"0\"}}}",
        "{\"files\":{\"a\tb\":{\"size\":1,\"offset\":\"0\"}}}",
        "{\"files\":{}} x",
        "{\"other\":1}",
        "{\"files\":[]}",
        "{\"files\":{\"a\":{\"size\":1,\"offset\":\"0\",\"x\":nul}}}",
        "{\"files\":{\"a\" {\"size\":1}}}",
        "{\"files\":{\"a\":{\"size\":1,\"offset\":\"0\"},}}",
        "{\"files\":{\"a\":{\"size\":1,\"offset\":\"0\",\"x\":[1,]}}}",
    };
    for (size_t i = 0; i < sizeof bad / sizeof *bad; i++) {
        put("bad.asar", b, asar_bytes(b, bad[i], "A"));
        int rc = walk_logged("bad.asar", NULL, &l);
        CHECK(rc == MW_OK && l.n == 1 && l.s[0].kind == MW_ASAR && l.s[0].problem
              && strcmp(l.s[0].problem, "malformed asar header") == 0,
              "asar_malformed_header: %s is one MW_ASAR with 'malformed asar header' (rc %d, n %d, %s)", bad[i], rc, l.n,
              l.n ? l.s[0].problem ? l.s[0].problem : "(none)" : "");
    }
    static const char *const cut[] = { "{\"files\":{\"\\u1\"", "{\"files\":{\"\\ud800\"", "{\"files\":{\"a\\" };
    for (size_t i = 0; i < sizeof cut / sizeof *cut; i++) {
        size_t j = strlen(cut[i]);
        uint32_t v[4] = { 4, (uint32_t)j + 8, (uint32_t)j + 4, (uint32_t)j };
        for (int k = 0; k < 4; k++)
            for (int x = 0; x < 4; x++) b[4 * k + x] = (uint8_t)(v[k] >> 8 * x);
        memcpy(b + 16, cut[i], j);
        put("cut.asar", b, 16 + j);
        int rc = walk_logged("cut.asar", NULL, &l);
        CHECK(rc == MW_OK && l.n == 1 && l.s[0].problem && strcmp(l.s[0].problem, "malformed asar header") == 0,
              "asar_malformed_header: %s, ending the file, is 'malformed asar header'", cut[i]);
    }
    put("ok.asar", b, asar_bytes(b, "{\"z\":[true,false,null,-1,{\"k\":\"\\u00e9\\n\"}],\"files\":{\"a\":{\"size\":1,\"offset\":\"0\"}}}", "A"));
    int rc = walk_logged("ok.asar", NULL, &l);
    CHECK(rc == MW_OK && l.n == 2, "asar_malformed_header: other keys and every JSON value are read past (rc %d, n %d)", rc, l.n);
    expect_member(&l, "asar_malformed_header", "ok.asar!a", MW_OPAQUE, NULL, "A", 1);

    for (int deep = 0; deep < 2; deep++) {
        int levels = deep ? 200 : 100;
        char *j = malloc(32 * (size_t)levels + 64), *o = j;
        o += sprintf(o, "{\"files\":");
        for (int i = 0; i < levels; i++) o += sprintf(o, "{\"d\":{\"files\":");
        o += sprintf(o, "{\"f\":{\"size\":1,\"offset\":\"0\"}}");
        for (int i = 0; i < levels; i++) o += sprintf(o, "}}");
        o += sprintf(o, "}");
        put("deep.asar", b, asar_bytes(b, j, "A"));
        free(j);
        rc = walk_logged("deep.asar", NULL, &l);
        if (deep)
            CHECK(rc == MW_OK && l.n == 1 && l.s[0].problem && strcmp(l.s[0].problem, "malformed asar header") == 0,
                  "asar_malformed_header: an index nested 400 deep is 'malformed asar header' (rc %d, n %d)", rc, l.n);
        else
            CHECK(rc == MW_OK && l.n == 102 && !l.s[0].problem && !l.s[63].problem,
                  "asar_malformed_header: an index 100 directories deep is read (rc %d, n %d)", rc, l.n);
    }

    size_t n = asar_bytes(b, "{\"files\":{}}", "");
    put("empty.asar", b, n);
    rc = walk_logged("empty.asar", NULL, &l);
    CHECK(rc == MW_OK && l.n == 1 && l.s[0].kind == MW_ASAR && !l.s[0].problem, "asar_malformed_header: an empty ASAR is no problem");
    static const struct { size_t at; uint8_t v; } near[] = { { 4, 0xff }, { 8, 0xfe }, { 12, 0xfd }, { 16, '[' }, { 0, 5 } };
    for (size_t i = 0; i < sizeof near / sizeof *near; i++) {
        uint8_t c[64];
        memcpy(c, b, n);
        c[near[i].at] = near[i].v;
        put("near.asar", c, n);
        rc = walk_logged("near.asar", NULL, &l);
        CHECK(rc == MW_OK && l.n == 1 && l.s[0].kind == MW_OPAQUE,
              "asar_malformed_header: inconsistent pickle byte %zu makes it opaque, not an ASAR (%s)", near[i].at,
              l.n ? mw_kind_name(l.s[0].kind) : "");
    }
    clear(&l);
}

/* One 20000-byte directory key holding 1000 files: every member's path
 * repeats the key, 20 MB of names from a 50 KB index. */
static void asar_path_amplification(void) {
    log_t l; memset(&l, 0, sizeof l);
    const size_t key = 20000, kids = 1000;
    char *j = malloc(key + kids * 48 + 64), *o = j;
    o += sprintf(o, "{\"files\":{\"");
    memset(o, 'k', key); o += key;
    o += sprintf(o, "\":{\"files\":{");
    for (size_t i = 0; i < kids; i++) o += sprintf(o, "%s\"f%zu\":{\"size\":1,\"offset\":\"0\"}", i ? "," : "", i);
    o += sprintf(o, "}}}}");
    size_t jl = (size_t)(o - j), pl = (4 + jl + 3) / 4 * 4;
    uint8_t *b = calloc(1, 16 + pl + 1);
    uint32_t v[4] = { 4, (uint32_t)pl + 4, (uint32_t)pl, (uint32_t)jl };
    for (int i = 0; i < 4; i++)
        for (int x = 0; x < 4; x++) b[4 * i + x] = (uint8_t)(v[i] >> 8 * x);
    memcpy(b + 16, j, jl);
    b[12 + pl] = 'A';
    put("amp.asar", b, 12 + pl + 1);
    int rc = walk_logged("amp.asar", NULL, &l);
    CHECK(rc == MW_OK && l.n == 1 && l.s[0].kind == MW_ASAR && l.s[0].problem
          && strcmp(l.s[0].problem, "malformed asar header") == 0,
          "asar_path_amplification: paths far longer than the index are 'malformed asar header' (rc %d, n %d, %s)", rc, l.n,
          l.n && l.s[0].problem ? l.s[0].problem : "(none)");
    free(j);
    free(b);
    clear(&l);
}

/* tests/fixtures/walk/electron-asar-4.3.4.asar, written by @electron/asar
 * itself (README.md beside it), beside its unpacked directory. */
static void asar_electron_tool(void) {
    log_t l; memset(&l, 0, sizeof l);
    md("et"); md("et/electron-asar-4.3.4.asar.unpacked");
    fixture_copy("electron-asar-4.3.4.asar", "et/electron-asar-4.3.4.asar");
    put("et/electron-asar-4.3.4.asar.unpacked/native.node", "\x7f" "ELF", 4);
    int rc = walk_logged("et", NULL, &l);
    CHECK(rc == MW_OK, "asar_electron_tool: returns MW_OK (got %d)", rc);
    const char *t = "asar_electron_tool", *ar = "et/electron-asar-4.3.4.asar";
    char a[128];
    expect_member(&l, t, ar, MW_ASAR, NULL, NULL, 0);
    snprintf(a, sizeof a, "%s!a.js", ar);
    expect_member(&l, t, a, MW_OPAQUE, NULL, NULL, 0);
    const seen *js = find(&l, a);
    char h[65];
    CHECK(js && js->size == 6 && strcmp(hex(js->sha256, h), "5891b5b522d5df086d0ff0b110fbd9d21bb4fc7163af34d08286a2e846f6be03") == 0,
          "asar_electron_tool: a.js is 6 bytes with its recorded SHA-256");
    snprintf(a, sizeof a, "%s!dir", ar);
    expect_member(&l, t, a, MW_DIR, NULL, NULL, 0);
    snprintf(a, sizeof a, "%s!dir/b.txt", ar);
    expect_member(&l, t, a, MW_OPAQUE, NULL, NULL, 0);
    const seen *bt = find(&l, a);
    CHECK(bt && bt->size == 100, "asar_electron_tool: dir/b.txt is 100 bytes");
    char target[128];
    snprintf(a, sizeof a, "%s!dir/l", ar);
    snprintf(target, sizeof target, "%s!dir/a.js", ar);
    expect_link(&l, t, a, target, "link target is missing");
    snprintf(a, sizeof a, "%s!native.node", ar);
    expect_member(&l, t, a, MW_OPAQUE, NULL, "\x7f" "ELF", 4);
    clear(&l);
}

/* Every prefix of each ASAR fixture, and each with one byte inverted, walked
 * beside an app.asar.unpacked: the walk completes with MW_OK. */
static void asar_malformed_sweep(void) {
    static const char *const files[] = { "members.asar", "links.asar", "unpacked.asar", "range.asar", "hostile.asar", "asar-in.zip",
                                         "electron-asar-4.3.4.asar" };
    char *node = repeat("n", 4000);
    asar_unpacked_tree("sw", node);
    put_s("sw/app.asar.unpacked/y", "y\n");
    free(node);
    for (size_t f = 0; f < sizeof files / sizeof *files; f++) {
        char path[PATH_MAX + 64];
        size_t n;
        snprintf(path, sizeof path, "%s/%s", fixdir, files[f]);
        uint8_t *b = slurp(path, &n), *c = malloc(n);
        int bad = 0;
        for (size_t i = 0; i < 2 * n && !bad; i++) {
            int seen_n = 0;
            memcpy(c, b, n);
            if (i >= n) c[i - n] ^= 0xff;
            put("sw/app.asar", c, i < n ? i : n);
            int rc = mw_walk("sw", &MW_DEFAULT_LIMITS, count_only, &seen_n);
            if (rc != MW_OK || seen_n < 2) {
                CHECK(0, "asar_malformed_sweep: %s %s at %zu: rc %d, %d visited", files[f],
                      i < n ? "cut" : "inverted", i < n ? i : i - n, rc, seen_n);
                bad = 1;
            }
        }
        free(b);
        free(c);
    }
}

static void zip_symlink(void) {
    log_t l; memset(&l, 0, sizeof l);
    int rc = walk_fixture("links.zip", NULL, &l);
    CHECK(rc == MW_OK && l.n == 4, "zip_symlink: the archive and its three members (rc %d, n %d)", rc, l.n);
    expect_link(&l, "zip_symlink", "links.zip!F.framework/F", "links.zip!F.framework/Versions/Current/F", NULL);
    expect_link(&l, "zip_symlink", "links.zip!F.framework/Versions/Current", "links.zip!F.framework/Versions/A", NULL);
    expect_member(&l, "zip_symlink", "links.zip!F.framework/Versions/A/F", MW_MACHO, NULL, NULL, 0);
    const seen *link = find(&l, "links.zip!F.framework/F");
    CHECK(link && !link->had_data && link->size == 0, "zip_symlink: a link has no bytes of its own");
    clear(&l);
}

static void zip_symlink_escape(void) {
    log_t l; memset(&l, 0, sizeof l);
    int rc = walk_fixture("links-escape.zip", NULL, &l);
    CHECK(rc == MW_OK, "zip_symlink_escape: the walk completes (got %d)", rc);
    expect_no_target(&l, "zip_symlink_escape", "links-escape.zip!d/up", "link leaves the input");
    expect_no_target(&l, "zip_symlink_escape", "links-escape.zip!d/abs", "link leaves the input");
    expect_link(&l, "zip_symlink_escape", "links-escape.zip!d/ok", "links-escape.zip!d/x", NULL);
    expect_no_target(&l, "zip_symlink_escape", "links-escape.zip!ca", "link cycle");
    expect_no_target(&l, "zip_symlink_escape", "links-escape.zip!cb", "link cycle");
    expect_no_target(&l, "zip_symlink_escape", "links-escape.zip!a/l", "link cycle");
    expect_no_target(&l, "zip_symlink_escape", "links-escape.zip!b/l", "link cycle");
    clear(&l);
}

/* A fat file copied to every offset in a malloc'd buffer parses to the slices
 * of the aligned copy. On x86_64 this cannot see a misaligned load; it pins
 * the result, and the sanitizer run is what sees the load. */
static void fat_unaligned(void) {
    char path[PATH_MAX + 64];
    size_t n;
    snprintf(path, sizeof path, "%s/fat.macho", fixdir);
    uint8_t *fat = slurp(path, &n), *buf = malloc(n + 16);
    mfat_arch64 *want = NULL;
    uint32_t nwant = 0;
    CHECK(mfat_parse_any(fat, n, &want, &nwant) == 0 && nwant == 2, "fat_unaligned: the fixture parses (%u slices)", nwant);
    for (size_t off = 1; off < 8 && nwant == 2; off++) {
        mfat_arch64 *got = NULL;
        uint32_t ngot = 0;
        memcpy(buf + off, fat, n);
        int r = mfat_parse_any(buf + off, n, &got, &ngot);
        int same = r == 0 && ngot == nwant;
        for (uint32_t i = 0; same && i < nwant; i++)
            same = got[i].cputype == want[i].cputype && got[i].cpusubtype == want[i].cpusubtype
                   && got[i].offset == want[i].offset && got[i].size == want[i].size && got[i].align == want[i].align;
        CHECK(same, "fat_unaligned: the copy at offset %zu parses to the same slices (rc %d)", off, r);
        free(got);
    }
    free(want);
    free(fat);
    free(buf);
}

static int alloc_allowed;
static void *fail_alloc(size_t n) { return alloc_allowed-- > 0 ? malloc(n) : NULL; }

/* Out of memory ends the walk with MW_NOMEM: never a member's problem, and never
 * "unreadable" for the input itself. */
static void walk_nomem(void) {
    log_t l; memset(&l, 0, sizeof l);
    md("oom"); md("oom/d");
    put_s("oom/d/f", "some bytes\n");
    put_s("oom/top.txt", "t\n");
    mwi_alloc = fail_alloc;
    alloc_allowed = 0;
    int dir_rc = walk_logged("oom", NULL, &l);
    clear(&l);
    int file_rc = walk_logged("oom/top.txt", NULL, &l);
    clear(&l);
    fixture_copy("stored-and-deflate.zip", "oomz.zip");
    alloc_allowed = 1;   /* the archive is read; its deflated member is not inflated */
    int zip_rc = walk_logged("oomz.zip", NULL, &l);
    clear(&l);
    mwi_alloc = malloc;
    CHECK(dir_rc == MW_NOMEM, "walk_nomem: a file read in a directory is MW_NOMEM (got %d)", dir_rc);
    CHECK(file_rc == MW_NOMEM, "walk_nomem: the input file's read is MW_NOMEM (got %d)", file_rc);
    CHECK(zip_rc == MW_NOMEM, "walk_nomem: inflating a member is MW_NOMEM (got %d)", zip_rc);
}


/* A stored zip of the entries; a link is made on Unix with S_IFLNK and holds its target. */
typedef struct { const char *name; const char *data; int is_link; } zent;

static void le_put(uint8_t *p, uint64_t v, int n) { for (int i = 0; i < n; i++) p[i] = (uint8_t)(v >> (8 * i)); }

static uint8_t *build_zip(const zent *e, size_t k, size_t *out) {
    size_t cap = 22;
    for (size_t i = 0; i < k; i++) cap += 76 + 2 * strlen(e[i].name) + strlen(e[i].data);
    uint8_t *b = calloc(1, cap), *cd;
    size_t o = 0, cdo = 0, *lho = calloc(k, sizeof *lho);
    for (size_t i = 0; i < k; i++) {
        size_t nl = strlen(e[i].name), dl = strlen(e[i].data);
        uint8_t *h = b + o;
        lho[i] = o;
        le_put(h, 0x04034b50, 4); le_put(h + 4, 20, 2);
        le_put(h + 14, mgz_crc32(0, (const uint8_t *)e[i].data, dl), 4); le_put(h + 18, dl, 4); le_put(h + 22, dl, 4);
        le_put(h + 26, nl, 2);
        memcpy(h + 30, e[i].name, nl); memcpy(h + 30 + nl, e[i].data, dl);
        o += 30 + nl + dl;
    }
    cd = b + o;
    for (size_t i = 0; i < k; i++) {
        size_t nl = strlen(e[i].name), dl = strlen(e[i].data);
        uint8_t *h = cd + cdo;
        le_put(h, 0x02014b50, 4); le_put(h + 4, 0x0314, 2); le_put(h + 6, 20, 2);
        le_put(h + 16, mgz_crc32(0, (const uint8_t *)e[i].data, dl), 4); le_put(h + 20, dl, 4); le_put(h + 24, dl, 4);
        le_put(h + 28, nl, 2);
        le_put(h + 38, (uint64_t)(e[i].is_link ? 0120755 : 0100644) << 16, 4);
        le_put(h + 42, lho[i], 4);
        memcpy(h + 46, e[i].name, nl);
        cdo += 46 + nl;
    }
    uint8_t *end = cd + cdo;
    le_put(end, 0x06054b50, 4); le_put(end + 8, k, 2); le_put(end + 10, k, 2); le_put(end + 12, cdo, 4); le_put(end + 16, o, 4);
    *out = o + cdo + 22;
    free(lho);
    return b;
}

typedef struct { int links, problems; } link_tally;
static int tally_links(const mw_member *m, void *ctx) {
    link_tally *t = ctx;
    if (m->kind == MW_LINK) { t->links++; if (m->problem) t->problems++; }
    return 0;
}

/* N links to t/, which holds M links of its own and N more members: each of the
 * N links scans exactly t's M links, however many other links and members the
 * archive has; and the budget stops the count. */
static void zip_scan_linear(void) {
    enum { N = 2000, M = 10 };
    static char names[2 * N + M][24];
    static zent e[2 * N + M];
    for (int i = 0; i < N; i++) {
        snprintf(names[i], sizeof names[i], "t/f%d", i);
        e[i] = (zent){ names[i], "x", 0 };
        snprintf(names[N + i], sizeof names[N + i], "l/%d", i);
        e[N + i] = (zent){ names[N + i], "../t", 1 };
    }
    for (int i = 0; i < M; i++) {
        snprintf(names[2 * N + i], sizeof names[2 * N + i], "t/m%d", i);
        e[2 * N + i] = (zent){ names[2 * N + i], "../x", 1 };
    }
    size_t n;
    uint8_t *z = build_zip(e, 2 * N + M, &n);
    put("scan.zip", z, n);
    free(z);
    link_tally t = { 0, 0 };
    mwi_scan_steps = 0;
    int rc = mw_walk("scan.zip", &MW_DEFAULT_LIMITS, tally_links, &t);
    CHECK(rc == MW_OK && t.links == N + M, "zip_scan_linear: %d links (rc %d, %d links)", N + M, rc, t.links);
    CHECK(t.problems == M, "zip_scan_linear: only the %d links to a missing x have a problem (%d)", M, t.problems);
    CHECK(mwi_scan_steps == (uint64_t)N * M, "zip_scan_linear: %d links scan %d each, %llu examined", N, M, (unsigned long long)mwi_scan_steps);
    uint64_t was = mwi_link_budget;
    mwi_link_budget = 1000;
    mwi_scan_steps = 0;
    t.links = t.problems = 0;
    rc = mw_walk("scan.zip", &MW_DEFAULT_LIMITS, tally_links, &t);
    mwi_link_budget = was;
    CHECK(rc == MW_OK && mwi_scan_steps == 1000, "zip_scan_linear: a budget of 1000 stops the count there (rc %d, %llu)", rc,
          (unsigned long long)mwi_scan_steps);
}

/* The scan visits a directory's entries in sorted order, so the budget runs out
 * at the same entry on every host: B_back sorts before a1.. bytewise, after them
 * in a case-insensitive listing. */
static void walk_scan_order(void) {
    log_t l; memset(&l, 0, sizeof l);
    md("ord"); md("ord/a"); md("ord/d");
    put_s("ord/d/a1", "1"); put_s("ord/d/a2", "2"); put_s("ord/d/a3", "3");
    ln("../a", "ord/d/B_back");
    ln("../d", "ord/a/L");
    uint64_t was = mwi_link_budget;
    mwi_link_budget = 3;
    for (int reversed = 0; reversed < 2; reversed++) {
        mwi_list_reversed = reversed;
        int rc = walk_logged("ord", NULL, &l);
        CHECK(rc == MW_OK, "walk_scan_order: the walk completes (got %d)", rc);
        expect_no_target(&l, "walk_scan_order", "ord/a/L", "link cycle");
    }
    mwi_list_reversed = 0;
    mwi_link_budget = was;
    clear(&l);
}

/* A directory that can be listed but not searched: its entries cannot be examined. */
static void walk_scan_unsearchable(void) {
    log_t l; memset(&l, 0, sizeof l);
    if (geteuid() == 0) { printf("SKIP: walk_scan_unsearchable: root searches any directory\n"); return; }
    md("uns"); md("uns/nox");
    put_s("uns/nox/x", "x");
    ln("../x", "uns/nox/up");
    ln("nox", "uns/L");
    if (chmod("uns/nox", 0444) != 0) { printf("FAIL: chmod\n"); fails++; return; }
    int rc = walk_logged("uns", NULL, &l);
    chmod("uns/nox", 0755);
    CHECK(rc == MW_OK, "walk_scan_unsearchable: the walk completes (got %d)", rc);
    expect_link(&l, "walk_scan_unsearchable", "uns/L", "uns/nox", NULL);
    clear(&l);
}

static void walk_link_nomem(void) {
    log_t l; memset(&l, 0, sizeof l);
    md("lnm"); put_s("lnm/t", "t");
    ln("b", "lnm/a");
    ln("t", "lnm/b");
    mwi_alloc = fail_alloc;
    alloc_allowed = 1;
    int rc = walk_logged("lnm", NULL, &l);
    CHECK(rc == MW_NOMEM, "walk_link_nomem: out of memory reading a link mid-chain is MW_NOMEM (got %d)", rc);
    md("lnt"); put_s("lnt/t", "t"); ln("t", "lnt/a");
    alloc_allowed = 1;   /* the link is resolved; its text is not read */
    rc = walk_logged("lnt", NULL, &l);
    mwi_alloc = malloc;
    CHECK(rc == MW_NOMEM, "walk_link_nomem: out of memory reading a link's text is MW_NOMEM (got %d)", rc);
    clear(&l);
}

/* A target spelled NFD names the member stored as NFC. */
static void zip_symlink_nfc(void) {
    log_t l; memset(&l, 0, sizeof l);
    static const zent e[] = { { "caf\xc3\xa9", "x", 0 }, { "l", "cafe\xcc\x81", 1 } };
    size_t n;
    uint8_t *z = build_zip(e, 2, &n);
    put("nfc.zip", z, n);
    free(z);
    int rc = walk_logged("nfc.zip", NULL, &l);
    CHECK(rc == MW_OK, "zip_symlink_nfc: the walk completes (got %d)", rc);
    expect_link(&l, "zip_symlink_nfc", "nfc.zip!l", "nfc.zip!caf\xc3\xa9", NULL);
    clear(&l);
}

static void walk_kind_names(void) {
    static const char *const want[] = { "dir", "link", "macho", "fat", "slice", "ar", "zip", "asar", "opaque" };
    for (int k = MW_DIR; k <= MW_OPAQUE; k++)
        CHECK(strcmp(mw_kind_name((mw_kind)k), want[k]) == 0, "mw_kind_name(%d) is '%s'", k, mw_kind_name((mw_kind)k));
}

static void expect_mode(const log_t *l, const char *test, const char *addr, int mode) {
    const seen *s = find(l, addr);
    CHECK(s && s->mode == mode, "%s: '%s' has mode %d (got %d)", test, addr, mode, s ? s->mode : -2);
}

static void expect_text(const char *test, const char *what, const char *addr, const char *got, const char *want) {
    CHECK(want ? got && !strcmp(got, want) : !got, "%s: '%s' has the %s '%s' (got '%s')", test, addr, what,
          want ? want : "(null)", got ? got : "(null)");
}

static void expect_raw_name(const log_t *l, const char *test, const char *addr, const char *raw) {
    const seen *s = find(l, addr);
    CHECK(s != NULL, "%s: '%s' is visited", test, addr);
    if (s) expect_text(test, "raw name", addr, s->raw_name, raw);
}

static void expect_link_text(const log_t *l, const char *test, const char *addr, const char *text) {
    const seen *s = find(l, addr);
    CHECK(s != NULL, "%s: '%s' is visited", test, addr);
    if (s) expect_text(test, "link text", addr, s->link_text, text);
}

static void walk_modes(void) {
    log_t l; memset(&l, 0, sizeof l);
    const char *t = "walk_modes";
    static const struct { const char *name; mode_t on_disk; int mode; } files[] = {
        { "modes/owner", 0700, 0755 }, { "modes/group", 0610, 0755 }, { "modes/other", 0601, 0755 },
        { "modes/none", 0600, 0644 }, { "modes/wide", 0666, 0644 },
    };
    md("modes"); md("modes/d");
    for (size_t i = 0; i < sizeof files / sizeof *files; i++) {
        put_s(files[i].name, "x");
        CHECK(chmod(files[i].name, files[i].on_disk) == 0, "%s: chmod %s", t, files[i].name);
    }
    uint8_t f[0x2000];
    memset(f, 0, sizeof f);
    be32(f, 0xcafebabfu); be32(f + 4, 1);
    be32(f + 8, 0x01000007u); be32(f + 12, 3); be64(f + 16, 0x1000); be64(f + 24, 0x800); be32(f + 32, 12);
    put("modes/fat", f, sizeof f);
    CHECK(chmod("modes/fat", 0755) == 0, "%s: chmod", t);
    CHECK(walk_logged("modes", NULL, &l) == MW_OK, "%s: the walk completes", t);
    for (size_t i = 0; i < sizeof files / sizeof *files; i++) expect_mode(&l, t, files[i].name, files[i].mode);
    expect_mode(&l, t, "modes", 0755);
    expect_mode(&l, t, "modes/d", 0755);
    expect_mode(&l, t, "modes/fat", 0755);
    expect_mode(&l, t, "modes/fat!x86_64", -1);
    CHECK(walk_logged("modes/owner", NULL, &l) == MW_OK, "%s: the walk completes", t);
    expect_mode(&l, t, "modes/owner", 0755);

    CHECK(walk_fixture("members.asar", NULL, &l) == MW_OK, "%s: the walk completes", t);
    expect_mode(&l, t, "members.asar!top.txt", 0755);
    expect_mode(&l, t, "members.asar!dir/a.js", 0644);
    expect_mode(&l, t, "members.asar!dir", -1);
    expect_mode(&l, t, "members.asar!inner.zip!leaf.txt", -1);
    CHECK(walk_fixture("links.asar", NULL, &l) == MW_OK, "%s: the walk completes", t);
    expect_mode(&l, t, "links.asar!alias", -1);
    CHECK(walk_fixture("links.zip", NULL, &l) == MW_OK, "%s: the walk completes", t);
    expect_mode(&l, t, "links.zip!F.framework/F", -1);
    md("modes-l"); put_s("modes-l/f", "f");
    ln("f", "modes-l/ok"); ln("gone", "modes-l/dangle"); ln("/etc", "modes-l/out"); ln(".", "modes-l/self");
    int odd = symlink("f", "modes-l/\xff") == 0;   /* a name that is not UTF-8, where the disk holds one */
    CHECK(walk_logged("modes-l", NULL, &l) == MW_OK, "%s: the walk completes", t);
    int links = 0;
    for (int i = 0; i < l.n && i < 64; i++) {
        if (l.s[i].kind != MW_LINK) continue;
        links++;
        CHECK(l.s[i].mode == -1, "%s: the link '%s' has mode -1 (got %d)", t, l.s[i].address, l.s[i].mode);
    }
    CHECK(links == 4 + odd, "%s: %d links (got %d)", t, 4 + odd, links);
    CHECK(walk_fixture("stored-and-deflate.zip", NULL, &l) == MW_OK, "%s: the walk completes", t);
    expect_mode(&l, t, "stored-and-deflate.zip!a.txt", -1);
    CHECK(walk_fixture("lib.a", NULL, &l) == MW_OK, "%s: the walk completes", t);
    expect_mode(&l, t, "lib.a!x.o", -1);

    /* the index says native.node is executable and u.txt is not; their files say the opposite */
    asar_unpacked_tree("modes-u", "node");
    CHECK(chmod("modes-u/app.asar.unpacked/dir/u.txt", 0700) == 0
          && chmod("modes-u/app.asar.unpacked/native.node", 0600) == 0, "%s: chmod", t);
    CHECK(walk_logged("modes-u", NULL, &l) == MW_OK, "%s: the walk completes", t);
    expect_mode(&l, t, "modes-u/app.asar!dir/u.txt", 0755);
    expect_mode(&l, t, "modes-u/app.asar!native.node", 0644);
    CHECK(walk_logged("modes-u/app.asar", NULL, &l) == MW_OK, "%s: the walk completes", t);
    expect_mode(&l, t, "modes-u/app.asar!native.node", -1);
    clear(&l);
}

static void walk_link_text(void) {
    log_t l; memset(&l, 0, sizeof l);
    const char *t = "walk_link_text";
    md("lt"); md("lt/sub"); put_s("lt/b", "b");
    ln("./sub/../b", "lt/a");
    ln("/etc/passwd", "lt/abs");
    ln("nowhere//", "lt/gone");
    CHECK(walk_logged("lt", NULL, &l) == MW_OK, "%s: the walk completes", t);
    expect_link_text(&l, t, "lt/a", "./sub/../b");
    expect_link(&l, t, "lt/a", "lt/b", NULL);
    expect_link_text(&l, t, "lt/abs", "/etc/passwd");
    expect_link_text(&l, t, "lt/gone", "nowhere//");
    expect_link_text(&l, t, "lt/b", NULL);

    CHECK(walk_fixture("links.asar", NULL, &l) == MW_OK, "%s: the walk completes", t);
    expect_link_text(&l, t, "links.asar!dot", "./dir/../dir/a.js");
    expect_link_text(&l, t, "links.asar!abs", "/etc/passwd");
    CHECK(walk_fixture("links.zip", NULL, &l) == MW_OK, "%s: the walk completes", t);
    expect_link_text(&l, t, "links.zip!F.framework/F", "Versions/Current/F");

    static uint8_t b[512];
    put("nul.asar", b, asar_bytes(b, "{\"files\":{\"l\":{\"link\":\"a\\u0000b\"}}}", ""));
    CHECK(walk_logged("nul.asar", NULL, &l) == MW_OK, "%s: the walk completes", t);
    expect_link_text(&l, t, "nul.asar!l", NULL);

    static const zent e[] = { { "l", "a.b", 1 } };
    size_t n;
    uint8_t *z = build_zip(e, 1, &n);
    z[30 + 1 + 1] = '\0';
    uint32_t crc = mgz_crc32(0, z + 31, 3);
    le_put(z + 14, crc, 4);
    le_put(z + 34 + 16, crc, 4);
    put("nul.zip", z, n);
    free(z);
    CHECK(walk_logged("nul.zip", NULL, &l) == MW_OK, "%s: the walk completes", t);
    expect_link_text(&l, t, "nul.zip!l", NULL);
    const seen *s = find(&l, "nul.zip!l");
    CHECK(s && s->kind == MW_LINK && s->problem && !strcmp(s->problem, "link leaves the input"),
          "%s: the zip's link with a NUL is still a link that leaves", t);
    clear(&l);
}

/* A zip's links are kept until the zip is done, so only a text no longer than 65535 bytes is. */
static void walk_link_text_bound(void) {
    log_t l; memset(&l, 0, sizeof l);
    const char *t = "walk_link_text_bound";
    char *most = repeat("a", 65535), *over = repeat("a", 65536);
    zent e[] = { { "most", most, 1 }, { "over", over, 1 } };
    size_t n;
    uint8_t *z = build_zip(e, 2, &n);
    put("bound.zip", z, n);
    free(z);
    CHECK(walk_logged("bound.zip", NULL, &l) == MW_OK, "%s: the walk completes", t);
    const seen *m = find(&l, "bound.zip!most"), *o = find(&l, "bound.zip!over");
    CHECK(m && m->link_text && strcmp(m->link_text, most) == 0, "%s: a link of 65535 bytes has its text", t);
    CHECK(o && o->kind == MW_LINK && !o->link_text, "%s: a link of 65536 bytes has no text", t);
    free(most); free(over);
    clear(&l);
}

static void walk_asar_unpacked_flag(void) {
    log_t l; memset(&l, 0, sizeof l);
    const char *t = "walk_asar_unpacked_flag";
    static const struct { const char *addr; int unpacked; } want[] = {
        { "flag/app.asar", 0 }, { "flag/app.asar!dir", 0 }, { "flag/app.asar!dir/u.txt", 1 },
        { "flag/app.asar!native.node", 1 }, { "flag/app.asar!p.txt", 0 }, { "flag/app.asar.unpacked/native.node", 0 },
    };
    asar_unpacked_tree("flag", "node");
    CHECK(walk_logged("flag", NULL, &l) == MW_OK, "%s: the walk completes", t);
    for (size_t i = 0; i < sizeof want / sizeof *want; i++) {
        const seen *s = find(&l, want[i].addr);
        CHECK(s && s->unpacked == want[i].unpacked, "%s: '%s' has unpacked %d", t, want[i].addr, want[i].unpacked);
    }
    CHECK(walk_logged("flag/app.asar", NULL, &l) == MW_OK, "%s: the walk completes", t);
    const seen *s = find(&l, "flag/app.asar!native.node");
    CHECK(s && s->problem && s->unpacked, "%s: an unpacked entry that cannot be reached is still marked", t);
    clear(&l);
}

static void walk_raw_names(void) {
    log_t l; memset(&l, 0, sizeof l);
    const char *t = "walk_raw_names";
    static uint8_t b[1024];
    put("raw.asar", b, asar_bytes(b, "{\"files\":{\"e\\u0301\":{\"files\":{\"\\u212a!\":{\"size\":1,\"offset\":\"0\"}}},"
                                     "\"n\\u0000ul\":{\"size\":1,\"offset\":\"0\"},"
                                     "\"d\":{\"files\":{\"\":{\"size\":1,\"offset\":\"0\"},\"x/y\":{\"size\":1,\"offset\":\"0\"}}}}}", "A"));
    CHECK(walk_logged("raw.asar", NULL, &l) == MW_OK, "%s: the walk completes", t);
    expect_raw_name(&l, t, "raw.asar", "raw.asar");
    expect_raw_name(&l, t, "raw.asar!\xc3\xa9", "e\xcc\x81");
    expect_raw_name(&l, t, "raw.asar!\xc3\xa9/K!!", "\xe2\x84\xaa!");
    expect_raw_name(&l, t, "raw.asar!n", NULL);
    expect_raw_name(&l, t, "raw.asar!d/", "");
    expect_raw_name(&l, t, "raw.asar!d/x/y", "x/y");

    static const char *const ar_names[] = { "e\xcc\x81.o" };
    static const uint8_t *const ar_bodies[] = { (const uint8_t *)"x" };
    static const size_t ar_sizes[] = { 1 };
    uint8_t ar[128];
    put("raw.a", ar, build_ar(ar, 1, (const char **)ar_names, (const uint8_t **)ar_bodies, ar_sizes));
    CHECK(walk_logged("raw.a", NULL, &l) == MW_OK, "%s: the walk completes", t);
    expect_raw_name(&l, t, "raw.a!\xc3\xa9.o", "e\xcc\x81.o");

    static const zent e[] = { { "e\xcc\x81/", "", 0 }, { "e\xcc\x81/\xe2\x84\xaa", "x", 0 } };
    size_t n;
    uint8_t *z = build_zip(e, 2, &n);
    put("raw.zip", z, n);
    free(z);
    CHECK(walk_logged("raw.zip", NULL, &l) == MW_OK, "%s: the walk completes", t);
    expect_raw_name(&l, t, "raw.zip!\xc3\xa9", "e\xcc\x81");
    expect_raw_name(&l, t, "raw.zip!\xc3\xa9/K", "\xe2\x84\xaa");
    CHECK(walk_fixture("hostile.zip", NULL, &l) == MW_OK, "%s: the walk completes", t);
    expect_raw_name(&l, t, "hostile.zip!a", NULL);

    md("raw"); put_s("raw/e\xcc\x81", "x"); ln("e\xcc\x81", "raw/\xe2\x84\xaa");
    CHECK(walk_logged("raw//", NULL, &l) == MW_OK, "%s: the walk completes", t);
    CHECK(l.n == 3, "%s: the directory, its file and its link (%d)", t, l.n);
    expect_raw_name(&l, t, "raw", "raw");
    expect_raw_name(&l, t, "raw/\xc3\xa9", "e\xcc\x81");
    expect_raw_name(&l, t, "raw/K", "\xe2\x84\xaa");

    CHECK(walk_fixture("lib.a", NULL, &l) == MW_OK, "%s: the walk completes", t);
    expect_raw_name(&l, t, "lib.a!long-member-name.txt", "long-member-name.txt");
    fixture_copy("fat.macho", "raw.fat");
    CHECK(walk_logged("raw.fat", NULL, &l) == MW_OK, "%s: the walk completes", t);
    expect_raw_name(&l, t, "raw.fat!x86_64", "x86_64");
    clear(&l);
}

static void walk_replacements(const char *fixture) {
    log_t l, expected;
    memset(&l, 0, sizeof l);
    memset(&expected, 0, sizeof expected);
    size_t n, original_n;
    uint8_t *bytes = slurp(fixture, &n);
    md("replace");
    put("replace/app.node", bytes, n);
    bytes = realloc(bytes, n + 1);
    if (!bytes) exit(1);
    bytes[n] = 0;
    put("replacement.macho", bytes, n + 1);
    CHECK(chmod("replacement.macho", 0755) == 0, "walk_replacements: set replacement mode");
    mw_replacement r = {.address = "replace/app.node", .file = "replacement.macho"};
    int rc = mw_walk_replacing("replace", NULL, &r, 1, record, &l);
    const seen *actual = find(&l, "replace/app.node");
    CHECK(rc == MW_OK && r.used == 1, "walk_replacements: replacement used once (rc %d, used %d)", rc, r.used);
    CHECK(walk_logged("replacement.macho", NULL, &expected) == MW_OK,
          "walk_replacements: replacement source can be walked");
    const seen *want = find(&expected, "replacement.macho");
    CHECK(actual && want && actual->size == n + 1 && actual->mode == 0755 &&
          memcmp(actual->sha256, want->sha256, 32) == 0,
          "walk_replacements: visited bytes, mode and digest come from replacement");
    uint8_t *still = slurp("replace/app.node", &original_n);
    CHECK(original_n == n && memcmp(still, bytes, n) == 0,
          "walk_replacements: original input remains unchanged");
    free(still); free(bytes); clear(&expected); clear(&l);
}

static void walk_asar_replacements(const char *fixture) {
    log_t l, want;
    memset(&l, 0, sizeof l);
    memset(&want, 0, sizeof want);
    size_t n;
    uint8_t *bytes = slurp(fixture, &n);
    md("ur"); md("ur/app.asar.unpacked");
    fixture_copy("unpacked.asar", "ur/app.asar");
    put("ur/app.asar.unpacked/native.node", bytes, n);
    mw_replacement r = {.address = "app.asar/native.node", .file = "replacement.macho"};
    int rc = mw_walk_replacing("ur", NULL, &r, 1, record, &l);
    CHECK(walk_logged("replacement.macho", NULL, &want) == MW_OK,
          "walk_asar_replacements: replacement source can be walked");
    const seen *newfile = find(&want, "replacement.macho");
    const seen *listed = find(&l, "ur/app.asar!native.node");
    const seen *physical = find(&l, "ur/app.asar.unpacked/native.node");
    CHECK(rc == MW_OK && r.used == 1 && newfile && listed && physical &&
          listed->kind == MW_MACHO && physical->kind == MW_MACHO &&
          memcmp(listed->sha256, newfile->sha256, 32) == 0 &&
          memcmp(physical->sha256, newfile->sha256, 32) == 0,
          "walk_asar_replacements: one PATH replaces both addresses (rc %d, used %d)", rc, r.used);
    size_t old_n;
    uint8_t *old = slurp("ur/app.asar.unpacked/native.node", &old_n);
    CHECK(old_n == n && memcmp(old, bytes, n) == 0,
          "walk_asar_replacements: physical input remains unchanged");
    free(old); clear(&l);

    md("ur-missing");
    fixture_copy("unpacked.asar", "ur-missing/app.asar");
    r.used = 0;
    rc = mw_walk_replacing("ur-missing", NULL, &r, 1, record, &l);
    listed = find(&l, "ur-missing/app.asar!native.node");
    CHECK(rc == MW_OK && r.used == 1 && listed && !listed->problem &&
          listed->kind == MW_MACHO && newfile && memcmp(listed->sha256, newfile->sha256, 32) == 0,
          "walk_asar_replacements: a missing unpacked entry is supplied (rc %d, used %d)", rc, r.used);
    clear(&l); clear(&want); free(bytes);
}

int main(int argc, char **argv) {
    if (argc < 3) { printf("usage: walk_test fixture.macho fixtures/walk\n"); return 2; }
    char fixture[PATH_MAX];
    if (!realpath(argv[1], fixture)) { printf("FAIL: no fixture %s\n", argv[1]); return 1; }
    if (!realpath(argv[2], fixdir)) { printf("FAIL: no fixtures %s\n", argv[2]); return 1; }
    const char *tmp = getenv("TMPDIR");
    char dir[4096];
    snprintf(dir, sizeof dir, "%s/walk_test.XXXXXX", tmp && *tmp ? tmp : "/tmp");
    if (!mkdtemp(dir) || chdir(dir) != 0) { printf("FAIL: scratch directory\n"); return 1; }
    walk_kind_names();
    walk_bundle_order(fixture);
    walk_fat_slices();
    walk_ar_members();
    walk_ar_empty();
    walk_bang_escaped();
    walk_symlink_escape();
    walk_symlink_budget();
    walk_symlink_cycle();
    walk_mutual_dir_links();
    walk_nomem();
    walk_link_nomem();
    walk_scan_order();
    walk_scan_unsearchable();
    fat_unaligned();
    walk_sha256();
    walk_unreadable_input();
    walk_visitor_stops();
    walk_limits();
    zip_stored_and_deflate();
    jar_nested_two_deep(fixture);
    zip64_member();
    zip_prefixed();
    zip_hostile_names();
    zip_bomb_ratio();
    zip_depth_limit();
    zip_duplicate_names();
    walk_nfc_tie();
    walk_children_raw_tie();
    zip_truncated();
    zip_member_problems();
    zip_malformed_sweep();
    zip_symlink();
    zip_symlink_escape();
    zip_scan_linear();
    zip_symlink_nfc();
    asar_members();
    asar_links();
    asar_unpacked();
    asar_unpacked_missing();
    asar_offset_out_of_range();
    asar_hostile_names();
    asar_malformed_header();
    asar_path_amplification();
    asar_electron_tool();
    asar_malformed_sweep();
    walk_modes();
    walk_link_text();
    walk_link_text_bound();
    walk_asar_unpacked_flag();
    walk_raw_names();
    walk_replacements(fixture);
    walk_asar_replacements(fixture);
    char cmd[4200];
    snprintf(cmd, sizeof cmd, "rm -rf '%s'", dir);
    if (chdir("/") != 0 || system(cmd) != 0) printf("walk_test: could not remove %s\n", dir);
    if (!fails) printf("walk_test OK\n");
    return fails ? 1 : 0;
}
