/* A .dSYM: the bundle's one DWARF Mach-O (or that file named directly), each 64-bit slice's arch, LC_UUID and
 * inline map (dwarf-info.c), and the file's SHA-256. The Mach-O is read with image.h and fat.h, as the
 * artifact is. */
#include "dwarf-info.h"
#include "image.h"
#include "fat.h"
#include "arch_names.h"

#include <dirent.h>
#include <errno.h>
#include <mach-o/fat.h>
#include <mach-o/loader.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <CommonCrypto/CommonDigest.h>

/* The one regular file in BUNDLE/Contents/Resources/DWARF. */
static int bundle_file(const char *bundle, char *out, size_t outsz, char *why, size_t whysz) {
    char dir[4096];
    DIR *d;
    struct dirent *e;
    int found = 0;
    if ((size_t)snprintf(dir, sizeof dir, "%s/Contents/Resources/DWARF", bundle) >= sizeof dir) {
        snprintf(why, whysz, "%s: path too long", bundle);
        return -1;
    }
    if (!(d = opendir(dir))) { snprintf(why, whysz, "%s: %s", dir, strerror(errno)); return -1; }
    while ((e = readdir(d))) {
        struct stat st;
        char p[4096];
        if (e->d_name[0] == '.') continue;
        if ((size_t)snprintf(p, sizeof p, "%s/%s", dir, e->d_name) >= sizeof p || stat(p, &st) != 0 || !S_ISREG(st.st_mode)) continue;
        if (found++) break;
        snprintf(out, outsz, "%s", p);
    }
    closedir(d);
    if (found != 1) {
        snprintf(why, whysz, "%s holds %s DWARF file", dir, found ? "more than one" : "no");
        return -1;
    }
    return 0;
}

typedef struct { const uint8_t *uuid; } UuidCtx;
static int uuid_cb(const struct load_command *lc, void *ctx) {
    if (lc->cmd == LC_UUID && lc->cmdsize >= sizeof(struct uuid_command)) ((UuidCtx *)ctx)->uuid = ((const struct uuid_command *)lc)->uuid;
    return 0;
}

static int section(const mi_image *im, const char *name, ObjcBytes *b, const char *path, char *why, size_t whysz) {
    const struct section_64 *s = mi_find_section(im, "__DWARF", name);
    b->p = NULL; b->n = 0;
    if (!s) return 0;
    if (s->offset > im->size || s->size > im->size - s->offset) {
        snprintf(why, whysz, "%s: __DWARF,%s lies outside its slice", path, name);
        return -1;
    }
    b->p = im->buf + s->offset; b->n = (size_t)s->size;
    return 0;
}

static int read_slice(uint8_t *buf, size_t len, uint32_t cpu, uint32_t sub, const char *path, ObjcDsymSlice *out,
                      char *why, size_t whysz) {
    mi_image im;
    ObjcDwarfSections s;
    UuidCtx u = {0};
    char arch[32], sub_why[512];
    memset(out, 0, sizeof *out);
    ma_describe(cpu, sub, arch);
    if (mi_wrap(buf, len, &im) != 0 || im.hdr->filetype != MH_DSYM) {
        snprintf(why, whysz, "%s: its %s slice is not a dSYM's DWARF Mach-O", path, arch);
        return -1;
    }
    mi_each_lc(&im, uuid_cb, &u);
    if (!u.uuid) { snprintf(why, whysz, "%s: its %s slice has no LC_UUID", path, arch); return -1; }
    if (section(&im, "__debug_info", &s.info, path, why, whysz) || section(&im, "__debug_abbrev", &s.abbrev, path, why, whysz) ||
        section(&im, "__debug_str", &s.str, path, why, whysz) || section(&im, "__debug_str_offs", &s.str_offsets, path, why, whysz) ||
        section(&im, "__debug_addr", &s.addr, path, why, whysz) || section(&im, "__debug_ranges", &s.ranges, path, why, whysz) ||
        section(&im, "__debug_rnglists", &s.rnglists, path, why, whysz))
        return -1;
    if (objc_dwarf_inline_map(&s, &out->map, sub_why, sizeof sub_why)) {
        snprintf(why, whysz, "%s: its %s slice's DWARF: %s", path, arch, sub_why);
        return -1;
    }
    snprintf(out->arch, sizeof out->arch, "%s", arch);
    memcpy(out->uuid, u.uuid, 16);
    return 0;
}

