/*
 * tests/atomic_write_test.c -- hermetic tests for wa_write_new: it never
 * writes its input, it writes its output whole or not at all, and the output
 * carries the input's metadata; and for wa_replace and its staging, which
 * keep a replaced file's own metadata and change nothing until committed. Files live in a fresh directory under
 * $TMPDIR; nothing here needs a Mach-O.
 */
#include "atomic_write.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/xattr.h>

#ifdef __APPLE__
#define TEST_XATTR "com.example.tag"
#else
#define TEST_XATTR "user.example.tag"
#endif
#include <unistd.h>

static int fails = 0;
#define CHECK(cond, msg, ...) do { if (!(cond)) { \
    printf("FAIL: " msg "\n", ##__VA_ARGS__); fails++; } } while (0)

static char g_dir[512];

static void path_in(char *out, size_t n, const char *name) {
    snprintf(out, n, "%s/%s", g_dir, name);
}
static void put(const char *path, const char *text, mode_t mode) {
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, mode);
    if (fd >= 0) { if (write(fd, text, strlen(text)) < 0) { /* checked by readers */ } close(fd); }
    chmod(path, mode);
}
static int is(const char *path, const char *text) {
    char buf[256] = {0};
    int fd = open(path, O_RDONLY);
    if (fd < 0) return 0;
    ssize_t n = read(fd, buf, sizeof buf - 1);
    close(fd);
    return n == (ssize_t)strlen(text) && memcmp(buf, text, (size_t)n) == 0;
}
static int entries(void) {
    int n = 0;
    DIR *d = opendir(g_dir);
    struct dirent *e;
    while (d && (e = readdir(d)))
        if (strcmp(e->d_name, ".") && strcmp(e->d_name, "..")) n++;
    if (d) closedir(d);
    return n;
}

static void test_refuses_the_input_itself(void) {
    char in[600], ln[600], hl[600];
    path_in(in, sizeof in, "in"); path_in(ln, sizeof ln, "sym"); path_in(hl, sizeof hl, "hard");
    put(in, "ORIGINAL", 0644);
    CHECK(symlink(in, ln) == 0, "setup: symlink");
    CHECK(link(in, hl) == 0, "setup: hard link");
    const uint8_t nb[] = "NEW";
    CHECK(wa_is_input(in, in) && wa_is_input(in, ln) && wa_is_input(in, hl),
          "wa_is_input: the same path, a symlink, and a hard link are all the input");
    CHECK(wa_write_new(in, in, nb, 3) == WA_IS_INPUT, "the same path is refused");
    CHECK(wa_write_new(in, ln, nb, 3) == WA_IS_INPUT, "a symlink to the input is refused");
    CHECK(wa_write_new(in, hl, nb, 3) == WA_IS_INPUT, "a hard link to the input is refused");
    CHECK(is(in, "ORIGINAL"), "the input is untouched after all three refusals");
    unlink(ln); unlink(hl); unlink(in);
}

static void test_new_output_carries_the_inputs_metadata(void) {
    char in[600], out[600];
    path_in(in, sizeof in, "in"); path_in(out, sizeof out, "out");
    put(in, "ORIGINAL", 0751);
    CHECK(setxattr(in, TEST_XATTR, "keep", 4, 0, 0) == 0, "setup: xattr");
    const uint8_t nb[] = "NEWCONTENT";
    CHECK(wa_write_new(in, out, nb, 10) == 0, "a new output is written");
    CHECK(is(out, "NEWCONTENT"), "the output has the new content");
    CHECK(is(in, "ORIGINAL"), "the input is untouched");
    struct stat st;
    CHECK(stat(out, &st) == 0 && (st.st_mode & 07777) == 0751,
          "the output has the input's mode (got %o)", (unsigned)(st.st_mode & 07777));
    char v[8] = {0};
    CHECK(getxattr(out, TEST_XATTR, v, sizeof v, 0, 0) == 4 && memcmp(v, "keep", 4) == 0,
          "the output has the input's extended attribute");
    unlink(in); unlink(out);
}

