/* patch_engine.c -- see patch_engine.h.
 *
 * Shape: every target is checked, read, hashed and (for apply/remove/verify)
 * patched in memory first. Only when every one of them is fine is anything
 * staged, and only when every one is staged is anything renamed. A rename
 * that fails rolls the renamed ones back by staging and renaming their
 * in-memory originals.
 */
#include "patch_engine.h"
#include "patch_delta.h"
#include "patch_provenance.h"
#include "arch_names.h"
#include "atomic_write.h"
#include "entitlement_report.h"
#include "fat.h"
#include "macho_walk.h"
#include "sha256hex.h"

#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define FLAGS (WA_KEEP_FLAGS | WA_STRICT_OWNER | WA_SYNC_DIR)

#ifdef __APPLE__
#define MTIME(st) ((st).st_mtimespec)
#else
#define MTIME(st) ((st).st_mtim)
#endif

typedef struct { int arch; uint64_t off, size; } slice;

typedef struct {
    dp_manifest *m;
    char *path;                 /* root + target */
    struct stat st;             /* as read */
    uint8_t *orig, *sim;        /* the bytes read; the other state, simulated */
    size_t n;
    slice *sl; int nsl;
    dp_state state;
    char hash[65];
    int write;                  /* apply/remove: needs a new content */
    struct wa_staged stg; int staged; ino_t tmp_ino; int renamed;
} tgt;

static void say(FILE *f, const tgt *t, const char *fmt, ...) {
    va_list ap;
    if (!f) return; /* Provenance emits only input ordinals and fixed diagnostics. */
    fprintf(f, "%s: %s: ", t->m->path, t->m->target);
    va_start(ap, fmt); vfprintf(f, fmt, ap); va_end(ap);
    fputc('\n', f);
}

static int worse(int a, int b) { return a > b ? a : b; }

static char *join(const char *root, const char *target) {
    size_t rl = root ? strlen(root) : 0;
    char *p;
    while (rl > 0 && root[rl - 1] == '/') rl--;
    if (!(p = malloc(rl + strlen(target) + 1))) return NULL;
    memcpy(p, root ? root : "", rl);
    strcpy(p + rl, target);
    return p;
}

/* Walks each component of the target below root with lstat. Root itself may
 * be a symlink; nothing under it may be. 0, 1 (refused) or 2 (missing). */
static int check_path(const tgt *t, size_t rootlen, FILE *err) {
    char *p = t->path;
    size_t i = rootlen, len = strlen(p);
    struct stat st;
    memset(&st, 0, sizeof st);
    while (i < len) {
        size_t j;
        char c;
        while (i < len && p[i] == '/') i++;
        if (i == len) break;
        for (j = i; j < len && p[j] != '/'; j++) ;
        if ((j - i == 1 && p[i] == '.') || (j - i == 2 && p[i] == '.' && p[i + 1] == '.')) {
            say(err, t, "'.' or '..' in the target path; refusing it"); return 1;
        }
        c = p[j]; p[j] = '\0';
        if (lstat(p, &st) != 0) {
            say(err, t, "%s: %s", p, strerror(errno)); p[j] = c; return 2;
        }
        if (S_ISLNK(st.st_mode)) {
            say(err, t, "%s is a symlink; refusing to replace through it", p); p[j] = c; return 1;
        }
        if (j < len && !S_ISDIR(st.st_mode)) {
            say(err, t, "%s is not a directory", p); p[j] = c; return 1;
        }
        p[j] = c;
        i = j;
    }
    if (!S_ISREG(st.st_mode)) { say(err, t, "%s is not a regular file", p); return 1; }
    if (st.st_nlink > 1) { say(err, t, "%s has %d links; refusing it", p, (int)st.st_nlink); return 1; }
    return 0;
}

static int read_target(tgt *t, FILE *err, const dp_opts *o, int idx) {
    int fd = open(t->path, O_RDONLY | O_NOFOLLOW);
    size_t off = 0;
    uint8_t *buf;
    if (fd < 0) { say(err, t, "%s: %s", t->path, strerror(errno)); return 2; }
    if (fstat(fd, &t->st) != 0) { say(err, t, "%s: %s", t->path, strerror(errno)); close(fd); return 2; }
    t->n = (size_t)t->st.st_size;
    if (!(buf = malloc(t->n ? t->n : 1))) { say(err, t, "out of memory"); close(fd); return 2; }
    if (o->before_read && o->before_read(idx, o->hook_ctx)) goto short_read;
    while (off < t->n) {
        ssize_t k = read(fd, buf + off, t->n - off);
        if (k <= 0) goto short_read;
        off += (size_t)k;
    }
    close(fd);
    t->orig = buf; /* Only complete reads participate in status or duplicate checks. */
    return 0;

short_read:
    say(err, t, "%s: short read", t->path);
    free(buf);
    close(fd);
    return 2;
}

static const char *arch_name(int row) {
    const char *name = "?"; uint32_t ct, cs;
    ma_row(row, &name, &ct, &cs);
    return name;
}

/* spec: a thin file is one slice, its arch the header's own; mfat_parse
 * refuses thin files, so the magic is checked first. */
static int find_slices(tgt *t, FILE *err) {
    uint32_t magic = 0, narch, i;
    int swapped;
    if (t->n >= 12) memcpy(&magic, t->orig, 4);
    if (magic == 0xfeedfaceu || magic == 0xfeedfacfu) {
        uint32_t ct, cs;
        memcpy(&ct, t->orig + 4, 4); memcpy(&cs, t->orig + 8, 4);
        if (!(t->sl = malloc(sizeof *t->sl))) { say(err, t, "out of memory"); return 2; }
        t->sl[0].arch = ma_index(ct, cs); t->sl[0].off = 0; t->sl[0].size = t->n; t->nsl = 1;
        return 0;
    }
    if (mfat_parse(t->orig, t->n, &narch, &swapped) != 0) {
        say(err, t, "neither a thin nor a fat Mach-O file"); return 1;
    }
    if (!(t->sl = calloc(narch ? narch : 1, sizeof *t->sl))) { say(err, t, "out of memory"); return 2; }
    for (i = 0; i < narch; i++) {
        mfat_arch a;
        mfat_get(t->orig, swapped, i, &a);
        t->sl[i].arch = ma_index(a.cputype, a.cpusubtype); t->sl[i].off = a.offset; t->sl[i].size = a.size;
    }
    t->nsl = (int)narch;
    for (i = 0; i < narch; i++) {
        uint32_t j;
        for (j = 0; j < i; j++)
            if (t->sl[i].arch >= 0 && t->sl[i].arch == t->sl[j].arch) {
                say(err, t, "two %s slices; refusing it", arch_name(t->sl[i].arch)); return 1;
            }
    }
    return 0;
}

