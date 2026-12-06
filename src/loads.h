/* loads.h -- a program's dylib loads, resolved as 10.9's dyld (dyld-239.5)
 * would, with system paths (/usr/lib/, /System/) read from --root or a floor
 * table, never from the host.
 *
 * A floor table is TSV; `#` lines are comments and the first line is
 * `drydock-floor 1`:
 *   os     VERSION BUILD ARCH
 *   image  PATH INSTALL_NAME MACHINERY(yes|no)
 *   dep    PATH KIND(load|weak|reexport|upward) NAME_AS_WRITTEN   (in load-command order)
 *   rpath  PATH RPATH_AS_WRITTEN
 *   alias  LINK_PATH TARGET_PATH
 */
#ifndef DRYDOCK_LOADS_H
#define DRYDOCK_LOADS_H

#include <stddef.h>
#include <stdint.h>

#define MLD_OK          0
#define MLD_MALFORMED (-1)
#define MLD_UNREADABLE (-2)

/* One row of the graph. status is found, floor, missing, unresolved or
 * no-slice; via is -, absolute, rpath:<LC_RPATH as written>, loader_path or
 * executable_path. Every pointer is valid for the duration of one call. */
typedef struct {
    int depth; const char *loader, *kind, *install_name, *path, *status, *via;
    int machinery;   /* 1 yes, 0 no, -1 unknown (missing, unresolved) */
} mld_row;

typedef struct mld_floor mld_floor;

int  mld_floor_open(const char *path, mld_floor **out);   /* 0, or MLD_MALFORMED with why on stderr */
void mld_floor_free(mld_floor *f);
int  mld_resolve(const char *file, const char *root, const mld_floor *floor,
                 void (*row)(const mld_row *, void *), void *ctx);   /* 0, MLD_MALFORMED, MLD_UNREADABLE */
int  mld_machinery(const uint8_t *buf, size_t size);    /* 1 when a defined symbol matches; -1 no readable x86_64 slice */
const char *mld_default_floor(char *out, size_t outlen); /* share/drydock/loads/reference/floor.tsv beside the real binary, or NULL */

#endif
