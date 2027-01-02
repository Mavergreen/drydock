#include "electron/uses.h"
#include "electron/main_graph.h"
#include "electron/window_evidence.h"
#include "electron/uses_json.h"
#include "electron/uses_runner.h"
#include "electron/app_records.h"
#include "electron/classes.h"
#include "electron/content_internal.h"
#include "electron/findings.h"
#include "electron/js_adapter.h"
#include "sha256hex.h"
#include <jansson.h>
#include <stdlib.h>
#include <string.h>

/* Bound aggregate subprocess work and retained evidence separately from
 * the gate's per-file limits. A skipped source never establishes absence. */
enum { MAX_FILES = 512, MAX_OUTPUT = 16 * 1024 * 1024, MAX_ROWS = 65536, TIMEOUT_MS = 10000 };

typedef struct {
    ea_report *report;
    const char *gate, *version;
    efi_index *index;
    ej_reader *reader;
    ej_loaded entry;
    json_t *switches, *guest_classes;
    const char *guest_gate;
    json_t *partition_rule; /* borrowed from the defaults row */
    size_t parsed, failed, rows, candidates, references, bytes, window_bytes_left;
    int stop;
} scan;

static const char *status_name(ec_inventory_status s) {
    switch (s) {
        case EC_INV_UNAVAILABLE: return "unavailable";
        case EC_INV_UNVERIFIED: return "unverified";
        case EC_INV_PARTIAL: return "partial";
        case EC_INV_FULL: return "full";
        default: return NULL;
    }
}

static const char *creation_gate(const ec_content *content, const char *kind) {
    switch (ecl_gate(content, kind)) {
        case ECL_NO_CLASS: return "no-class";
        case ECL_NO_FIXTURES: return "missing-fixtures";
        case ECL_NEEDS_MATCH: return "needs-match";
        case ECL_REFUSED: return "refused";
        default: return "unknown";
    }
}

/* The owner and member describe syntax only. Only the payload's selected
 * main has a known execution context here. Other files retain candidates. */
static int lookup(scan *s, json_t *row, const char *key, const char *owner,
                  const char *member, int event, const char *context) {
    const ec_content *c = s->report->tree.content;
    json_t *answers;
    if (!owner || !s->index) answers = json_array();
    else if (member) answers = efi_findings(s->index, owner, member, event, &context, context ? 1 : 0);
    else answers = efi_owner_findings(s->index, owner, &context, context ? 1 : 0);
    if (!answers || json_object_set_new(row, key, answers)) return -1;
    size_t i;
    json_t *answer;
    json_array_foreach(answers, i, answer) {
        const char *id = json_string_value(json_object_get(answer, "id"));
        if (!id) continue;
        const char *status = status_name(ec_inventory_lookup(c, s->version, id));
        if (status && json_object_set_new(answer, "status", json_string(status))) return -1;
    }
    return 0;
}

/* Return owned text or JSON null for an unknown conversion. Missing first
 * arguments stringify as undefined. Use only source spellings whose
 * conversion needs no evaluation, lookup or floating-point rounding. */
static json_t *slot_text(json_t *slot, const unsigned char *bytes) {
    if (!strcmp(json_string_value(json_object_get(slot, "kind")), "missing"))
        return json_string("undefined");
    json_t *text = json_object_get(slot, "text");
    if (json_is_string(text)) return json_incref(text);
    json_t *span = json_object_get(slot, "span");
    if (!json_is_array(span)) return json_null();
    size_t start = (size_t)json_integer_value(json_array_get(span, 0));
    size_t n = (size_t)json_integer_value(json_array_get(span, 1)) - start;
    const char *p = (const char *)bytes + start;
    if ((n == 4 && (!memcmp(p, "null", 4) || !memcmp(p, "true", 4))) ||
        (n == 5 && !memcmp(p, "false", 5))) return json_stringn(p, n);
    if (!n || n > 15 || (n > 1 && p[0] == '0')) return json_null();
    for (size_t i = 0; i < n; i++)
        if (p[i] < '0' || p[i] > '9') return json_null();
    return json_stringn(p, n);
}