static void sha256_hex(const uint8_t *buf, size_t size, char out[65]) {
    CC_SHA256_CTX c;
    unsigned char d[CC_SHA256_DIGEST_LENGTH];
    int i;
    CC_SHA256_Init(&c);
    while (size) {
        CC_LONG n = size > 0x40000000 ? 0x40000000 : (CC_LONG)size;
        CC_SHA256_Update(&c, buf, n);
        buf += n; size -= n;
    }
    CC_SHA256_Final(d, &c);
    for (i = 0; i < CC_SHA256_DIGEST_LENGTH; i++) snprintf(out + 2 * i, 3, "%02x", d[i]);
}

int objc_dsym_open(const char *path, ObjcDsym *d, char *why, size_t whysz) {
    char file[4096];
    struct stat st;
    FILE *f = NULL;
    uint8_t *buf = NULL;
    size_t size, i;
    uint32_t magic;
    memset(d, 0, sizeof *d);
    if (stat(path, &st) != 0) { snprintf(why, whysz, "%s: %s", path, strerror(errno)); return -1; }
    if (S_ISDIR(st.st_mode)) {
        if (bundle_file(path, file, sizeof file, why, whysz)) return -1;
    } else {
        snprintf(file, sizeof file, "%s", path);
    }
    errno = 0;
    if (!(f = fopen(file, "rb")) || fstat(fileno(f), &st) != 0 || !S_ISREG(st.st_mode)) {
        snprintf(why, whysz, "%s: %s", file, strerror(errno ? errno : EINVAL));
        goto fail;
    }
    if (st.st_size < 4 || (uint64_t)st.st_size > (uint64_t)SIZE_MAX / 2) { snprintf(why, whysz, "%s: implausible size", file); goto fail; }
    size = (size_t)st.st_size;
    if (!(buf = malloc(size))) { snprintf(why, whysz, "%s: out of memory", file); goto fail; }
    if (fread(buf, 1, size, f) != size) { snprintf(why, whysz, "%s: short read", file); goto fail; }
    fclose(f); f = NULL;
    sha256_hex(buf, size, d->sha256);
    memcpy(&magic, buf, 4);
    if (magic == FAT_MAGIC || magic == FAT_CIGAM) {
        uint32_t narch, k;
        int swapped;
        if (mfat_parse(buf, size, &narch, &swapped) != 0) { snprintf(why, whysz, "%s: fat header does not validate", file); goto fail; }
        if (!(d->slices = calloc(narch ? narch : 1, sizeof *d->slices))) { snprintf(why, whysz, "%s: out of memory", file); goto fail; }
        for (k = 0; k < narch; k++) {
            mfat_arch ar;
            uint32_t m;
            mfat_get(buf, swapped, k, &ar);
            if (ar.size < 4) { snprintf(why, whysz, "%s: fat slice %u is empty", file, k); goto fail; }
            memcpy(&m, buf + ar.offset, 4);
            if (m != MH_MAGIC_64) continue;
            if (read_slice(buf + ar.offset, ar.size, ar.cputype, ar.cpusubtype, file, &d->slices[d->nslices], why, whysz)) goto fail;
            d->nslices++;
        }
    } else if (magic == MH_MAGIC_64 && size >= 12) {
        uint32_t cpu, sub;
        memcpy(&cpu, buf + 4, 4); memcpy(&sub, buf + 8, 4);
        if (!(d->slices = calloc(1, sizeof *d->slices))) { snprintf(why, whysz, "%s: out of memory", file); goto fail; }
        if (read_slice(buf, size, cpu, sub, file, &d->slices[0], why, whysz)) goto fail;
        d->nslices = 1;
    }
    if (!d->nslices) { snprintf(why, whysz, "%s: not a 64-bit DWARF Mach-O, thin or fat", file); goto fail; }
    for (i = 1; i < d->nslices; i++) {
        size_t j;
        for (j = 0; j < i; j++)
            if (!strcmp(d->slices[i].arch, d->slices[j].arch)) { snprintf(why, whysz, "%s: two %s slices", file, d->slices[i].arch); goto fail; }
    }
    free(buf);
    return 0;
fail:
    if (f) fclose(f);
    free(buf);
    objc_dsym_free(d);
    return -1;
}

void objc_dsym_free(ObjcDsym *d) {
    size_t i;
    for (i = 0; i < d->nslices; i++) objc_inline_map_free(&d->slices[i].map);
    free(d->slices);
    memset(d, 0, sizeof *d);
}
