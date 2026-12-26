/* linux/include's SHA-1, built on every host so that codesig_test can hold it beside the platform's. */
#include "../linux/include/CommonCrypto/CommonDigest.h"

void linux_sha1(const unsigned char *data, size_t len, size_t step, unsigned char *md) {
    CC_SHA1_CTX c;
    size_t at;
    if (step == 0) {
        CC_SHA1(data, (CC_LONG)len, md);
        return;
    }
    CC_SHA1_Init(&c);
    for (at = 0; at < len; at += step)
        CC_SHA1_Update(&c, data + at, (CC_LONG)(len - at < step ? len - at : step));
    CC_SHA1_Final(md, &c);
}
