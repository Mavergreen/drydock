/* tests/sha256hex_test.c -- dd_sha256_hex against the FIPS 180-2 vectors. */
#include "sha256hex.h"

#include <stdio.h>
#include <string.h>

static int fails;

static void check(const char *what, const void *buf, size_t n, const char *want) {
    char got[65];
    dd_sha256_hex(buf, n, got);
    if (strcmp(got, want) != 0) {
        fprintf(stderr, "FAIL %s: got %s, want %s\n", what, got, want);
        fails++;
    }
}

int main(void) {
    check("empty", "", 0, "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");
    check("abc", "abc", 3, "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
    check("two-block", "abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq", 56,
          "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1");
    if (!fails) puts("sha256hex_test: ok");
    return fails != 0;
}
