/* atomic_write.c -- see atomic_write.h. Moved verbatim (mechanical rename to
 * the wa_ prefix only) from change_dylib.c, where copy_xattrs/write_in_place/
 * write_atomic first shipped. */

#include "atomic_write.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <fcntl.h>
#include <unistd.h>
#include <limits.h>
#include <sys/stat.h>
#include <sys/xattr.h>

/* Copy every extended attribute from `src_path` onto the open descriptor
 * `dst_fd`. 10.9's <sys/xattr.h> has no fd-to-path or fd-to-fd copy call
 * (that's a Sierra-and-later copyfile(3) feature), so this is
 * listxattr+getxattr+fsetxattr by hand. Best-effort in the sense that it
 * keeps going past a single attribute's failure to try the rest, but it
 * DOES report failure to the caller -- silently dropping quarantine et al.
 * is exactly the bug being fixed here, so a failure is surfaced as a
 * warning rather than swallowed. A source with no xattr support at all
 * (ENOTSUP/ENOENT from the initial listxattr) is not an error. */
static int wa_copy_xattrs(const char *src_path, int dst_fd) {
    ssize_t listlen = listxattr(src_path, NULL, 0, 0);
    if (listlen < 0) return (errno == ENOTSUP || errno == ENOENT) ? 0 : -1;
    if (listlen == 0) return 0;

    char *names = (char *)malloc((size_t)listlen);
    if (!names) return -1;
    ssize_t got = listxattr(src_path, names, (size_t)listlen, 0);
    if (got < 0) { free(names); return -1; }

    int rc = 0;
    for (ssize_t off = 0; off < got; ) {
        const char *name = names + off;
        off += (ssize_t)strlen(name) + 1;

        ssize_t vlen = getxattr(src_path, name, NULL, 0, 0, 0);
        if (vlen < 0) { rc = -1; continue; }
        void *val = NULL;
        if (vlen > 0) {
            val = malloc((size_t)vlen);
            if (!val) { rc = -1; continue; }
            ssize_t got2 = getxattr(src_path, name, val, (size_t)vlen, 0, 0);
            if (got2 < 0) { free(val); rc = -1; continue; }
            vlen = got2;
        }
        if (fsetxattr(dst_fd, name, val, (size_t)vlen, 0, 0) != 0) rc = -1;
        free(val);
    }
    free(names);
    return rc;
}

int wa_is_input(const char *in, const char *out) {
    char rin[PATH_MAX], rout[PATH_MAX];
    if (realpath(in, rin) && realpath(out, rout) && strcmp(rin, rout) == 0) return 1;
    struct stat si, so;
    if (stat(in, &si) == 0 && stat(out, &so) == 0 &&
        si.st_dev == so.st_dev && si.st_ino == so.st_ino) return 1;
    return 0;
}

/* fsync `fd`, or with `full` (WA_SYNC_DIR's callers) as far as the platform
 * can. platform: on Darwin fsync(2) hands the data to the drive but does not
 * flush the drive's cache, so a power loss can still lose or reorder it;
 * F_FULLFSYNC (10.3 and later) asks the drive to flush. Some file systems and
 * devices refuse it (ENOTSUP, EINVAL), and then fsync is the best there is. */
static int wa_sync(int fd, int full) {
#if defined(__APPLE__) && defined(F_FULLFSYNC)
    if (full && fcntl(fd, F_FULLFSYNC) == 0) return 0;
#else
    (void)full;
#endif
    return fsync(fd);
}

/* A temp file beside `target` holding buf, with `meta`'s mode, owner and
 * extended attributes when `meta` exists (else, with umask_mode, the umask's mode), fsynced and
 * closed: its malloc'd path, or NULL with the reason on stderr and nothing
 * left behind. */
