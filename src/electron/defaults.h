#ifndef DRYDOCK_ELECTRON_DEFAULTS_H
#define DRYDOCK_ELECTRON_DEFAULTS_H
#include "electron/content.h"
#include <jansson.h>

typedef enum { ED_OK, ED_NO_ROW, ED_UNKNOWN_NAME, ED_INVALID, ED_NOMEM } ed_result;
/* One combination against the publisher-validated defaults table. GIVEN
 * contains explicit values including JSON null. UNKNOWN lists explicit
 * names whose values are unresolved. Omit unset names from both. Missing
 * enable_sandbox or session_preloads in APP means unresolved. On success
 * OUT owns a new effective object with unresolved fields omitted, including
 * derived partition and remote if unknown. Failure leaves OUT null. */
ed_result ed_effective(const ec_content *content, const char *version,
                       const json_t *given, const json_t *unknown, const json_t *app, json_t **out);
#endif
