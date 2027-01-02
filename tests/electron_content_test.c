/*
 * tests/electron_content_test.c -- src/electron/content.c and hfsname.c over the pinned content, and over changed
 * copies of it made in a scratch directory. argv[1] is reference/electron; argv[2] tests/data/electron-hfs-names.tsv.
 */
#include "electron/content.h"
#include "electron/configuration.h"
#include "electron/content_digests.h"
#include "electron/hfsname.h"
#include "sha256hex.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static int fails;
#define CHECK(cond, ...) do { if (!(cond)) { \
    printf("FAIL line %d: ", __LINE__); printf(__VA_ARGS__); putchar('\n'); fails++; } } while (0)

enum { NPINNED = sizeof ec_digests / sizeof *ec_digests, NMAX = NPINNED + 2 };
#define EXPORTS "node-exports/24.24.0-mavericks.15.txt"

static void *need(void *p) { if (!p) { perror("electron_content_test"); exit(1); } return p; }

/* --- a copy of the content, whose files a test changes before it opens it --- */

typedef struct { char name[64]; char *text; size_t n; char sha[65]; } file;
typedef struct { file f[NMAX]; int n; ec_digest own[NMAX]; } copy;

static const char *pinned_dir;

static char *slurp(const char *path, size_t *n) {
    FILE *f = need(fopen(path, "rb"));
    char *s = need(malloc(4u << 20));
    *n = fread(s, 1, (4u << 20) - 1, f);
    s[*n] = 0;
    fclose(f);
    return s;
}

static copy *fresh(void) {
    copy *c = need(calloc(1, sizeof *c));
    for (; c->n < NPINNED; c->n++) {
        char path[4096];
        snprintf(path, sizeof path, "%s/%s", pinned_dir, ec_digests[c->n].name);
        snprintf(c->f[c->n].name, sizeof c->f[c->n].name, "%s", ec_digests[c->n].name);
        c->f[c->n].text = slurp(path, &c->f[c->n].n);
    }
    return c;
}

static file *get(copy *c, const char *name) {
    for (int i = 0; i < c->n; i++) if (!strcmp(c->f[i].name, name)) return &c->f[i];
    printf("FAIL: no %s in the copy\n", name);
    exit(1);
}

static void set(file *f, const char *text) {
    free(f->text);
    f->text = need(strdup(text));
    f->n = strlen(text);
}

static void add(copy *c, const char *name, const char *text) {
    snprintf(c->f[c->n].name, sizeof c->f[c->n].name, "%s", name);
    set(&c->f[c->n++], text);
}

static void drop(copy *c, const char *name) {
    file *f = get(c, name);
    free(f->text);
    *f = c->f[--c->n];
}

/* The first OLD in F becomes NEW. */
static void edit(file *f, const char *old, const char *new) {
    char *at = strstr(f->text, old), *s;
    if (!at) { printf("FAIL: %s has no %s\n", f->name, old); exit(1); }
    s = need(malloc(f->n + strlen(new) + 1));
    f->n = (size_t)sprintf(s, "%.*s%s%s", (int)(at - f->text), f->text, new, at + strlen(old));
    free(f->text);
    f->text = s;
}

static void digest(file *f) { dd_sha256_hex(f->text, f->n, f->sha); }

/* content.json's digest of NAME, wherever it is, made NAME's own. */
static void agree(copy *c, const char *name) {
    char path[80];
    snprintf(path, sizeof path, "content/%s", name);
    file *f = get(c, path), *m = get(c, "content/content.json");
    for (int i = 0; i < NPINNED; i++)
        if (!strcmp(ec_digests[i].name, path)) {
            digest(f);
            while (strcmp(ec_digests[i].sha256, f->sha) && strstr(m->text, ec_digests[i].sha256))
                edit(m, ec_digests[i].sha256, f->sha);
        }
}

