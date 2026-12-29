/* Start with the signer's real superblob. Replacing its last entries leaves
 * the signature stale, which must not hide declarations from the rewriter. */
#include "entitlement_report.h"
#include "codesig_image.h"
#include <stdio.h>

#define KEY "<key>com.apple.security.app-sandbox</key>"
#define YES "<dict>" KEY "<true/></dict>"

static int failures;

static void expect(int line, const uint8_t *b, size_t n, enum dd_entitlement_presence presence,
                   enum dd_sandbox sandbox, unsigned encodings) {
    uint8_t *copy = malloc(n);
    if (!copy) abort();
    memcpy(copy, b, n);
    struct dd_entitlement_report r = dd_entitlement_report(b, n);
    if (memcmp(copy, b, n) || r.presence != presence || r.sandbox != sandbox || r.encodings != encodings ||
        !r.reason || !*r.reason) {
        fprintf(stderr, "line %d: got %d/%d/%u (%s)\n", line, r.presence, r.sandbox, r.encodings, r.reason ? r.reason : "(null)");
        failures++;
    }
    free(copy);
}

#define BAD(b, n) expect(__LINE__, b, n, DD_ENTITLEMENTS_INDETERMINATE, DD_SANDBOX_UNKNOWN, 0)
#define PRESENT(b,n,s,e) expect(__LINE__, b, n, DD_ENTITLEMENTS_PRESENT, s, e)

static void put(uint8_t *p, uint32_t v) {
    p[0] = v >> 24; p[1] = v >> 16; p[2] = v >> 8; p[3] = v;
}

static uint32_t get(const uint8_t *p) {
    return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
}

/* ci_image's directory and requirements remain in slots 0 and 2. */
static uint32_t replace(uint8_t *s, unsigned i, uint32_t slot, const char *bytes, size_t len) {
    uint32_t off = i == 2 ? get(s + 32) : get(s + 4);
    put(s + 12 + 8*i, slot);
    put(s + 16 + 8*i, off);
    put(s + off, slot == 5 ? 0xfade7171 : 0xfade7172);
    put(s + off + 4, 8 + len);
    memcpy(s + off + 8, bytes, len);
    put(s + 4, off + 8 + len);
    put(s + 8, i + 1);
    return off;
}

static void check_warning(const uint8_t *b, size_t n, const char *want) {
    FILE *log = tmpfile();
    char line[256] = {0};
    if (!log) abort();
    dd_warn_entitlements(NULL, "silent", "i386", b, n);
    dd_warn_entitlements(log, "a\n\x7f\xff", "i386", b, n);
    rewind(log);
    if (fread(line, 1, sizeof line - 1, log) != strlen(want) || strcmp(line, want)) {
        fprintf(stderr, "unexpected entitlement warning: %s\n", line);
        failures++;
    }
    fclose(log);
}

/* Model an unaligned i386 slice containing a 12-byte command before the
 * signature. A 64-bit command table must reject that alignment. */
static void check_i386(const uint8_t *blob, uint32_t len) {
    struct mach_header h = { .magic = MH_MAGIC, .cputype = CPU_TYPE_I386 };
    struct load_command first = { 0, 12 };
    struct linkedit_data_command sig = { LC_CODE_SIGNATURE, sizeof sig, sizeof h + 12 + sizeof sig, len };
    size_t n = sig.dataoff + len;
    uint8_t *storage = calloc(1, n + 1);
    if (!storage) abort();
    uint8_t *b = storage + 1;
    memcpy(b, &h, sizeof h);
    expect(__LINE__, b, sizeof h, DD_ENTITLEMENTS_ABSENT, DD_SANDBOX_ABSENT, 0);
    check_warning(b, sizeof h, "");
    BAD(b, sizeof h - 1);

    h.ncmds = 2;
    h.sizeofcmds = first.cmdsize + sizeof sig;
    memcpy(b, &h, sizeof h);
    memcpy(b + sizeof h, &first, sizeof first);
    memcpy(b + sizeof h + first.cmdsize, &sig, sizeof sig);
    memcpy(b + sig.dataoff, blob, len);
    PRESENT(b, n, DD_SANDBOX_TRUE, DD_ENTITLEMENTS_XML);
    check_warning(b, n, "a\\x0a\\x7f\\xff [i386] warning: removing this signature would discard entitlements"
                        " including com.apple.security.app-sandbox (true)\n");
    BAD(b, n - 1);
    check_warning(b, n - 1, "a\\x0a\\x7f\\xff [i386] warning: cannot assess entitlement loss from removing this signature\n");
    BAD(b, sig.dataoff - 1);
    sig.dataoff--;
    memcpy(b + sizeof h + first.cmdsize, &sig, sizeof sig);
    BAD(b, n);

    /* Isolate alignment from any later command or signature bounds. */
    h.ncmds = 1;
    h.sizeofcmds = first.cmdsize = 10;
    memcpy(b, &h, sizeof h);
    memcpy(b + sizeof h, &first, sizeof first);
    BAD(b, n);
    struct mach_header_64 wide = { .magic = MH_MAGIC_64, .ncmds = 1, .sizeofcmds = 12 };
    first.cmdsize = wide.sizeofcmds;
    memcpy(b, &wide, sizeof wide);
    memcpy(b + sizeof wide, &first, sizeof first);
    BAD(b, n);
    free(storage);
}