static int switch_evidence(scan *s, json_t *command, const unsigned char *bytes) {
    json_t *argument = json_object_get(command, "argument");
    json_t *item;
    if (json_is_object(argument)) {
        json_t *token = slot_text(argument, bytes);
        if (!token) return -1;
        item = ear_argument(token);
        json_decref(token);
    } else {
        json_t *slot = json_object_get(command, "value");
        json_t *name = slot_text(json_object_get(command, "name"), bytes);
        int missing = !strcmp(json_string_value(json_object_get(slot, "kind")), "missing");
        json_t *value = missing ? json_null() : slot_text(slot, bytes);
        item = name && value ? ear_switch(name, missing || json_is_string(value) ? value : NULL) : NULL;
        json_decref(name);
        json_decref(value);
    }
    if (!item || json_object_set_new(command, "switch_item", item)) return -1;
    /* A possible call contributes even when conditional. The raw method
     * and argument spans remain on the source record for attribution. */
    return json_is_false(item) ? 0 : json_array_append(s->switches, item);
}

/* An instance link describes a lexical receiver. It cannot settle which
 * branches ran, who else owns the object or which listeners remain. */
static int window_links(scan *s, json_t *row, const char *context) {
    json_t *refs = json_object_get(json_object_get(row, "instance"), "references");
    size_t i;
    json_t *ref;
    json_array_foreach(refs, i, ref) {
        const char *kind = json_string_value(json_object_get(ref, "kind"));
        if (!strcmp(kind, "loadURL")) {
            if (lookup(s, ref, "inventory", "BrowserWindow", "#loadURL", 0, context)) return -1;
        } else if (!strcmp(kind, "will-attach-webview")) {
            if (lookup(s, ref, "property_inventory", "BrowserWindow", "#webContents", 0,
                       context)) return -1;
            if (context && s->index) {
                const char *via[] = {"property"};
                efi_step step = efi_follow(s->index, context, "BrowserWindow", "#webContents",
                                           via, 1);
                if (step.target && !strcmp(step.target, "WebContents") && step.sep == '#' &&
                    lookup(s, ref, "event_inventory", step.target, kind, 1, context)) return -1;
            }
        }
    }
    return 0;
}

static size_t linked_count(json_t *link) {
    json_t *refs = json_object_get(link, "references"), *ref;
    size_t i, n = json_array_size(refs);
    json_array_foreach(refs, i, ref) {
        n += json_array_size(json_object_get(json_object_get(ref, "guest_writes"), "items"));
    }
    return n;
}

static int version_in_ranges(const char *version, const json_t *ranges) {
    if (!version || ec_version_cmp(version, "") <= 0) return 0;
    size_t i;
    json_t *pair;
    json_array_foreach(ranges, i, pair) {
        const char *lo = json_string_value(json_array_get(pair, 0));
        const json_t *hi = json_array_get(pair, 1);
        if (lo && ec_version_cmp(lo, "") > 0 && ec_version_cmp(version, lo) >= 0 &&
            (json_is_null(hi) || (json_is_string(hi) && ec_version_cmp(version, json_string_value(hi)) < 0))) return 1;
    }
    return 0;
}

/* Classify only names active in this version's defaults row and matched
 * by preferences.json for this version. A missing row supplies neither
 * a partition rule nor any active names. Conflicting or non-string
 * entries are left unclassified. */
static int guest_tables(scan *s, const ec_content *content) {
    const json_t *row = ed_version_row(content, s->version);
    json_t *partition = json_object_get(json_object_get(row, "webview"), "partition");
    s->guest_gate = creation_gate(content, "webview");
    s->partition_rule = json_is_string(partition) ? partition : NULL;
    s->guest_classes = json_object();
    if (!s->guest_classes) return -1;
    const json_t *prefs = json_object_get(ec_preferences_json(content), "preferences");
    const json_t *active = json_object_get(row, "preferences");
    size_t i, j;
    json_t *entry, *pref;
    json_array_foreach(active, i, entry) {
        const char *aname = json_string_value(json_object_get(entry, "name"));
        if (!aname) continue;
        json_t *match = NULL;
        int conflict = 0;
        json_array_foreach(prefs, j, pref) {
            const char *pname = json_string_value(json_object_get(pref, "name"));
            if (!pname || strcmp(aname, pname)) continue;
            if (!version_in_ranges(s->version, json_object_get(pref, "electron"))) continue;
            json_t *cls = json_object_get(pref, "class");
            if (!json_is_string(cls)) { conflict = 1; break; }
            if (match && !json_equal(match, cls)) { conflict = 1; break; }
            match = cls;
        }
        if (match && !conflict && json_object_set(s->guest_classes, aname, match)) return -1;
    }
    return 0;
}

