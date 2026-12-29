/* run.h -- drydock-verdict's checks as one in-process call, returning the inventory, sorted findings, report
 * metadata, resolved load edges and 10.9 exports table. */
#ifndef DRYDOCK_VERDICT_RUN_H
#define DRYDOCK_VERDICT_RUN_H

#include "checks.h"
#include "finding.h"
#include "inventory.h"
#include "loads.h"
#include "report.h"
#include "walk.h"

struct vd_recaulk;

typedef struct {
    const char *tool;                 /* the name in every message on stderr; NULL for "drydock-verdict" */
    const char *floor, *exports, *references, *resource_references, *recaulk, *executable;
    int full;
    int electron_left_out;            /* the runtime's images are staged by their load commands alone, and neither they
                                       * nor what only they load get the Objective-C check */
    mw_visit also; void *also_ctx;    /* sees each member of the one walk, before the inventory does; NULL for none */
    mw_replacement *replace; size_t nreplace;
} vd_run_opts;

typedef struct {
    unsigned char exe[32], floor[32], exports[32], manifest[32];
} vd_run_digests;

/* Owns all it points to, META's strings and digests too; movable by value. */
typedef struct {
    vd_inventory inv;
    vd_findings *fs;
    vd_report_meta meta;
    vd_deps deps;
    mld_exports *exports;
    mld_floor *floor;
    struct vd_recaulk *recaulk;
    char *tool_str;
    char *exe_name;
    vd_run_digests *digests;
} vd_run_result;

int  vd_run(const char *const *inputs, int n, const mw_limits *lim, const vd_run_opts *o, vd_run_result *out); /* 0, or 4 said */
void vd_run_free(vd_run_result *r);

#endif
