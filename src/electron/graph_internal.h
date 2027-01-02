#ifndef DRYDOCK_ELECTRON_GRAPH_INTERNAL_H
#define DRYDOCK_ELECTRON_GRAPH_INTERNAL_H

#include "electron/graph.h"

enum { EG_MAX_LOADER_SITES = 65536 };

typedef struct {
    size_t start, end;
    eg_call call;
    eg_loader_subtype subtype;
} eg_loader_site;

/* One synchronous batch for one explicit source view. BYTES and SITES are
 * immutable and independent of graph storage for the duration of this call.
 * Verify the source and all descriptors before inserting any unknown facts.
 * ACCEPTED counts the accepted prefix (including duplicates) on exhaustion. */
int eg_add_loader_sites(eg_graph *g, size_t view, const ej_loaded *bytes,
                        const eg_loader_site *sites, size_t count, size_t *accepted);

#endif
