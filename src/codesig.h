/* codesig.h -- signs a Mach-O image ad hoc, and says whether a signature matches its image. */
#ifndef DRYDOCK_CODESIG_H
#define DRYDOCK_CODESIG_H
#include <stddef.h>
#include <stdint.h>
#include "image.h"

#define MCS_ID_MAX 255

typedef struct {
    const char    *identifier;     /* 1..MCS_ID_MAX bytes */
    const uint8_t *info_plist;     /* NULL: unbound, or for mcs_sign the image's __TEXT,__info_plist */
    size_t         info_plist_len;
    const uint8_t *requirements;   /* a whole 0xfade0c01 blob, or NULL: an empty one */
    size_t         requirements_len;
    size_t         room;           /* unused bytes kept after the signature */
    int            sha1_only;      /* leave out the SHA-256 alternate; mcs_sign refuses it for arm64 */
    /* mcs_sign sets these from the image. */
    uint64_t       exec_base, exec_limit, exec_flags;      /* arm64 alone: __TEXT's bytes in the file; 1 for a program */
    int            arm64;          /* one CodeDirectory, SHA-256, in slot 0, and pages of 16 KB in memory */
} mcs_params;

/* Bytes that a signature of `limit` bytes of code reserves: the superblob plus room, rounded up to 16. */
size_t mcs_reserved(uint64_t limit, const mcs_params *p);
/* Writes exactly mcs_reserved(limit, p) bytes at out, zero past the superblob. */
void mcs_build(const uint8_t *code, uint64_t limit, const mcs_params *p, uint8_t *out);
/* The requirements blob `designated => identifier "ID"`; returns its length, 0 when cap is too small. */
size_t mcs_requirement_identifier(const char *identifier, uint8_t *out, size_t cap);

/* Whether a file can carry it: 1..MCS_ID_MAX bytes and no control byte. */
int mcs_identifier_ok(const char *identifier);
/* Whether the bytes are one 0xfade0c01 blob, whole, whose length field is their count. */
int mcs_requirements_ok(const uint8_t *blob, size_t len);

/* The three below return 0, or MR_REFUSED or MR_FAIL (rewrite.h) with `why`. On failure *pbuf may be changed, and
 * stays valid to free. */

/* Gives the 64-bit image an LC_CODE_SIGNATURE if it has none, growing the header if it must. mg_ensure_pad says on
 * stderr that it grew the header, or why it could not. */
int mcs_ensure_command(uint8_t **pbuf, size_t *psize, char *why, size_t whysz);
/* Replaces whatever the packed image's LC_CODE_SIGNATURE covers with a new signature, and sizes __LINKEDIT to end
 * with it. */
int mcs_sign(uint8_t **pbuf, size_t *psize, const mcs_params *p, char *why, size_t whysz);
/* All of it for one 64-bit slice: the load command, the UUID (growing a dylib replaces it; a stamped one is stamped
 * again), __LINKEDIT packed as mlo_pack does it, then the signature. Checks *p. *dropped, never NULL, is
 * mlo_unreferenced of the image as given, or 0 when it is refused before that is counted. */
int mcs_sign_image(uint8_t **pbuf, size_t *psize, const mcs_params *p, uint64_t *dropped, char *why, size_t whysz);

enum { MCS_NONE, MCS_VALID, MCS_STALE, MCS_MALFORMED };
typedef struct {
    int      state;
    int      cms;                 /* a certificate's signature is there; it is not checked */
    int      sha1, sha256;        /* which directories are there */
    int      slot0;               /* the hash type of slot 0's: 1 is SHA-1, 2 is SHA-256, 0 is unread */
    uint32_t length, reserved;    /* bytes of the superblob, and of the room its load command gives it */
    uint32_t flags;
    int      entitlements;
    uint32_t bound;               /* bit n: some directory has a hash in special slot n; 1 is Info.plist, 2 the
                                   * requirements, 3 the resource seal, 5 the entitlements */
    uint8_t  info_plist[2][32];   /* slot 1 by SHA-1 and by SHA-256; zero where there is none */
    uint8_t  requirements[32];    /* SHA-256 of the requirements blob, unless there is none or it is empty: zero */
    char     identifier[MCS_ID_MAX + 1];
    char     why[160];            /* for STALE and MALFORMED */
} mcs_info;
/* What the image's signature says and whether it matches the image. Every field but `state` and `why` is filled as
 * far as the signature could be read, whatever the state; an empty identifier means it was not. */
void mcs_read(const mi_image *im, mcs_info *out);
#endif