int main(void) {
    static const struct { const char *xml; enum dd_sandbox want; } cases[] = {
        {"<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
         "<!DOCTYPE plist PUBLIC \"-//Apple//DTD PLIST 1.0//EN\" \"http://www.apple.com/DTDs/PropertyList-1.0.dtd\">\n"
         "<plist version=\"1.0\"><dict><key>groups</key><array><string>private</string></array>"
         KEY "<true/></dict></plist>\n", DD_SANDBOX_TRUE},
        {"<dict>" KEY "<false/></dict>", DD_SANDBOX_FALSE},
        {"<plist version = '1.0'>" YES "</plist>", DD_SANDBOX_TRUE},
        {"<dict>" KEY "<true a=\"1\" a=\"2\"/></dict>", DD_SANDBOX_UNKNOWN},
        {"<dict>" KEY "<false hidden='1'/></dict>", DD_SANDBOX_UNKNOWN},
        {"<dict extra='yes'>" KEY "<true/></dict>", DD_SANDBOX_UNKNOWN},
        {"<plist version='1.0' version='1.0'>" YES "</plist>", DD_SANDBOX_UNKNOWN},
        {"<plist version='2.0'>" YES "</plist>", DD_SANDBOX_UNKNOWN},
        {"<plist other='1.0'>" YES "</plist>", DD_SANDBOX_UNKNOWN},
        {"<!DOCTYPE plist><!-- separator --><!DOCTYPE plist><plist>" YES "</plist>", DD_SANDBOX_UNKNOWN},
        {"<?xml version=\"1.0\" encoding=\"UTF-16\"?>" YES, DD_SANDBOX_UNKNOWN},
        {"<?xml?>" YES, DD_SANDBOX_UNKNOWN},
        {"<?xml version='1.1'?>" YES, DD_SANDBOX_UNKNOWN},
        {"<?xml version='1.0'?><?xml version='1.0'?>" YES, DD_SANDBOX_UNKNOWN},
        {" <!-- before --><?xml version='1.0'?>" YES, DD_SANDBOX_UNKNOWN},
        {"<!DOCTYPE wrong><plist>" YES "</plist>", DD_SANDBOX_UNKNOWN},
        {"<dict><key>x</key><string>&#1;</string>" KEY "<true/></dict>", DD_SANDBOX_UNKNOWN},
        {"<dict><key>x</key><string>&#xFFFE;</string>" KEY "<true/></dict>", DD_SANDBOX_UNKNOWN},
        {"<dict><key>x</key><string>\x01</string>" KEY "<true/></dict>", DD_SANDBOX_UNKNOWN},
        {"<!--\xef\xbf\xbf-->" YES, DD_SANDBOX_UNKNOWN},
        {"<?xml version='1.0'?>" YES, DD_SANDBOX_TRUE},
        {"<dict><key>x</key><string>&#9;&#xA;&#13;\xef\xbf\xbd</string>" KEY "<true/></dict>", DD_SANDBOX_TRUE},
        {"<dict><key>com.apple.security.app-<!-->sandbox</key><true/></dict>", DD_SANDBOX_UNKNOWN},
        {"<!-->" YES, DD_SANDBOX_UNKNOWN},
        {YES "<!--->", DD_SANDBOX_UNKNOWN},
        {"<dict><!-- a -- b -->" KEY "<true/></dict>", DD_SANDBOX_UNKNOWN},
        {"<dict><key>com.apple.security.app-<!-- a --->sandbox</key><true/></dict>", DD_SANDBOX_UNKNOWN},
        {"<dict><key>x</key><string>]]></string>" KEY "<true/></dict>", DD_SANDBOX_UNKNOWN},
        {"<!----><dict><key>com.apple.security.app-<!-- ok -->sandbox</key><true/></dict>", DD_SANDBOX_TRUE},
        {"<dict><key>x</key><string>]]&gt;<![CDATA[]]></string>" KEY "<true/></dict>", DD_SANDBOX_TRUE},
        {"<dict/>", DD_SANDBOX_ABSENT},
        {"<dict><key>other</key>" YES "</dict>", DD_SANDBOX_ABSENT},
        {"<dict><key>com.apple.security.app-sandbox.extra</key><true/></dict>", DD_SANDBOX_ABSENT},
        {"<dict>" KEY "<string>true</string></dict>", DD_SANDBOX_UNKNOWN},
        {"<dict>" KEY "<integer>1</integer></dict>", DD_SANDBOX_UNKNOWN},
        {"<dict>" KEY "<true/>" KEY "<false/></dict>", DD_SANDBOX_UNKNOWN},
        {"<dict>" KEY "<true/>" KEY "<true/></dict>", DD_SANDBOX_UNKNOWN},
        {"<array>" YES "</array>", DD_SANDBOX_UNKNOWN},
        {YES "junk", DD_SANDBOX_UNKNOWN},
        {"bplist00", DD_SANDBOX_UNKNOWN},
        {"", DD_SANDBOX_UNKNOWN},
    };
    static const char nul[] = "<dict><key>other</key><string>a\0b</string>" KEY "<true/></dict>";
    static const char der[] = "\x70\x05\x02\x01\x01\xb0\x00"; /* empty dictionary */
    size_t n;
    uint8_t *b = gi_image(GI_ARM64, &n);
    expect(__LINE__, b, n, DD_ENTITLEMENTS_ABSENT, DD_SANDBOX_ABSENT, 0);
    free(b);

    mcs_params p = { .identifier = "test", .room = 1024 };
    b = ci_image(&p, &n);
    uint8_t *s = b + CI_LIMIT;
    struct linkedit_data_command *lc = (void *)(b + CI_SIGNATURE_LC);
    expect(__LINE__, b, n, DD_ENTITLEMENTS_ABSENT, DD_SANDBOX_ABSENT, 0);
    for (size_t i = 0; i < sizeof cases / sizeof *cases; i++) {
        replace(s, 2, 5, cases[i].xml, strlen(cases[i].xml));
        int before = failures;
        expect(__LINE__, b, n, DD_ENTITLEMENTS_PRESENT, cases[i].want, DD_ENTITLEMENTS_XML);
        if (failures != before) fprintf(stderr, "XML case %zu failed\n", i);
    }
    replace(s, 2, 5, nul, sizeof nul - 1);
    PRESENT(b, n, DD_SANDBOX_UNKNOWN, DD_ENTITLEMENTS_XML);
    replace(s, 2, 7, der, sizeof der - 1);
    PRESENT(b, n, DD_SANDBOX_UNKNOWN, DD_ENTITLEMENTS_DER);
    uint32_t xml = replace(s, 2, 5, YES, sizeof YES - 1);
    replace(s, 3, 7, der, sizeof der - 1);
    PRESENT(b, n, DD_SANDBOX_UNKNOWN, DD_ENTITLEMENTS_DER | DD_ENTITLEMENTS_XML);
    uint32_t der_off = get(s + 40);
    put(s + der_off + 4, 9 + sizeof der - 1);
    BAD(b, n);
    replace(s, 3, 5, YES, sizeof YES - 1);
    BAD(b, n);

    replace(s, 2, 5, YES, sizeof YES - 1);
    lc->datasize = get(s + 4);
    PRESENT(b, n, DD_SANDBOX_TRUE, DD_ENTITLEMENTS_XML);
    check_i386(s, lc->datasize);
    BAD(b, CI_LIMIT + lc->datasize - 1);
    BAD(b, sizeof(struct mach_header_64) - 1);
#define DAMAGE(addr,value) do { uint32_t save = get(addr); put(addr, value); BAD(b, n); put(addr, save); } while (0)
    DAMAGE(s, 0);
    DAMAGE(s + 4, 11);
    DAMAGE(s + 4, lc->datasize + 1);
    DAMAGE(s + 8, UINT32_MAX);
    DAMAGE(s + 8, 0);
    DAMAGE(s + 12, 1);
    DAMAGE(s + get(s + 16) + 4, 43);
    DAMAGE(s + get(s + 24) + 4, 11);
    DAMAGE(s + 28, 9);
    DAMAGE(s + 32, 35);
    DAMAGE(s + 32, UINT32_MAX);
    DAMAGE(s + 32, lc->datasize - 7);
    DAMAGE(s + xml, 0xfade7172);
    DAMAGE(s + xml, 0);
    DAMAGE(s + xml + 4, 7);
    DAMAGE(s + xml + 4, sizeof YES + 8);
    DAMAGE(s + get(s + 24) + 4, xml - get(s + 24) + 1);
    lc->datasize = 11;
    BAD(b, n);
    lc->datasize = get(s + 4);
    lc->dataoff = UINT32_MAX;
    BAD(b, n);
    lc->dataoff = CI_LIMIT;
    memcpy(lc + 1, lc, sizeof *lc);
    struct mach_header_64 *h = (void *)b;
    h->sizeofcmds += sizeof *lc;
    BAD(b, n); /* uncounted command */
    h->ncmds++;
    BAD(b, n);
    lc->cmdsize = 8;
    BAD(b, n);
    free(b);
    return failures != 0;
}
