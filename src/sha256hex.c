#include "sha256hex.h"

#include <stdio.h>
#include <CommonCrypto/CommonDigest.h>

void dd_sha256_hex(const void *buf, size_t n, char out[65]) {
    CC_SHA256_CTX c;
    unsigned char d[CC_SHA256_DIGEST_LENGTH];
    const unsigned char *p = buf;
    int i;
    CC_SHA256_Init(&c);
    /* platform: CC_LONG is 32 bits, so a buffer over 4 GiB goes in slices */
    while (n) {
        CC_LONG k = n > 0x40000000u ? 0x40000000u : (CC_LONG)n;
        CC_SHA256_Update(&c, p, k);
        p += k;
        n -= k;
    }
    CC_SHA256_Final(d, &c);
    for (i = 0; i < CC_SHA256_DIGEST_LENGTH; i++) snprintf(out + 2 * i, 3, "%02x", d[i]);
}
