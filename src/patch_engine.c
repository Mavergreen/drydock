/* patch_engine.c -- see patch_engine.h.
 *
 * Shape: every target is checked, read, hashed and (for apply/remove/verify)
 * patched in memory first. Only when every one of them is fine is anything
 * staged, and only when every one is staged is anything renamed. A rename
 * that fails rolls the renamed ones back by staging and renaming their
 * in-memory originals.
 */
#include "patch_engine.h"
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
