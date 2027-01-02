#include "electron/content.h"
#include "electron/content_internal.h"
#include "electron/hfsname.h"
#include "sha256hex.h"

#include <dirent.h>
#include <errno.h>
#include <jansson.h>
#include <limits.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

typedef struct { char *data; size_t n; } bytes;
typedef struct { size_t n; const char **names; } exports;
typedef struct {
    const char *id;
    json_t *ranges;
    ec_inventory_status status;
} inventory_entry;

struct ec_content {
    const ec_digest *digests;
    size_t ndigests;
    bytes *files;                       /* DIGESTS' files; the exports and the fuses point into theirs */
    json_t **json;                      /* of those that are JSON */
    json_t *releases;
    size_t nids, nnodes, nfuses;
    inventory_entry *ids;
    ec_node *nodes;
    exports *exports;                   /* NODES' own */
    const char **fuses, **fuse_from;
    hn_tables *names;
};

typedef struct { char *text; size_t n; } refusal;

static int refuse(refusal *r, const char *format, ...) {
    va_list a;
    va_start(a, format);
    vsnprintf(r->text, r->n, format, a);
    va_end(a);
    return 1;
}

/* --- versions --- */

typedef struct { const char *part[3]; size_t len[3]; const char *pre; } version;

static size_t digits(const char *s) { return strspn(s, "0123456789"); }

/* The length of the number at S, which has no leading zero; 0 if there is none. */
static size_t number(const char *s) {
    size_t n = digits(s);
    return n > 1 && *s == '0' ? 0 : n;
}

static size_t identifier(const char *s) {
    return strspn(s, "0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz-");
}

static int parse_version(const char *s, version *v) {
    for (int i = 0; i < 3; i++) {
        v->part[i] = s;
        if (!(v->len[i] = number(s))) return 0;
        s += v->len[i];
        if (i < 2 && *s++ != '.') return 0;
    }
    v->pre = NULL;
    if (!*s) return 1;
    if (*s++ != '-') return 0;
    v->pre = s;
    for (;; s++) {
        size_t n = identifier(s);
        if (!n || (digits(s) == n && !number(s))) return 0;
        s += n;
        if (*s != '.') return !*s;
    }
}

static int cmp_numbers(const char *a, size_t na, const char *b, size_t nb) {
    return na != nb ? (na < nb ? -1 : 1) : strncmp(a, b, na);
}

static int cmp_prereleases(const char *a, const char *b) {
    for (;;) {
        size_t na = identifier(a), nb = identifier(b), least = na < nb ? na : nb;
        int da = digits(a) == na, db = digits(b) == nb, r;
        if (da != db) return da ? -1 : 1;
        if (da) r = cmp_numbers(a, na, b, nb);
        else if (!(r = strncmp(a, b, least))) r = (na > nb) - (na < nb);
        if (r) return r;
        a += na;
        b += nb;
        if (!*a || !*b) return (*a != 0) - (*b != 0);
        a++;
        b++;
    }
}

int ec_version_cmp(const char *a, const char *b) {
    version va, vb;
    int oka = parse_version(a, &va), okb = parse_version(b, &vb);
    if (!oka || !okb) return oka - okb;
    for (int i = 0; i < 3; i++) {
        int r = cmp_numbers(va.part[i], va.len[i], vb.part[i], vb.len[i]);
        if (r) return r;
    }
    if (!va.pre || !vb.pre) return !va.pre - !vb.pre;
    return cmp_prereleases(va.pre, vb.pre);
}

/* --- the files --- */

static size_t file_index(const ec_content *c, const char *name) {
    size_t i = 0;
    while (i < c->ndigests && strcmp(c->digests[i].name, name)) i++;
    return i;
}

static const json_t *json_of(const ec_content *c, const char *name) {
    size_t i = file_index(c, name);
    return i < c->ndigests ? c->json[i] : NULL;
}

static char *joined(const char *a, const char *b) {
    size_t n = strlen(a) + strlen(b) + 2;
    char *s = malloc(n);
    if (s) snprintf(s, n, "%s%s%s", a, *a && *b ? "/" : "", b);
    return s;
}

