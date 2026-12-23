/*
 * The walker's zip and jar reader: the central directory is authoritative,
 * offsets count from where the archive starts (data may come before it),
 * methods 0 and 8 only, CRC-32 checked. A member is inflated only when it is
 * visited, and only after its declared size passes the limits.
 */
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "gz.h"
#include "puff.h"
#include "walk_int.h"

#define SIG_LOCAL   0x04034b50u
#define SIG_CENTRAL 0x02014b50u
#define SIG_END     0x06054b50u
#define SIG_END64   0x06064b50u
#define SIG_LOC64   0x07064b50u

static uint16_t le16(const uint8_t *p) { return (uint16_t)(p[0] | p[1] << 8); }
static uint32_t le32(const uint8_t *p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }
static uint64_t le64(const uint8_t *p) { return (uint64_t)le32(p) | (uint64_t)le32(p + 4) << 32; }

typedef struct {
    uint64_t start;         /* the file offset every recorded offset counts from */
    uint64_t cd, cd_size;   /* the central directory's file offset and size */
    uint64_t entries;
} zip_end;

/* Finds the end record (zip64's, when there is one) and from it the archive's
 * start and central directory, all within p[0..n). NULL, or why not. */
static const char *zip_find_end(const uint8_t *p, size_t n, zip_end *z) {
    if (n < 22) return "no end of central directory";
    size_t i = n - 22, lo = i > 65535 ? i - 65535 : 0;
    while (!(le32(p + i) == SIG_END && le16(p + i + 20) <= n - i - 22))
        if (i-- == lo) return "no end of central directory";
    uint64_t end = i, entries = le16(p + i + 10), cd_size = le32(p + i + 12), cd_off = le32(p + i + 16);
    if (i >= 20 && le32(p + i - 20) == SIG_LOC64) {
        size_t l = i - 20, e;
        uint64_t claimed = le64(p + l + 8);
        if (le32(p + l + 16) > 1) return "multi-disk zip";
        if (l >= 56 && le32(p + l - 56) == SIG_END64) e = l - 56;
        else if (l >= 56 && claimed <= l - 56 && le32(p + claimed) == SIG_END64) e = (size_t)claimed;
        else return "malformed zip64 end record";
        if (le32(p + e + 16) || le32(p + e + 20)) return "multi-disk zip";
        entries = le64(p + e + 32);
        cd_size = le64(p + e + 40);
        cd_off = le64(p + e + 48);
        end = e;
    } else if (le16(p + i + 4) || le16(p + i + 6)) {
        return "multi-disk zip";
    }
    if (cd_size > end || cd_off > end - cd_size) return "central directory out of range";
    z->start = end - cd_size - cd_off;
    z->cd = end - cd_size;
    z->cd_size = cd_size;
    z->entries = entries;
    if (entries > cd_size / 46) return "malformed central directory";
    return NULL;
}

int mwi_is_zip(const uint8_t *p, size_t n) {
    zip_end z;
    if (n >= 4 && (le32(p) == SIG_LOCAL || le32(p) == SIG_END)) return 1;
    return zip_find_end(p, n, &z) == NULL && z.entries > 0 && le32(p + z.cd) == SIG_CENTRAL;
}

typedef struct {
    const uint8_t *zip;
    uint64_t start, cd;
    uint64_t lho, csize, usize;
    uint32_t crc;
    uint16_t flags, method, nlen;
    const uint8_t *name;
    const char *problem;
    char why[32];
} zip_entry;

/* Reads the central directory entry at *q, before end, and moves *q past it.
 * Returns 0, or -1 when the directory itself is malformed. */
static int read_central(const uint8_t **q, const uint8_t *end, zip_entry *e) {
    const uint8_t *c = *q;
    if ((size_t)(end - c) < 46 || le32(c) != SIG_CENTRAL) return -1;
    uint16_t xlen = le16(c + 30), clen = le16(c + 32);
    e->flags = le16(c + 8);
    e->method = le16(c + 10);
    e->crc = le32(c + 16);
    e->csize = le32(c + 20);
    e->usize = le32(c + 24);
    e->nlen = le16(c + 28);
    e->lho = le32(c + 42);
    e->name = c + 46;
    if ((size_t)(end - c) - 46 < (size_t)e->nlen + xlen + clen) return -1;
    const uint8_t *x = e->name + e->nlen, *xe = x + xlen;
    while (xe - x >= 4) {
        uint16_t id = le16(x), sz = le16(x + 2);
        if ((size_t)(xe - x) - 4 < sz) { e->problem = "malformed extra field"; break; }
        if (id == 1) {
            const uint8_t *f = x + 4, *fe = f + sz;
            uint64_t *fields[] = { &e->usize, &e->csize, &e->lho };
            for (int k = 0; k < 3; k++) {
                if (*fields[k] != 0xffffffffu) continue;
                if (fe - f < 8) { e->problem = "malformed zip64 extra field"; break; }
                *fields[k] = le64(f);
                f += 8;
            }
        }
        x += 4 + sz;
    }
    *q = xe + clen;
    return 0;
}

