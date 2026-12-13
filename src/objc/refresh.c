/* refresh.c -- drydock-objc refresh's evidence work: Cargo.lock read as check-crate-pins.sh reads it (crates.io
 * [[package]] entries only, a name's _ and - alike), reviewed evidence re-pinned from it, and every cited file
 * hashed again. A pin moves only to the one version the lock has of it; byte-identity is the only bar. */
#include "refresh.h"
#include "json.h"
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#define LOCK_MAX (16u << 20)
#define MBE "malformed-build-evidence"

static const char CRATES_IO[] = "registry+https://github.com/rust-lang/crates.io-index";

static int sep(int c) { return c == '-' || c == '_'; }
static int same_name(const char *x, size_t n, const char *name) {
    size_t k;
    if (strlen(name) != n) return 0;
    for (k = 0; k < n && (x[k] == name[k] || (sep(x[k]) && sep(name[k]))); k++) ;
    return k == n;
}

static void entry_free(ObjcLockEntry *e) { free(e->name); free(e->version); free(e->checksum); memset(e, 0, sizeof *e); }

void objc_lock_free(ObjcLock *l) {
    size_t i;
    for (i = 0; i < l->n; i++) entry_free(&l->v[i]);
    free(l->v);
    l->v = NULL; l->n = 0;
}

static int lock_commit(ObjcLock *l, ObjcLockEntry *e, char **source) {
    int keep = e->name && e->version && *source && !strcmp(*source, CRATES_IO);
    free(*source); *source = NULL;
    if (keep) {
        ObjcLockEntry *g = realloc(l->v, (l->n + 1) * sizeof *g);
        if (!g) { entry_free(e); return -1; }
        l->v = g; l->v[l->n++] = *e;
        memset(e, 0, sizeof *e);
    } else entry_free(e);
    return 0;
}

int objc_lock_read(ObjcAnalysis *a, const char *path, ObjcLock *out) {
    struct stat st;
    FILE *fp;
    char *buf = NULL, *line, *end, *eol, *source = NULL;
    size_t n, lineno = 0;
    int active = 0, rc = OBJC_OK;
    ObjcLockEntry cur = { NULL, NULL, NULL };
    out->v = NULL; out->n = 0;
    if (stat(path, &st) != 0 || !(fp = fopen(path, "rb")))
        return objc_fail(a, "unreadable-input", NULL, 0, "Cargo.lock %s: %s", path, strerror(errno));
    if (!S_ISREG(st.st_mode)) { fclose(fp); return objc_fail(a, "unreadable-input", NULL, 0, "Cargo.lock %s: not a regular file", path); }
    if (!(buf = malloc(LOCK_MAX + 1))) { fclose(fp); return objc_fail(a, "out-of-memory", NULL, 0, "Cargo.lock"); }
    n = fread(buf, 1, LOCK_MAX + 1, fp);
    if (ferror(fp)) rc = objc_fail(a, "unreadable-input", NULL, 0, "Cargo.lock %s: %s", path, strerror(errno));
    else if (n > LOCK_MAX) rc = objc_fail(a, "oversized-input", NULL, 0, "Cargo.lock %s is over %u bytes", path, LOCK_MAX);
    fclose(fp);
    if (rc) { free(buf); return rc; }
    buf[n] = 0;
    if (strlen(buf) != n) { free(buf); return objc_fail(a, "malformed-input", NULL, 0, "Cargo.lock %s holds a NUL byte", path); }
    for (line = buf; *line && !rc; line = *eol ? eol + 1 : eol) {
        char *key, *val, *close, **slot = NULL;
        size_t klen;
        end = eol = line + strcspn(line, "\n");
        lineno++;
        while (end > line && strchr(" \t\r", end[-1])) end--;
        while (line < end && strchr(" \t", *line)) line++;
        if (line == end || *line == '#') continue;
        if (*line == '[') {
            if (active && lock_commit(out, &cur, &source)) rc = objc_fail(a, "out-of-memory", NULL, 0, "Cargo.lock");
            active = (size_t)(end - line) == 11 && !strncmp(line, "[[package]]", 11);
            continue;
        }
        key = line;
        klen = strcspn(key, " \t=");
        for (val = key + klen; val < end && strchr(" \t", *val); val++) ;
        if (!active || val == end || *val != '=') continue;
        for (val++; val < end && strchr(" \t", *val); val++) ;
        if (klen == 4 && !strncmp(key, "name", 4)) slot = &cur.name;
        else if (klen == 7 && !strncmp(key, "version", 7)) slot = &cur.version;
        else if (klen == 8 && !strncmp(key, "checksum", 8)) slot = &cur.checksum;
        else if (klen == 6 && !strncmp(key, "source", 6)) slot = &source;
        if (!slot) continue;
        if (val == end || *val != '"' || !(close = memchr(val + 1, '"', (size_t)(end - val - 1))) || close + 1 != end ||
            memchr(val + 1, '\\', (size_t)(close - val - 1)) || *slot)
            rc = objc_fail(a, "malformed-input", NULL, 0, "Cargo.lock %s:%zu: %.*s is not one plain quoted string", path, lineno, (int)klen, key);
        else if (!(*slot = malloc((size_t)(close - val)))) rc = objc_fail(a, "out-of-memory", NULL, 0, "Cargo.lock");
        else { memcpy(*slot, val + 1, (size_t)(close - val - 1)); (*slot)[close - val - 1] = 0; }
    }
    if (!rc && active && lock_commit(out, &cur, &source)) rc = objc_fail(a, "out-of-memory", NULL, 0, "Cargo.lock");
    entry_free(&cur); free(source); free(buf);
    if (rc) objc_lock_free(out);
    return rc;
}

