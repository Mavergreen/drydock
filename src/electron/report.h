/* report.h -- what analysis found, as findings, a summary and canonical JSON. */
#ifndef DRYDOCK_ELECTRON_REPORT_H
#define DRYDOCK_ELECTRON_REPORT_H

#include "electron/framework.h"
#include "electron/addon.h"
#include "electron/payload.h"
#include "electron/javascript.h"
#include "electron/tree.h"

#include <stdio.h>

typedef enum { EA_SUPPORTED, EA_WILL_ADAPT, EA_UNSUPPORTED, EA_UNRESOLVED, EA_NOTE } ea_outcome;
typedef struct { ea_outcome outcome; char *code, *place, *id, *why; } ea_finding;
typedef struct { size_t member; const char *reason; } ea_removal;
typedef struct { size_t member; char *text; } ea_evidence;
typedef struct { size_t member; const char *kind; en_addon addon; ea_outcome outcome; } ea_native;

typedef struct {
    const char *tool;
    char *name;             /* the app's folder */
    et_tree tree;
    ef_info framework;
    ep_payload payload;
    ej_inventory javascript_sources;
    char *identifier, *version, *executable;    /* NULL when not known, or not of the receipt's form */
    ea_evidence evidence[3];
    size_t nevidence;
    ea_removal *removed;    /* by path */
    size_t nremoved, cap_removed;
    ea_native *native;
    size_t nnative, cap_native;
    ea_finding *f;
    size_t nf, cap_f;
    size_t javascript;
    struct json_t *static_analysis; /* optional, owned, never establishes graph closure */
    mw_replacement *replaced; /* borrowed from ea_opts through report writing */
    size_t nreplaced;
} ea_report;

/* One finding: CODE is a string literal, PLACE the converted bundle's path or "" for the app, ID an inventory id or
 * NULL, and WHY one or more sentences for people. 0, or -1 out of memory. */
#ifdef __GNUC__
__attribute__((format(printf, 6, 7)))
#endif
int ea_add(ea_report *r, ea_outcome o, const char *code, const char *place, const char *id, const char *why, ...);

/* RFC 8785 bytes, malloc'd. 0, or -1 out of memory. Both expect findings in ea_sort's order. */
void ea_sort(ea_report *r);
int  ea_json(const ea_report *r, uint8_t **out, size_t *n);
/* Completed analysis only. Open coverage is itself an unresolved
 * finding, even when the summary omits it from the problem count. */
int ea_strict_blocked(const ea_report *r);
void ea_summary(const ea_report *r, FILE *out);
void ea_free(ea_report *r);

#endif
