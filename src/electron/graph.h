/* graph.h -- parser-neutral, conservative Electron source reachability. */
#ifndef DRYDOCK_ELECTRON_GRAPH_H
#define DRYDOCK_ELECTRON_GRAPH_H

#include "electron/javascript.h"

enum { EG_RECORD_CANDIDATES = 4096, EG_MAX_CANDIDATES = 65536,
       EG_MAX_SOURCES = 262144, EG_MAX_RECORDS = 262144,
       EG_MAX_TARGETS = 262144, EG_MAX_ORIGINS = 524289 };

typedef enum { EG_REQUIRE, EG_STATIC_IMPORT, EG_DYNAMIC_IMPORT, EG_PRELOAD,
               EG_PAGE, EG_WORKER, EG_CHILD } eg_call;
/* BUILTIN is for a positively proved builtin only. EXTERNAL_UNREAD is code
 * outside the retained app and therefore a may-reach/unread origin. */
typedef enum { EG_BIND_MEMBER, EG_BIND_BUILTIN, EG_BIND_EXTERNAL_UNREAD,
               EG_BIND_UNKNOWN } eg_binding;
typedef enum { EG_ROOT_MAIN, EG_ROOT_PRELOAD, EG_ROOT_PAGE,
               EG_ROOT_WORKER, EG_ROOT_CHILD } eg_root;
typedef enum { EG_ACCEPT = 0, EG_INVALID = 1, EG_NOMEM = -1 } eg_result;

typedef struct {
    const char *specifier; /* raw spelling; copied by eg_add_fact */
    size_t member;         /* only for EG_BIND_MEMBER */
    eg_binding binding;
} eg_candidate;
typedef struct {
    size_t start, end;     /* nonempty half-open byte span in loaded source */
    eg_call call;
    const eg_candidate *candidate;
    size_t n;
} eg_fact;

typedef struct {
    size_t member;         /* ET_NONE only for an inline page script */
    size_t page_member, page_start, page_end;
    char *page_url;        /* inline identity includes URL context */
    char *why;             /* source read refusal, when present */
    ej_mode mode;
    size_t size;
    unsigned char sha256[32];
    ej_state state;
    unsigned root : 1;
    unsigned edges_complete : 1;
    unsigned may_reach : 1;
    size_t first_edge;     /* private linked record list */
} eg_source;
typedef struct {
    size_t source, start, end, first_candidate, n, total, next;
    eg_call call;
    unsigned unknown : 1;
    unsigned resource_limited : 1;
    unsigned external_unread : 1;
} eg_edge;
typedef struct {
    char *specifier;
    size_t target;         /* source index, or ET_NONE */
    eg_binding binding;
} eg_target;
typedef struct { size_t member, source; } eg_member_index;
typedef enum { EG_ORIGIN_MAIN, EG_ORIGIN_SOURCE, EG_ORIGIN_EDGE,
               EG_ORIGIN_ROOT } eg_origin_kind;
typedef struct {
    eg_origin_kind kind;
    eg_root root_kind;     /* only for EG_ORIGIN_ROOT */
    size_t source;         /* ET_NONE for missing main or unlocated unknown root */
    size_t start, end;     /* source byte span for an edge or located root */
    char *reason;          /* owned */
    char *place;           /* owned main attempt or unknown-root location */
} eg_origin;
typedef struct {
    eg_source *source; size_t nsource, csource;
    eg_edge *edge; size_t nedge, cedge;
    eg_target *target; size_t ntarget, ctarget;
    eg_member_index *by_member; size_t nmember, cmember;
    eg_origin *origin; size_t norigin, corigin;
    eg_origin *unknown_root; size_t nunknown_root, cunknown_root;
    char *main_place;
    int roots_complete, missing_main, root_loss, outside, graph_incomplete;
} eg_graph;

/* An EP_OK main alone is a proved initial root. No inventory row closes root discovery. */
int eg_init(eg_graph *g, const ej_inventory *v, const ep_payload *p);
void eg_free(eg_graph *g);
/* Add a retained file with its member ID, including extensionless discoveries
 * and page containers before their inline scripts. A new member reopens root closure. */
int eg_add_file(eg_graph *g, const ej_source *s, size_t *index);
/* Inline identity is page member, byte span and URL. PAGE_BYTES must be the
 * exact loaded EJ_PAGE_BYTES snapshot; SCRIPT_BYTES must be EJ_SCRIPT or
 * EJ_MODULE and equal the page's [START,END) slice.
 * A transforming extractor must leave the graph incomplete instead. */
int eg_add_inline(eg_graph *g, size_t page_member, size_t start, size_t end,
                  const char *url, const ej_loaded *page_bytes,
                  const ej_loaded *script_bytes, size_t *index);
size_t eg_find_member(const eg_graph *g, size_t member);
/* Qualifying other root classes is an explicit extraction/evidence gate. */
int eg_add_root(eg_graph *g, size_t source, eg_root kind, int qualified);
/* A reachable but unbounded preload/page/worker/child root may reach every
 * retained member and outside. SOURCE is ET_NONE or the owning source with a
 * valid byte span. Failed attempts also leave reachability conservative. */
int eg_add_unknown_root(eg_graph *g, eg_root kind, size_t source,
                        size_t start, size_t end, const char *reason,
                        const char *place);
void eg_roots_qualified(eg_graph *g);
/* Each accepted fact and coverage verdict must refer to the exact loaded bytes. */
int eg_add_fact(eg_graph *g, size_t source, const ej_loaded *bytes,
                const eg_fact *fact, int qualified);
int eg_cover_source(eg_graph *g, size_t source, const ej_loaded *bytes,
                     int semantic_coverage_qualified);
/* Recompute transitively after additions; unknown reaches all retained sources and outside. */
int eg_evaluate(eg_graph *g);
#endif
