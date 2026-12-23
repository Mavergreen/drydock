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
} walker;

/* Gives a member's bytes just before it is visited: *p and *n, and *owned
 * when they were allocated (freed straight after the visit), or *problem.
 * Returns 0, or MW_NOMEM. */
typedef int (*mwi_load)(walker *w, void *arg, const uint8_t **p, size_t *n, uint8_t **owned, const char **problem);

/* One member of a container, before it is visited: its NFC name, its bytes
 * (a view into the container's, or a loader's), and any problem decided by
 * its name. */
typedef struct {
    char *name;
    const char *problem;
    const uint8_t *p;       /* NULL with load set, or when there are no bytes; n is then the declared size */
    size_t n;
    size_t order;
    int is_slice, is_dir;
    mwi_load load;
    void *arg;
} mw_child;

int mwi_emit(walker *w, mw_member *m);
int mwi_walk_bytes(walker *w, const char *addr, const uint8_t *p, size_t n, unsigned depth);
int mwi_walk_children(walker *w, const char *parent, mw_child *kids, size_t k, unsigned depth);
char *mwi_nfc_name(const char *raw, size_t len, const char **problem);

int mwi_is_zip(const uint8_t *p, size_t n);
int mwi_open_zip(walker *w, const char *addr, const uint8_t *p, size_t n, unsigned depth, mw_member *m);

#endif /* DRYDOCK_WALK_INT_H */
