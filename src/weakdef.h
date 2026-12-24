/* weakdef.h -- `weak-def announce SYMBOL...`: write into one 64-bit slice's
 * weak-bind stream an announcement (opcode 0x48, the name, no DO_BIND) that
 * the image strongly defines each SYMBOL, in strcmp order among the stream's
 * entries, and set MH_WEAK_DEFINES. 10.9's dyld coalesces a library's weak
 * definition to the program's own only when the program announces it.
 * `weak-defs` reports which of those a program has not announced. */
#ifndef DRYDOCK_WEAKDEF_H
#define DRYDOCK_WEAKDEF_H

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

#include "binddata.h"
#include "loads.h"

typedef struct { int added, already; uint32_t weak_before, weak_after;
                 uint64_t linkedit_before, linkedit_after; int set_weak_defines; } mwd_report;

/* 0, or MR_REFUSED / MR_FAIL (src/rewrite.h) with the reason on stderr and
 * the image as it was. */
int mwd_announce(uint8_t **pbuf, size_t *psize, const char *const *symbols, int n, mwd_report *rep);
/* As mwd_announce, its messages headed by `who`; when `already` is not NULL,
 * already[k] is 1 for each symbol the stream announced before. With n 0 it
 * refuses what mwd_announce would refuse about the image and changes nothing. */
int mwd_announce_each(const char *who, uint8_t **pbuf, size_t *psize, const char *const *symbols, int n,
                      mwd_report *rep, unsigned char *already);

/* Inserts an announcement of each name `weak` does not already announce;
 * the entries point at `symbols`' strings. *added counts them. 0, MR_REFUSED
 * (the stream is not in strcmp name order) or MR_FAIL. */
int mwd_merge(mbd_list *weak, const char *const *symbols, int n, int *added, unsigned char *already);

/* `weak-defs`: one row per program slice, symbol and library where the
 * program exports the symbol as a strong definition of its own (kind regular
 * or thread-local) and the library's matching slice (same arch name, else
 * same cputype) exports it as a weak definition. `announced` says whether the
 * slice's weak-bind stream announces it and its header has MH_WEAK_DEFINES. */
typedef struct { char arch[32]; char *symbol; const char *library; int announced; } mwd_collision;
typedef struct {
    mwd_collision *v; size_t n, cap;
    char (*arches)[32]; size_t narch;   /* every 64-bit slice of the program */
    char **owned; size_t nowned;        /* the rows' library names, when mwd_scan made them */
} mwd_collisions;
typedef struct { const char *label; const uint8_t *buf; size_t size; } mwd_library;

/* Fills `out` (starting {0}) sorted by arch, symbol and library, without
 * duplicates; libraries[i].label is the row's library. 0, MR_REFUSED (an
 * image that is not a readable 64-bit Mach-O, named on stderr) or MR_FAIL. */
int  mwd_collide(const char *prog_label, const uint8_t *prog, size_t psize,
                 const mwd_library *libraries, int nlib, mwd_collisions *out);
void mwd_collisions_free(mwd_collisions *c);

/* `weak-defs`' comparison: FILE's strong definitions against the weak ones of each LIB and of every image
 * mld_resolve_opts finds for FILE (status found), each library once, as mwd_collide's rows. Without o->lookup FILE
 * and LIB are host paths, a library is taken once by its real path and named by its directory's real path and its
 * own file name; with it they are names of the input, a library is taken once by the file the lookup gives and named
 * by the name it was reached by. Floor images are counted, never compared: the floor table records no exports. A
 * load not read is counted; one neither weak nor a system path, and not read because it is missing, unresolved or
 * no-slice, is named on stderr and fails the call, as its definitions could not be compared. Says the counts on
 * stderr, as `weak-defs` does. 0, MR_REFUSED (FILE, a LIB or a library unreadable, the graph unresolvable, or
 * mwd_collide's refusal) or MR_FAIL; *info is filled whatever it returns. */
typedef struct { int floor_skipped, unread_loads;
                 int unread_needed;   /* of unread_loads, those that fail the call */
                 int unread_system;   /* of unread_loads, those of a system path */
                 int graph_failed;    /* mld_resolve_opts itself failed */
                 /* Set by the caller, kept: called for each row past FILE's own, NEEDED 1 for one that fails the call. */
                 void (*row)(const mld_row *r, int needed, void *ctx); void *row_ctx; } mwd_scan_info;
int  mwd_scan(const char *file, const mld_floor *floor, const mld_opts *o, const char *const *libs, int nlib,
              mwd_collisions *out, mwd_scan_info *info);

/* An operand as the script reader takes it back, as mwd_print writes each library: malloc'd, NULL out of memory. */
char *mwd_quote(const char *s);

/* `weak-def announce-colliding`: mwd_collide's rows for one thin 64-bit
 * slice, saying on stderr which library has no slice matching it. */
int  mwd_colliding(const char *prog_label, const uint8_t *slice, size_t size,
                   const mwd_library *libraries, int nlib, mwd_collisions *out);

/* The TSV rows, then, if any is unannounced, a blank line and one
 * `weak-def announce-colliding` statement naming every library in the rows,
 * sorted, quoted where the script reader needs it. 1 when something is
 * unannounced, 0 when nothing is, -1 out of memory. */
int  mwd_print(const mwd_collisions *c, FILE *out);

#endif
