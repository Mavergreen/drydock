/* codesig.c -- an ad hoc code signature, made and put into an image, and the check of any; see codesig.h. Every
 * multi-byte field of a signature is big-endian. */
#include "codesig.h"
#include "grow.h"
#include "linkedit_order.h"
#include "mach_compat.h"
#include "rewrite.h"
#include "uuid.h"
#include <CommonCrypto/CommonDigest.h>
#include <mach-o/loader.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define PAGE_LOG2 12
#define PAGE_BYTES       ((uint64_t)1 << PAGE_LOG2)
#define SPECIAL_SLOTS    2          /* -2 the requirements, -1 Info.plist */
#define WRAPPER_BYTES    8

#define FLAG_ADHOC       0x2u
#define EXEC_MAIN_BINARY 0x1u

#define MAGIC_SUPERBLOB    0xfade0cc0u
#define MAGIC_DIRECTORY    0xfade0c02u
#define MAGIC_REQUIREMENTS 0xfade0c01u
#define MAGIC_REQUIREMENT  0xfade0c00u
#define MAGIC_WRAPPER      0xfade0b01u

#define SLOT_DIRECTORY    0
#define SLOT_INFO_PLIST   1
#define SLOT_REQUIREMENTS 2
#define SLOT_RESOURCES    3
#define SLOT_ENTITLEMENTS 5
#define SLOT_ALTERNATE    0x1000
#define SLOT_WRAPPER      0x10000

typedef struct {
    uint8_t size, type;
    void  (*hash)(const uint8_t *data, size_t len, uint8_t *md);
} digest;

static void sha1(const uint8_t *data, size_t len, uint8_t *md) { CC_SHA1(data, (CC_LONG)len, md); }
static void sha256(const uint8_t *data, size_t len, uint8_t *md) { CC_SHA256(data, (CC_LONG)len, md); }

static const digest SHA1_DIGEST = { 20, 1, sha1 };
static const digest SHA256_DIGEST = { 32, 2, sha256 };

static const uint8_t NO_REQUIREMENTS[12] = { 0xfa, 0xde, 0x0c, 0x01, 0, 0, 0, 12, 0, 0, 0, 0 };

static void put32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v >> 24); p[1] = (uint8_t)(v >> 16); p[2] = (uint8_t)(v >> 8); p[3] = (uint8_t)v;
}

static void put64(uint8_t *p, uint64_t v) { put32(p, (uint32_t)(v >> 32)); put32(p + 4, (uint32_t)v); }

/* The bytes of a CodeDirectory before its identifier, magic and length included. */
static uint32_t fixed_header(uint32_t version) {
    return version >= 0x20600 ? 108 : version >= 0x20500 ? 96 : version >= 0x20400 ? 88 : version >= 0x20300 ? 64 :
           version >= 0x20200 ? 52 : version >= 0x20100 ? 48 : 44;
}

static uint32_t directory_version(const mcs_params *p) { return p->arm64 ? 0x20400 : 0x20100; }

/* Slot 0's: 10.9 enforces only SHA-1, and runs no arm64. */
static const digest *first_digest(const mcs_params *p) { return p->arm64 ? &SHA256_DIGEST : &SHA1_DIGEST; }

static int has_alternate(const mcs_params *p) { return !p->arm64 && !p->sha1_only; }

static size_t page_count(uint64_t limit) { return (size_t)(limit / PAGE_BYTES + (limit % PAGE_BYTES != 0)); }

static size_t directory_size(uint64_t limit, const mcs_params *p, const digest *d) {
    return fixed_header(directory_version(p)) + strlen(p->identifier) + 1 + d->size * (SPECIAL_SLOTS + page_count(limit));
}

static size_t requirements_size(const mcs_params *p) {
    return p->requirements ? p->requirements_len : sizeof NO_REQUIREMENTS;
}

static uint32_t part_count(const mcs_params *p) { return has_alternate(p) ? 4 : 3; }

