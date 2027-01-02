/* content.h -- Recaulk's pinned interface content (reference/electron/), checked whole and then asked. */
#ifndef DRYDOCK_ELECTRON_CONTENT_H
#define DRYDOCK_ELECTRON_CONTENT_H

#include <stddef.h>

typedef struct ec_content ec_content;
/* A file's path below the content's directory, and its SHA-256 in lowercase hex. */
typedef struct { const char *name, *sha256; } ec_digest;

/* Reads DIR, which must hold exactly the files of DIGESTS (a program's is ec_digests, in content_digests.h).
 * .DS_Store and ._ files beside them are passed over. 0; 1 refused, WHY set and naming the file; -1 out of memory,
 * but not when it is Jansson that runs out: that can refuse a sound file, crash, or go unnoticed.
 * The pointers that the functions below return live until ec_free. */
int  ec_open(const char *dir, const ec_digest *digests, size_t ndigests, ec_content **out, char *why, size_t whysz);
void ec_free(ec_content *c);

typedef struct { int interface, content; const char *sha256; } ec_about;
/* content.json's I and C, and its SHA-256. */
ec_about ec_describe(const ec_content *c);

/* ELECTRON_VERSION is one of inventory.json's releases. */
int  ec_release_known(const ec_content *c, const char *electron_version);
int  ec_has_id(const ec_content *c, const char *inventory_id);

typedef enum {
    EC_INV_INVALID_VERSION, EC_INV_OUT_OF_RANGE, EC_INV_ABSENT,
    EC_INV_UNAVAILABLE, EC_INV_UNVERIFIED, EC_INV_PARTIAL, EC_INV_FULL
} ec_inventory_status;
/* Check the version first. Between pinned releases use the earlier one's entry.
 * ABSENT means no entry for this id at this version. UNAVAILABLE is a recorded status. */
ec_inventory_status ec_inventory_lookup(const ec_content *c, const char *electron_version, const char *inventory_id);

typedef struct { int major, minor, modules, napi; const char *floor, *cxx_product; } ec_node;
/* requirements.json's node item for an app whose Node is of MAJOR: that major's, else the one with the highest major. */
const ec_node *ec_node_for(const ec_content *c, int major);
/* N, from ec_node_for, exports SYMBOL, a Mach-O name with its leading underscore. */
int  ec_node_exports(const ec_content *c, const ec_node *n, const char *symbol);

/* The fuses of version V in fuses.json5's order. NULL with *N 0 both before 12.0.0 and for a V that isn't a version,
 * so a caller checks V first. */
const char *const *ec_fuses(const ec_content *c, const char *v, size_t *n);
/* Below 0, 0 or above it, by SemVer precedence. Text that isn't MAJOR.MINOR.PATCH[-PRERELEASE] is before every
 * version, and equal to any other such text. */
int  ec_version_cmp(const char *a, const char *b);

#endif
