#include "electron/configuration.h"
#include "electron/classes.h"
#include "electron/content_internal.h"
#include "electron/defaults.h"
#include "electron/options.h"
#include <stdlib.h>
#include <string.h>

typedef struct {
    json_t *active, *ignored, *isolation, *inactive;
} names;

static int index_names(json_t *index, const json_t *items) {
    if (!json_is_array(items)) return 0;
    size_t i;
    json_t *item;
    json_array_foreach(items, i, item) {
        const char *name = json_string_value(json_object_get(item, "name"));
        if (!name || json_object_set(index, name, json_object_get(item, "name"))) return 0;
    }
    return 1;
}

static int prepare(names *n, const ec_content *content, const json_t *row) {
    const json_t *prefs = json_object_get(ec_preferences_json(content), "preferences");
    if (!n->active || !n->ignored || !n->isolation || !n->inactive || !json_array_size(prefs) ||
        !index_names(n->active, json_object_get(row, "preferences")) ||
        !index_names(n->ignored, json_object_get(row, "ignored"))) return 0;
    size_t i;
    json_t *pref;
    json_array_foreach(prefs, i, pref) {
        json_t *key = json_object_get(pref, "name");
        const char *name = json_string_value(key), *type = json_string_value(json_object_get(pref, "class"));
        if (!name || !type) return 0;
        if (json_object_get(n->active, name)) {
            if (!strcmp(type, "isolation") && json_array_append(n->isolation, key)) return 0;
        } else if (!strcmp(type, "constrained") && json_array_append(n->inactive, key)) return 0;
    }
    return 1;
}

static int isolation(const names *n, const char *key) {
    size_t i;
    json_t *v;
    json_array_foreach(n->isolation, i, v) if (!strcmp(json_string_value(v), key)) return 1;
    return 0;
}

static int keep(const names *n, const char *kind, const char *key, int plain, int *unknown_keys) {
    if (json_object_get(n->active, key)) return !plain || !isolation(n, key);
    if (!json_object_get(n->ignored, key) && (strcmp(kind, "webview") || strcmp(key, "disablePopups")))
        *unknown_keys = 1;
    return 0;
}

/* Filter names unknown to the table but retain their uncertainty so that
 * definite incompatibilities elsewhere can still win under F8. */
static int compute(const ec_content *c, const ecf_site *s, const ecf_input *in,
                   const names *n, int plain, int *unknown_keys, json_t **out) {
    json_t *given = json_object(), *unknown = json_array();
    int ok = 0;
    if (!given || !unknown || !json_is_object(in->given) || !json_is_array(in->unknown)) goto done;
    const char *key;
    json_t *v;
    size_t length, i;
    json_object_keylen_foreach((json_t *)in->given, key, length, v) {
        if (length != strlen(key)) goto done;
        if (keep(n, s->kind, key, plain, unknown_keys) && json_object_set(given, key, v)) goto done;
    }
    json_array_foreach(in->unknown, i, v) {
        key = json_string_value(v);
        if (!key || strlen(key) != json_string_length(v) || json_object_get(in->given, key)) goto done;
        if (keep(n, s->kind, key, plain, unknown_keys) && json_array_append(unknown, v)) goto done;
    }
    ok = ed_effective(c, s->version, given, unknown, s->app, out) == ED_OK;
done:
    json_decref(given);
    json_decref(unknown);
    return ok;
}

ecm_answer ecf_classify(const ec_content *content, const ecf_site *site) {
    ecm_answer result = {ECM_INVALID, NULL};
    if (!content || !site || !site->inputs || !site->count || site->count > EO_MAX_COMBINATIONS ||
        !json_is_object(site->app)) return result;
    ecl_result gate = ecl_gate(content, site->kind);
    if (gate == ECL_INVALID) return result;
    if (gate == ECL_REFUSED) return (ecm_answer){ECM_REFUSED, NULL};
    const json_t *row = ed_version_row(content, site->version);
    if (!row) return (ecm_answer){ECM_NO_DEFAULTS, NULL};
    if (gate != ECL_NEEDS_MATCH) return (ecm_answer){ECM_UNSUPPORTED, NULL};

    names n = {json_object(), json_object(), json_array(), json_array()};
    if (!prepare(&n, content, row)) goto done;
    int unknown = site->unknown_keys;
    const char *found = NULL;
    for (size_t i = 0; i < site->count; i++) {
        const ecf_input *in = &site->inputs[i];
        json_t *eff = NULL, *plain = NULL;
        if (!compute(content, site, in, &n, 0, &unknown, &eff)) goto done;
        if (!compute(content, site, in, &n, 1, &unknown, &plain)) {
            json_decref(eff);
            goto done;
        }
        ecm_config config = {eff, plain, in->handlers};
        ecm_site one = {ec_classes_json(content), ec_inventory_json(content), site->kind,
                        site->app, &config, 1, 0, n.isolation, n.inactive};
        ecm_answer a = ecm_match(&one);
        json_decref(eff);
        json_decref(plain);
        if (a.outcome == ECM_UNRESOLVED) unknown = 1;
        else if (a.outcome != ECM_SUPPORTED) { result = a; goto done; }
        else if (found && strcmp(found, a.id)) {
            result = (ecm_answer){ECM_UNSUPPORTED, NULL};
            goto done;
        } else found = a.id;
    }
    result = unknown ? (ecm_answer){ECM_UNRESOLVED, NULL} : (ecm_answer){ECM_SUPPORTED, found};
done:
    json_decref(n.active);
    json_decref(n.ignored);
    json_decref(n.isolation);
    json_decref(n.inactive);
    return result;
}

