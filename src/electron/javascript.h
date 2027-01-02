/* javascript.h -- potential JavaScript sources retained in an Electron app. */
#ifndef DRYDOCK_ELECTRON_JAVASCRIPT_H
#define DRYDOCK_ELECTRON_JAVASCRIPT_H

#include "electron/payload.h"

typedef enum { EJ_SCRIPT, EJ_MODULE, EJ_UNKNOWN, EJ_PAGE_BYTES } ej_mode;
typedef enum { EJ_READY, EJ_TOO_LARGE, EJ_UNREADABLE, EJ_UNKNOWN_MODE } ej_state;
enum { EJ_ORIGIN_EXTENSION = 1, EJ_ORIGIN_SHEBANG = 2, EJ_ORIGIN_MAIN = 4,
       EJ_ORIGIN_LOADER = 8, EJ_ORIGIN_PAGE = 16 };

typedef struct {
    size_t member;          /* ET_NONE for an unresolved main origin */
    char *path;             /* owned; NULL when the origin has no knowable path */
    uint64_t size;
    unsigned char sha256[32];
    ej_mode mode;
    unsigned origin;
    ej_state state;
    char *why;              /* owned reason until a bounded read succeeds */
} ej_source;

typedef struct {
    ej_source *source;
    size_t n, cap;
    int graph_incomplete;  /* never infer absence from this seed inventory */
} ej_inventory;

/* Selects seeds without reading bytes. Returns 0 or -1 for allocation failure. */
int ej_collect(const et_tree *t, const ep_payload *p, ej_inventory *out);
/* 0 after per-source states are updated; -1 allocation failure, -2 cwd restore/work failure.
 * LIMIT is normally 64 MiB. This measures bytes without retaining them.
 * Call only in a single-threaded process: the 10.9 path walker temporarily changes process cwd. */
int ej_read_sources(const et_tree *t, ej_inventory *v, size_t limit);
typedef enum { EJ_LOAD_OK = 0, EJ_LOAD_UNREAD = 1, EJ_LOAD_NOMEM = -1, EJ_LOAD_WORK = -2 } ej_load_result;
typedef struct {
    uint8_t *bytes;       /* owned, with one trailing NUL for callers that need it */
    size_t n;
    ej_mode mode;         /* inventory hint, not a parser verdict */
    char *why;            /* owned when the source is unread */
} ej_loaded;
/* Reopens and verifies one source; READY from a prior scan does not authorize stale bytes.
 * LIMIT may be lowered for tests, but never raises the 64 MiB production ceiling.
 * Call only in a single-threaded process; release OUT with ej_loaded_free after any result. */
/* Scoped to one immutable tree. Recheck the path and member on every load. */
typedef struct ej_reader ej_reader;
ej_reader *ej_reader_new(const et_tree *tree);
void ej_reader_free(ej_reader *reader);
int ej_reader_load(ej_reader *reader, const ej_source *s, size_t limit, ej_loaded *out);

int ej_load_source(const et_tree *t, const ej_source *s, size_t limit, ej_loaded *out);
/* Reopen a qualified page container without assigning a JavaScript module mode.
 * S must be a retained PAGE-origin snapshot with EJ_PAGE_BYTES. A successful
 * read verifies the indexed member and physical bytes; it does not discover
 * page scripts or establish that the page is reachable. */
int ej_load_page(const et_tree *t, const ej_source *s, size_t limit, ej_loaded *out);
void ej_loaded_free(ej_loaded *out);
void ej_free(ej_inventory *v);

#endif
