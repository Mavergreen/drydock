#ifndef DRYDOCK_ELECTRON_USES_RUNNER_H
#define DRYDOCK_ELECTRON_USES_RUNNER_H

#include <stddef.h>

enum { EUR_OVERFLOW = -2 };

/* Run a trusted absolute gate with PATH (up to 2 MiB), script|module, --uses.
 * For a single-threaded caller that owns child reaping (default SIGCHLD)
 * and a gate that does not spawn helpers. Timeout kills the direct child.
 * On exit 0/1/2 return that status and caller-owned stdout (up to limit, at most 16 MiB,
 * plus a trailing NUL excluded from len). The caller validates the payload.
 * Overflow returns EUR_OVERFLOW with cleared outputs.
 * On other exits, errors or timeout return -1 and clear both outputs. */
int eur_run(const char *gate, const char *mode, const unsigned char *bytes,
            size_t n, char **out, size_t *len, unsigned timeout_ms, size_t limit);

/* Same bounds and child contract using the loader protocol, PATH script|module. */
int eur_sites(const char *gate, const char *mode, const unsigned char *bytes,
              size_t n, char **out, size_t *len, unsigned timeout_ms, size_t limit);

#endif
