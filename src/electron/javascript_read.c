/* Recheck source bytes through a pinned app root and no-follow path components. */
#include "electron/javascript.h"

#include <CommonCrypto/CommonDigest.h>
#include <fcntl.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define EJ_CHUNK 65536
#define EJ_SOURCE_MAX ((size_t)64 << 20)

/* Test injection for the path-component vector. */
void *(*ej_read_alloc)(size_t) = malloc;
#ifdef EJ_READ_TEST_HOOK
void (*ej_read_before_source)(size_t);
int ej_read_fail_restore;
#endif

typedef struct { int fd; size_t member, bad_member; struct stat st; } read_cache;

static int same_file(const struct stat *a, const struct stat *b) {
    if (a->st_dev != b->st_dev || a->st_ino != b->st_ino || a->st_size != b->st_size ||
        a->st_mtime != b->st_mtime || a->st_ctime != b->st_ctime) return 0;
#if defined(__APPLE__)
    return a->st_mtimespec.tv_nsec == b->st_mtimespec.tv_nsec &&
           a->st_ctimespec.tv_nsec == b->st_ctimespec.tv_nsec;
#else
    return a->st_mtim.tv_nsec == b->st_mtim.tv_nsec &&
           a->st_ctim.tv_nsec == b->st_ctim.tv_nsec;
#endif
}

static void cache_close(read_cache *c) {
    if (c->fd >= 0) close(c->fd);
    c->fd = -1;
}

static int restore_cwd(int *saved) {
#ifdef EJ_READ_TEST_HOOK
    if (ej_read_fail_restore) {
        int backup = dup(*saved);
        if (backup >= 0) {
            int closed = *saved;
            close(closed);
            *saved = -1;
            int failed = fchdir(closed);
            int recovered = fchdir(backup);
            close(backup);
            return failed || recovered ? -1 : 0;
        }
    }
#endif
    return fchdir(*saved);
}

/* The caller is single threaded while this helper temporarily changes cwd. */
static int open_member(const et_tree *t, size_t member, int *out, const char **why) {
    size_t depth = 0, at = member, *chain = NULL;
    int saved = -1, parent = -1, fd = -1, result = 1;
    struct stat st;
    *out = -1;
    if (!t->root_known) { *why = "The app root was not pinned during the walk."; return 1; }
    while (at != 0 && at != ET_NONE && depth < t->n) {
        depth++;
        at = t->m[at].parent;
    }
    if (at != 0 || !depth) { *why = "The source has no physical path below the app."; return 1; }
    chain = ej_read_alloc(depth * sizeof *chain);
    if (!chain) return -1;
    at = member;
    for (size_t i = depth; i; i--) { chain[i - 1] = at; at = t->m[at].parent; }
    saved = open(".", O_RDONLY | O_DIRECTORY);
    if (saved < 0) { result = -2; goto done; }
    parent = open(t->host, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_NONBLOCK);
    if (parent < 0 || fstat(parent, &st) || !S_ISDIR(st.st_mode) ||
        st.st_dev != t->root_dev || st.st_ino != t->root_ino) {
        *why = "The app root changed or cannot be opened without following a link.";
        goto done;
    }
    for (size_t i = 0; i < depth; i++) {
        const et_member *m = &t->m[chain[i]];
        const char *raw = m->raw;
        int next;
        if (!raw || !*raw || !strcmp(raw, ".") || !strcmp(raw, "..") || strchr(raw, '/')) {
            *why = "The source has an unsafe physical name.";
            goto done;
        }
        if (fchdir(parent)) { *why = "A pinned source directory cannot be entered."; goto done; }
        next = open(raw, O_RDONLY | O_NOFOLLOW | O_NONBLOCK | (i + 1 < depth ? O_DIRECTORY : 0));
        if (next < 0) { *why = "A source component changed or cannot be opened without following a link."; goto done; }
        close(parent);
        parent = next;
    }
    if (fstat(parent, &st) || !S_ISREG(st.st_mode)) {
        *why = "The source is no longer a regular file.";
        goto done;
    }
    if (fcntl(parent, F_SETFD, FD_CLOEXEC) < 0) {
        *why = "The source descriptor cannot be isolated from child processes.";
        goto done;
    }
    fd = parent; parent = -1;
    result = 0;
 done:
    if (saved >= 0 && restore_cwd(&saved)) result = -2;
    if (saved >= 0) close(saved);
    if (parent >= 0) close(parent);
    free(chain);
    if (result == 0) *out = fd;
    else if (fd >= 0) close(fd);
    return result;
}