static const slice *slice_of(const tgt *t, int arch) {
    int i;
    for (i = 0; i < t->nsl; i++) if (t->sl[i].arch == arch) return &t->sl[i];
    return NULL;
}

/* Into t->sim: the other state, from t->orig, hunk by hunk; apply checks each
 * hunk's expect bytes in file order, remove its replace bytes in reverse.
 * Then the whole-file hash must be the other end's. 0, 1 or 2. */
static int simulate(tgt *t, FILE *err) {
    const dp_manifest *m = t->m;
    int to_result = (t->state == DP_AT_BASE), k;
    char h[65];
    if (!(t->sim = malloc(t->n ? t->n : 1))) { say(err, t, "out of memory"); return 2; }
    memcpy(t->sim, t->orig, t->n);
    for (k = 0; k < m->nhunks; k++) {
        const dp_hunk *hk = &m->hunks[to_result ? k : m->nhunks - 1 - k];
        const slice *s = slice_of(t, hk->arch);
        const uint8_t *want = to_result ? hk->expect : hk->replace;
        const uint8_t *put = to_result ? hk->replace : hk->expect;
        if (!s) {
            fprintf(err, "%s:%d: %s has no %s slice\n", m->path, hk->line, t->path, arch_name(hk->arch));
            return 1;
        }
        if (hk->off > s->size || hk->len > s->size - hk->off) {
            fprintf(err, "%s:%d: the hunk runs past the end of %s's %s slice\n",
                    m->path, hk->line, t->path, arch_name(hk->arch));
            return 1;
        }
        if (memcmp(t->sim + s->off + hk->off, want, hk->len)) {
            fprintf(err, "%s:%d: %s: the bytes at %s 0x%llx are not the ones the hunk %s\n",
                    m->path, hk->line, t->path, arch_name(hk->arch), (unsigned long long)hk->off,
                    to_result ? "expects" : "wrote");
            return 1;
        }
        memcpy(t->sim + s->off + hk->off, put, hk->len);
    }
    dd_sha256_hex(t->sim, t->n, h);
    if (strcmp(h, to_result ? m->result : m->base)) {
        say(err, t, "every hunk matched, but the %s hash is %s, not the manifest's: a tool or manifest bug",
            to_result ? "result" : "base", h);
        return 1;
    }
    return 0;
}

static const char *SIG_NAMES[] = { "removed", "stale", "unchanged" };

static int touched(const dp_manifest *m, const slice *s) {
    for (int k = 0; k < m->nhunks; k++)
        if (m->hunks[k].arch == s->arch) return 1;
    return 0;
}

/* Follow the simulated direction, even when undoing a patch. Inspection
 * is advisory and must never make a previously removable patch stick. */
static void warn_entitlement_loss(const tgt *t, FILE *err) {
    for (int i = 0; i < t->nsl; i++) {
        const slice *s = &t->sl[i];
        if (touched(t->m, s) && dd_signature_removed(t->orig + s->off, t->sim + s->off, s->size))
            dd_warn_entitlements(err, t->path, arch_name(s->arch), t->orig + s->off, s->size);
    }
}

/* decisions: per slice with a hunk, from the base and result slices' load
 * commands. removed: base had LC_CODE_SIGNATURE, result has none. stale:
 * result has one and a hunk of that slice starts below dataoff + datasize
 * (conservative: padding before the blob counts as signed). unchanged: any
 * other. Slices must agree; then the manifest's declaration must match. */
static int check_signature(tgt *t, FILE *err) {
    const dp_manifest *m = t->m;
    const uint8_t *base = t->state == DP_AT_BASE ? t->orig : t->sim;
    const uint8_t *res  = t->state == DP_AT_BASE ? t->sim : t->orig;
    int have = 0, i, k, got = -1, mixed = 0, outcome;
    char list[1024] = "";
    for (i = 0; i < t->nsl; i++) {
        const slice *s = &t->sl[i];
        mw_facts fb, fr;
        int below = 0;
        if (!touched(m, s)) continue;
        if (mw_read(base + s->off, s->size, &fb) || mw_read(res + s->off, s->size, &fr)) {
            say(err, t, "the %s slice is not a well-formed Mach-O", arch_name(s->arch)); return 1;
        }
        for (k = 0; k < m->nhunks; k++)
            if (m->hunks[k].arch == s->arch && m->hunks[k].off < (uint64_t)fr.dataoff + fr.datasize) below = 1;
        outcome = (fb.has_sig && !fr.has_sig) ? DP_SIG_REMOVED
                   : (fr.has_sig && below) ? DP_SIG_STALE : DP_SIG_UNCHANGED;
        if (have && outcome != got) mixed = 1;
        got = outcome; have = 1;
        snprintf(list + strlen(list), sizeof list - strlen(list), "%s%s %s",
                 *list ? ", " : "", arch_name(s->arch), SIG_NAMES[outcome]);
    }
    if (!have) got = DP_SIG_UNCHANGED;
    if (mixed) { say(err, t, "the slices' signature outcomes differ (%s); refusing", list); return 1; }
    if (got != (int)m->sig) {
        say(err, t, "signature declared %s, but the result's is %s (%s)",
            SIG_NAMES[m->sig], SIG_NAMES[got], *list ? list : "no slice patched");
        return 1;
    }
    return 0;
}

static void print_verify(const tgt *t, FILE *out) {
    const dp_manifest *m = t->m;
    const uint8_t *base = t->state == DP_AT_BASE ? t->orig : t->sim;
    int k, g, j;
    fprintf(out, "%s: %s at %s; %s simulated and hash-checked; signature %s\n", m->path, t->path,
            t->state == DP_AT_BASE ? "base" : "result", t->state == DP_AT_BASE ? "result" : "base",
            SIG_NAMES[m->sig]);
    for (k = 0; k < m->nhunks; k++) {
        const dp_hunk *hk = &m->hunks[k];
        const slice *s = slice_of(t, hk->arch);
        mw_place pl;
        char where[48];
        if (mw_place_of(base + s->off, s->size, hk->off, &pl) != 0) strcpy(where, "?");
        else if (!strcmp(pl.segname, "-")) strcpy(where, "-");
        else if (!*pl.segname) strcpy(where, "(no segment)");
        else snprintf(where, sizeof where, "%s,%s", pl.segname, *pl.sectname ? pl.sectname : "-");
        fprintf(out, "hunk %d %s 0x%llx %zu %s\n", k + 1, arch_name(hk->arch),
                (unsigned long long)hk->off, hk->len, where);
    }
    for (g = 0; g < m->ngroups; g++) {
        int cnt = 0;
        for (k = 0; k < m->nhunks; k++) if (m->hunks[k].group == g) cnt++;
        fprintf(out, "group %d (%d hunk%s):", g + 1, cnt, cnt == 1 ? "" : "s");
        for (j = 0; j < m->groups[g].nlabels; j++) fprintf(out, " %s", m->groups[g].labels[j]);
        if (!m->groups[g].nlabels) fprintf(out, " (no labels)");
        if (m->groups[g].from) fprintf(out, " [from %s]", m->groups[g].from);
        fputc('\n', out);
    }
}

