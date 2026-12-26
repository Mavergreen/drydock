/*
 * tests/fat_test.c -- hermetic tests for src/arch_names.c and src/fat.c's
 * mfat_rewrite. Fat containers are built here by hand, big-endian as every
 * real one is, from slices that are plain bytes: nothing under test here
 * reads a slice's contents, so no Mach-O fixture is needed.
 */
#include "arch_names.h"
#include "fat.h"
#include "mach_compat.h"

#include <mach-o/fat.h>
#include <mach/machine.h>
#include <libkern/OSByteOrder.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static int fails = 0;
#define CHECK(cond, msg, ...) do { if (!(cond)) { \
    printf("FAIL: " msg "\n", ##__VA_ARGS__); fails++; } } while (0)

static void test_arch_names_round_trip(void) {
    int rows = 0;
    const char *name; uint32_t ct, cs;
    for (int r = 0; ma_row(r, &name, &ct, &cs); r++) {
        rows++;
        CHECK(ma_lookup(name) == r, "arch %s: its name finds its own row (got %d)", name, ma_lookup(name));
        CHECK(ma_index(ct, cs) == r, "arch %s: its cputype/subtype find its own row", name);
        CHECK(ma_index(ct, cs | 0x80000000u) == r,
              "arch %s: capability bits in the subtype's high byte are ignored", name);
        char d[32];
        ma_describe(ct, cs, d);
        CHECK(strcmp(d, name) == 0, "arch %s: described by its name (got '%s')", name, d);
    }
    CHECK(rows == 5, "the table has lipo's five names (got %d)", rows);
    CHECK(ma_lookup("amd64") == -1, "an unknown name is rejected");
    CHECK(ma_index(0x12345678u, 0) == -1, "an unknown cputype has no row");
    char d[32];
    ma_describe(0x12345678u, 0, d);
    CHECK(strcmp(d, "cputype 0x12345678") == 0, "an unknown cputype is described by number (got '%s')", d);
    char list[128];
    ma_list(list, sizeof list);
    CHECK(strcmp(list, "x86_64, x86_64h, arm64, arm64e, i386") == 0, "the name list (got '%s')", list);
}

/* A fat container of n plain-byte slices -- slice i is filled with 'A'+i --
 * at the given offsets, big-endian, each aligned to 2^12. */
static uint8_t *build_fat(uint32_t n, const uint32_t *off, const uint32_t *sz, size_t *outlen) {
    size_t total = 0;
    for (uint32_t i = 0; i < n; i++)
        if (off[i] + sz[i] > total) total = off[i] + sz[i];
    uint8_t *buf = (uint8_t *)calloc(1, total);
    struct fat_header *fh = (struct fat_header *)buf;
    fh->magic = OSSwapHostToBigInt32(FAT_MAGIC);
    fh->nfat_arch = OSSwapHostToBigInt32(n);
    struct fat_arch *fa = (struct fat_arch *)(fh + 1);
    for (uint32_t i = 0; i < n; i++) {
        fa[i].cputype = (cpu_type_t)OSSwapHostToBigInt32((uint32_t)CPU_TYPE_X86_64);
        fa[i].cpusubtype = (cpu_subtype_t)OSSwapHostToBigInt32((uint32_t)CPU_SUBTYPE_X86_64_ALL);
        fa[i].offset = OSSwapHostToBigInt32(off[i]);
        fa[i].size = OSSwapHostToBigInt32(sz[i]);
        fa[i].align = OSSwapHostToBigInt32(12);
        memset(buf + off[i], 'A' + (int)i, sz[i]);
    }
    *outlen = total;
    return buf;
}

typedef struct {
    int      grow_index;   /* the slice to grow, or -1 */
    size_t   grow_to;
    int      fail_index;   /* the slice whose callback fails, or -1 */
    int      fail_code;
    uint64_t placed_off[4];
    int      placed_n;
} t_ctx;

static int t_slice(uint8_t **pbuf, size_t *psize, const mfat_arch *a,
                   uint32_t index, int *changed, void *ctx_) {
    t_ctx *c = (t_ctx *)ctx_;
    (void)a;
    if ((int)index == c->fail_index) return c->fail_code;
    if ((int)index == c->grow_index) {
        uint8_t *nb = (uint8_t *)realloc(*pbuf, c->grow_to);
        if (!nb) return 99;
        memset(nb + *psize, 'Z', c->grow_to - *psize);
        *pbuf = nb; *psize = c->grow_to; *changed = 1;
    }
    return 0;
}

static void t_placed(const mfat_arch *a, uint32_t index, uint64_t off, uint64_t size, void *ctx_) {
    t_ctx *c = (t_ctx *)ctx_;
    (void)a; (void)size;
    if (index < 4) c->placed_off[index] = off;
    c->placed_n++;
}

static int t_run(uint8_t **buf, size_t *len, t_ctx *c, int *modified) {
    uint32_t narch; int swap;
    if (mfat_parse(*buf, *len, &narch, &swap) != 0) return -100;
    return mfat_rewrite(buf, len, narch, swap, t_slice, t_placed, c, modified);
}

static void test_rewrite_nothing_changed_leaves_the_input(void) {
    uint32_t off[2] = { 0x1000, 0x2000 }, sz[2] = { 0x1000, 0x1000 };
    size_t len; uint8_t *buf = build_fat(2, off, sz, &len);
    uint8_t *orig = buf; size_t len0 = len;
    uint8_t *copy = (uint8_t *)malloc(len0); memcpy(copy, buf, len0);
    t_ctx c = { -1, 0, -1, 0, {0}, 0 };
    int modified = 1;
    int rc = t_run(&buf, &len, &c, &modified);
    CHECK(rc == 0, "rewrite, nothing changed: returns 0 (got %d)", rc);
    CHECK(modified == 0, "rewrite, nothing changed: modified is clear");
    CHECK(buf == orig && len == len0 && memcmp(copy, buf, len0) == 0,
          "rewrite, nothing changed: the input is untouched");
    CHECK(c.placed_n == 0, "rewrite, nothing changed: nothing is re-placed");
    free(copy); free(buf);
}

static void test_rewrite_a_grown_slice_moves_the_next(void) {
    uint32_t off[2] = { 0x1000, 0x2000 }, sz[2] = { 0x1000, 0x1000 };
    size_t len; uint8_t *buf = build_fat(2, off, sz, &len);
    t_ctx c = { 0, 0x1800, -1, 0, {0}, 0 };
    int modified = 0;
    int rc = t_run(&buf, &len, &c, &modified);
    CHECK(rc == 0 && modified, "rewrite, slice 0 grown: succeeds and is modified (rc %d)", rc);
    uint32_t narch; int swap;
    CHECK(mfat_parse(buf, len, &narch, &swap) == 0 && narch == 2, "rewrite: the result parses");
    mfat_arch a0, a1;
    mfat_get(buf, swap, 0, &a0);
    mfat_get(buf, swap, 1, &a1);
    CHECK(a0.offset == 0x1000 && a0.size == 0x1800, "rewrite: slice 0 keeps its offset and grew");
    CHECK(a1.offset == 0x3000 && a1.size == 0x1000,
          "rewrite: slice 1 moved to its next 2^12 boundary (got 0x%x)", a1.offset);
    int intact = 1;
    for (uint32_t i = 0; i < 0x1000; i++) if (buf[a1.offset + i] != 'B') intact = 0;
    CHECK(intact, "rewrite: slice 1's bytes are unchanged");
    CHECK(len == 0x4000, "rewrite: the file ends where slice 1 does (got 0x%zx)", len);
    CHECK(c.placed_n == 2 && c.placed_off[1] == 0x3000,
          "rewrite: the placement callback saw both slices, slice 1 at 0x3000");
    free(buf);
}

static void test_rewrite_refuses_an_overlapping_layout(void) {
    /* Non-ascending: slice 0 sits above slice 1. Growing slice 1 in place
     * (it keeps its offset, being the first to change) would run it into
     * slice 0. */
    uint32_t off[2] = { 0x3000, 0x1000 }, sz[2] = { 0x1000, 0x1000 };
    size_t len; uint8_t *buf = build_fat(2, off, sz, &len);
    uint8_t *orig = buf; size_t len0 = len;
    uint8_t *copy = (uint8_t *)malloc(len0); memcpy(copy, buf, len0);
    t_ctx c = { 1, 0x2800, -1, 0, {0}, 0 };
    int modified = 0;
    int rc = t_run(&buf, &len, &c, &modified);
    CHECK(rc == MFAT_MALFORMED, "rewrite: an overlapping layout is refused (got %d)", rc);
    CHECK(buf == orig && len == len0 && memcmp(copy, buf, len0) == 0,
          "rewrite: a refused layout leaves the input untouched");
    free(copy); free(buf);
}

static void test_rewrite_passes_a_callback_failure_through(void) {
    uint32_t off[2] = { 0x1000, 0x2000 }, sz[2] = { 0x1000, 0x1000 };
    size_t len; uint8_t *buf = build_fat(2, off, sz, &len);
    uint8_t *orig = buf; size_t len0 = len;
    uint8_t *copy = (uint8_t *)malloc(len0); memcpy(copy, buf, len0);
    t_ctx c = { 0, 0x1800, 1, 7, {0}, 0 };   /* slice 0 grows, then slice 1 fails */
    int modified = 0;
    int rc = t_run(&buf, &len, &c, &modified);
    CHECK(rc == 7, "rewrite: a callback's failure code is returned unchanged (got %d)", rc);
    CHECK(buf == orig && len == len0 && memcmp(copy, buf, len0) == 0,
          "rewrite: a failure on the second slice leaves the input untouched");
    free(copy); free(buf);
}

/* A FAT_MAGIC_64 container of n entries (32 bytes each, big-endian). */
static uint8_t *build_fat64(uint32_t n, const uint64_t *off, const uint64_t *sz, size_t *outlen) {
    size_t hdr = 8 + (size_t)n * 32, total = hdr;
    for (uint32_t i = 0; i < n; i++)
        if (off[i] + sz[i] > total && off[i] + sz[i] < 0x100000) total = (size_t)(off[i] + sz[i]);
    uint8_t *buf = (uint8_t *)calloc(1, total);
    uint32_t v = OSSwapHostToBigInt32(FAT_MAGIC_64); memcpy(buf, &v, 4);
    v = OSSwapHostToBigInt32(n); memcpy(buf + 4, &v, 4);
    for (uint32_t i = 0; i < n; i++) {
        uint8_t *e = buf + 8 + (size_t)i * 32;
        v = OSSwapHostToBigInt32((uint32_t)(i ? CPU_TYPE_ARM64 : CPU_TYPE_X86_64)); memcpy(e, &v, 4);
        uint64_t w = OSSwapHostToBigInt64(off[i]); memcpy(e + 8, &w, 8);
        w = OSSwapHostToBigInt64(sz[i]); memcpy(e + 16, &w, 8);
        v = OSSwapHostToBigInt32(12); memcpy(e + 24, &v, 4);
    }
    *outlen = total;
    return buf;
}

static uint8_t *slurp(const char *path, size_t *len) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END); long n = ftell(f); fseek(f, 0, SEEK_SET);
    uint8_t *b = (uint8_t *)malloc((size_t)n);
    if (fread(b, 1, (size_t)n, f) != (size_t)n) { fclose(f); free(b); return NULL; }
    fclose(f);
    *len = (size_t)n;
    return b;
}

