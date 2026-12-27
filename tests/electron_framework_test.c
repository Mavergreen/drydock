/*
 * tests/electron_framework_test.c -- src/electron/framework.c over frameworks built here, each read against a page
 * that can't be. argv[1] is reference/electron. With argv[2], a zip of an app, it prints what ef_read says of that
 * app's framework instead, for tests/electron_real_framework_test.sh.
 */
#include "electron/content_digests.h"
#include "electron/framework.h"
#include "walk.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

#ifndef MAP_ANON
#define MAP_ANON MAP_ANONYMOUS
#endif

static int fails;
#define CHECK(cond, ...) do { if (!(cond)) { \
    printf("FAIL line %d: ", __LINE__); printf(__VA_ARGS__); putchar('\n'); fails++; } } while (0)

static void *need(void *p) { if (!p) { perror("electron_framework_test"); exit(1); } return p; }

/* --- frameworks --- */

enum { X86 = 7, X86_64 = 0x01000007, ARM64 = 0x0100000c };
#define MH32 "\xce\xfa\xed\xfe"
#define MH64 "\xcf\xfa\xed\xfe"

typedef struct { uint8_t *p; size_t n; } buf;
/* TEXT is N bytes; CPU 0 ends a list. MAGIC NULL means the one that CPU has. */
typedef struct { uint32_t cpu; const char *text; size_t n; const char *magic; } part;

static void le32(uint8_t *p, uint32_t v) { for (int i = 0; i < 4; i++) p[i] = (uint8_t)(v >> (8 * i)); }
static void be32(uint8_t *p, uint32_t v) { for (int i = 0; i < 4; i++) p[i] = (uint8_t)(v >> (24 - 8 * i)); }

static uint32_t subtype(uint32_t cpu) { return cpu == ARM64 ? 0 : 3; }

static size_t put_image(uint8_t *at, const part *s) {
    memset(at, 0, 32);
    memcpy(at, s->magic ? s->magic : s->cpu >> 24 ? MH64 : MH32, 4);
    le32(at + 4, s->cpu);
    le32(at + 8, subtype(s->cpu));
    memcpy(at + 32, s->text, s->n);
    return 32 + s->n;
}

/* The parts, against each other. WIDE makes the 64-bit table. */
static buf fat(const part *s, int wide) {
    size_t n = 0, entry = wide ? 32 : 20, at;
    buf b;
    uint32_t count = 0;
    for (; s[count].cpu; count++) n += 32 + s[count].n;
    at = 8 + entry * count;
    b.n = at + n;
    b.p = need(calloc(1, b.n));
    be32(b.p, wide ? 0xcafebabfu : 0xcafebabeu);
    be32(b.p + 4, count);
    for (uint32_t i = 0; i < count; i++) {
        uint8_t *e = b.p + 8 + entry * i;
        size_t size = put_image(b.p + at, &s[i]);
        be32(e, s[i].cpu);
        be32(e + 4, subtype(s[i].cpu));
        be32(e + (wide ? 12 : 8), (uint32_t)at);
        be32(e + (wide ? 20 : 12), (uint32_t)size);
        at += size;
    }
    return b;
}

static buf thin(const part *s) {
    buf b = {need(malloc(32 + s->n)), 32 + s->n};
    put_image(b.p, s);
    return b;
}

/* ef_read of a copy of B that starts, or ends, where a page that can't be read does. */
static int read_guarded(const ec_content *c, buf b, int at_end, const char *plist, ef_info *out) {
    size_t page = (size_t)sysconf(_SC_PAGESIZE), room = (b.n + page - 1) / page * page + page;
    uint8_t *m = mmap(NULL, room + page, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0), *at;
    int rc;
    if (m == MAP_FAILED || mprotect(m, page, PROT_NONE) || mprotect(m + room, page, PROT_NONE)) need(NULL);
    at = at_end ? m + room - b.n : m + page;
    memcpy(at, b.p, b.n);
    rc = ef_read(c, at, b.n, plist, out);
    munmap(m, room + page);
    return rc;
}

/* --- the rules --- */

