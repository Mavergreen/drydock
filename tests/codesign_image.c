/* tests/codesign_image.c -- writes tests/codesig_image.h's Mach-O for codesign_cli_test.sh, so the test ships no
 * binary blobs. The images are never run. */
#include "codesig_image.h"
#include "mach_compat.h"
#include <stdio.h>

static uint32_t be32(const uint8_t *p) {
    return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
}

int main(int argc, char **argv) {
    mcs_params p;
    const char *kind = argc == 3 ? argv[1] : "";
    uint8_t *b, *sig;
    size_t size;
    FILE *f;
    memset(&p, 0, sizeof p);
    p.identifier = "org.example.t";
    p.sha1_only = !strcmp(kind, "sha1") || !strcmp(kind, "certificate");
    b = ci_image(strcmp(kind, "unsigned") ? &p : NULL, &size);
    sig = b + CI_LIMIT;
    if (!strcmp(kind, "unsigned") || !strcmp(kind, "sha1") || !strcmp(kind, "dual")) {
        /* as built */
    } else if (!strcmp(kind, "stale")) {
        b[2 * 4096] ^= 1;
    } else if (!strcmp(kind, "sha256") || !strcmp(kind, "arm64") || !strcmp(kind, "swapped")) {
        /* The SHA-256 directory in slot 0, and no other, or the SHA-1 one in its place. */
        uint8_t one[4];
        if (!strcmp(kind, "arm64")) {
            ((struct mach_header_64 *)(void *)b)->cputype = CPU_TYPE_ARM64;
            if (mcs_build(b, CI_LIMIT, &p, sig)) return 2;
        }
        memcpy(one, sig + 16, 4);
        memcpy(sig + 16, sig + 32, 4);
        if (!strcmp(kind, "swapped")) memcpy(sig + 32, one, 4); else sig[29] = 2;
    } else if (!strcmp(kind, "newline")) {
        sig[be32(sig + 16) + 48] = '\n';
    } else if (!strcmp(kind, "certificate")) {  /* a wrapper with one byte in it */
        sig[be32(sig + 32) + 7]++;
        sig[7]++;
    } else {
        fprintf(stderr, "usage: codesign_image unsigned|sha1|dual|stale|sha256|swapped|arm64|newline|certificate OUT\n");
        return 2;
    }
    f = fopen(argv[2], "wb");
    if (!f || fwrite(b, 1, size, f) != size || fclose(f) != 0) { perror(argv[2]); return 2; }
    free(b);
    return 0;
}