static void test_existing_output_is_replaced(void) {
    char in[600], out[600];
    path_in(in, sizeof in, "in"); path_in(out, sizeof out, "out");
    put(in, "ORIGINAL", 0644);
    put(out, "STALE", 0644);
    struct stat before; stat(out, &before);
    const uint8_t nb[] = "FRESH";
    CHECK(wa_write_new(in, out, nb, 5) == 0, "an existing output is replaced");
    struct stat after; stat(out, &after);
    CHECK(is(out, "FRESH") && after.st_ino != before.st_ino,
          "... by a new file, not written through the old one");
    unlink(in); unlink(out);
}

static void test_a_failed_write_leaves_the_output_as_it_was(void) {
    char in[600], out[600];
    path_in(in, sizeof in, "in"); path_in(out, sizeof out, "out");
    put(in, "ORIGINAL", 0644);
    put(out, "STALE", 0644);
    int before = entries();
    /* A file-size limit below the new content makes write() fail partway
     * with EFBIG; SIGXFSZ, which would otherwise kill the process, is
     * ignored so the failure comes back as an error. */
    signal(SIGXFSZ, SIG_IGN);
    struct rlimit old, lim;
    getrlimit(RLIMIT_FSIZE, &old);
    lim = old; lim.rlim_cur = 4;
    setrlimit(RLIMIT_FSIZE, &lim);
    const uint8_t nb[] = "FAR-TOO-LONG-FOR-THE-LIMIT";
    int rc = wa_write_new(in, out, nb, sizeof nb - 1);
    setrlimit(RLIMIT_FSIZE, &old);
    CHECK(rc == WA_FAILED, "a write that fails partway reports failure (got %d)", rc);
    CHECK(is(out, "STALE"), "the output is as it was");
    CHECK(entries() == before, "no temp file is left behind (%d entries, was %d)", entries(), before);
    unlink(in); unlink(out);
}

static void test_replace_keeps_the_files_mode(void) {
    char f[600];
    path_in(f, sizeof f, "nib");
    put(f, "NIBArchive", 0640);
    CHECK(setxattr(f, TEST_XATTR, "keep", 4, 0, 0) == 0, "setup: xattr");
    int before = entries();
    const uint8_t nb[] = "bplist00";
    CHECK(wa_replace(f, nb, 8) == 0, "wa_replace replaces a file");
    struct stat st;
    CHECK(is(f, "bplist00"), "the file has the new content");
    CHECK(stat(f, &st) == 0 && (st.st_mode & 07777) == 0640, "the file keeps its mode (got %o)", (unsigned)(st.st_mode & 07777));
    char v[8] = {0};
    CHECK(getxattr(f, TEST_XATTR, v, sizeof v, 0, 0) == 4 && memcmp(v, "keep", 4) == 0, "the file keeps its extended attribute");
    CHECK(entries() == before, "no temp file remains (%d entries, was %d)", entries(), before);
    unlink(f);
}

static void test_staged_files_change_nothing_until_committed(void) {
    char a[600], b[600];
    struct wa_staged sa, sb;
    path_in(a, sizeof a, "a"); path_in(b, sizeof b, "b");
    put(a, "OLD-A", 0644);
    put(b, "OLD-B", 0600);
    int before = entries();
    CHECK(wa_stage(a, (const uint8_t *)"NEW-A", 5, &sa) == 0 && wa_stage(b, (const uint8_t *)"NEW-B", 5, &sb) == 0, "both stage");
    CHECK(is(a, "OLD-A") && is(b, "OLD-B") && entries() == before + 2, "staging leaves both as they were, beside two temps");
    wa_abort(&sb);
    CHECK(is(b, "OLD-B") && entries() == before + 1, "an aborted staging leaves its file as it was and removes its temp");
    CHECK(wa_commit(&sa) == 0 && is(a, "NEW-A") && entries() == before, "a commit puts the new content in place");
    char n[600];
    struct stat st;
    path_in(n, sizeof n, "new");
    mode_t mask = umask(022);
    CHECK(wa_replace(n, (const uint8_t *)"FRESH", 5) == 0 && is(n, "FRESH") && stat(n, &st) == 0 && (st.st_mode & 07777) == 0644,
          "a file that did not exist is created with the umask's mode (got %o)", (unsigned)(st.st_mode & 07777));
    umask(mask);
    unlink(a); unlink(b); unlink(n);
}