static int same_file(const struct stat *a, const struct stat *b) {
    return a->st_dev == b->st_dev && a->st_ino == b->st_ino && a->st_size == b->st_size &&
           MTIME(*a).tv_sec == MTIME(*b).tv_sec && MTIME(*a).tv_nsec == MTIME(*b).tv_nsec;
}

/* Stage and rename t->orig onto t->path, but only while t->path is still the
 * file this run renamed in: 0 restored (even if the directory fsync after the
 * rename failed), 1 not restored, 2 not restored because something else has
 * replaced it since. */
static int put_back(tgt *t) {
    struct wa_staged s;
    struct stat st;
    ino_t tmp;
    if (lstat(t->path, &st) != 0 || S_ISLNK(st.st_mode) || st.st_ino != t->tmp_ino) return 2;
    if (wa_stage_with(t->path, t->orig, t->n, FLAGS, &s)) return 1;
    if (stat(s.tmp, &st)) { wa_abort(&s); return 1; }
    tmp = st.st_ino;
    if (wa_commit(&s) == 0) return 0;
    return lstat(t->path, &st) == 0 && st.st_ino == tmp ? 0 : 1;
}

/* Stage every target that needs writing, then rename each. 0 or 1. */
static int write_all(tgt *ts, int n, const dp_opts *o) {
    int i, j, failed = -1;
    struct stat st;
    for (i = 0; i < n && failed < 0; i++) {
        tgt *t = &ts[i];
        if (!t->write) continue;
        if (o->before_stage && o->before_stage(i, o->hook_ctx)) {
            say(o->err, t, "could not be staged"); failed = i; break;
        }
        if (lstat(t->path, &st) != 0 || !same_file(&st, &t->st)) {
            say(o->err, t, "%s changed since it was read; refusing to write it", t->path); failed = i; break;
        }
        if (wa_stage_with(t->path, t->sim, t->n, FLAGS, &t->stg)) {
            say(o->err, t, "could not be staged"); failed = i; break;
        }
        t->staged = 1;
        if (stat(t->stg.tmp, &st) != 0) { say(o->err, t, "staged file vanished"); failed = i; break; }
        t->tmp_ino = st.st_ino;
    }
    if (failed >= 0) {
        for (j = 0; j < n; j++) if (ts[j].staged) { wa_abort(&ts[j].stg); ts[j].staged = 0; }
        say(o->err, &ts[failed], "nothing was written");
        return 1;
    }
    for (i = 0; i < n && failed < 0; i++) {
        tgt *t = &ts[i];
        if (!t->write) continue;
        t->staged = 0;
        if (o->before_commit && o->before_commit(i, o->hook_ctx)) {
            wa_abort(&t->stg); say(o->err, t, "could not be renamed into place"); failed = i; break;
        }
        if (lstat(t->path, &st) != 0 || !same_file(&st, &t->st)) {
            wa_abort(&t->stg); say(o->err, t, "%s changed since it was read; refusing to write it", t->path);
            failed = i; break;
        }
        if (wa_commit(&t->stg) == 0) { t->renamed = 1; continue; }
        t->renamed = lstat(t->path, &st) == 0 && st.st_ino == t->tmp_ino;
        say(o->err, t, "could not be renamed into place"); failed = i;
    }
    if (failed < 0) return 0;
    for (j = 0; j < n; j++) if (ts[j].staged) { wa_abort(&ts[j].stg); ts[j].staged = 0; }
    for (j = n - 1; j >= 0; j--) {
        if (!ts[j].renamed) continue;
        int r = put_back(&ts[j]);
        if (!r) say(o->err, &ts[j], "rolled back to what it was");
        else if (r == 1) say(o->err, &ts[j], "COULD NOT BE RESTORED: %s now holds the %s state", ts[j].path,
                             ts[j].state == DP_AT_BASE ? "result" : "base");
        else say(o->err, &ts[j], "COULD NOT BE RESTORED: %s was replaced by something else after this run "
                                 "renamed it in; leaving it alone", ts[j].path);
    }
    return 1;
}

