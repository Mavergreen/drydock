/*
 * drydock-codesign -- the code signatures of Mach-O files, on any host.
 *
 *   drydock-codesign verify FILE
 *     One line for a thin file, one for each slice of a fat one: how it is signed, and whether the signature matches
 *     the file. Exit 0 every 64-bit slice is valid; 1 some slice is not, or is not signed; 2 usage; 3 FILE cannot be
 *     read or holds no 64-bit Mach-O.
 *
 *   drydock-codesign --version
 */
/* platform: the same feature macros as the other tools, so a header's POSIX declarations stay visible under
 * -std=c99 on glibc and on a Mac */
#define _XOPEN_SOURCE 700
#define _DARWIN_C_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "arch_names.h"
#include "codesig.h"
#include "fat.h"
#include "image.h"

#ifndef DRYDOCK_CODESIGN_VERSION
#define DRYDOCK_CODESIGN_VERSION "0"
#endif

enum { VERIFY_VALID, VERIFY_INVALID, USAGE, VERIFY_UNREADABLE };

static int usage(void) {
    fprintf(stderr, "usage: drydock-codesign verify FILE\n"
                    "       drydock-codesign --version\n");
    return USAGE;
}

static uint8_t *read_file(const char *path, size_t *size) {
    int fd = open(path, O_RDONLY | O_NONBLOCK);
    struct stat st;
    uint8_t *buf = NULL;
    size_t n = 0;
    ssize_t got = 0;
    if (fd < 0 || fstat(fd, &st) != 0) goto fail;
    if (!S_ISREG(st.st_mode)) { errno = S_ISDIR(st.st_mode) ? EISDIR : EINVAL; goto fail; }
    if (!(buf = malloc((size_t)st.st_size + 1))) goto fail;
    while (n < (size_t)st.st_size) {
        size_t want = (size_t)st.st_size - n;
        got = read(fd, buf + n, want < 1 << 30 ? want : 1 << 30);
        if (got < 0 && errno == EINTR) continue;
        if (got <= 0) break;
        n += (size_t)got;
    }
    if (got < 0) goto fail;
    close(fd);
    *size = n;
    return buf;
fail:
    fprintf(stderr, "drydock-codesign: %s: cannot read: %s\n", path, strerror(errno));
    free(buf);
    if (fd >= 0) close(fd);
    return NULL;
}

/* Prints what the image's signature is and returns whether it is valid. */
static int report(const mi_image *im) {
    static const char *const states[] = { "not signed", "valid", "stale", "malformed" };
    mcs_info s;
    int unenforced;
    mcs_read(im, &s);
    if (s.identifier[0])
        printf("%s, identifier %s, %s, ", s.cms ? "certificate" : "ad hoc", s.identifier,
               s.sha1 && s.sha256 ? "sha1+sha256" : s.sha1 ? "sha1" : "sha256");
    printf("%s", states[s.state]);
    if (s.why[0]) printf(" (%s)", s.why);
    /* A changed program ran on 10.9.5 with SHA-256 in slot 0, even with SHA-1 beside it. 10.9 runs no arm64. */
    unenforced = s.slot0 && s.slot0 != 1 && im->hdr->cputype == CPU_TYPE_X86_64;
    printf("%s\n", unenforced ? "; 10.9 does not enforce it" : "");
    return s.state == MCS_VALID;
}

/* One slice, its line already headed. Counts it in *checked and *bad when it is a 64-bit Mach-O. */
static void verify_slice(uint8_t *buf, size_t size, int *checked, int *bad) {
    static const uint8_t magic32[] = { 0xce, 0xfa, 0xed, 0xfe }, swapped32[] = { 0xfe, 0xed, 0xfa, 0xce };
    mi_image im;
    if (mi_wrap(buf, size, &im) == 0) {
        ++*checked;
        if (!report(&im)) ++*bad;
    } else if (mi_malformed_64(buf, size)) {
        ++*checked;
        ++*bad;
        printf("malformed (its load commands)\n");
    } else if (size >= 4 && (!memcmp(buf, magic32, 4) || !memcmp(buf, swapped32, 4))) {
        printf("not checked: 32-bit\n");
    } else {
        printf("not checked: not a 64-bit Mach-O\n");
    }
}

static int verify(int argc, char **argv) {
    const char *path;
    uint8_t *buf;
    size_t size;
    mfat_arch64 *archs;
    uint32_t n, i;
    int checked = 0, bad = 0, fat;

    if (argc > 1 && !strcmp(argv[1], "--")) { argv++; argc--; }
    else if (argc > 1 && argv[1][0] == '-') return usage();
    if (argc != 2) return usage();
    path = argv[1];
    if (!(buf = read_file(path, &size))) return VERIFY_UNREADABLE;
    fat = mfat_parse_any(buf, size, &archs, &n);
    if (fat == MFAT_IO_ERROR) {
        fprintf(stderr, "drydock-codesign: out of memory\n");
        free(buf);
        return VERIFY_UNREADABLE;
    }
    if (fat != 0) {
        printf("%s: ", path);
        verify_slice(buf, size, &checked, &bad);
    } else {
        for (i = 0; i < n; i++) {
            char name[32];
            /* A copy: a hostile table can put a slice at an odd offset, and mi_wrap needs an aligned one. */
            uint8_t *slice = malloc((size_t)archs[i].size + 1);
            if (!slice) {
                fprintf(stderr, "drydock-codesign: out of memory\n");
                free(archs);
                free(buf);
                return VERIFY_UNREADABLE;
            }
            memcpy(slice, buf + archs[i].offset, (size_t)archs[i].size);
            ma_describe(archs[i].cputype, archs[i].cpusubtype, name);
            printf("slice %s: ", name);
            verify_slice(slice, (size_t)archs[i].size, &checked, &bad);
            free(slice);
        }
        free(archs);
    }
    free(buf);
    if (fflush(stdout) || ferror(stdout)) {
        fprintf(stderr, "drydock-codesign: cannot write the answer\n");
        return VERIFY_UNREADABLE;
    }
    if (!checked) {
        fprintf(stderr, "drydock-codesign: %s: no 64-bit Mach-O\n", path);
        return VERIFY_UNREADABLE;
    }
    return bad ? VERIFY_INVALID : VERIFY_VALID;
}

int main(int argc, char **argv) {
    if (argc == 2 && !strcmp(argv[1], "--version")) { printf("drydock-codesign %s\n", DRYDOCK_CODESIGN_VERSION); return 0; }
    if (argc > 1 && !strcmp(argv[1], "verify")) return verify(argc - 1, argv + 1);
    return usage();
}
