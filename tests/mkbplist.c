/* platform: host-agnostic -- a binary plist {KEY: VALUE}, written by bplist.c itself.
 *   usage: verdict-mkbplist OUT KEY VALUE */
#include "bplist.h"
#include <stdio.h>
#include <string.h>
int main(int argc, char **argv) {
    BpNode *d = bp_dict(); uint8_t *out; size_t n;
    if (argc != 4 || bp_set(d, argv[2], bp_string(argv[3], strlen(argv[3]))) || bp_write(d, &out, &n)) return 1;
    FILE *f = fopen(argv[1], "wb");
    return !f || fwrite(out, 1, n, f) != n || fclose(f);
}