int dp_run(dp_verb v, dp_manifest *ms, int n, const dp_opts *o) {
    tgt *ts = calloc(n > 0 ? (size_t)n : 1, sizeof *ts);
    size_t rootlen = 0;
    int status = v == DP_STATUS || v == DP_PROVENANCE;
    int i, j, rc = 0, towrite = 0, duplicate = 0;
    if (!ts) { fprintf(o->err, "out of memory\n"); return 2; }
    if (o->root) { rootlen = strlen(o->root); while (rootlen > 0 && o->root[rootlen - 1] == '/') rootlen--; }

    /* Refuse v2 manifests until Task 3/4 engine wiring is complete. */
    for (i = 0; i < n; i++) {
        if (ms[i].version == 2) {
            if (v == DP_PROVENANCE)
                fprintf(o->err, "input %d: unsupported manifest version\n", i + 1);
            else
                fprintf(o->err, "%s: format drydock-patch 2 is not yet supported by patch_engine\n",
                        ms[i].path ? ms[i].path : "(manifest)");
            rc = 1;
            goto out;
        }
    }

    /* Paths first: confinement, symlinks, links, the same target twice. */
    for (i = 0; i < n; i++) {
        ts[i].m = &ms[i];
        if (!(ts[i].path = join(o->root, ms[i].target))) { fprintf(o->err, "out of memory\n"); rc = 2; goto out; }
    }
    for (i = 0; i < n; i++) {
        FILE *detail = v == DP_PROVENANCE ? NULL : o->err;
        int r = check_path(&ts[i], rootlen, detail);
        if (!r) r = read_target(&ts[i], detail, o, i);
        if (r && v == DP_PROVENANCE)
            fprintf(o->err, "input %d: %s\n", i + 1, r == 1 ? "target refused" : "cannot read target");
        rc = worse(rc, r);
        if (r) continue;
        for (j = 0; j < i; j++)
            if (ts[j].orig && ((ts[j].st.st_dev == ts[i].st.st_dev && ts[j].st.st_ino == ts[i].st.st_ino) ||
                               !strcmp(ts[j].path, ts[i].path))) {
                if (v == DP_PROVENANCE)
                    fprintf(o->err, "input %d: same target as input %d\n", i + 1, j + 1);
                else
                    say(o->err, &ts[i], "%s is also the target of %s; refusing both", ts[i].path, ts[j].m->path);
                rc = worse(rc, 1);
                duplicate = 1;
            }
    }
    /* Keep partial status on read errors, but never attribute a duplicate target. */
    if ((rc && !status) || (duplicate && v == DP_PROVENANCE)) goto out;

    for (i = 0; i < n; i++) {
        tgt *t = &ts[i];
        int r = 0;
        if (!t->orig) continue;
        dd_sha256_hex(t->orig, t->n, t->hash);
        t->state = !strcmp(t->hash, t->m->base) ? DP_AT_BASE
                 : !strcmp(t->hash, t->m->result) ? DP_AT_RESULT : DP_AT_OTHER;
        if (status) {
            if (v == DP_PROVENANCE) {
                if (dp_describe(o->out, t->m, t->hash, t->state)) {
                    fprintf(o->err, "input %d: cannot write provenance report\n", i + 1);
                    rc = 2;
                    goto out;
                }
            } else {
                fprintf(o->out, "%s %s %s\n", t->path, t->state == DP_AT_BASE ? "base"
                        : t->state == DP_AT_RESULT ? "patched" : "other", t->hash);
            }
            if (t->state == DP_AT_OTHER) rc = worse(rc, 1);
            continue;
        }
        if ((v == DP_APPLY && t->state == DP_AT_RESULT) || (v == DP_REMOVE && t->state == DP_AT_BASE)) {
            fprintf(o->out, "%s: %s: already %s\n", t->m->path, t->path, v == DP_APPLY ? "applied" : "removed");
            continue;
        }
        if (t->state == DP_AT_OTHER) {
            say(o->err, t, "%s is at neither the base nor the result hash (it is %s); refusing it", t->path, t->hash);
            rc = worse(rc, 1);
            continue;
        }
        r = find_slices(t, o->err);
        if (!r) r = simulate(t, o->err);
        if (!r && v != DP_REMOVE) r = check_signature(t, o->err);
        if (!r && v == DP_APPLY && t->m->sig == DP_SIG_STALE) {
            say(o->err, t, "applying it would leave %s with a stale code signature, and 10.9 kills some processes "
                "that load such a file; refusing", t->path);
            r = 1;
        }
        if (!r) warn_entitlement_loss(t, o->err);
        if (!r && v == DP_VERIFY) print_verify(t, o->out);
        if (!r && v != DP_VERIFY) { t->write = 1; towrite++; }
        rc = worse(rc, r);
    }
    if (rc || status || v == DP_VERIFY || !towrite) goto out;
    rc = write_all(ts, n, o);
    if (!rc)
        for (i = 0; i < n; i++)
            if (ts[i].write) fprintf(o->out, "%s: %s: %s\n", ts[i].m->path, ts[i].path,
                                     v == DP_APPLY ? "applied" : "removed");
    /* Without a root these are the running system's own files. */
    if (!rc && !rootlen)
        fprintf(o->err, "drydock-patch: now rebuild the shared library cache, then restart: "
                        "sudo update_dyld_shared_cache -force\n");

out:
    for (i = 0; i < n; i++) { free(ts[i].path); free(ts[i].orig); free(ts[i].sim); free(ts[i].sl); }
    free(ts);
    return rc;
}

/* ---------- Staged-only v2 grouped operation engine (Task 4) ---------- */

typedef struct {
    const dp_op *op;
    char *path;
    struct stat st;
    int existed;
    uint8_t *orig;
    size_t orig_len;
    uint8_t *payload;
    size_t payload_len;
    uint8_t *out;
    size_t out_len;
    char hash[65];
    dp_v2_state state;
    int owned;
    int write;
    struct wa_staged stg;
    int staged;
    ino_t tmp_ino;
    int committed;
    int created_add;
    int unlinked_add;
} tgt2;

static const char *v2_state_name(dp_v2_state st) {
    switch (st) {
    case DP_V2_AT_BASE:    return "base";
    case DP_V2_AT_RESULT:  return "result";
    case DP_V2_AT_ABSENT:  return "absent";
    default:               return "foreign";
    }
}

static const char *v2_kind_name(dp_op_kind k) {
    switch (k) {
    case DP_OP_DELTA:   return "delta";
    case DP_OP_REPLACE: return "replace";
    default:            return "add";
    }
}

/* Walk target below root with lstat. For DP_OP_ADD, ENOENT on the final
 * component sets *absent = 1 and returns 0. Returns 0, 1 (refused), 2 (I/O). */
static int check_path_v2(const tgt2 *t, size_t rootlen, int allow_absent, int *absent, FILE *err) {
    char *p = t->path;
    size_t i = rootlen, len = strlen(p);
    struct stat st;
    *absent = 0;
    memset(&st, 0, sizeof st);
    while (i < len) {
        size_t j;
        char c;
        while (i < len && p[i] == '/') i++;
        if (i == len) break;
        for (j = i; j < len && p[j] != '/'; j++) ;
        if ((j - i == 1 && p[i] == '.') || (j - i == 2 && p[i] == '.' && p[i + 1] == '.')) {
            fprintf(err, "%s: '.' or '..' in target path; refusing\n", t->op->target);
            return 1;
        }
        c = p[j]; p[j] = '\0';
        if (lstat(p, &st) != 0) {
            int e = errno;
            p[j] = c;
            if (e == ENOENT && j == len) {
                if (allow_absent) { *absent = 1; return 0; }
                fprintf(err, "%s: missing base file for %s op\n", p, v2_kind_name(t->op->kind));
                return 1;
            }
            fprintf(err, "%s: %s\n", p, strerror(e));
            return 2;
        }
        if (S_ISLNK(st.st_mode)) {
            fprintf(err, "%s: symlink component refused\n", p);
            p[j] = c;
            return 1;
        }
        if (j < len && !S_ISDIR(st.st_mode)) {
            fprintf(err, "%s: not a directory\n", p);
            p[j] = c;
            return 1;
        }
        p[j] = c;
        i = j;
    }
    if (!S_ISREG(st.st_mode)) {
        fprintf(err, "%s: not a regular file\n", p);
        return 1;
    }
    if (st.st_nlink > 1) {
        fprintf(err, "%s: has %d hard links; refusing\n", p, (int)st.st_nlink);
        return 1;
    }
    return 0;
}

