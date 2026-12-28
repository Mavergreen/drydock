#include "arch_names.h"
#include "patch_provenance.h"
#include <stdio.h>
#include <string.h>

#define CHECK(x) do { if (!(x)) { fprintf(stderr, "line %d: %s\n", __LINE__, #x); return 1; } } while (0)

int main(void) {
    char *labels[] = {"A", "", "A", "\t\n%\303\251"};
    dp_group groups[] = {{"private", labels, 4}, {NULL, NULL, 0}, {NULL, NULL, 0}};
    dp_hunk hunks[4];
    dp_manifest m;
    memset(hunks, 0, sizeof hunks);
    memset(&m, 0, sizeof m);
    FILE *out = tmpfile();
    char buf[1024];
    const char expected[] =
        "drydock-patch-provenance\t1\n"
        "target\t/System/a%20b\nmanifest_sha256\tabc\n"
        "source\tfirst%20last\nterms\ta/b%3A1\nbuild\tA_2.3-4\n"
        "base_sha256\t123\nresult_sha256\t456\nsignature\tstale\n"
        "group\t1\tA\t\tA\t%09%0A%25%C3%A9\nhunks\t1\tx86_64\t2\nhunks\t1\ti386\t1\n"
        "group\t2\ngroup\t3\nhunks\t3\ti386\t1\n"
        "observed_sha256\t789\nstate\tother\nend\n";

    m.target = "/System/a b"; m.source = "first last"; m.terms = "a/b:1"; m.build = "A_2.3-4";
    strcpy(m.manifest_sha256, "abc"); strcpy(m.base, "123"); strcpy(m.result, "456");
    m.sig = DP_SIG_STALE;
    m.groups = groups; m.ngroups = 3;
    m.hunks = hunks; m.nhunks = 4;
    hunks[0].arch = hunks[3].arch = ma_lookup("i386");
    hunks[1].arch = hunks[2].arch = ma_lookup("x86_64");
    hunks[3].group = 2;
    CHECK(out);
    CHECK(dp_describe(out, &m, "789", DP_AT_OTHER) == 0);
    rewind(out);
    CHECK(fread(buf, 1, sizeof buf, out) == sizeof expected - 1);
    CHECK(!memcmp(buf, expected, sizeof expected - 1));
    CHECK(fclose(out) == 0);

    out = fopen("/dev/null", "r");
    CHECK(out);
    CHECK(dp_describe(out, &m, "789", DP_AT_OTHER) == 2);
    fclose(out);
    return 0;
}