#define PAIR(chrome, electron) "\0Chrome/" chrome " Electron/" electron "\0"
#define URL "https://nodejs.org/download/release/v"
#define NODE(v) "\0" URL v "/node-v" v "-headers.tar.gz\0"
#define SENTINEL "dL7pKGdnNz796PbbjQWNKmHXBZaB9tsX"
#define V4 PAIR("69.0.3497.106", "4.0.0") NODE("10.11.0")
#define V14 PAIR("93.0.4577.82", "14.2.9") NODE("14.17.0")
#define F14 SENTINEL "\1\2" "10"
#define F15 SENTINEL "\1\6" "10110r"
#define TEXT(s) s, sizeof(s) - 1
#define X(s) {X86_64, TEXT(s), NULL}
#define A(s) {ARM64, TEXT(s), NULL}
#define I(s) {X86, TEXT(s), NULL}
#define A20 "aaaaaaaaaaaaaaaaaaaa"
#define A64 "1.2.3-" A20 A20 "aaaaaaaaaaaaaaaaaa"

/* A result is the value, or "?" and what the reason has to say, each part after a "|". Fuses are their states. */
typedef struct { const char *what, *plist; part s[4]; const char *electron, *chrome, *node, *fuses; } row;

static const row rows[] = {
    {"a release without fuses", "4.0.0", {X(V4)}, "4.0.0", "69.0.3497.106", "10.11.0", ""},
    {"a release with two", "14.2.9", {X(V14 F14)}, "14.2.9", "93.0.4577.82", "14.17.0", "10"},
    {"a removed fuse", "15.0.0", {X(PAIR("94.0.4606.31", "15.0.0") NODE("16.5.0") F15)},
     "15.0.0", "94.0.4606.31", "16.5.0", "10110r"},
    {"two slices that agree", "14.2.9", {X(V14 F14), A(V14 F14)}, "14.2.9", "93.0.4577.82", "14.17.0", "10"},
    {"a 32-bit slice is passed over", "14.2.9", {I(V4), X(V14 F14)}, "14.2.9", "93.0.4577.82", "14.17.0", "10"},
    {"a prerelease that the content lacks", "4.0.1-beta.2", {X(PAIR("69.0.3497.106", "4.0.1-beta.2") NODE("10.11.0-rc.1"))},
     "4.0.1-beta.2", "69.0.3497.106", "10.11.0-rc.1", ""},
    {"a version of 64 bytes", A64, {X(PAIR("1.2.3.4", A64))}, A64, "1.2.3.4", "?", ""},
    {"a Chrome version of 31 bytes", "4.0.0", {X(PAIR("1234567.1234567.1234567.1234567", "4.0.0"))},
     "4.0.0", "1234567.1234567.1234567.1234567", "?", ""},

    /* Electron and Chrome */
    {"one pair, twice", "4.0.0", {X(V4 V4)}, "4.0.0", "69.0.3497.106", "10.11.0", ""},
    {"strings that are only like it", "4.0.0",
     {X("\0Chrome/%s Electron/5.0.0\0 Chrome/1.2.3.4 Electron/5.0.0\0Chrome/1.2.3.4 Electron/\0Chrome/1.2.3 Electron/5.0.0"
        "\0Chrome/1.2.3.4\0Chrome/1.2.3.4.5 Electron/5.0.0\0Chrome/1..3.4 Electron/5.0.0\0" V4)},
     "4.0.0", "69.0.3497.106", "10.11.0", ""},
    {"no pair", "4.0.0", {X(NODE("10.11.0"))}, "?no |4.0.0", "?no |4.0.0", "10.11.0", "?isn't known"},
    {"a pair without its NUL", "4.0.0", {X(NODE("10.11.0") "\0Chrome/69.0.3497.106 Electron/4.0.0")},
     "?no ", "?no ", "10.11.0", "?isn't known"},
    {"a pair that goes on in the next slice", "4.0.0",
     {X("\0Chrome/69.0.3497.106 Electron/4.0.0"), A(V4)}, "?no |arm64", "?no |arm64", "?no |arm64", "?isn't known"},
    {"two pairs", "4.0.0", {X(V4 PAIR("70.0.0.1", "4.0.0"))}, "?more than one|69.0.3497.106|70.0.0.1",
     "?more than one|69.0.3497.106|70.0.0.1", "10.11.0", "?isn't known"},
    {"two pairs of one Chrome", "4.0.0", {X(V4 PAIR("69.0.3497.106", "4.0.1"))}, "?more than one|/4.0.0|/4.0.1",
     "?more than one|/4.0.0|/4.0.1", "10.11.0", "?isn't known"},
    {"slices of two Electrons", "4.0.0", {X(V4), A(PAIR("69.0.3497.106", "4.0.1") NODE("10.11.0"))},
     "?disagree|x86_64|/4.0.0|arm64|/4.0.1", "?disagree", "10.11.0", "?isn't known"},
    {"no pair in one slice", "4.0.0", {X(V4), A(NODE("10.11.0"))}, "?no |x86_64|/4.0.0|arm64|none", "?no ", "10.11.0",
     "?isn't known"},
    {"another version in Info.plist", "4.0.1", {X(V4)}, "?CFBundleVersion|4.0.0|4.0.1", "?CFBundleVersion|4.0.0|4.0.1",
     "10.11.0", "?isn't known"},
    {"no version in Info.plist", NULL, {X(V4)}, "?CFBundleVersion|4.0.0|none", "?CFBundleVersion", "10.11.0", "?isn't known"},
    {"a version of two numbers", "4.0", {X(PAIR("1.2.3.4", "4.0"))}, "?form|/4.0|4.0", "?form", "?", "?isn't known"},
    {"a version with a zero first", "04.0.0", {X(PAIR("1.2.3.4", "04.0.0"))}, "?form|04.0.0", "?form", "?", "?isn't known"},
    {"a version with an empty prerelease", "4.0.0-", {X(PAIR("1.2.3.4", "4.0.0-"))}, "?form", "?form", "?", "?isn't known"},
    {"a version with an empty identifier", "4.0.0-a..b", {X(PAIR("1.2.3.4", "4.0.0-a..b"))}, "?form", "?form", "?", "?isn't known"},
    {"a version with a build", "4.0.0+wvcus", {X(PAIR("1.2.3.4", "4.0.0+wvcus"))}, "?form|4.0.0+wvcus", "?form", "?",
     "?isn't known"},
    {"a version of 65 bytes", A64 "a", {X(PAIR("1.2.3.4", A64 "a"))}, "?form|aaaa\"", "?form", "?", "?isn't known"},
    {"a Chrome version of 32 bytes", "4.0.0", {X(PAIR("1234567.1234567.1234567.12345678", "4.0.0"))},
     "?form", "?form|12345678", "?", "?isn't known"},
    {"a Chrome version with a zero first", "4.0.0", {X(PAIR("69.0.03497.106", "4.0.0"))}, "?form", "?form|03497", "?",
     "?isn't known"},
    {"bytes that aren't text", "4.0.0", {X(PAIR("1.2.3.4", "\n\"\\\xff"))}, "?\\x0a\\x22\\x5c\\xff", "?form", "?", "?isn't known"},

    /* Node */
    {"two Nodes", "4.0.0", {X(V4 NODE("10.12.0"))}, "4.0.0", "69.0.3497.106", "?more than one|10.11.0|10.12.0", ""},
    {"one Node, twice", "4.0.0", {X(V4 NODE("10.11.0"))}, "4.0.0", "69.0.3497.106", "10.11.0", ""},
    {"slices of two Nodes", "4.0.0", {X(V4), A(PAIR("69.0.3497.106", "4.0.0") NODE("10.12.0"))}, "4.0.0", "69.0.3497.106",
     "?disagree|x86_64|10.11.0|arm64|10.12.0", ""},
    {"addresses that are only like it", "4.0.0",
     {X(V4 URL "9.0.0/node-v9.0.0.tar.gz\0" URL "9.0.0/node-v9.0.1-headers.tar.gz\0" URL "%s/node-v%s-headers.tar.gz\0"
        URL "/node-v-headers.tar.gz\0" "https://nodejs.org/download/nightly/v9.0.0/node-v9.0.0-headers.tar.gz")},
     "4.0.0", "69.0.3497.106", "10.11.0", ""},
    {"an address inside other bytes", "4.0.0", {X(PAIR("1.2.3.4", "4.0.0") "I" URL "10.11.0/node-v10.11.0-headers.tar.gzI")},
     "4.0.0", "1.2.3.4", "10.11.0", ""},
    {"an address right after another's version", "4.0.0",
     {X(V4 URL URL "9.0.0/node-v9.0.0-headers.tar.gz")}, "4.0.0", "69.0.3497.106", "?more than one|10.11.0|9.0.0", ""},
    {"an address right after a whole one", "4.0.0",
     {X(V4 URL "10.11.0/node-v10.11.0-headers.tar.gz" URL "9/node-v" URL "9.0.0/node-v9.0.0-headers.tar.gz")},
     "4.0.0", "69.0.3497.106", "?more than one|10.11.0|9.0.0", ""},
    {"an address cut off by the slice's end", "4.0.0",
     {X(PAIR("1.2.3.4", "4.0.0") URL "10.11.0/node-v10.11.0-headers.tar.g"), X("z" V4)}, "?", "?", "?no |none", "?isn't known"},
    {"a Node that isn't a version", "4.0.0", {X(PAIR("1.2.3.4", "4.0.0") NODE("10.11"))}, "4.0.0", "1.2.3.4", "?form|10.11", ""},
    {"a Node of 65 bytes", "4.0.0", {X(PAIR("1.2.3.4", "4.0.0") NODE(A64 "a"))}, "4.0.0", "1.2.3.4", "?form", ""},

    /* fuses */
    {"a sentinel before 12.0.0", "4.0.0", {X(V4 SENTINEL "\1\1" "1")}, "4.0.0", "69.0.3497.106", "10.11.0",
     "?table lists no fuses for Electron 4.0.0|framework holds some|version 1, count 1, \"1\""},
    {"no sentinel from 12.0.0", "14.2.9", {X(V14)}, "14.2.9", "93.0.4577.82", "14.17.0", "?no |none"},
    {"no sentinel in one slice", "14.2.9", {X(V14 F14), A(V14)}, "14.2.9", "93.0.4577.82", "14.17.0", "?no |x86_64|\"10\"|arm64|none"},
    {"two sentinels", "14.2.9", {X(V14 F14 SENTINEL "\1\2" "11")}, "14.2.9", "93.0.4577.82", "14.17.0",
     "?more than one|\"10\"|\"11\""},
    {"two sentinels that agree", "14.2.9", {X(V14 F14 F14)}, "14.2.9", "93.0.4577.82", "14.17.0", "?more than one|\"10\""},
    {"slices of other fuses", "14.2.9", {X(V14 F14), A(V14 SENTINEL "\1\2" "11")}, "14.2.9", "93.0.4577.82", "14.17.0",
     "?disagree|x86_64|\"10\"|arm64|\"11\""},
    {"another version byte", "14.2.9", {X(V14 SENTINEL "\2\2" "10")}, "14.2.9", "93.0.4577.82", "14.17.0", "?version 2, count 2"},
    {"a fuse too many", "14.2.9", {X(V14 SENTINEL "\1\3" "101")}, "14.2.9", "93.0.4577.82", "14.17.0", "?table lists 2 fuses for Electron 14.2.9|framework holds another number|count 3, \"101\""},
    {"a fuse too few", "14.2.9", {X(V14 SENTINEL "\1\1" "1")}, "14.2.9", "93.0.4577.82", "14.17.0", "?table lists 2 fuses for Electron 14.2.9|framework holds another number|count 1, \"1\""},
    {"a prerelease that has a fuse before the table", "12.0.0-beta.1", {X(PAIR("89.0.4328.0", "12.0.0-beta.1") SENTINEL "\1\1" "1")},
     "12.0.0-beta.1", "89.0.4328.0", "?", "?table lists no fuses for Electron 12.0.0-beta.1|framework holds some|count 1, \"1\""},
    {"a release with a fuse that the table lacks", "99.0.0", {X(PAIR("300.0.1.2", "99.0.0") SENTINEL "\1\12" "1011000111")},
     "99.0.0", "300.0.1.2", "?", "?table lists 9 fuses for Electron 99.0.0|framework holds another number|count 10, \"1011000111\""},
    {"another state", "14.2.9", {X(V14 SENTINEL "\1\2" "1\x90")}, "14.2.9", "93.0.4577.82", "14.17.0", "?state|\"1\\x90\""},
    {"another state in the second slice", "14.2.9", {X(V14 F14), A(V14 SENTINEL "\1\2" "12")}, "14.2.9", "93.0.4577.82",
     "14.17.0", "?state|\"10\"|\"12\""},
    {"fuses cut off by the slice's end", "14.2.9", {A(V14 SENTINEL "\1\2" "1"), X("0" V14 F14)}, "14.2.9", "93.0.4577.82",
     "14.17.0", "?cut off|count 2, \"1\""},
    {"a count cut off", "14.2.9", {X(V14 SENTINEL "\1")}, "14.2.9", "93.0.4577.82", "14.17.0", "?cut off"},
    {"a bare sentinel at the end", "14.2.9", {X(V14 SENTINEL)}, "14.2.9", "93.0.4577.82", "14.17.0", "?cut off"},
    {"half a sentinel at the end", "14.2.9", {X(V14 "dL7pKGdnNz796PbbjQWNKmHXBZaB9ts")}, "14.2.9", "93.0.4577.82", "14.17.0", "?no "},
    {"fuses of a version that isn't known", "14.2.8", {X(V14 F14)}, "?", "?", "14.17.0", "?isn't known|version 1, count 2, \"10\""},
    {"fuses of a version that has no order", "14.2.9-01", {X(PAIR("1.2.3.4", "14.2.9-01") F14)}, "14.2.9-01", "1.2.3.4", "?",
     "?14.2.9-01 can't be put in order|\"10\""},
    {"no fuses in a version that has no order", "14.2.9-01", {X(PAIR("1.2.3.4", "14.2.9-01"))}, "14.2.9-01", "1.2.3.4", "?",
     "?14.2.9-01 can't be put in order|none"},

    /* what the slices are */
    {"only a 32-bit slice", "4.0.0", {I(V4)}, "?64-bit", "?64-bit", "?64-bit", "?64-bit"},
    {"a slice that isn't Mach-O", "4.0.0", {X(V4), {ARM64, TEXT(V4), "abcd"}}, "?arm64|Mach-O", "?Mach-O", "?Mach-O", "?Mach-O"},
    {"a 64-bit slice with a 32-bit header", "4.0.0", {X(V4), {ARM64, TEXT(V4), MH32}}, "?arm64|Mach-O", "?", "?", "?"},
};