static size_t superblob_size(uint64_t limit, const mcs_params *p) {
    size_t n = 12 + 8 * part_count(p) + directory_size(limit, p, first_digest(p)) + requirements_size(p) + WRAPPER_BYTES;
    if (has_alternate(p)) n += directory_size(limit, p, &SHA256_DIGEST);
    return n;
}

size_t mcs_reserved(uint64_t limit, const mcs_params *p) {
    return (superblob_size(limit, p) + p->room + 15) & ~(size_t)15;
}

/* Into zeroed bytes. */
static void put_directory(uint8_t *out, const uint8_t *code, uint64_t limit, const mcs_params *p, const digest *d) {
    size_t name = strlen(p->identifier) + 1, pages = page_count(limit), i;
    uint32_t head = fixed_header(directory_version(p));
    size_t hashes = head + name + SPECIAL_SLOTS * d->size;    /* code slot 0; special slots lie below */
    put32(out, MAGIC_DIRECTORY);
    put32(out + 4, (uint32_t)directory_size(limit, p, d));
    put32(out + 8, directory_version(p));
    put32(out + 12, FLAG_ADHOC);
    put32(out + 16, (uint32_t)hashes);
    put32(out + 20, head);                                              /* identOffset */
    put32(out + 24, SPECIAL_SLOTS);
    put32(out + 28, (uint32_t)pages);
    put32(out + 32, (uint32_t)limit);
    out[36] = d->size;
    out[37] = d->type;
    out[39] = PAGE_LOG2;
    if (p->arm64) {
        put64(out + 64, p->exec_base);
        put64(out + 72, p->exec_limit);
        put64(out + 80, p->exec_flags);
    }
    memcpy(out + head, p->identifier, name);
    d->hash(p->requirements ? p->requirements : NO_REQUIREMENTS, requirements_size(p), out + hashes - 2 * d->size);
    if (p->info_plist) d->hash(p->info_plist, p->info_plist_len, out + hashes - d->size);
    for (i = 0; i < pages; i++) {
        uint64_t at = i * PAGE_BYTES, left = limit - at;
        d->hash(code + at, (size_t)(left < PAGE_BYTES ? left : PAGE_BYTES), out + hashes + i * d->size);
    }
}

int mcs_build(const uint8_t *code, uint64_t limit, const mcs_params *p, uint8_t *out) {
    uint32_t count = part_count(p), i = 0;
    size_t at = 12 + 8 * count;

    memset(out, 0, mcs_reserved(limit, p));
    put32(out, MAGIC_SUPERBLOB);
    put32(out + 4, (uint32_t)superblob_size(limit, p));
    put32(out + 8, count);

#define PART(slot, size) (put32(out + 12 + 8 * i, (slot)), put32(out + 16 + 8 * i, (uint32_t)at), i++, at += (size))
    put_directory(out + at, code, limit, p, first_digest(p));
    PART(SLOT_DIRECTORY, directory_size(limit, p, first_digest(p)));
    memcpy(out + at, p->requirements ? p->requirements : NO_REQUIREMENTS, requirements_size(p));
    PART(SLOT_REQUIREMENTS, requirements_size(p));
    if (has_alternate(p)) {
        put_directory(out + at, code, limit, p, &SHA256_DIGEST);
        PART(SLOT_ALTERNATE, directory_size(limit, p, &SHA256_DIGEST));
    }
    put32(out + at, MAGIC_WRAPPER);
    put32(out + at + 4, WRAPPER_BYTES);
    PART(SLOT_WRAPPER, WRAPPER_BYTES);
#undef PART
    return 0;
}

