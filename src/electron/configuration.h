#ifndef DRYDOCK_ELECTRON_CONFIGURATION_H
#define DRYDOCK_ELECTRON_CONFIGURATION_H
#include "electron/content.h"
#include "electron/match.h"
#include "electron/options.h"

/* One concrete alternative. GIVEN holds explicit values, UNKNOWN an array
 * of names written with unknown values. Omit absent properties from both.
 * Missing fields in normalized handler and app records mean unknown. */
typedef struct { const json_t *given, *unknown, *handlers; } ecf_input;
typedef struct {
    const char *version, *kind;
    const json_t *app;
    const ecf_input *inputs;
    size_t count;
    int unknown_keys;
} ecf_site;

/* Classify one creation, after expansion and session/guest inheritance.
 * Inputs must cover every alternative. Class id borrowed from CONTENT.
 * This does not check app coverage or authorize conversion. */
ecm_answer ecf_classify(const ec_content *content, const ecf_site *site);

/* Ordered webPreferences after inheritance. Branches keep dependent
 * writes together. The callback borrows the coordinates of a winning
 * write and returns a borrowed value, or C NULL for an unknown value.
 * A JSON null is explicit. Never evaluate a getter to obtain a value.
 * UNKNOWN_KEYS includes uncertainty outside the preference object.
 * TRUNCATED means a suffix could still overwrite any key. */
typedef struct {
    const char *version, *kind;
    const json_t *app, *handlers;
    const eo_choice *choices;
    size_t count;
    int truncated, unknown_keys;
    const json_t *(*value)(void *context, const eo_write *write);
    void *context;
} ecf_ordered;
ecm_answer ecf_classify_ordered(const ec_content *content, const ecf_ordered *site);
#endif