static int read_reg_file(const char *path, size_t max_bytes, uint8_t **buf_out, size_t *len_out,
                         struct stat *st_out, FILE *err) {
    struct stat st;
    int fd;
    size_t off = 0, n;
    uint8_t *buf;

    if (lstat(path, &st) != 0) {
        fprintf(err, "%s: %s\n", path, strerror(errno));
        return 2;
    }
    if (S_ISLNK(st.st_mode) || !S_ISREG(st.st_mode)) {
        fprintf(err, "%s: must be a regular non-symlink file\n", path);
        return 1;
    }
    if (st.st_nlink > 1) {
        fprintf(err, "%s: has %d hard links; refusing\n", path, (int)st.st_nlink);
        return 1;
    }
    fd = open(path, O_RDONLY | O_NOFOLLOW);
    if (fd < 0) {
        if (errno == ELOOP) { fprintf(err, "%s: symlink refused\n", path); return 1; }
        fprintf(err, "%s: %s\n", path, strerror(errno));
        return 2;
    }
    if (fstat(fd, &st) != 0) {
        fprintf(err, "%s: %s\n", path, strerror(errno));
        close(fd); return 2;
    }
    if (!S_ISREG(st.st_mode)) {
        fprintf(err, "%s: must be a regular file\n", path);
        close(fd); return 1;
    }
    if (max_bytes && (uint64_t)st.st_size > (uint64_t)max_bytes) {
        fprintf(err, "%s: exceeds %zu-byte limit\n", path, max_bytes);
        close(fd); return 1;
    }
    n = (size_t)st.st_size;
    buf = malloc(n ? n : 1);
    if (!buf) { fprintf(err, "out of memory\n"); close(fd); return 2; }
    while (off < n) {
        ssize_t k = read(fd, buf + off, n - off);
        if (k < 0 && errno == EINTR) continue;
        if (k <= 0) {
            fprintf(err, "%s: short read\n", path);
            free(buf); close(fd); return 2;
        }
        off += (size_t)k;
    }
    close(fd);
    *buf_out = buf;
    *len_out = n;
    if (st_out) *st_out = st;
    return 0;
}

/* Read durable staged transaction/ownership record (drydock-d3-tx\t1).
 * Absent tx_path is normal (returns 0 with *have_tx = 0). */
static int read_tx(const char *tx_path, const dp_manifest *m, tgt2 *ts, int nops,
                   int *have_tx, char *phase_out, size_t phase_sz, FILE *err) {
    struct stat st;
    uint8_t *buf = NULL;
    size_t len = 0, pos = 0;
    int r, saw_hdr = 0, saw_set = 0, saw_phase = 0;
    char *text;

    *have_tx = 0;
    if (phase_sz) snprintf(phase_out, phase_sz, "none");
    if (lstat(tx_path, &st) != 0) {
        if (errno == ENOENT) return 0;
        fprintf(err, "%s: %s\n", tx_path, strerror(errno));
        return 2;
    }
    r = read_reg_file(tx_path, DP_V2_MAX_CTRL_BYTES, &buf, &len, NULL, err);
    if (r) return r;
    text = realloc(buf, len + 1);
    if (!text) { free(buf); fprintf(err, "out of memory\n"); return 2; }
    text[len] = '\0';
    if (memchr(text, '\0', len)) {
        free(text);
        fprintf(err, "%s: NUL byte in transaction record\n", tx_path);
        return 1;
    }

    while (pos < len) {
        size_t end = pos;
        char *line;
        while (end < len && text[end] != '\n') end++;
        text[end] = '\0';
        line = text + pos;
        pos = end + 1;
        if (!line[0]) continue;
        if (!saw_hdr) {
            if (strcmp(line, "drydock-d3-tx\t1") != 0) {
                free(text);
                fprintf(err, "%s: invalid transaction header\n", tx_path);
                return 1;
            }
            saw_hdr = 1;
        } else if (strncmp(line, "set\t", 4) == 0) {
            if (strcmp(line + 4, m->set_id) != 0) {
                fprintf(err, "%s: transaction belongs to different set '%s'\n", tx_path, line + 4);
                free(text);
                return 1;
            }
            saw_set = 1;
        } else if (strncmp(line, "phase\t", 6) == 0) {
            const char *ph = line + 6;
            if (strcmp(ph, "pending") && strcmp(ph, "committed") &&
                strcmp(ph, "rolled-back") && strcmp(ph, "removed")) {
                fprintf(err, "%s: invalid transaction phase '%s'\n", tx_path, ph);
                free(text);
                return 1;
            }
            snprintf(phase_out, phase_sz, "%s", ph);
            saw_phase = 1;
        } else if (strncmp(line, "op\t", 3) == 0) {
            char *fields[7];
            int nf = 0, i;
            char *p = line + 3;
            while (nf < 7) {
                fields[nf++] = p;
                p = strchr(p, '\t');
                if (!p) break;
                *p++ = '\0';
            }
            if (nf != 7 || p != NULL) {
                free(text);
                fprintf(err, "%s: malformed transaction op row\n", tx_path);
                return 1;
            }
            for (i = 0; i < nops; i++) {
                if (strcmp(ts[i].op->id, fields[0]) == 0 &&
                    strcmp(v2_kind_name(ts[i].op->kind), fields[1]) == 0 &&
                    strcmp(ts[i].op->target, fields[2]) == 0 &&
                    ts[i].op->kind == DP_OP_ADD &&
                    ts[i].op->owner && strcmp(ts[i].op->owner, fields[3]) == 0 &&
                    strcmp(ts[i].op->result, fields[5]) == 0 &&
                    (!strcmp(fields[6], "applied") || !strcmp(fields[6], "pending"))) {
                    ts[i].owned = 1;
                }
            }
        } else {
            free(text);
            fprintf(err, "%s: unknown transaction record line\n", tx_path);
            return 1;
        }
    }
    free(text);
    if (!saw_hdr || !saw_set || !saw_phase) {
        fprintf(err, "%s: incomplete transaction record\n", tx_path);
        return 1;
    }
    *have_tx = 1;
    return 0;
}

static int write_tx(const char *tx_path, const dp_manifest *m, const tgt2 *ts, int nops,
                    const char *phase, FILE *err) {
    size_t cap = 256, n = 0;
    char *buf = malloc(cap);
    int i, rc;
    struct wa_staged s;
    if (!buf) { fprintf(err, "out of memory\n"); return 2; }
    n = (size_t)snprintf(buf, cap, "drydock-d3-tx\t1\nset\t%s\nphase\t%s\n", m->set_id, phase);
    for (i = 0; i < nops; i++) {
        const dp_op *op = ts[i].op;
        const char *owner = op->owner ? op->owner : "-";
        const char *base_tok = op->base_absent ? "absent" : op->base;
        const char *st_tok = !strcmp(phase, "pending") ? "pending"
                           : !strcmp(phase, "committed") ? "applied"
                           : "absent";
        size_t need = n + strlen(op->id) + strlen(op->target) + strlen(owner) +
                      strlen(base_tok) + strlen(op->result) + 64;
        if (need >= cap) {
            char *nb;
            while (cap <= need) cap *= 2;
            nb = realloc(buf, cap);
            if (!nb) { free(buf); fprintf(err, "out of memory\n"); return 2; }
            buf = nb;
        }
        n += (size_t)snprintf(buf + n, cap - n, "op\t%s\t%s\t%s\t%s\t%s\t%s\t%s\n",
                              op->id, v2_kind_name(op->kind), op->target, owner,
                              base_tok, op->result, st_tok);
    }
    rc = wa_stage_with(tx_path, (const uint8_t *)buf, n, WA_SYNC_DIR, &s);
    free(buf);
    if (rc) { fprintf(err, "%s: cannot stage transaction record\n", tx_path); return 2; }
    if (wa_commit(&s)) {
        fprintf(err, "%s: cannot commit transaction record\n", tx_path);
        return 2;
    }
    return 0;
}