static int hash_range(int fd, uint64_t offset, uint64_t length, const unsigned char want[32]) {
    unsigned char buf[EJ_CHUNK], got[32];
    CC_SHA256_CTX hash;
    if (offset > (uint64_t)LLONG_MAX || length > (uint64_t)LLONG_MAX - offset) return 1;
    CC_SHA256_Init(&hash);
    while (length) {
        size_t step = length > sizeof buf ? sizeof buf : (size_t)length;
        ssize_t n = pread(fd, buf, step, (off_t)offset);
        if (n <= 0) return 1;
        CC_SHA256_Update(&hash, buf, (CC_LONG)n);
        offset += (size_t)n;
        length -= (size_t)n;
    }
    CC_SHA256_Final(got, &hash);
    return memcmp(got, want, 32) != 0;
}

static int copy_range(int fd, uint64_t offset, uint64_t length, const unsigned char want[32],
                      uint8_t **out, size_t *n) {
    CC_SHA256_CTX hash;
    unsigned char got[32];
    uint8_t *bytes;
    size_t size, used = 0;
    *out = NULL;
    *n = 0;
    if (length > SIZE_MAX - 1 || offset > (uint64_t)LLONG_MAX ||
        length > (uint64_t)LLONG_MAX - offset) return 1;
    size = (size_t)length;
    bytes = ej_read_alloc(size + 1);
    if (!bytes) return -1;
    CC_SHA256_Init(&hash);
    while (used < size) {
        size_t step = size - used > EJ_CHUNK ? EJ_CHUNK : size - used;
        ssize_t got_bytes = pread(fd, bytes + used, step, (off_t)(offset + used));
        if (got_bytes <= 0) { free(bytes); return 1; }
        CC_SHA256_Update(&hash, bytes + used, (CC_LONG)got_bytes);
        used += (size_t)got_bytes;
    }
    CC_SHA256_Final(got, &hash);
    if (memcmp(got, want, 32)) { free(bytes); return 1; }
    bytes[size] = 0;
    *out = bytes;
    *n = size;
    return 0;
}

static int verified_fd(const et_tree *t, size_t physical, read_cache *cache, int *fd, const char **why) {
    const et_member *m = &t->m[physical];
    struct stat before, after;
    int rc;
    if (cache && cache->bad_member == physical) {
        *why = "The physical source changed during inventory.";
        return 1;
    }
    if (cache && cache->fd >= 0 && cache->member == physical) {
        int probe = -1;
        rc = open_member(t, physical, &probe, why);
        if (rc) { cache_close(cache); return rc; }
        rc = fstat(probe, &after) || !same_file(&cache->st, &after);
        close(probe);
        if (!rc && !fstat(cache->fd, &after) && same_file(&cache->st, &after)) {
            *fd = cache->fd;
            return 0;
        }
        cache_close(cache);
        cache->bad_member = physical;
        *why = "The physical source path or bytes changed during inventory.";
        return 1;
    }
    if (cache) cache_close(cache);
    rc = open_member(t, physical, fd, why);
    if (rc) return rc;
    if (fstat(*fd, &before) || !S_ISREG(before.st_mode) || before.st_size < 0 ||
        (uint64_t)before.st_size != m->size || hash_range(*fd, 0, m->size, m->sha256) ||
        fstat(*fd, &after) || !same_file(&before, &after)) {
        *why = "The physical source size or digest changed.";
        close(*fd); *fd = -1;
        return 1;
    }
    if (cache) {
        cache->fd = *fd;
        cache->member = physical;
        cache->st = after;
    }
    return 0;
}

/* Map an indexed member to its outer physical archive's byte range. */
static int packed_range(const et_tree *t, size_t member, size_t *physical, uint64_t *offset) {
    size_t at = member;
    uint64_t sum = 0;
    for (size_t steps = 0; t->m[at].archive != ET_NONE && steps < t->n; steps++) {
        const et_member *m = &t->m[at];
        size_t parent = m->archive;
        uint64_t relative;
        if (parent >= t->n || t->m[parent].kind != MW_ASAR || m->unpacked ||
            m->asar_data_start > t->m[parent].size ||
            m->asar_offset > t->m[parent].size - m->asar_data_start) return 1;
        relative = m->asar_data_start + m->asar_offset;
        if (m->size > t->m[parent].size - relative || sum > UINT64_MAX - relative) return 1;
        sum += relative;
        at = parent;
    }
    if (t->m[at].archive != ET_NONE) return 1;
    *physical = at;
    *offset = sum;
    return 0;
}

