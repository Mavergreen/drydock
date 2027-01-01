/* tests/patch_engine_test.c -- dp_run over synthetic fat (i386 + x86_64, via
 * $DRYDOCK_MAKEFAT) and thin Mach-O files under a temp --root, with manifests
 * written by the test and hashes computed here with dd_sha256_hex. */
#include "patch_engine.h"
#include "bzlib.h"
#include <errno.h>
#include <sys/xattr.h>
#include "patch_manifest.h"
#include "sha256hex.h"
#include "fat.h"
#include "mach_compat.h"

#include <dirent.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static int fails;
#define CHECK(c) do { if (!(c)) { fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #c); fails++; } } while (0)

#define N 0x400
#define TEXT_OFF 0x140   /* __TEXT,__text is [0x140,0x1c0) in both widths */

static char dir[1024], root[1200];
static char OUT[8192], ERR[8192];

/* ---- files ---- */

static void put_file(const char *p, const uint8_t *b, size_t n) {
    FILE *f = fopen(p, "wb");
    if (!f || fwrite(b, 1, n, f) != n) { perror(p); exit(2); }
    fclose(f);
}

static uint8_t *get_file(const char *p, size_t *n) {
    FILE *f = fopen(p, "rb");
    long len;
    uint8_t *b;
    if (!f) return NULL;
    fseek(f, 0, SEEK_END); len = ftell(f); fseek(f, 0, SEEK_SET);
    b = malloc((size_t)len + 1);
    if (fread(b, 1, (size_t)len, f) != (size_t)len) { perror(p); exit(2); }
    fclose(f);
    *n = (size_t)len;
    return b;
}

static void hash_of(const char *p, char out[65]) {
    size_t n; uint8_t *b = get_file(p, &n);
    if (!b) { strcpy(out, "missing"); return; }
    dd_sha256_hex(b, n, out);
    free(b);
}

static ino_t ino_of(const char *p) { struct stat st; return lstat(p, &st) ? 0 : st.st_ino; }

static int entries(const char *d) {   /* count of names in d, not . or .. */
    DIR *dp = opendir(d); struct dirent *e; int k = 0;
    if (!dp) return -1;
    while ((e = readdir(dp))) if (strcmp(e->d_name, ".") && strcmp(e->d_name, "..")) k++;
    closedir(dp);
    return k;
}

/* ---- images ---- */

/* Synthetic superblob framing, with a directory and optional XML slot. */
static void signature(uint8_t *s, const char *xml) {
    static const uint8_t directory[] = {
        0xfa,0xde,0x0c,0xc0, 0,0,0,72, 0,0,0,1,
        0,0,0,0, 0,0,0,28,
        0,0,0,0, 0,0,0,0,
        0xfa,0xde,0x0c,0x02, 0,0,0,44
    };
    memcpy(s, directory, sizeof directory);
    if (xml) {
        size_t len = strlen(xml);
        if (len > 255 - 80) abort();
        s[7] = 80 + len;
        s[11] = 2;
        s[23] = 5;
        s[27] = 72;
        memcpy(s + 72, "\xfa\xde\x71\x71", 4);
        s[79] = 8 + len;
        memcpy(s + 80, xml, len);
    }
}

/* One __TEXT (with __text), one __LINKEDIT [0x300,0x400), optionally
 * LC_CODE_SIGNATURE last, with its blob at [0x300,0x400). *sigcmd is where
 * that load command sits. */
static uint8_t *image(int is64, int with_sig, size_t *sigcmd) {
    uint8_t *b = calloc(1, N);
    size_t hdrsz = is64 ? sizeof(struct mach_header_64) : sizeof(struct mach_header);
    size_t at = hdrsz;
    uint32_t ncmds = 0;
    int i;
    for (i = 0; i < 0x80; i++) b[TEXT_OFF + i] = (uint8_t)(i * 7 + (is64 ? 1 : 2));
    if (is64) {
        struct segment_command_64 s; struct section_64 t;
        memset(&s, 0, sizeof s); memset(&t, 0, sizeof t);
        s.cmd = LC_SEGMENT_64; s.cmdsize = sizeof s + sizeof t; strcpy(s.segname, "__TEXT");
        s.filesize = 0x200; s.nsects = 1;
        strcpy(t.sectname, "__text"); strcpy(t.segname, "__TEXT"); t.offset = TEXT_OFF; t.size = 0x80;
        memcpy(b + at, &s, sizeof s); memcpy(b + at + sizeof s, &t, sizeof t); at += s.cmdsize;
        memset(&s, 0, sizeof s);
        s.cmd = LC_SEGMENT_64; s.cmdsize = sizeof s; strcpy(s.segname, "__LINKEDIT");
        s.fileoff = 0x300; s.filesize = 0x100;
        memcpy(b + at, &s, sizeof s); at += sizeof s;
    } else {
        struct segment_command s; struct section t;
        memset(&s, 0, sizeof s); memset(&t, 0, sizeof t);
        s.cmd = LC_SEGMENT; s.cmdsize = sizeof s + sizeof t; strcpy(s.segname, "__TEXT");
        s.filesize = 0x200; s.nsects = 1;
        strcpy(t.sectname, "__text"); strcpy(t.segname, "__TEXT"); t.offset = TEXT_OFF; t.size = 0x80;
        memcpy(b + at, &s, sizeof s); memcpy(b + at + sizeof s, &t, sizeof t); at += s.cmdsize;
        memset(&s, 0, sizeof s);
        s.cmd = LC_SEGMENT; s.cmdsize = sizeof s; strcpy(s.segname, "__LINKEDIT");
        s.fileoff = 0x300; s.filesize = 0x100;
        memcpy(b + at, &s, sizeof s); at += sizeof s;
    }
    ncmds = 2;
    *sigcmd = at;
    if (with_sig) {
        struct linkedit_data_command l = { LC_CODE_SIGNATURE, sizeof l, 0x300, 0x100 };
        memcpy(b + at, &l, sizeof l); at += sizeof l; ncmds++;
        signature(b + 0x300, NULL);
    }
    if (is64) {
        struct mach_header_64 h; memset(&h, 0, sizeof h);
        h.magic = MH_MAGIC_64; h.cputype = CPU_TYPE_X86_64; h.cpusubtype = 3;
        h.ncmds = ncmds; h.sizeofcmds = (uint32_t)(at - hdrsz); memcpy(b, &h, sizeof h);
    } else {
        struct mach_header h; memset(&h, 0, sizeof h);
        h.magic = MH_MAGIC; h.cputype = CPU_TYPE_I386; h.cpusubtype = 3;
        h.ncmds = ncmds; h.sizeofcmds = (uint32_t)(at - hdrsz); memcpy(b, &h, sizeof h);
    }
    return b;
}

static void mkdirs(const char *p) {
    char cmd[2400];
    snprintf(cmd, sizeof cmd, "mkdir -p '%s'", p);
    if (system(cmd) != 0) { fprintf(stderr, "mkdir -p %s failed\n", p); exit(2); }
}

/* A fat i386 + x86_64 file at path. */
static void make_fat(const char *path, int with_sig) {
    const char *mk = getenv("DRYDOCK_MAKEFAT");
    char s0[1300], s1[1300], cmd[5000];
    size_t at;
    uint8_t *a = image(0, with_sig, &at), *b = image(1, with_sig, &at);
    if (!mk) { fprintf(stderr, "DRYDOCK_MAKEFAT unset\n"); exit(2); }
    snprintf(s0, sizeof s0, "%s/s0", dir); snprintf(s1, sizeof s1, "%s/s1", dir);
    put_file(s0, a, N); put_file(s1, b, N);
    snprintf(cmd, sizeof cmd, "'%s' '%s' '%s' 7 3 12 '%s' 0x01000007 3 12", mk, path, s0, s1);
    if (system(cmd) != 0) { fprintf(stderr, "makefat failed\n"); exit(2); }
    free(a); free(b);
}

static void make_thin(const char *path, int is64, int with_sig) {
    size_t at;
    uint8_t *a = image(is64, with_sig, &at);
    put_file(path, a, N);
    free(a);
}

/* Where arch `name`'s slice starts in buf: 0 for a thin file. */
static uint64_t slice_at(const uint8_t *buf, size_t n, const char *name) {
    uint32_t narch, i; int swapped; mfat_arch a;
    uint32_t want = strcmp(name, "i386") ? 0x01000007u : 7u;
    if (mfat_parse(buf, n, &narch, &swapped) != 0) return 0;
    for (i = 0; i < narch; i++) { mfat_get(buf, swapped, i, &a); if (a.cputype == want) return a.offset; }
    return 0;
}