static void test_fat64_reads_both_slices(void) {
    const char *mk = getenv("DRYDOCK_MAKEFAT");
    const char *tmp = getenv("TMPDIR");
    if (!mk) { printf("fat64_reads_both_slices: DRYDOCK_MAKEFAT unset; using a hand-built container\n"); }
    char d[512] = "", p0[600], p1[600], po[600], cmd[2400];
    uint8_t *buf = NULL; size_t len = 0;
    uint64_t want_off[2], want_size[2] = { 0x1000, 0x800 };
    if (mk) {
        snprintf(d, sizeof d, "%s/fat64_test.%d", tmp && *tmp ? tmp : "/tmp", (int)getpid());
        snprintf(cmd, sizeof cmd, "mkdir -p '%s'", d);
        CHECK(system(cmd) == 0, "fat64: scratch dir");
        snprintf(p0, sizeof p0, "%s/x", d); snprintf(p1, sizeof p1, "%s/a", d);
        snprintf(po, sizeof po, "%s/fat", d);
        FILE *f = fopen(p0, "wb"); for (int i = 0; i < 0x1000; i++) fputc('X', f); fclose(f);
        f = fopen(p1, "wb"); for (int i = 0; i < 0x800; i++) fputc('A', f); fclose(f);
        snprintf(cmd, sizeof cmd, "'%s' --64 '%s' '%s' 0x1000007 3 12 '%s' 0x100000c 0 12", mk, po, p0, p1);
        CHECK(system(cmd) == 0, "fat64: makefat --64 runs");
        buf = slurp(po, &len);
        CHECK(buf != NULL, "fat64: makefat wrote its output");
        if (!buf) return;
        want_off[0] = 0x1000; want_off[1] = 0x2000;
    } else {
        uint64_t off[2] = { 0x1000, 0x2000 };
        buf = build_fat64(2, off, want_size, &len);
        want_off[0] = off[0]; want_off[1] = off[1];
    }
    mfat_arch64 *archs = NULL; uint32_t n = 0;
    int rc = mfat_parse_any(buf, len, &archs, &n);
    CHECK(rc == 0 && n == 2, "fat64: mfat_parse_any reads two slices (rc %d, n %u)", rc, n);
    if (rc == 0 && n == 2) {
        for (int i = 0; i < 2; i++)
            CHECK(archs[i].offset == want_off[i] && archs[i].size == want_size[i],
                  "fat64: slice %d offset/size as written (got 0x%llx/0x%llx)", i,
                  (unsigned long long)archs[i].offset, (unsigned long long)archs[i].size);
        CHECK(archs[0].cputype == (uint32_t)CPU_TYPE_X86_64 && archs[1].cputype == (uint32_t)CPU_TYPE_ARM64,
              "fat64: cputypes decoded");
        CHECK(archs[0].align == 12 && archs[1].align == 12, "fat64: align decoded");
        if (mk) CHECK(archs[0].cpusubtype == 3 && archs[1].cpusubtype == 0, "fat64: cpusubtypes decoded");
    }
    free(archs);
    uint32_t narch; int swap;
    CHECK(mfat_parse(buf, len, &narch, &swap) == MFAT_MALFORMED,
          "fat64: mfat_parse (FAT_MAGIC only) still refuses it");
    free(buf);
    if (mk) { snprintf(cmd, sizeof cmd, "rm -rf '%s'", d); (void)system(cmd); }
}