static int verify_enclosing(const et_tree *t, size_t archive, read_cache *cache, const char **why) {
    size_t physical;
    uint64_t offset;
    int fd = -1, rc;
    if (archive >= t->n || packed_range(t, archive, &physical, &offset) ||
        t->m[physical].problem || t->m[physical].kind != MW_ASAR) {
        *why = "The enclosing ASAR cannot be located.";
        return 1;
    }
    rc = verified_fd(t, physical, cache, &fd, why);
    if (rc) return rc;
    for (size_t at = archive, steps = 0; at != physical && steps < t->n; at = t->m[at].archive, steps++) {
        size_t top; uint64_t start;
        if (at == ET_NONE || at >= t->n || t->m[at].problem ||
            packed_range(t, at, &top, &start) || top != physical ||
            hash_range(fd, start, t->m[at].size, t->m[at].sha256)) {
            *why = "A nested ASAR size or digest changed.";
            rc = 1; goto done;
        }
    }
    rc = 0;
 done:
    if (fd >= 0 && cache->fd == fd) {
        struct stat after;
        if (fstat(fd, &after) || !same_file(&cache->st, &after)) {
            *why = "The enclosing ASAR changed while being read.";
            cache_close(cache);
            fd = -1;
            rc = 1;
        }
    }
    if (fd >= 0 && cache->fd != fd) close(fd);
    return rc;
}

static int read_one(const et_tree *t, size_t member, read_cache *cache, const char **why,
                    uint8_t **bytes, size_t *nbytes) {
    const et_member *m = &t->m[member];
    size_t physical = member;
    uint64_t offset = 0;
    int fd = -1, rc;
    if (m->unpacked && m->archive != ET_NONE) {
        if (m->asar_declared_size != m->size) {
            *why = "The unpacked source size differs from the ASAR index.";
            return 1;
        }
        if (m->source == ET_NONE || m->source >= t->n) {
            *why = "The unpacked source has no physical member.";
            return 1;
        }
        physical = m->source;
        if (t->m[physical].problem || t->m[physical].size != m->size ||
            memcmp(t->m[physical].sha256, m->sha256, 32)) {
            *why = "The unpacked source differs from its indexed entry.";
            return 1;
        }
    } else if (m->archive != ET_NONE && packed_range(t, member, &physical, &offset)) {
        *why = "The ASAR member is outside its indexed archive.";
        return 1;
    }
    if (t->m[physical].archive != ET_NONE || t->m[physical].problem) {
        *why = "The source has no readable physical file.";
        return 1;
    }
    rc = verified_fd(t, physical, m->archive != ET_NONE && !m->unpacked ? cache : NULL, &fd, why);
    if (rc) return rc;
    if (m->archive != ET_NONE && !m->unpacked) {
        for (size_t at = m->archive, steps = 0; at != physical && steps < t->n; at = t->m[at].archive, steps++) {
            size_t top; uint64_t start;
            if (at == ET_NONE || at >= t->n || t->m[at].problem ||
                packed_range(t, at, &top, &start) || top != physical ||
                hash_range(fd, start, t->m[at].size, t->m[at].sha256)) {
                *why = "An enclosing ASAR digest or range changed.";
                rc = 1; goto done;
            }
        }
    }
    if (hash_range(fd, offset, m->size, m->sha256)) {
        *why = "The source digest or range changed.";
        rc = 1; goto done;
    }
    if (bytes) {
        rc = copy_range(fd, offset, m->size, m->sha256, bytes, nbytes);
        if (rc) {
            if (rc > 0) *why = "The source changed while its bytes were copied.";
            goto done;
        }
    }
    rc = 0;
 done:
    if (fd >= 0 && cache->fd == fd) {
        struct stat after;
        if (fstat(fd, &after) || !same_file(&cache->st, &after)) {
            *why = "The ASAR changed while the source was read.";
            cache_close(cache);
            fd = -1;
            rc = 1;
        }
    }
    if (fd >= 0 && cache->fd != fd) close(fd);
    if (rc == 0 && m->unpacked && m->archive != ET_NONE)
        rc = verify_enclosing(t, m->archive, cache, why);
    if (rc && bytes && *bytes) {
        free(*bytes);
        *bytes = NULL;
        *nbytes = 0;
    }
    return rc;
}

static int reason(ej_source *s, ej_state state, const char *why) {
    char *owned = strdup(why);
    if (!owned) return -1;
    free(s->why);
    s->why = owned;
    s->state = state;
    return 0;
}

