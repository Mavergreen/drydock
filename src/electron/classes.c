#include "electron/classes.h"
#include "electron/content_internal.h"
#include <string.h>

static const char *const kinds[] = {
    "browser-view", "browser-window", "utility-process", "web-contents-view", "webview", "window-open"
};

static const char *text(const json_t *v) {
    const char *s = json_string_value(v);
    return s && strlen(s) == json_string_length(v) ? s : NULL;
}

static unsigned kind_bit(const char *kind, size_t n) {
    for (size_t i = 0; i < sizeof kinds / sizeof *kinds; i++)
        if (strlen(kinds[i]) == n && !memcmp(kinds[i], kind, n)) return 1u << i;
    return 0;
}

static int read_kinds(const json_t *list, unsigned *mask) {
    if (!json_is_array(list)) return 0;
    *mask = 0;
    size_t i;
    json_t *v;
    json_array_foreach(list, i, v) {
        const char *s = text(v);
        unsigned bit = s ? kind_bit(s, strlen(s)) : 0;
        if (!bit || (*mask & bit)) return 0;
        *mask |= bit;
    }
    return 1;
}

/* contentlib.parse_test_ref and fixture_kind. Interpret only the slug. */
static unsigned fixture(const char *s) {
    if (!s || (strncmp(s, "recaulk:", 8) && strncmp(s, "drydock:", 8))) return 0;
    s += 8;
    for (;;) {
        size_t n = strspn(s, "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789._-");
        if (!n || (n == 1 && *s == '.') || (n == 2 && !memcmp(s, "..", 2))) return 0;
        s += n;
        if (*s == '#') break;
        if (*s != '/') return 0;
        s++;
    }
    const char *start = ++s;
    unsigned bit = 0;
    for (;;) {
        size_t n = strspn(s, "abcdefghijklmnopqrstuvwxyz0123456789");
        if (!n) return 0;
        s += n;
        if (!bit) bit = kind_bit(start, (size_t)(s - start));
        if (*s != '-') break;
        s++;
    }
    if (!*s) return bit;
    if (strncmp(s, "@sha256:", 8)) return 0;
    s += 8;
    return strlen(s) == 64 && strspn(s, "0123456789abcdef") == 64 ? bit : 0;
}

/* Refusal is a property of the whole content release. Check status even
 * when an entry is absent from the app version's active surfaces. */
static int unavailable(const json_t *inventory, const char *id) {
    const json_t *entries = json_object_get(inventory, "entries");
    size_t i;
    json_t *v;
    int seen = 0;
    json_array_foreach(entries, i, v) {
        const char *name = text(json_object_get(v, "id"));
        if (!name || strcmp(name, id)) continue;
        const char *status = text(json_object_get(v, "status"));
        if (seen || !status || strcmp(status, "unavailable")) return 0;
        seen = 1;
    }
    return seen;
}

static int can_refuse(const json_t *inventory, const char *kind) {
    if (!strcmp(kind, "webview"))
        return unavailable(inventory, "api:WebviewTag@preload") && unavailable(inventory, "api:WebviewTag@renderer");
    if (!strcmp(kind, "utility-process"))
        return unavailable(inventory, "api:utilityProcess") && unavailable(inventory, "api:utilityProcess.fork");
    if (!strcmp(kind, "browser-view")) return unavailable(inventory, "api:BrowserView");
    if (!strcmp(kind, "web-contents-view")) return unavailable(inventory, "api:WebContentsView");
    if (!strcmp(kind, "window-open")) return unavailable(inventory, "cap:window-open");
    return 0;
}

static int coverage(const json_t *cls, unsigned *listed, unsigned *enforced) {
    if (!read_kinds(json_object_get(cls, "creations"), listed)) return 0;
    unsigned both = *listed;
    const json_t *fixtures = json_object_get(cls, "fixtures");
    for (int side = 0; side < 2; side++) {
        const json_t *refs = json_object_get(fixtures, side ? "positive" : "negative");
        if (!json_is_array(refs)) return 0;
        unsigned seen = 0;
        size_t j;
        json_t *v;
        json_array_foreach(refs, j, v) {
            unsigned bit = fixture(text(v));
            if (!(bit & *listed)) return 0;
            seen |= bit;
        }
        both &= seen;
    }
    *enforced = both;
    return 1;
}

int ecl_enforces(const json_t *cls, const char *kind) {
    unsigned listed, both;
    return kind && coverage(cls, &listed, &both) && (both & kind_bit(kind, strlen(kind)));
}

ecl_result ecl_from_tables(const json_t *doc, const json_t *inventory, const char *kind) {
    unsigned requested = kind ? kind_bit(kind, strlen(kind)) : 0;
    unsigned refused, covered = 0, enforced = 0;
    const json_t *classes = json_object_get(doc, "classes");
    if (!requested || !json_is_array(classes) ||
        !read_kinds(json_object_get(doc, "always_refused"), &refused)) return ECL_INVALID;
    for (size_t k = 0; k < sizeof kinds / sizeof *kinds; k++)
        if ((refused & (1u << k)) && !can_refuse(inventory, kinds[k])) return ECL_INVALID;
    size_t i;
    json_t *cls;
    json_array_foreach(classes, i, cls) {
        unsigned listed, both;
        if (!coverage(cls, &listed, &both)) return ECL_INVALID;
        covered |= listed;
        enforced |= both;
    }
    if (refused & enforced) return ECL_INVALID;
    if (requested & refused) return ECL_REFUSED;
    if (!(requested & covered)) return ECL_NO_CLASS;
    return requested & enforced ? ECL_NEEDS_MATCH : ECL_NO_FIXTURES;
}

ecl_result ecl_gate(const ec_content *content, const char *kind) {
    return content ? ecl_from_tables(ec_classes_json(content), ec_inventory_json(content), kind) : ECL_INVALID;
}
