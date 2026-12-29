/* inventory.h -- every member of a verdict's INPUTs, walked once, and the bytes a check reads staged into one
 * private temporary directory, $TMPDIR/drydock-verdict.XXXXXX.
 *
 * A staged file is named for its member's index, mN (and mNh for a fat file's x86_64h slice), never for its path:
 * no name's length, case or shape can change what is staged, on any host. Staged are x86_64 Mach-O images (a fat
 * file as its x86_64 slice, thin, or its x86_64h slice when that is its only x86 slice), *.plist, *.nib, what a
 * *.storyboardc holds, and Assets.car. Directories and links are not staged; the tree is the members' addresses.
 * An image with chained fixups is staged as its classic lowering (drydock-macho-rewrite's `fixups set classic`); one
 * whose load commands are malformed, or whose lowering is refused, is not staged at all, so no check reads it.
 *
 * A root is an INPUT directory, a single-file INPUT, or a zip, jar or ASAR: what an address inside it is relative
 * to. When two INPUTs have the same name, each such INPUT's addresses start with "#N:", N its position among the
 * INPUTs, counting from 1. */
#ifndef DRYDOCK_VERDICT_INVENTORY_H
#define DRYDOCK_VERDICT_INVENTORY_H

#include <stddef.h>
#include <stdint.h>

#include "walk.h"

/* What staging learned of one image: the x86_64 one staged as `staged`, or the x86_64h one as `staged_h`. */
typedef struct {
    int lowered;              /* the staged copy is the classic lowering of a chained image */
    int exports_trie_only;    /* as found: an LC_DYLD_EXPORTS_TRIE, and no LC_DYLD_INFO[_ONLY] export trie */
    const char *unread_check; /* "format" or "chained-fixups": nothing staged, as that check found it unreadable */
    char *unread_why;
    uint8_t *found_lcs;       /* a lowered image's header and load commands as found, which the floor reads */
    size_t nfound_lcs;
    char *graph_copy;         /* an image unread for its chained fixups: host path of a copy holding its header and
                               * load commands, zero beyond them, as long as it is, read for its load graph alone */
} vd_image;
typedef struct {
    char *address; mw_kind kind; uint64_t size; unsigned char sha256[32];
    char *problem, *link_target;
    unsigned link_hops;    /* as mw_member's */
    char *staged;          /* host path of its staged copy, or NULL when its kind needs none */
    uint32_t filetype;     /* MH_* of the image staged (the x86_64 slice of a fat file), else 0 */
    vd_image img[2];       /* the image of `staged` and of `staged_h` */
    size_t root;
    char *staged_h;        /* host path of a fat file's x86_64h slice, when it also has an x86_64 one, or NULL */
    size_t input;          /* the INPUT it is in */
    size_t parent;         /* the fat, ar, zip or ASAR member it is in, or VD_NONE */
    uint32_t cputype, cpusubtype;   /* a thin Mach-O's or a slice's header, else 0 */
    int in_ar;             /* in a static archive, at any depth of fat files */
    int x86_64h;           /* a slice, or a thin image, whose cpusubtype is x86_64h */
    size_t electron;       /* in an Electron app's runtime: the length of the app's address, its prefix; else 0 */
    int only_electron;     /* VD_EL_YES for the runtime, each image that only it reaches, and every member of such an
                            * image's framework when no image that stays is in it (as cite() decides); VD_EL_UNKNOWN
                            * for what the runtime reaches when the graph cannot be trusted; else 0 */
} vd_member;
enum { VD_EL_NO = 0, VD_EL_YES = 1, VD_EL_UNKNOWN = 2 };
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
#define VD_ALSO_STOP (-6)
typedef struct {
    const char *tool;                 /* tool name in stderr messages; NULL for "drydock-verdict" */
    int electron_left_out;            /* stage Electron runtime images by their load commands alone */
    mw_visit also; void *also_ctx;    /* sees each member of the walk before the inventory does; NULL for none */
    mw_replacement *replace; size_t nreplace;
} vd_inventory_opts;
int  vd_inventory_build_opts(const char *const *inputs, int n, const mw_limits *lim, const vd_inventory_opts *o,
                             vd_inventory *out); /* MW_OK, MW_UNREADABLE, MW_NOMEM, VD_STAGE_FAIL, or VD_ALSO_STOP */
int  vd_inventory_build(const char *const *inputs, int n, const mw_limits *lim, vd_inventory *out); /* MW_OK, MW_UNREADABLE, MW_NOMEM, VD_STAGE_FAIL */
/* A staged path's address: its member's, except that a fat file's staged x86_64 slice is ADDRESS!x86_64 when it also
 * has an x86_64h one, and its staged_h ADDRESS!x86_64h. NULL for a path that is not staged. */
const char *vd_address_of(const vd_inventory *inv, const char *host_path, char *buf, size_t bufsz);
/* The same for member MI's image H (0: `staged`, 1: `staged_h`), staged or unread. NULL when it does not fit. */
const char *vd_image_address(const vd_inventory *inv, size_t mi, int h, char *buf, size_t bufsz);
void vd_inventory_free(vd_inventory *inv);   /* removes the stage */
/* "dsym" or "kext" for an address inside a .dSYM or .kext bundle, which 10.9's dyld never loads, else NULL. */
const char *vd_bundle_out_of_scope(const char *address);
/* An Electron app is a bundle B holding B/Contents/Frameworks/Electron Framework.framework; its runtime is that
 * framework and each B/Contents/Frameworks/<* Helper*.app> beside it. vd_inventory_build sets each member's
 * `electron` from it. */
#define VD_ELECTRON_FRAMEWORK "/Contents/Frameworks/Electron Framework.framework"
/* The length of B when ADDRESS is in the runtime of an Electron app B, one of the N addresses BUNDLES; else 0. */
size_t vd_electron_runtime(const char *address, char *const *bundles, size_t n);
/* What the members check reads member MI as, a staged member and not a directory or link: Info.plist (as
 * vd_info_plist_entry finds it), Assets.car, or a part of a nib (a file whose name ends .nib, or one inside a
 * directory whose name does, within its root). */
enum { VD_RES_NONE, VD_RES_PLIST, VD_RES_CAR, VD_RES_NIB };
int vd_resource_kind(const vd_inventory *inv, size_t mi);
/* Whether member MI, not a directory, is a plist 10.9 may read as its directory's Info.plist: named Info.plist or
 * Info-macos.plist, which 10.9.5 read in its place, in any ASCII case, since a zip can hold names that differ only so
 * and which one an extraction keeps depends on their order. It may be a link. Every one is judged. */
int vd_info_plist_entry(const vd_inventory *inv, size_t mi);

/* The directory to walk INPUT from (NULL: here) and its name, the root address: INPUT's last component, or for one
 * that is "." or "..", its real directory's name; "/" for the filesystem root. Both point into *buf, to be freed.
 * 0, 1 when INPUT cannot be resolved, -1 out of memory. */
int vd_split_input(const char *input, char **buf, const char **dir, const char **name);

#endif
