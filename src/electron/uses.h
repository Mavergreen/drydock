#ifndef DRYDOCK_ELECTRON_USES_H
#define DRYDOCK_ELECTRON_USES_H

#include "electron/report.h"

/* Analyze verified source snapshots without assigning new graph edges.
 * Results belong to report. Same fatal error conventions as ej_read_sources. */
int eu_scan(ea_report *report, const char *gate);

#endif