/* Writes C out and opens it: with the pinned table, or with one of C's own digests. Frees C. */
static int open_copy(copy *c, int pinned, ec_content **out, char *why, size_t whysz) {
    char dir[] = "/tmp/drydock-electron-content.XXXXXX", path[256];
    ec_digest *own = c->own;
    int rc;
    need(mkdtemp(dir));
    snprintf(path, sizeof path, "%s/content", dir); mkdir(path, 0755);
    snprintf(path, sizeof path, "%s/node-exports", dir); mkdir(path, 0755);
    for (int i = 0; i < c->n; i++) {
        FILE *f;
        snprintf(path, sizeof path, "%s/%s", dir, c->f[i].name);
        f = need(fopen(path, "wb"));
        fwrite(c->f[i].text, 1, c->f[i].n, f);
        fclose(f);
        digest(&c->f[i]);
        own[i].name = c->f[i].name;
        own[i].sha256 = c->f[i].sha;
    }
    rc = pinned ? ec_open(dir, ec_digests, NPINNED, out, why, whysz) : ec_open(dir, own, (size_t)c->n, out, why, whysz);
    for (int i = 0; i < c->n; i++) {
        snprintf(path, sizeof path, "%s/%s", dir, c->f[i].name);
        unlink(path);
    }
    snprintf(path, sizeof path, "%s/content", dir); rmdir(path);
    snprintf(path, sizeof path, "%s/node-exports", dir); rmdir(path);
    if (rmdir(dir)) perror(dir);
    return rc;
}

static void free_copy(copy *c) {
    for (int i = 0; i < c->n; i++) free(c->f[i].text);
    free(c);
}

enum { OWN, PINNED };

static void refused(int line, copy *c, int pinned, const char *a, const char *b) {
    ec_content *e = NULL;
    char why[512];
    int rc = open_copy(c, pinned, &e, why, sizeof why);
    if (rc != 1 || e || !strstr(why, a) || !strstr(why, b)) {
        printf("FAIL line %d: %d and \"%s\", not 1 with \"%s\" and \"%s\"\n", line, rc, why, a, b);
        fails++;
    }
    ec_free(e);
    free_copy(c);
}
#define REFUSED(c, pinned, a, b) refused(__LINE__, c, pinned, a, b)

/* --- the tests --- */

static void test_inventory(const ec_content *c) {
    static const struct { const char *version, *id; ec_inventory_status expected; } cases[] = {
        {"4.0.0", "api:BrowserWindow", EC_INV_UNVERIFIED},
        {"4.0.1", "api:BrowserWindow", EC_INV_UNVERIFIED},
        {"45.8.2", "api:BrowserWindow", EC_INV_UNVERIFIED},
        {"4.0.0-beta.1", "api:BrowserWindow", EC_INV_OUT_OF_RANGE},
        {"45.8.3", "api:BrowserWindow", EC_INV_OUT_OF_RANGE},
        {"46.0.0-beta.1", "cap:nonsense", EC_INV_OUT_OF_RANGE},
        {"", "cap:nonsense", EC_INV_INVALID_VERSION},
        {"28.03.3", "api:BrowserWindow", EC_INV_INVALID_VERSION},
        {"28.3.3", "cap:nonsense", EC_INV_ABSENT},
        {"14.0.0-beta.1", "api:remote@renderer", EC_INV_UNVERIFIED},
        {"14.0.0", "api:remote@renderer", EC_INV_ABSENT},
        {"36.8.0-beta.1", "api:BrowserWindow#setAccentColor", EC_INV_ABSENT},
        {"36.8.0", "api:BrowserWindow#setAccentColor", EC_INV_UNVERIFIED},
        {"37.0.0", "api:BrowserWindow#setAccentColor", EC_INV_ABSENT},
        {"37.2.1", "api:BrowserWindow#setAccentColor", EC_INV_ABSENT},
        {"37.3.0", "api:BrowserWindow#setAccentColor", EC_INV_UNVERIFIED}
    };
    CHECK(!ec_release_known(c, "4.0.1") && ec_has_id(c, "api:remote@renderer"), "unversioned queries changed");
    for (size_t i = 0; i < sizeof cases / sizeof *cases; i++) {
        ec_inventory_status got = ec_inventory_lookup(c, cases[i].version, cases[i].id);
        CHECK(got == cases[i].expected, "%s at %s: got %d, expected %d",
              cases[i].id, cases[i].version, got, cases[i].expected);
    }
}