/* ---- manifests ---- */

typedef struct { const char *arch; uint64_t off; const char *rep; } hs;   /* rep: lowercase hex */

enum { WRONG_BASE = 1, WRONG_RESULT = 2, WRONG_EXPECT = 4 };

static void hex(const uint8_t *b, size_t n, char *out) {
    size_t i;
    for (i = 0; i < n; i++) sprintf(out + 2 * i, "%02x", b[i]);
    out[2 * n] = '\0';
}

static int unhex(const char *h, uint8_t *out) {
    int k = 0;
    unsigned v;
    while (h[0] && h[1]) { sscanf(h, "%2x", &v); out[k++] = (uint8_t)v; h += 2; }
    return k;
}

static int mseq;

/* Writes a manifest for the file at `file` (in its base state) naming `target`
 * (an absolute path, relative to the root), and loads it into *m. The result
 * hash is computed here by applying the hunks to a copy. */
static void manifest(dp_manifest *m, const char *file, const char *target,
                     const hs *h, int nh, const char *sig, int flags) {
    char mpath[1300], text[16384], line[600], eh[200], base[65], result[65];
    size_t n, len;
    uint8_t *b = get_file(file, &n), *r, rep[64], exp[64];
    int i, rc;
    FILE *f;
    char err[400];
    if (!b) { fprintf(stderr, "no %s\n", file); exit(2); }
    r = malloc(n); memcpy(r, b, n);
    snprintf(text, sizeof text, "format drydock-patch 1\ntarget %s\nsource o/r@abc a.txt:1\n", target);
    for (i = 0; i < nh; i++) {
        uint64_t at = slice_at(b, n, h[i].arch) + h[i].off;
        len = (size_t)unhex(h[i].rep, rep);
        memcpy(exp, b + at, len);
        if ((flags & WRONG_EXPECT) && i == 0) exp[0] ^= 0xff;
        memcpy(r + at, rep, len);
        hex(exp, len, eh);
        snprintf(line, sizeof line, "%shunk %s 0x%llx %s %s\n", i == 0 ? "group CVE-1 ALAC\n" : "",
                 h[i].arch, (unsigned long long)h[i].off, eh, h[i].rep);
        strcat(text, line);
    }
    dd_sha256_hex(b, n, base); dd_sha256_hex(r, n, result);
    if (flags & WRONG_BASE) base[0] = base[0] == '0' ? '1' : '0';
    if (flags & WRONG_RESULT) result[0] = result[0] == '0' ? '1' : '0';
    snprintf(line, sizeof line, "base sha256 %s 13F1911\nresult sha256 %s\nsignature %s\n", base, result, sig);
    strcat(text, line);
    snprintf(mpath, sizeof mpath, "%s/m%d.dpatch", dir, ++mseq);
    f = fopen(mpath, "wb"); fputs(text, f); fclose(f);
    rc = dp_load(mpath, m, err, sizeof err);
    if (rc) { fprintf(stderr, "dp_load: %s\n%s", err, text); exit(2); }
    free(b); free(r);
}

/* ---- running ---- */

static int (*read_hook)(int, void *);
static int (*stage_hook)(int, void *);
static int (*commit_hook)(int, void *);
static void *hook_ctx;

static int run(dp_verb v, dp_manifest *ms, int n, const char *rt) {
    FILE *o = tmpfile(), *e = tmpfile();
    dp_opts opts;
    size_t k;
    int rc;
    memset(&opts, 0, sizeof opts);
    opts.root = rt; opts.out = o; opts.err = e;
    opts.before_read = read_hook;
    opts.before_stage = stage_hook; opts.before_commit = commit_hook; opts.hook_ctx = hook_ctx;
    rc = dp_run(v, ms, n, &opts);
    rewind(o); k = fread(OUT, 1, sizeof OUT - 1, o); OUT[k] = '\0'; fclose(o);
    rewind(e); k = fread(ERR, 1, sizeof ERR - 1, e); ERR[k] = '\0'; fclose(e);
    read_hook = NULL; stage_hook = NULL; commit_hook = NULL; hook_ctx = NULL;
    return rc;
}

static int run_v2(dp_verb v, const dp_manifest *m, dp_v2_opts *opts) {
    FILE *o = tmpfile(), *e = tmpfile();
    size_t k;
    int rc;
    opts->out = o; opts->err = e;
    rc = dp_run_v2(v, m, opts);
    rewind(o); k = fread(OUT, 1, sizeof OUT - 1, o); OUT[k] = '\0'; fclose(o);
    rewind(e); k = fread(ERR, 1, sizeof ERR - 1, e); ERR[k] = '\0'; fclose(e);
    return rc;
}

/* A fresh root/System/Library for one case; *p is the path of name in it. */
static void fresh(const char *casename, const char *name, char *p, size_t psz) {
    snprintf(root, sizeof root, "%s/%s", dir, casename);
    snprintf(p, psz, "%s/System/Library/%s", root, name);
    { char d[1400]; snprintf(d, sizeof d, "%s/System/Library", root); mkdirs(d); }
}

static const hs TEXT2[] = { { "i386", TEXT_OFF, "9090" }, { "x86_64", TEXT_OFF + 4, "cccc" } };
/* TEXT2 for a signed image(): it also drops LC_CODE_SIGNATURE, the last command, by ncmds and sizeofcmds alone. */
static const hs UNSIGN[] = { { "i386", TEXT_OFF, "9090" }, { "x86_64", TEXT_OFF + 4, "cccc" },
                             { "i386", 16, "02000000b4000000" }, { "x86_64", 16, "02000000e0000000" } };

static int count_calls(int idx, void *ctx) { (void)idx; (*(int *)ctx)++; return 0; }
static int fail_on_0(int idx, void *ctx) { (void)ctx; return idx == 0; }
static int fail_on_1(int idx, void *ctx) { (void)ctx; return idx == 1; }
static int lock_on_1(int idx, void *ctx) { if (idx == 1) chmod((const char *)ctx, 0555); return idx == 1; }
static int truncate_on_1(int idx, void *ctx) {
    if (idx == 1 && truncate((const char *)ctx, 16) != 0) perror("truncate");
    return 0;
}
/* At idx 1, someone else replaces file 0 (ctx) with a new file; the commit of 1 then fails. */
static int swap0_fail_on_1(int idx, void *ctx) {
    char t[1600];
    const uint8_t junk[4] = { 1, 2, 3, 4 };
    if (idx != 1) return 0;
    snprintf(t, sizeof t, "%s.other", (const char *)ctx);
    put_file(t, junk, sizeof junk);
    if (rename(t, (const char *)ctx) != 0) perror("rename");
    return 1;
}
static int truncate_hook(int idx, void *ctx) {
    if (idx == 0 && truncate((const char *)ctx, 16) != 0) perror("truncate");
    return 0;
}

struct v2_hctx {
    int fail_stage, fail_commit, fail_rb, swap_on_idx;
    const char *swap_path;
};
static int v2_stage_hook(int idx, void *ctx) {
    struct v2_hctx *h = ctx;
    return idx == h->fail_stage;
}
static int v2_commit_hook(int idx, void *ctx) {
    struct v2_hctx *h = ctx;
    if (h->swap_path && idx == h->swap_on_idx) {
        char t[1600];
        const uint8_t junk[5] = { 'S', 'W', 'A', 'P', '!' };
        snprintf(t, sizeof t, "%s.swap", h->swap_path);
        put_file(t, junk, sizeof junk);
        if (rename(t, h->swap_path) != 0) perror("rename");
        return 1;
    }
    return idx == h->fail_commit;
}
static int v2_rb_hook(int idx, void *ctx) {
    struct v2_hctx *h = ctx;
    return idx == h->fail_rb;
}

