#ifndef DRYDOCK_ELECTRON_MATCH_H
#define DRYDOCK_ELECTRON_MATCH_H
#include <jansson.h>

/* Borrowed, normalized data after version-specific defaults and overrides.
 * Missing fields are unresolved, JSON null is a known null. In lists of
 * strings a null element denotes an unresolved item. Only the caller can
 * remove switches already proven to be checked by the runtime.
 * The plain record supplies each active isolation key's effective value without
 * explicit isolation settings. For an unresolved baseline use a missing
 * field in plain, retaining the key in isolation_names. */
typedef struct {
    const json_t *effective, *plain, *handlers;
} ecm_config;
typedef struct {
    const json_t *classes, *inventory;
    const char *kind;
    const json_t *app;
    const ecm_config *configs;
    size_t count;
    int unknown_keys;
    const json_t *isolation_names; /* array of active isolation names */
    /* Constrained names proven absent from the selected defaults row.
     * NULL if none. Never derive this from missing application values. */
    const json_t *inactive_names;
} ecm_site;
typedef enum { ECM_INVALID, ECM_REFUSED, ECM_UNSUPPORTED, ECM_UNRESOLVED, ECM_SUPPORTED, ECM_NO_DEFAULTS } ecm_outcome;
typedef struct { ecm_outcome outcome; const char *id; } ecm_answer;
/* Requires validated class definitions, typed records, and complete
 * alternatives. A supported class id is borrowed from the class table. */
ecm_answer ecm_match(const ecm_site *site);

/* Advisory per-class check against one known preference projection only.
 * Checks creations, active preferences in ROW, partition, remote, and a
 * known non-null preload. Never checks isolation baseline, app records,
 * handlers, unknown options, or fixture enforcement. Status is strictly
 * "excluded" or "possible" (never "supported"). Returns NULL if inputs
 * are absent or malformed. */
json_t *ecm_projection_fit(const json_t *classes, const json_t *row,
                           const char *kind, const json_t *projection);
#endif
