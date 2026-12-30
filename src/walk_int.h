#ifndef DRYDOCK_WALK_INT_H
#define DRYDOCK_WALK_INT_H
/* Private to src/walk*.c: what a container kind needs to plug into the walk. */
#include <stddef.h>
#include <stdint.h>

#include "walk.h"

typedef struct {
    const mw_limits *lim;
    mw_visit visit;
    void *ctx;
    uint64_t members, bytes;
    int done;               /* the member-count limit was reached */
    const char *root;       /* the input's host path, when it is a directory */
    const char *root_addr;
    uint64_t link_scan;     /* directory entries still allowed to be scanned for link cycles */
    const char *file_host;  /* the host path of the file being walked at depth 0, when it is in a directory input */
    mw_replacement *replace;
    size_t nreplace;
    char **replace_alias;  /* physical X.unpacked address for a replaced unpacked ASAR entry */
} walker;

/* A mw_member's mode for a file whose st_mode is m. */
#define MWI_MODE(m) (((m) & 0111) ? 0755 : 0644)

/* Gives a member's bytes just before it is visited: *p and *n, and *owned
 * when they were allocated (freed straight after the visit), or *problem.
 * *mode is changed only when the bytes' source says more than the container.
 * Returns 0, or MW_NOMEM. */
typedef int (*mwi_load)(walker *w, void *arg, const uint8_t **p, size_t *n, uint8_t **owned, const char **problem, int *mode);

/* One member of a container, before it is visited: its NFC name, its bytes
 * (a view into the container's, or a loader's), and any problem decided by
 * its name. */
typedef struct {
    char *name;
    const char *problem;
    const uint8_t *p;       /* NULL with load set, or when there are no bytes; n is then the declared size */
    size_t n;
    size_t order;           /* the container's own order of members */
    const char *raw;        /* a directory entry's name bytes; NULL elsewhere */
    int is_slice, is_dir, is_link;
    const char *link_target;    /* is_link: the target's address, or NULL */
    mwi_load load;
    void *arg;
    int mode, unpacked;         /* as mw_member's */
    uint64_t asar_offset, asar_data_start, asar_declared_size; /* as mw_member's */
    const char *link_text;      /* as mw_member's */
    const char *spelled;        /* the last component as the container spells it; spelled_len bytes */
    size_t spelled_len;
} mw_child;

/* Narrows the path s[0..n) to its last component, trailing '/'s dropped. */
void mwi_last_component(const char **s, size_t *n);
int mwi_emit(walker *w, mw_member *m);
/* m holds the member's address and whatever its container says of it. */
int mwi_walk_bytes(walker *w, mw_member *m, const uint8_t *p, size_t n, unsigned depth);
int mwi_walk_children(walker *w, const char *parent, mw_child *kids, size_t k, unsigned depth);
char *mwi_nfc_name(const char *raw, size_t len, const char **problem);
char *mwi_addr_join(const char *parent, const char *sep, const char *name);
/* How file and inflated member bytes are allocated; a test points it at an allocator that fails. */
extern void *(*mwi_alloc)(size_t);
extern uint64_t mwi_scan_steps;        /* entries and links examined for link cycles; a test resets it */
extern int mwi_list_reversed;          /* a test lists each directory back to front before sorting it */
extern uint64_t mwi_link_budget;       /* how many a walk may examine; a test lowers it */
int mwi_read_all(int fd, uint64_t size, uint8_t **out, size_t *n);   /* 0, MW_NOMEM, or MW_UNREADABLE */

typedef struct { char **v; size_t n, cap; } mwi_pset;     /* a set of strings */
int mwi_pset_add(mwi_pset *s, const char *p);               /* 1 added, 0 present, -1 out of memory */
void mwi_pset_free(mwi_pset *s);
/* Judges each link kid that has no problem and a target (root-relative, lexical,
 * NFC): sets "link leaves the input", "too many links", "link cycle" or "link target is missing".
 * Returns 0 or MW_NOMEM. */
int mwi_judge_links(mw_child *kids, size_t k, char *const *target);

int mwi_is_zip(const uint8_t *p, size_t n);
int mwi_open_zip(walker *w, const char *addr, const uint8_t *p, size_t n, unsigned depth, mw_member *m);
int mwi_is_asar(const uint8_t *p, size_t n);
int mwi_open_asar(walker *w, const char *addr, const uint8_t *p, size_t n, unsigned depth, mw_member *m);

#endif /* DRYDOCK_WALK_INT_H */