/* The member's bytes: a view when stored, inflated when deflated. */
static int zip_load(walker *w, void *arg, const uint8_t **p, size_t *n, uint8_t **owned, const char **problem) {
    const zip_entry *e = arg;
    const mw_limits *lim = w->lim;
    uint64_t room = e->cd - e->start;
    if (e->lho > room || room - e->lho < 30) { *problem = "local header out of range"; return 0; }
    uint64_t lh = e->start + e->lho;
    const uint8_t *l = e->zip + lh;
    if (le32(l) != SIG_LOCAL) { *problem = "no local header"; return 0; }
    uint64_t data = lh + 30 + le16(l + 26) + le16(l + 28);
    if (data > e->cd) { *problem = "local header out of range"; return 0; }
    if (le16(l + 26) != e->nlen || memcmp(l + 30, e->name, e->nlen) != 0) {
        *problem = "local header disagrees with the central directory";
        return 0;
    }
    if (e->csize > e->cd - data) { *problem = "member data out of range"; return 0; }
    if (e->usize > lim->max_member_bytes || e->usize > SIZE_MAX - 1 || e->usize > ULONG_MAX) {
        *problem = "larger than the member size limit";
        return 0;
    }
    const uint8_t *src = e->zip + data;
    if (e->method == 0) {
        if (e->csize != e->usize) { *problem = "stored sizes disagree"; return 0; }
        *p = src;
        *n = (size_t)e->usize;
    } else {
        uint64_t cap = lim->max_ratio && e->csize > UINT64_MAX / lim->max_ratio ? UINT64_MAX : e->csize * lim->max_ratio;
        if (e->usize > cap) { *problem = "compression ratio over the limit"; return 0; }
        if (w->bytes > lim->max_total_bytes || e->usize > lim->max_total_bytes - w->bytes) {
            *problem = "past the input's total size limit";
            return 0;
        }
        uint8_t *buf = malloc(e->usize ? (size_t)e->usize : 1);
        if (!buf) return MW_NOMEM;
        unsigned long dl = (unsigned long)e->usize, sl = (unsigned long)e->csize;
        int r = puff(buf, &dl, src, &sl);
        if (r || dl != e->usize) {
            free(buf);
            *problem = r == 1 ? "deflate data longer than its declared size"
                     : r == 2 ? "deflate data truncated"
                     : r ? "malformed deflate data" : "deflate data shorter than its declared size";
            return 0;
        }
        w->bytes += e->usize;
        *owned = buf;
        *p = buf;
        *n = (size_t)e->usize;
    }
    if (mgz_crc32(0, *p, *n) != e->crc) *problem = "CRC mismatch";
    return 0;
}

/* A container's member name: NFC, with a directory's trailing '/' dropped. */
static int name_child(zip_entry *e, mw_child *c) {
    const char *raw = (const char *)e->name;
    size_t len = e->nlen;
    int bad = len == 0 || memchr(raw, 0, len) != NULL;
    if (!bad && raw[len - 1] == '/') {
        c->is_dir = 1;
        while (len && raw[len - 1] == '/') len--;
        bad = len == 0;
    }
    if (!(c->name = mwi_nfc_name(raw, len, &c->problem))) return MW_NOMEM;
    if (bad) c->problem = "bad name";
    if (!c->problem) c->problem = e->problem;
    if (!c->problem && (e->flags & 1)) c->problem = "encrypted";
    if (!c->problem && e->method != 0 && e->method != 8) {
        snprintf(e->why, sizeof e->why, "unsupported method %u", (unsigned)e->method);
        c->problem = e->why;
    }
    return 0;
}

int mwi_open_zip(walker *w, const char *addr, const uint8_t *p, size_t n, unsigned depth, mw_member *m) {
    zip_end z;
    const char *why = zip_find_end(p, n, &z);
    if (why) { m->problem = why; return mwi_emit(w, m); }
    size_t k = (size_t)z.entries;
    zip_entry *ents = calloc(k ? k : 1, sizeof *ents);
    mw_child *kids = calloc(k ? k : 1, sizeof *kids);
    if (!ents || !kids) { free(ents); free(kids); return MW_NOMEM; }
    const uint8_t *q = p + z.cd, *end = q + z.cd_size;
    size_t i;
    for (i = 0; i < k; i++) {
        ents[i].zip = p;
        ents[i].start = z.start;
        ents[i].cd = z.cd;
        if (read_central(&q, end, &ents[i]) != 0) break;
    }
    if (i < k) {
        free(ents);
        free(kids);
        m->problem = "malformed central directory";
        return mwi_emit(w, m);
    }
    int rc = 0;
    for (i = 0; i < k && rc == 0; i++) {
        kids[i].n = (size_t)(ents[i].usize > SIZE_MAX ? SIZE_MAX : ents[i].usize);
        kids[i].order = i;
        kids[i].load = zip_load;
        kids[i].arg = &ents[i];
        rc = name_child(&ents[i], &kids[i]);
    }
    if (rc == 0) rc = mwi_emit(w, m);
    if (rc == 0) rc = mwi_walk_children(w, addr, kids, k, depth + 1);
    else for (i = 0; i < k; i++) free(kids[i].name);
    free(kids);
    free(ents);
    return rc;
}