/* Preserve statement order and parameter identity. Only direct boolean
 * literals have a readable value. Never apply deletes or merge writes. */
static int guest_operations(scan *s, json_t *link, const unsigned char *bytes) {
    json_t *refs = json_object_get(link, "references"), *ref;
    size_t i, j;
    json_array_foreach(refs, i, ref) {
        if (strcmp(json_string_value(json_object_get(ref, "kind")), "will-attach-webview")) continue;
        if (json_object_set_new(ref, "guest_gate", json_string(s->guest_gate)) ||
            json_object_set(ref, "guest_partition_rule",
                            s->partition_rule ? s->partition_rule : json_null())) return -1;
        json_t *items = json_object_get(json_object_get(ref, "guest_writes"), "items"), *item;
        json_array_foreach(items, j, item) {
            json_t *span = json_object_get(item, "key_span");
            size_t start = (size_t)json_integer_value(json_array_get(span, 0));
            size_t end = (size_t)json_integer_value(json_array_get(span, 1));
            if (end - start <= 256 &&
                json_object_set_new(item, "key", json_stringn((const char *)bytes + start,
                                                            end - start))) return -1;
            const char *name = json_string_value(json_object_get(item, "key"));
            if (name && !strcmp(json_string_value(json_object_get(item, "target")), "preferences")) {
                json_t *cls = json_object_get(s->guest_classes, name);
                if (cls && json_object_set(item, "preference_class", cls)) return -1;
            }
            const char *kind = json_string_value(json_object_get(item, "value_kind"));
            if (kind && !strcmp(kind, "boolean")) {
                span = json_object_get(item, "value_span");
                start = (size_t)json_integer_value(json_array_get(span, 0));
                if (json_object_set_new(item, "value", json_boolean(bytes[start] == 't'))) return -1;
            }
        }
    }
    return 0;
}

/* Each object has its own completeness flag. A spread or opaque array
 * element does not invalidate a separate, readable request. */
static int scheme_requests(json_t *registration) {
    json_t *items = json_object_get(registration, "items"), *item;
    size_t i;
    json_array_foreach(items, i, item) {
        json_t *enabled = json_object_get(json_object_get(item, "privileges"), "enabled");
        json_t *request = json_is_false(json_object_get(item, "unresolved"))
                        ? ear_requested_privileges(enabled) : json_null();
        if (!request || json_object_set_new(item, "requested_privileges", request)) return -1;
    }
    return 0;
}

static int annotate(scan *s, json_t *row, const char *context, const unsigned char *bytes) {
    const ec_content *c = s->report->tree.content;
    if (scheme_requests(json_object_get(row, "schemes")) ||
        guest_operations(s, json_object_get(row, "instance"), bytes) ||
        guest_operations(s, json_object_get(row, "web_contents_created"), bytes)) return -1;
    /* A quoted destructuring key may contain a zero byte. Retain its raw
     * syntax but never pass a truncated name into the C inventory API. */
    json_t *key = json_object_get(row, "owner");
    const char *owner = json_string_value(key);
    if (owner && strlen(owner) != json_string_length(key)) owner = NULL;
    const char *member = json_string_value(json_object_get(row, "member"));
    if (lookup(s, row, "inventory", owner, member, 0, context)) return -1;
    json_t *command = json_object_get(row, "command_line");
    if (command) {
        if (switch_evidence(s, command, bytes)) return -1;
        const char *via[] = {"property"};
        const char *method = json_string_value(json_object_get(command, "method"));
        const char *child = !strcmp(method, "appendSwitch") ? "#appendSwitch" : "#appendArgument";
        if (lookup(s, command, "property_inventory", "app", ".commandLine", 0, context)) return -1;
        if (context && s->index) {
            efi_step step = efi_follow(s->index, context, "app", ".commandLine", via, 1);
            if (step.target && !strcmp(step.target, "CommandLine") && step.sep == '#' &&
                lookup(s, command, "inventory", step.target, child, 0, context)) return -1;
        }
    }
    /* Only unescaped, directly quoted event names can be compared as bytes.
     * The listener method remains a distinct use, including for IPC channels. */
    /* A namespace export can denote a class, but never proves an instance. */
    if (owner && *owner >= 'a' && *owner <= 'z' && member && s->index &&
        (!strcmp(member, ".on") || !strcmp(member, ".once") || !strcmp(member, ".addListener"))) {
        json_t *arg = json_array_get(json_object_get(row, "arguments"), 0);
        json_t *span = json_object_get(arg, "span");
        size_t start = (size_t)json_integer_value(json_array_get(span, 0));
        size_t end = (size_t)json_integer_value(json_array_get(span, 1));
        if (end > start + 2 && end - start <= 258 &&
            (bytes[start] == '\'' || bytes[start] == '"') && bytes[end-1] == bytes[start]) {
            char name[257];
            size_t n = end - start - 2;
            memcpy(name, bytes + start + 1, n);
            name[n] = 0;
            if (!memchr(name, 0, n) && !strchr(name, '\\') && !strchr(name, bytes[start]) &&
                efi_event_listed(s->index, owner, name, n) &&
                lookup(s, row, "event_inventory", owner, name, 1, context)) return -1;
        }
    }
    if (owner && !member && !strcmp(owner, "BrowserWindow")) {
        if (window_links(s, row, context)) return -1;
        json_t *assign = json_object_get(row, "assign_options");
        if (assign) {
            json_t *initial = ewe_initial(json_object_get(assign, "initial"), bytes,
                                          &s->window_bytes_left);
            if (!initial || json_object_set_new(assign, "initial_preferences", initial)) return -1;
        }
        json_t *window = ewe_window(c, s->version, json_object_get(row, "options"), bytes,
                                    &s->window_bytes_left);
        if (!window || json_object_set_new(row, "window", window) ||
            json_object_set_new(row, "creation_gate", json_string(creation_gate(c, "browser-window")))) return -1;
    }
    return 0;
}

