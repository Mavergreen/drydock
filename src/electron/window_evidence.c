#include "electron/window_evidence.h"
#include "electron/content_internal.h"
#include "electron/options.h"
#include "electron/defaults.h"
#include "electron/match.h"
#include <string.h>

/* Preserve the parser's property indices. A key that cannot be represented
 * by the defaults API leaves the record open even after a known write. */
typedef struct {
    json_t *properties;
    eo_key keys[256];
    size_t n;
    int opaque;
} object;

static int collect(object *o, json_t *syntax, int absent) {
    o->properties = json_object_get(syntax, "properties");
    o->opaque = !absent && (!json_is_array(o->properties) ||
                            !json_is_false(json_object_get(syntax, "truncated")));
    o->n = json_array_size(o->properties);
    if (o->n > sizeof o->keys / sizeof o->keys[0]) return -1;
    for (size_t i = 0; i < o->n; i++) {
        json_t *p = json_array_get(o->properties, i);
        json_t *key = json_object_get(p, "key");
        const char *s = json_string_value(key);
        size_t len = json_string_length(key);
        if (s && (strlen(s) != len || !strcmp(s, "__proto__"))) s = NULL;
        o->keys[i] = (eo_key){s, len};
    }
    return 0;
}

static json_t *position(eo_slot slot) {
    if (slot.state == EO_WRITTEN) return json_integer((json_int_t)slot.index);
    return json_string(slot.state == EO_MISSING ? "absent" : "unknown");
}

/* Unknown expressions stay written. Never default over a dynamic value. */
static int literal(json_t *p, const unsigned char *bytes, json_t **out) {
    *out = NULL;
    if (strcmp(json_string_value(json_object_get(p, "kind")), "data")) return 0;
    const char *kind = json_string_value(json_object_get(p, "value_kind"));
    json_t *span = json_object_get(p, "value_span");
    size_t start = (size_t)json_integer_value(json_array_get(span, 0));
    size_t n = (size_t)json_integer_value(json_array_get(span, 1)) - start;
    const char *s = (const char *)bytes + start;
    if (!strcmp(kind, "boolean")) *out = json_boolean(*s == 't');
    else if (!strcmp(kind, "null")) *out = json_null();
    else if (!strcmp(kind, "string") && n >= 2 && n <= 4098 &&
             !memchr(s, 0, n) && !memchr(s, '\\', n) && !memchr(s + 1, *s, n - 2))
        *out = json_stringn(s + 1, n - 2);
    else return 0;
    return *out ? 0 : -1;
}

static int last_writes(const object *prefs, const unsigned char *bytes, json_t *writes,
                       json_t *given, json_t *unknown, size_t *remaining, size_t *omitted) {
    for (size_t i = 0; i < prefs->n; i++) {
        const char *name = prefs->keys[i].bytes;
        if (!name) continue;
        eo_slot slot = eo_lookup(prefs->keys, prefs->n, prefs->opaque, name);
        if (slot.state != EO_WRITTEN || slot.index != i) continue;
        json_t *p = json_array_get(prefs->properties, i);
        json_t *entry = json_pack("{s:I}", "index", (json_int_t)i);
        if (!entry || json_array_append_new(writes, entry)) return -1;
        json_t *v;
        if (literal(p, bytes, &v)) return -1;
        if (json_is_string(v)) {
            size_t n = json_string_length(v);
            if (n > *remaining) {
                json_decref(v);
                v = NULL;
                (*omitted)++;
            } else *remaining -= n;
        }
        if (v) {
            if (json_object_set_new(entry, "value", v) || json_object_set(given, name, v)) return -1;
        } else if (json_array_append(unknown, json_object_get(p, "key"))) return -1;
    }
    return 0;
}

static json_t *evidence(const ec_content *content, const char *version, json_t *options,
                        const unsigned char *bytes, size_t *remaining, int initial) {
    object outer, prefs;
    size_t omitted = 0;
    if (collect(&outer, options, 0)) return NULL;
    eo_slot web = eo_lookup(outer.keys, outer.n, outer.opaque, "webPreferences");
    json_t *nested = web.state == EO_WRITTEN ?
        json_object_get(json_array_get(outer.properties, web.index), "web_preferences") : NULL;
    if (collect(&prefs, nested, web.state == EO_MISSING)) return NULL;
    eo_slot preload = eo_lookup(prefs.keys, prefs.n, prefs.opaque, "preload");
    json_t *given = json_object(), *unknown = json_array(), *writes = json_array();
    json_t *app = json_object(), *projection = NULL, *result = NULL;
    if (!given || !unknown || !writes || !app ||
        last_writes(&prefs, bytes, writes, given, unknown, remaining, &omitted)) goto done;
    result = json_pack("{s:b,s:o,s:b,s:o,s:O,s:I}",
        "unknown_options", web.unknown_keys, "web_preferences", position(web),
        "unknown_preferences", preload.unknown_keys, "preload", position(preload),
        "writes", writes, "strings_omitted", (json_int_t)omitted);
    if (!result || initial) goto done;
    /* This models the selected inner object only. App-wide booleans and
     * session preloads are unproved. Never supply false for either. */
    const char *status = "unknown-keys";
    if (!preload.unknown_keys) {
        switch (ed_effective(content, version, given, unknown, app, &projection)) {
            case ED_OK: status = "partial"; break;
            case ED_NO_ROW: status = "no-defaults"; break;
            case ED_UNKNOWN_NAME: status = "unknown-name"; break;
            case ED_INVALID: status = "invalid"; break;
            case ED_NOMEM: goto fail;
        }
    }
    if (json_object_set_new(result, "projection_status", json_string(status)) ||
        json_object_set(result, "projection", projection ? projection : json_null())) goto fail;
    if (projection) {
        const json_t *row = ed_version_row(content, version);
        json_t *fit = ecm_projection_fit(ec_classes_json(content), row, "browser-window", projection);
        if (!fit || json_object_set_new(result, "class_fit", fit)) goto fail;
    }
    goto done;
fail:
    json_decref(result);
    result = NULL;
done:
    json_decref(given);
    json_decref(unknown);
    json_decref(writes);
    json_decref(app);
    json_decref(projection);
    return result;
}

json_t *ewe_window(const ec_content *content, const char *version,
                   json_t *options, const unsigned char *bytes, size_t *remaining) {
    return evidence(content, version, options, bytes, remaining, 0);
}

json_t *ewe_initial(json_t *options, const unsigned char *bytes, size_t *remaining) {
    return evidence(NULL, NULL, options, bytes, remaining, 1);
}