static char *wa_temp(const char *target, const char *meta, int umask_mode, unsigned flags, const uint8_t *buf, size_t size) {
    struct stat ist;
    int have_meta = (stat(meta, &ist) == 0);
#ifdef __APPLE__
    /* platform: these flags make the rename fail, or are ones we could not
     * put back; refuse before creating anything. */
    if (have_meta && (flags & WA_KEEP_FLAGS) &&
        (ist.st_flags & (UF_IMMUTABLE | SF_IMMUTABLE | UF_APPEND | SF_APPEND))) {
        fprintf(stderr, "%s: immutable or append-only (st_flags 0x%x); refusing to replace it\n",
                target, (unsigned)ist.st_flags);
        return NULL;
    }
#endif
    size_t tlen = strlen(target) + 8;
    char *tmpl = (char *)malloc(tlen);
    if (!tmpl) { fprintf(stderr, "out of memory\n"); return NULL; }
    snprintf(tmpl, tlen, "%s.XXXXXX", target);
    int tfd = mkstemp(tmpl);
    if (tfd < 0) { perror("mkstemp"); free(tmpl); return NULL; }

    if (have_meta) {
        fchmod(tfd, ist.st_mode & 07777);
        if (fchown(tfd, ist.st_uid, ist.st_gid) != 0) {
            /* best-effort: needs privilege */
            if ((flags & WA_STRICT_OWNER) && geteuid() == 0) {
                fprintf(stderr, "%s: cannot give the replacement its owner %d:%d: %s\n",
                        target, (int)ist.st_uid, (int)ist.st_gid, strerror(errno));
                close(tfd); unlink(tmpl); free(tmpl);
                return NULL;
            }
        }
        if (wa_copy_xattrs(meta, tfd) != 0)
            fprintf(stderr, "warning: %s: could not copy all extended attributes "
                            "(e.g. com.apple.quarantine) from %s\n", target, meta);
    } else if (umask_mode) {
        mode_t mask = umask(0);
        umask(mask);
        fchmod(tfd, 0666 & ~mask);
    }

    size_t off = 0;
    int failed = 0;
    while (off < size) {
        ssize_t n = write(tfd, buf + off, size - off);
        if (n < 0) { perror("write"); failed = 1; break; }
        off += (size_t)n;
    }
    if (!failed && wa_sync(tfd, (flags & WA_SYNC_DIR) != 0) != 0) { perror("fsync"); failed = 1; }
#ifdef __APPLE__
    /* platform: after the write, since UF_NOUNLINK-style flags could block it;
     * UF_COMPRESSED stays off because the temp holds uncompressed bytes. */
    if (!failed && have_meta && (flags & WA_KEEP_FLAGS)) {
        unsigned want = (unsigned)ist.st_flags & ~(unsigned)SF_SETTABLE & ~(unsigned)UF_COMPRESSED;
#ifdef SF_SYNTHETIC
        /* platform: SDKs after 10.9 shrink SF_SETTABLE to 0x3fff0000 and name the top two bits SF_SYNTHETIC
         * (0xc0000000, SF_DATALESS among them): read-only flags the kernel reports but keeps out of
         * SF_SUPPORTED, so that chflags setting them fails (sys/stat.h says so). 10.9's SDK has no
         * SF_SYNTHETIC; its SF_SETTABLE, 0xffff0000, already covers those bits. */
        want &= ~(unsigned)SF_SYNTHETIC;
#endif
        if (want && fchflags(tfd, want) != 0) { perror("fchflags"); failed = 1; }
    }
#endif
    if (close(tfd) != 0 && !failed) { perror("close"); failed = 1; }
    if (failed) { unlink(tmpl); free(tmpl); return NULL; }
    return tmpl;
}

int wa_write_new(const char *in, const char *out, const uint8_t *buf, size_t size) {
    if (wa_is_input(in, out)) {
        fprintf(stderr, "%s: the output is the input; refusing to write it\n", out);
        return WA_IS_INPUT;
    }
    /* An existing `out` that is a symlink is followed, so the link keeps
     * pointing where it did and its target gets the new content. */
    char real[PATH_MAX];
    const char *target = (realpath(out, real) != NULL) ? real : out;
    char *tmp = wa_temp(target, in, 0, 0, buf, size);
    if (!tmp) return WA_FAILED;
    if (rename(tmp, target) != 0) {
        perror("rename");
        unlink(tmp);
        free(tmp);
        return WA_FAILED;
    }
    free(tmp);
    return 0;
}

int wa_stage(const char *path, const uint8_t *buf, size_t size, struct wa_staged *out) {
    return wa_stage_with(path, buf, size, 0, out);
}

int wa_stage_with(const char *path, const uint8_t *buf, size_t size, unsigned flags, struct wa_staged *out) {
    char real[PATH_MAX];
    const char *target = (realpath(path, real) != NULL) ? real : path;
    out->tmp = out->target = NULL;
    out->flags = flags;
    if (!(out->target = (char *)malloc(strlen(target) + 1))) { fprintf(stderr, "out of memory\n"); return WA_FAILED; }
    strcpy(out->target, target);
    if (!(out->tmp = wa_temp(target, target, 1, flags, buf, size))) {
        free(out->target);
        out->target = NULL;
        return WA_FAILED;
    }
    return 0;
}