static json_t *empty_result(const char *status) {
    return json_pack("{s:s,s:b,s:[]}", "status", status, "coverage_closed", 0, "uses");
}

static json_t *parse_source(scan *s, const ej_loaded *input, const char *mode, const char *context) {
    char *buf = NULL;
    size_t len = 0;
    int code = eur_run(s->gate, mode, input->bytes, input->n, &buf, &len, TIMEOUT_MS,
                       MAX_OUTPUT - s->bytes);
    json_t *doc = NULL;
    if (code >= 0) {
        s->bytes += len;
        doc = euj_parse(buf, len, code, input->bytes, input->n, mode);
    }
    free(buf);
    json_t *rows = json_object_get(doc, "uses");
    size_t n = json_array_size(rows);
    size_t i, refs = 0;
    json_t *row;
    json_array_foreach(rows, i, row) {
        json_t *win = json_object_get(row, "instance");
        json_t *callback = json_object_get(row, "web_contents_created");
        refs += linked_count(win) + linked_count(callback);
        refs += json_array_size(json_object_get(json_object_get(row, "assign_options"), "references"));
    }
    size_t remaining = MAX_ROWS - s->rows - s->candidates - s->references;
    if (!doc || n + refs > remaining) {
        s->stop = 1;
        const char *reason = (code == EUR_OVERFLOW || doc) ? "budget" : "gate-error";
        json_decref(doc);
        return empty_result(reason);
    }
    if (s->bytes == MAX_OUTPUT || n + refs == remaining) s->stop = 1;
    s->references += refs;
    json_array_foreach(rows, i, row) {
        if (annotate(s, row, context, input->bytes)) {
            json_decref(doc);
            return NULL;
        }
    }
    return doc;
}

static int contains(const ej_loaded *input, const char *needle) {
    size_t n = strlen(needle);
    for (size_t i = 0; i + n <= input->n; i++)
        if (!memcmp(input->bytes + i, needle, n)) return 1;
    return 0;
}

/* Both protocols see the same immutable member snapshot. Failure of either
 * protocol cannot create a destination or supply facts for a sibling. */
static json_t *loader_graph(scan *s, const ej_source *src, const ej_loaded *input,
                            const char *mode, const json_t *doc) {
    const ep_payload *p = &s->report->payload;
    if (p->unsure || p->code == ET_NONE || p->main_state != EP_OK ||
        p->main == ET_NONE || p->main != src->member ||
        src->mode != (p->module ? EJ_MODULE : EJ_SCRIPT))
        return emg_unknown("unqualified");
    const char *status = json_string_value(json_object_get(doc, "status"));
    if (!mode || !input->bytes || s->stop)
        return emg_unknown(!strcmp(status, "parsed") ? "budget" : status);
    char *wire = NULL;
    size_t len = 0;
    int code = eur_sites(s->gate, mode, input->bytes, input->n, &wire, &len,
                         TIMEOUT_MS, MAX_OUTPUT - s->bytes);
    if (code < 0) {
        s->stop = 1;
        return emg_unknown(code == EUR_OVERFLOW ? "budget" : "gate-error");
    }
    s->bytes += len;
    size_t remaining = MAX_ROWS - s->rows - s->references - s->candidates;
    json_t *graph = emg_ingest(s->report, src, input, wire, len, code, remaining);
    free(wire);
    if (!graph) return NULL;
    size_t sites = json_array_size(json_object_get(graph, "sites"));
    s->references += sites;
    status = json_string_value(json_object_get(graph, "status"));
    if (!strcmp(status, "gate-error") || !strcmp(status, "budget") ||
        sites == remaining || s->bytes == MAX_OUTPUT) s->stop = 1;
    return graph;
}

