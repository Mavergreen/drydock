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

/* 1 present, 0 absent, -1 unreadable. With no output, only look for
 * the command, even if its blob cannot be read during rollback. */
static int signature_command(const uint8_t *image, size_t size, struct linkedit_data_command *sig) {
    /* The 64-bit header adds a reserved word after the shared fields. */
    struct mach_header h;
    if (!image || size < sizeof h) return -1;
    memcpy(&h, image, sizeof h);
    if (h.magic != MH_MAGIC && h.magic != MH_MAGIC_64) return -1;
    size_t off = h.magic == MH_MAGIC ? sizeof h : sizeof(struct mach_header_64);
    unsigned alignment = h.magic == MH_MAGIC ? 4 : 8;
    if (size < off || h.sizeofcmds > size - off) return -1;
    size_t end = off + h.sizeofcmds;
    for (uint32_t i = 0; i < h.ncmds; i++) {
        struct load_command lc;
        if (end - off < sizeof lc) return -1;
        memcpy(&lc, image + off, sizeof lc);
        if (lc.cmdsize < sizeof lc || lc.cmdsize % alignment || lc.cmdsize > end - off) return -1;
        if (lc.cmd == LC_CODE_SIGNATURE) {
            if (!sig) return 1;
            if (sig->cmd || lc.cmdsize != sizeof *sig) return -1;
            memcpy(sig, image + off, sizeof *sig);
        }
        off += lc.cmdsize;
    }
    /* Match mw_read for presence. A full report requires exact framing. */
    if (sig && off != end) return -1;
    if (!sig || !sig->cmd) return 0;
    if (sig->dataoff < end || sig->dataoff > size || sig->datasize > size - sig->dataoff) return -1;
    return 1;
}

int dd_signature_removed(const uint8_t *before, const uint8_t *after, size_t size) {
    return signature_command(before, size, NULL) == 1 && signature_command(after, size, NULL) == 0;
}

struct dd_entitlement_report dd_entitlement_report(const uint8_t *image, size_t size) {
    struct linkedit_data_command sig = { .cmd = 0, .cmdsize = 0, .dataoff = 0, .datasize = 0 };
    int found = signature_command(image, size, &sig);
    if (found < 0) return unreadable;
    if (!found) return absent;
    return superblob(image + sig.dataoff, sig.datasize);
}

void dd_warn_entitlements(FILE *log, const char *path, const char *slice,
                          const uint8_t *image, size_t size) {
    if (!log) return;
    struct dd_entitlement_report r = dd_entitlement_report(image, size);
    if (r.presence == DD_ENTITLEMENTS_ABSENT) return;
    fflush(stdout);
    /* Keep even a path containing control bytes on one diagnostic line. */
    for (const unsigned char *p = (const unsigned char *)path; *p; p++) {
        if (*p < 0x20 || *p >= 0x7f) fprintf(log, "\\x%02x", *p);
        else fputc(*p, log);
    }
    fprintf(log, " [%s] warning: ", slice);
    if (r.presence == DD_ENTITLEMENTS_INDETERMINATE) {
        fputs("cannot assess entitlement loss from removing this signature\n", log);
        return;
    }
    fputs("removing this signature would discard entitlements", log);
    if (r.sandbox == DD_SANDBOX_TRUE || r.sandbox == DD_SANDBOX_FALSE)
        fprintf(log, " including com.apple.security.app-sandbox (%s)",
                r.sandbox == DD_SANDBOX_TRUE ? "true" : "false");
    fputc('\n', log);
}
