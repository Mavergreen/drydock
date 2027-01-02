#include "electron/defaults.h"
#include "electron/content_internal.h"
#include <stdlib.h>
#include <string.h>

typedef struct {
    const char *name;
    const json_t *rule;
    json_t *value; /* borrowed, NULL for unresolved */
    enum { PENDING, BUSY, DONE } state;
} pref;

typedef struct {
    pref *items;
    size_t n;
    const json_t *app;
} evaluation;

const json_t *ed_version_row(const ec_content *c, const char *version) {
    /* A defaults range is independent of inventory membership. Invalid
     * versions compare equal to the empty string. */
    if (!version || ec_version_cmp(version, "") <= 0) return NULL;
    const json_t *rows = json_object_get(ec_defaults_json(c), "versions");
    size_t i, j;
    json_t *row, *pair;
    json_array_foreach(rows, i, row) {
        json_array_foreach(json_object_get(row, "electron"), j, pair) {
            const char *lo = json_string_value(json_array_get(pair, 0));
            const json_t *hi = json_array_get(pair, 1);
            if (lo && ec_version_cmp(version, lo) >= 0 && (json_is_null(hi) ||
                (json_is_string(hi) && ec_version_cmp(version, json_string_value(hi)) < 0))) return row;
        }
    }
    return NULL;
}

static pref *find(evaluation *e, const char *name) {
    for (size_t i = 0; i < e->n; i++)
        if (!strcmp(e->items[i].name, name)) return &e->items[i];
    return NULL;
}

static int typed(const json_t *v, const json_t *types) {
    const char *type = json_is_boolean(v) ? "boolean" : json_is_string(v) ? "string" :
        json_is_number(v) ? "number" : json_is_array(v) ? "list" : json_is_object(v) ? "object" : NULL;
    size_t i;
    json_t *t;
    if (type) json_array_foreach(types, i, t)
        if (json_is_string(t) && !strcmp(type, json_string_value(t))) return 1;
    return 0;
}

static ed_result assign(evaluation *e, const json_t *row, const char *key, json_t *v) {
    pref *p = find(e, key);
    if (!p) {
        size_t i;
        json_t *item;
        json_array_foreach(json_object_get(row, "ignored"), i, item) {
            const char *name = json_string_value(json_object_get(item, "name"));
            if (name && !strcmp(name, key)) return ED_OK;
        }
        return ED_UNKNOWN_NAME;
    }
    if (p->state != PENDING) return ED_INVALID;
    if (json_is_null(v)) {
        const char *action = json_string_value(json_object_get(p->rule, "null"));
        if (!action) return ED_INVALID;
        if (!strcmp(action, "unset")) return ED_OK;
        if (!strcmp(action, "false")) v = json_false();
    }
    if (!typed(v, json_object_get(p->rule, "types"))) v = NULL;
    if (v && !strcmp(key, "preload") && (!json_is_string(v) || *json_string_value(v) != '/')) return ED_OK;
    p->value = v;
    p->state = DONE;
    return ED_OK;
}

typedef enum { OFF, ON, UNKNOWN, INVALID } condition;
static int resolve(evaluation *e, pref *p);

static condition holds(evaluation *e, const json_t *tests) {
    size_t i, j;
    json_t *test, *item;
    condition result = ON;
    if (!json_is_array(tests)) return INVALID;
    json_array_foreach(tests, i, test) {
        const char *key = json_string_value(json_object_get(test, "name"));
        if (!key) return INVALID;
        pref *p = find(e, key);
        if (p && !resolve(e, p)) return INVALID;
        const json_t *v = p ? p->value : json_object_get(e->app, key);
        if (!v) { result = UNKNOWN; continue; }
        int matches = 0;
        json_array_foreach(json_object_get(test, "in"), j, item)
            if (json_equal(v, item)) matches = 1;
        if (!matches) return OFF;
    }
    return result;
}

static int resolve(evaluation *e, pref *p) {
    if (p->state == DONE) return 1;
    if (p->state == BUSY) return 0;
    p->state = BUSY;
    p->value = json_object_get(p->rule, "default");
    if (!p->value) return 0;
    size_t i;
    json_t *rule;
    json_array_foreach(json_object_get(p->rule, "when"), i, rule) {
        condition c = holds(e, json_object_get(rule, "if"));
        if (c == INVALID) return 0;
        if (c == OFF) continue;
        p->value = c == ON ? json_object_get(rule, "default") : NULL;
        break;
    }
    p->state = DONE;
    return 1;
}

