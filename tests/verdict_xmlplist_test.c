/*
 * tests/verdict_xmlplist_test.c -- src/verdict/xmlplist.c, XML property lists into bplist.h's tree: Apple's own
 * header, entities, nesting and every value element, and a table of malformed inputs, each refused with 4.
 */
#include "verdict/xmlplist.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int fails = 0;

static void check(const char *name, int ok, const char *why) {
    if (ok) printf("PASS %s\n", name);
    else { printf("FAIL %s: %s\n", name, why); fails++; }
}

static int read_s(const char *s, size_t n, BpNode **root, char *why) {
    return vd_xmlplist_read((const uint8_t *)s, n, root, why, 256);
}

static const char *str(const BpNode *n) {
    size_t l;
    return n && bp_type(n) == BP_STRING ? (const char *)bp_bytes(n, &l) : NULL;
}

static const char HEAD[] = "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
                           "<!DOCTYPE plist PUBLIC \"-//Apple//DTD PLIST 1.0//EN\" \"http://www.apple.com/DTDs/PropertyList-1.0.dtd\">\n"
                           "<plist version=\"1.0\">\n";

/* Refused, with 4, *root NULL and a reason. */
static void refused(const char *name, const char *s, size_t n) {
    BpNode *root = (BpNode *)1;
    char why[256] = "";
    int rc = read_s(s, n, &root, why);
    char msg[400];
    snprintf(msg, sizeof msg, "rc %d, why [%s]", rc, why);
    check(name, rc == 4 && root == NULL && !strncmp(why, "malformed-xml-plist: ", 21), msg);
    if (rc == 0) bp_free(root);
}
#define REFUSED(name, lit) refused(name, lit, sizeof lit - 1)

static char *with_head(const char *body) {
    size_t n = strlen(HEAD) + strlen(body) + 16;
    char *b = malloc(n);
    if (!b) exit(1);
    snprintf(b, n, "%s%s</plist>\n", HEAD, body);
    return b;
}

/* DEPTH nested arrays around one string. */
static char *nested(int depth) {
    size_t n = (size_t)depth * 15 + 64;
    char *b = malloc(n), *p = b;
    if (!b) exit(1);
    p += sprintf(p, "<plist>");
    for (int i = 0; i < depth; i++) p += sprintf(p, "<array>");
    p += sprintf(p, "<string>x</string>");
    for (int i = 0; i < depth; i++) p += sprintf(p, "</array>");
    sprintf(p, "</plist>");
    return b;
}

