/* codesig.h -- the bytes of an ad hoc code signature, and whether a signature matches its file. */
#ifndef DRYDOCK_CODESIG_H
#define DRYDOCK_CODESIG_H
#include <stddef.h>
#include <stdint.h>
#include "image.h"

#define MCS_ID_MAX 255

typedef struct {
    const char    *identifier;     /* 1..MCS_ID_MAX bytes */
    const uint8_t *info_plist;     /* NULL: unbound */
    size_t         info_plist_len;
    const uint8_t *requirements;   /* a whole 0xfade0c01 blob, or NULL: an empty one */
    size_t         requirements_len;
    size_t         room;           /* unused bytes kept after the signature */
    int            sha1_only;      /* leave out the SHA-256 alternate */
} mcs_params;

/* Bytes that a signature of `limit` bytes of code reserves: the superblob plus room, rounded up to 16. */
size_t mcs_reserved(uint64_t limit, const mcs_params *p);
/* Writes exactly mcs_reserved(limit, p) bytes at out, zero past the superblob. 0, or -1 for no memory. */
int mcs_build(const uint8_t *code, uint64_t limit, const mcs_params *p, uint8_t *out);
/* The requirements blob `designated => identifier "ID"`; returns its length, 0 when cap is too small. */
size_t mcs_requirement_identifier(const char *identifier, uint8_t *out, size_t cap);

enum { MCS_NONE, MCS_VALID, MCS_STALE, MCS_MALFORMED };
typedef struct {
    int      state;
    int      cms;                 /* a certificate's signature is there; it is not checked */
    int      sha1, sha256;        /* which directories are there */
    int      slot0;               /* the hash type of slot 0's: 1 is SHA-1, 2 is SHA-256, 0 is unread */
    uint32_t flags;
    int      entitlements;
    char     identifier[MCS_ID_MAX + 1];
    char     why[160];            /* for STALE and MALFORMED */
} mcs_info;
/* What the image's signature says and whether it matches the image. Every field but `state` and `why` is filled as
 * far as the signature could be read, whatever the state; an empty identifier means it was not. */
void mcs_read(const mi_image *im, mcs_info *out);
#endif