static void test_answers(const ec_content *c) {
    static const struct { const char *v; size_t n; } fuses[] = {{"4.0.0", 0}, {"9.4.4", 0}, {"12.0.0-beta.1", 0},
        {"14.2.9", 2}, {"15.0.0-beta.1", 2}, {"15.0.0", 6}, {"28.3.3", 7}, {"44.12.2", 9}, {"45.8.2", 9},
        {"45.8", 0}, {"", 0}, {"v45.8.2", 0}};
    size_t n;
    CHECK(ec_release_known(c, "44.12.2") && ec_release_known(c, "4.0.0"), "a pinned release isn't known");
    CHECK(!ec_release_known(c, "45.8.3") && !ec_release_known(c, "46.0.0-beta.1"), "a release that isn't pinned is known");
    CHECK(ec_has_id(c, "cap:node-major") && ec_has_id(c, "api:AppShimHost") && !ec_has_id(c, "cap:nonsense"), "ids");
    for (size_t i = 0; i < sizeof fuses / sizeof *fuses; i++) {
        const char *const *f = ec_fuses(c, fuses[i].v, &n);
        CHECK(n == fuses[i].n && !f == !n, "%s has %zu fuses, not %zu", fuses[i].v, n, fuses[i].n);
        CHECK(!f || !strcmp(f[0], "run_as_node"), "%s's first fuse is %s", fuses[i].v, f[0]);
    }
    const char *const *f = ec_fuses(c, "45.8.2", &n);
    CHECK(f && n == 9 && !strcmp(f[8], "wasm_trap_handlers"), "the last fuse");
    for (int major = 18; major <= 24; major += 6) {
        const ec_node *node = ec_node_for(c, major);
        CHECK(node->major == 24 && node->minor == 24 && node->modules == 137 && node->napi == 10
              && !strcmp(node->floor, "24.24.0-mavericks.15") && !strcmp(node->cxx_product, "libcxx22"),
              "the node item for %d is %s", major, node->floor);
        CHECK(ec_node_exports(c, node, "_napi_create_function") && ec_node_exports(c, node, "_uv_async_init"),
              "an export isn't found");
        CHECK(!ec_node_exports(c, node, "_SSL_new") && !ec_node_exports(c, node, "_napi_nonsense")
              && !ec_node_exports(c, node, "napi_create_function"), "a name that isn't exported is found");
    }
}

static void test_versions(void) {
    /* each before the next; SemVer 2.0.0's own example among them */
    static const char *const order[] = {"4.0.0", "9.4.4", "10.0.0", "15.0.0-alpha", "15.0.0-alpha.1", "15.0.0-alpha.beta",
        "15.0.0-beta", "15.0.0-beta.2", "15.0.0-beta.11", "15.0.0-beta.99999999999999999999", "15.0.0-beta.x", "15.0.0-rc.1",
        "15.0.0", "15.0.2", "15.0.10", "15.2.0", "15.99999999999999999999.0"};
    static const char *const bad[] = {"", "15", "15.0", "15.0.0.0", "015.0.0", "15.0.0-", "15.0.0-beta.", "15.0.0-beta.01",
        "15.0.0+x", "v15.0.0", "15.0.0 ", "-1.0.0", "15..0", "15.0.0-a_b"};
    enum { N = sizeof order / sizeof *order, B = sizeof bad / sizeof *bad };
    for (int i = 0; i < N; i++)
        for (int j = 0; j < N; j++) {
            int r = ec_version_cmp(order[i], order[j]);
            CHECK((r > 0) - (r < 0) == (i > j) - (i < j), "%s against %s is %d", order[i], order[j], r);
        }
    for (int i = 0; i < B; i++)
        CHECK(ec_version_cmp(bad[i], "0.0.0-0") < 0 && ec_version_cmp("0.0.0-0", bad[i]) > 0
              && !ec_version_cmp(bad[i], bad[(i + 1) % B]), "\"%s\" isn't before every version", bad[i]);
}

