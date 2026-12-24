/* report.h -- a verdict's canonical JSON report and its summary. */
#ifndef DRYDOCK_VERDICT_REPORT_H
#define DRYDOCK_VERDICT_REPORT_H

#include <stdint.h>
#include <stdio.h>

#include "finding.h"
#include "inventory.h"

typedef struct {
    const char *tool;                       /* "drydock-verdict VERSION" */
    int full;
    const char *executable_name;            /* NULL without --executable */
    const unsigned char *executable_sha256;
    const unsigned char *floor_sha256, *exports_sha256;
    const unsigned char *objc_manifest_sha256;   /* NULL without one */
    const char *recaulk_exports_sha256;     /* NULL without --recaulk */
    size_t recaulk_dylibs;
} vd_report_meta;

/* The report as RFC 8785 JSON. FS must be sorted (vd_findings_sort). 0, or -1 out of memory. */
int vd_report_json(const vd_inventory *inv, const vd_findings *fs, const vd_report_meta *meta, uint8_t **out, size_t *n);
/* The summary: a line per INPUT, a line per finding, then the draft recipe. 0, or -1 when OUT cannot be written. */
int vd_summary(FILE *out, const vd_inventory *inv, const vd_findings *fs);

#endif
