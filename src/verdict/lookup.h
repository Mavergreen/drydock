/* lookup.h -- loads resolved by name within the input, over the inventory, for mld_opts.lookup.
 *
 * A member's name is "/R/PATH": R the index of its root, PATH its path inside that root, each '!!' of its address
 * a '!'. A name is resolved a component at a time over the walk's members: '..' drops the last component resolved,
 * a link is followed by the address the walk gave its target, and the end must be a member. Names match bytewise;
 * failing that, one ASCII case-insensitive match is taken, and is said. Nothing is read from the host by name. */
#ifndef DRYDOCK_VERDICT_LOOKUP_H
#define DRYDOCK_VERDICT_LOOKUP_H

#include <stddef.h>

#include "inventory.h"

typedef struct vd_lookup vd_lookup;
int  vd_lookup_new(const vd_inventory *inv, vd_lookup **out);   /* 0, or -1 out of memory */
void vd_lookup_free(vd_lookup *l);
/* Member MI's name, malloc'd; NULL out of memory, or for a member no name reaches (a slice, an archive's member). */
char *vd_lookup_name(const vd_lookup *l, size_t mi);
/* The image member MI's own name is found as: its x86_64h copy when H, else its x86_64 one. */
void vd_lookup_top(vd_lookup *l, size_t mi, int h);
/* From now on, an image staging could not lower for its chained fixups is found as its graph copy, which holds its
 * load commands alone: for mld_resolve_opts, never for a read of its symbols. */
void vd_lookup_graph(vd_lookup *l);
/* mld_opts.lookup over a vd_lookup. An outside or cycle that stopped at a link names it as '/' and its address. */
int  vd_lookup_fn(void *ctx, const char *name, char **file);
/* What NAME, once asked, resolved to: 1 with *mi the member it ended at (VD_NONE when none) and *folded whether a
 * component matched only case-insensitively; 0 for a name never asked. */
int  vd_lookup_seen(const vd_lookup *l, const char *name, size_t *mi, int *folded);

#endif
