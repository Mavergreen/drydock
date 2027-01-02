#ifndef DRYDOCK_ELECTRON_CLASSES_H
#define DRYDOCK_ELECTRON_CLASSES_H
#include "electron/content.h"
#include <jansson.h>

/* N1/N3, before matching effective values. Neither uncovered kind nor
 * missing fixture coverage is the explicit always_refused exemption.
 * NEEDS_MATCH makes no support claim. */
typedef enum {
    ECL_INVALID, ECL_NO_CLASS, ECL_NO_FIXTURES, ECL_REFUSED, ECL_NEEDS_MATCH
} ecl_result;

ecl_result ecl_gate(const ec_content *content, const char *kind);
/* Coverage and refusal eligibility only. Other publisher invariants,
 * including disjointness, must already be validated. */
ecl_result ecl_from_tables(const json_t *classes, const json_t *inventory, const char *kind);
int ecl_enforces(const json_t *cls, const char *kind);
#endif
