/* graph_report_ea.h -- fail-closed projection from Piece 3 eg_graph + epl_summary
 * into existing ea_report (RFC 8785 JCS) without wiring unvendored parsers into
 * ea_analyze(). Never emits EA_SUPPORTED or EA_WILL_ADAPT. */
#ifndef DRYDOCK_ELECTRON_GRAPH_REPORT_EA_H
#define DRYDOCK_ELECTRON_GRAPH_REPORT_EA_H

#include "electron/pipeline.h"
#include "electron/report.h"

/* Project Piece 3 graph/summary state conservatively into R as EA_UNRESOLVED
 * findings (and EA_NOTE for resolver_quirks), raising R->javascript to at least
 * the JS source count seen. Calls ea_sort(R) before returning EG_ACCEPT.
 * Never alters existing drydock-electron analyze output unless explicitly called.
 * Returns EG_ACCEPT, EG_INVALID, or EG_NOMEM. */
int epr_project_to_ea_report(const eg_graph *g, const epl_summary *summary,
                             ea_report *r);

#endif
