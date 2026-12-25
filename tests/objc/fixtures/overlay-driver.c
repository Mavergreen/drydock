/* Test-only harness for what an overlay's headers declare: objc-overlay-driver REFERENCES OVERLAY MAP KEY loads the SDK
 * facts of set REFERENCES with those of directory OVERLAY, whose manifest it does not read, and prints yes or no: whether
 * MAP, "method" (pub_method) or "protocol" (pub_proto), has KEY, "OWNER<TAB>KIND<TAB>SELECTOR".
 * Exit 0 answered, 4 cannot-measure, 2 usage. */
#include "report.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int main(int argc, char **argv) {
    ObjcAnalysis *a;
    size_t k;
    int rc;
    if (argc != 5 || (strcmp(argv[3], "method") && strcmp(argv[3], "protocol"))) {
        fprintf(stderr, "usage: objc-overlay-driver REFERENCES OVERLAY method|protocol KEY\n");
        return 2;
    }
    if (!(a = objc_analysis_create())) return 4;
    if (!(a->overlays = calloc(1, sizeof *a->overlays))) { objc_analysis_destroy(a); return 4; }
    a->n_overlays = 1;
    if (objc_set_string(&a->references_dir, argv[1]) || objc_set_string(&a->overlays[0].dir, argv[2]) || objc_set_string(&a->overlays[0].name, "driven")) rc = 4;
    else rc = objc_load_declarations(a);
    if (!rc) printf("%s\n", objc_map_get(!strcmp(argv[3], "method") ? a->pub_method : a->pub_proto, argv[4]) ? "yes" : "no");
    for (k = 0; k < a->n_errors; k++) fprintf(stderr, "%s: %s\n", a->errors[k].code, a->errors[k].detail ? a->errors[k].detail : "");
    objc_analysis_destroy(a);
    return rc;
}
