#include "electron/match.h"
#include "electron/content_digests.h"
#include "electron/content_internal.h"
#include <stdio.h>
#include <string.h>
#define CHECK(x) do { if (!(x)) { fprintf(stderr, "line %d: %s\n", __LINE__, #x); return 1; } } while (0)

int main(int argc, char **argv) {
    ec_content *c = NULL;
    char why[512] = "";
    CHECK(argc == 2 && !ec_open(argv[1], ec_digests, sizeof ec_digests / sizeof *ec_digests, &c, why, sizeof why));
    json_t *doc = json_deep_copy(ec_classes_json(c));
    json_t *classes = json_object_get(doc, "classes");
    json_t *app = json_loads("{\"remote_package\":false,\"scheme_privileges\":[],\"switches\":[],\"session_preloads\":false}",0,NULL);
    json_t *eff = json_loads("{\"contextIsolation\":true,\"sandbox\":true,\"nodeIntegration\":false,"
        "\"nodeIntegrationInSubFrames\":false,\"webviewTag\":false,\"allowRunningInsecureContent\":false,"
        "\"nodeIntegrationInWorker\":false,\"webSecurity\":true,\"remote\":\"unavailable\","
        "\"partition\":\"default\",\"preload\":null,\"javascript\":true}",0,NULL);
    json_t *iso = json_pack("{s:b}", "javascript", 1), *handlers = json_object();
    CHECK(doc && app && eff && iso && handlers);
    ecm_config configs[2] = {{eff, iso, handlers}, {NULL, iso, handlers}};
    json_t *names = json_pack("[s]", "javascript");
    ecm_site s = {doc, ec_inventory_json(c), "browser-window", app, configs, 1, 0, names, NULL};
    CHECK(ecm_match(&s).outcome == ECM_UNSUPPORTED);
    size_t i;
    json_t *cls;
    json_array_foreach(classes, i, cls) {
        json_t *fixtures = json_object_get(cls, "fixtures");
        CHECK(!json_array_append_new(json_object_get(fixtures, "positive"), json_string("recaulk:t#browser-window-ok")));
        CHECK(!json_array_append_new(json_object_get(fixtures, "negative"), json_string("recaulk:t#browser-window-no")));
    }
    ecm_answer a = ecm_match(&s);
    CHECK(a.outcome == ECM_SUPPORTED && !strcmp(a.id, "A2-no-preload"));
    s.unknown_keys = 1;
    CHECK(ecm_match(&s).outcome == ECM_UNRESOLVED);
    CHECK(!json_object_set_new(eff, "nodeIntegration", json_true()));
    CHECK(ecm_match(&s).outcome == ECM_UNSUPPORTED);
    CHECK(!json_object_set_new(eff, "nodeIntegration", json_false()));
    s.unknown_keys = 0;
    CHECK(!json_object_del(eff, "sandbox"));
    CHECK(ecm_match(&s).outcome == ECM_UNRESOLVED);
    /* A future constraint absent from the selected version's table
     * is different from an active preference of unknown value. */
    json_t *inactive = json_pack("[s]", "futurePreference");
    json_array_foreach(classes, i, cls) {
        json_t *prefs = json_object_get(cls, "preferences");
        CHECK(!json_object_set_new(prefs, "futurePreference", json_pack("{s:s,s:b}", "kind","equals","value",1)));
    }
    s.inactive_names = inactive;
    CHECK(ecm_match(&s).outcome == ECM_UNRESOLVED);
    CHECK(!json_object_set_new(eff, "sandbox", json_true()));
    CHECK(ecm_match(&s).outcome == ECM_SUPPORTED);
    s.inactive_names = NULL;
    CHECK(ecm_match(&s).outcome == ECM_UNRESOLVED);
    s.inactive_names = inactive;
    CHECK(!json_object_set_new(eff, "futurePreference", json_false()));
    CHECK(ecm_match(&s).outcome == ECM_INVALID);
    CHECK(!json_object_del(eff, "futurePreference"));
    CHECK(!json_object_set_new(eff, "javascript", json_false()));
    CHECK(ecm_match(&s).outcome == ECM_UNSUPPORTED);
    CHECK(!json_object_set_new(eff, "javascript", json_true()));
    json_t *other = json_deep_copy(eff);
    configs[1].effective = other;
    s.count = 2;
    CHECK(ecm_match(&s).outcome == ECM_SUPPORTED);
    CHECK(!json_object_set_new(other, "preload", json_string("preload.js")));
    CHECK(ecm_match(&s).outcome == ECM_UNSUPPORTED);
    CHECK(!json_object_del(app, "session_preloads"));
    CHECK(ecm_match(&s).outcome == ECM_UNRESOLVED);
    CHECK(!json_object_set_new(app, "session_preloads", json_true()));
    a = ecm_match(&s);
    CHECK(a.outcome == ECM_SUPPORTED && !strcmp(a.id, "A1-sandboxed"));
    CHECK(!json_object_set_new(app, "switches", json_pack("[n,s]", "x=bad")));
    CHECK(ecm_match(&s).outcome == ECM_UNSUPPORTED);
    json_array_foreach(classes, i, cls) {
        json_t *sw = json_object_get(json_object_get(cls, "app"), "switches");
        CHECK(!json_object_set_new(sw, "values", json_pack("[s,s,s]", "a", "b=", "c=d=e")));
    }
    const char *items[] = {"a=1", "b", "b=", "c=d=e", "b=x", "c=d", "A=1", "-a"};
    for (i = 0; i < sizeof items / sizeof *items; i++) {
        CHECK(!json_object_set_new(app, "switches", json_pack("[s]", items[i])));
        CHECK(ecm_match(&s).outcome == (i < 4 ? ECM_SUPPORTED : ECM_UNSUPPORTED));
    }
    s.kind = "webview";
    CHECK(ecm_match(&s).outcome == ECM_UNSUPPORTED);
    s.count = 0;
    CHECK(ecm_match(&s).outcome == ECM_INVALID);

    /* Advisory projection fit: checks only known projected fields, skips
     * inactive preference names, never guesses dynamic preload, and never
     * reports "supported" or enforced=true without fixtures. */
    json_t *row = json_loads("{\"preferences\":[{\"name\":\"allowRunningInsecureContent\"},"
        "{\"name\":\"contextIsolation\"},{\"name\":\"nodeIntegration\"},"
        "{\"name\":\"nodeIntegrationInSubFrames\"},{\"name\":\"nodeIntegrationInWorker\"},"
        "{\"name\":\"sandbox\"},{\"name\":\"webSecurity\"},{\"name\":\"webviewTag\"}]}", 0, NULL);
    json_t *proj = json_loads("{\"allowRunningInsecureContent\":false,\"contextIsolation\":true,"
        "\"nodeIntegration\":false,\"nodeIntegrationInSubFrames\":false,"
        "\"nodeIntegrationInWorker\":false,\"sandbox\":true,\"webSecurity\":true,"
        "\"webviewTag\":true,\"partition\":\"default\",\"remote\":\"unavailable\"}", 0, NULL);
    CHECK(row && proj);
    CHECK(ecm_projection_fit(ec_classes_json(c), NULL, "browser-window", proj) == NULL);
    CHECK(ecm_projection_fit(ec_classes_json(c), row, "browser-window", NULL) == NULL);
    json_t *pf = ecm_projection_fit(ec_classes_json(c), row, "browser-window", proj);
    CHECK(pf && json_array_size(pf) == 3);
    const char *want_id[] = {"A1-sandboxed", "A2-no-preload", "A3-webview-embedder"};
    const char *want_st[] = {"excluded", "excluded", "possible"};
    for (i = 0; i < 3; i++) {
        json_t *e = json_array_get(pf, i);
        CHECK(!strcmp(json_string_value(json_object_get(e, "id")), want_id[i]));
        CHECK(json_is_false(json_object_get(e, "enforced")));
        CHECK(!strcmp(json_string_value(json_object_get(e, "status")), want_st[i]));
        json_t *mm = json_object_get(e, "mismatch");
        CHECK(json_array_size(mm) == (i < 2 ? 1 : 0));
        if (i < 2) CHECK(!strcmp(json_string_value(json_array_get(mm, 0)), "webviewTag"));
    }
    json_decref(pf);
    /* Known non-null preload excludes A2-no-preload (sorted before webviewTag). */
    CHECK(!json_object_set_new(proj, "preload", json_string("/p.js")));
    pf = ecm_projection_fit(ec_classes_json(c), row, "browser-window", proj);
    CHECK(pf);
    json_t *a2mm = json_object_get(json_array_get(pf, 1), "mismatch");
    CHECK(json_array_size(a2mm) == 2 &&
          !strcmp(json_string_value(json_array_get(a2mm, 0)), "preload") &&
          !strcmp(json_string_value(json_array_get(a2mm, 1)), "webviewTag"));
    json_decref(pf);
    /* Creation kind mismatch excludes all three classes. */
    pf = ecm_projection_fit(ec_classes_json(c), row, "webview", proj);
    CHECK(pf);
    for (i = 0; i < 3; i++) {
        json_t *e = json_array_get(pf, i);
        CHECK(!strcmp(json_string_value(json_object_get(e, "status")), "excluded"));
        CHECK(!strcmp(json_string_value(json_array_get(json_object_get(e, "mismatch"), 0)), "creation"));
    }
    json_decref(pf);
    /* Partition and remote mismatches are reported and sorted; inactive class rule is skipped,
     * and doc (with fixtures) reports enforced=true. */
    CHECK(!json_object_set_new(proj, "partition", json_string("persist")));
    CHECK(!json_object_set_new(proj, "remote", json_string("available")));
    CHECK(!json_object_set_new(proj, "futurePreference", json_false()));
    pf = ecm_projection_fit(doc, row, "browser-window", proj);
    CHECK(pf);
    json_t *a1 = json_array_get(pf, 0);
    CHECK(json_is_true(json_object_get(a1, "enforced")));
    CHECK(!strcmp(json_string_value(json_object_get(a1, "status")), "excluded"));
    json_t *a1mm = json_object_get(a1, "mismatch");
    CHECK(json_array_size(a1mm) == 3 &&
          !strcmp(json_string_value(json_array_get(a1mm, 0)), "partition") &&
          !strcmp(json_string_value(json_array_get(a1mm, 1)), "remote") &&
          !strcmp(json_string_value(json_array_get(a1mm, 2)), "webviewTag"));
    json_decref(pf);
    /* Malformed row/class entries fail closed with NULL. */
    json_t *bad_row = json_loads("{\"preferences\":[{\"name\":123}]}", 0, NULL);
    CHECK(bad_row && ecm_projection_fit(ec_classes_json(c), bad_row, "browser-window", proj) == NULL);
    json_decref(bad_row);
    json_t *bad_doc = json_deep_copy(doc);
    CHECK(!json_object_del(json_array_get(json_object_get(bad_doc, "classes"), 0), "partition"));
    CHECK(ecm_projection_fit(bad_doc, row, "browser-window", proj) == NULL);
    json_decref(bad_doc);
    bad_doc = json_deep_copy(doc);
    CHECK(!json_object_set_new(json_array_get(json_object_get(bad_doc, "classes"), 0), "preload", json_integer(1)));
    CHECK(ecm_projection_fit(bad_doc, row, "browser-window", proj) == NULL);
    json_decref(bad_doc);
    bad_doc = json_deep_copy(doc);
    CHECK(!json_array_append_new(json_object_get(json_array_get(json_object_get(bad_doc, "classes"), 0), "creations"), json_integer(7)));
    CHECK(ecm_projection_fit(bad_doc, row, "browser-window", proj) == NULL);
    json_decref(bad_doc);
    json_decref(proj);
    json_decref(row);

    json_decref(inactive);
    json_decref(names);
    json_decref(other);
    json_decref(handlers);
    json_decref(iso);
    json_decref(eff);
    json_decref(app);
    json_decref(doc);
    ec_free(c);
    return 0;
}