size_t mcs_requirement_identifier(const char *identifier, uint8_t *out, size_t cap) {
    size_t len = strlen(identifier);
    size_t one = 20 + ((len + 3) & ~(size_t)3), all = 20 + one;
    if (cap < all) return 0;
    memset(out, 0, all);
    put32(out, MAGIC_REQUIREMENTS);
    put32(out + 4, (uint32_t)all);
    put32(out + 8, 1);              /* one requirement: */
    put32(out + 12, 3);             /* the designated one, */
    put32(out + 16, 20);            /* at this offset */
    put32(out + 20, MAGIC_REQUIREMENT);
    put32(out + 24, (uint32_t)one);
    put32(out + 28, 1);             /* an expression: */
    put32(out + 32, 2);             /* identifier */
    put32(out + 36, (uint32_t)len);
    memcpy(out + 40, identifier, len);
    return all;
}

/* ---- reading: every byte below may be hostile ---- */

#define DIRECTORIES  6          /* slot 0 and the alternates, 0x1000 to 0x1004 */
#define SPECIALS_MAX 31
#define DIGEST_MAX   32

typedef struct { const uint8_t *p; uint32_t len; } blob;

typedef struct {
    const digest  *digest;
    const uint8_t *hashes;      /* code slot 0; special slot n is n hashes below it */
    uint32_t       specials, pages;
    uint64_t       page;
    const char    *identifier;
} directory;

static uint32_t get32(const uint8_t *p) {
    return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
}

/* Keeps the first reason of the worst state. */
static void judge(mcs_info *o, int state, const char *fmt, ...) {
    va_list ap;
    if (o->state >= state) return;
    o->state = state;
    va_start(ap, fmt);
    vsnprintf(o->why, sizeof o->why, fmt, ap);
    va_end(ap);
}

/* The blob at `off` of `box`, whole and at least `least` bytes (8 or more) long. */
static int blob_at(blob box, uint32_t off, uint32_t least, blob *out) {
    uint32_t len;
    if (off > box.len || box.len - off < least) return -1;
    len = get32(box.p + off + 4);
    if (len < least || len > box.len - off) return -1;
    out->p = box.p + off;
    out->len = len;
    return 0;
}

static uint64_t get64(const uint8_t *p) { return (uint64_t)get32(p) << 32 | get32(p + 4); }

/* Whether an arm64 image's CodeDirectory at `p`, of version 0x20400 or later, says of __TEXT and the file type what
 * they are. One that says nothing does. */
static int describes_text(const uint8_t *p, const mi_image *im) {
    const struct segment_command_64 *text = mi_find_segment(im, "__TEXT");
    uint64_t base = get64(p + 64), length = get64(p + 72), flags = get64(p + 80);
    if (!base && !length && !flags) return 1;
    return text && base == text->fileoff && length == text->filesize &&
           !!(flags & EXEC_MAIN_BINARY) == (im->hdr->filetype == MH_EXECUTE);
}