static void test_fat64_slice_past_end(void) {
    uint64_t off[2] = { 0x1000, 0x2000 }, sz[2] = { 0x1000, 0x1000 };
    size_t len; uint8_t *buf = build_fat64(2, off, sz, &len);
    uint64_t w = OSSwapHostToBigInt64(0x10000); memcpy(buf + 8 + 32 + 16, &w, 8);
    mfat_arch64 *archs = NULL; uint32_t n = 7;
    CHECK(mfat_parse_any(buf, len, &archs, &n) == MFAT_MALFORMED, "fat64: a slice past the end is malformed");
    CHECK(archs == NULL, "fat64: no table is handed out on failure");
    /* a size that would wrap offset+size */
    w = OSSwapHostToBigInt64(0xfffffffffffff000ull); memcpy(buf + 8 + 32 + 16, &w, 8);
    CHECK(mfat_parse_any(buf, len, &archs, &n) == MFAT_MALFORMED, "fat64: a wrapping size is malformed");
    free(buf);
}

static void test_parse_any_reads_32bit(void) {
    uint32_t off[2] = { 0x1000, 0x2000 }, sz[2] = { 0x1000, 0x1000 };
    size_t len; uint8_t *buf = build_fat(2, off, sz, &len);
    mfat_arch64 *archs = NULL; uint32_t n = 0;
    CHECK(mfat_parse_any(buf, len, &archs, &n) == 0 && n == 2 && archs[1].offset == 0x2000 &&
          archs[1].size == 0x1000 && archs[0].cputype == (uint32_t)CPU_TYPE_X86_64,
          "parse_any: a FAT_MAGIC container reads as before");
    free(archs);
    uint64_t o64[2] = { 0x1000, 0x1800 }, s64[2] = { 0x1000, 0x1000 };
    size_t l2; uint8_t *b2 = build_fat64(2, o64, s64, &l2);
    CHECK(mfat_parse_any(b2, l2, &archs, &n) == MFAT_MALFORMED, "fat64: overlapping slices are malformed");
    free(b2); free(buf);
}