static void test_staging_in_a_read_only_dir_fails_cleanly(void) {
    char d[600], f[600];
    struct wa_staged s;
    if (geteuid() == 0) { printf("SKIP: staging in a read-only dir: running as root\n"); return; }
    path_in(d, sizeof d, "ro");
    mkdir(d, 0755);
    snprintf(f, sizeof f, "%s/nib", d);
    put(f, "OLD", 0644);
    chmod(d, 0555);
    CHECK(wa_stage(f, (const uint8_t *)"NEW", 3, &s) == WA_FAILED, "staging in a read-only directory fails");
    CHECK(wa_replace(f, (const uint8_t *)"NEW", 3) == WA_FAILED && is(f, "OLD"), "and wa_replace leaves the file as it was");
    chmod(d, 0755);
    DIR *dd = opendir(d);
    struct dirent *e;
    int n = 0;
    while (dd && (e = readdir(dd))) if (strcmp(e->d_name, ".") && strcmp(e->d_name, "..")) n++;
    if (dd) closedir(dd);
    CHECK(n == 1, "no temp file is left (%d entries)", n);
    unlink(f); rmdir(d);
}

static void test_sync_dir_replaces_and_keeps_the_mode(void) {
    char f[600];
    struct wa_staged s;
    struct stat st;
    path_in(f, sizeof f, "synced");
    put(f, "OLD", 0640);
    int before = entries();
    CHECK(wa_stage_with(f, (const uint8_t *)"NEWER", 5, WA_SYNC_DIR, &s) == 0 && s.flags == WA_SYNC_DIR, "WA_SYNC_DIR stages and records its flags");
    CHECK(wa_commit(&s) == 0 && is(f, "NEWER"), "and commits, with the directory fsynced");
    CHECK(stat(f, &st) == 0 && (st.st_mode & 07777) == 0640, "the file keeps its mode (got %o)", (unsigned)(st.st_mode & 07777));
    CHECK(entries() == before, "no temp file remains");
    unlink(f);
}

static void test_strict_owner_is_for_root_only(void) {
    char f[600];
    struct wa_staged s;
    if (geteuid() == 0) { printf("SKIP: strict owner as non-root: running as root (the root path is tested by hand in the guest)\n"); return; }
    path_in(f, sizeof f, "strict");
    put(f, "OLD", 0644);
    CHECK(wa_stage_with(f, (const uint8_t *)"NEW", 3, WA_STRICT_OWNER, &s) == 0, "WA_STRICT_OWNER still stages when not root");
    CHECK(wa_commit(&s) == 0 && is(f, "NEW"), "and commits");
    unlink(f);
}

#ifdef __APPLE__
static void test_keep_flags(void) {
    char f[600];
    struct wa_staged s;
    struct stat st;
    path_in(f, sizeof f, "flagged");
    put(f, "OLD", 0644);
    CHECK(chflags(f, UF_NODUMP) == 0, "setup: chflags UF_NODUMP");
    CHECK(wa_replace(f, (const uint8_t *)"NEW", 3) == 0 && stat(f, &st) == 0 && !(st.st_flags & UF_NODUMP), "without WA_KEEP_FLAGS the flag is lost");
    CHECK(chflags(f, UF_NODUMP) == 0, "setup: chflags again");
    CHECK(wa_stage_with(f, (const uint8_t *)"NEW2", 4, WA_KEEP_FLAGS, &s) == 0 && wa_commit(&s) == 0, "WA_KEEP_FLAGS replaces the file");
    CHECK(is(f, "NEW2") && stat(f, &st) == 0 && (st.st_flags & UF_NODUMP), "and the flag is kept");
    chflags(f, 0); unlink(f);
}

static void test_keep_flags_refuses_immutable(void) {
    char f[600];
    struct wa_staged s;
    int before;
    path_in(f, sizeof f, "immutable");
    put(f, "OLD", 0644);
    CHECK(chflags(f, UF_IMMUTABLE) == 0, "setup: chflags UF_IMMUTABLE");
    before = entries();
    CHECK(wa_stage_with(f, (const uint8_t *)"NEW", 3, WA_KEEP_FLAGS, &s) == WA_FAILED, "WA_KEEP_FLAGS refuses an immutable target");
    CHECK(entries() == before && is(f, "OLD"), "and leaves nothing behind");
    chflags(f, 0); unlink(f);
}
#endif

