/* Entitlement declarations in an original, little-endian 32- or 64-bit Mach-O slice.
 * These facts imply neither signature validity nor runtime confinement. */
#ifndef DRYDOCK_ENTITLEMENT_REPORT_H
#define DRYDOCK_ENTITLEMENT_REPORT_H

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

enum dd_entitlement_presence { DD_ENTITLEMENTS_ABSENT, DD_ENTITLEMENTS_PRESENT, DD_ENTITLEMENTS_INDETERMINATE };
enum dd_sandbox { DD_SANDBOX_UNKNOWN, DD_SANDBOX_ABSENT, DD_SANDBOX_TRUE, DD_SANDBOX_FALSE };
enum { DD_ENTITLEMENTS_XML = 1, DD_ENTITLEMENTS_DER = 2 };

struct dd_entitlement_report {
    enum dd_entitlement_presence presence;
    enum dd_sandbox sandbox;
    unsigned encodings;
    const char *reason;  /* static, never includes input bytes */
};

struct dd_entitlement_report dd_entitlement_report(const uint8_t *image, size_t size);

/* True only for a known transition from a signature command to none. */
int dd_signature_removed(const uint8_t *before, const uint8_t *after, size_t size);

/* Call once signature removal is decided, with the original bytes and
 * architecture name. A NULL log suppresses the diagnostic. */
void dd_warn_entitlements(FILE *log, const char *path, const char *slice,
                          const uint8_t *image, size_t size);

#endif