static char *unhex(const char *s) {
    size_t n = strlen(s) / 2;
    char *out = need(calloc(1, n + 1));
    for (size_t i = 0; i < n; i++) { unsigned v; sscanf(s + 2 * i, "%2x", &v); out[i] = (char)v; }
    return out;
}

static void name_is(int line, char *got, const char *want) {
    if (!got || strcmp(got, want)) { printf("FAIL line %d: \"%s\", not \"%s\"\n", line, got ? got : "(null)", want); fails++; }
    free(got);
}
#define NAME_IS(got, want) name_is(__LINE__, got, want)

static int one_name(const ec_content *c, const char *a, const char *b) {
    char *x = need(hn_fold(c, a)), *y = need(hn_fold(c, b));
    int same = !strcmp(x, y);
    free(x);
    free(y);
    return same;
}

static void test_names(const ec_content *c, const char *table) {
    char line[1024], name[256], stored[512], key[512];
    FILE *f = need(fopen(table, "r"));
    int rows = 0;
    while (fgets(line, sizeof line, f)) {
        char *n, *s, *k;
        if (*line == '#') continue;
        if (sscanf(line, "%255s %511s %511s", name, stored, key) != 3) { CHECK(0, "a row of %s", table); continue; }
        n = unhex(name); s = unhex(stored); k = unhex(key);
        NAME_IS(hn_stored(c, n), s);
        NAME_IS(hn_fold(c, n), k);
        free(n); free(s); free(k);
        rows++;
    }
    fclose(f);
    CHECK(rows > 20, "%d rows in %s", rows, table);
    CHECK(one_name(c, "README", "readme"), "README and readme are two names");
    CHECK(one_name(c, "\xC3\xA9", "e\xCC\x81"), "the two forms of e with acute are two names");
    CHECK(!one_name(c, "\xC3\x9F", "ss"), "sharp s and ss are one name");
    CHECK(!one_name(c, "\xE2\x84\xAA", "k"), "the Kelvin sign and k are one name");
    CHECK(!one_name(c, "a\xFF", "a\xFE"), "two names that aren't UTF-8 are one");
}

/* What HFS+ on 10.9.5 lists after a file of that name is made. */
static void test_names_that_are_not_utf8(const ec_content *c) {
    static const char *const t[][2] = {{"a\xFF" "b", "a%FFb"}, {"a\x80" "b", "a%80b"}, {"a\xC0\xAF" "b", "a%C0%AFb"},
        {"a\xC3", "a%C3"}, {"a\xE2\x84" "b", "a%E2%84b"}, {"a\xE0\x80\xAF" "b", "a%E0%80%AFb"},
        {"a\xED\xA0\x80" "b", "a%ED%A0%80b"}, {"a\xF0\x9F\x98" "b", "a%F0%9F%98b"},
        {"a\xF4\x90\x80\x80" "b", "a%F4%90%80%80b"}, {"a\xF8\x88\x80\x80\x80" "b", "a%F8%88%80%80%80b"},
        {"q\xCC\x81\xCC\xA3\xFFz", "q\xCC\xA3\xCC\x81%FFz"}};
    for (size_t i = 0; i < sizeof t / sizeof *t; i++) NAME_IS(hn_stored(c, t[i][0]), t[i][1]);
}

static copy *with_inventory_edit(const char *old, const char *replacement) {
    copy *c = fresh();
    edit(get(c, "content/inventory.json"), old, replacement);
    agree(c, "inventory.json");
    return c;
}