/* Refuses a file below DIR/UNDER that DIGESTS doesn't have. */
static int no_strangers(const ec_content *c, const char *dir, const char *under, refusal *r) {
    char *path = joined(dir, under);
    DIR *d = path ? opendir(path) : NULL;
    struct dirent *e;
    int rc = 0;
    if (!d) {
        rc = path && errno != ENOMEM ? refuse(r, "%s: %s", path, strerror(errno)) : -1;
        free(path);
        return rc;
    }
    while (!rc && (errno = 0, e = readdir(d))) {
        char *name, *full;
        struct stat st;
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
        /* left by macOS, and never read */
        if (!strcmp(e->d_name, ".DS_Store") || !strncmp(e->d_name, "._", 2)) continue;
        name = joined(under, e->d_name);
        full = joined(path, e->d_name);
        if (!name || !full) rc = -1;
        else if (lstat(full, &st)) rc = refuse(r, "%s: %s", name, strerror(errno));
        else if (S_ISDIR(st.st_mode)) rc = no_strangers(c, dir, name, r);
        else if (file_index(c, name) == c->ndigests) rc = refuse(r, "%s: not a file of this program's content", name);
        free(name);
        free(full);
    }
    if (!rc && errno) rc = refuse(r, "%s: %s", path, strerror(errno));
    closedir(d);
    free(path);
    return rc;
}

/* DIR/NAME's bytes, with a NUL after them. */
static int read_file(const char *dir, const char *name, bytes *b, refusal *r) {
    char *path = joined(dir, name);
    FILE *f = path ? fopen(path, "rb") : NULL;
    size_t room = 0, got;
    int rc = 0;
    if (!f) {
        rc = path && errno != ENOMEM ? refuse(r, "%s: %s", name, strerror(errno)) : -1;
        free(path);
        return rc;
    }
    free(path);
    do {
        if (room - b->n < 2) {
            size_t more = room ? room * 2 : 65536;
            char *p = more > room ? realloc(b->data, more) : NULL;
            if (!p) { fclose(f); return -1; }
            b->data = p;
            room = more;
        }
        got = fread(b->data + b->n, 1, room - b->n - 1, f);
        b->n += got;
    } while (got);
    b->data[b->n] = 0;
    if (ferror(f)) rc = refuse(r, "%s: %s", name, strerror(errno));
    fclose(f);
    return rc;
}

static int parse(const bytes *b, const char *name, json_t **out, refusal *r) {
    json_error_t e;
    *out = json_loadb(b->data, b->n, JSON_REJECT_DUPLICATES, &e);
    if (!*out && json_error_code(&e) == json_error_out_of_memory) return -1;
    if (!*out) return refuse(r, "%s: line %d: %s", name, e.line, e.text);
    return json_is_object(*out) ? 0 : refuse(r, "%s: not an object", name);
}

static int is_json(const char *name) {
    size_t n = strlen(name);
    return n > 5 && !strcmp(name + n - 5, ".json");
}

static int load_files(ec_content *c, const char *dir, refusal *r) {
    int rc = no_strangers(c, dir, "", r);
    for (size_t i = 0; !rc && i < c->ndigests; i++) {
        const char *name = c->digests[i].name;
        char hex[65];
        if ((rc = read_file(dir, name, &c->files[i], r))) break;
        dd_sha256_hex(c->files[i].data, c->files[i].n, hex);
        if (strcmp(hex, c->digests[i].sha256))
            rc = refuse(r, "%s: SHA-256 %s, but this program's is %s", name, hex, c->digests[i].sha256);
    }
    return rc;
}

#define CONTENT "content/"
#define MANIFEST CONTENT "content.json"

static int is_int(const json_t *o, const char *key, json_int_t want) {
    const json_t *v = json_object_get(o, key);
    return json_is_integer(v) && json_integer_value(v) == want;
}

/* content.json names every other file of content/, with its digest, and each is of the one I and C. */
static int check_manifest(ec_content *c, refusal *r) {
    size_t m = file_index(c, MANIFEST);
    const json_t *revision, *table;
    json_t *files, *v;
    const char *k;
    int rc;
    if (m == c->ndigests) return refuse(r, MANIFEST ": missing");
    if ((rc = parse(&c->files[m], MANIFEST, &c->json[m], r))) return rc;
    if (!is_int(c->json[m], "interface", 1)) return refuse(r, MANIFEST ": interface isn't 1");
    revision = json_object_get(c->json[m], "content");
    files = json_object_get(c->json[m], "files");
    if (!json_is_integer(revision) || json_integer_value(revision) < 0 || !json_is_object(files))
        return refuse(r, MANIFEST ": no content number, or no files");
    json_object_foreach(files, k, v) {
        char *name = joined("content", k);
        size_t i;
        if (!name) return -1;
        i = file_index(c, name);
        free(name);
        if (i == c->ndigests) return refuse(r, CONTENT "%s: content.json names it, and it is missing", k);
    }
    for (size_t i = 0; i < c->ndigests; i++) {
        const char *name = c->digests[i].name, *sha;
        if (i != m && !strncmp(name, CONTENT, strlen(CONTENT))) {
            if (!(sha = json_string_value(json_object_get(files, name + strlen(CONTENT)))))
                return refuse(r, "%s: content.json doesn't name it", name);
            if (strcmp(sha, c->digests[i].sha256)) return refuse(r, "%s: its SHA-256 isn't content.json's", name);
        }
        if (i == m || !is_json(name)) continue;
        if ((rc = parse(&c->files[i], name, &c->json[i], r))) return rc;
        /* spec: grammar.md "The numbers" -- the defaults table has neither */
        if (!strncmp(name, CONTENT, strlen(CONTENT)) && strcmp(name, CONTENT "defaults-table.json")
            && (!is_int(c->json[i], "interface", 1) || !is_int(c->json[i], "content", json_integer_value(revision))))
            return refuse(r, "%s: not of content.json's interface and content", name);
    }
    table = json_object_get(c->json[m], "defaults_table");
    k = json_string_value(json_object_get(table, "file"));
    v = k ? json_object_get(files, k) : NULL;
    if (!v || !json_equal(v, json_object_get(table, "sha256")))
        return refuse(r, MANIFEST ": its defaults table isn't a file it names");
    return 0;
}

