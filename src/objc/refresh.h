#ifndef DRYDOCK_OBJC_REFRESH_H
#define DRYDOCK_OBJC_REFRESH_H
/* refresh.h -- drydock-objc refresh's evidence work (refresh.c): Cargo.lock's crates.io packages, and
 * reviewed evidence re-pinned, re-cited and re-hashed against them. main.c refresh_main binds the result. */
#include "report.h"
#include <jansson.h>
#include <stddef.h>

typedef struct { char *name, *version, *checksum; } ObjcLockEntry;
typedef struct { ObjcLockEntry *v; size_t n; } ObjcLock;
/* The crates.io [[package]] entries of the Cargo.lock at PATH: 0, or nonzero after objc_fail. */
int objc_lock_read(ObjcAnalysis *a, const char *path, ObjcLock *out);
void objc_lock_free(ObjcLock *l);

/* A change for review. kind: changed, missing, unbound or lock. row: objc_refresh_row_name, or "crate NAME" for lock.
 * sha_new NULL: the cited file is missing. why: a lock finding's reason, an unbound row's path or resolve's refusal reason.
 * Absent fields are NULL. */
typedef struct { char *row, *cite_old, *cite_new, *sha_old, *sha_new, *kind, *why; } ObjcRefreshFinding;
typedef struct { ObjcRefreshFinding *v; size_t n; } ObjcRefreshFindings;
/* A crate pin moved by refresh: NAME as crates[] spells it, from version FROM to TO. */
typedef struct { char *name, *from, *to; } ObjcRefreshRepin;
typedef struct { ObjcRefreshRepin *v; size_t n; } ObjcRefreshRepins;
void objc_refresh_repins_free(ObjcRefreshRepins *r);
/* Re-pins DOC's checksum-carrying crates[] from LOCK, moves their crate: cites and note tokens to the new
 * versions, then hashes every cited file of every guard, position_evidence and type_evidence row, appending
 * a finding to F for each change and the pins it moved to R. Nonzero only after objc_fail (exit 4). */
int objc_refresh_repin(ObjcAnalysis *a, json_t *doc, const ObjcLock *lock, ObjcRefreshFindings *f, ObjcRefreshRepins *r);
/* Appends a finding, copying the strings; nonzero when out of memory. */
int objc_refresh_add(ObjcRefreshFindings *f, const char *kind, const char *row, const char *cite_old, const char *cite_new,
                     const char *sha_old, const char *sha_new, const char *why);
void objc_refresh_findings_free(ObjcRefreshFindings *f);
/* A row's name in findings: its id, else "LIST #N" for the row at 0-based INDEX of LIST. */
void objc_refresh_row_name(char *buf, size_t n, const json_t *r, const char *list, size_t index);
#endif