static void test_create_exclusive(void) {
    char f[600], ex[600], sym[600], dsym[600], ro[600], rof[600];
    struct stat st;
    int before = entries();
    path_in(f, sizeof f, "created");
    path_in(ex, sizeof ex, "exists");
    path_in(sym, sizeof sym, "sym-live");
    path_in(dsym, sizeof dsym, "sym-dangling");

    /* Clean exclusive creation with explicit mode and WA_SYNC_DIR. */
    CHECK(wa_create_exclusive(f, (const uint8_t *)"EXCLUSIVE", 9, 0640, WA_SYNC_DIR) == 0,
          "wa_create_exclusive creates a new file");
    CHECK(is(f, "EXCLUSIVE") && stat(f, &st) == 0 && (st.st_mode & 07777) == 0640,
          "created file has exact bytes and mode (got %o)", (unsigned)(st.st_mode & 07777));
    CHECK(entries() == before + 1, "no temp file remains after exclusive create");

    /* Refuses existing regular file. */
    put(ex, "KEEP", 0600);
    before = entries();
    CHECK(wa_create_exclusive(ex, (const uint8_t *)"NOPE", 4, 0644, 0) == WA_EXISTS,
          "wa_create_exclusive refuses an existing regular file");
    CHECK(is(ex, "KEEP") && entries() == before, "existing file untouched and no temp left");

    /* Refuses existing live symlink and dangling symlink. */
    CHECK(symlink(ex, sym) == 0, "setup: live symlink");
    CHECK(symlink("/nonexistent/target", dsym) == 0, "setup: dangling symlink");
    before = entries();
    CHECK(wa_create_exclusive(sym, (const uint8_t *)"NOPE", 4, 0644, 0) == WA_EXISTS,
          "wa_create_exclusive refuses a live symlink");
    CHECK(wa_create_exclusive(dsym, (const uint8_t *)"NOPE", 4, 0644, 0) == WA_EXISTS,
          "wa_create_exclusive refuses a dangling symlink");
    CHECK(is(ex, "KEEP") && entries() == before, "symlink target untouched and no temp left");

    /* Fails cleanly in a read-only directory. */
    if (geteuid() != 0) {
        path_in(ro, sizeof ro, "ro-excl");
        mkdir(ro, 0755);
        snprintf(rof, sizeof rof, "%s/new", ro);
        chmod(ro, 0555);
        CHECK(wa_create_exclusive(rof, (const uint8_t *)"NOPE", 4, 0644, 0) == WA_FAILED,
              "wa_create_exclusive fails in a read-only dir");
        chmod(ro, 0755);
        CHECK(lstat(rof, &st) != 0 && errno == ENOENT, "nothing created in read-only dir");
        rmdir(ro);
    }

    unlink(dsym); unlink(sym); unlink(ex); unlink(f);
}

int main(void) {
    const char *tmp = getenv("TMPDIR");
    snprintf(g_dir, sizeof g_dir, "%s/atomic_write_test.%d", tmp ? tmp : "/tmp", (int)getpid());
    mkdir(g_dir, 0755);
    test_refuses_the_input_itself();
    test_new_output_carries_the_inputs_metadata();
    test_existing_output_is_replaced();
    test_a_failed_write_leaves_the_output_as_it_was();
    test_replace_keeps_the_files_mode();
    test_staged_files_change_nothing_until_committed();
    test_staging_in_a_read_only_dir_fails_cleanly();
    test_sync_dir_replaces_and_keeps_the_mode();
    test_strict_owner_is_for_root_only();
    test_create_exclusive();
#ifdef __APPLE__
    test_keep_flags();
    test_keep_flags_refuses_immutable();
#endif
    rmdir(g_dir);
    printf("atomic_write_test: %d failure(s)\n", fails);
    return fails ? 1 : 0;
}