/* --- what they say --- */

static int by_text(const void *a, const void *b) { return strcmp(*(const char *const *)a, *(const char *const *)b); }

static int has(const char *const *sorted, size_t n, const char *s) {
    return n && bsearch(&s, sorted, n, sizeof *sorted, by_text) != NULL;
}

static int by_id(const void *a, const void *b) {
    return strcmp(((const inventory_entry *)a)->id, ((const inventory_entry *)b)->id);
}

static const char *release_at(const ec_content *c, size_t i) {
    return json_string_value(json_array_get(c->releases, i));
}

/* grammar.md "The inventory" (F10). Ranges are ordered, disjoint and never touch.
 * Only the last range can be open, and every finite boundary is a pin. */
static int valid_ranges(const ec_content *c, json_t *ranges) {
    const char *previous = NULL;
    size_t i;
    json_t *pair;
    if (!json_array_size(ranges)) return 0;
    json_array_foreach(ranges, i, pair) {
        const char *start = json_string_value(json_array_get(pair, 0));
        json_t *end = json_array_get(pair, 1);
        if (json_array_size(pair) != 2 || !start || !ec_release_known(c, start)
            || (previous && ec_version_cmp(previous, start) >= 0)) return 0;
        if (json_is_null(end)) return i + 1 == json_array_size(ranges);
        previous = json_string_value(end);
        if (!previous || !ec_release_known(c, previous) || ec_version_cmp(start, previous) >= 0) return 0;
    }
    return 1;
}

static int read_inventory(ec_content *c, refusal *r) {
    const char *name = CONTENT "inventory.json";
    json_t *entries = json_object_get(json_of(c, name), "entries"), *v;
    size_t i;
    c->releases = json_object_get(json_of(c, name), "releases");
    if (!json_array_size(entries) || !json_array_size(c->releases)) return refuse(r, "%s: no entries, or no releases", name);
    json_array_foreach(c->releases, i, v) {
        version parsed;
        if (!json_is_string(v) || !parse_version(json_string_value(v), &parsed)
            || (i && ec_version_cmp(release_at(c, i - 1), json_string_value(v)) >= 0))
            return refuse(r, "%s: invalid or unordered release", name);
    }
    if (!(c->ids = calloc(json_array_size(entries), sizeof *c->ids))) return -1;
    json_array_foreach(entries, i, v) {
        inventory_entry *entry = &c->ids[c->nids++];
        const char *status = json_string_value(json_object_get(v, "status"));
        entry->id = json_string_value(json_object_get(v, "id"));
        if (!entry->id || !*entry->id) return refuse(r, "%s: an entry without an id", name);
        entry->ranges = json_object_get(v, "electron");
        if (!valid_ranges(c, entry->ranges)) return refuse(r, "%s: invalid ranges for %s", name, entry->id);
        if (status && !strcmp(status, "full")) entry->status = EC_INV_FULL;
        else if (status && !strcmp(status, "partial")) entry->status = EC_INV_PARTIAL;
        else if (status && !strcmp(status, "unverified")) entry->status = EC_INV_UNVERIFIED;
        else if (status && !strcmp(status, "unavailable")) entry->status = EC_INV_UNAVAILABLE;
        else return refuse(r, "%s: invalid status for %s", name, entry->id);
    }
    qsort(c->ids, c->nids, sizeof *c->ids, by_id);
    for (i = 1; i < c->nids; i++)
        if (!by_id(&c->ids[i - 1], &c->ids[i])) return refuse(r, "%s: duplicate id %s", name, c->ids[i].id);
    return 0;
}

