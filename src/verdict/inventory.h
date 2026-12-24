/* inventory.h -- every member of a verdict's INPUTs, walked once, and the members a check reads staged into one
 * private temporary tree: $TMPDIR/drydock-verdict.XXXXXX/rN/<path inside its root>, one directory per root.
 *
 * A root is an INPUT directory, a single-file INPUT, or a zip, jar or ASAR. Staged are x86_64 Mach-O images (a fat file
 * as its x86_64 slice, thin), links (as relative symlinks to a target in the same root), Info.plist, *.nib,
 * what a *.storyboardc holds, and Assets.car. When a fat member holds both an x86_64 and an x86_64h slice, its root gets a
 * twin, rN.h, where that member is its x86_64h slice and every other member is as in rN. */
#ifndef DRYDOCK_VERDICT_INVENTORY_H
#define DRYDOCK_VERDICT_INVENTORY_H

#include <stddef.h>
#include <stdint.h>

#include "walk.h"

typedef struct {
    char *address; mw_kind kind; uint64_t size; unsigned char sha256[32];
    char *problem, *link_target;
    char *staged;          /* host path of its staged copy, or NULL when its kind needs none */
    uint32_t filetype;     /* MH_* of the image staged (the x86_64 slice of a fat file), else 0 */
    int lowered;           /* 1 when `staged` holds the classic lowering of a chained image */
    size_t root;
    char *staged_h;        /* host path of its x86_64h slice in the root's twin, or NULL */
    size_t input;          /* the INPUT it is in */
    size_t parent;         /* the fat, ar, zip or ASAR member it is in, or VD_NONE */
    uint32_t cputype, cpusubtype;   /* a thin Mach-O's or a slice's header, else 0 */
    int in_ar;             /* in a static archive, at any depth of fat files */
    int x86_64h;           /* a slice, or a thin image, whose cpusubtype is x86_64h */
} vd_member;
#define VD_NONE ((size_t)-1)
typedef struct {
    char *stage_dir;       /* this root as a directory */
    char *address_prefix;  /* what a path inside it is addressed after: "in/", "x.zip!", or "" for a single file */
    char *address;         /* the root's own address, or NULL for a single-file INPUT */
    size_t twin;           /* the rN.h of rN, or rN of rN.h; VD_NONE without one */
    int h;                 /* 1 for an rN.h */
} vd_root;
typedef struct { vd_member *m; size_t n; vd_root *roots; size_t nroots; char *stage;
                 size_t *inputs; size_t ninputs;   /* each INPUT's own member */
                 size_t bad_input;   /* the INPUT vd_inventory_build could not read */
                 void *index; } vd_inventory;
#define VD_STAGE_FAIL (-5)
int  vd_inventory_build(const char *const *inputs, int n, const mw_limits *lim, vd_inventory *out); /* MW_OK, MW_UNREADABLE, MW_NOMEM, VD_STAGE_FAIL */
const char *vd_address_of(const vd_inventory *inv, const char *host_path, char *buf, size_t bufsz); /* NULL outside every root */
/* 0 when a finding at HOST_PATH is not kept: a path in an rN.h at a member with no x86_64h slice of its own. */
int  vd_keep(const vd_inventory *inv, const char *host_path);
void vd_inventory_free(vd_inventory *inv);   /* removes the stage */
/* "dsym" or "kext" for an address inside a .dSYM or .kext bundle, which 10.9's dyld never loads, else NULL. */
const char *vd_bundle_out_of_scope(const char *address);

/* The directory to walk INPUT from (NULL: here) and its name, the root address: INPUT's last component, or for one
 * that is "." or "..", its real directory's name; "/" for the filesystem root. Both point into *buf, to be freed.
 * 0, 1 when INPUT cannot be resolved, -1 out of memory. */
int vd_split_input(const char *input, char **buf, const char **dir, const char **name);

#endif
