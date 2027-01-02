/* Ordered own keys of a window creation or its webPreferences (grammar F8). */
#ifndef DRYDOCK_ELECTRON_OPTIONS_H
#define DRYDOCK_ELECTRON_OPTIONS_H
#include <stddef.h>

/* Source order. Use decoded UTF-8 bytes with explicit lengths. NULL represents
 * an unknown set of keys (including a spread or an unresolved computed key).
 * Expand known spreads before lookup. Handle prototype effects separately. */
typedef struct { const char *bytes; size_t length; } eo_key;
typedef enum { EO_UNRESOLVED, EO_MISSING, EO_WRITTEN } eo_state;
typedef struct {
    eo_state state;
    size_t index;      /* only for EO_WRITTEN */
    int unknown_keys;  /* independent of this key, blocks a complete record */
} eo_slot;

/* NAME is a NUL-terminated preference or option name. EO_WRITTEN locates the
 * final definition only. Its value can still be unresolved (e.g. an accessor).
 * EO_MISSING concerns own keys alone and never supplies a default. */
eo_slot eo_lookup(const eo_key *keys, size_t n, int truncated, const char *name);

/* Each choice is a source position, each branch one possible ordered list
 * of keys written there. A plain property has one branch and one key.
 * An empty spread has one branch with zero keys. An opaque spread has one
 * branch with a NULL key. Keep correlated writes in the same branch. */
typedef struct { const eo_key *keys; size_t count; } eo_branch;
typedef struct { const eo_branch *branches; size_t count; } eo_choice;
typedef struct {
    eo_state state;
    int unknown_keys;
    size_t choice, branch, key; /* source coordinates only for EO_WRITTEN */
} eo_write;

#define EO_MAX_COMBINATIONS 4096
/* Independent choices form a Cartesian product, rightmost varying fastest.
 * Query multiple names on the same input to align results by combination.
 * Return zero for unresolved expansion (truncation, invalid input, or
 * insufficient capacity), leaving OUT untouched. Never use a partial set. */
size_t eo_writes(const eo_choice *choices, size_t n, int truncated, const char *name,
                 eo_write *out, size_t capacity);
#endif