static void expect(const char *what, const char *field, const char *want, const char *got, const char *why) {
    char parts[256], *p;
    if (*want != '?') {
        CHECK(!strcmp(got, want) && !why, "%s: %s is \"%s\" (%s), not \"%s\"", what, field, got, why ? why : "no reason", want);
        return;
    }
    CHECK(!*got && why, "%s: %s is \"%s\" (%s), and can't be known", what, field, got, why ? why : "no reason");
    if (!why) return;
    for (const char *s = why; *s; s++) CHECK(*s >= ' ' && *s <= '~', "%s: %s's reason isn't printable", what, field);
    snprintf(parts, sizeof parts, "%s", want + 1);
    for (p = strtok(parts, "|"); p; p = strtok(NULL, "|"))
        CHECK(strstr(why, p), "%s: %s's reason lacks \"%s\": %s", what, field, p, why);
}

static void check_row(const ec_content *c, const row *r, buf b) {
    for (int at_end = 0; at_end < 2; at_end++) {
        ef_info i;
        char states[256] = "";
        size_t nf;
        const char *const *names = ec_fuses(c, r->plist ? r->plist : "", &nf);
        CHECK(!read_guarded(c, b, at_end, r->plist, &i), "%s: out of memory", r->what);
        for (size_t f = 0; f < i.nfuse && f < sizeof states - 1; f++) {
            states[f] = i.fuse[f].state;
            CHECK(f < nf && !strcmp(i.fuse[f].name, names[f]), "%s: fuse %zu is %s", r->what, f, i.fuse[f].name);
        }
        expect(r->what, "electron", r->electron, i.v.electron, i.why[0]);
        expect(r->what, "chrome", r->chrome, i.v.chrome, i.why[1]);
        expect(r->what, "node", r->node, i.v.node, i.why[2]);
        expect(r->what, "the fuses", r->fuses, states, i.fuse_why);
        ef_free(&i);
    }
}