int main(void) {
    char why[256];
    BpNode *root;

    char *doc = with_head("<dict>\n\t<key>CFBundleName</key>\n\t<string>A &lt;&amp;&gt; &quot;B&apos; &#x263A;&#65;</string>\n"
                          "\t<key>LSUIElement</key>\n\t<true/>\n\t<key>Off</key><false></false>\n"
                          "\t<key>Inner</key>\n\t<dict>\n\t\t<key>n</key><integer>-42</integer>\n\t\t<key>h</key><integer>0x1F</integer>\n"
                          "\t\t<key>r</key><real>2.5</real>\n\t\t<key>d</key><date>2026-12-24T00:00:00Z</date>\n"
                          "\t\t<key>b</key><data>\n\taGVs\n\tbG8=\n</data>\n\t\t<key>a</key><array><string/><dict/><array/></array>\n"
                          "\t\t<!-- a comment -->\n\t\t<key>c</key><string>x<![CDATA[<&>]]>y</string>\n\t</dict>\n</dict>\n");
    int rc = read_s(doc, strlen(doc), &root, why);
    check("apple_header: Apple's XML header, DOCTYPE and plist element", rc == 0 && root && bp_type(root) == BP_DICT, why);
    if (rc == 0) {
        check("entities: &lt; &amp; &gt; &quot; &apos; and character references decoded",
              str(bp_get(root, "CFBundleName")) && !strcmp(str(bp_get(root, "CFBundleName")), "A <&> \"B' \xe2\x98\xba" "A"),
              str(bp_get(root, "CFBundleName")) ? str(bp_get(root, "CFBundleName")) : "(none)");
        BpNode *t = bp_get(root, "LSUIElement"), *f = bp_get(root, "Off");
        check("true: <true/> is a true bool", t && bp_type(t) == BP_BOOL && bp_bool_value(t) == 1, "type");
        check("false: <false></false> is a false bool", f && bp_type(f) == BP_BOOL && bp_bool_value(f) == 0, "type");
        BpNode *in = bp_get(root, "Inner");
        check("nested_dict: a dict inside a dict", in && bp_type(in) == BP_DICT && bp_count(in) == 7, "inner");
        if (in && bp_type(in) == BP_DICT) {
            BpNode *n = bp_get(in, "n"), *h = bp_get(in, "h"), *r = bp_get(in, "r"), *d = bp_get(in, "d"), *b = bp_get(in, "b"),
                   *a = bp_get(in, "a"), *c = bp_get(in, "c");
            size_t bl = 0;
            check("integer: -42", n && bp_type(n) == BP_INT && bp_int_value(n) == -42, "n");
            check("integer: 0x1F is 31", h && bp_type(h) == BP_INT && bp_int_value(h) == 31, "h");
            check("real: 2.5", r && bp_type(r) == BP_REAL && bp_real_value(r) == 2.5, "r");
            check("date: kept as its string", str(d) && !strcmp(str(d), "2026-12-24T00:00:00Z"), "d");
            const uint8_t *bytes = b && bp_type(b) == BP_DATA ? bp_bytes(b, &bl) : NULL;
            check("data: base64 across lines", bytes && bl == 5 && !memcmp(bytes, "hello", 5), "b");
            check("array: an empty string, dict and array", a && bp_type(a) == BP_ARRAY && bp_count(a) == 3 &&
                  str(bp_at(a, 0)) && !*str(bp_at(a, 0)) && bp_type(bp_at(a, 1)) == BP_DICT && bp_type(bp_at(a, 2)) == BP_ARRAY, "a");
            check("cdata: a CDATA section is text, a comment is skipped", str(c) && !strcmp(str(c), "x<&>y"), str(c) ? str(c) : "(none)");
        }
        bp_free(root);
    }
    free(doc);

    doc = with_head("<dict><key>k</key><string>first</string><key>k</key><string>last</string></dict>");
    rc = read_s(doc, strlen(doc), &root, why);
    check("duplicate_key: both entries kept, in order", rc == 0 && bp_count(root) == 2 && !strcmp(str(bp_value_at(root, 1)), "last"), why);
    if (rc == 0) bp_free(root);
    free(doc);

    static const char bom[] = "\xef\xbb\xbf<plist version=\"1.0\"><string>bom</string></plist>";
    rc = read_s(bom, sizeof bom - 1, &root, why);
    check("bom: a UTF-8 byte order mark is skipped", rc == 0 && str(root) && !strcmp(str(root), "bom"), why);
    if (rc == 0) bp_free(root);

    char *deep = nested(512);
    rc = read_s(deep, strlen(deep), &root, why);
    check("depth: 512 nested arrays are read", rc == 0, why);
    if (rc == 0) bp_free(root);
    free(deep);
    deep = nested(513);
    refused("depth: 513 nested arrays are malformed", deep, strlen(deep));
    free(deep);
    deep = nested(200000);
    refused("depth: 200000 nested arrays are refused without exhausting the stack", deep, strlen(deep));
    free(deep);

    size_t many = 200000;
    char *big = malloc(many * 9 + 32), *p = big;
    if (!big) return 1;
    p += sprintf(p, "<plist><array>");
    for (size_t i = 0; i < many; i++) p += sprintf(p, "<true/>\n ");
    sprintf(p, "</array></plist>");
    rc = read_s(big, strlen(big), &root, why);
    check("huge_count: an array of 200000 elements", rc == 0 && bp_count(root) == many, why);
    if (rc == 0) bp_free(root);
    free(big);

    /* Every strict prefix of a valid document is refused. */
    doc = with_head("<dict><key>a</key><array><string>s&amp;</string><integer>1</integer><data>AA==</data></array></dict>");
    size_t dn = strlen(doc), bad = 0;
    for (size_t k = 0; k + 2 < dn; k++) {   /* the last two bytes are '>' '\n': only then is it whole */
        root = NULL;
        if (read_s(doc, k, &root, why) != 4 || root) { bad++; if (root) bp_free(root); }
    }
    check("truncated: every strict prefix is malformed", bad == 0, "a prefix was read");
    free(doc);

    REFUSED("missing_close: a dict never closed", "<plist><dict><key>a</key><string>b</string></plist>");
    REFUSED("missing_close: a string never closed", "<plist><string>abc");
    REFUSED("mismatched_close: </array> for <dict>", "<plist><dict></array></plist>");
    REFUSED("unknown_element: <set>", "<plist><set/></plist>");
    REFUSED("unknown_element: <ustring>", "<plist><dict><key>a</key><ustring>x</ustring></dict></plist>");
    REFUSED("key_outside_dict: a key in an array", "<plist><array><key>a</key></array></plist>");
    REFUSED("key_without_value", "<plist><dict><key>a</key></dict></plist>");
    REFUSED("value_without_key", "<plist><dict><string>a</string></dict></plist>");
    REFUSED("two_roots", "<plist><string>a</string><string>b</string></plist>");
    REFUSED("no_root", "<plist></plist>");
    REFUSED("trailing: text after </plist>", "<plist><true/></plist>junk");
    REFUSED("text_in_dict", "<plist><dict>junk<key>a</key><true/></dict></plist>");
    REFUSED("entity: unknown &foo;", "<plist><string>&foo;</string></plist>");
    REFUSED("entity: unterminated &amp", "<plist><string>&amp</string></plist>");
    REFUSED("entity: &#0;", "<plist><string>&#0;</string></plist>");
    REFUSED("entity: a surrogate &#xD800;", "<plist><string>&#xD800;</string></plist>");
    REFUSED("entity: past U+10FFFF", "<plist><string>&#1114112;</string></plist>");
    REFUSED("entity: a huge reference", "<plist><string>&#99999999999999999999999;</string></plist>");
    REFUSED("entity: a DOCTYPE with an internal subset (entity definitions)",
            "<!DOCTYPE plist [<!ENTITY a \"aaaaaaaa\"><!ENTITY b \"&a;&a;&a;\">]><plist><string>&b;</string></plist>");
    REFUSED("utf8: an overlong sequence", "<plist><string>\xc0\xaf</string></plist>");
    REFUSED("utf8: a lone continuation byte", "<plist><string>\x80</string></plist>");
    REFUSED("utf8: a cut sequence", "<plist><string>\xe2\x98</string></plist>");
    REFUSED("utf8: an encoded surrogate", "<plist><string>\xed\xa0\x80</string></plist>");
    REFUSED("integer: past int64", "<plist><integer>99999999999999999999</integer></plist>");
    REFUSED("integer: empty", "<plist><integer></integer></plist>");
    REFUSED("integer: not digits", "<plist><integer>12a</integer></plist>");
    REFUSED("real: not a number", "<plist><real>two</real></plist>");
    REFUSED("data: not base64", "<plist><data>a*b=</data></plist>");
    REFUSED("data: cut padding", "<plist><data>AAA</data></plist>");
    REFUSED("true: with content", "<plist><true>x</true></plist>");
    REFUSED("element inside a string", "<plist><string><b>x</b></string></plist>");
    REFUSED("comment: never closed", "<plist><!-- x </plist>");
    REFUSED("cdata: never closed", "<plist><string><![CDATA[x</string></plist>");
    REFUSED("tag: never closed", "<plist><string");
    REFUSED("attribute: never closed", "<plist version=\"1.0><true/></plist>");
    REFUSED("empty input", "");
    REFUSED("binary, not XML", "bplist00\x08");

    printf("verdict_xmlplist_test: %d failure(s)\n", fails);
    if (fails) return 1;
    printf("PASS verdict_xmlplist_test\n");
    return 0;
}