static void test_inventory_copies(void) {
    /* Synthetic status mappings only. The pinned inventory has only unverified entries. */
    static const struct { const char *text; ec_inventory_status status; } cases[] = {
        {"\"full\"", EC_INV_FULL}, {"\"partial\",\"notes\":\"fixture\"", EC_INV_PARTIAL},
        {"\"unavailable\"", EC_INV_UNAVAILABLE}
    };
    static const char range[] = "[[\"44.9.0\",null]]";
    static const char *const bad[] = {
        "[]", "[[\"44.9.0\"]]", "[[\"44.9.0\",42]]", "[[\"4.0.1\",null]]",
        "[[\"4.0.0\",\"4.0.0\"]]", "[[\"4.0.0\",null],[\"4.1.0\",null]]",
        "[[\"4.0.0\",\"4.1.0\"],[\"4.1.0\",null]]"
    };
    for (size_t i = 0; i < sizeof cases / sizeof *cases; i++) {
        copy *c = with_inventory_edit("\"unverified\"", cases[i].text);
        ec_content *e = NULL;
        char why[512];
        CHECK(!open_copy(c, OWN, &e, why, sizeof why), "inventory status refused: %s", why);
        if (e) {
            CHECK(ec_inventory_lookup(e, "44.9.0", "api:AppShimHost") == cases[i].status, "wrong status %s", cases[i].text);
            CHECK(ec_inventory_lookup(e, "44.8.0", "api:AppShimHost") == EC_INV_ABSENT, "status before range");
        }
        ec_free(e);
        free_copy(c);
    }
    for (size_t i = 0; i < sizeof bad / sizeof *bad; i++)
        REFUSED(with_inventory_edit(range, bad[i]), OWN, "inventory.json", "invalid ranges");
    REFUSED(with_inventory_edit("\"unverified\"", "\"other\""), OWN, "inventory.json", "invalid status");
    REFUSED(with_inventory_edit("\"api:AppShimHost\"", "\"api:BrowserWindow\""), OWN, "inventory.json", "duplicate id");
    REFUSED(with_inventory_edit("\"releases\":[\"4.0.0\"", "\"releases\":[\"4.1.0\""),
            OWN, "inventory.json", "unordered release");
    REFUSED(with_inventory_edit("\"releases\":[\"4.0.0\"", "\"releases\":[\"4.2.0\""),
            OWN, "inventory.json", "unordered release");
}

static void test_refusals(void) {
    copy *c = fresh();
    ec_content *e = NULL;
    char why[512];

    CHECK(!open_copy(c, PINNED, &e, why, sizeof why), "an unchanged copy is refused: %s", why);
    ec_free(e);
    free_copy(c);

    c = fresh(); edit(get(c, "content/classes.json"), "\"kind\":\"any\"", "\"kind\":\"anz\"");
    REFUSED(c, PINNED, "content/classes.json", "this program's");
    c = fresh(); edit(get(c, "content/classes.json"), "\"kind\":\"any\"", "\"kind\":\"anz\""); agree(c, "classes.json");
    REFUSED(c, PINNED, "content/classes.json", "this program's");
    c = fresh(); edit(get(c, "content/classes.json"), "\"kind\":\"any\"", "\"kind\":\"anz\"");
    REFUSED(c, OWN, "content/classes.json", "isn't content.json's");
    c = fresh(); edit(get(c, "content/classes.json"), "\"kind\":\"any\"", "\"kind\":\"anz\""); agree(c, "classes.json");
    CHECK(!open_copy(c, OWN, &e, why, sizeof why), "a copy that agrees with itself is refused: %s", why);
    ec_free(e);
    free_copy(c);
    c = fresh(); edit(get(c, "fuses.tsv"), "12.0.0", "12.0.1");
    REFUSED(c, PINNED, "fuses.tsv", "this program's");

    c = fresh(); edit(get(c, "content/content.json"), "\"interface\":1", "\"interface\":2");
    REFUSED(c, OWN, "content/content.json", "interface");
    c = fresh(); edit(get(c, "content/runtime.json"), "\"interface\":1", "\"interface\":2"); agree(c, "runtime.json");
    REFUSED(c, OWN, "content/runtime.json", "interface");
    c = fresh(); edit(get(c, "content/runtime.json"), "\"content\":0", "\"content\":1"); agree(c, "runtime.json");
    REFUSED(c, OWN, "content/runtime.json", "interface and content");

    c = fresh(); add(c, "content/extra.json", "{\"content\":0,\"interface\":1}");
    REFUSED(c, OWN, "content/extra.json", "doesn't name it");
    c = fresh(); add(c, "content/extra.json", "{\"content\":0,\"interface\":1}");
    REFUSED(c, PINNED, "content/extra.json", "not a file of");
    c = fresh(); add(c, "stray.txt", "x\n");
    REFUSED(c, PINNED, "stray.txt", "not a file of");
    for (int i = 0; i < 6; i++) {
        static const char *const finder[] = {".DS_Store", "content/.DS_Store", "node-exports/.DS_Store", "._content",
            "content/._classes.json", "node-exports/._24.24.0-mavericks.15.txt"};
        c = fresh(); add(c, finder[i], "x");
        /* and an open that skips it still sees the stranger beside it */
        CHECK(!open_copy(c, PINNED, &e, why, sizeof why), "%s is refused: %s", finder[i], why);
        ec_free(e);
        e = NULL;
        add(c, i % 2 ? "content/.other" : "stray.txt", "x");
        REFUSED(c, PINNED, i % 2 ? "content/.other" : "stray.txt", "not a file of");
    }
    for (int i = 0; i < NPINNED; i++) {
        c = fresh(); drop(c, ec_digests[i].name);
        REFUSED(c, PINNED, ec_digests[i].name, "No such file");
        c = fresh(); drop(c, ec_digests[i].name);
        REFUSED(c, OWN, ec_digests[i].name, "missing");
    }

    c = fresh(); edit(get(c, "content/vocabulary.json"), "\"content\":0", "\"content\":0,\"content\":0"); agree(c, "vocabulary.json");
    REFUSED(c, OWN, "content/vocabulary.json", "duplicate");
    c = fresh(); edit(get(c, "hfs-names.json"), "\"0041\": \"0061\"", "\"0041\": \"0061\", \"0041\": \"0061\"");
    REFUSED(c, OWN, "hfs-names.json", "duplicate");
    c = fresh(); edit(get(c, "hfs-names.json"), "\"0041\": \"0061\"", "\"0041\": \"61\"");
    REFUSED(c, OWN, "hfs-names.json", "tables");
    c = fresh(); edit(get(c, "fuses.tsv"), "12.0.0", "16.0.0");
    REFUSED(c, OWN, "fuses.tsv", "older");
    c = fresh(); edit(get(c, "fuses.tsv"), "\t12.0.0", " 12.0.0");
    REFUSED(c, OWN, "fuses.tsv", "line 1");
}

