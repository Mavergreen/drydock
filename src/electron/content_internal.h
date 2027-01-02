#ifndef DRYDOCK_ELECTRON_CONTENT_INTERNAL_H
#define DRYDOCK_ELECTRON_CONTENT_INTERNAL_H
#include "electron/content.h"
#include <jansson.h>
/* Borrowed, pinned tables. They live until ec_free. */
const json_t *ec_inventory_json(const ec_content *content);
const json_t *ec_aliases_json(const ec_content *content);
const json_t *ec_classes_json(const ec_content *content);
const json_t *ec_defaults_json(const ec_content *content);
const json_t *ec_preferences_json(const ec_content *content);
const json_t *ed_version_row(const ec_content *content, const char *version);
#endif