static char *dup_or_null(const char *s) { return s ? strdup(s) : NULL; }

int objc_refresh_add(ObjcRefreshFindings *f, const char *kind, const char *row, const char *cite_old, const char *cite_new,
                     const char *sha_old, const char *sha_new, const char *why) {
    ObjcRefreshFinding *g = realloc(f->v, (f->n + 1) * sizeof *g), *x;
    if (!g) return -1;
    f->v = g; x = &g[f->n];
    x->kind = dup_or_null(kind); x->row = dup_or_null(row); x->cite_old = dup_or_null(cite_old); x->cite_new = dup_or_null(cite_new);
    x->sha_old = dup_or_null(sha_old); x->sha_new = dup_or_null(sha_new); x->why = dup_or_null(why);
    f->n++;
    if ((kind && !x->kind) || (row && !x->row) || (cite_old && !x->cite_old) || (cite_new && !x->cite_new) ||
        (sha_old && !x->sha_old) || (sha_new && !x->sha_new) || (why && !x->why))
        return -1;
    return 0;
}

void objc_refresh_findings_free(ObjcRefreshFindings *f) {
    size_t i;
    for (i = 0; i < f->n; i++) {
        ObjcRefreshFinding *x = &f->v[i];
        free(x->kind); free(x->row); free(x->cite_old); free(x->cite_new); free(x->sha_old); free(x->sha_new); free(x->why);
    }
    free(f->v);
    f->v = NULL; f->n = 0;
}

void objc_refresh_repins_free(ObjcRefreshRepins *r) {
    size_t i;
    for (i = 0; i < r->n; i++) { free(r->v[i].name); free(r->v[i].from); free(r->v[i].to); }
    free(r->v);
    r->v = NULL; r->n = 0;
}

typedef struct { char *name, *from, *to; } Move;

/* NOTE with each token NAME-FROM (NAME in either spelling, as written) not preceded by [A-Za-z0-9_-] nor
 * followed by [A-Za-z0-9.+-] made NAME-TO; NULL when out of memory. */
static int word_before(int c) { return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || sep(c); }
static int word_after(int c) { return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || (c && strchr(".+-", c)); }
static char *renote(const char *note, const Move *m) {
    size_t n = strlen(m->name), lf = strlen(m->from), lt = strlen(m->to), len = strlen(note), k;
    char *out = malloc(len + (len / (n + 1 + lf) + 1) * lt + 1), *o = out;
    const char *p = note;
    if (!out) return NULL;
    while (*p) {
        for (k = 0; k < n && p[k] && (p[k] == m->name[k] || (sep(p[k]) && sep(m->name[k]))); k++) ;
        if (k == n && (p == note || !word_before((unsigned char)p[-1])) && p[n] == '-' && !strncmp(p + n + 1, m->from, lf) &&
            !word_after((unsigned char)p[n + 1 + lf])) {
            memcpy(o, p, n + 1); o += n + 1;
            memcpy(o, m->to, lt); o += lt;
            p += n + 1 + lf;
        } else *o++ = *p++;
    }
    *o = 0;
    return out;
}

