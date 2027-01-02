#ifndef DRYDOCK_ELECTRON_MAIN_GRAPH_H
#define DRYDOCK_ELECTRON_MAIN_GRAPH_H
#include "electron/report.h"
#include <jansson.h>

/* New JSON object. Only a verified main snapshot can produce loader sites.
 * The graph remains open and no destination is promoted to a known source. */
json_t *emg_unknown(const char *status);
json_t *emg_ingest(ea_report *report, const ej_source *src, const ej_loaded *input,
                   const char *wire, size_t len, int code, size_t remaining);
#endif
