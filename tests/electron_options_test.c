#include "electron/options.h"
#include <stdio.h>
#include <stdlib.h>

#define CHECK(expr) do { if (!(expr)) { fprintf(stderr, "line %d: %s\n", __LINE__, #expr); return 1; } } while (0)
#define KEY(s) {s, sizeof(s)-1}
static int alternatives(void)
{
    const eo_key a[] = {KEY("show")};
    const eo_key b[] = {KEY("icon"), KEY("show"), KEY("show")};
    const eo_key unknown[] = {{NULL, 0}};
    const eo_branch first[] = {{a, 1}, {unknown, 1}};
    const eo_branch second[] = {{NULL, 0}, {b, 3}, {unknown, 1}};
    const eo_choice input[] = {{first, 2}, {second, 3}, {first, 1}};
    eo_write out[6];
    CHECK(eo_writes(input, 2, 0, "show", out, 6) == 6);
    CHECK(out[0].state == EO_WRITTEN && !out[0].unknown_keys && out[0].choice == 0);
    CHECK(out[1].state == EO_WRITTEN && !out[1].unknown_keys && out[1].choice == 1 &&
          out[1].branch == 1 && out[1].key == 2);
    CHECK(out[2].state == EO_UNRESOLVED && out[2].unknown_keys);
    CHECK(out[3].state == EO_UNRESOLVED && out[3].unknown_keys);
    CHECK(out[4].state == EO_WRITTEN && out[4].unknown_keys && out[4].choice == 1);
    CHECK(out[5].state == EO_UNRESOLVED && out[5].unknown_keys);
    CHECK(eo_writes(input, 3, 0, "show", out, 6) == 6);
    for (size_t i = 0; i < 6; i++)
        CHECK(out[i].state == EO_WRITTEN && out[i].choice == 2 && out[i].branch == 0 && out[i].key == 0);
    CHECK(!eo_writes(input, 2, 1, "show", out, 6));
    CHECK(!eo_writes(input, 2, 0, "show", out, 5));
    CHECK(out[0].choice == 2);
    CHECK(eo_writes(NULL, 0, 0, "show", out, 1) == 1 && out[0].state == EO_MISSING);
    const eo_branch invalid = {NULL, 1};
    const eo_choice broken[] = {{&invalid, 1}, {first, 0}, {NULL, 1}, {first, (size_t)-1}};
    for (size_t i = 0; i < 4; i++) CHECK(!eo_writes(&broken[i], 1, 0, "show", out, 6));
    eo_choice powers[13];
    for (size_t i = 0; i < 13; i++) powers[i] = input[0];
    eo_write *many = calloc(8192, sizeof *many);
    CHECK(many);
    CHECK(eo_writes(powers, 12, 0, "show", many, 8192) == 4096);
    CHECK(!eo_writes(powers, 13, 0, "show", many, 8192));
    free(many);
    return 0;
}

int main(void)
{
    CHECK(!alternatives());
    const eo_key keys[] = {KEY("webPreferences"), {NULL,0}, KEY("show"),
                           KEY("webPreferences"), KEY("webPreferences\0other")};
    const char *name = "webPreferences";
    eo_slot r = eo_lookup(keys, 0, 0, name);
    CHECK(r.state == EO_MISSING && !r.unknown_keys);
    r = eo_lookup(keys, 1, 0, name);
    CHECK(r.state == EO_WRITTEN && r.index == 0 && !r.unknown_keys);
    r = eo_lookup(keys, 3, 0, name);
    CHECK(r.state == EO_UNRESOLVED && r.unknown_keys);
    r = eo_lookup(keys, 5, 0, name);
    CHECK(r.state == EO_WRITTEN && r.index == 3 && r.unknown_keys);
    r = eo_lookup(keys, 5, 0, "show");
    CHECK(r.state == EO_WRITTEN && r.index == 2 && r.unknown_keys);
    r = eo_lookup(keys, 5, 0, "other");
    CHECK(r.state == EO_UNRESOLVED && r.unknown_keys);
    r = eo_lookup(keys, 5, 1, name);
    CHECK(r.state == EO_UNRESOLVED && r.unknown_keys);
    r = eo_lookup(NULL, 1, 0, name);
    CHECK(r.state == EO_UNRESOLVED && r.unknown_keys);
    r = eo_lookup(keys, 1, 0, NULL);
    CHECK(r.state == EO_UNRESOLVED && r.unknown_keys);
    const eo_key prefs[] = {KEY("sandbox"), KEY("sandbox"), KEY("Sandbox")};
    r = eo_lookup(prefs, 3, 0, "sandbox");
    CHECK(r.state == EO_WRITTEN && r.index == 1 && !r.unknown_keys);
    r = eo_lookup(prefs, 3, 0, "preload");
    CHECK(r.state == EO_MISSING && !r.unknown_keys);
    return 0;
}