static int record_source(scan *s, json_t *sources, const ej_source *src) {
    const char *mode = src->mode == EJ_SCRIPT ? "script" : src->mode == EJ_MODULE ? "module" : NULL;
    const char *ext = src->path ? strrchr(src->path, '.') : NULL;
    if (src->member == ET_NONE || (ext && (!strcmp(ext, ".json") || !strcmp(ext, ".node"))))
        mode = NULL;
    const char *context = mode && (src->origin & EJ_ORIGIN_MAIN) ? "main" : NULL;
    const char *status = NULL;
    char digest[65] = "";
    ej_loaded input = {.bytes = NULL};
    json_t *doc = NULL;
    int result = -1;
    if (src->state == EJ_TOO_LARGE) status = "resource";
    else if (!mode || src->state != EJ_READY) status = "unread";
    else if (src->size > EJA_MAX_JS_BYTES) status = "resource";
    else {
        int loaded = ej_reader_load(s->reader, src, EJA_MAX_JS_BYTES, &input);
        if (loaded == EJ_LOAD_WORK) { result = -2; goto done; }
        if (loaded == EJ_LOAD_NOMEM) goto done;
        if (loaded != EJ_LOAD_OK) status = "unread";
        else {
            dd_sha256_hex(input.bytes, input.n, digest);
            doc = parse_source(s, &input, mode, context);
        }
    }
    if (status) doc = empty_result(status);
    if (!doc) goto done;
    size_t count = json_array_size(json_object_get(doc, "uses"));
    s->rows += count;
    if (src->origin & EJ_ORIGIN_MAIN) {
        json_t *graph = loader_graph(s, src, &input, mode, doc);
        if (!graph || json_object_set_new(doc, "loader_graph", graph)) goto done;
    }
    /* Package type alone cannot establish how an unknown-context .js file
     * is loaded. Text only selects a second parse. Never merge its evidence
     * into the primary result or infer a preload from its name. */
    if (!context && !count && !s->stop && src->mode == EJ_MODULE && ext && !strcmp(ext, ".js") &&
        !strcmp(json_string_value(json_object_get(doc, "status")), "parsed") &&
        contains(&input, "require") && contains(&input, "electron")) {
        json_t *candidate = parse_source(s, &input, "script", NULL);
        if (!candidate) goto done;
        s->candidates += json_array_size(json_object_get(candidate, "uses"));
        if (json_object_set_new(doc, "script_candidate", candidate)) goto done;
    }
    if (strcmp(json_string_value(json_object_get(doc, "status")), "parsed")) s->failed++;
    else s->parsed++;
    if (json_object_set_new(doc, "path", src->path ? json_string(src->path) : json_null()) ||
        json_object_set_new(doc, "mode", mode ? json_string(mode) : json_null()) ||
        json_object_set_new(doc, "context", context ? json_string(context) : json_null()) ||
        json_object_set_new(doc, "size", json_integer((json_int_t)src->size)) ||
        json_object_set_new(doc, "sha256", *digest ? json_string(digest) : json_null()) ||
        json_array_append(sources, doc)) goto done;
    if (json_array_size(sources) == 1 && json_object_get(json_object_get(doc, "loader_graph"), "context")) {
        s->entry = input;
        memset(&input, 0, sizeof input);
    }
    result = 0;
done:
    json_decref(doc);
    ej_loaded_free(&input);
    return result;
}

/* Compare spelling only. No extension probing, decoding, path normalization,
 * filesystem access or context propagation. The reported source index leads
 * to the digest measured by the ordinary bounded scan. */