static void test_rules(const ec_content *c) {
    for (size_t i = 0; i < sizeof rows / sizeof *rows; i++) {
        const row *r = &rows[i];
        buf b;
        if (!r->s[1].cpu) {
            b = thin(r->s);
            check_row(c, r, b);
            free(b.p);
        }
        for (int wide = 0; wide < 2; wide++) {
            b = fat(r->s, wide);
            check_row(c, r, b);
            free(b.p);
        }
    }
}

/* --- files that aren't what they say --- */

static void unknown(const ec_content *c, const char *what, buf b, const char *why) {
    row r = {what, "14.2.9", {{0, NULL, 0, NULL}}, why, why, why, why};
    check_row(c, &r, b);
}

static void test_damage(const ec_content *c) {
    static const part two[] = {X(V14 F14), A(V14 F14), {0, NULL, 0, NULL}};
    part nine[10] = {{0, NULL, 0, NULL}};
    buf b = {need(calloc(1, 1)), 0};
    ef_info i;
    unknown(c, "an empty file", b, "?Mach-O");
    b.n = 1;
    unknown(c, "a file of one byte", b, "?Mach-O");
    free(b.p);

    for (int s = 0; s < 9; s++) nine[s] = two[0];
    b = fat(nine, 0);
    unknown(c, "nine slices", b, "?9 64-bit slices");
    free(b.p);

    b = fat(two, 0);
    be32(b.p + 4, 0);
    unknown(c, "no slices", b, "?64-bit");
    be32(b.p + 4, 0xffffffffu);
    unknown(c, "a table that leaves the file", b, "?table");
    be32(b.p + 4, 2);
    be32(b.p + 8 + 20 + 12, (uint32_t)(32 + two[1].n + 1));
    unknown(c, "a slice that leaves the file", b, "?table");
    be32(b.p + 8 + 20 + 8, 0xfffffff0u);
    unknown(c, "a slice that starts past the file", b, "?table");
    free(b.p);

    /* any prefix, and any byte of the table changed */
    b = thin(two);
    for (size_t n = 0; n < b.n; n++) {
        buf cut = {b.p, n};
        CHECK(!read_guarded(c, cut, 1, "14.2.9", &i) && i.fuse_why, "%zu bytes of one slice are taken", n);
        ef_free(&i);
    }
    free(b.p);
    b = fat(two, 0);
    for (size_t n = 0; n < b.n; n++) {
        buf cut = {b.p, n};
        CHECK(!read_guarded(c, cut, 1, "14.2.9", &i) && !*i.v.electron && i.fuse_why, "%zu bytes of it are taken", n);
        ef_free(&i);
    }
    for (size_t at = 0; at < 48 + 32; at++)
        for (int bit = 0; bit < 8; bit++) {
            b.p[at] ^= (uint8_t)(1 << bit);
            CHECK(!read_guarded(c, b, 1, "14.2.9", &i), "byte %zu, bit %d: out of memory", at, bit);
            CHECK(!*i.v.electron == !!i.why[0] && !*i.v.chrome == !!i.why[1] && !*i.v.node == !!i.why[2]
                  && !i.nfuse == !!i.fuse_why, "byte %zu, bit %d: a value and a reason, or neither", at, bit);
            ef_free(&i);
            b.p[at] ^= (uint8_t)(1 << bit);
        }
    free(b.p);
}

