/* atomic_write.h -- write a rewriting verb's result to OUT without ever
 * touching, or leaving half-written, either FILE (the input) or OUT.
 *
 * Extracted from change_dylib.c, where this logic first shipped. Every Mach-O
 * rewriting verb reads FILE and writes its result to a separate OUT, with no
 * hard-link fallback: a hard link to FILE is exactly the case wa_is_input
 * refuses (it is FILE by another name), and a hard link that OUT already has
 * under some other name is just another name for OUT, unaffected by replacing
 * OUT via rename. drydock-resources convert replaces nibs in place, through
 * wa_stage and wa_commit.
 */

#ifndef DRYDOCK_ATOMIC_WRITE_H
#define DRYDOCK_ATOMIC_WRITE_H

#include <stdint.h>
#include <stddef.h>
#include <sys/types.h>

/* wa_write_new's two failure codes. */
#define WA_IS_INPUT 1   /* `out` is `in`; nothing written */
#define WA_FAILED   2   /* an I/O or allocation failure; the reason is on stderr */

/* 1 if `out` names the same file as `in` -- the same path once both are
 * resolved, or, when `out` exists, the same device and inode, which catches a
 * symlink to `in` and a hard link to it -- else 0. For a caller that wants to
 * refuse before doing any work; wa_write_new checks again at the write. */
int wa_is_input(const char *in, const char *out);

/* Write `size` bytes of `buf` as the file `out`, never touching `in`.
 * Returns WA_IS_INPUT, writing nothing, when wa_is_input(in, out). Otherwise
 * writes a temp file in `out`'s resolved directory -- a symlink at `out` is
 * followed to its target, not replaced -- gives it `in`'s mode, `in`'s owner
 * (best-effort: needs privilege) and every extended attribute `in` carries,
 * fsyncs it, and renames it onto `out`. So `out` is either what it was or the
 * whole new content, never a partial file. Returns 0, WA_IS_INPUT, or
 * WA_FAILED with the reason on stderr; on any non-zero return `out` is as it
 * was and no temp file remains. */
int wa_write_new(const char *in, const char *out, const uint8_t *buf, size_t size);

/* Replacing a file in place, in two steps, so a caller replacing many can
 * stage them all before it renames any. wa_stage writes `size` bytes of `buf`
 * to a temp file in `path`'s resolved directory with `path`'s mode, owner
 * (best-effort) and extended attributes -- or, when `path` does not exist yet,
 * the mode a new file gets under the umask -- and fsyncs it: 0, or WA_FAILED
 * with the reason on stderr and nothing left behind. wa_commit renames the
 * temp onto `path` (0, or WA_FAILED with the temp removed); wa_abort removes
 * it. Either one ends the staging. */
struct wa_staged { char *tmp, *target; unsigned flags; };
int  wa_stage(const char *path, const uint8_t *buf, size_t size, struct wa_staged *out);

/* wa_stage_with is wa_stage plus opt-in hardening; wa_stage is it with 0.
 *  WA_KEEP_FLAGS   copy `path`'s st_flags (chflags) onto the temp, after the
 *                  write and fsync. platform: Darwin only, a no-op elsewhere.
 *                  UF_COMPRESSED is never copied: the temp holds plain bytes.
 *                  A target carrying UF_IMMUTABLE, SF_IMMUTABLE, UF_APPEND or
 *                  SF_APPEND is refused at stage, by name, since the rename
 *                  would fail or the flag could not be restored by us.
 *  WA_STRICT_OWNER when geteuid() is 0, a failed fchown fails the stage
 *                  (nothing left behind); not root, it stays best-effort.
 *  WA_SYNC_DIR     wa_commit fsyncs `path`'s directory after the rename. If
 *                  that fsync fails the rename HAS happened: wa_commit says so
 *                  on stderr and returns WA_FAILED, and the new content is in
 *                  place and must not be rolled back as if it were not.
 *                  platform: on Darwin it also makes both syncs, the temp's
 *                  before the rename and the directory's after, F_FULLFSYNC,
 *                  falling back to fsync where that is refused. */
#define WA_KEEP_FLAGS   1u
#define WA_STRICT_OWNER 2u
#define WA_SYNC_DIR     4u
int  wa_stage_with(const char *path, const uint8_t *buf, size_t size, unsigned flags, struct wa_staged *out);
int  wa_commit(struct wa_staged *s);
void wa_abort(struct wa_staged *s);
/* wa_stage then wa_commit: `path` is either what it was or the whole new
 * content. 0, or WA_FAILED. */
int  wa_replace(const char *path, const uint8_t *buf, size_t size);

/* Create a new regular file at `path` holding `size` bytes of `buf` without
 * ever overwriting an existing entry (regular file, symlink — live or
 * dangling — or directory). Writes and fsyncs a temp file beside `path` with
 * explicit `mode`, then links it atomically into `path` via link(2) and
 * removes the temp. When WA_SYNC_DIR is set in `flags`, fsyncs `path`'s
 * directory after the link; if that fsync fails, `path` is already created
 * and WA_FAILED is returned. Returns 0, WA_EXISTS (1), or WA_FAILED (2).
 * wa_commit remains the sole existing-file replacer. */
#define WA_EXISTS 1
int  wa_create_exclusive(const char *path, const uint8_t *buf, size_t size, mode_t mode, unsigned flags);

#endif /* DRYDOCK_ATOMIC_WRITE_H */
