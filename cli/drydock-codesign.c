/*
 * drydock-codesign -- the code signatures of Mach-O files, on any host.
 *
 *   drydock-codesign sign --identifier ID [--info-plist FILE] [--requirement identifier | --requirements FILE]
 *                         [--digest sha1] [--room BYTES] INPUT OUTPUT
 *     Writes OUTPUT, INPUT with every x86_64 and arm64 slice signed ad hoc, and says on standard error what it signed
 *     and what it replaced. Exit 0 signed; 1 refused; 2 usage or an operational failure. Nothing is written unless it
 *     exits 0.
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
#include <mach-o/fat.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "arch_names.h"
#include "atomic_write.h"
#include "codesig.h"
#include "fat.h"
#include "image.h"
#include "mach_compat.h"
#include "rewrite.h"

#ifndef DRYDOCK_CODESIGN_VERSION
#define DRYDOCK_CODESIGN_VERSION "0"
#endif

enum { VERIFY_VALID, VERIFY_INVALID, USAGE, VERIFY_UNREADABLE };

static int usage(void) {
    fprintf(stderr, "usage: drydock-codesign sign --identifier ID [--info-plist FILE]\n"
                    "           [--requirement identifier | --requirements FILE] [--digest sha1]\n"
                    "           [--room BYTES] INPUT OUTPUT\n"
                    "       drydock-codesign verify FILE\n"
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

static const char *digests(const mcs_info *s) {
    return s->sha1 && s->sha256 ? "sha1+sha256" : s->sha1 ? "sha1" : "sha256";
}

/* Prints what the image's signature is and returns whether it is valid. */
static int report(const mi_image *im) {
    static const char *const states[] = { "not signed", "valid", "stale", "malformed" };
    mcs_info s;
    int unenforced;
    mcs_read(im, &s);
    if (s.identifier[0])
        printf("%s, identifier %s, %s, ", s.cms ? "certificate" : "ad hoc", s.identifier, digests(&s));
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

/* ---- sign ---- */

#define ROOM_MAX 1048576

typedef struct {
    const mcs_params *params;
    const char *input, *output;
    int signed_slices;
    char *said;         /* the report, held back until OUTPUT is written */
    size_t said_len;
    int no_memory;
} signing;

static void say(signing *s, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
static void say(signing *s, const char *fmt, ...) {
    va_list ap;
    int n;
    char *more;
    va_start(ap, fmt);
    n = vsnprintf(NULL, 0, fmt, ap);
    va_end(ap);
    if (n < 0 || !(more = realloc(s->said, s->said_len + (size_t)n + 1))) { s->no_memory = 1; return; }
    s->said = more;
    va_start(ap, fmt);
    vsnprintf(more + s->said_len, (size_t)n + 1, fmt, ap);
    va_end(ap);
    s->said_len += (size_t)n;
}

/* `text`, which can quote INPUT, with every byte but printable ASCII as \xNN. */
static const char *printable(const char *text, char *out, size_t cap) {
    size_t n = 0;
    for (; *text && n + 5 <= cap; text++) {
        uint8_t c = (uint8_t)*text;
        if (c >= 0x20 && c < 0x7f) out[n++] = (char)c;
        else n += (size_t)snprintf(out + n, cap - n, "\\x%02x", c);
    }
    out[n] = 0;
    return out;
}

static int not_signed(const signing *s, int rc, const char *slice, const char *why) {
    char text[1100];
    fprintf(stderr, "drydock-codesign: %s: %s%s%s%s; %s not written\n", s->input, slice ? "slice " : "", slice ? slice : "",
            slice ? ": " : "", printable(why, text, sizeof text), s->output);
    return rc;
}

/* The names codesign -d prints. */
static void say_flags(signing *s, uint32_t flags) {
    static const struct { uint32_t bit; const char *name; } names[] = {
        { 0x1, "host" }, { 0x100, "hard" }, { 0x200, "kill" }, { 0x400, "expires" }, { 0x800, "restrict" },
        { 0x1000, "enforcement" }, { 0x2000, "library-validation" }, { 0x10000, "runtime" }, { 0x20000, "linker-signed" } };
    const char *before = "; its flags (";
    size_t i;
    flags &= ~(uint32_t)0x2;    /* ad hoc: the new one is too */
    if (!flags) return;
    for (i = 0; i < sizeof names / sizeof *names; i++) {
        if (!(flags & names[i].bit)) continue;
        say(s, "%s%s", before, names[i].name);
        before = ", ";
        flags &= ~names[i].bit;
    }
    if (flags) say(s, "%s0x%x", before, flags);
    say(s, ") are not kept");
}

/* What the old signature bound that the new one does not, or binds to something else. */
static void say_unbound(signing *s, const mcs_info *old, const mcs_info *now) {
    static const uint8_t none[32];
    uint32_t lost = old->bound & ~now->bound;
    int i, compared = 0, differs = 0;
    if (memcmp(old->requirements, none, 32) && memcmp(old->requirements, now->requirements, 32))
        say(s, "; its requirements are not kept");
    for (i = 0; i < 2; i++) {
        if (!memcmp(old->info_plist[i], none, 32) || !memcmp(now->info_plist[i], none, 32)) continue;
        compared = 1;
        if (memcmp(old->info_plist[i], now->info_plist[i], 32)) differs = 1;
    }
    if (old->bound & 1u << 1 && (!compared || differs)) say(s, "; its Info.plist hash is not kept");
    if (lost & 1u << 3) say(s, "; its resource seal is not kept");
    for (i = 4; i < 32; i++)
        if (i != 5 && lost & 1u << i) say(s, "; its special slot 0x%x is not kept", (unsigned)i);
}

/* n with commas, as drydock-macho-rewrite's report writes a count. */
static const char *count(uint64_t n, char out[32]) {
    char digits[24];
    int len = snprintf(digits, sizeof digits, "%llu", (unsigned long long)n), i, at = 0;
    for (i = 0; i < len; i++) {
        if (i && (len - i) % 3 == 0) out[at++] = ',';
        out[at++] = digits[i];
    }
    out[at] = 0;
    return out;
}

/* An mfat_slice_fn, and a thin file's too, with `a` NULL. */
static int sign_slice(uint8_t **buf, size_t *size, const mfat_arch *a, uint32_t index, int *changed, void *ctx) {
    signing *s = ctx;
    char slice[32] = "", head[64] = "", why[256] = "", old_id[4 * MCS_ID_MAX + 8], number[32];
    const char *in = a ? slice : NULL;
    mcs_info old, now;
    mi_image im;
    uint64_t dropped = 0;
    int rc;
    (void)index;
    if (a) {
        ma_describe(a->cputype, a->cpusubtype, slice);
        snprintf(head, sizeof head, "slice %s", slice);
    }
#define HEAD (a ? head : s->output)
    if (*size >= 8 && !memcmp(*buf, "!<arch>\n", 8)) return not_signed(s, MR_REFUSED, in, "an archive is not signed");
    if (mi_wrap(*buf, *size, &im) != 0) {
        if (mi_malformed_64(*buf, *size)) return not_signed(s, MR_REFUSED, in, "malformed load commands");
        if (a && a->cputype == CPU_TYPE_ARM64_32)
            return not_signed(s, MR_REFUSED, in, "an arm64_32 image is not signed here; use codesign");
        if (!a || a->cputype == CPU_TYPE_X86_64 || a->cputype == CPU_TYPE_ARM64)
            return not_signed(s, MR_REFUSED, in, "not a 64-bit Mach-O");
        say(s, "%s: %s, passed through unchanged with any signature it has\n", HEAD, a->cputype & CPU_ARCH_ABI64 ? "not a 64-bit Mach-O" : "32-bit");
        return 0;
    }
    mcs_read(&im, &old);
    if ((rc = mcs_sign_image(buf, size, s->params, &dropped, why, sizeof why)) != 0) return not_signed(s, rc, in, why);
    if (mi_wrap(*buf, *size, &im) != 0) return not_signed(s, MR_FAIL, in, "internal error: the signed image does not wrap");
    mcs_read(&im, &now);
    if (now.state != MCS_VALID) return not_signed(s, MR_FAIL, in, "internal error: the new signature is not valid");

    say(s, "%s: signed ad hoc as %s: %s, %u bytes, %u reserved\n", HEAD, s->params->identifier,
        digests(&now), now.length, now.reserved);
    if (dropped) say(s, "%s: __LINKEDIT re-packed, %s unreferenced bytes dropped\n", HEAD, count(dropped, number));
    if (old.state != MCS_NONE) {
        if (old.state == MCS_MALFORMED) say(s, "%s: replaced a malformed signature", HEAD);
        else say(s, "%s: replaced the signature of %s", HEAD, printable(old.identifier, old_id, sizeof old_id));
        if (old.cms) say(s, "; its certificate is not kept");
        if (old.entitlements) say(s, "; its entitlements are not kept");
        say_unbound(s, &old, &now);
        say_flags(s, old.flags);
        say(s, "\n");
    }
#undef HEAD
    s->signed_slices++;
    *changed = 1;
    return 0;
}

static int by_offset(const void *a, const void *b) {
    uint64_t x = ((const mfat_arch64 *)a)->offset, y = ((const mfat_arch64 *)b)->offset;
    return x < y ? -1 : x > y;
}

/* 0, or why the fat file cannot be laid out again without losing a byte that lies in no slice. */
static int check_gaps(const signing *s, const uint8_t *buf, size_t size) {
    char why[80];
    mfat_arch64 *slices;
    uint32_t n, i;
    size_t at;
    int rc = mfat_parse_any(buf, size, &slices, &n);
    if (rc != 0) return rc;
    if (n) qsort(slices, n, sizeof *slices, by_offset);
    at = sizeof(struct fat_header) + n * sizeof(struct fat_arch);
    for (i = 0; i <= n; i++) {
        size_t end = i < n ? (size_t)slices[i].offset : size;
        while (at < end && !buf[at]) at++;
        if (at < end) break;
        if (i < n && end + (size_t)slices[i].size > at) at = end + (size_t)slices[i].size;
    }
    free(slices);
    if (i > n) return 0;
    snprintf(why, sizeof why, "the byte at offset %llu is not zero and in no slice", (unsigned long long)at);
    return not_signed(s, MR_REFUSED, NULL, why);
}

static int sign_file(signing *s) {
    uint8_t *buf;
    size_t size;
    uint32_t magic = 0, slices;
    int swapped, modified, rc = 0;

    if (!(buf = read_file(s->input, &size))) return MR_FAIL;
    if (size >= 4) memcpy(&magic, buf, 4);
    if (magic == FAT_MAGIC_64 || magic == FAT_CIGAM_64) {
        rc = not_signed(s, MR_REFUSED, NULL, "a 64-bit fat container (fat_arch_64) is not read");
    } else if (magic == FAT_MAGIC || magic == FAT_CIGAM) {
        rc = check_gaps(s, buf, size);
        if (rc == 0) rc = mfat_parse(buf, size, &slices, &swapped);
        if (rc == 0) rc = mfat_rewrite(&buf, &size, slices, swapped, sign_slice, NULL, s, &modified);
        if (rc == MFAT_IO_ERROR) rc = not_signed(s, MR_FAIL, NULL, "out of memory");
        else if (rc == MFAT_MALFORMED) rc = not_signed(s, MR_REFUSED, NULL, "a malformed fat file, or one whose slices cannot be laid out again");
        else if (rc == 0 && size > UINT32_MAX) rc = not_signed(s, MR_REFUSED, NULL, "the signed fat file would pass 4 GiB, and its table's offsets are 32 bits");
        else if (rc == 0 && !s->signed_slices) rc = not_signed(s, MR_REFUSED, NULL, "no 64-bit slice to sign");
    } else {
        rc = sign_slice(&buf, &size, NULL, 0, &modified, s);
    }
    if (rc == 0 && s->no_memory) rc = not_signed(s, MR_FAIL, NULL, "out of memory");
    if (rc == 0 && wa_write_new(s->input, s->output, buf, size) != 0) rc = not_signed(s, MR_FAIL, NULL, "the write failed");
    if (rc == 0) fwrite(s->said, 1, s->said_len, stderr);
    free(buf);
    free(s->said);
    return rc;
}

/* A decimal number up to ROOM_MAX, or -1. */
static long room(const char *text) {
    long n = 0;
    if (!*text) return -1;
    for (; *text; text++) {
        if (*text < '0' || *text > '9') return -1;
        n = 10 * n + (*text - '0');
        if (n > ROOM_MAX) return -1;
    }
    return n;
}

static int bad_usage(const char *what, const char *which) {
    fprintf(stderr, "drydock-codesign: %s%s\n", what, which);
    return usage();
}

/* A file an option names, which must hold something. */
static uint8_t *read_option(const char *path, size_t *size) {
    uint8_t *b = read_file(path, size);
    if (b && !*size) {
        fprintf(stderr, "drydock-codesign: %s: empty\n", path);
        free(b);
        b = NULL;
    }
    return b;
}

static int sign(int argc, char **argv) {
    enum { IDENTIFIER, INFO_PLIST, REQUIREMENT, REQUIREMENTS, DIGEST, ROOM, OPTIONS };
    static const char *const names[OPTIONS] = {
        "--identifier", "--info-plist", "--requirement", "--requirements", "--digest", "--room" };
    const char *given[OPTIONS] = { NULL };
    uint8_t *plist = NULL, *requirements = NULL, own[40 + MCS_ID_MAX + 3];
    mcs_params p;
    signing s;
    int i, k, rc;

    memset(&p, 0, sizeof p);
    memset(&s, 0, sizeof s);
    for (i = 1; i < argc && argv[i][0] == '-'; i += 2) {
        if (!strcmp(argv[i], "--")) { i++; break; }
        for (k = 0; k < OPTIONS && strcmp(argv[i], names[k]); k++) {}
        if (k == OPTIONS) return bad_usage("unknown option ", argv[i]);
        if (given[k]) return bad_usage("given twice: ", argv[i]);
        if (i + 1 == argc) return bad_usage("no value for ", argv[i]);
        given[k] = argv[i + 1];
    }
    if (argc - i != 2) return bad_usage("sign takes one INPUT and one OUTPUT", "");
    s.input = argv[i];
    s.output = argv[i + 1];
    if (!given[IDENTIFIER]) return bad_usage("sign needs --identifier", "");
    if (!mcs_identifier_ok(given[IDENTIFIER]))
        return bad_usage("an identifier is 1 to 255 bytes, none of them a control byte", "");
    if (given[REQUIREMENT] && given[REQUIREMENTS]) return bad_usage("--requirement and --requirements exclude each other", "");
    if (given[REQUIREMENT] && strcmp(given[REQUIREMENT], "identifier")) return bad_usage("--requirement takes only: identifier", "");
    if (given[DIGEST] && strcmp(given[DIGEST], "sha1")) return bad_usage("--digest takes only: sha1", "");
    if (given[ROOM] && room(given[ROOM]) < 0) return bad_usage("--room is a decimal number of bytes up to 1048576", "");
    if (wa_is_input(s.input, s.output) || (given[INFO_PLIST] && wa_is_input(given[INFO_PLIST], s.output)) ||
        (given[REQUIREMENTS] && wa_is_input(given[REQUIREMENTS], s.output)))
        return bad_usage("OUTPUT names a file that is read: ", s.output);

    p.identifier = given[IDENTIFIER];
    p.sha1_only = given[DIGEST] != NULL;
    p.room = given[ROOM] ? (size_t)room(given[ROOM]) : 0;
    s.params = &p;
    if (given[REQUIREMENT]) {
        p.requirements = own;
        p.requirements_len = mcs_requirement_identifier(p.identifier, own, sizeof own);
    }
    rc = MR_REFUSED;
    if (given[INFO_PLIST] && !(p.info_plist = plist = read_option(given[INFO_PLIST], &p.info_plist_len))) goto out;
    if (given[REQUIREMENTS]) {
        if (!(p.requirements = requirements = read_option(given[REQUIREMENTS], &p.requirements_len))) goto out;
        if (!mcs_requirements_ok(requirements, p.requirements_len)) {
            fprintf(stderr, "drydock-codesign: %s: not one whole 0xfade0c01 blob\n", given[REQUIREMENTS]);
            goto out;
        }
    }
    rc = sign_file(&s);
out:
    free(plist);
    free(requirements);
    return rc;
}

int main(int argc, char **argv) {
    if (argc == 2 && !strcmp(argv[1], "--version")) { printf("drydock-codesign %s\n", DRYDOCK_CODESIGN_VERSION); return 0; }
    if (argc > 1 && !strcmp(argv[1], "verify")) return verify(argc - 1, argv + 1);
    if (argc > 1 && !strcmp(argv[1], "sign")) return sign(argc - 1, argv + 1);
    return usage();
}