int main(void) {
    const char *tmp = getenv("TMPDIR");
    char p[1500], q[1500], h0[65], h1[65], h2[65];
    dp_manifest m[2];
    size_t n0, n1;
    uint8_t *b0, *b1;
    ino_t ino;

    snprintf(dir, sizeof dir, "%s/patch_engine_test.XXXXXX", tmp && *tmp ? tmp : "/tmp");
    if (!mkdtemp(dir)) { perror("mkdtemp"); return 2; }

    /* Truncate after fstat. Neither status mode can hash the incomplete read. */
    fresh("short", "A", p, sizeof p);
    make_fat(p, 0);
    manifest(&m[0], p, "/System/Library/A", TEXT2, 2, "unchanged", 0);
    read_hook = truncate_hook; hook_ctx = p;
    CHECK(run(DP_PROVENANCE, m, 1, root) == 2 && !*OUT);
    CHECK(!strcmp(ERR, "input 1: cannot read target\n"));
    make_fat(p, 0);
    read_hook = truncate_hook; hook_ctx = p;
    CHECK(run(DP_STATUS, m, 1, root) == 2 && !*OUT && strstr(ERR, "short read"));
    dp_free(&m[0]);

    /* apply from base gives the result; again is a no-op; remove gives the original. */
    fresh("apply", "A", p, sizeof p);
    make_fat(p, 1);
    b0 = get_file(p, &n0);
    manifest(&m[0], p, "/System/Library/A", UNSIGN, 4, "removed", 0);
    CHECK(run(DP_STATUS, m, 1, root) == 0 && strstr(OUT, " base ") && strstr(OUT, p));
    CHECK(run(DP_APPLY, m, 1, root) == 0 && !*ERR);   /* under a root, no word about the shared cache */
    hash_of(p, h0);
    CHECK(!strcmp(h0, m[0].result));
    CHECK(run(DP_STATUS, m, 1, root) == 0 && strstr(OUT, " patched ") && strstr(OUT, m[0].result));
    ino = ino_of(p);
    CHECK(run(DP_APPLY, m, 1, root) == 0 && strstr(OUT, "already applied"));
    CHECK(ino_of(p) == ino);
    CHECK(run(DP_REMOVE, m, 1, root) == 0);
    b1 = get_file(p, &n1);
    CHECK(n1 == n0 && !memcmp(b0, b1, n0));
    free(b1);
    CHECK(run(DP_REMOVE, m, 1, root) == 0 && strstr(OUT, "already removed"));
    /* verify, from either state, says what the hunks hit and the groups. */
    CHECK(run(DP_VERIFY, m, 1, root) == 0);
    CHECK(strstr(OUT, "hunk 1 i386 0x140 2 __TEXT,__text\n") && strstr(OUT, "hunk 2 x86_64 0x144 2 __TEXT,__text\n"));
    CHECK(strstr(OUT, "group 1") && strstr(OUT, "CVE-1 ALAC"));
    CHECK(run(DP_APPLY, m, 1, root) == 0 && run(DP_VERIFY, m, 1, root) == 0 && strstr(OUT, "hunk 1 i386"));
    /* status of a file at neither hash: other, exit 1 */
    put_file(p, b0, 100);
    CHECK(run(DP_STATUS, m, 1, root) == 1 && strstr(OUT, " other "));
    dp_free(&m[0]);
    free(b0);

    fresh("warnings", "A", p, sizeof p);
    make_fat(p, 1);
    {
        const char *loss = "warning: removing this signature would discard entitlements including com.apple.security.app-sandbox";
        char expected[3600];
        b0 = get_file(p, &n0);
        signature(b0 + slice_at(b0, n0, "i386") + 0x300, "<dict><key>com.apple.security.app-sandbox</key><true/></dict>");
        signature(b0 + slice_at(b0, n0, "x86_64") + 0x300, "<dict><key>com.apple.security.app-sandbox</key><false/></dict>");
        put_file(p, b0, n0);
        free(b0);
        snprintf(expected, sizeof expected, "%s [i386] %s (true)\n%s [x86_64] %s (false)\n", p, loss, p, loss);
        manifest(m, p, "/System/Library/A", UNSIGN, 4, "removed", 0);
        CHECK(run(DP_STATUS, m, 1, root) == 0 && !*ERR && !strstr(OUT, "entitlement"));
        CHECK(run(DP_PROVENANCE, m, 1, root) == 0 && !*ERR && !strstr(OUT, "entitlement"));
        CHECK(run(DP_VERIFY, m, 1, root) == 0 && !strcmp(ERR, expected) && !strstr(OUT, "entitlement"));
        stage_hook = fail_on_0;
        CHECK(run(DP_APPLY, m, 1, root) == 1 && !strncmp(ERR, expected, strlen(expected)) && strstr(ERR, "could not be staged"));
        hash_of(p, h0); CHECK(!strcmp(h0, m->base));
        CHECK(run(DP_APPLY, m, 1, root) == 0 && !strcmp(ERR, expected) && !strstr(OUT, "entitlement"));
        hash_of(p, h0); CHECK(!strcmp(h0, m->result));
        CHECK(run(DP_APPLY, m, 1, root) == 0 && !*ERR);
        CHECK(run(DP_VERIFY, m, 1, root) == 0 && !*ERR);
        CHECK(run(DP_REMOVE, m, 1, root) == 0 && !*ERR);
        hash_of(p, h0); CHECK(!strcmp(h0, m->base));
        dp_free(m);
        manifest(m, p, "/System/Library/A", TEXT2, 2, "stale", 0);
        CHECK(run(DP_VERIFY, m, 1, root) == 0 && !*ERR);
        CHECK(run(DP_APPLY, m, 1, root) == 1 && strstr(ERR, "stale") && !strstr(ERR, "entitlement"));
        dp_free(m);

        /* The engine counts commands even with unused command space. */
        const hs count_only = { "i386", 16, "02000000" };
        manifest(m, p, "/System/Library/A", &count_only, 1, "removed", 0);
        snprintf(expected, sizeof expected, "%s [i386] %s (true)\n", p, loss);
        CHECK(run(DP_VERIFY, m, 1, root) == 0 && !strcmp(ERR, expected));
        dp_free(m);

        /* Reverse only the x86_64 slice. Its signature blob extends past
         * the slice, but an advisory diagnostic must not prevent rollback. */
        b0 = get_file(p, &n0);
        size_t cmd = slice_at(b0, n0, "x86_64") + sizeof(struct mach_header_64) + 0xe0;
        memset(b0 + cmd + 12, 0xff, 4);
        put_file(p, b0, n0);
        free(b0);
        snprintf(expected, sizeof expected, "%s [x86_64] warning: cannot assess entitlement loss from removing this signature\n", p);
        manifest(m, p, "/System/Library/A", &UNSIGN[3], 1, "removed", 0);
        strcpy(h0, m->base);
        strcpy(m->base, m->result);
        strcpy(m->result, h0);
        for (int i = 0; i < m->nhunks; i++) {
            uint8_t *swap = m->hunks[i].expect;
            m->hunks[i].expect = m->hunks[i].replace;
            m->hunks[i].replace = swap;
        }
        CHECK(run(DP_REMOVE, m, 1, root) == 0 && !strcmp(ERR, expected));
        hash_of(p, h0); CHECK(!strcmp(h0, m->base));
        dp_free(m);

        /* A malformed signature on just one slice does not block the operation. */
        make_fat(p, 1);
        b0 = get_file(p, &n0);
        b0[slice_at(b0, n0, "x86_64") + 0x300] = 0;
        put_file(p, b0, n0);
        free(b0);
        snprintf(expected, sizeof expected, "%s [x86_64] warning: cannot assess entitlement loss from removing this signature\n", p);
        manifest(m, p, "/System/Library/A", UNSIGN, 4, "removed", 0);
        CHECK(run(DP_VERIFY, m, 1, root) == 0 && !strcmp(ERR, expected));
        CHECK(run(DP_APPLY, m, 1, root) == 0 && !strcmp(ERR, expected));
        dp_free(m);
    }

    /* wrong base: refused, file unchanged */
    fresh("wrongbase", "A", p, sizeof p);
    make_fat(p, 1);
    hash_of(p, h0);
    manifest(&m[0], p, "/System/Library/A", UNSIGN, 4, "removed", WRONG_BASE);
    CHECK(run(DP_APPLY, m, 1, root) == 1 && strstr(ERR, m[0].path) && strstr(ERR, "/System/Library/A"));
    hash_of(p, h1); CHECK(!strcmp(h0, h1));
    CHECK(run(DP_VERIFY, m, 1, root) == 1);
    dp_free(&m[0]);
    /* expect bytes that don't match: refusal names the manifest line */
    manifest(&m[0], p, "/System/Library/A", UNSIGN, 4, "removed", WRONG_EXPECT);
    CHECK(run(DP_APPLY, m, 1, root) == 1 && strstr(ERR, ":5:"));   /* line 5: the first hunk */
    hash_of(p, h1); CHECK(!strcmp(h0, h1));
    dp_free(&m[0]);
    /* bytes match but the hash doesn't */
    manifest(&m[0], p, "/System/Library/A", UNSIGN, 4, "removed", WRONG_RESULT);
    CHECK(run(DP_APPLY, m, 1, root) == 1 && strstr(ERR, "tool or manifest bug"));
    hash_of(p, h1); CHECK(!strcmp(h0, h1));
    dp_free(&m[0]);

    /* a missing slice */
    {
        const hs arm[] = { { "arm64", TEXT_OFF, "00" } };
        manifest(&m[0], p, "/System/Library/A", arm, 1, "stale", 0);
        CHECK(run(DP_APPLY, m, 1, root) == 1 && strstr(ERR, "arm64"));
        hash_of(p, h1); CHECK(!strcmp(h0, h1));
        dp_free(&m[0]);
    }
    /* a hunk past its slice's end */
    {
        const hs past[] = { { "i386", N - 1, "abab" } };
        manifest(&m[0], p, "/System/Library/A", past, 1, "stale", WRONG_RESULT);   /* hashes are moot */
        CHECK(run(DP_APPLY, m, 1, root) == 1);
        dp_free(&m[0]);
    }

    /* a fat file with two slices of one arch is refused */
    fresh("duparch", "D", p, sizeof p);
    {
        const char *mk = getenv("DRYDOCK_MAKEFAT");
        char s0[1300], cmd[5000];
        size_t at;
        uint8_t *a = image(0, 0, &at);
        const hs one[] = { { "i386", TEXT_OFF, "c3" } };
        snprintf(s0, sizeof s0, "%s/s0", dir);
        put_file(s0, a, N); free(a);
        snprintf(cmd, sizeof cmd, "'%s' '%s' '%s' 7 3 12 '%s' 7 3 12", mk, p, s0, s0);
        CHECK(system(cmd) == 0);
        hash_of(p, h0);
        manifest(&m[0], p, "/System/Library/D", one, 1, "unchanged", 0);
        CHECK(run(DP_APPLY, m, 1, root) == 1 && strstr(ERR, "two i386 slices"));
        CHECK(run(DP_VERIFY, m, 1, root) == 1);
        hash_of(p, h1); CHECK(!strcmp(h0, h1));
        dp_free(&m[0]);
    }

    /* thin: the hunk's arch must be the header's own */
    fresh("thin", "T", p, sizeof p);
    make_thin(p, 1, 0);
    {
        const hs ok[] = { { "x86_64", TEXT_OFF, "c3" } }, bad[] = { { "i386", TEXT_OFF, "c3" } };
        manifest(&m[0], p, "/System/Library/T", ok, 1, "unchanged", 0);
        CHECK(run(DP_VERIFY, m, 1, root) == 0);
        CHECK(run(DP_APPLY, m, 1, root) == 0);
        hash_of(p, h0); CHECK(!strcmp(h0, m[0].result));
        CHECK(run(DP_REMOVE, m, 1, root) == 0);
        hash_of(p, h0); CHECK(!strcmp(h0, m[0].base));
        dp_free(&m[0]);
        manifest(&m[0], p, "/System/Library/T", bad, 1, "unchanged", 0);
        CHECK(run(DP_APPLY, m, 1, root) == 1 && strstr(ERR, "i386"));
        hash_of(p, h1); CHECK(!strcmp(h0, h1));
        dp_free(&m[0]);
    }
    /* thin 32-bit too */
    fresh("thin32", "T", p, sizeof p);
    make_thin(p, 0, 0);
    {
        const hs ok[] = { { "i386", TEXT_OFF, "c3" } };
        manifest(&m[0], p, "/System/Library/T", ok, 1, "unchanged", 0);
        CHECK(run(DP_APPLY, m, 1, root) == 0);
        hash_of(p, h0); CHECK(!strcmp(h0, m[0].result));
        dp_free(&m[0]);
    }

    /* two manifests, the second at a wrong base: neither written */
    fresh("two", "A", p, sizeof p);
    snprintf(q, sizeof q, "%s/System/Library/B", root);
    make_fat(p, 1); make_fat(q, 0);
    hash_of(p, h0); hash_of(q, h1);
    manifest(&m[0], p, "/System/Library/A", UNSIGN, 4, "removed", 0);
    manifest(&m[1], q, "/System/Library/B", TEXT2, 2, "unchanged", WRONG_BASE);
    CHECK(run(DP_APPLY, m, 2, root) == 1);
    hash_of(p, h2); CHECK(!strcmp(h0, h2));
    hash_of(q, h2); CHECK(!strcmp(h1, h2));
    dp_free(&m[1]);

    /* before_stage fails on idx 1: nothing written, no temp files left */
    manifest(&m[1], q, "/System/Library/B", TEXT2, 2, "unchanged", 0);
    stage_hook = fail_on_1;
    CHECK(run(DP_APPLY, m, 2, root) == 1);
    hash_of(p, h2); CHECK(!strcmp(h0, h2));
    hash_of(q, h2); CHECK(!strcmp(h1, h2));
    { char d[1400]; snprintf(d, sizeof d, "%s/System/Library", root); CHECK(entries(d) == 2); }

    /* before_commit fails on idx 1: file 0 rolled back to base, file 1 untouched */
    ino = ino_of(q);
    commit_hook = fail_on_1;
    CHECK(run(DP_APPLY, m, 2, root) == 1 && strstr(ERR, "rolled back"));
    hash_of(p, h2); CHECK(!strcmp(h0, h2));
    hash_of(q, h2); CHECK(!strcmp(h1, h2));
    CHECK(ino_of(q) == ino);
    { char d[1400]; snprintf(d, sizeof d, "%s/System/Library", root); CHECK(entries(d) == 2); }

    /* a rollback that cannot happen is reported by path: the directory
     * turns read-only after file 0 is renamed (as root it would not bite) */
    if (geteuid() != 0) {
        char d[1400];
        snprintf(d, sizeof d, "%s/System/Library", root);
        commit_hook = lock_on_1; hook_ctx = d;
        CHECK(run(DP_APPLY, m, 2, root) == 1 && strstr(ERR, "COULD NOT BE RESTORED") && strstr(ERR, p));
        chmod(d, 0755);
        hash_of(p, h2); CHECK(!strcmp(h2, m[0].result));
        hash_of(q, h2); CHECK(!strcmp(h1, h2));
        /* B's staged temp too: the locked directory kept wa_abort from removing it */
        CHECK(entries(d) == 3);
        { char cmd[1600]; snprintf(cmd, sizeof cmd, "rm -f '%s'/B.*", d); CHECK(system(cmd) == 0); }
        CHECK(run(DP_REMOVE, m, 1, root) == 0);
    }

    /* a target that changes between its staging and its rename is not
     * renamed over; the ones already renamed are rolled back */
    {
        char d[1400];
        snprintf(d, sizeof d, "%s/System/Library", root);
        commit_hook = truncate_on_1; hook_ctx = q;
        CHECK(run(DP_APPLY, m, 2, root) == 1 && strstr(ERR, "changed since it was read") && strstr(ERR, "rolled back"));
        hash_of(p, h2); CHECK(!strcmp(h0, h2));
        b1 = get_file(q, &n1); CHECK(n1 == 16); free(b1);
        CHECK(entries(d) == 2);
        make_fat(q, 0); hash_of(q, h2); CHECK(!strcmp(h1, h2));

        /* rollback leaves alone a target someone else replaced after our rename */
        commit_hook = swap0_fail_on_1; hook_ctx = p;
        CHECK(run(DP_APPLY, m, 2, root) == 1 && strstr(ERR, "COULD NOT BE RESTORED") && strstr(ERR, "something else"));
        b1 = get_file(p, &n1); CHECK(n1 == 4 && b1[0] == 1); free(b1);
        hash_of(q, h2); CHECK(!strcmp(h1, h2));
        CHECK(entries(d) == 2);
        make_fat(p, 1); hash_of(p, h2); CHECK(!strcmp(h0, h2));
    }

    /* a multi-manifest apply where one is already applied: the other proceeds */
    CHECK(run(DP_APPLY, m, 1, root) == 0);
    ino = ino_of(p);
    CHECK(run(DP_APPLY, m, 2, root) == 0 && strstr(OUT, "already applied"));
    CHECK(ino_of(p) == ino);
    hash_of(q, h2); CHECK(!strcmp(h2, m[1].result));

    /* Review Focus 2: the same target twice is refused before anything is staged */
    {
        int calls = 0;
        CHECK(run(DP_REMOVE, m, 2, root) == 0);
        dp_free(&m[1]);
        manifest(&m[1], p, "/System/Library/A", UNSIGN, 4, "removed", 0);
        stage_hook = count_calls; hook_ctx = &calls;
        CHECK(run(DP_APPLY, m, 2, root) == 1 && calls == 0 && strstr(ERR, "/System/Library/A"));
        hash_of(p, h2); CHECK(!strcmp(h0, h2));
        dp_free(&m[1]);
        /* ... also when the two spellings differ */
        manifest(&m[1], p, "/System//Library/A", UNSIGN, 4, "removed", 0);
        CHECK(run(DP_APPLY, m, 2, root) == 1);
        hash_of(p, h2); CHECK(!strcmp(h0, h2));
        dp_free(&m[1]);
    }

    /* Review Focus 5: the file changes between read and stage */
    {
        stage_hook = truncate_hook; hook_ctx = p;
        CHECK(run(DP_APPLY, m, 1, root) == 1 && strstr(ERR, "changed since it was read"));
        b1 = get_file(p, &n1); CHECK(n1 == 16); free(b1);
        { char d[1400]; snprintf(d, sizeof d, "%s/System/Library", root); CHECK(entries(d) == 2); }
    }
    dp_free(&m[0]);

    /* --root confinement: the target resolves under root; a twin outside root is untouched */
    fresh("conf", "A", p, sizeof p);
    make_fat(p, 1);
    snprintf(q, sizeof q, "%s/twin", dir);
    make_fat(q, 1);
    hash_of(q, h1);
    manifest(&m[0], p, "/System/Library/A", UNSIGN, 4, "removed", 0);
    CHECK(run(DP_APPLY, m, 1, root) == 0);
    hash_of(p, h0); CHECK(!strcmp(h0, m[0].result));
    hash_of(q, h2); CHECK(!strcmp(h1, h2));
    dp_free(&m[0]);
    /* a target with .. is refused */
    manifest(&m[0], q, "/System/../../twin", UNSIGN, 4, "removed", WRONG_BASE);   /* q: p is already patched */
    CHECK(run(DP_APPLY, m, 1, root) == 1);
    hash_of(q, h2); CHECK(!strcmp(h1, h2));
    dp_free(&m[0]);
    /* root itself may be a symlink */
    {
        char link[1400];
        snprintf(link, sizeof link, "%s/conf-link", dir);
        CHECK(symlink(root, link) == 0);
        /* made from the twin, still at base: p is at result, so this remove really writes */
        manifest(&m[0], q, "/System/Library/A", UNSIGN, 4, "removed", 0);
        CHECK(run(DP_REMOVE, m, 1, link) == 0 && strstr(OUT, ": removed"));
        hash_of(p, h0); CHECK(!strcmp(h0, m[0].base));
        dp_free(&m[0]);
        /* no root: the target is used as it stands, every component
         * checked ($TMPDIR is under /var, a symlink, hence realpath) */
        {
            char real[PATH_MAX];   /* platform: glibc's fortified realpath aborts on a smaller buffer */
            CHECK(realpath(p, real) != NULL);
            manifest(&m[0], p, real, UNSIGN, 4, "removed", 0);
        }
        CHECK(run(DP_STATUS, m, 1, NULL) == 0 && strstr(OUT, " base "));
        CHECK(run(DP_STATUS, m, 1, "") == 0 && strstr(OUT, " base "));
        /* without a root, a change ends with one line on stderr: rebuild the shared cache, then restart */
        {
            const char *note = "sudo update_dyld_shared_cache -force";
            CHECK(run(DP_VERIFY, m, 1, NULL) == 0 && !*ERR);
            commit_hook = fail_on_0;
            CHECK(run(DP_APPLY, m, 1, NULL) == 1 && !strstr(ERR, note));
            CHECK(run(DP_APPLY, m, 1, NULL) == 0 && strstr(ERR, note) && strstr(ERR, "restart"));
            CHECK(strchr(ERR, '\n') == ERR + strlen(ERR) - 1);
            CHECK(!strstr(OUT, note));
            CHECK(run(DP_APPLY, m, 1, NULL) == 0 && !*ERR);   /* already applied: nothing changed */
            CHECK(run(DP_REMOVE, m, 1, "/") == 0 && strstr(ERR, note));   /* "/" is no root either */
            CHECK(run(DP_REMOVE, m, 1, NULL) == 0 && !*ERR);
        }
        dp_free(&m[0]);
        /* ...so a target through a symlinked component is refused: conf-link, since
         * $TMPDIR need not hold one (platform: Linux's /__w/_temp holds none) */
        {
            char via[1600];
            snprintf(via, sizeof via, "%s/System/Library/A", link);
            manifest(&m[0], p, via, UNSIGN, 4, "removed", 0);
        }
        CHECK(run(DP_STATUS, m, 1, NULL) == 1 && strstr(ERR, "symlink") && strstr(ERR, "conf-link"));
        dp_free(&m[0]);
    }

    /* Review Focus 1: a symlinked target, or a symlinked parent, is refused */
    fresh("links", "Versions/A/F", p, sizeof p);
    {
        char d[1400], l[1400];
        snprintf(d, sizeof d, "%s/System/Library/Versions/A", root); mkdirs(d);
        make_fat(p, 1);
        hash_of(p, h0);
        snprintf(l, sizeof l, "%s/System/Library/Versions/Current", root);
        CHECK(symlink("A", l) == 0);
        manifest(&m[0], p, "/System/Library/Versions/Current/F", UNSIGN, 4, "removed", 0);
        CHECK(run(DP_APPLY, m, 1, root) == 1 && strstr(ERR, "Versions/Current"));
        hash_of(p, h1); CHECK(!strcmp(h0, h1));
        dp_free(&m[0]);
        snprintf(l, sizeof l, "%s/System/Library/FL", root);
        CHECK(symlink("Versions/A/F", l) == 0);
        manifest(&m[0], p, "/System/Library/FL", UNSIGN, 4, "removed", 0);
        CHECK(run(DP_APPLY, m, 1, root) == 1 && strstr(ERR, "FL"));
        { struct stat st; CHECK(lstat(l, &st) == 0 && S_ISLNK(st.st_mode)); }
        hash_of(p, h1); CHECK(!strcmp(h0, h1));
        dp_free(&m[0]);
        /* a second hard link is refused too */
        snprintf(l, sizeof l, "%s/System/Library/HL", root);
        CHECK(link(p, l) == 0);
        manifest(&m[0], p, "/System/Library/HL", UNSIGN, 4, "removed", 0);
        CHECK(run(DP_APPLY, m, 1, root) == 1);
        hash_of(p, h1); CHECK(!strcmp(h0, h1));
        dp_free(&m[0]);
        /* a parent that is a regular file is refused, by its name */
        manifest(&m[0], p, "/System/Library/Versions/A/F/G", UNSIGN, 4, "removed", 0);
        CHECK(run(DP_APPLY, m, 1, root) == 1 && strstr(ERR, "Versions/A/F is not a directory"));
        hash_of(p, h1); CHECK(!strcmp(h0, h1));
        dp_free(&m[0]);
    }

    /* signature: `stale` whose result lacks LC_CODE_SIGNATURE is refused; `removed` is accepted */
    fresh("sig", "S", p, sizeof p);
    make_fat(p, 1);
    {
        size_t sc32, sc64;
        uint8_t *x = image(0, 1, &sc32), *y = image(1, 1, &sc64);
        char hdr32[40], hdr64[40];
        hs rm[4];
        uint32_t v[2];
        memcpy(v, x + 16, 8); v[0]--; v[1] -= 16; hex((uint8_t *)v, 8, hdr32);
        memcpy(v, y + 16, 8); v[0]--; v[1] -= 16; hex((uint8_t *)v, 8, hdr64);
        rm[0].arch = "i386";   rm[0].off = 16;   rm[0].rep = hdr32;
        rm[1].arch = "i386";   rm[1].off = sc32; rm[1].rep = "00000000000000000000000000000000";
        rm[2].arch = "x86_64"; rm[2].off = 16;   rm[2].rep = hdr64;
        rm[3].arch = "x86_64"; rm[3].off = sc64; rm[3].rep = "00000000000000000000000000000000";
        manifest(&m[0], p, "/System/Library/S", rm, 4, "stale", 0);
        CHECK(run(DP_VERIFY, m, 1, root) == 1 && strstr(ERR, "removed"));
        dp_free(&m[0]);
        manifest(&m[0], p, "/System/Library/S", rm, 4, "unchanged", 0);
        CHECK(run(DP_VERIFY, m, 1, root) == 1);
        dp_free(&m[0]);
        manifest(&m[0], p, "/System/Library/S", rm, 4, "removed", 0);
        CHECK(run(DP_VERIFY, m, 1, root) == 0);
        CHECK(strstr(OUT, "hunk 1 i386 0x10 8 -\n") != NULL);
        /* and verify from the result state agrees */
        CHECK(run(DP_APPLY, m, 1, root) == 0 && run(DP_VERIFY, m, 1, root) == 0);
        dp_free(&m[0]);
        free(x); free(y);
    }
    /* `stale` declared for text hunks under a signature is accepted; `removed` is not */
    fresh("sig2", "S", p, sizeof p);
    make_fat(p, 1);
    manifest(&m[0], p, "/System/Library/S", TEXT2, 2, "removed", 0);
    CHECK(run(DP_VERIFY, m, 1, root) == 1 && strstr(ERR, "stale"));
    dp_free(&m[0]);
    manifest(&m[0], p, "/System/Library/S", TEXT2, 2, "stale", 0);
    CHECK(run(DP_VERIFY, m, 1, root) == 0);
    /* ... but not applied: 10.9 kills a kill-on-invalid process that maps it. Nothing is staged, and a second,
     * good manifest is not applied either. */
    hash_of(p, h0);
    snprintf(q, sizeof q, "%s/System/Library/T", root);
    make_fat(q, 1); hash_of(q, h1);
    manifest(&m[1], q, "/System/Library/T", UNSIGN, 4, "removed", 0);
    {
        int calls = 0;
        stage_hook = count_calls; hook_ctx = &calls;
        CHECK(run(DP_APPLY, m, 2, root) == 1 && calls == 0 && strstr(ERR, "stale") && strstr(ERR, "/System/Library/S"));
    }
    hash_of(p, h2); CHECK(!strcmp(h0, h2));
    hash_of(q, h2); CHECK(!strcmp(h1, h2));
    dp_free(&m[1]);
    /* a file some other tool left at the stale result can still be verified and put back */
    b1 = get_file(p, &n1);
    b1[slice_at(b1, n1, "i386") + TEXT_OFF] = b1[slice_at(b1, n1, "i386") + TEXT_OFF + 1] = 0x90;
    b1[slice_at(b1, n1, "x86_64") + TEXT_OFF + 4] = b1[slice_at(b1, n1, "x86_64") + TEXT_OFF + 5] = 0xcc;
    put_file(p, b1, n1); free(b1);
    hash_of(p, h2); CHECK(!strcmp(h2, m[0].result));
    CHECK(run(DP_STATUS, m, 1, root) == 0 && strstr(OUT, " patched "));
    CHECK(run(DP_VERIFY, m, 1, root) == 0);
    CHECK(run(DP_REMOVE, m, 1, root) == 0 && strstr(OUT, ": removed"));
    hash_of(p, h2); CHECK(!strcmp(h0, h2));
    dp_free(&m[0]);
    /* apply computes the outcome; it does not take the manifest's word for it */
    manifest(&m[0], p, "/System/Library/S", TEXT2, 2, "removed", 0);
    CHECK(run(DP_APPLY, m, 1, root) == 1 && strstr(ERR, "stale"));
    hash_of(p, h2); CHECK(!strcmp(h0, h2));
    dp_free(&m[0]);
    /* slices that disagree are refused, naming each */
    {
        size_t sc32;
        uint8_t *x = image(0, 1, &sc32);
        char hdr32[40];
        uint32_t v[2];
        hs mix[3];
        memcpy(v, x + 16, 8); v[0]--; v[1] -= 16; hex((uint8_t *)v, 8, hdr32);
        mix[0].arch = "i386";   mix[0].off = 16;       mix[0].rep = hdr32;
        mix[1].arch = "i386";   mix[1].off = sc32;     mix[1].rep = "00000000000000000000000000000000";
        mix[2].arch = "x86_64"; mix[2].off = TEXT_OFF; mix[2].rep = "c3";
        manifest(&m[0], p, "/System/Library/S", mix, 3, "removed", 0);
        CHECK(run(DP_VERIFY, m, 1, root) == 1 && strstr(ERR, "i386 removed") && strstr(ERR, "x86_64 stale"));
        dp_free(&m[0]);
        free(x);
    }

    /* ---------- D3 Task 4: v2 grouped operations, ordering, ownership & recovery ---------- */
    {
        char v2dir[1200], v2root[1300], v2pl[1300], v2tx[1300], v2man[1300];
        char p_help[1400], p_dep[1400], p_rep[1400];
        uint8_t dep_old[120], dep_new[180], dep_df[120], dep_ef[60], dep_dr[120];
        uint8_t rep_old[90], rep_new[60], help_bytes[48];
        char h_dep_old[65], h_dep_new[65], h_rep_old[65], h_rep_new[65], h_help[65];
        char h_fwd[65], h_rev[65];
        uint8_t *fwd_b = NULL, *rev_b = NULL;
        size_t fwd_l = 0, rev_l = 0, i;
        dp_manifest mv2;
        char merr[300], mtext[4096];
        FILE *f;
        struct stat st1, st2;
        char xv[16];
        struct v2_hctx hc;
        dp_v2_opts vo;

        /* Tiny local helpers via C99 block. */
        snprintf(v2dir, sizeof v2dir, "%s/v2", dir);
        snprintf(v2root, sizeof v2root, "%s/root", v2dir);
        snprintf(v2pl, sizeof v2pl, "%s/payloads", v2dir);
        snprintf(v2tx, sizeof v2tx, "%s/tx.tsv", v2dir);
        snprintf(v2man, sizeof v2man, "%s/set.txt", v2dir);
        mkdir(v2dir, 0755);
        mkdir(v2root, 0755);
        mkdir(v2pl, 0755);
        {
            char d1[1400];
            snprintf(d1, sizeof d1, "%s/usr", v2root); mkdir(d1, 0755);
            snprintf(d1, sizeof d1, "%s/usr/lib", v2root); mkdir(d1, 0755);
        }
        snprintf(p_help, sizeof p_help, "%s/usr/lib/libhelper.dylib", v2root);
        snprintf(p_dep, sizeof p_dep, "%s/usr/lib/dep.bin", v2root);
        snprintf(p_rep, sizeof p_rep, "%s/usr/lib/rep.bin", v2root);

        for (i = 0; i < 120; i++) {
            dep_old[i] = (uint8_t)((i * 7u + 3u) & 0xffu);
            dep_new[i] = (uint8_t)(dep_old[i] ^ 0x33u);
            dep_df[i] = (uint8_t)(dep_new[i] - dep_old[i]);
            dep_dr[i] = (uint8_t)(dep_old[i] - dep_new[i]);
        }
        for (i = 0; i < 60; i++) { dep_ef[i] = (uint8_t)(0x80u + i); dep_new[120 + i] = dep_ef[i]; }
        for (i = 0; i < 90; i++) rep_old[i] = (uint8_t)(0x20u + i);
        for (i = 0; i < 60; i++) rep_new[i] = (uint8_t)(0xe0u - i);
        for (i = 0; i < 48; i++) help_bytes[i] = (uint8_t)(0x41u + (i % 26u));

        /* Build forward (120->180) and reverse (180->120) BSDIFF40 payloads. */
        {
            uint8_t ctrl_f[24] = {0}, ctrl_r[24] = {0};
            uint8_t ccf[1024], cdf[1024], cef[1024], ccr[1024], cdr[1024], cer[1024];
            unsigned int cl, dl, el;
            ctrl_f[0] = 120; ctrl_f[8] = 60;
            cl = sizeof ccf; CHECK(BZ2_bzBuffToBuffCompress((char *)ccf, &cl, (char *)ctrl_f, 24, 1, 0, 30) == BZ_OK);
            dl = sizeof cdf; CHECK(BZ2_bzBuffToBuffCompress((char *)cdf, &dl, (char *)dep_df, 120, 1, 0, 30) == BZ_OK);
            el = sizeof cef; CHECK(BZ2_bzBuffToBuffCompress((char *)cef, &el, (char *)dep_ef, 60, 1, 0, 30) == BZ_OK);
            fwd_l = 32u + cl + dl + el;
            fwd_b = malloc(fwd_l); CHECK(fwd_b != NULL);
            memcpy(fwd_b, "BSDIFF40", 8);
            memset(fwd_b + 8, 0, 24);
            fwd_b[8] = (uint8_t)(cl & 0xffu); fwd_b[9] = (uint8_t)((cl >> 8) & 0xffu);
            fwd_b[16] = (uint8_t)(dl & 0xffu); fwd_b[17] = (uint8_t)((dl >> 8) & 0xffu);
            fwd_b[24] = 180;
            memcpy(fwd_b + 32, ccf, cl); memcpy(fwd_b + 32 + cl, cdf, dl); memcpy(fwd_b + 32 + cl + dl, cef, el);

            ctrl_r[0] = 120;
            cl = sizeof ccr; CHECK(BZ2_bzBuffToBuffCompress((char *)ccr, &cl, (char *)ctrl_r, 24, 1, 0, 30) == BZ_OK);
            dl = sizeof cdr; CHECK(BZ2_bzBuffToBuffCompress((char *)cdr, &dl, (char *)dep_dr, 120, 1, 0, 30) == BZ_OK);
            el = sizeof cer; CHECK(BZ2_bzBuffToBuffCompress((char *)cer, &el, (char *)"", 0, 1, 0, 30) == BZ_OK);
            rev_l = 32u + cl + dl + el;
            rev_b = malloc(rev_l); CHECK(rev_b != NULL);
            memcpy(rev_b, "BSDIFF40", 8);
            memset(rev_b + 8, 0, 24);
            rev_b[8] = (uint8_t)(cl & 0xffu); rev_b[9] = (uint8_t)((cl >> 8) & 0xffu);
            rev_b[16] = (uint8_t)(dl & 0xffu); rev_b[17] = (uint8_t)((dl >> 8) & 0xffu);
            rev_b[24] = 120;
            memcpy(rev_b + 32, ccr, cl); memcpy(rev_b + 32 + cl, cdr, dl); memcpy(rev_b + 32 + cl + dl, cer, el);
        }

        dd_sha256_hex(dep_old, 120, h_dep_old); dd_sha256_hex(dep_new, 180, h_dep_new);
        dd_sha256_hex(rep_old, 90, h_rep_old);  dd_sha256_hex(rep_new, 60, h_rep_new);
        dd_sha256_hex(help_bytes, 48, h_help);
        dd_sha256_hex(fwd_b, fwd_l, h_fwd); dd_sha256_hex(rev_b, rev_l, h_rev);

        /* Write payload files and base targets. */
        {
            char pp[1400];
            snprintf(pp, sizeof pp, "%s/dep-fwd.bsdiff", v2pl); f = fopen(pp, "wb"); CHECK(f && fwrite(fwd_b, 1, fwd_l, f) == fwd_l); if (f) fclose(f);
            snprintf(pp, sizeof pp, "%s/dep-rev.bsdiff", v2pl); f = fopen(pp, "wb"); CHECK(f && fwrite(rev_b, 1, rev_l, f) == rev_l); if (f) fclose(f);
            snprintf(pp, sizeof pp, "%s/rep-new.bin", v2pl); f = fopen(pp, "wb"); CHECK(f && fwrite(rep_new, 1, 60, f) == 60); if (f) fclose(f);
            snprintf(pp, sizeof pp, "%s/rep-old.bin", v2pl); f = fopen(pp, "wb"); CHECK(f && fwrite(rep_old, 1, 90, f) == 90); if (f) fclose(f);
            snprintf(pp, sizeof pp, "%s/libhelper.dylib", v2pl); f = fopen(pp, "wb"); CHECK(f && fwrite(help_bytes, 1, 48, f) == 48); if (f) fclose(f);

            f = fopen(p_dep, "wb"); CHECK(f && fwrite(dep_old, 1, 120, f) == 120); if (f) fclose(f);
            chmod(p_dep, 0640);
#ifdef __APPLE__
            CHECK(setxattr(p_dep, "com.example.v2", "kept", 4, 0, 0) == 0);
            CHECK(chflags(p_dep, UF_NODUMP) == 0);
#else
            CHECK(setxattr(p_dep, "user.example.v2", "kept", 4, 0, 0) == 0);
#endif
            f = fopen(p_rep, "wb"); CHECK(f && fwrite(rep_old, 1, 90, f) == 90); if (f) fclose(f);
            chmod(p_rep, 0600);
        }

        /* Place dep (idx 0) BEFORE helper (idx 1) to verify ordering puts add before dependent. */
        snprintf(mtext, sizeof mtext,
                 "format drydock-patch 2\n"
                 "set v2-synth.1\n"
                 "source owner/repo@sha notes:1\n"
                 "build 13F1911\n"
                 "target /usr/lib/dep.bin after=helper\n"
                 "id dep\nop delta\n"
                 "base sha256 %s 120\nresult sha256 %s 180\n"
                 "signature unchanged\ndyld_cache_member no\n"
                 "payload forward dep-fwd.bsdiff %zu %s\n"
                 "payload reverse dep-rev.bsdiff %zu %s\n"
                 "target /usr/lib/libhelper.dylib\n"
                 "id helper\nop add\n"
                 "base absent\nresult sha256 %s 48\n"
                 "signature unchanged\ndyld_cache_member no\n"
                 "ownership dev.mavergreen.drogue\n"
                 "payload forward libhelper.dylib 48 %s\n"
                 "target /usr/lib/rep.bin\n"
                 "id rep\nop replace\n"
                 "base sha256 %s 90\nresult sha256 %s 60\n"
                 "signature unchanged\ndyld_cache_member no\n"
                 "payload forward rep-new.bin 60 %s\n"
                 "payload reverse rep-old.bin 90 %s\n",
                 h_dep_old, h_dep_new, fwd_l, h_fwd, rev_l, h_rev,
                 h_help, h_help,
                 h_rep_old, h_rep_new, h_rep_new, h_rep_old);
        f = fopen(v2man, "wb"); CHECK(f && fwrite(mtext, 1, strlen(mtext), f) == strlen(mtext)); if (f) fclose(f);
        CHECK(dp_load(v2man, &mv2, merr, sizeof merr) == 0);

        /* Refuse live / root and dp_run v1 path. */
        memset(&vo, 0, sizeof vo);
        vo.payload_dir = v2pl; vo.tx_path = v2tx;
        CHECK(run_v2(DP_STATUS, &mv2, &vo) == 1);
        vo.root = "/";
        CHECK(run_v2(DP_STATUS, &mv2, &vo) == 1);
        vo.root = v2root;
        CHECK(run(DP_STATUS, &mv2, 1, v2root) == 1);

        /* Status and verify write nothing (tx_path stays absent). */
        CHECK(run_v2(DP_STATUS, &mv2, &vo) == 0);
        CHECK(lstat(v2tx, &st1) != 0 && errno == ENOENT);
        CHECK(lstat(p_help, &st1) != 0 && errno == ENOENT);
        CHECK(strstr(OUT, "base") && strstr(OUT, "absent"));
        CHECK(run_v2(DP_VERIFY, &mv2, &vo) == 0);
        CHECK(lstat(v2tx, &st1) != 0 && errno == ENOENT);

        /* Preexisting matching add file without durable ownership MUST be refused. */
        f = fopen(p_help, "wb"); CHECK(f && fwrite(help_bytes, 1, 48, f) == 48); if (f) fclose(f);
        CHECK(run_v2(DP_APPLY, &mv2, &vo) == 1 && strstr(ERR, "ownership"));
        unlink(p_help);

        /* before_stage failing at every index writes nothing. */
        {
            int si;
            vo.before_stage = v2_stage_hook; vo.before_commit = v2_commit_hook;
            vo.before_rollback = v2_rb_hook; vo.hook_ctx = &hc;
            for (si = 0; si < 3; si++) {
                memset(&hc, 0, sizeof hc);
                hc.fail_stage = si; hc.fail_commit = -1; hc.fail_rb = -1; hc.swap_on_idx = -1;
                CHECK(run_v2(DP_APPLY, &mv2, &vo) == 1);
                CHECK(stat(p_dep, &st1) == 0 && st1.st_size == 120);
                CHECK(stat(p_rep, &st2) == 0 && st2.st_size == 90);
                CHECK(lstat(p_help, &st1) != 0 && errno == ENOENT);
            }
        }

        /* before_commit failing at every index on apply rolls back cleanly (incl. unlinking helper). */
        {
            int ci;
            for (ci = 0; ci < 3; ci++) {
                memset(&hc, 0, sizeof hc);
                hc.fail_stage = -1; hc.fail_commit = ci; hc.fail_rb = -1; hc.swap_on_idx = -1;
                CHECK(run_v2(DP_APPLY, &mv2, &vo) == 1);
                CHECK(stat(p_dep, &st1) == 0 && st1.st_size == 120);
                CHECK(stat(p_rep, &st2) == 0 && st2.st_size == 90);
                CHECK(lstat(p_help, &st1) != 0 && errno == ENOENT);
            }
        }

        /* Interrupted rollback leaves tx=pending and surfaces partial state in status. */
        {
            memset(&hc, 0, sizeof hc);
            hc.fail_stage = -1; hc.fail_commit = 0; hc.fail_rb = 1; hc.swap_on_idx = -1;
            CHECK(run_v2(DP_APPLY, &mv2, &vo) == 1 && strstr(ERR, "COULD NOT BE RESTORED"));
            CHECK(run_v2(DP_STATUS, &mv2, &vo) == 1 && strstr(OUT, "unowned tx=pending"));
            CHECK(strstr(ERR, "reconciliation required"));
            CHECK(run_v2(DP_REMOVE, &mv2, &vo) == 1 && strstr(ERR, "reconciliation required"));
            CHECK(stat(p_help, &st1) == 0 && st1.st_size == 48);
            unlink(p_help);
            unlink(v2tx);
        }

        /* A failed remove with an absent helper must never manufacture
         * ownership of an identical file that appears afterward. */
        {
            put_file(p_rep, rep_new, sizeof rep_new);
            hc.fail_stage = 2; hc.fail_commit = -1; hc.fail_rb = -1;
            CHECK(run_v2(DP_REMOVE, &mv2, &vo) == 1 && strstr(ERR, "could not be staged"));
            put_file(p_help, help_bytes, sizeof help_bytes);
            CHECK(run_v2(DP_STATUS, &mv2, &vo) == 1 && strstr(OUT, "unowned"));
            unlink(p_help);
            unlink(v2tx);
            put_file(p_rep, rep_old, sizeof rep_old);
        }

        /* Swapped added file before dependent commit is NOT deleted during rollback. */
        {
            memset(&hc, 0, sizeof hc);
            hc.fail_stage = -1; hc.fail_commit = -1; hc.fail_rb = -1;
            hc.swap_on_idx = 0; hc.swap_path = p_help;
            CHECK(run_v2(DP_APPLY, &mv2, &vo) == 1 && strstr(ERR, "replaced externally"));
            CHECK(stat(p_help, &st1) == 0 && st1.st_size == 5);
            unlink(p_help);
            unlink(v2tx);
        }

        /* Real apply with order check and metadata preservation. */
        vo.before_stage = NULL; vo.before_commit = NULL; vo.before_rollback = NULL; vo.hook_ctx = NULL;
        CHECK(run_v2(DP_APPLY, &mv2, &vo) == 0);
        CHECK(stat(p_dep, &st1) == 0 && st1.st_size == 180 && (st1.st_mode & 07777) == 0640);
        CHECK(stat(p_rep, &st2) == 0 && st2.st_size == 60 && (st2.st_mode & 07777) == 0600);
        CHECK(stat(p_help, &st1) == 0 && st1.st_size == 48);
        memset(xv, 0, sizeof xv);
#ifdef __APPLE__
        CHECK(getxattr(p_dep, "com.example.v2", xv, sizeof xv, 0, 0) == 4 && !memcmp(xv, "kept", 4));
        CHECK(stat(p_dep, &st1) == 0 && (st1.st_flags & UF_NODUMP));
        /* Note: WA_KEEP_FLAGS intentionally excludes UF_COMPRESSED (plain staged bytes). */
#else
        CHECK(getxattr(p_dep, "user.example.v2", xv, sizeof xv, 0, 0) == 4 && !memcmp(xv, "kept", 4));
#endif
        CHECK(stat(v2tx, &st1) == 0);
        /* Verify apply stdout order: helper (add) precedes dep (after=helper). */
        {
            const char *ph = strstr(OUT, "libhelper.dylib: applied");
            const char *pd = strstr(OUT, "dep.bin: applied");
            CHECK(ph && pd && ph < pd);
        }

        /* No-op second apply leaves inode and mtime unchanged. */
        CHECK(stat(p_dep, &st1) == 0);
        CHECK(run_v2(DP_APPLY, &mv2, &vo) == 0 && strstr(OUT, "already applied"));
        CHECK(stat(p_dep, &st2) == 0 && st1.st_ino == st2.st_ino && st1.st_mtime == st2.st_mtime);

        /* before_commit failing at helper unlink (idx 1) during remove rolls back dep & rep cleanly. */
        {
            vo.before_commit = v2_commit_hook; vo.hook_ctx = &hc;
            memset(&hc, 0, sizeof hc);
            hc.fail_stage = -1; hc.fail_commit = 1; hc.fail_rb = -1; hc.swap_on_idx = -1;
            CHECK(run_v2(DP_REMOVE, &mv2, &vo) == 1);
            CHECK(stat(p_dep, &st1) == 0 && st1.st_size == 180);
            CHECK(stat(p_rep, &st2) == 0 && st2.st_size == 60);
            CHECK(stat(p_help, &st1) == 0 && st1.st_size == 48);
            vo.before_commit = NULL; vo.hook_ctx = NULL;
        }

        /* Remove restores dep BEFORE unlinking owned helper, restoring exact lengths & metadata. */
        CHECK(run_v2(DP_REMOVE, &mv2, &vo) == 0);
        {
            const char *pd = strstr(OUT, "dep.bin: removed");
            const char *ph = strstr(OUT, "libhelper.dylib: removed");
            CHECK(pd && ph && pd < ph);
        }
        CHECK(stat(p_dep, &st1) == 0 && st1.st_size == 120 && (st1.st_mode & 07777) == 0640);
        CHECK(stat(p_rep, &st2) == 0 && st2.st_size == 90 && (st2.st_mode & 07777) == 0600);
        CHECK(lstat(p_help, &st1) != 0 && errno == ENOENT);
        CHECK(run_v2(DP_REMOVE, &mv2, &vo) == 0);

        /* Drift/foreign file refused. */
        f = fopen(p_rep, "wb"); CHECK(f && fwrite("DRIFT", 1, 5, f) == 5); if (f) fclose(f);
        CHECK(run_v2(DP_STATUS, &mv2, &vo) == 1 && strstr(OUT, "foreign"));
        CHECK(run_v2(DP_APPLY, &mv2, &vo) == 1 && strstr(ERR, "drift"));
        f = fopen(p_rep, "wb"); CHECK(f && fwrite(rep_old, 1, 90, f) == 90); if (f) fclose(f);
        chmod(p_rep, 0600);

        /* Missing base on replace refused. */
        unlink(p_rep);
        CHECK(run_v2(DP_APPLY, &mv2, &vo) == 1 && strstr(ERR, "missing base"));
        f = fopen(p_rep, "wb"); CHECK(f && fwrite(rep_old, 1, 90, f) == 90); if (f) fclose(f);
        chmod(p_rep, 0600);

        /* Preexisting symlink at add target refused. */
        CHECK(symlink(p_rep, p_help) == 0);
        CHECK(run_v2(DP_APPLY, &mv2, &vo) == 1 && strstr(ERR, "symlink"));
        unlink(p_help);

        dp_free(&mv2);

        /* signature refresh refused on apply (zero writes). */
        {
            char v2ref[1300];
            dp_manifest mr;
            snprintf(v2ref, sizeof v2ref, "%s/ref.txt", v2dir);
            snprintf(mtext, sizeof mtext,
                     "format drydock-patch 2\nset v2-ref\nsource a/b@c t:1\nbuild 13F1911\n"
                     "target /usr/lib/rep.bin\nid rep\nop replace\n"
                     "base sha256 %s 90\nresult sha256 %s 60\n"
                     "signature refresh\ndyld_cache_member no\n"
                     "payload forward rep-new.bin 60 %s\npayload reverse rep-old.bin 90 %s\n",
                     h_rep_old, h_rep_new, h_rep_new, h_rep_old);
            f = fopen(v2ref, "wb"); CHECK(f && fwrite(mtext, 1, strlen(mtext), f) == strlen(mtext)); if (f) fclose(f);
            CHECK(dp_load(v2ref, &mr, merr, sizeof merr) == 0);
            unlink(v2tx);
            CHECK(run_v2(DP_APPLY, &mr, &vo) == 1 && strstr(ERR, "refresh"));
            CHECK(lstat(v2tx, &st1) != 0 && errno == ENOENT);
            dp_free(&mr);
        }

        free(fwd_b); free(rev_b);
    }

    if (fails) { fprintf(stderr, "%d failure(s); scratch left in %s\n", fails, dir); return 1; }
    { char cmd[1200]; snprintf(cmd, sizeof cmd, "rm -rf '%s'", dir); if (system(cmd) != 0) return 1; }
    printf("patch_engine_test: ok\n");
    return 0;
}
