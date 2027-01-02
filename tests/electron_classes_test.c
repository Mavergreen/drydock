#include "electron/classes.h"
#include "electron/content_digests.h"
#include <stdio.h>
#include <string.h>

#define CHECK(e) do { if (!(e)) { fprintf(stderr, "line %d: %s\n", __LINE__, #e); return 1; } } while (0)
int main(int argc, char **argv) {
    ec_content *c = NULL;
    char why[512] = "";
    CHECK(argc == 2 && !ec_open(argv[1], ec_digests, sizeof ec_digests / sizeof *ec_digests, &c, why, sizeof why));
    CHECK(ecl_gate(c, "webview") == ECL_NO_CLASS);
    CHECK(ecl_gate(c, "utility-process") == ECL_NO_CLASS);
    CHECK(ecl_gate(c, "browser-window") == ECL_NO_FIXTURES);
    CHECK(ecl_gate(c, "browser-view") == ECL_NO_FIXTURES);
    CHECK(ecl_gate(c, "web-contents-view") == ECL_NO_FIXTURES);
    CHECK(ecl_gate(c, "window-open") == ECL_NO_FIXTURES);
    CHECK(ecl_gate(c, "unknown") == ECL_INVALID);
    CHECK(ecl_gate(c, NULL) == ECL_INVALID);
    ec_free(c);

    json_t *doc = json_loads("{\"always_refused\":[],\"classes\":["
        "{\"creations\":[\"browser-window\",\"window-open\"],\"fixtures\":{"
        "\"positive\":[\"recaulk:t.js#browser-window\"],"
        "\"negative\":[\"drydock:test/x.js#window-open-reject\"]}},"
        "{\"creations\":[\"browser-window\"],\"fixtures\":{"
        "\"positive\":[],\"negative\":[\"drydock:t.js#browser-window\"]}}]}", 0, NULL);
    CHECK(doc);
    json_t *inv = json_loads("{\"entries\":["
        "{\"id\":\"cap:window-open\",\"status\":\"unavailable\"},"
        "{\"id\":\"api:WebviewTag@preload\",\"status\":\"unavailable\"},"
        "{\"id\":\"api:WebviewTag@renderer\",\"status\":\"unverified\"}]}", 0, NULL);
    CHECK(inv);
    CHECK(ecl_from_tables(doc, inv, "browser-window") == ECL_NO_FIXTURES);
    CHECK(ecl_from_tables(doc, inv, "window-open") == ECL_NO_FIXTURES);
    json_t *cls = json_array_get(json_object_get(doc, "classes"), 0);
    json_t *negative = json_object_get(json_object_get(cls, "fixtures"), "negative");
    CHECK(!json_array_insert_new(negative, 0, json_string("drydock:t.js#browser-window-deny@sha256:"
        "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef")));
    CHECK(ecl_from_tables(doc, inv, "browser-window") == ECL_NEEDS_MATCH);
    CHECK(ecl_from_tables(doc, inv, "window-open") == ECL_NO_FIXTURES);
    json_t *refused = json_object_get(doc, "always_refused");
    CHECK(!json_array_append_new(refused, json_string("webview")));
    CHECK(ecl_from_tables(doc, inv, "webview") == ECL_INVALID);
    json_t *entries = json_object_get(inv, "entries");
    CHECK(!json_object_set_new(json_array_get(entries, 2), "status", json_string("unavailable")));
    CHECK(ecl_from_tables(doc, inv, "webview") == ECL_REFUSED);
    CHECK(!json_array_remove(entries, 2));
    CHECK(ecl_from_tables(doc, inv, "webview") == ECL_INVALID);
    CHECK(!json_array_clear(refused));
    CHECK(!json_array_append_new(refused, json_string("window-open")));
    CHECK(ecl_from_tables(doc, inv, "window-open") == ECL_REFUSED);
    json_t *positive = json_object_get(json_object_get(cls, "fixtures"), "positive");
    CHECK(!json_array_append_new(positive, json_string("recaulk:t.js#window-open")));
    CHECK(ecl_from_tables(doc, inv, "window-open") == ECL_INVALID);
    CHECK(!json_array_remove(positive, 1));
    CHECK(!json_array_insert_new(refused, 0, json_string("browser-window")));
    CHECK(ecl_from_tables(doc, inv, "browser-window") == ECL_INVALID);
    CHECK(!json_array_clear(refused));
    const char *bad[] = {"recaulk:a#browser-windowx", "recaulk:a#browser-window-",
        "recaulk:a#browser-window@sha256:1", "drydock:../a#browser-window", "x:a#browser-window",
        "recaulk:a#webview", "drydock:a#browser-window--bad"};
    for (size_t i = 0; i < sizeof bad / sizeof *bad; i++) {
        CHECK(!json_array_set_new(negative, 0, json_string(bad[i])));
        CHECK(ecl_from_tables(doc, inv, "browser-window") == ECL_INVALID);
    }
    json_decref(inv);
    json_decref(doc);
    return 0;
}
