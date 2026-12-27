/* finding.h -- a verdict's findings, each keyed by (address, check, subject). */
#ifndef DRYDOCK_VERDICT_FINDING_H
#define DRYDOCK_VERDICT_FINDING_H

#include <stddef.h>

typedef enum { VD_BLOCKER, VD_SPECULATIVE, VD_NOTE } vd_severity;
typedef enum { VD_R_NONE, VD_R_RETARGET, VD_R_RECIPE, VD_R_TOOL, VD_R_BACKFILL, VD_R_REBUILD, VD_R_NONE_KNOWN } vd_remedy_kind;
typedef struct vd_finding vd_finding;
typedef struct vd_findings vd_findings;
vd_findings *vd_findings_new(void);
vd_finding *vd_add(vd_findings *fs, const char *address, const char *check, const char *subject, vd_severity s);
int vd_ev_str(vd_finding *f, const char *key, const char *value);               /* evidence: what was read, where */
int vd_ev_list(vd_finding *f, const char *key, const char *const *values, size_t n);
int vd_ev_unreported(vd_finding *f, const char *key, const char *value);        /* for a caller; no report shows it */
int vd_remedy(vd_finding *f, vd_remedy_kind k, const char *text, int speculative); /* the primary remedy */
int vd_remedy_alt(vd_finding *f, vd_remedy_kind k, const char *text, int speculative); /* next in the spec's order */
int vd_remedy_line(vd_finding *f, const char *fmt, ...);   /* a statement line of the last remedy set */
int vd_remedy_tool(vd_finding *f, const char *tool);       /* VD_R_TOOL */
int vd_remedy_provider(vd_finding *f, const char *p);      /* VD_R_BACKFILL: "recaulk" or "swift-runtime" */
void vd_lowered(vd_finding *f);                            /* "measured after the classic lowering" */
void vd_lowered_at(vd_findings *fs, const char *address);   /* vd_lowered on every finding at ADDRESS */
size_t vd_count(const vd_findings *fs, vd_severity s);
void vd_findings_free(vd_findings *fs);

/* Sorts the findings bytewise by address, check and subject, and makes each key unique: of findings that share
 * one, the second and later, in the order they were added, get " #2", " #3"... on their subject. 0, or -1 out of
 * memory. */
int vd_findings_sort(vd_findings *fs);
size_t vd_findings_n(const vd_findings *fs);
const vd_finding *vd_finding_at(const vd_findings *fs, size_t i);
vd_finding *vd_finding_edit(vd_findings *fs, size_t i);   /* the same, to change a severity or add evidence */

/* A finding's parts, for the report. */
typedef struct {
    vd_remedy_kind kind;
    char *text, *tool, *provider;
    int speculative;
    char **lines;
    size_t nlines;
} vd_remedy_t;
typedef struct {
    char *key;
    char **values;
    size_t n;
    int list;          /* 1: a list of n values; 0: one string */
    int unreported;
} vd_evidence;
struct vd_finding {
    char *address, *check, *subject;
    vd_severity severity;
    int lowered;
    vd_evidence *ev;
    size_t nev;
    vd_remedy_t *rem;  /* rem[0] the primary, then the alternatives */
    size_t nrem;
    size_t order;
};
const char *vd_severity_name(vd_severity s);
const char *vd_remedy_name(vd_remedy_kind k);

#endif
