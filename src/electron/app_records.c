#include "electron/app_records.h"
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

static int by_text(const void *a, const void *b) {
    json_t *const *x = a, *const *y = b;
    size_t n = json_string_length(*x), m = json_string_length(*y);
    int cmp = memcmp(json_string_value(*x), json_string_value(*y), n < m ? n : m);
    return cmp ? cmp : (n > m) - (n < m);
}

static const char *text(const json_t *v) {
    const char *s = json_string_value(v);
    return s && strlen(s) == json_string_length(v) ? s : NULL;
}

json_t *ear_record(const json_t *items, int complete) {
    if (!json_is_array(items)) return NULL;
    size_t n = json_array_size(items), used = 0, i;
    json_t **names = calloc(n ? n : 1, sizeof *names);
    if (!names) return NULL;
    json_t *item, *out = json_array();
    if (!out) goto done;
    json_array_foreach(items, i, item) {
        if (json_is_string(item)) names[used++] = item;
        else if (json_is_null(item)) complete = 0;
        else goto fail;
    }
    qsort(names, used, sizeof *names, by_text);
    for (i = 0; i < used; i++)
        if ((!i || !json_equal(names[i-1], names[i])) && json_array_append(out, names[i])) goto fail;
    if (!complete && json_array_append_new(out, json_null())) goto fail;
    goto done;
fail:
    json_decref(out);
    out = NULL;
done:
    free(names);
    return out;
}

json_t *ear_original_fuses(const ec_content *content, const ef_info *f) {
    if (!content || !f) return NULL;
    if (!*f->v.electron || f->fuse_why) return json_null();
    if (ec_version_cmp(f->v.electron, "") <= 0) return NULL;
    size_t count;
    const char *const *names = ec_fuses(content, f->v.electron, &count);
    if (count != f->nfuse || (count && (!names || !f->fuse))) return NULL;
    json_t *items = json_array(), *result = NULL;
    if (!items) return NULL;
    for (size_t i = 0; i < count; i++) {
        const ef_fuse *item = &f->fuse[i];
        if (!item->name || strcmp(item->name, names[i])) goto done;
        const char *state;
        switch (item->state) {
            case '0': state = "off"; break;
            case '1': state = "on"; break;
            case 'r': state = "removed"; break;
            default: goto done;
        }
        if (json_array_append_new(items, json_sprintf("%s=%s", item->name, state))) goto done;
    }
    result = ear_record(items, 1);
done:
    json_decref(items);
    return result;
}

json_t *ear_scheme(ear_origin origin, const json_t *enabled) {
    if (origin == EAR_BUILTIN) return json_string("built-in");
    return origin == EAR_CUSTOM ? ear_requested_privileges(enabled) : json_null();
}

json_t *ear_requested_privileges(const json_t *enabled) {
    if (!json_is_array(enabled)) return json_null();
    if (!json_array_size(enabled)) return json_string("none");
    size_t i, length = 0;
    json_t *item;
    json_array_foreach(enabled, i, item) {
        const char *s = text(item);
        if (!s || !*s || !strcmp(s,"none") ||
            s[strspn(s, "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ")]) return json_null();
        size_t n = strlen(s);
        if (n >= SIZE_MAX - length) return NULL;
        length += n + 1;
    }
    json_t *sorted = ear_record(enabled, 1);
    if (!sorted) return NULL;
    if (json_array_size(sorted) != json_array_size(enabled)) {
        json_decref(sorted);
        return json_null();
    }
    char *buf = malloc(length);
    if (!buf) { json_decref(sorted); return NULL; }
    size_t at = 0;
    json_array_foreach(sorted, i, item) {
        if (i) buf[at++] = '+';
        size_t n = json_string_length(item);
        memcpy(buf+at, json_string_value(item), n);
        at += n;
    }
    json_t *result = json_stringn(buf, at);
    free(buf);
    json_decref(sorted);
    return result;
}

json_t *ear_switch(const json_t *name, const json_t *value) {
    const char *s = json_string_value(name);
    size_t a = json_string_length(name), b = json_string_length(value);
    if (!s || memchr(s, '=', a)) return json_null();
    if (!value) return json_stringn(s, a);
    const char *v = json_is_null(value) ? "" : json_string_value(value);
    if (!v) return json_null();
    if (b >= SIZE_MAX - a) return NULL;
    char *buf = malloc(a + b + 1);
    if (!buf) return NULL;
    memcpy(buf, s, a);
    buf[a] = '=';
    memcpy(buf+a+1, v, b);
    json_t *result = json_stringn(buf, a+b+1);
    free(buf);
    return result;
}

json_t *ear_argument(const json_t *token) {
    const char *s = json_string_value(token);
    size_t n = json_string_length(token);
    if (!s) return json_null();
    if (!n || s[0] != '-') return json_false();
    size_t prefix = n > 1 && s[1] == '-' ? 2 : 1;
    s += prefix;
    n -= prefix;
    /* The normalized name=value already includes any later '=' bytes. */
    if (memchr(s, '=', n)) return json_stringn(s, n);
    json_t *name = json_stringn(s, n);
    if (!name) return NULL;
    json_t *result = ear_switch(name, json_null());
    json_decref(name);
    return result;
}

static int presence(json_t *app, const char *key, ear_presence p) {
    if (!p.definite && (p.possible || !p.complete)) return 0;
    return json_object_set_new(app, key, json_boolean(p.definite));
}

static int collect(json_t *app, const char *key, ear_list list) {
    if (!list.items) return list.complete ? -1 : 0;
    json_t *items = ear_record(list.items, list.complete);
    return items ? json_object_set_new(app, key, items) : -1;
}

/* The framework reader supplies complete fuse states or no record. Check
 * before any sorting or deduplication could conceal a repeated name. */
static int valid_fuses(const ec_content *content, const char *version, const json_t *items) {
    if (!content || !version || ec_version_cmp(version, "") <= 0 || !json_is_array(items)) return 0;
    size_t count;
    const char *const *names = ec_fuses(content, version, &count);
    if (json_array_size(items) != count) return 0;
    const char *prev = NULL;
    for (size_t i = 0; i < count; i++) {
        const char *item = text(json_array_get(items, i));
        if (!item || (prev && strcmp(prev, item) >= 0)) return 0;
        const char *eq = strchr(item, '=');
        if (!eq || (strcmp(eq, "=on") && strcmp(eq, "=off") && strcmp(eq, "=removed"))) return 0;
        size_t len = (size_t)(eq - item);
        if (prev && !strncmp(prev, item, len + 1)) return 0;
        size_t j = 0;
        while (j < count && (strlen(names[j]) != len || memcmp(item, names[j], len))) j++;
        if (j == count) return 0;
        prev = item;
    }
    return 1;
}

json_t *ear_app(const ec_content *content, const char *version, const ear_facts *facts) {
    if (!facts) return NULL;
    json_t *app = json_object();
    if (!app) return NULL;
    if (presence(app, "enable_sandbox", facts->enable_sandbox) ||
        presence(app, "remote_package", facts->remote_package) ||
        presence(app, "session_preloads", facts->session_preloads) ||
        presence(app, "web_contents_created", facts->web_contents_created) ||
        presence(app, "will_attach_webview", facts->will_attach_webview) ||
        (facts->fuses && (!valid_fuses(content, version, facts->fuses) ||
                          json_object_set_new(app, "fuses", json_copy((json_t *)facts->fuses)))) ||
        collect(app, "scheme_privileges", facts->scheme_privileges) ||
        collect(app, "switches", facts->switches)) {
        json_decref(app);
        return NULL;
    }
    return app;
}