/* The directory `b`, bounds-checked, into *d. Returns 0, or -1 with the reason in *o. */
static int read_directory(blob b, const mi_image *im, uint32_t limit, directory *d, mcs_info *o) {
    const uint8_t *p = b.p;
    uint32_t version = get32(p + 8), hashes = get32(p + 16), identifier = get32(p + 20), covered = get32(p + 32), head, i;
    uint64_t want;
#define BAD(...) do { judge(o, MCS_MALFORMED, __VA_ARGS__); return -1; } while (0)
    if (version < 0x20001 || version > 0x2f000) BAD("unsupported version 0x%x", version);
    if (p[37] == SHA1_DIGEST.type) d->digest = &SHA1_DIGEST;
    else if (p[37] == SHA256_DIGEST.type) d->digest = &SHA256_DIGEST;
    else BAD("unsupported hash type %d", p[37]);
    if (p[36] != d->digest->size) BAD("hash size %d for hash type %d", p[36], p[37]);
    if (d->digest == &SHA1_DIGEST) o->sha1 = 1; else o->sha256 = 1;

    head = fixed_header(version);
    if (identifier < head || identifier >= b.len) BAD("the identifier lies in the fixed header or past the CodeDirectory");
    d->identifier = (const char *)p + identifier;
    for (i = 0; identifier + i < b.len && p[identifier + i]; i++) {
        if (i == MCS_ID_MAX) BAD("unsupported identifier over %d bytes", MCS_ID_MAX);
        if (p[identifier + i] < 0x20 || p[identifier + i] == 0x7f) BAD("a control byte in the identifier");
    }
    if (identifier + i == b.len) BAD("the identifier does not end");
    if (!i) BAD("an empty identifier");

    if (version >= 0x20100 && get32(p + 44)) BAD("unsupported scatter vector");
    d->specials = get32(p + 24);
    d->pages = get32(p + 28);
    if (d->specials > SPECIALS_MAX) BAD("unsupported count of %u special slots", d->specials);
    if (hashes < head || hashes - head < d->specials * d->digest->size) BAD("the special slots lie in the fixed header");
    if (hashes > b.len || d->pages > (b.len - hashes) / d->digest->size) BAD("the page hashes end past the CodeDirectory");
    d->hashes = p + hashes;

    if (p[39] > 31) BAD("a page size of 2^%d", p[39]);
    d->page = p[39] ? (uint64_t)1 << p[39] : covered ? covered : 1;
    want = covered / d->page + (covered % d->page != 0);
    if (d->pages != want) BAD("%u page hashes for %u bytes in pages of %llu", d->pages, covered, (unsigned long long)d->page);
    if (version >= 0x20300 && (get32(p + 56) || (get32(p + 60) && get32(p + 60) != covered)))
        BAD("two lengths of code");
    if (version >= 0x20400 && im->hdr->cputype == CPU_TYPE_ARM64 && !describes_text(p, im))
        BAD("its executable segment is not __TEXT, or not of this file type");
#undef BAD
    if (covered != limit) {
        judge(o, MCS_STALE, "it covers %u of %u bytes", covered, limit);
        d->pages = 0;
    }
    return 0;
}

static int all_zero(const uint8_t *p, size_t n) {
    while (n--) if (*p++) return 0;
    return 1;
}

static void check_directory(const directory *d, const uint8_t *code, uint32_t limit, const blob *specials, mcs_info *o) {
    size_t size = d->digest->size;
    uint8_t md[DIGEST_MAX];
    uint32_t i;
    for (i = 1; i <= SPECIALS_MAX; i++) {
        const uint8_t *slot = i <= d->specials ? d->hashes - i * size : NULL;
        int hashed = slot && !all_zero(slot, size);
        if (hashed) o->bound |= (uint32_t)1 << i;
        if (hashed && i == SLOT_INFO_PLIST) memcpy(o->info_plist[d->digest->type - 1], slot, size);
        if (specials[i].p && !hashed) { judge(o, MCS_MALFORMED, "slot 0x%x has a blob and no hash", i); continue; }
        /* These two are of files outside the Mach-O. */
        if (!specials[i].p && hashed && i != SLOT_INFO_PLIST && i != SLOT_RESOURCES)
            judge(o, MCS_MALFORMED, "slot 0x%x has a hash and no blob", i);
        if (!specials[i].p) continue;
        d->digest->hash(specials[i].p, specials[i].len, md);
        if (memcmp(md, slot, size) == 0) continue;
        if (i == SLOT_REQUIREMENTS) judge(o, MCS_STALE, "requirements");
        else if (i == SLOT_ENTITLEMENTS) judge(o, MCS_STALE, "entitlements");
        else judge(o, MCS_STALE, "slot 0x%x", i);
    }
    for (i = 0; i < d->pages; i++) {
        uint64_t at = i * d->page, left = limit - at;
        d->digest->hash(code + at, (size_t)(left < d->page ? left : d->page), md);
        if (memcmp(md, d->hashes + i * size, size) != 0) { judge(o, MCS_STALE, "page %u", i); return; }
    }
}

/* The superblob `box` signs the `limit` bytes of code before it. A slot is taken once, which bounds the
 * work: for each of DIRECTORIES directories, the code once, and SPECIALS_MAX blobs, which may overlap. */