/* --- time --- */

/* 32 MB of UNIT over and over, each ######## in it a number of its own, take seconds at most, and a short reason. */
static void test_flood(const ec_content *c, const char *unit, size_t n) {
    buf b = {need(malloc(32u << 20)), 32u << 20};
    ef_info i;
    part head = {X86_64, "", 0, NULL};
    size_t at = put_image(b.p, &head);
    memset(b.p + at, *unit, b.n - at);
    for (unsigned k = 0; n > 1 && at < b.n; k++) {
        size_t room = b.n - at, take = n < room ? n : room;
        char number[9];
        memcpy(b.p + at, unit, take);
        snprintf(number, sizeof number, "%08x", k);
        for (size_t j = 0; j + 8 <= take; j++)
            if (!memcmp(b.p + at + j, "########", 8)) memcpy(b.p + at + j, number, 8);
        at += take;
    }
    alarm(60);
    CHECK(!ef_read(c, b.p, b.n, "14.2.9", &i), "a flood: out of memory");
    alarm(0);
    CHECK(i.why[0] && i.why[2] && i.fuse_why, "a flood of %s is taken", unit);
    for (int w = 0; w < 4; w++) {
        const char *why = w < 3 ? i.why[w] : i.fuse_why;
        CHECK(!why || strlen(why) < 8192, "a reason of %zu bytes", why ? strlen(why) : 0);
    }
    ef_free(&i);
    free(b.p);
}