/* eo_writes validates the shape before this scan. Check every branch for
 * unlisted keys, including branches that write no active preference. */
static int extra_keys(const ecf_ordered *site, const names *n) {
    for (size_t i = 0; i < site->count; i++) {
        const eo_choice *c = &site->choices[i];
        for (size_t b = 0; b < c->count; b++) {
            const eo_branch *branch = &c->branches[b];
            for (size_t k = 0; k < branch->count; k++) {
                eo_key key = branch->keys[k];
                if (!key.bytes) return 1;
                if (json_object_getn(n->active, key.bytes, key.length) ||
                    json_object_getn(n->ignored, key.bytes, key.length)) continue;
                if (!strcmp(site->kind, "webview") && key.length == 13 &&
                    !memcmp(key.bytes, "disablePopups", 13)) continue;
                return 1;
            }
        }
    }
    return 0;
}

ecm_answer ecf_classify_ordered(const ec_content *content, const ecf_ordered *site) {
    ecm_answer answer = {ECM_INVALID, NULL};
    if (!content || !site || !site->value || !json_is_object(site->app) ||
        !json_is_object(site->handlers)) return answer;
    ecl_result gate = ecl_gate(content, site->kind);
    if (gate == ECL_INVALID) return answer;
    if (gate == ECL_REFUSED) return (ecm_answer){ECM_REFUSED, NULL};
    const json_t *row = ed_version_row(content, site->version);
    if (!row) return (ecm_answer){ECM_NO_DEFAULTS, NULL};
    if (gate != ECL_NEEDS_MATCH) return (ecm_answer){ECM_UNSUPPORTED, NULL};

    eo_write *writes = calloc(EO_MAX_COMBINATIONS, sizeof *writes);
    if (!writes) return answer;
    size_t total = eo_writes(site->choices, site->count, site->truncated, "", writes, EO_MAX_COMBINATIONS);
    /* A lost suffix or unbounded product leaves all preferences unknown.
     * Still check independent app and handler constraints under F8. */
    int opaque = !total;
    if (opaque) total = 1;
    ecf_input *inputs = calloc(total, sizeof *inputs);
    names n = {json_object(), json_object(), json_array(), json_array()};
    if (!inputs || !prepare(&n, content, row)) goto done;
    for (size_t i = 0; i < total; i++) {
        inputs[i] = (ecf_input){json_object(), json_array(), site->handlers};
        if (!inputs[i].given || !inputs[i].unknown) goto done;
    }
    const char *name;
    json_t *item;
    json_object_foreach(n.active, name, item) {
        if (!opaque && eo_writes(site->choices, site->count, 0, name, writes, total) != total) goto done;
        for (size_t i = 0; i < total; i++) {
            if (!opaque && writes[i].state == EO_MISSING) continue;
            const json_t *v = !opaque && writes[i].state == EO_WRITTEN ? site->value(site->context, &writes[i]) : NULL;
            if (v) {
                if (json_object_set((json_t *)inputs[i].given, name, (json_t *)v)) goto done;
            } else if (json_array_append((json_t *)inputs[i].unknown, item)) goto done;
        }
    }
    ecf_site expanded = {site->version, site->kind, site->app, inputs, total,
                         opaque || site->unknown_keys || extra_keys(site, &n)};
    answer = ecf_classify(content, &expanded);
done:
    if (inputs) for (size_t i = 0; i < total; i++) {
        json_decref((json_t *)inputs[i].given);
        json_decref((json_t *)inputs[i].unknown);
    }
    free(inputs);
    free(writes);
    json_decref(n.active);
    json_decref(n.ignored);
    json_decref(n.isolation);
    json_decref(n.inactive);
    return answer;
}