/* A possible override preserves a known value only if both paths agree. */
static int apply(evaluation *e, const json_t *steps, int app) {
    size_t i;
    json_t *step;
    json_array_foreach(steps, i, step) {
        json_t *test = json_object_get(step, "if");
        condition c;
        if (app) {
            if (!json_is_string(test)) return 0;
            json_t *v = json_object_get(e->app, json_string_value(test));
            c = !v ? UNKNOWN : json_is_true(v) ? ON : OFF;
        } else c = holds(e, test);
        if (c == INVALID) return 0;
        if (c == OFF) continue;
        const char *key;
        json_t *value;
        json_object_foreach(json_object_get(step, "set"), key, value) {
            pref *p = find(e, key);
            if (!p) return 0;
            if (c == ON) p->value = value;
            else if (!json_equal(value, p->value)) p->value = NULL;
        }
    }
    return 1;
}

static const char *partition(evaluation *e) {
    pref *session = find(e, "session"), *part = find(e, "partition");
    if (!session || !part || !session->value) return NULL;
    const json_t *v = json_is_null(session->value) ? part->value : json_object_get(session->value, "partition");
    if (json_is_null(v)) return "default";
    const char *s = json_string_value(v);
    if (!s) return NULL;
    if (!json_string_length(v)) return "default";
    return !strncmp(s, "persist:", 8) ? "persist" : "memory";
}

static ed_result emit(evaluation *e, const json_t *row, json_t *out) {
    for (size_t i = 0; i < e->n; i++) {
        pref *p = &e->items[i];
        if (p->value && strcmp(p->name, "partition") && json_object_set(out, p->name, p->value)) return ED_NOMEM;
    }
    const char *kind = partition(e);
    if (kind && json_object_set_new(out, "partition", json_string(kind))) return ED_NOMEM;
    const json_t *key = json_object_get(json_object_get(row, "remote"), "preference");
    const json_t *on = json_false();
    if (!json_is_null(key)) {
        pref *p = json_is_string(key) ? find(e, json_string_value(key)) : NULL;
        if (!p) return ED_INVALID;
        on = p->value;
    }
    if (on && json_object_set_new(out, "remote", json_string(json_is_false(on) ? "unavailable" : "available")))
        return ED_NOMEM;
    return ED_OK;
}

ed_result ed_effective(const ec_content *content, const char *version,
                       const json_t *given, const json_t *unknown, const json_t *app, json_t **out) {
    *out = NULL;
    if (!content || !json_is_object(given) || !json_is_array(unknown) || !json_is_object(app)) return ED_INVALID;
    const json_t *sandbox = json_object_get(app, "enable_sandbox"), *preloads = json_object_get(app, "session_preloads");
    if ((sandbox && !json_is_boolean(sandbox)) || (preloads && !json_is_boolean(preloads))) return ED_INVALID;
    const json_t *row = ed_version_row(content, version);
    if (!row) return ED_NO_ROW;
    const json_t *prefs = json_object_get(row, "preferences");
    size_t n = json_array_size(prefs), i;
    if (!n) return ED_INVALID;
    evaluation e = {calloc(n, sizeof(pref)), n, app};
    if (!e.items) return ED_NOMEM;
    ed_result rc = ED_INVALID;
    json_t *v;
    json_array_foreach(prefs, i, v) {
        e.items[i].rule = v;
        e.items[i].name = json_string_value(json_object_get(v, "name"));
        if (!e.items[i].name) goto done;
    }
    const char *key;
    size_t length;
    json_object_keylen_foreach((json_t *)given, key, length, v) {
        if (length != strlen(key)) { rc = ED_INVALID; goto done; }
        rc = assign(&e, row, key, v);
        if (rc != ED_OK) goto done;
    }
    json_array_foreach(unknown, i, v) {
        key = json_string_value(v);
        if (!key || strlen(key) != json_string_length(v) || json_object_get(given, key)) {
            rc = ED_INVALID;
            goto done;
        }
        rc = assign(&e, row, key, NULL);
        if (rc != ED_OK) goto done;
    }
    rc = ED_INVALID;
    for (i = 0; i < n; i++) if (!resolve(&e, &e.items[i])) goto done;
    if (!apply(&e, json_object_get(row, "after_defaults"), 0) ||
        !apply(&e, json_object_get(row, "app"), 1)) goto done;
    *out = json_object();
    rc = *out ? emit(&e, row, *out) : ED_NOMEM;
    if (rc != ED_OK) { json_decref(*out); *out = NULL; }
done:
    free(e.items);
    return rc;
}