#define N24 "{\"cxx_runtime\":{\"min_version\":\"22.1.8-mavericks.50\",\"product\":\"libcxx22\"},\"floor\":\"24.24.0-mavericks.15\",\"modules\":137,\"napi\":10}"
#define N26 "{\"cxx_runtime\":{\"min_version\":\"23.1.0-mavericks.1\",\"product\":\"libcxx23\"},\"floor\":\"26.3.1-mavericks.2\",\"modules\":147,\"napi\":11}"

static copy *with_nodes(const char *nodes) {
    copy *c = fresh();
    edit(get(c, "content/requirements.json"), N24, nodes);
    agree(c, "requirements.json");
    return c;
}

static void test_two_nodes(void) {
    static const char *const orders[] = {N24 "," N26, N26 "," N24};
    for (int i = 0; i < 2; i++) {
        copy *c = with_nodes(orders[i]);
        ec_content *e = NULL;
        char why[512];
        add(c, "node-exports/26.3.1-mavericks.2.txt", "_napi_create_function\n_only_in_26\n");
        CHECK(!open_copy(c, OWN, &e, why, sizeof why), "two nodes are refused: %s", why);
        if (e) {
            const ec_node *a = ec_node_for(e, 24), *b = ec_node_for(e, 26);
            CHECK(a->major == 24 && a->modules == 137 && b->major == 26 && b->minor == 3 && b->modules == 147
                  && !strcmp(b->cxx_product, "libcxx23"), "order %d: a major doesn't get its own item", i);
            CHECK(ec_node_for(e, 18) == b && ec_node_for(e, 25) == b && ec_node_for(e, 28) == b,
                  "order %d: a major without an item doesn't get the highest", i);
            CHECK(ec_node_exports(e, b, "_only_in_26") && !ec_node_exports(e, a, "_only_in_26")
                  && ec_node_exports(e, a, "_uv_async_init") && !ec_node_exports(e, b, "_uv_async_init"),
                  "order %d: an item has the other's exports", i);
        }
        ec_free(e);
        free_copy(c);
    }
    REFUSED(with_nodes(N24 "," N26), OWN, "node-exports/26.3.1-mavericks.2.txt", "missing");
    REFUSED(with_nodes(N24 "," N24), OWN, "content/requirements.json", "two node items");
    REFUSED(with_nodes(""), OWN, "content/requirements.json", "no node");
}