static void read_superblob(blob box, const mi_image *im, uint32_t limit, mcs_info *o) {
    blob all, b, dirs[DIRECTORIES], specials[SPECIALS_MAX + 1];
    directory d[DIRECTORIES];
    int have[DIRECTORIES] = { 0 }, wrapper = 0;
    uint32_t count, i;
#define BAD(...) do { judge(o, MCS_MALFORMED, __VA_ARGS__); return; } while (0)
    memset(dirs, 0, sizeof dirs);
    memset(specials, 0, sizeof specials);
    if (blob_at(box, 0, 12, &all) || get32(all.p) != MAGIC_SUPERBLOB) BAD("no superblob");
    o->length = all.len;
    count = get32(all.p + 8);
    if (count > (all.len - 12) / 8) BAD("the index ends past the superblob");
    for (i = 0; i < count; i++) {
        uint32_t slot = get32(all.p + 12 + 8 * i), off = get32(all.p + 16 + 8 * i);
        blob *into = NULL;
        if (off < 12 + 8 * count || blob_at(all, off, WRAPPER_BYTES, &b))
            BAD("the blob of slot 0x%x lies outside the superblob", slot);
        if (slot == SLOT_DIRECTORY) into = &dirs[0];
        else if (slot >= SLOT_ALTERNATE && slot < SLOT_ALTERNATE + DIRECTORIES - 1) into = &dirs[1 + slot - SLOT_ALTERNATE];
        else if (slot <= SPECIALS_MAX) into = &specials[slot];
        else if (slot == SLOT_WRAPPER) {
            if (wrapper++) BAD("slot 0x%x twice", slot);
            if (get32(b.p) != MAGIC_WRAPPER) BAD("no CMS wrapper in slot 0x%x", slot);
            o->cms = b.len > WRAPPER_BYTES;
        }
        if (!into) continue;
        if (into->p) BAD("slot 0x%x twice", slot);
        *into = b;
    }
    if (!dirs[0].p) BAD("no CodeDirectory in slot 0");
    for (i = 0; i < DIRECTORIES; i++) {
        if (!dirs[i].p) continue;
        if (dirs[i].len < 44 || get32(dirs[i].p) != MAGIC_DIRECTORY) {
            judge(o, MCS_MALFORMED, "a slot for a CodeDirectory holds none");
            continue;
        }
        have[i] = read_directory(dirs[i], im, limit, &d[i], o) == 0;
        if (i || !have[0]) continue;
        o->slot0 = d[0].digest->type;
        o->flags = get32(dirs[0].p + 12);
        o->entitlements = specials[SLOT_ENTITLEMENTS].p != NULL;
        b = specials[SLOT_REQUIREMENTS];
        if (b.p && (b.len != sizeof NO_REQUIREMENTS || memcmp(b.p, NO_REQUIREMENTS, sizeof NO_REQUIREMENTS)))
            CC_SHA256(b.p, (CC_LONG)b.len, o->requirements);
        strcpy(o->identifier, d[0].identifier);
        if (!o->cms && !(o->flags & FLAG_ADHOC)) judge(o, MCS_MALFORMED, "neither ad hoc nor signed with a certificate");
    }
    for (i = 1; i < DIRECTORIES; i++)
        if (have[0] && have[i] && strcmp(d[0].identifier, d[i].identifier))
            judge(o, MCS_MALFORMED, "the CodeDirectories' identifiers differ");
    for (i = 0; i < DIRECTORIES; i++)
        if (have[i]) check_directory(&d[i], im->buf, limit, specials, o);
#undef BAD
}

typedef struct { uint32_t off, len; int n; } place;

static int find_signature(const struct load_command *lc, void *ctx) {
    place *at = ctx;
    if (lc->cmd == LC_CODE_SIGNATURE) {
        struct linkedit_data_command c;
        memcpy(&c, lc, sizeof c);
        at->off = c.dataoff;
        at->len = c.datasize;
        at->n++;
    }
    return 0;
}