static int plain_relative(const uint8_t *p, size_t n) {
    if (n < 5 || n > 4096 || (p[0] != 39 && p[0] != '"') || p[n-1] != p[0] ||
        p[1] != '.' || p[2] != '/') return 0;
    size_t start = 3;
    for (size_t i = start; i < n; i++) {
        unsigned c = p[i];
        if (c == '/' || i == n-1) {
            size_t len = i - start;
            if (!len || (len == 1 && p[start] == '.') ||
                (len == 2 && !memcmp(p + start, "..", 2))) return 0;
            start = i + 1;
        } else if (!(('a' <= c && c <= 'z') || ('A' <= c && c <= 'Z') ||
                     ('0' <= c && c <= '9') || c == '.' || c == '-' || c == '_' || c == '@'))
            return 0;
    }
    return 1;
}

/* Use the two winning write indices from ewe_window. This link names a
 * scanned sibling only. Neither __dirname nor join has a proven value. */
static int link_preload(json_t *row, json_t *index, const ej_loaded *input) {
    json_t *window = json_object_get(row, "window");
    json_t *outer = json_object_get(window, "web_preferences");
    json_t *inner = json_object_get(window, "preload");
    if (!json_is_integer(outer) || !json_is_integer(inner)) return 0;
    json_t *props = json_object_get(json_object_get(row, "options"), "properties");
    json_t *web = json_object_get(json_array_get(props, (size_t)json_integer_value(outer)),
                                  "web_preferences");
    json_t *prop = json_array_get(json_object_get(web, "properties"), (size_t)json_integer_value(inner));
    json_t *expr = json_object_get(prop, "preload_expression");
    if (!expr) return 0;
    json_t *span = json_object_get(expr, "component_span");
    size_t a = (size_t)json_integer_value(json_array_get(span, 0));
    size_t b = (size_t)json_integer_value(json_array_get(span, 1));
    if (a >= b || b > input->n) return -1;
    json_t *hit = json_object_getn(index, (const char *)input->bytes + a, b - a);
    return json_is_integer(hit) ? json_object_set(window, "preload_path_match", hit) : 0;
}

static int link_paths(json_t *sources, const ej_loaded *input) {
    if (!input->bytes) return 0;
    json_t *main = json_array_get(sources, 0);
    json_t *graph = json_object_get(main, "loader_graph");
    const char *path = json_string_value(json_object_get(main, "path"));
    const char *slash = path ? strrchr(path, '/') : NULL;
    if (!slash || !graph) return 0;
    size_t prefix = (size_t)(slash - path) + 1;
    json_t *index = json_object(), *matches = json_array();
    int rc = -1;
    if (!index || !matches) goto done;
    size_t i;
    json_t *row;
    json_array_foreach(sources, i, row) {
        const char *other = json_string_value(json_object_get(row, "path"));
        if (!other || strncmp(path, other, prefix)) continue;
        const char *key = other + prefix;
        int unique = i && !json_object_get(index, key) &&
                     json_is_string(json_object_get(row, "sha256"));
        if (json_object_set_new(index, key, unique ? json_integer((json_int_t)i) : json_null()))
            goto done;
    }
    json_t *uses = json_object_get(main, "uses");
    json_array_foreach(uses, i, row) {
        if (link_preload(row, index, input)) goto done;
    }
    json_t *sites = json_object_get(graph, "sites");
    json_array_foreach(sites, i, row) {
        const char *kind = json_string_value(json_object_get(row, "kind"));
        if (strcmp(json_string_value(json_object_get(row, "binding")), "bound") ||
            (input->mode == EJ_SCRIPT ? strcmp(kind, "require") :
             (strcmp(kind, "import") && strcmp(kind, "export_from")))) continue;
        size_t a = (size_t)json_integer_value(json_object_get(row, "start"));
        size_t b = (size_t)json_integer_value(json_object_get(row, "end"));
        if (a >= b || b > input->n || !plain_relative(input->bytes + a, b-a)) continue;
        json_t *hit = json_object_getn(index, (const char *)input->bytes + a + 3, b-a-4);
        if (json_is_integer(hit) && json_array_append_new(matches,
            json_pack("{s:I,s:O}", "site", (json_int_t)i, "source", hit))) goto done;
    }
    rc = json_object_set(graph, "path_matches", matches);
done:
    json_decref(index);
    json_decref(matches);
    return rc;
}

