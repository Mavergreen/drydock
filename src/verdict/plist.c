#include "plist.h"
#include "xmlplist.h"
#include "resources/asciiplist.h"

#include <string.h>

int vd_plist_read(const uint8_t *b, size_t n, BpNode **root, char *why, size_t whysz) {
    if (n >= 6 && !memcmp(b, "bplist", 6)) return bp_read(b, n, root, why, whysz);
    size_t k = n >= 3 && !memcmp(b, "\xef\xbb\xbf", 3) ? 3 : 0;
    while (k < n && (b[k] == ' ' || b[k] == '\t' || b[k] == '\n' || b[k] == '\r')) k++;
    if (k < n && b[k] == '<') return vd_xmlplist_read(b, n, root, why, whysz);
    return ap_read(b, n, root, why, whysz);
}

BpNode *vd_plist_last(const BpNode *dict, const char *key) {
    BpNode *v = NULL;
    size_t kl = strlen(key);
    for (size_t i = 0; i < bp_count(dict); i++) {
        size_t l;
        const uint8_t *k = bp_bytes(bp_key_at(dict, i), &l);
        if (l == kl && !memcmp(k, key, l)) v = bp_value_at(dict, i);
    }
    return v;
}

const char *vd_plist_string(const BpNode *v) {
    size_t l;
    const char *s = v && bp_type(v) == BP_STRING ? (const char *)bp_bytes(v, &l) : NULL;
    return s && strlen(s) == l ? s : NULL;
}