void mcs_read(const mi_image *im, mcs_info *out) {
    place at = { 0, 0, 0 };
    blob box;
    memset(out, 0, sizeof *out);
    mi_each_lc(im, find_signature, &at);
    if (!at.n) return;
    if (at.n > 1) { judge(out, MCS_MALFORMED, "two LC_CODE_SIGNATURE load commands"); return; }
    if (at.off > im->size || at.len > im->size - at.off) {
        judge(out, MCS_MALFORMED, "the signature ends past the end of the file");
        return;
    }
    if (at.off < sizeof *im->hdr + im->hdr->sizeofcmds) {
        judge(out, MCS_MALFORMED, "the signature lies in the load commands");
        return;
    }
    if (at.off + (uint64_t)at.len != im->size)
        judge(out, MCS_STALE, "%llu bytes follow it", (unsigned long long)(im->size - at.off - at.len));
    box.p = im->buf + at.off;
    box.len = out->reserved = at.len;
    read_superblob(box, im, at.off, out);
    if (!out->state) out->state = MCS_VALID;
}

/* ---- signing ---- */

static int stop(int rc, char *why, size_t whysz, const char *fmt, ...) __attribute__((format(printf, 4, 5)));
static int stop(int rc, char *why, size_t whysz, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(why, whysz, fmt, ap);
    va_end(ap);
    return rc;
}
#define REFUSE(...) return stop(MR_REFUSED, why, whysz, __VA_ARGS__)
#define PAST_4GIB "the signed image would pass 4 GiB, and a signature's lengths are 32 bits"

int mcs_identifier_ok(const char *identifier) {
    size_t i;
    for (i = 0; identifier[i]; i++)
        if (i == MCS_ID_MAX || (uint8_t)identifier[i] < 0x20 || identifier[i] == 0x7f) return 0;
    return i > 0;
}

int mcs_requirements_ok(const uint8_t *blob, size_t len) {
    return len >= sizeof NO_REQUIREMENTS && get32(blob) == MAGIC_REQUIREMENTS && get32(blob + 4) == len;
}

static int check_params(const mcs_params *p, char *why, size_t whysz) {
    if (!p->identifier || !mcs_identifier_ok(p->identifier))
        REFUSE("the identifier is empty, over %d bytes or holds a control byte", MCS_ID_MAX);
    if (p->info_plist && (!p->info_plist_len || p->info_plist_len > UINT32_MAX)) REFUSE("Info.plist is empty or past 4 GiB");
    if (p->requirements && !mcs_requirements_ok(p->requirements, p->requirements_len))
        REFUSE("the requirements are not one whole 0xfade0c01 blob");
    if (p->room > UINT32_MAX) REFUSE(PAST_4GIB);
    return 0;
}

typedef struct { uint32_t cmd; struct load_command *lc; } wanted;

static int find_first(const struct load_command *lc, void *ctx) {
    wanted *w = ctx;
    if (lc->cmd != w->cmd) return 0;
    w->lc = (struct load_command *)lc;
    return 1;
}

/* The image's first `cmd`, or NULL. */
static void *command(uint8_t *buf, size_t size, uint32_t cmd) {
    wanted w = { cmd, NULL };
    mi_image im;
    if (mi_wrap(buf, size, &im) == 0) mi_each_lc(&im, find_first, &w);
    return w.lc;
}

static int add_size(const struct load_command *lc, void *ctx) {
    *(uint64_t *)ctx += lc->cmdsize;
    return 0;
}

