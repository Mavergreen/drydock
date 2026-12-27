/* framework.h -- which Electron, Chrome and Node a framework's bytes hold, and how its fuses are set. */
#ifndef DRYDOCK_ELECTRON_FRAMEWORK_H
#define DRYDOCK_ELECTRON_FRAMEWORK_H

#include "electron/content.h"

#include <stddef.h>
#include <stdint.h>

typedef struct { char electron[65], chrome[32], node[65]; } ef_versions;
typedef struct { const char *name; char state; } ef_fuse;   /* '0', '1' or 'r'; NAME is the content's, until ec_free */
typedef struct {
    ef_versions v;              /* "" for one that isn't known */
    char *why[3];               /* why electron, chrome or node isn't known, with the values seen; else NULL */
    ef_fuse *fuse;
    size_t nfuse;               /* complete, in order, or 0 */
    char *fuse_why;             /* why the fuses aren't known, else NULL. A release without fuses has NULL and nfuse 0 */
} ef_info;

/* BYTES a thin or fat framework binary; PLIST_VERSION its Info.plist's CFBundleVersion or NULL. 0, or -1 out of memory.
 * Either way ef_free takes OUT. The reasons are printable ASCII, whatever the file holds: other bytes are \xNN, and
 * a value past 112 bytes is cut, and followed by its length and SHA-256. A slice's values past the eighth are left
 * out, and "and more" says so. */
int  ef_read(const ec_content *c, const uint8_t *bytes, size_t n, const char *plist_version, ef_info *out);
void ef_free(ef_info *i);

#endif
