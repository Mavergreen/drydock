#ifndef DRYDOCK_ELECTRON_APP_RECORDS_H
#define DRYDOCK_ELECTRON_APP_RECORDS_H
#include "electron/framework.h"
#include <jansson.h>

/* Original framework fuses in matcher order. JSON null for unknown,
 * [] for a known release without fuses, C NULL on error. */
json_t *ear_original_fuses(const ec_content *content, const ef_info *framework);

/* G1. New JSON references. JSON null means an unresolved item, C NULL
 * means an error. Inputs borrowed. Never infer absence from partial scans. */
typedef enum { EAR_UNKNOWN, EAR_BUILTIN, EAR_CUSTOM } ear_origin;
/* Diagnostic spelling of a whole request, independent of scheme origin.
 * Never supply this directly to the app matcher. */
json_t *ear_requested_privileges(const json_t *enabled);
/* One complete registration. Supply unique enabled names only after
 * resolving all writes. Pass NULL for an unknown set. For 4.x, union
 * registrations of the same scheme before forming its item. */
json_t *ear_scheme(ear_origin origin, const json_t *enabled);
/* Strings after conversion by the caller. NULL value means unread,
 * JSON null means no argument, and an empty string is a known empty value. */
json_t *ear_switch(const json_t *name, const json_t *value);
/* One converted appendArgument token. JSON false means an ordinary
 * argument to omit from switches. JSON null means unknown. */
json_t *ear_argument(const json_t *token);
/* Convert collected string items to an ordered set for the matcher.
 * Retain one unresolved marker if coverage is incomplete or any item is
 * unresolved. Provenance and source locations remain with the caller. */
json_t *ear_record(const json_t *items, int complete);
/* Evidence over the entire app. A definite occurrence proves presence.
 * Only exhaustive coverage with no possible occurrence proves absence.
 * Count only frame preloads here. Unknown registration type is possible.
 * Service-worker registrations require their own capability finding. */
typedef struct { int definite, possible, complete; } ear_presence;
/* Borrowed items in ear_record format. NULL items means unexamined. */
typedef struct { const json_t *items; int complete; } ear_list;
typedef struct {
    ear_presence enable_sandbox, remote_package, session_preloads;
    ear_presence web_contents_created, will_attach_webview;
    /* Sorted original fuse states, exactly once per fuse. NULL if unread. */
    const json_t *fuses;
    ear_list scheme_privileges, switches;
} ear_facts;

/* New internal app object for defaults and matching. Omitted keys are
 * unknown. This partial representation cannot be used as a receipt. */
json_t *ear_app(const ec_content *content, const char *version, const ear_facts *facts);
#endif
