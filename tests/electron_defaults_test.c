#include "electron/defaults.h"
#include "electron/content_digests.h"
#include <stdio.h>
#include <string.h>
#define CHECK(x) do { if (!(x)) { fprintf(stderr, "line %d: %s\n", __LINE__, #x); return 1; } } while (0)
#define GET(k) json_object_get(out,k)
#define RUN(v) do { json_decref(out); out=NULL; CHECK(!ed_effective(c,v,values,unknown,app,&out)); } while (0)
int main(int argc, char **argv) {
    ec_content *c = NULL;
    char why[512] = "";
    CHECK(argc == 2 && !ec_open(argv[1], ec_digests, sizeof ec_digests / sizeof *ec_digests, &c, why, sizeof why));
    json_t *values = json_object(), *unknown = json_array(), *out = NULL;
    json_t *app = json_pack("{s:b,s:b}", "enable_sandbox", 0, "session_preloads", 0);
    CHECK(ed_effective(c,"44.12.3",values,unknown,app,&out) == ED_NO_ROW && !out);
    CHECK(ed_effective(c,"bogus",values,unknown,app,&out) == ED_NO_ROW && !out);
    RUN("44.12.3-beta.1");
    CHECK(json_is_true(GET("sandbox")));
    CHECK(!json_object_del(app, "enable_sandbox"));
    RUN("44.12.2");
    CHECK(json_is_true(GET("sandbox")));
    CHECK(!json_object_set_new(values, "sandbox", json_false()));
    CHECK(!json_object_set_new(values, "partition", json_null()));
    CHECK(!json_object_set_new(values, "preload", json_null()));
    RUN("44.12.2");
    CHECK(!GET("sandbox") && !GET("preload") && !strcmp(json_string_value(GET("partition")), "default"));
    CHECK(!json_object_clear(values));
    CHECK(!json_object_set_new(app, "enable_sandbox", json_false()));
    RUN("9.4.4");
    CHECK(json_is_false(GET("sandbox")) && !strcmp(json_string_value(GET("remote")), "available"));
    CHECK(!json_object_set_new(values,"sandbox",json_true()));
    RUN("9.4.4");
    CHECK(json_is_true(GET("nativeWindowOpen")));
    CHECK(!json_object_clear(values));
    RUN("19.1.9");
    CHECK(json_is_true(GET("sandbox")));
    CHECK(!json_object_set_new(values,"preload",json_string("relative")));
    RUN("19.1.9");
    CHECK(json_is_null(GET("preload")) && json_is_true(GET("sandbox")));
    CHECK(!json_object_set_new(values,"preload",json_string("/x.js")));
    RUN("19.1.9");
    CHECK(json_is_false(GET("sandbox")));
    CHECK(!json_array_append_new(unknown,json_string("nodeIntegration")));
    RUN("44.12.2");
    CHECK(!GET("sandbox") && !GET("nodeIntegration"));
    CHECK(!json_object_set_new(app,"enable_sandbox",json_true()));
    CHECK(!json_object_set_new(values,"partition",json_string("persist:other")));
    CHECK(!json_object_set_new(values,"session",json_pack("{s:s}","partition","mem")));
    RUN("44.12.2");
    CHECK(json_is_true(GET("sandbox")) && !strcmp(json_string_value(GET("partition")), "memory"));
    CHECK(!json_object_set_new(values,"session",json_object()));
    RUN("28.3.3");
    CHECK(!GET("partition") && !strcmp(json_string_value(GET("remote")), "unavailable"));
    CHECK(!json_object_set_new(values,"webSecurity",json_integer(0)));
    RUN("28.3.3");
    CHECK(!GET("webSecurity") && !GET("allowRunningInsecureContent"));
    json_decref(out);
    out = NULL;
    CHECK(!json_object_clear(values));
    CHECK(!json_object_setn_new(values, "preload\0suffix", 14, json_string("/x.js")));
    CHECK(ed_effective(c,"44.12.2",values,unknown,app,&out) == ED_INVALID && !out);
    CHECK(!json_object_clear(values));
    CHECK(!json_object_set_new(values,"noSuchPreference",json_true()));
    CHECK(ed_effective(c,"44.12.2",values,unknown,app,&out) == ED_UNKNOWN_NAME && !out);
    json_decref(app);
    json_decref(values);
    json_decref(unknown);
    ec_free(c);
    return 0;
}
