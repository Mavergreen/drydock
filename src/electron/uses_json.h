#ifndef ELECTRON_USES_JSON_H
#define ELECTRON_USES_JSON_H

#include <jansson.h>

/* Returns an owned --uses envelope (including well-formed failure statuses)
 * or NULL for a protocol error. bytes must be the exact parser input. */
json_t *euj_parse(const char *buf, size_t len, int code, const unsigned char *bytes, size_t size,
                  const char *mode);

#endif
