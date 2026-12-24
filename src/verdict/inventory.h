/* inventory.h -- every member of a verdict's INPUTs, walked once, and the bytes a check reads staged into one
 * private temporary directory, $TMPDIR/drydock-verdict.XXXXXX.
 *
 * A staged file is named for its member's index, mN (and mNh for a fat file's x86_64h slice), never for its path:
 * no name's length, case or shape can change what is staged, on any host. Staged are x86_64 Mach-O images (a fat
 * file as its x86_64 slice, thin, or its x86_64h slice when that is its only x86 slice), Info.plist, *.nib, what a
 * *.storyboardc holds, and Assets.car. Directories and links are not staged; the tree is the members' addresses.
 *
 * A root is an INPUT directory, a single-file INPUT, or a zip, jar or ASAR: what an address inside it is relative
 * to. When two INPUTs have the same name, each such INPUT's addresses start with "#N:", N its position among the
 * INPUTs, counting from 1. */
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
    char *staged_h;        /* host path of a fat file's x86_64h slice, when it also has an x86_64 one, or NULL */
    size_t input;          /* the INPUT it is in */
    size_t parent;         /* the fat, ar, zip or ASAR member it is in, or VD_NONE */
    uint32_t cputype, cpusubtype;   /* a thin Mach-O's or a slice's header, else 0 */
    int in_ar;             /* in a static archive, at any depth of fat files */
    int x86_64h;           /* a slice, or a thin image, whose cpusubtype is x86_64h */
} vd_member;
#define VD_NONE ((size_t)-1)
typedef struct {
    char *address_prefix;  /* what a path inside it is addressed after: "in/", "x.zip!", or "" for a single file */
    char *address;         /* the root's own address, or NULL for a single-file INPUT */
} vd_root;
typedef struct { vd_member *m; size_t n; vd_root *roots; size_t nroots; char *stage;
                 size_t *inputs; size_t ninputs;   /* each INPUT's own member */
                 size_t bad_input;   /* the INPUT vd_inventory_build could not read */
                 void *index; } vd_inventory;
#define VD_STAGE_FAIL (-5)
int  vd_inventory_build(const char *const *inputs, int n, const mw_limits *lim, vd_inventory *out); /* MW_OK, MW_UNREADABLE, MW_NOMEM, VD_STAGE_FAIL */
/* A staged path's address: its member's, except that a fat file's staged x86_64 slice is ADDRESS!x86_64 when it also
 * has an x86_64h one, and its staged_h ADDRESS!x86_64h. NULL for a path that is not staged. */
const char *vd_address_of(const vd_inventory *inv, const char *host_path, char *buf, size_t bufsz);
void vd_inventory_free(vd_inventory *inv);   /* removes the stage */
/* "dsym" or "kext" for an address inside a .dSYM or .kext bundle, which 10.9's dyld never loads, else NULL. */
const char *vd_bundle_out_of_scope(const char *address);

/* The directory to walk INPUT from (NULL: here) and its name, the root address: INPUT's last component, or for one
 * that is "." or "..", its real directory's name; "/" for the filesystem root. Both point into *buf, to be freed.
 * 0, 1 when INPUT cannot be resolved, -1 out of memory. */
int vd_split_input(const char *input, char **buf, const char **dir, const char **name);

#endif
