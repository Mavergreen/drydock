/* write_export.h -- what mulle-xcode-to-cmake -r -t T... sexport prints: CMake set( blocks, one per phase. */

#ifndef DRYDOCK_XCODE_WRITE_EXPORT_H
#define DRYDOCK_XCODE_WRITE_EXPORT_H

#include <stddef.h>
#include <stdio.h>

#include "pbxproj.h"

/* Writes the export of P's targets, in the order given, byte for byte as mulle-xcode-to-cmake 0.9.1 writes it, every
 * rule read from its goldens (tests/xcode/fixtures; write_export.c names them). 0; 1 with why, writing nothing, for
 * a construct no golden pins (naming it and the object, path or target that has it), or a write error. */
int write_export(const XProject *p, FILE *out, char *why, size_t whysz);

#endif