static const json_t *option_value(void *context, const eo_write *w) {
    json_t **values = context;
    return values[w->choice * 2 + w->branch + w->key];
}

static void test_ordered(const ec_content *content, json_t *app, json_t *handlers) {
    const eo_key preload = {"preload",7}, opaque = {NULL,0}, node = {"nodeIntegration",15};
    const eo_branch paths[] = {{&preload,1},{&preload,1}}, spread = {&opaque,1}, integration = {&node,1};
    eo_choice choices[] = {{paths,2},{&spread,1},{&integration,1}};
    json_t *absolute = need(json_string("/x.js")), *relative = need(json_string("relative"));
    json_t *values[] = {absolute,absolute,NULL,NULL,json_true(),NULL};
    ecf_ordered site = {"44.12.2","browser-window",app,handlers,choices,1,0,0,option_value,values};
    ecm_answer a = ecf_classify_ordered(content, &site);
    CHECK(a.outcome == ECM_SUPPORTED && !strcmp(a.id,"A1-sandboxed"), "same class across alternatives");
    values[1] = relative;
    CHECK(ecf_classify_ordered(content,&site).outcome == ECM_UNSUPPORTED, "incompatible branches");
    site.count = 2;
    CHECK(ecf_classify_ordered(content,&site).outcome == ECM_UNRESOLVED, "spread obscures earlier write");
    site.count = 3;
    CHECK(ecf_classify_ordered(content,&site).outcome == ECM_UNSUPPORTED, "later known incompatible write");
    site.truncated = 1;
    CHECK(ecf_classify_ordered(content,&site).outcome == ECM_UNRESOLVED, "unseen suffix");
    json_object_set_new(app, "remote_package", json_true());
    CHECK(ecf_classify_ordered(content,&site).outcome == ECM_UNSUPPORTED, "independent app failure wins");
    site.truncated = 0;
    eo_choice oversized[13];
    for (size_t i = 0; i < 13; i++) oversized[i] = (eo_choice){paths,2};
    site.choices = oversized;
    site.count = 13;
    CHECK(ecf_classify_ordered(content,&site).outcome == ECM_UNSUPPORTED, "app failure despite overflow");
    json_object_set_new(app, "remote_package", json_false());
    CHECK(ecf_classify_ordered(content,&site).outcome == ECM_UNRESOLVED, "no partial expansion");
    site.choices = choices;
    site.count = 3;
    choices[1] = (eo_choice){paths,1};
    values[2] = absolute;
    values[4] = NULL;
    CHECK(ecf_classify_ordered(content,&site).outcome == ECM_UNRESOLVED, "unknown explicit value");
    site.count = 2;
    CHECK(ecf_classify_ordered(content,&site).outcome == ECM_SUPPORTED, "duplicate last write");
    site.unknown_keys = 1;
    CHECK(ecf_classify_ordered(content,&site).outcome == ECM_UNRESOLVED, "outer unknown keys");
    site.unknown_keys = 0;
    site.count = 0;
    a = ecf_classify_ordered(content,&site);
    CHECK(a.outcome == ECM_SUPPORTED && !strcmp(a.id,"A2-no-preload"), "empty preferences");
    json_decref(absolute);
    json_decref(relative);
}