int wa_commit(struct wa_staged *s) {
    int rc = 0;
    if (rename(s->tmp, s->target) != 0) {
        fprintf(stderr, "%s: cannot replace it: %s\n", s->target, strerror(errno));
        unlink(s->tmp);
        rc = WA_FAILED;
    } else if (s->flags & WA_SYNC_DIR) {
        /* The rename is done; only its durability is in doubt. */
        char *dir = strdup(s->target);
        char *slash = dir ? strrchr(dir, '/') : NULL;
        if (slash) { if (slash == dir) slash[1] = '\0'; else *slash = '\0'; }
        int dfd = dir ? open(slash ? dir : ".", O_RDONLY) : -1;
        if (dfd < 0 || wa_sync(dfd, 1) != 0) {
            fprintf(stderr, "%s: replaced, but its directory could not be fsynced (%s); "
                            "the new content is in place\n", s->target, strerror(errno));
            rc = WA_FAILED;
        }
        if (dfd >= 0) close(dfd);
        free(dir);
    }
    free(s->tmp); free(s->target);
    s->tmp = s->target = NULL;
    return rc;
}

void wa_abort(struct wa_staged *s) {
    if (s->tmp) unlink(s->tmp);
    free(s->tmp); free(s->target);
    s->tmp = s->target = NULL;
}

int wa_replace(const char *path, const uint8_t *buf, size_t size) {
    struct wa_staged s;
    if (wa_stage(path, buf, size, &s)) return WA_FAILED;
    return wa_commit(&s);
}

int wa_create_exclusive(const char *path, const uint8_t *buf, size_t size, mode_t mode, unsigned flags) {
    struct stat st;
    if (!path || !path[0]) { fprintf(stderr, "empty target path\n"); return WA_FAILED; }
    /* Refuse before creating any temp if an entry (including a dangling symlink) exists. */
    if (lstat(path, &st) == 0) {
        fprintf(stderr, "%s: already exists; refusing to overwrite\n", path);
        return WA_EXISTS;
    }
    if (errno != ENOENT) {
        fprintf(stderr, "%s: %s\n", path, strerror(errno));
        return WA_FAILED;
    }

    size_t tlen = strlen(path) + 8;
    char *tmpl = (char *)malloc(tlen);
    if (!tmpl) { fprintf(stderr, "out of memory\n"); return WA_FAILED; }
    snprintf(tmpl, tlen, "%s.XXXXXX", path);
    int tfd = mkstemp(tmpl);
    if (tfd < 0) { perror("mkstemp"); free(tmpl); return WA_FAILED; }

    int failed = 0;
    if (fchmod(tfd, mode & 07777) != 0) { perror("fchmod"); failed = 1; }
    size_t off = 0;
    while (!failed && off < size) {
        ssize_t n = write(tfd, buf + off, size - off);
        if (n < 0) {
            if (errno == EINTR) continue;
            perror("write"); failed = 1; break;
        }
        off += (size_t)n;
    }
    if (!failed && wa_sync(tfd, (flags & WA_SYNC_DIR) != 0) != 0) { perror("fsync"); failed = 1; }
    if (close(tfd) != 0 && !failed) { perror("close"); failed = 1; }
    if (failed) { unlink(tmpl); free(tmpl); return WA_FAILED; }

    int rc = 0;
    if (link(tmpl, path) != 0) {
        int e = errno;
        unlink(tmpl);
        free(tmpl);
        if (e == EEXIST) {
            fprintf(stderr, "%s: already exists; refusing to overwrite\n", path);
            return WA_EXISTS;
        }
        fprintf(stderr, "%s: cannot create exclusively: %s\n", path, strerror(e));
        return WA_FAILED;
    }
    unlink(tmpl);
    free(tmpl);

    if (flags & WA_SYNC_DIR) {
        char *dir = strdup(path);
        char *slash = dir ? strrchr(dir, '/') : NULL;
        if (slash) { if (slash == dir) slash[1] = '\0'; else *slash = '\0'; }
        int dfd = dir ? open(slash ? dir : ".", O_RDONLY) : -1;
        if (dfd < 0 || wa_sync(dfd, 1) != 0) {
            fprintf(stderr, "%s: created, but its directory could not be fsynced (%s); "
                            "the new file is in place\n", path, strerror(errno));
            rc = WA_FAILED;
        }
        if (dfd >= 0) close(dfd);
        free(dir);
    }
    return rc;
}