/* How often WHAT is in S. */
static int times(const char *s, const char *what) {
    int n = 0;
    for (; (s = strstr(s, what)); s += strlen(what)) n++;
    return n;
}

/* Two values that a reason has to cut, and that differ in one byte past the cut, or only in length. */
static void test_cut_values(const ec_content *c) {
#define A200 A20 A20 A20 A20 A20 A20 A20 A20 A20 A20
    static const char body[] = PAIR("1.2.3.4", A200 "b" A20) PAIR("1.2.3.4", A200 "c" A20) PAIR("1.2.3.4", A200 "b" A20 "a");
    part s = {X86_64, TEXT(body), NULL};
    buf b = thin(&s);
    char *shown[3], *at;
    ef_info i;
    CHECK(!ef_read(c, b.p, b.n, "14.2.9", &i) && i.why[0], "three long versions are taken");
    CHECK(times(i.why[0], "\"Chrome/1.2.3.4 ") == 3, "not three values: %s", i.why[0]);
    at = i.why[0];
    for (int k = 0; k < 3; k++) {
        shown[k] = at = strstr(at, "\"Chrome/1.2.3.4 ");
        at++;
    }
    for (int k = 0; k < 2; k++) shown[k + 1][-2] = 0;
    *strstr(shown[2], "; CFBundle") = 0;
    CHECK(strcmp(shown[0], shown[1]) && strcmp(shown[0], shown[2]), "different values look the same: %s", shown[0]);
    CHECK(strstr(shown[0], "aaa...\"") && strstr(shown[0], "245 bytes"), "the cut isn't said: %s", shown[0]);
    ef_free(&i);
    free(b.p);
}

