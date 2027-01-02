/* analyze.h -- what an Electron app is, and what stands in the way of converting it. */
#ifndef DRYDOCK_ELECTRON_ANALYZE_H
#define DRYDOCK_ELECTRON_ANALYZE_H

#include "electron/report.h"

typedef struct {
    const char *app; const ec_content *content; const char *tool;
    mw_replacement *replace; size_t nreplace;
    const char *oxc_gate; /* optional absolute path to a trusted static parser */
} ea_opts;

/* 0, or 4 with the reason on stderr. ea_free takes R either way. */
int ea_analyze(const ea_opts *o, ea_report *r);

#endif
