/* Entitlement declarations in an original, little-endian 64-bit Mach-O slice.
 * These facts imply neither signature validity nor runtime confinement. */
#ifndef DRYDOCK_ENTITLEMENT_REPORT_H
#define DRYDOCK_ENTITLEMENT_REPORT_H

#include <stddef.h>
#include <stdint.h>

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

#endif