/* Deterministic apply order honoring after=ID, preferring DP_OP_ADD first. */
static int compute_order(const dp_manifest *m, int *order) {
    int n = m->nops, done = 0, i;
    unsigned char *placed = calloc((size_t)n, 1);
    if (!placed) return 2;
    while (done < n) {
        int picked = -1;
        /* Pass 1: prefer ready DP_OP_ADD ops. */
        for (i = 0; i < n; i++) {
            int pred = m->ops[i].after_idx;
            if (!placed[i] && m->ops[i].kind == DP_OP_ADD && (pred < 0 || placed[pred])) {
                picked = i; break;
            }
        }
        /* Pass 2: any ready op. */
        if (picked < 0) {
            for (i = 0; i < n; i++) {
                int pred = m->ops[i].after_idx;
                if (!placed[i] && (pred < 0 || placed[pred])) {
                    picked = i; break;
                }
            }
        }
        if (picked < 0) { free(placed); return 1; }
        placed[picked] = 1;
        order[done++] = picked;
    }
    free(placed);
    return 0;
}

static char *join_payload(const char *dir, const char *name) {
    size_t dl = strlen(dir);
    char *p;
    while (dl > 0 && dir[dl - 1] == '/') dl--;
    p = malloc(dl + 1 + strlen(name) + 1);
    if (!p) return NULL;
    memcpy(p, dir, dl);
    p[dl] = '/';
    strcpy(p + dl + 1, name);
    return p;
}

