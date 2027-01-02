#include "electron/match.h"
#include "electron/classes.h"
#include "electron/options.h"
#include <stdlib.h>
#include <string.h>

/* Conjunction in increasing order of precedence. */
typedef enum { YES, MAYBE, NO, BAD } fit;
static fit combine(fit a, fit b) { return a > b ? a : b; }

static int includes(const json_t *values, const json_t *item) {
    size_t i;
    json_t *v;
    json_array_foreach(values, i, v) if (json_equal(v, item)) return 1;
    return 0;
}

/* A recorded bare name means an unknown value. An explicit trailing '='
 * means a known empty value. Only the first '=' separates name and value. */
static int allows_switch(const json_t *values, const json_t *item) {
    const char *s = json_string_value(item);
    size_t n = json_string_length(item), i;
    const char *eq = memchr(s, '=', n);
    size_t len = eq ? (size_t)(eq - s) : n;
    if (!len) return 0;
    for (i = 0; i < len; i++) {
        char ch = s[i];
        if ((ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9')) continue;
        if (!i || (ch != '-' && ch != '_')) return 0;
    }
    json_t *v;
    json_array_foreach(values, i, v) {
        const char *allow = json_string_value(v);
        size_t m = json_string_length(v);
        if (m < len || memcmp(allow, s, len)) continue;
        if (m == len || (allow[len] == '=' && (!eq || json_equal(item, v)))) return 1;
    }
    return 0;
}

static fit meets(const json_t *rule, const json_t *v, int switches) {
    const char *k = json_string_value(json_object_get(rule, "kind"));
    if (!k) return BAD;
    if (!strcmp(k, "any")) return YES;
    if (!v) return MAYBE;
    if (!strcmp(k, "none"))
        return json_is_null(v) || json_is_false(v) || (json_is_array(v) && !json_array_size(v)) ? YES : NO;
    if (!strcmp(k, "equals")) return json_equal(v, json_object_get(rule, "value")) ? YES : NO;
    const json_t *values = json_object_get(rule, !strcmp(k, "partition") ? "allowed" : "values");
    if (!json_is_array(values)) return BAD;
    if (!strcmp(k, "one-of") || !strcmp(k, "partition")) return includes(values, v) ? YES : NO;
    if (strcmp(k, "subset") || !json_is_array(v)) return BAD;
    fit result = YES;
    size_t i;
    json_t *item;
    json_array_foreach(v, i, item) {
        if (json_is_null(item)) result = MAYBE;
        else if (!json_is_string(item)) return BAD;
        else if (!(switches ? allows_switch(values, item) : includes(values, item))) return NO;
    }
    return result;
}

static fit fields(const json_t *rules, const json_t *record, const json_t *inactive) {
    if (!json_is_object(rules) || !json_is_object(record)) return BAD;
    fit result = YES;
    const char *key;
    json_t *rule;
    json_object_foreach((json_t *)rules, key, rule) {
        int skip = 0;
        size_t i;
        json_t *name;
        json_array_foreach(inactive, i, name) {
            const char *s = json_string_value(name);
            if (!s || strlen(s) != json_string_length(name)) return BAD;
            if (!strcmp(s, key)) skip = 1;
        }
        if (skip) {
            if (json_object_get(record, key)) return BAD;
            continue;
        }
        result = combine(result, meets(rule, json_object_get(record, key), !strcmp(key, "switches")));
    }
    return result;
}

static fit against(const ecm_site *s, const ecm_config *cfg, const json_t *cls) {
    const json_t *eff = cfg->effective;
    fit result = fields(json_object_get(cls, "preferences"), eff, s->inactive_names);
    result = combine(result, fields(json_object_get(cls, "app"), s->app, NULL));
    result = combine(result, fields(json_object_get(cls, "handlers"), cfg->handlers, NULL));
    result = combine(result, meets(json_object_get(cls, "partition"), json_object_get(eff, "partition"), 0));
    result = combine(result, meets(json_object_get(cls, "remote"), json_object_get(eff, "remote"), 0));

    const json_t *p = json_object_get(eff, "preload"), *session = json_object_get(s->app, "session_preloads");
    int present = json_is_true(session) || (p && !json_is_null(p));
    if (!present && (!p || !session)) result = combine(result, MAYBE);
    else if (present == json_is_null(json_object_get(cls, "preload"))) result = combine(result, NO);

    size_t i;
    json_t *name;
    json_array_foreach(s->isolation_names, i, name) {
        const char *key = json_string_value(name);
        if (!key || strlen(key) != json_string_length(name)) return BAD;
        const json_t *a = json_object_get(eff, key), *b = json_object_get(cfg->plain, key);
        result = combine(result, !a || !b ? MAYBE : json_equal(a, b) ? YES : NO);
    }
    return result;
}

ecm_answer ecm_match(const ecm_site *s) {
    const ecm_answer invalid = {ECM_INVALID, NULL}, unsupported = {ECM_UNSUPPORTED, NULL};
    if (!s || !s->configs || !s->count || s->count > EO_MAX_COMBINATIONS ||
        (s->inactive_names && !json_is_array(s->inactive_names)) ||
        !json_is_array(s->isolation_names) || !json_is_object(s->app)) return invalid;
    ecl_result gate = ecl_from_tables(s->classes, s->inventory, s->kind);
    if (gate == ECL_INVALID) return invalid;
    if (gate == ECL_REFUSED) return (ecm_answer){ECM_REFUSED, NULL};
    if (gate != ECL_NEEDS_MATCH) return unsupported;

    const char *found = NULL;
    int unsure = s->unknown_keys;
    const json_t *classes = json_object_get(s->classes, "classes");
    for (size_t r = 0; r < s->count; r++) {
        const ecm_config *cfg = &s->configs[r];
        if (!json_is_object(cfg->plain)) return invalid;
        const char *definite = NULL;
        int possible = 0;
        size_t i;
        json_t *cls;
        json_array_foreach(classes, i, cls) {
            if (!ecl_enforces(cls, s->kind)) continue;
            fit f = against(s, cfg, cls);
            if (f == BAD) return invalid;
            if (f == MAYBE) possible = 1;
            if (f == YES) {
                if (definite) return invalid;
                definite = json_string_value(json_object_get(cls, "id"));
                if (!definite) return invalid;
            }
        }
        if (!definite && !possible) return unsupported;
        if (possible) unsure = 1;
        else {
            if (found && strcmp(found, definite)) return unsupported;
            found = definite;
        }
    }
    return unsure ? (ecm_answer){ECM_UNRESOLVED, NULL} : (ecm_answer){ECM_SUPPORTED, found};
}

static int cmp_str_ptr(const void *a, const void *b) {
    return strcmp(*(const char *const *)a, *(const char *const *)b);
}

static int kind_listed(const json_t *creations, const char *kind) {
    size_t i;
    json_t *item;
    int found = 0;
    json_array_foreach(creations, i, item) {
        const char *s = json_string_value(item);
        if (!s || strlen(s) != json_string_length(item)) return -1;
        if (!strcmp(s, kind)) found = 1;
    }
    return found;
}

static int active_pref(const json_t *active, const char *name) {
    size_t i;
    json_t *item;
    int found = 0;
    json_array_foreach(active, i, item) {
        if (!json_is_object(item)) return -1;
        json_t *key = json_object_get(item, "name");
        const char *s = json_string_value(key);
        if (!s || strlen(s) != json_string_length(key)) return -1;
        if (!strcmp(s, name)) found = 1;
    }
    return found;
}

static int push_mismatch(const char ***list, size_t *n, size_t *cap, const char *key) {
    for (size_t i = 0; i < *n; i++)
        if (!strcmp((*list)[i], key)) return 0;
    if (*n == *cap) {
        size_t next = *cap ? *cap * 2 : 8;
        const char **grown = realloc(*list, next * sizeof *grown);
        if (!grown) return -1;
        *list = grown;
        *cap = next;
    }
    (*list)[(*n)++] = key;
    return 0;
}

json_t *ecm_projection_fit(const json_t *classes, const json_t *row,
                           const char *kind, const json_t *projection) {
    const json_t *list = json_object_get(classes, "classes");
    const json_t *active = json_object_get(row, "preferences");
    if (!json_is_array(list) || !json_is_array(active) || !kind || !*kind ||
        !json_is_object(projection)) return NULL;
    json_t *out = json_array();
    if (!out) return NULL;
    size_t i;
    json_t *cls;
    json_array_foreach(list, i, cls) {
        const char *id = json_string_value(json_object_get(cls, "id"));
        const json_t *prefs = json_object_get(cls, "preferences");
        const json_t *creations = json_object_get(cls, "creations");
        const json_t *cls_preload = json_object_get(cls, "preload");
        if (!id || !json_is_object(prefs) || !json_is_array(creations) ||
            (!json_is_null(cls_preload) && !json_is_object(cls_preload))) goto fail;
        const char **bad = NULL;
        size_t nb = 0, cap = 0;
        int listed = kind_listed(creations, kind);
        if (listed < 0 || (!listed && push_mismatch(&bad, &nb, &cap, "creation"))) {
            free(bad); goto fail;
        }
        const char *key;
        json_t *rule;
        json_object_foreach((json_t *)prefs, key, rule) {
            int act = active_pref(active, key);
            if (act < 0) { free(bad); goto fail; }
            if (!act) continue;
            fit f = meets(rule, json_object_get(projection, key), 0);
            if (f == BAD) { free(bad); goto fail; }
            if (f == NO && push_mismatch(&bad, &nb, &cap, key)) { free(bad); goto fail; }
        }
        fit pf = meets(json_object_get(cls, "partition"), json_object_get(projection, "partition"), 0);
        if (pf == BAD || (pf == NO && push_mismatch(&bad, &nb, &cap, "partition"))) {
            free(bad); goto fail;
        }
        fit rf = meets(json_object_get(cls, "remote"), json_object_get(projection, "remote"), 0);
        if (rf == BAD || (rf == NO && push_mismatch(&bad, &nb, &cap, "remote"))) {
            free(bad); goto fail;
        }
        const json_t *proj_preload = json_object_get(projection, "preload");
        if (json_is_null(cls_preload) && proj_preload && !json_is_null(proj_preload) &&
            push_mismatch(&bad, &nb, &cap, "preload")) {
            free(bad); goto fail;
        }
        if (nb > 1) qsort(bad, nb, sizeof *bad, cmp_str_ptr);
        json_t *mismatches = json_array();
        if (!mismatches) { free(bad); goto fail; }
        for (size_t j = 0; j < nb; j++) {
            if (json_array_append_new(mismatches, json_string(bad[j]))) {
                json_decref(mismatches); free(bad); goto fail;
            }
        }
        free(bad);
        json_t *entry = json_pack("{s:s,s:b,s:s,s:o}",
            "id", id,
            "enforced", ecl_enforces(cls, kind),
            "status", nb ? "excluded" : "possible",
            "mismatch", mismatches);
        if (!entry || json_array_append_new(out, entry)) goto fail;
    }
    return out;
fail:
    json_decref(out);
    return NULL;
}