static void test_configuration(void) {
    copy *files = fresh();
    ec_content *content = NULL;
    char why[512] = "";
    /* Give A1 and A2 both fixture sides in a separately pinned test copy. */
    edit(get(files, "content/classes.json"), "\"negative\":[],\"positive\":[]",
         "\"negative\":[\"drydock:t#browser-window-no\"],\"positive\":[\"drydock:t#browser-window-ok\"]");
    edit(get(files, "content/classes.json"), "\"negative\":[],\"positive\":[]",
         "\"negative\":[\"drydock:t#browser-window-no2\"],\"positive\":[\"drydock:t#browser-window-ok2\"]");
    agree(files, "classes.json");
    CHECK(!open_copy(files, OWN, &content, why, sizeof why), "class fixture copy: %s", why);
    if (content) {
        json_t *given = need(json_pack("{s:s}", "preload", "/x.js"));
        json_t *unknown = need(json_array()), *handlers = need(json_object());
        json_t *app = need(json_loads("{\"switches\":[],\"scheme_privileges\":[],\"remote_package\":false,"
                                      "\"enable_sandbox\":false,\"session_preloads\":false}", 0, NULL));
        test_ordered(content, app, handlers);
        ecf_input inputs[] = {{given,unknown,handlers},{given,unknown,handlers}};
        ecf_site site = {"44.12.2","browser-window",app,inputs,2,0};
        ecm_answer a = ecf_classify(content, &site);
        CHECK(a.outcome == ECM_SUPPORTED && a.id && !strcmp(a.id, "A1-sandboxed"), "absolute preload");
        json_t *bad = need(json_object());
        const char malformed[] = "preload\0suffix";
        CHECK(!json_object_setn_new(bad, malformed, sizeof malformed - 1, json_string("/x.js")), "key input");
        inputs[1].given = bad;
        CHECK(ecf_classify(content, &site).outcome == ECM_INVALID, "embedded NUL in name");
        json_decref(bad);
        json_t *changed = need(json_deep_copy(given));
        inputs[1].given = changed;
        json_object_set_new(changed, "javascript", json_false());
        CHECK(ecf_classify(content, &site).outcome == ECM_UNSUPPORTED, "isolation baseline");
        json_object_del(changed, "javascript");
        json_object_set_new(changed, "noSuchPreference", json_true());
        CHECK(ecf_classify(content, &site).outcome == ECM_UNRESOLVED, "unknown preference");
        json_object_set_new(changed, "nodeIntegration", json_true());
        CHECK(ecf_classify(content, &site).outcome == ECM_UNSUPPORTED, "known failure wins");
        json_object_clear(changed);
        json_object_set_new(changed, "preload", json_string("relative"));
        CHECK(ecf_classify(content, &site).outcome == ECM_UNSUPPORTED, "different supported classes");
        inputs[0].given = changed;
        a = ecf_classify(content, &site);
        CHECK(a.outcome == ECM_SUPPORTED && a.id && !strcmp(a.id, "A2-no-preload"), "relative preload");
        inputs[0].given = given;
        inputs[1].given = given;
        json_array_append_new(unknown, json_string("javascript"));
        CHECK(ecf_classify(content, &site).outcome == ECM_UNRESOLVED, "unknown isolation");
        json_array_clear(unknown);
        site.version = "44.12.3";
        CHECK(ecf_classify(content, &site).outcome == ECM_NO_DEFAULTS, "uncovered release");
        json_decref(changed);
        json_decref(given);
        json_decref(unknown);
        json_decref(handlers);
        json_decref(app);
        ec_free(content);
    }
    free_copy(files);
}

int main(int argc, char **argv) {
    ec_content *c = NULL;
    char why[512];
    if (argc != 3) { fprintf(stderr, "usage: electron_content_test REFERENCE NAMES\n"); return 2; }
    pinned_dir = argv[1];
    test_versions();
    if (ec_open(argv[1], ec_digests, NPINNED, &c, why, sizeof why)) {
        printf("FAIL: the pinned content is refused: %s\n", why);
        return 1;
    }
    test_answers(c);
    test_inventory(c);
    test_names(c, argv[2]);
    test_names_that_are_not_utf8(c);
    ec_free(c);
    test_refusals();
    test_inventory_copies();
    test_two_nodes();
    test_configuration();
    if (!fails) puts("PASS: electron_content_test");
    return fails != 0;
}
