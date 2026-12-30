#ifndef DRYDOCK_WALK_H
#define DRYDOCK_WALK_H
/*
 * mw_ -- a read-only walk over a file or directory and every member nested
 * in it, each visited once at one stable address.
 *
 * A container is visited before its members; members in bytewise order of
 * their NFC names. Symlinks are reported, never followed. Kind is decided by
 * content, never by name. Nesting depth counts from the input at 0; a
 * container deeper than max_depth is visited but not opened. Limits are
 * per input; a member over one is visited with a problem.
 */
#include <stddef.h>
#include <stdint.h>

typedef enum { MW_DIR, MW_LINK, MW_MACHO, MW_FAT, MW_SLICE, MW_AR, MW_ZIP, MW_ASAR, MW_OPAQUE } mw_kind;
typedef struct {
    const char    *address;      /* spec § Addresses */
    mw_kind        kind;
    uint64_t       size;         /* uncompressed bytes; 0 for MW_DIR */
    unsigned char  sha256[32];   /* of the member's bytes; zero for MW_DIR */
    const uint8_t *data;         /* the bytes, valid during the callback; NULL for MW_DIR/MW_LINK */
    const char    *link_target;  /* MW_LINK: the target's address, or NULL if it leaves the root */
    const char    *problem;      /* NULL, or why it was not examined (and its children not visited) */
    unsigned       link_hops;    /* MW_LINK with a target: the links the kernel crosses from it to link_target,
                                  * itself included (never printed) */
    int            mode;         /* 0755 when any executable bit is set, else 0644; -1 where the container has none,
                                  * for a slice, and for every MW_LINK */
    const char    *link_text;    /* MW_LINK: the link's own text, NUL-terminated. NULL for any other kind, when the
                                  * text holds a NUL, when a zip's is longer than 65535 bytes, and when a problem
                                  * kept it from being read: a directory's link with a bad or duplicate name, or
                                  * one that cannot be read; a zip's whose bytes fail to load */
    int            unpacked;     /* an ASAR's entry marked unpacked */
    uint64_t       asar_offset;   /* packed entry's offset from its archive's data start */
    uint64_t       asar_data_start; /* archive data's offset from the archive's first byte */
    uint64_t       asar_declared_size; /* entry size in the ASAR index, before an unpacked load */
    const char    *raw_name;     /* the last component as the container spells it; NULL when it holds a NUL */
} mw_member;
typedef struct { unsigned max_depth; uint64_t max_members, max_member_bytes, max_total_bytes; unsigned max_ratio; } mw_limits;
extern const mw_limits MW_DEFAULT_LIMITS;            /* 8; 1000000; 4 GiB; 64 GiB; 1000 */
typedef int (*mw_visit)(const mw_member *m, void *ctx);   /* nonzero stops the walk and is returned */
typedef int (*mw_alias_equal)(const char *actual, const char *wanted, void *ctx); /* 1 same, 0 different, -1 OOM */
typedef struct {
    const char *address, *file;
    int used, original_present; /* start at zero; counts accumulate across walks */
    size_t alias_used;
    unsigned char original_sha256[32], replacement_sha256[32];
    mw_alias_equal alias_equal; void *alias_ctx; /* optional physical unpacked name equivalence */
} mw_replacement;
#define MW_OK 0
#define MW_UNREADABLE (-2)                            /* the input itself */
#define MW_NOMEM (-3)
#define MW_MAX_LINKS 32                               /* link hops followed before a chain is given up on */
int mw_walk(const char *input, const mw_limits *lim, mw_visit visit, void *ctx);
int mw_walk_replacing(const char *input, const mw_limits *lim, mw_replacement *r, size_t n,
                      mw_visit visit, void *ctx);
const char *mw_kind_name(mw_kind k);                  /* "dir","link","macho","fat","slice","ar","zip","asar","opaque" */

#endif /* DRYDOCK_WALK_H */