int mcs_ensure_command(uint8_t **pbuf, size_t *psize, char *why, size_t whysz) {
    struct linkedit_data_command add = { LC_CODE_SIGNATURE, sizeof add, 0, 0 };
    struct mach_header_64 *h;
    uint64_t sum = 0;
    mi_image im;
    if (mi_wrap(*pbuf, *psize, &im) != 0) REFUSE("not a readable 64-bit Mach-O");
    mi_each_lc(&im, add_size, &sum);
    if (sum != im.hdr->sizeofcmds)      /* a command added after them would not be the next one counted */
        REFUSE("the load commands do not add up: %u of them take %llu bytes, not %u", im.hdr->ncmds,
               (unsigned long long)sum, im.hdr->sizeofcmds);
    if (command(*pbuf, *psize, LC_CODE_SIGNATURE)) return 0;
    if (im.hdr->sizeofcmds > INT32_MAX ||       /* the sum below would wrap */
        mg_ensure_pad(pbuf, psize, (uint32_t)(sizeof *h + im.hdr->sizeofcmds + sizeof add), "LC_CODE_SIGNATURE") != 0)
        REFUSE("no room for the load command");
    h = (struct mach_header_64 *)(void *)*pbuf;     /* a raise can also have dropped a command */
    memcpy(*pbuf + sizeof *h + h->sizeofcmds, &add, sizeof add);
    h->ncmds++;
    h->sizeofcmds += sizeof add;
    return 0;
}

typedef struct { const struct segment_command_64 *link; uint64_t vmsize; char hit[17]; } reach;

/* Whether another segment lies in the `vmsize` bytes from __LINKEDIT's address. */
static int find_overlap(const struct load_command *lc, void *ctx) {
    const struct segment_command_64 *g = (const struct segment_command_64 *)lc;
    reach *r = ctx;
    if (lc->cmd != LC_SEGMENT_64 || g == r->link || !g->vmsize) return 0;
    if (g->vmaddr >= r->link->vmaddr ? g->vmaddr - r->link->vmaddr >= r->vmsize : r->link->vmaddr - g->vmaddr >= g->vmsize)
        return 0;
    memcpy(r->hit, g->segname, 16);
    return 1;
}

int mcs_sign(uint8_t **pbuf, size_t *psize, const mcs_params *p, char *why, size_t whysz) {
    struct linkedit_data_command *sig;
    struct segment_command_64 *link;
    const struct section_64 *plist;
    const struct segment_command_64 *text;
    mcs_params bound = *p;
    uint64_t end, page;
    uint32_t limit, at = 0;
    reach r;
    mi_image im;
    uint8_t *grown;

    if (check_params(p, why, whysz) != 0) return MR_REFUSED;
    if (mi_wrap(*pbuf, *psize, &im) != 0) REFUSE("not a readable 64-bit Mach-O");
    sig = command(*pbuf, *psize, LC_CODE_SIGNATURE);
    link = (struct segment_command_64 *)mi_find_segment(&im, "__LINKEDIT");
    if (!sig || !link) REFUSE("the image has no %s", sig ? "__LINKEDIT" : "LC_CODE_SIGNATURE");
    if (link->fileoff > *psize || link->filesize != *psize - link->fileoff) REFUSE("__LINKEDIT does not end the file");
    limit = sig->dataoff;
    if (limit % 16 || limit < link->fileoff || limit > *psize || sig->datasize != *psize - limit ||
        limit < sizeof *im.hdr + im.hdr->sizeofcmds)
        REFUSE("the signature is not the last piece of __LINKEDIT, at a multiple of 16");
    bound.arm64 = im.hdr->cputype == CPU_TYPE_ARM64;
    if (bound.arm64) {
        if (p->sha1_only) REFUSE("SHA-1 alone (--digest sha1) is not for an arm64 image, which is signed with SHA-256");
        if (!(text = mi_find_segment(&im, "__TEXT"))) REFUSE("the image has no __TEXT");
        if (text->fileoff > limit || text->filesize > limit - text->fileoff) REFUSE("__TEXT lies outside the signed bytes");
        bound.exec_base = text->fileoff;
        bound.exec_limit = text->filesize;
        bound.exec_flags = im.hdr->filetype == MH_EXECUTE ? EXEC_MAIN_BINARY : 0;
    }
    page = bound.arm64 ? 0x4000 : 0x1000;
    end = limit + (uint64_t)mcs_reserved(limit, &bound);
    if (end > UINT32_MAX) REFUSE(PAST_4GIB);

    r.link = link;
    r.vmsize = (end - link->fileoff + page - 1) & ~(page - 1);
    memset(r.hit, 0, sizeof r.hit);
    if (!mi_each_lc(&im, find_overlap, &r)) REFUSE("__LINKEDIT would overlap %s in memory", r.hit);
    if (!p->info_plist && (plist = mi_find_section(&im, "__TEXT", "__info_plist")) && plist->size) {
        if (plist->offset > limit || plist->size > limit - plist->offset) REFUSE("__TEXT,__info_plist lies outside the signed bytes");
        bound.info_plist_len = (size_t)plist->size;
        at = plist->offset;
    }
    sig->datasize = (uint32_t)(end - limit);
    link->filesize = end - link->fileoff;
    link->vmsize = r.vmsize;

    if (!(grown = realloc(*pbuf, (size_t)end))) return stop(MR_FAIL, why, whysz, "out of memory");
    *pbuf = grown;
    *psize = (size_t)end;
    if (at) bound.info_plist = grown + at;
    if (mcs_build(grown, limit, &bound, grown + limit) != 0) return stop(MR_FAIL, why, whysz, "out of memory");
    return 0;
}