/* The lines of file I, whose newlines become NULs. */
static int split(ec_content *c, size_t i, const char ***lines, size_t *n, refusal *r) {
    char *p = c->files[i].data, *end = p + c->files[i].n;
    size_t count = 0;
    if (p == end || end[-1] != '\n' || memchr(p, 0, c->files[i].n))
        return refuse(r, "%s: not lines of text", c->digests[i].name);
    for (char *q = p; q < end; q++) count += *q == '\n';
    if (!(*lines = calloc(count, sizeof **lines))) return -1;
    for (*n = 0; p < end; p++) {
        (*lines)[(*n)++] = p;
        p = strchr(p, '\n');
        *p = 0;
    }
    return 0;
}

static int read_fuses(ec_content *c, refusal *r) {
    size_t i = file_index(c, "fuses.tsv");
    version v;
    int rc;
    if (i == c->ndigests) return refuse(r, "fuses.tsv: missing");
    if ((rc = split(c, i, &c->fuses, &c->nfuses, r))) return rc;
    if (!(c->fuse_from = calloc(c->nfuses, sizeof *c->fuse_from))) return -1;
    for (i = 0; i < c->nfuses; i++) {
        char *tab = strchr((char *)c->fuses[i], '\t');
        if (!tab || tab == c->fuses[i] || !parse_version(tab + 1, &v))
            return refuse(r, "fuses.tsv: line %zu isn't a name and a version", i + 1);
        *tab = 0;
        c->fuse_from[i] = tab + 1;
        /* ec_fuses answers with the first few names */
        if (i && ec_version_cmp(c->fuse_from[i - 1], c->fuse_from[i]) > 0)
            return refuse(r, "fuses.tsv: %s is older than the fuse before it", c->fuses[i]);
    }
    return 0;
}

static int small_int(const json_t *v, int *out) {
    if (!json_is_integer(v) || json_integer_value(v) < 1 || json_integer_value(v) > INT_MAX) return 0;
    *out = (int)json_integer_value(v);
    return 1;
}

/* The number at *S, moved past it and the character AFTER it. */
static int floor_part(const char **s, char after, int *out) {
    size_t n = number(*s);
    if (!n || n > 9 || (*s)[n] != after) return 0;
    *out = (int)strtol(*s, NULL, 10);
    *s += n + 1;
    return 1;
}

static int read_nodes(ec_content *c, refusal *r) {
    const char *name = CONTENT "requirements.json";
    json_t *node = json_object_get(json_of(c, name), "node"), *v;
    size_t i;
    if (!json_array_size(node)) return refuse(r, "%s: no node", name);
    c->nodes = calloc(json_array_size(node), sizeof *c->nodes);
    c->exports = calloc(json_array_size(node), sizeof *c->exports);
    if (!c->nodes || !c->exports) return -1;
    json_array_foreach(node, i, v) {
        ec_node *n = &c->nodes[i];
        const char *s = n->floor = json_string_value(json_object_get(v, "floor"));
        char file[128];
        size_t f;
        int patch, rc;
        n->cxx_product = json_string_value(json_object_get(json_object_get(v, "cxx_runtime"), "product"));
        if (!s || !n->cxx_product || !floor_part(&s, '.', &n->major) || !floor_part(&s, '.', &n->minor)
            || !floor_part(&s, '-', &patch) || !small_int(json_object_get(v, "modules"), &n->modules)
            || !small_int(json_object_get(v, "napi"), &n->napi))
            return refuse(r, "%s: node item %zu can't be read", name, i + 1);
        for (size_t j = 0; j < i; j++)
            if (c->nodes[j].major == n->major) return refuse(r, "%s: two node items for %d", name, n->major);
        c->nnodes++;
        snprintf(file, sizeof file, "node-exports/%s.txt", n->floor);
        if ((f = file_index(c, file)) == c->ndigests) return refuse(r, "%s: missing", file);
        if ((rc = split(c, f, &c->exports[i].names, &c->exports[i].n, r))) return rc;
        qsort(c->exports[i].names, c->exports[i].n, sizeof *c->exports[i].names, by_text);
    }
    return 0;
}

static int read_names(ec_content *c, refusal *r) {
    const json_t *json = json_of(c, "hfs-names.json");
    int rc = json ? hn_tables_new(json, &c->names) : 1;
    return rc > 0 ? refuse(r, "hfs-names.json: missing, or not its tables") : rc;
}