int ej_read_sources(const et_tree *t, ej_inventory *v, size_t limit) {
    read_cache cache;
    int result = 0;
    memset(&cache, 0, sizeof cache);
    cache.fd = -1;
    cache.bad_member = ET_NONE;
#ifdef EJ_READ_TEST_HOOK
    if (getenv("DRYDOCK_EJ_FAIL_RESTORE")) ej_read_fail_restore = 1;
#endif
    if (limit > EJ_SOURCE_MAX) limit = EJ_SOURCE_MAX;
    for (size_t i = 0; i < v->n; i++) {
#ifdef EJ_READ_TEST_HOOK
        if (ej_read_before_source) ej_read_before_source(i);
#endif
        ej_source *s = &v->source[i];
        const et_member *m;
        const char *why = NULL;
        int rc;
        if (s->member == ET_NONE || s->mode == EJ_UNKNOWN || s->mode == EJ_PAGE_BYTES) continue;
        if (s->member >= t->n) {
            if (reason(s, EJ_UNREADABLE, "The source member is missing.")) { result = -1; break; }
            continue;
        }
        m = &t->m[s->member];
        if (m->size > limit || (m->unpacked && m->archive != ET_NONE && m->asar_declared_size > limit)) {
            if (reason(s, EJ_TOO_LARGE, "The source exceeds the JavaScript byte limit.")) { result = -1; break; }
            continue;
        }
        if (m->problem) {
            if (reason(s, EJ_UNREADABLE, m->problem)) { result = -1; break; }
            continue;
        }
        rc = read_one(t, s->member, &cache, &why, NULL, NULL);
        if (rc < 0) { result = rc; break; }
        if (rc) {
            if (reason(s, EJ_UNREADABLE, why ? why : "The source cannot be read.")) { result = -1; break; }
        } else {
            free(s->why);
            s->why = NULL;
            s->state = EJ_READY;
        }
    }
    cache_close(&cache);
    return result;
}

void ej_loaded_free(ej_loaded *out) {
    free(out->bytes);
    free(out->why);
    memset(out, 0, sizeof *out);
}

static int load_unread(ej_loaded *out, const char *why) {
    out->why = strdup(why);
    return out->why ? EJ_LOAD_UNREAD : EJ_LOAD_NOMEM;
}

struct ej_reader { const et_tree *tree; read_cache cache; };

ej_reader *ej_reader_new(const et_tree *tree) {
    ej_reader *r = calloc(1, sizeof *r);
    if (r) {
        r->tree = tree;
        r->cache.fd = -1;
        r->cache.bad_member = ET_NONE;
    }
    return r;
}

void ej_reader_free(ej_reader *r) {
    if (r) cache_close(&r->cache);
    free(r);
}

static int load_record(const et_tree *t, const ej_source *s, size_t limit,
                       ej_loaded *out, int page, read_cache *shared) {
    const et_member *m;
    const char *why = NULL;
    read_cache cache;
    int rc;
    memset(out, 0, sizeof *out);
    if (limit > EJ_SOURCE_MAX) limit = EJ_SOURCE_MAX;
    if (!s) return load_unread(out, "The source record is missing.");
    out->mode = s->mode;
    if (s->member == ET_NONE || s->member >= t->n)
        return load_unread(out, s->why ? s->why : "The source member is missing.");
    if (page) {
        if (s->mode != EJ_PAGE_BYTES || !(s->origin & EJ_ORIGIN_PAGE))
            return load_unread(out, "The member is not a qualified page container.");
    } else if (s->mode != EJ_SCRIPT && s->mode != EJ_MODULE)
        return load_unread(out, s->why ? s->why : "The source's JavaScript mode is unknown.");
    m = &t->m[s->member];
    if (!s->path || !m->path || strcmp(s->path, m->path) || s->size != m->size ||
        memcmp(s->sha256, m->sha256, 32))
        return load_unread(out, "The source record no longer matches its indexed member.");
    if (m->size > limit || (m->unpacked && m->archive != ET_NONE && m->asar_declared_size > limit))
        return load_unread(out, "The source exceeds the JavaScript byte limit.");
    if (m->problem) return load_unread(out, m->problem);
    memset(&cache, 0, sizeof cache);
    cache.fd = -1;
    cache.bad_member = ET_NONE;
    rc = read_one(t, s->member, shared ? shared : &cache, &why, &out->bytes, &out->n);
    if (!shared) cache_close(&cache);
    if (rc < 0) return rc;
    if (rc) return load_unread(out, why ? why : "The source cannot be read.");
    return EJ_LOAD_OK;
}

int ej_load_source(const et_tree *t, const ej_source *s, size_t limit, ej_loaded *out) {
    return load_record(t, s, limit, out, 0, NULL);
}

int ej_load_page(const et_tree *t, const ej_source *s, size_t limit, ej_loaded *out) {
    return load_record(t, s, limit, out, 1, NULL);
}

int ej_reader_load(ej_reader *r, const ej_source *s, size_t limit, ej_loaded *out) {
    return load_record(r->tree, s, limit, out, 0, &r->cache);
}
