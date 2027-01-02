#ifndef DRYDOCK_ELECTRON_WINDOW_EVIDENCE_H
#define DRYDOCK_ELECTRON_WINDOW_EVIDENCE_H
#include "electron/content.h"
#include <jansson.h>

/* Use only with validated BrowserWindow syntax and the exact parser input.
 * REMAINING counts raw UTF-8 bytes available for strings across all sites.
 * Return an owned projection of the written options, never a receipt. */
json_t *ewe_window(const ec_content *content, const char *version,
                   json_t *options, const unsigned char *bytes, size_t *remaining);
/* Only writes in the initial Object.assign target. A later source may
 * replace its webPreferences wholesale. No defaults or final values. */
json_t *ewe_initial(json_t *options, const unsigned char *bytes, size_t *remaining);
#endif