static int has_api_use(const json_t *use, const char *target) {
    json_t *inv = json_object_get(use, "inventory"), *item;
    size_t i, j;
    json_array_foreach(inv, i, item) {
        const char *id = json_string_value(json_object_get(item, "id"));
        if (id && !strcmp(id, target) && !json_is_false(json_object_get(item, "resolved"))) return 1;
        json_t *cand;
        json_array_foreach(json_object_get(item, "candidates"), j, cand) {
            const char *cid = json_string_value(cand);
            if (cid && !strcmp(cid, target)) return 1;
        }
    }
    return 0;
}

static int is_partition_use(const json_t *use) {
    if (has_api_use(use, "api:session.fromPartition")) return 1;
    const char *owner = json_string_value(json_object_get(use, "owner"));
    const char *member = json_string_value(json_object_get(use, "member"));
    return owner && member && !strcmp(owner, "session") && !strcmp(member, ".fromPartition");
}

/* One finding per source and condition. Point at the first observation
 * and keep every byte span in the detailed records. An alternative parse
 * supplies syntax only, as does an unqualified source. */
static int report_checks(ea_report *report, json_t *sources) {
    size_t i;
    json_t *source;
    int defaults = json_is_true(json_object_get(report->static_analysis, "defaults_available"));
    json_array_foreach(sources, i, source) {
        const char *path = json_string_value(json_object_get(source, "path"));
        if (!path) continue;
        json_t *candidate = json_object_get(source, "script_candidate");
        json_t *uses = json_object_get(candidate ? candidate : source, "uses");
        const char *parse = candidate ? "Alternative script parse" : "Static scan";
        int window = 0, scheme = 0, guest = 0, partition = 0;
        size_t j;
        json_t *use;
        json_array_foreach(uses, j, use) {
            size_t offset = (size_t)json_integer_value(json_object_get(use, "start"));
            const char *gate = json_string_value(json_object_get(use, "creation_gate"));
            if (!window && gate) {
                window = 1;
                if ((!strcmp(gate, "no-class") || !strcmp(gate, "missing-fixtures")) &&
                    ea_add(report, EA_UNRESOLVED, "window-class-unenforced", path, NULL,
                           "%s found BrowserWindow construction at byte %zu. "
                           "No pinned class has both required fixtures for this creation kind.",
                           parse, offset)) return -1;
                if (!defaults && ea_add(report, EA_UNRESOLVED, "window-defaults-missing", path, NULL,
                        "%s found BrowserWindow construction at byte %zu. "
                        "Window preferences need a defaults row for this Electron version.",
                        parse, offset)) return -1;
            }
            json_t *link = json_object_get(use, "instance");
            if (!link) link = json_object_get(use, "web_contents_created");
            size_t k;
            json_t *ref;
            json_array_foreach(json_object_get(link, "references"), k, ref) {
                const char *coverage = json_string_value(json_object_get(ref, "guest_gate"));
                if (guest || !coverage) continue;
                guest = 1;
                json_t *call = json_object_get(ref, "call_span");
                size_t start = (size_t)json_integer_value(json_array_get(call, 0));
                int rc;
                if (!strcmp(coverage, "no-class")) {
                    rc = ea_add(report, EA_UNRESOLVED, "guest-class-unenforced", path, NULL,
                            "%s found will-attach-webview listener syntax at byte %zu. "
                            "Check whether any guest attaches. No pinned class enforces webview creation.",
                            parse, start);
                } else if (!strcmp(coverage, "missing-fixtures")) {
                    rc = ea_add(report, EA_UNRESOLVED, "guest-class-unenforced", path, NULL,
                            "%s found will-attach-webview listener syntax at byte %zu. "
                            "Check whether any guest attaches. No pinned class has both required fixtures for webview creation.",
                            parse, start);
                } else if (!strcmp(coverage, "refused")) {
                    rc = ea_add(report, EA_UNRESOLVED, "guest-class-unenforced", path, NULL,
                            "%s found will-attach-webview listener syntax at byte %zu. "
                            "Check whether any guest attaches. Webview creation is refused by the pinned class table.",
                            parse, start);
                } else {
                    rc = ea_add(report, EA_UNRESOLVED, "guest-class-unenforced", path, NULL,
                            "%s found will-attach-webview listener syntax at byte %zu. "
                            "Check whether any guest attaches. Guest class coverage is %s and not verified by this scan.",
                            parse, start, coverage);
                }
                if (rc) return -1;
            }
            json_t *registration = json_object_get(use, "schemes");
            if (!scheme && registration &&
                (json_array_size(json_object_get(registration, "items")) ||
                 json_is_true(json_object_get(registration, "unresolved")))) {
                scheme = 1;
                if (ea_add(report, EA_UNRESOLVED, "scheme-origin-unresolved", path, NULL,
                        "%s found scheme registration syntax at byte %zu. Check each whole privilege "
                        "request against the schemes already handled by Chromium and WebKit.",
                        parse, offset)) return -1;
            }
            if (!partition && is_partition_use(use)) {
                partition = 1;
                if (ea_add(report, EA_UNRESOLVED, "partition-unresolved", path, NULL,
                        "%s found session.fromPartition syntax at byte %zu. Check whether any named "
                        "persistent partition is requested; only default and memory partitions are allowed.",
                        parse, offset)) return -1;
            }
        }
    }
    return 0;
}