int mcs_sign_image(uint8_t **pbuf, size_t *psize, const mcs_params *p, uint64_t *dropped, char *why, size_t whysz) {
    size_t before = *psize;
    struct linkedit_data_command *sig;
    struct uuid_command *u;
    unsigned major, minor;
    uint8_t uuid[16];
    int stamped = 0, grown, rc;
    mlo_pack_report packed;
    mi_image im;

    if (check_params(p, why, whysz) != 0) return MR_REFUSED;
    if (before > UINT32_MAX) REFUSE("the image is 4 GiB or more, and a signature's lengths are 32 bits");
    if (mi_wrap(*pbuf, *psize, &im) != 0) REFUSE("not a readable 64-bit Mach-O");
    if (im.hdr->filetype == MH_OBJECT) REFUSE("an object is not signed; sign what it is linked into");
    if (im.hdr->cputype == CPU_TYPE_ARM64) {
        uint32_t subtype = (uint32_t)im.hdr->cpusubtype;
        if ((subtype & ~(uint32_t)CPU_SUBTYPE_MASK) == CPU_SUBTYPE_ARM64E) REFUSE("an arm64e image is not signed here; use codesign");
        if (subtype != CPU_SUBTYPE_ARM64_ALL) REFUSE("an arm64 image of subtype 0x%x is not signed here; use codesign", subtype);
    } else if (im.hdr->cputype != CPU_TYPE_X86_64) REFUSE("only an x86_64 or arm64 image is signed");

    if ((u = command(*pbuf, *psize, LC_UUID))) {
        memcpy(uuid, u->uuid, 16);
        stamped = muu_stamped_by(uuid, &major, &minor);
    }
    *dropped = mlo_unreferenced(*pbuf, *psize);
    if ((rc = mcs_ensure_command(pbuf, psize, why, whysz)) != 0) return rc;
    grown = *psize != before;
    if (stamped && (u = command(*pbuf, *psize, LC_UUID)) && memcmp(u->uuid, uuid, 16))
        muu_stamp(u->uuid, DRYDOCK_VERSION_MAJOR, DRYDOCK_VERSION_MINOR, u->uuid);

    /* The old signature may lie anywhere: with no bytes, it is packed as a new one is. */
    sig = command(*pbuf, *psize, LC_CODE_SIGNATURE);
    sig->dataoff = sig->datasize = 0;
    rc = mlo_pack(pbuf, psize, &packed, why, whysz);
    if (rc == MLO_FAILED || rc == MLO_NOMEM) return MR_FAIL;
    if (rc == MLO_DECLINED) return MR_REFUSED;
    if ((rc = mcs_sign(pbuf, psize, p, why, whysz)) != 0) return rc;
    if (grown && mg_plausible(*pbuf, *psize) != 0) REFUSE("the grown image is implausible");
    return 0;
}