int ec_open(const char *dir, const ec_digest *digests, size_t ndigests, ec_content **out, char *why, size_t whysz) {
    ec_content *c = calloc(1, sizeof *c);
    refusal r = {why, whysz};
    int rc = -1;
    *out = NULL;
    if (whysz) *why = 0;
    if (c) {
        c->digests = digests;
        c->ndigests = ndigests;
        c->files = calloc(ndigests + 1, sizeof *c->files);
        c->json = calloc(ndigests + 1, sizeof *c->json);
        if (c->files && c->json && !(rc = load_files(c, dir, &r)) && !(rc = check_manifest(c, &r))
            && !(rc = read_inventory(c, &r)) && !(rc = read_nodes(c, &r)) && !(rc = read_fuses(c, &r)))
            rc = read_names(c, &r);
    }
    if (rc) ec_free(c);
    else *out = c;
    return rc;
}

void ec_free(ec_content *c) {
    if (!c) return;
    for (size_t i = 0; i < c->ndigests; i++) {
        if (c->files) free(c->files[i].data);
        if (c->json) json_decref(c->json[i]);
    }
    for (size_t i = 0; i < c->nnodes; i++) free(c->exports[i].names);
    free(c->files);
    free(c->json);
    free(c->ids);
    free(c->nodes);
    free(c->exports);
    free(c->fuses);
    free(c->fuse_from);
    hn_tables_free(c->names);
    free(c);
}

const hn_tables *ec_names(const ec_content *c) { return c->names; }

ec_about ec_describe(const ec_content *c) {
    size_t m = file_index(c, MANIFEST);
    const json_t *j = c->json[m];
    return (ec_about){(int)json_integer_value(json_object_get(j, "interface")),
                      (int)json_integer_value(json_object_get(j, "content")), c->digests[m].sha256};
}

int ec_release_known(const ec_content *c, const char *electron_version) {
    size_t lo = 0, hi = json_array_size(c->releases);
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        int cmp = ec_version_cmp(electron_version, release_at(c, mid));
        if (!cmp) return 1;
        if (cmp < 0) hi = mid;
        else lo = mid + 1;
    }
    return 0;
}

static const inventory_entry *find_id(const ec_content *c, const char *id) {
    const inventory_entry key = { .id = id };
    return bsearch(&key, c->ids, c->nids, sizeof *c->ids, by_id);
}

int ec_has_id(const ec_content *c, const char *inventory_id) { return find_id(c, inventory_id) != NULL; }

ec_inventory_status ec_inventory_lookup(const ec_content *c, const char *v, const char *id) {
    version parsed;
    const inventory_entry *entry;
    size_t i;
    json_t *pair;
    if (!v || !parse_version(v, &parsed)) return EC_INV_INVALID_VERSION;
    if (ec_version_cmp(v, release_at(c, 0)) < 0 ||
        ec_version_cmp(v, release_at(c, json_array_size(c->releases) - 1)) > 0)
        return EC_INV_OUT_OF_RANGE;
    if (!id || !(entry = find_id(c, id))) return EC_INV_ABSENT;
    json_array_foreach(entry->ranges, i, pair) {
        const char *end = json_string_value(json_array_get(pair, 1));
        if (ec_version_cmp(v, json_string_value(json_array_get(pair, 0))) < 0) break;
        if (!end || ec_version_cmp(v, end) < 0) return entry->status;
    }
    return EC_INV_ABSENT;
}

const ec_node *ec_node_for(const ec_content *c, int major) {
    const ec_node *highest = c->nodes;
    for (size_t i = 0; i < c->nnodes; i++) {
        if (c->nodes[i].major == major) return &c->nodes[i];
        if (c->nodes[i].major > highest->major) highest = &c->nodes[i];
    }
    return highest;
}

int ec_node_exports(const ec_content *c, const ec_node *n, const char *symbol) {
    const exports *e = &c->exports[n - c->nodes];
    return has(e->names, e->n, symbol);
}

const char *const *ec_fuses(const ec_content *c, const char *v, size_t *n) {
    *n = 0;
    while (*n < c->nfuses && ec_version_cmp(c->fuse_from[*n], v) <= 0) (*n)++;
    return *n ? c->fuses : NULL;
}

const json_t *ec_inventory_json(const ec_content *content) {
    return json_of(content, CONTENT "inventory.json");
}

const json_t *ec_aliases_json(const ec_content *content) {
    return json_of(content, CONTENT "aliases.json");
}

const json_t *ec_classes_json(const ec_content *content) {
    return json_of(content, CONTENT "classes.json");
}

const json_t *ec_defaults_json(const ec_content *content) {
    return json_of(content, CONTENT "defaults-table.json");
}

const json_t *ec_preferences_json(const ec_content *content) {
    return json_of(content, CONTENT "preferences.json");
}