/* Order only. Proximity to main never assigns an execution context or
 * establishes a dependency. Keep all inventory entries in the accounting. */
enum source_group { ENTRY, SIBLING, PAYLOAD, REST };

static enum source_group group_of(const ea_report *r, const ej_source *src) {
    const ep_payload *p = &r->payload;
    const et_tree *t = &r->tree;
    if (src->origin & EJ_ORIGIN_MAIN) return ENTRY;
    if (src->member >= t->n) return REST;
    if (p->main_state == EP_OK && p->main < t->n) {
        size_t parent = t->m[p->main].parent;
        if (parent != ET_NONE && t->m[src->member].parent == parent) return SIBLING;
    }
    if (p->code >= t->n || !src->path || !t->m[p->code].path) return REST;
    const char *root = t->m[p->code].path;
    size_t n = strlen(root);
    if (!strncmp(src->path, root, n) && src->path[n] == '/' &&
        !strstr(src->path + n, "/node_modules/")) return PAYLOAD;
    return REST;
}

int eu_scan(ea_report *report, const char *gate) {
    scan s = {.report = report, .gate = gate, .version = report->framework.v.electron};
    const ec_content *content = report->tree.content;
    const ej_inventory *inventory = &report->javascript_sources;
    if (*s.version && efi_open(content, s.version, &s.index) < 0) return -1;
    int rc = -1;
    json_t *sources = json_array();
    s.reader = ej_reader_new(&report->tree);
    s.switches = json_array();
    s.window_bytes_left = EJA_MAX_JS_BYTES;
    if (!sources || !s.reader || !s.switches || guest_tables(&s, content)) goto done;
    /* Preserve inventory order within each group. Main gets the first slot. */
    for (enum source_group group = ENTRY; group <= REST && !s.stop; group++) {
        for (size_t i = 0; i < inventory->n && !s.stop && json_array_size(sources) < MAX_FILES; i++) {
            const ej_source *src = &inventory->source[i];
            if (group_of(report, src) != group) continue;
            rc = record_source(&s, sources, src);
            if (rc) goto done;
        }
    }
    if (link_paths(sources, &s.entry)) { rc = -1; goto done; }
    report->static_analysis = json_pack("{s:b,s:b,s:b,s:I,s:I,s:I,s:I,s:I,s:O}",
        "coverage_closed", 0, "inventory_available", !!s.index,
        "defaults_available", !!ed_version_row(content, s.version),
        "parsed", (json_int_t)s.parsed, "failed", (json_int_t)s.failed,
        "omitted", (json_int_t)(inventory->n - json_array_size(sources)),
        "use_count", (json_int_t)s.rows, "candidate_use_count", (json_int_t)s.candidates,
        "sources", sources);
    rc = -1;
    if (!report->static_analysis || report_checks(report, sources)) goto done;
    json_t *fuses = ear_original_fuses(content, &report->framework);
    if (!fuses) goto done;
    /* No scheme origin is qualified yet. An empty, incomplete list
     * yields one unknown marker even if no registration was observed. */
    json_t *qualified = json_array();
    if (!qualified) { json_decref(fuses); goto done; }
    ear_facts facts = {.switches = {s.switches, 0}, .scheme_privileges = {qualified, 0},
                       .fuses = json_is_array(fuses) ? fuses : NULL};
    json_t *app = ear_app(content, s.version, &facts);
    json_decref(qualified);
    json_decref(fuses);
    if (!app || json_object_set_new(report->static_analysis, "app", app)) goto done;
    rc = 0;
done:
    json_decref(s.guest_classes);
    json_decref(s.switches);
    json_decref(sources);
    ej_loaded_free(&s.entry);
    ej_reader_free(s.reader);
    efi_free(s.index);
    return rc;
}
