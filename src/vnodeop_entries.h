/* vnodeop_entries.h -- the vnode-op entries for one descriptor, by vnodeop replace's rules (vnodeop.c). */
#ifndef DRYDOCK_VNODEOP_ENTRIES_H
#define DRYDOCK_VNODEOP_ENTRIES_H

#include <stddef.h>
#include <stdint.h>

/* One 16-byte {desc, impl} entry. addr: its address; off: its file offset. impl: the implementation quad's value;
 * impl_rel_at: the file offset of the one relocation at the implementation slot. impl_ok: that relocation is a
 * local (non-extern) UNSIGNED quad, and impl is nonzero and inside a __TEXT section with S_ATTR_PURE_INSTRUCTIONS. */
typedef struct { uint64_t addr; size_t off; uint64_t impl; size_t impl_rel_at; int impl_ok; } mvn_entry;

/* Every entry whose descriptor slot holds the only relocation there, an external UNSIGNED quad naming `desc`, in a
 * table running to a {NULL, NULL} terminator: MVN_OK with *out malloc'd (the caller frees it) and *n set; otherwise
 * an MVN_* code (vnodeop.h), MVN_UNMATCHED when no symbol is named desc, MVN_UNREFERENCED when no entry is. */
int mvn_find_entries(const uint8_t *buf, size_t size, const char *desc, mvn_entry **out, size_t *n);

#endif
