/*
 * tests/walk_test.c -- src/walk.c over trees built here in a scratch
 * directory: addresses, kinds, visit order, links, digests and limits.
 * argv[1] is a thin x86_64 Mach-O (tests/fixture.macho).
 */
#include "walk.h"

#include <errno.h>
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
    }
    l->n++;
    return l->stop_after && l->n >= l->stop_after ? 42 : 0;
}

static void clear(log_t *l) {
    for (int i = 0; i < l->n && i < 64; i++) {
        free(l->s[i].address); free(l->s[i].link_target); free(l->s[i].problem);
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

static void expect_leaves(const log_t *l, const char *test, const char *addr) {
    const seen *s = find(l, addr);
    CHECK(s != NULL, "%s: '%s' is visited", test, addr);
    if (!s) return;
    CHECK(s->kind == MW_LINK, "%s: '%s' is a link (got %s)", test, addr, mw_kind_name(s->kind));
    CHECK(s->link_target == NULL, "%s: '%s' has no target address (got '%s')", test, addr,
          s->link_target ? s->link_target : "");
    CHECK(s->problem && strcmp(s->problem, "link leaves the input") == 0,
          "%s: '%s' has the problem 'link leaves the input' (got '%s')", test, addr, s->problem ? s->problem : "(none)");
    CHECK(!s->had_data, "%s: '%s' has no bytes", test, addr);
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
    expect_leaves(&l, "walk_symlink_cycle", "cyc/self");
    expect_leaves(&l, "walk_symlink_cycle", "cyc/d/up");
    expect_leaves(&l, "walk_symlink_cycle", "cyc/a");
    expect_leaves(&l, "walk_symlink_cycle", "cyc/b");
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

static void walk_kind_names(void) {
    static const char *const want[] = { "dir", "link", "macho", "fat", "slice", "ar", "zip", "asar", "opaque" };
    for (int k = MW_DIR; k <= MW_OPAQUE; k++)
        CHECK(strcmp(mw_kind_name((mw_kind)k), want[k]) == 0, "mw_kind_name(%d) is '%s'", k, mw_kind_name((mw_kind)k));
}

int main(int argc, char **argv) {
    if (argc < 2) { printf("usage: walk_test fixture.macho\n"); return 2; }
    char fixture[PATH_MAX];
    if (!realpath(argv[1], fixture)) { printf("FAIL: no fixture %s\n", argv[1]); return 1; }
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
    walk_symlink_cycle();
    walk_sha256();
    walk_unreadable_input();
    walk_visitor_stops();
    walk_limits();
    char cmd[4200];
    snprintf(cmd, sizeof cmd, "rm -rf '%s'", dir);
    if (chdir("/") != 0 || system(cmd) != 0) printf("walk_test: could not remove %s\n", dir);
    if (!fails) printf("walk_test OK\n");
    return fails ? 1 : 0;
}