/* The rule as pairs: two slices overlap when each starts before the other ends. */
static int pair_overlaps(uint32_t n, const uint32_t *off, const uint32_t *sz) {
    for (uint32_t i = 0; i < n; i++)
        for (uint32_t j = i + 1; j < n; j++)
            if (off[i] < off[j] + sz[j] && off[j] < off[i] + sz[i]) return 1;
    return 0;
}

#define PAYLOAD 12

/* One small table; returns whether it was refused, and checks that against the pairs. */
static int one_table(uint32_t n, const uint32_t *at, const uint32_t *sz) {
    uint8_t buf[8 + 8 * 20 + PAYLOAD];
    uint32_t off[8], region = 8 + 20 * n, narch, m, i;
    int swap, want;
    memset(buf, 0, sizeof buf);
    struct fat_header fh = { OSSwapHostToBigInt32(FAT_MAGIC), OSSwapHostToBigInt32(n) };
    memcpy(buf, &fh, sizeof fh);
    for (i = 0; i < n; i++) {
        off[i] = region + at[i];
        struct fat_arch fa = { 0, 0, OSSwapHostToBigInt32(off[i]), OSSwapHostToBigInt32(sz[i]), 0 };
        memcpy(buf + 8 + 20 * i, &fa, sizeof fa);
    }
    want = pair_overlaps(n, off, sz) ? MFAT_MALFORMED : 0;
    mfat_arch64 *t;
    int got = mfat_parse(buf, region + PAYLOAD, &narch, &swap);
    int any = mfat_parse_any(buf, region + PAYLOAD, &t, &m);
    int same = got == want && any == want;
    for (i = 0; any == 0 && i < n; i++) same = same && t[i].offset == off[i] && t[i].size == sz[i];
    if (!same) {
        printf("table of %u:", n);
        for (i = 0; i < n; i++) printf(" [%u+%u)", at[i], sz[i]);
        printf("\n");
    }
    CHECK(same, "overlap: mfat_parse %d, mfat_parse_any %d, the pairs %d", got, any, want);
    free(t);
    return want != 0;
}