int dp_run_v2(dp_verb v, const dp_manifest *m, const dp_v2_opts *o) {
    tgt2 *ts = NULL;
    int *order = NULL;
    int *exec_seq = NULL;
    size_t rootlen = 0;
    int have_tx = 0, i, k, rc = 0, towrite = 0, failed = -1;
    char phase[32];
    struct stat st;

    if (!m || !o || !o->out || !o->err) return 2;
    if (m->version != 2 || m->nops <= 0) {
        fprintf(o->err, "dp_run_v2 requires a valid format drydock-patch 2 manifest\n");
        return 1;
    }
    if (v == DP_PROVENANCE) {
        fprintf(o->err, "dp_run_v2 does not emit D4 provenance reports\n");
        return 1;
    }
    if (!o->root || !o->root[0] || !o->payload_dir || !o->payload_dir[0] ||
        !o->tx_path || !o->tx_path[0]) {
        fprintf(o->err, "dp_run_v2 requires non-empty root, payload_dir, and tx_path\n");
        return 1;
    }
    rootlen = strlen(o->root);
    while (rootlen > 0 && o->root[rootlen - 1] == '/') rootlen--;
    if (rootlen == 0) {
        fprintf(o->err, "dp_run_v2 refuses live '/' root\n");
        return 1;
    }

    ts = calloc((size_t)m->nops, sizeof *ts);
    order = malloc((size_t)m->nops * sizeof *order);
    exec_seq = malloc((size_t)m->nops * sizeof *exec_seq);
    if (!ts || !order || !exec_seq) {
        fprintf(o->err, "out of memory\n");
        rc = 2; goto out;
    }
    for (i = 0; i < m->nops; i++) {
        ts[i].op = &m->ops[i];
        if (!(ts[i].path = join(o->root, m->ops[i].target))) {
            fprintf(o->err, "out of memory\n");
            rc = 2; goto out;
        }
    }

    rc = compute_order(m, order);
    if (rc) {
        fprintf(o->err, "cannot order v2 operations\n");
        goto out;
    }
    for (k = 0; k < m->nops; k++)
        exec_seq[k] = (v == DP_REMOVE) ? order[m->nops - 1 - k] : order[k];

    rc = read_tx(o->tx_path, m, ts, m->nops, &have_tx, phase, sizeof phase, o->err);
    if (rc) goto out;

    /* Check paths, read existing targets, and classify states. */
    for (i = 0; i < m->nops; i++) {
        tgt2 *t = &ts[i];
        int absent = 0;
        int r = check_path_v2(t, rootlen, t->op->kind == DP_OP_ADD, &absent, o->err);
        if (r) { rc = worse(rc, r); continue; }
        if (absent) {
            t->state = DP_V2_AT_ABSENT;
            t->existed = 0;
            continue;
        }
        r = read_reg_file(t->path, DP_V2_MAX_TARGET_BYTES, &t->orig, &t->orig_len, &t->st, o->err);
        if (r) { rc = worse(rc, r); continue; }
        t->existed = 1;
        dd_sha256_hex(t->orig, t->orig_len, t->hash);
        if (t->op->kind == DP_OP_ADD) {
            t->state = (t->orig_len == (size_t)t->op->result_bytes &&
                        !strcmp(t->hash, t->op->result)) ? DP_V2_AT_RESULT : DP_V2_AT_FOREIGN;
        } else {
            if (t->orig_len == (size_t)t->op->base_bytes && !strcmp(t->hash, t->op->base))
                t->state = DP_V2_AT_BASE;
            else if (t->orig_len == (size_t)t->op->result_bytes && !strcmp(t->hash, t->op->result))
                t->state = DP_V2_AT_RESULT;
            else
                t->state = DP_V2_AT_FOREIGN;
        }
    }

    if (v == DP_STATUS) {
        for (i = 0; i < m->nops; i++) {
            const tgt2 *t = &ts[i];
            if (t->state == DP_V2_AT_ABSENT) {
                fprintf(o->out, "%s absent - %s tx=%s\n", t->path,
                        t->op->kind == DP_OP_ADD ? "unowned" : "-", phase);
            } else if (t->orig) {
                fprintf(o->out, "%s %s %s %s tx=%s\n", t->path, v2_state_name(t->state), t->hash,
                        t->op->kind == DP_OP_ADD ? (t->owned ? "owned" : "unowned") : "-", phase);
                if (t->state == DP_V2_AT_FOREIGN ||
                    (t->op->kind == DP_OP_ADD && t->state == DP_V2_AT_RESULT && !t->owned))
                    rc = worse(rc, 1);
            }
        }
        goto out;
    }

    if (rc) goto out;

    /* Validate target states, ownership, and signature policy before loading payloads. */
    for (k = 0; k < m->nops; k++) {
        tgt2 *t = &ts[exec_seq[k]];
        const dp_op *op = t->op;
        if (op->kind == DP_OP_ADD) {
            if (v == DP_APPLY) {
                if (t->state == DP_V2_AT_RESULT) {
                    if (!t->owned) {
                        fprintf(o->err, "%s: preexisting matching add file lacks durable ownership; refusing\n",
                                t->path);
                        rc = 1; goto out;
                    }
                    fprintf(o->out, "%s: already applied\n", t->path);
                    continue;
                }
                if (t->state != DP_V2_AT_ABSENT) {
                    fprintf(o->err, "%s: preexisting foreign file at add target; refusing\n", t->path);
                    rc = 1; goto out;
                }
                t->write = 1; towrite++;
            } else if (v == DP_REMOVE) {
                if (t->state == DP_V2_AT_ABSENT) {
                    fprintf(o->out, "%s: already removed\n", t->path);
                    continue;
                }
                if (t->state != DP_V2_AT_RESULT || !t->owned) {
                    fprintf(o->err, "%s: add target is foreign or unowned; refusing removal\n", t->path);
                    rc = 1; goto out;
                }
                t->write = 1; towrite++;
            } else {
                /* DP_VERIFY */
                if (t->state == DP_V2_AT_RESULT && !t->owned) {
                    fprintf(o->err, "%s: preexisting matching add file lacks durable ownership; refusing\n",
                            t->path);
                    rc = 1; goto out;
                }
                if (t->state == DP_V2_AT_FOREIGN) {
                    fprintf(o->err, "%s: foreign file at add target\n", t->path);
                    rc = 1; goto out;
                }
            }
        } else {
            if (t->state == DP_V2_AT_ABSENT) {
                fprintf(o->err, "%s: missing base file for %s op\n", t->path, v2_kind_name(op->kind));
                rc = 1; goto out;
            }
            if (t->state == DP_V2_AT_FOREIGN) {
                fprintf(o->err, "%s: drift detected (foreign hash %s)\n", t->path, t->hash);
                rc = 1; goto out;
            }
            if (v == DP_APPLY) {
                if (t->state == DP_V2_AT_RESULT) {
                    fprintf(o->out, "%s: already applied\n", t->path);
                    continue;
                }
                t->write = 1; towrite++;
            } else if (v == DP_REMOVE) {
                if (t->state == DP_V2_AT_BASE) {
                    fprintf(o->out, "%s: already removed\n", t->path);
                    continue;
                }
                t->write = 1; towrite++;
            }
        }
        if (v == DP_APPLY && (op->sig == DP_SIG_STALE || op->sig == DP_SIG_REFRESH)) {
            fprintf(o->err, "%s: signature '%s' is refused for apply\n",
                    t->path, op->sig == DP_SIG_STALE ? "stale" : "refresh");
            rc = 1; goto out;
        }
    }

    if (v == DP_VERIFY) {
        for (k = 0; k < m->nops; k++) {
            tgt2 *t = &ts[exec_seq[k]];
            const dp_op *op = t->op;
            dp_dir dir;
            const dp_payload *pl;
            char *pp;
            char merr[256];
            if (op->kind == DP_OP_ADD && t->state == DP_V2_AT_RESULT) {
                fprintf(o->out, "%s: verified at result (owned)\n", t->path);
                continue;
            }
            if (op->kind == DP_OP_ADD) { dir = DP_DIR_FORWARD; pl = &op->fwd; }
            else if (t->state == DP_V2_AT_BASE) { dir = DP_DIR_FORWARD; pl = &op->fwd; }
            else { dir = DP_DIR_REVERSE; pl = &op->rev; }
            pp = join_payload(o->payload_dir, pl->name);
            if (!pp) { fprintf(o->err, "out of memory\n"); rc = 2; goto out; }
            rc = read_reg_file(pp, (size_t)pl->bytes, &t->payload, &t->payload_len, NULL, o->err);
            free(pp);
            if (rc) goto out;
            rc = dp_materialize(op, dir,
                                op->kind == DP_OP_ADD ? NULL : t->orig,
                                op->kind == DP_OP_ADD ? 0 : t->orig_len,
                                t->payload, t->payload_len, NULL,
                                &t->out, &t->out_len, merr, sizeof merr);
            if (rc) { fprintf(o->err, "%s: %s\n", t->path, merr); goto out; }
            fprintf(o->out, "%s: verified %s (%zu -> %zu bytes)\n",
                    t->path, v2_state_name(t->state), t->orig_len, t->out_len);
        }
        goto out;
    }

    /* No-op: leave timestamps, targets, and transaction record completely untouched. */
    if (!towrite) goto out;

    /* Materialize every target that needs writing BEFORE touching disk. */
    for (k = 0; k < m->nops; k++) {
        tgt2 *t = &ts[exec_seq[k]];
        const dp_op *op = t->op;
        dp_dir dir;
        const dp_payload *pl;
        char *pp;
        char merr[256];
        if (!t->write) continue;
        if (op->kind == DP_OP_ADD && v == DP_REMOVE) continue;
        dir = (v == DP_APPLY) ? DP_DIR_FORWARD : DP_DIR_REVERSE;
        pl = (dir == DP_DIR_FORWARD) ? &op->fwd : &op->rev;
        pp = join_payload(o->payload_dir, pl->name);
        if (!pp) { fprintf(o->err, "out of memory\n"); rc = 2; goto out; }
        rc = read_reg_file(pp, (size_t)pl->bytes, &t->payload, &t->payload_len, NULL, o->err);
        free(pp);
        if (rc) goto out;
        rc = dp_materialize(op, dir,
                            op->kind == DP_OP_ADD ? NULL : t->orig,
                            op->kind == DP_OP_ADD ? 0 : t->orig_len,
                            t->payload, t->payload_len, NULL,
                            &t->out, &t->out_len, merr, sizeof merr);
        if (rc) { fprintf(o->err, "%s: %s\n", t->path, merr); goto out; }
    }

    /* Persist durable pending transaction/ownership record before first mutation. */
    rc = write_tx(o->tx_path, m, ts, m->nops, "pending", o->err);
    if (rc) goto out;

    /* Stage phase (in exec_seq order). */
    for (k = 0; k < m->nops && failed < 0; k++) {
        int idx = exec_seq[k];
        tgt2 *t = &ts[idx];
        if (!t->write) continue;
        if (o->before_stage && o->before_stage(idx, o->hook_ctx)) {
            fprintf(o->err, "%s: could not be staged\n", t->path);
            failed = idx; break;
        }
        if (t->op->kind == DP_OP_ADD) continue;
        if (lstat(t->path, &st) != 0 || !same_file(&st, &t->st)) {
            fprintf(o->err, "%s: changed since read; refusing to stage\n", t->path);
            failed = idx; break;
        }
        if (wa_stage_with(t->path, t->out, t->out_len, FLAGS, &t->stg)) {
            fprintf(o->err, "%s: could not be staged\n", t->path);
            failed = idx; break;
        }
        t->staged = 1;
        if (stat(t->stg.tmp, &st) != 0) {
            fprintf(o->err, "%s: staged file vanished\n", t->path);
            failed = idx; break;
        }
        t->tmp_ino = st.st_ino;
    }
    if (failed >= 0) {
        for (i = 0; i < m->nops; i++) if (ts[i].staged) { wa_abort(&ts[i].stg); ts[i].staged = 0; }
        (void)write_tx(o->tx_path, m, ts, m->nops,
                       (v == DP_APPLY) ? "rolled-back" : "committed", o->err);
        rc = 1; goto out;
    }

    /* Commit phase (in exec_seq order: add-before-dependent on apply, reverse on remove). */
    for (k = 0; k < m->nops && failed < 0; k++) {
        int idx = exec_seq[k];
        tgt2 *t = &ts[idx];
        if (!t->write) continue;
        if (o->before_commit && o->before_commit(idx, o->hook_ctx)) {
            if (t->staged) { wa_abort(&t->stg); t->staged = 0; }
            fprintf(o->err, "%s: could not be committed\n", t->path);
            failed = idx; break;
        }
        if (t->op->kind == DP_OP_ADD && v == DP_APPLY) {
            int cr = wa_create_exclusive(t->path, t->out, t->out_len, 0644, FLAGS);
            if (cr == 0) {
                if (lstat(t->path, &st) == 0) t->tmp_ino = st.st_ino;
                t->created_add = 1; t->committed = 1;
                continue;
            }
            if (cr == WA_FAILED && lstat(t->path, &st) == 0 && S_ISREG(st.st_mode) &&
                st.st_nlink == 1 && st.st_size == (off_t)t->out_len) {
                /* Created, but post-link directory fsync failed. */
                t->tmp_ino = st.st_ino;
                t->created_add = 1; t->committed = 1;
            }
            fprintf(o->err, "%s: could not be created exclusively\n", t->path);
            failed = idx; break;
        } else if (t->op->kind == DP_OP_ADD && v == DP_REMOVE) {
            if (lstat(t->path, &st) != 0 || !same_file(&st, &t->st)) {
                fprintf(o->err, "%s: changed since read; refusing to unlink\n", t->path);
                failed = idx; break;
            }
            if (unlink(t->path) != 0) {
                fprintf(o->err, "%s: cannot unlink: %s\n", t->path, strerror(errno));
                failed = idx; break;
            }
            t->unlinked_add = 1; t->committed = 1;
        } else {
            t->staged = 0;
            if (lstat(t->path, &st) != 0 || !same_file(&st, &t->st)) {
                wa_abort(&t->stg);
                fprintf(o->err, "%s: changed since read; refusing to commit\n", t->path);
                failed = idx; break;
            }
            if (wa_commit(&t->stg) == 0) {
                t->committed = 1;
                continue;
            }
            t->committed = (lstat(t->path, &st) == 0 && st.st_ino == t->tmp_ino);
            fprintf(o->err, "%s: could not be renamed into place\n", t->path);
            failed = idx; break;
        }
    }

    if (failed < 0) {
        rc = write_tx(o->tx_path, m, ts, m->nops,
                      (v == DP_APPLY) ? "committed" : "removed", o->err);
        if (!rc) {
            for (k = 0; k < m->nops; k++) {
                tgt2 *t = &ts[exec_seq[k]];
                if (t->write)
                    fprintf(o->out, "%s: %s\n", t->path, v == DP_APPLY ? "applied" : "removed");
            }
        }
        goto out;
    }

    /* Rollback in reverse commit order. Keep tx=pending if any rollback fails. */
    for (i = 0; i < m->nops; i++) if (ts[i].staged) { wa_abort(&ts[i].stg); ts[i].staged = 0; }
    {
        int rb_ok = 1;
        for (k = m->nops - 1; k >= 0; k--) {
            int idx = exec_seq[k];
            tgt2 *t = &ts[idx];
            if (!t->committed) continue;
            if (o->before_rollback && o->before_rollback(idx, o->hook_ctx)) {
                fprintf(o->err, "%s: COULD NOT BE RESTORED (rollback interrupted)\n", t->path);
                rb_ok = 0; continue;
            }
            if (t->created_add) {
                if (lstat(t->path, &st) != 0 || S_ISLNK(st.st_mode) || st.st_ino != t->tmp_ino) {
                    fprintf(o->err, "%s: COULD NOT BE RESTORED (replaced externally)\n", t->path);
                    rb_ok = 0;
                } else if (unlink(t->path) != 0) {
                    fprintf(o->err, "%s: COULD NOT BE RESTORED (%s)\n", t->path, strerror(errno));
                    rb_ok = 0;
                } else {
                    fprintf(o->err, "%s: rolled back (removed added file)\n", t->path);
                }
            } else if (t->unlinked_add) {
                if (wa_create_exclusive(t->path, t->orig, t->orig_len, t->st.st_mode & 07777, FLAGS) != 0) {
                    fprintf(o->err, "%s: COULD NOT BE RESTORED (cannot recreate)\n", t->path);
                    rb_ok = 0;
                } else {
                    fprintf(o->err, "%s: rolled back (recreated added file)\n", t->path);
                }
            } else {
                struct wa_staged rs;
                if (lstat(t->path, &st) != 0 || S_ISLNK(st.st_mode) || st.st_ino != t->tmp_ino) {
                    fprintf(o->err, "%s: COULD NOT BE RESTORED (replaced externally)\n", t->path);
                    rb_ok = 0;
                } else if (wa_stage_with(t->path, t->orig, t->orig_len, FLAGS, &rs) != 0) {
                    fprintf(o->err, "%s: COULD NOT BE RESTORED (stage failed)\n", t->path);
                    rb_ok = 0;
                } else {
                    ino_t r_ino = 0;
                    if (stat(rs.tmp, &st) == 0) r_ino = st.st_ino;
                    if (wa_commit(&rs) == 0 ||
                        (lstat(t->path, &st) == 0 && st.st_ino == r_ino)) {
                        fprintf(o->err, "%s: rolled back to original\n", t->path);
                    } else {
                        fprintf(o->err, "%s: COULD NOT BE RESTORED (commit failed)\n", t->path);
                        rb_ok = 0;
                    }
                }
            }
        }
        if (rb_ok)
            (void)write_tx(o->tx_path, m, ts, m->nops,
                           (v == DP_APPLY) ? "rolled-back" : "committed", o->err);
    }
    rc = 1;

out:
    if (ts) {
        for (i = 0; i < m->nops; i++) {
            if (ts[i].staged) wa_abort(&ts[i].stg);
            free(ts[i].path);
            free(ts[i].orig);
            free(ts[i].payload);
            free(ts[i].out);
        }
        free(ts);
    }
    free(order);
    free(exec_seq);
    return rc;
}
