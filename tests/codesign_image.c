/* tests/codesign_image.c -- writes tests/codesig_image.h's Mach-O for codesign_cli_test.sh, so the test ships no
 * binary blobs. The images are never run. */
#include "codesig_image.h"
#include "mach_compat.h"
#include <CommonCrypto/CommonDigest.h>
#include <stdio.h>

static uint32_t be32(const uint8_t *p) {
    return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
}

static void put32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v >> 24); p[1] = (uint8_t)(v >> 16); p[2] = (uint8_t)(v >> 8); p[3] = (uint8_t)v;
}

/* The SHA-1 signature at `sig` again, with entitlements in slot 5 and the flags kill, runtime and an unknown one; and
 * hashes in the slots from 3, the resource seal's, up to `last`. */
static void entitle(uint8_t *sig, int last) {
    static const uint8_t entitlements[12] = { 0xfa, 0xde, 0x71, 0x71, 0, 0, 0, 12, '<', '/', '>', '\n' };
    static const uint8_t requirements[12] = { 0xfa, 0xde, 0x0c, 0x01, 0, 0, 0, 12, 0, 0, 0, 0 };
    static const uint8_t wrapper[8] = { 0xfa, 0xde, 0x0b, 0x01, 0, 0, 0, 8 };
    uint8_t old[400], *d;
    const uint8_t *was = old + be32(sig + 16);
    uint32_t length, hashes, i;
    memcpy(old, sig, sizeof old);
    length = be32(was + 4);
    hashes = be32(was + 16) - 2 * 20;       /* where the special slots start */
    d = sig + 44;
    memset(sig, 0, sizeof old);
    memcpy(d, was, hashes);
    CC_SHA1(entitlements, sizeof entitlements, d + hashes);
    for (i = 3; i <= (uint32_t)last; i++) memset(d + hashes + 20 * (5 - i), 0x55, 20);
    memcpy(d + hashes + 60, was + hashes, length - hashes);
    put32(d + 4, length + 60);
    put32(d + 12, 0x50202);
    put32(d + 16, hashes + 100);
    put32(d + 24, 5);
    memcpy(d + length + 60, requirements, 12);
    memcpy(d + length + 72, entitlements, 12);
    memcpy(d + length + 84, wrapper, 8);
    put32(sig, 0xfade0cc0);
    put32(sig + 4, 44 + length + 92);
    put32(sig + 8, 4);
    {
        const uint32_t index[4][2] = { { 0, 44 }, { 2, 44 + length + 60 }, { 5, 44 + length + 72 }, { 0x10000, 44 + length + 84 } };
        for (i = 0; i < 4; i++) { put32(sig + 12 + 8 * i, index[i][0]); put32(sig + 16 + 8 * i, index[i][1]); }
    }
}

int main(int argc, char **argv) {
    mcs_params p;
    const char *kind = argc == 3 ? argv[1] : "";
    uint8_t *b, *sig;
    size_t size;
    FILE *f;
    memset(&p, 0, sizeof p);
    p.identifier = !strcmp(kind, "c1") ? "a\xc2\x9b" "31m" : "org.example.t";
    p.sha1_only = !strcmp(kind, "sha1") || !strcmp(kind, "certificate") ||
                  !strcmp(kind, "entitled") || !strcmp(kind, "sealed") || !strcmp(kind, "slot4");
    if (p.sha1_only) p.room = 200;
    if (!strcmp(kind, "signable")) b = gi_image(GI_ROOM, &size);
    else if (!strcmp(kind, "arm64-new")) b = gi_image(GI_ARM64 | GI_ROOM, &size);
    else if (!strcmp(kind, "arm64-full")) b = gi_image(GI_ARM64, &size);
    else if (!strcmp(kind, "leftover")) {       /* 1,200 bytes in __LINKEDIT that nothing names */
        struct mach_header_64 *h;
        struct segment_command_64 *g;
        b = gi_image(GI_ROOM, &size);
        b = realloc(b, size + 1200);
        if (!b) return 2;
        memset(b + size, 'x', 1200);
        size += 1200;
        h = (struct mach_header_64 *)(void *)b;
        for (g = (struct segment_command_64 *)(h + 1); strcmp(g->segname, "__LINKEDIT"); )
            g = (struct segment_command_64 *)(void *)((uint8_t *)g + g->cmdsize);
        g->filesize += 1200;
    } else if (!strcmp(kind, "growable")) b = gi_image(0, &size);
    else if (!strcmp(kind, "stuck")) b = gi_image(GI_NO_ZERO, &size);
    else b = ci_image(strcmp(kind, "unsigned") ? &p : NULL, &size);
    sig = b + CI_LIMIT;
    if (!strcmp(kind, "signable") || !strncmp(kind, "arm64-", 6) || !strcmp(kind, "leftover") || !strcmp(kind, "growable") || !strcmp(kind, "stuck") || !strcmp(kind, "c1") ||
        !strcmp(kind, "unsigned") || !strcmp(kind, "sha1") || !strcmp(kind, "dual")) {
        /* as built */
    } else if (!strcmp(kind, "stale")) {
        b[2 * 4096] ^= 1;
    } else if (!strcmp(kind, "sha256") || !strcmp(kind, "arm64") || !strcmp(kind, "swapped")) {
        /* The SHA-256 directory in slot 0, and no other, or the SHA-1 one in its place. */
        uint8_t one[4];
        if (!strcmp(kind, "arm64")) {
            ((struct mach_header_64 *)(void *)b)->cputype = CPU_TYPE_ARM64;
            ((struct mach_header_64 *)(void *)b)->cpusubtype = CPU_SUBTYPE_ARM64_ALL;
            if (mcs_build(b, CI_LIMIT, &p, sig)) return 2;
        }
        memcpy(one, sig + 16, 4);
        memcpy(sig + 16, sig + 32, 4);
        if (!strcmp(kind, "swapped")) memcpy(sig + 32, one, 4); else sig[29] = 2;
    } else if (!strcmp(kind, "entitled") || !strcmp(kind, "sealed") || !strcmp(kind, "slot4")) {
        entitle(sig, !strcmp(kind, "sealed") ? 3 : !strcmp(kind, "slot4") ? 4 : 0);
    } else if (!strcmp(kind, "newline")) {
        sig[be32(sig + 16) + 48] = '\n';
    } else if (!strcmp(kind, "certificate")) {  /* a wrapper with one byte in it */
        sig[be32(sig + 32) + 7]++;
        sig[7]++;
    } else {
        fprintf(stderr, "usage: codesign_image unsigned|signable|leftover|growable|stuck|sha1|dual|stale|sha256|swapped|arm64|"
                "arm64-new|arm64-full|"
                "c1|entitled|sealed|slot4|newline|certificate OUT\n");
        return 2;
    }
    f = fopen(argv[2], "wb");
    if (!f || fwrite(b, 1, size, f) != size || fclose(f) != 0) { perror(argv[2]); return 2; }
    free(b);
    return 0;
}