/* A crate:NAME-FROM/PATH cite of a moved pin, at NAME-TO/PATH in the cite's own spelling; NULL if it is not one. */
static char *recite(const char *cite, const Move *m, int *oom) {
    const char *dir = cite + 6, *slash;
    size_t n = strlen(m->name), k;
    char *out;
    if (strncmp(cite, "crate:", 6) || !(slash = strchr(dir, '/')) || (size_t)(slash - dir) != n + 1 + strlen(m->from) ||
        !same_name(dir, n, m->name) || dir[n] != '-' || strncmp(dir + n + 1, m->from, strlen(m->from)))
        return NULL;
    k = 6 + n + 1 + strlen(m->to) + strlen(slash) + 1;
    if (!(out = malloc(k))) { *oom = 1; return NULL; }
    snprintf(out, k, "crate:%.*s-%s%s", (int)n, dir, m->to, slash);
    return out;
}

static int reload_crates(ObjcAnalysis *a, const json_t *crates) {
    const json_t *c;
    size_t i;
    for (i = 0; i < a->n_crates; i++) {
        free(a->crates[i].name); free(a->crates[i].version); free(a->crates[i].checksum); free(a->crates[i].disambiguator);
    }
    free(a->crates); a->crates = NULL; a->n_crates = 0;
    if (!json_array_size(crates)) return OBJC_OK;
    if (!(a->crates = calloc(json_array_size(crates), sizeof *a->crates))) return objc_fail(a, "out-of-memory", NULL, 0, "crates");
    json_array_foreach(crates, i, c) {
        ObjcCrate *g = &a->crates[a->n_crates++];
        if (objc_set_string(&g->name, objc_jstr(c, "name")) || objc_set_string(&g->version, objc_jstr(c, "version")))
            return objc_fail(a, "out-of-memory", NULL, 0, "crates");
    }
    return OBJC_OK;
}

static int utf8(const unsigned char *s) {
    while (*s) {
        unsigned long c = *s++, min;
        int n, k;
        if (c < 0x80) continue;
        if (c >= 0xc2 && c <= 0xdf) { n = 1; min = 0x80; c &= 0x1f; }
        else if (c >= 0xe0 && c <= 0xef) { n = 2; min = 0x800; c &= 0x0f; }
        else if (c >= 0xf0 && c <= 0xf4) { n = 3; min = 0x10000; c &= 0x07; }
        else return 0;
        for (k = 0; k < n; k++) { if ((*s & 0xc0) != 0x80) return 0; c = c << 6 | (*s++ & 0x3f); }
        if (c < min || c > 0x10ffff || (c >= 0xd800 && c <= 0xdfff)) return 0;
    }
    return 1;
}

/* V's MAJOR.MINOR.PATCH, any -pre or +build after it ignored; nonzero when V does not begin so. */
static int semver(const char *v, unsigned long x[3]) {
    int i;
    for (i = 0; i < 3; i++) {
        char *e;
        if (*v < '0' || *v > '9') return -1;
        x[i] = strtoul(v, &e, 10);
        v = e;
        if (i < 2 && *v++ != '.') return -1;
    }
    return *v && *v != '-' && *v != '+';
}

/* Cargo's default requirement on OLD admits NEW: the same major, the same 0.minor, or the same 0.0.patch. */
static int compatible(const char *old, const char *new) {
    unsigned long o[3], n[3];
    if (semver(old, o) || semver(new, n)) return 0;
    return o[0] ? n[0] == o[0] : o[1] ? !n[0] && n[1] == o[1] : !n[0] && !n[1] && n[2] == o[2];
}

/* Each checksum-carrying pin against the lock: kept at its version when the lock has it with the same checksum,
 * moved when the lock has exactly one version of it, or of several exactly one Cargo-compatible with the pin,
 * else a lock finding. Then a pin that lands on another's version is a lock finding, and dropped. */