static void test_overlap_agrees_with_every_pair(void) {
    uint32_t at[8], sz[8], seed = 1, k, i;
    int refused = 0, taken = 0;
    /* every table of three slices in five bytes, then random larger ones */
    for (k = 0; k < 21 * 21 * 21; k++) {
        uint32_t code[3] = { k % 21, k / 21 % 21, k / 441 };
        for (i = 0; i < 3; i++) {
            uint32_t c = code[i], a = 0;
            while (c > 5 - a) { c -= 6 - a; a++; }
            at[i] = a; sz[i] = c;
        }
        if (one_table(3, at, sz)) refused++; else taken++;
    }
    for (k = 0; k < 200000 && fails < 20; k++) {
        uint32_t n = 2 + k % 7;
        for (i = 0; i < n; i++) {
            seed = seed * 1103515245u + 12345u;
            at[i] = (seed >> 16) % (PAYLOAD + 1);
            seed = seed * 1103515245u + 12345u;
            sz[i] = (seed >> 16) % 3 ? (seed >> 20) % 4 : 0;
            if (sz[i] > PAYLOAD - at[i]) sz[i] = PAYLOAD - at[i];
        }
        if (one_table(n, at, sz)) refused++; else taken++;
    }
    CHECK(refused > 1000 && taken > 1000, "overlap: %d tables refused and %d taken", refused, taken);
}

/* A table that fills the file. Pair by pair it takes minutes; the alarm ends the test. */
static void test_a_large_table_is_quick(void) {
    const uint32_t n = 400000, region = 8 + 20 * n;
    size_t size = (size_t)region + n;
    uint8_t *buf = (uint8_t *)calloc(1, size);
    struct fat_header fh = { OSSwapHostToBigInt32(FAT_MAGIC), OSSwapHostToBigInt32(n) };
    memcpy(buf, &fh, sizeof fh);
    fflush(stdout);
    alarm(30);
    for (int shape = 0; shape < 5; shape++) {
        uint32_t narch;
        int swap;
        for (uint32_t i = 0; i < n; i++) {
            uint32_t at = shape == 0 ? 0 : shape == 1 ? i : shape == 2 ? n - 1 - i :
                          shape == 3 ? (i < n / 2 ? 2 * i : 2 * (n - 1 - i) + 1) : (uint32_t)((uint64_t)i * 7919 % n);
            struct fat_arch fa = { 0, 0, OSSwapHostToBigInt32(region + at), OSSwapHostToBigInt32(shape != 0), 0 };
            memcpy(buf + 8 + 20 * (size_t)i, &fa, sizeof fa);
        }
        int rc = mfat_parse(buf, size, &narch, &swap);
        CHECK(rc == 0 && narch == n, "a table of %u slices, shape %d: %d", n, shape, rc);
    }
    alarm(0);
    free(buf);
}

int main(void) {
    test_fat64_reads_both_slices();
    test_fat64_slice_past_end();
    test_parse_any_reads_32bit();
    test_overlap_agrees_with_every_pair();
    test_a_large_table_is_quick();
    test_arch_names_round_trip();
    test_rewrite_nothing_changed_leaves_the_input();
    test_rewrite_a_grown_slice_moves_the_next();
    test_rewrite_refuses_an_overlapping_layout();
    test_rewrite_passes_a_callback_failure_through();
    printf("fat_test: %d failure(s)\n", fails);
    return fails ? 1 : 0;
}
