/* Read the original slice without hashing it. Even a stale signature can
 * contain declarations. Only the index and blob envelopes matter here. */
#include "entitlement_report.h"
#include "verdict/xmlplist.h"

#include <mach-o/loader.h>
#include <string.h>

static const struct dd_entitlement_report absent = {
    DD_ENTITLEMENTS_ABSENT, DD_SANDBOX_ABSENT, 0, "no entitlement slot"
};
static const struct dd_entitlement_report unreadable = {
    DD_ENTITLEMENTS_INDETERMINATE, DD_SANDBOX_UNKNOWN, 0, "unrecognized or malformed signature"
};

static enum dd_sandbox sandbox_value(const BpNode *root) {
    static const char key[] = "com.apple.security.app-sandbox";
    enum dd_sandbox result = DD_SANDBOX_ABSENT;
    if (bp_type(root) != BP_DICT) return DD_SANDBOX_UNKNOWN;
    for (size_t i = 0; i < bp_count(root); i++) {
        size_t n;
        const uint8_t *name = bp_bytes(bp_key_at(root, i), &n);
        if (n != sizeof key - 1 || memcmp(name, key, n)) continue;
        const BpNode *value = bp_value_at(root, i);
        if (result != DD_SANDBOX_ABSENT || bp_type(value) != BP_BOOL) return DD_SANDBOX_UNKNOWN;
        result = bp_bool_value(value) ? DD_SANDBOX_TRUE : DD_SANDBOX_FALSE;
    }
    return result;
}

static enum dd_sandbox xml_sandbox(const uint8_t *xml, size_t n) {
    BpNode *root;
    if (vd_xmlplist_read_entitlements(xml, n, &root)) return DD_SANDBOX_UNKNOWN;
    enum dd_sandbox result = sandbox_value(root);
    bp_free(root);
    return result;
}

static uint32_t be32(const uint8_t *p) {
    return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
}

enum { SLOT_DIRECTORY = 0, SLOT_XML = 5, SLOT_DER = 7 };

static int recognized(uint32_t slot, uint32_t magic, uint32_t len) {
    if (slot == SLOT_DIRECTORY || (slot >= 0x1000 && slot <= 0x1004))
        return magic == 0xfade0c02 && len >= 44;
    if (slot == 2) return magic == 0xfade0c01 && len >= 12; /* requirements */
    if (slot == SLOT_XML) return magic == 0xfade7171;
    if (slot == SLOT_DER) return magic == 0xfade7172;
    if (slot >= 8 && slot <= 11) return magic == 0xfade8181; /* launch and library constraints */
    return slot == 0x10000 && magic == 0xfade0b01; /* CMS wrapper */
}

static struct dd_entitlement_report superblob(const uint8_t *s, size_t size) {
    /* One entry per recognized slot bounds the pairwise overlap checks.
     * Index order need not match the physical order of the blobs. */
    struct { uint32_t slot, start, end; } entries[14];
    int directory = 0;
    const uint8_t *xml = NULL;
    size_t xml_size = 0;
    struct dd_entitlement_report result = {
        DD_ENTITLEMENTS_PRESENT, DD_SANDBOX_UNKNOWN, 0, "DER declaration not decoded"
    };
    if (size < 12 || be32(s) != 0xfade0cc0) return unreadable;
    uint32_t length = be32(s + 4), count = be32(s + 8);
    if (length < 12 || length > size || count > (length - 12) / 8 ||
        count > sizeof entries / sizeof *entries) return unreadable;
    for (uint32_t i = 0; i < count; i++) {
        uint32_t slot = be32(s + 12 + 8*i), off = be32(s + 16 + 8*i);
        if (off < 12 + 8*count || off > length - 8) return unreadable;
        uint32_t len = be32(s + off + 4);
        if (len < 8 || len > length - off || !recognized(slot, be32(s + off), len)) return unreadable;
        for (uint32_t j = 0; j < i; j++) {
            if (slot == entries[j].slot || (off < entries[j].end && entries[j].start < off + len))
                return unreadable;
        }
        entries[i].slot = slot;
        entries[i].start = off;
        entries[i].end = off + len;
        if (slot == SLOT_DIRECTORY) directory = 1;
        if (slot == SLOT_DER) result.encodings |= DD_ENTITLEMENTS_DER;
        if (slot == SLOT_XML) {
            result.encodings |= DD_ENTITLEMENTS_XML;
            xml = s + off + 8;
            xml_size = len - 8;
        }
    }
    if (!result.encodings) return directory ? absent : unreadable;
    /* Even a clear XML value cannot establish agreement with an opaque DER slot. */
    if (result.encodings == DD_ENTITLEMENTS_XML) {
        result.sandbox = xml_sandbox(xml, xml_size);
        result.reason = result.sandbox == DD_SANDBOX_UNKNOWN ? "unclear XML declaration" : "XML dictionary";
    }
    return result;
}

struct dd_entitlement_report dd_entitlement_report(const uint8_t *image, size_t size) {
    struct mach_header_64 h;
    struct linkedit_data_command sig = {0};
    if (!image || size < sizeof h) return unreadable;
    memcpy(&h, image, sizeof h);
    if (h.magic != MH_MAGIC_64 || h.sizeofcmds > size - sizeof h) return unreadable;
    size_t off = sizeof h, end = off + h.sizeofcmds;
    for (uint32_t i = 0; i < h.ncmds; i++) {
        struct load_command lc;
        if (end - off < sizeof lc) return unreadable;
        memcpy(&lc, image + off, sizeof lc);
        if (lc.cmdsize < sizeof lc || lc.cmdsize % 8 || lc.cmdsize > end - off) return unreadable;
        if (lc.cmd == LC_CODE_SIGNATURE) {
            if (sig.cmd || lc.cmdsize != sizeof sig) return unreadable;
            memcpy(&sig, image + off, sizeof sig);
        }
        off += lc.cmdsize;
    }
    if (off != end) return unreadable;
    if (!sig.cmd) return absent;
    if (sig.dataoff < end || sig.dataoff > size || sig.datasize > size - sig.dataoff) return unreadable;
    return superblob(image + sig.dataoff, sig.datasize);
}