/* One value of 32 MB is cut short in the reason. */
static void test_long_value(const ec_content *c) {
    static const char pair[] = "\0Chrome/1.2.3.4 Electron/1.2.3-";
    part s = {X86_64, need(malloc(32u << 20)), 32u << 20, NULL};
    char *body = (char *)s.text;
    ef_info i;
    buf b;
    memset(body, 'a', s.n);
    memcpy(body, pair, sizeof pair - 1);
    body[s.n - 1] = 0;
    b = thin(&s);
    CHECK(!ef_read(c, b.p, b.n, "14.2.9", &i) && i.why[0] && strlen(i.why[0]) < 400, "a long version isn't cut short");
    ef_free(&i);
    free(b.p);
    free(body);
}

static void test_many_slices(const ec_content *c, uint32_t cpu) {
    uint32_t count = 600000;
    buf b = {need(calloc(count, 52)), 0};
    ef_info i;
    part s = {cpu, "", 0, NULL};
    size_t at = 8 + 20 * (size_t)count;
    be32(b.p, 0xcafebabeu);
    be32(b.p + 4, count - 1);
    for (uint32_t k = 0; k + 1 < count; k++) {
        be32(b.p + 8 + 20 * k, cpu);
        be32(b.p + 8 + 20 * k + 8, (uint32_t)at);
        be32(b.p + 8 + 20 * k + 12, 32);
        at += put_image(b.p + at, &s);
    }
    b.n = at;
    alarm(60);
    CHECK(!ef_read(c, b.p, b.n, "14.2.9", &i) && i.why[0] && strstr(i.why[0], "64-bit"), "%u slices are taken", count - 1);
    alarm(0);
    ef_free(&i);
    free(b.p);
}