static int repin(ObjcAnalysis *a, json_t *crates, const ObjcLock *lock, ObjcRefreshFindings *f, Move **moves, size_t *nmoves) {
    json_t *c;
    size_t ci, i;
    json_array_foreach(crates, ci, c) {
        const char *name = objc_jstr(c, "name"), *version = objc_jstr(c, "version"), *checksum = objc_jstr(c, "checksum");
        const ObjcLockEntry *at = NULL, *only = NULL, *to = NULL;
        const char *sum_old = NULL, *sum_new = NULL;
        size_t ncand = 0, ncompat = 0;
        char why[512], row[300];
        if (!json_is_object(c) || !name || !*name || !version || !*version || (json_object_get(c, "checksum") && !checksum))
            return objc_fail(a, MBE, NULL, 0, "crate %zu lacks name or version, or has a checksum that is not a string", ci + 1);
        if (!checksum) continue;
        for (i = 0; i < lock->n; i++) {
            if (!same_name(lock->v[i].name, strlen(lock->v[i].name), name)) continue;
            ncand++; only = &lock->v[i];
            if (!at && !strcmp(lock->v[i].version, version)) at = &lock->v[i];
            if (compatible(version, lock->v[i].version)) { ncompat++; to = &lock->v[i]; }
        }
        if (ncand == 1) to = only; else if (ncompat != 1) to = NULL;
        snprintf(row, sizeof row, "crate %.250s", name);
        why[0] = 0;
        if (at) {
            if (at->checksum && !utf8((const unsigned char *)at->checksum)) {
                snprintf(why, sizeof why, "the lock's %.100s has a checksum that is not UTF-8", version);
            } else if (!at->checksum || strcmp(at->checksum, checksum)) {
                sum_old = checksum; sum_new = at->checksum;
                snprintf(why, sizeof why, "the lock's %.100s has checksum %.100s, the pin %.100s", version,
                         at->checksum ? at->checksum : "(none)", checksum);
            }
        } else if (ncand == 0) {
            snprintf(why, sizeof why, "not in the lock");
        } else if (!to && ncompat) {
            snprintf(why, sizeof why, "the lock has %zu versions of it, %zu of them Cargo-compatible with the pinned %.100s", ncand, ncompat, version);
        } else if (!to) {
            snprintf(why, sizeof why, "the lock has %zu versions of it, none of them the pinned %.100s or Cargo-compatible with it", ncand, version);
        } else if (!utf8((const unsigned char *)to->version)) {
            snprintf(why, sizeof why, "the lock's version of it is not UTF-8");
        } else if (!*to->version || !strcmp(to->version, ".") || !strcmp(to->version, "..") || strchr(to->version, '/')) {
            snprintf(why, sizeof why, "the lock's version %.100s names no crate directory", to->version);
        } else if (!to->checksum) {
            snprintf(why, sizeof why, "the lock's %.100s has no checksum", to->version);
        } else if (!utf8((const unsigned char *)to->checksum)) {
            snprintf(why, sizeof why, "the lock's %.100s has a checksum that is not UTF-8", to->version);
        } else {
            Move *g = realloc(*moves, (*nmoves + 1) * sizeof *g);
            if (!g) return objc_fail(a, "out-of-memory", NULL, 0, "refresh");
            *moves = g; g = &g[(*nmoves)++];
            g->name = strdup(name); g->from = strdup(version); g->to = strdup(to->version);
            if (!g->name || !g->from || !g->to || json_object_set_new(c, "version", json_string(to->version)) ||
                json_object_set_new(c, "checksum", json_string(to->checksum)))
                return objc_fail(a, "out-of-memory", NULL, 0, "refresh");
        }
        if (*why && objc_refresh_add(f, "lock", row, NULL, NULL, sum_old, sum_new, why)) return objc_fail(a, "out-of-memory", NULL, 0, "refresh");
    }
    for (ci = 1; ci < json_array_size(crates); ci++) {
        const char *name = objc_jstr(json_array_get(crates, ci), "name"), *version = objc_jstr(json_array_get(crates, ci), "version");
        for (i = 0; i < ci; i++) {
            const json_t *e = json_array_get(crates, i);
            if (same_name(objc_jstr(e, "name"), strlen(objc_jstr(e, "name")), name) && !strcmp(objc_jstr(e, "version"), version)) break;
        }
        if (i < ci) {
            char why[200], row[300];
            snprintf(row, sizeof row, "crate %.250s", name);
            snprintf(why, sizeof why, "two pins are at %.100s after the re-pin", version);
            if (objc_refresh_add(f, "lock", row, NULL, NULL, NULL, NULL, why)) return objc_fail(a, "out-of-memory", NULL, 0, "refresh");
            json_array_remove(crates, ci--);
        }
    }
    return OBJC_OK;
}

