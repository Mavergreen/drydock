#ifndef DRYDOCK_PATCH_PROVENANCE_H
#define DRYDOCK_PATCH_PROVENANCE_H

#include "patch_engine.h"

/* Write one complete block for a loaded manifest and a whole-file
 * observation. Returns 0 on success or 2 on output failure. */
int dp_describe(FILE *out, const dp_manifest *m, const char *hash, dp_state state);

#endif