static void test_time(const ec_content *c) {
#define FLOOD(s) test_flood(c, TEXT(s))
    FLOOD("\0");
    FLOOD("X");
    FLOOD("Chrome/");
    FLOOD("\0Chrome/1.2.3.4 Electron/########\0");
    FLOOD("\0Chrome/1.2.3.4 Electron/1.2.3-########");
    FLOOD("Electron/1.2.3-");
    FLOOD(URL);
    FLOOD(URL "########");
    FLOOD(URL "1.2.3-########/node-v1.2.3-########-headers.tar.gz");
    FLOOD(SENTINEL "\1\2" "10");
    FLOOD(SENTINEL "\1\xff########");
    test_long_value(c);
    test_many_slices(c, X86);
    test_many_slices(c, X86_64);
}

/* --- a real app --- */

typedef struct { uint8_t *p; size_t n; char version[128]; } real;

static int ends(const char *s, const char *with) {
    size_t n = strlen(s), w = strlen(with);
    return n >= w && !strcmp(s + n - w, with);
}

static int visit(const mw_member *m, void *ctx) {
#define FW ".app/Contents/Frameworks/Electron Framework.framework/Versions/A/"
    static const char key[] = "<key>CFBundleVersion</key>";
    real *r = ctx;
    if (!m->data) return 0;
    if (ends(m->address, FW "Electron Framework")) {
        r->p = need(malloc(m->size));
        r->n = m->size;
        memcpy(r->p, m->data, r->n);
    } else if (ends(m->address, FW "Resources/Info.plist")) {
        char *text = need(calloc(1, m->size + 1)), *at;
        memcpy(text, m->data, m->size);
        if ((at = strstr(text, key))) sscanf(at + strlen(key), " <string>%127[^<]", r->version);
        free(text);
    }
    return r->p && *r->version;
}

static int print_real(const ec_content *c, const char *zip) {
    static const char *const names[] = {"electron", "chrome", "node"};
    real r = {NULL, 0, ""};
    ef_info i;
    int rc = mw_walk(zip, &MW_DEFAULT_LIMITS, visit, &r);
    if (rc != 1) { fprintf(stderr, "%s: no framework with an Info.plist (%d)\n", zip, rc); return 1; }
    if (ef_read(c, r.p, r.n, r.version, &i)) need(NULL);
    for (int k = 0; k < 3; k++) {
        const char *v = k == 0 ? i.v.electron : k == 1 ? i.v.chrome : i.v.node;
        printf("%s %s\n", names[k], i.why[k] ? i.why[k] : v);
    }
    printf("fuses");
    if (i.fuse_why) printf(" %s", i.fuse_why);
    for (size_t f = 0; f < i.nfuse; f++)
        printf(" %s=%s", i.fuse[f].name, i.fuse[f].state == '1' ? "on" : i.fuse[f].state == '0' ? "off" : "removed");
    putchar('\n');
    ef_free(&i);
    free(r.p);
    return 0;
}

int main(int argc, char **argv) {
    ec_content *c = NULL;
    char why[512];
    int rc;
    if (argc != 2 && argc != 3) { fprintf(stderr, "usage: electron_framework_test REFERENCE [ZIP]\n"); return 2; }
    if (ec_open(argv[1], ec_digests, sizeof ec_digests / sizeof *ec_digests, &c, why, sizeof why)) {
        printf("FAIL: the pinned content is refused: %s\n", why);
        return 1;
    }
    if (argc == 3) {
        rc = print_real(c, argv[2]);
        ec_free(c);
        return rc;
    }
    test_rules(c);
    test_damage(c);
    test_cut_values(c);
    test_time(c);
    ec_free(c);
    if (!fails) puts("PASS: electron_framework_test");
    return fails != 0;
}