void objc_refresh_row_name(char *buf, size_t n, const json_t *r, const char *list, size_t index) {
    const char *id = objc_jstr(r, "id");
    if (id && *id) snprintf(buf, n, "%.250s", id); else snprintf(buf, n, "%s #%zu", list, index + 1);
}

static int rehash_row(ObjcAnalysis *a, json_t *r, const char *where, const Move *moves, size_t nmoves, ObjcRefreshFindings *f) {
    json_t *s;
    size_t si, mi;
    const char *note = objc_jstr(r, "note");
    if (!json_array_size(objc_jarr(r, "sources"))) return objc_fail(a, MBE, NULL, 0, "%s: sources is missing or empty", where);
    json_array_foreach(objc_jarr(r, "sources"), si, s) {
        const char *cite = objc_jstr(s, "cite"), *old = objc_jstr(s, "sha256");
        char *moved = NULL, h[65];
        int oom = 0, bad;
        if (!cite || !old) return objc_fail(a, MBE, NULL, 0, "%s: a source is not {cite, sha256}", where);
        if ((!strncmp(cite, "tree:", 5) && !a->source_root) || (!strncmp(cite, "sdk:", 4) && !a->sdk_root))
            return objc_fail(a, "unreadable-input", NULL, 0, "%s: %s cannot be hashed without --%s", where, cite,
                             *cite == 't' ? "source-root" : "sdk-root");
        for (mi = 0; mi < nmoves && !moved && !oom; mi++) moved = recite(cite, &moves[mi], &oom);
        if (oom) return objc_fail(a, "out-of-memory", NULL, 0, "refresh");
        bad = objc_cite_sha256(a, moved ? moved : cite, h);
        if (bad || strcmp(h, old))
            oom = objc_refresh_add(f, bad ? "missing" : "changed", where, cite, moved ? moved : cite, old, bad ? NULL : h, NULL);
        if (!oom && moved) oom = json_object_set_new(s, "cite", json_string(moved));
        free(moved);
        if (oom) return objc_fail(a, "out-of-memory", NULL, 0, "refresh");
    }
    for (mi = 0; note && mi < nmoves; mi++) {
        char *n = renote(note, &moves[mi]);
        if (!n || json_object_set_new(r, "note", json_string(n))) { free(n); return objc_fail(a, "out-of-memory", NULL, 0, "refresh"); }
        free(n);
        note = objc_jstr(r, "note");
    }
    return OBJC_OK;
}

int objc_refresh_repin(ObjcAnalysis *a, json_t *doc, const ObjcLock *lock, ObjcRefreshFindings *f, ObjcRefreshRepins *rp) {
    static const char *const LISTS[] = { "guards", "position_evidence", "type_evidence" };
    json_t *crates = objc_jarr(doc, "crates"), *r;
    Move *moves = NULL;
    size_t nmoves = 0, li, ri, i;
    int rc = repin(a, crates, lock, f, &moves, &nmoves);
    if (!rc) rc = reload_crates(a, crates);
    if (!rc && nmoves && !(rp->v = calloc(nmoves, sizeof *rp->v))) rc = objc_fail(a, "out-of-memory", NULL, 0, "refresh");
    for (i = 0; !rc && i < nmoves; i++) {
        ObjcRefreshRepin *p = &rp->v[rp->n++];
        p->name = strdup(moves[i].name); p->from = strdup(moves[i].from); p->to = strdup(moves[i].to);
        if (!p->name || !p->from || !p->to) rc = objc_fail(a, "out-of-memory", NULL, 0, "refresh");
    }
    for (li = 0; !rc && li < sizeof LISTS / sizeof *LISTS; li++)
        json_array_foreach(objc_jarr(doc, LISTS[li]), ri, r) {
            char where[300];
            objc_refresh_row_name(where, sizeof where, r, LISTS[li], ri);
            if (!json_is_object(r)) { rc = objc_fail(a, MBE, NULL, 0, "%s is not an object", where); break; }
            if ((rc = rehash_row(a, r, where, moves, nmoves, f))) break;
        }
    for (i = 0; i < nmoves; i++) { free(moves[i].name); free(moves[i].from); free(moves[i].to); }
    free(moves);
    return rc;
}
