#ifndef DRYDOCK_SHA256HEX_H
#define DRYDOCK_SHA256HEX_H

#include <stddef.h>

/* Writes the lowercase hex SHA-256 of n bytes, then a NUL. */
void dd_sha256_hex(const void *buf, size_t n, char out[65]);

#endif
