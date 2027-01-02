/* graph.c -- retained-source graph facts, with no parser or resolver policy. */
#include "electron/graph_internal.h"

#include <CommonCrypto/CommonDigest.h>
#include <stdlib.h>
#include <string.h>

#ifdef EG_TEST_HOOK
void *(*eg_eval_alloc)(size_t) = malloc;
size_t eg_origin_adds;
size_t eg_loaded_hashes;
size_t eg_dedup_checks;
size_t eg_spread_scans;
#define EG_EVAL_ALLOC eg_eval_alloc
#else
#define EG_EVAL_ALLOC malloc
#endif

static int grow(void **p, size_t *cap, size_t need, size_t item, size_t limit) {
    size_t n = *cap ? *cap : 16;
    void *q;
    if (need > limit) return EG_INVALID;
    if (need <= *cap) return EG_ACCEPT;
    while (n < need) {
        if (n > limit / 2) { n = limit; break; }
        n *= 2;
    }
    if (n > limit) n = limit;
    if (n < need || n > SIZE_MAX / item) return EG_INVALID;
    q = realloc(*p, n * item);
    if (!q) return EG_NOMEM;
    *p = q; *cap = n;
    return EG_ACCEPT;
}

static size_t member_slot(size_t member, size_t cap) {
    /* Multiplication is defined modulo size_t; the table size is a power of two. */
    return (member * (size_t)11400714819323198485ULL) & (cap - 1);
}

static int grow_members(eg_graph *g) {
    size_t cap = g->cmember ? g->cmember : 16;
    eg_member_index *next;
    if (g->nmember >= EG_MAX_SOURCES) return EG_INVALID;
    if (g->cmember && g->nmember + 1 <= cap / 2) return EG_ACCEPT;
    if (g->cmember) {
        if (cap >= 2 * EG_MAX_SOURCES) return EG_INVALID;
        cap *= 2;
    }
    next = malloc(cap * sizeof *next);
    if (!next) return EG_NOMEM;
    for (size_t i = 0; i < cap; i++) next[i].member = ET_NONE;
    for (size_t i = 0; i < g->cmember; i++) {
        if (g->by_member[i].member != ET_NONE) {
            size_t at = member_slot(g->by_member[i].member, cap);
            while (next[at].member != ET_NONE) at = (at + 1) & (cap - 1);
            next[at] = g->by_member[i];
        }
    }
    free(g->by_member);
    g->by_member = next;
    g->cmember = cap;
    return EG_ACCEPT;
}

size_t eg_find_member(const eg_graph *g, size_t member) {
    size_t at;
    if (!g || !g->cmember || member == ET_NONE) return ET_NONE;
    at = member_slot(member, g->cmember);
    while (g->by_member[at].member != ET_NONE) {
        if (g->by_member[at].member == member) return g->by_member[at].source;
        at = (at + 1) & (g->cmember - 1);
    }
    return ET_NONE;
}

int eg_add_file(eg_graph *g, const ej_source *s, size_t *index) {
    size_t existing, i, at;
    char *why = NULL;
    int rc;
    if (!g || !s || s->member == ET_NONE || s->size > SIZE_MAX) return EG_INVALID;
    existing = eg_find_member(g, s->member);
    if (existing != ET_NONE) {
        eg_source *old = &g->source[existing];
        if (old->size != s->size || old->mode != s->mode ||
            memcmp(old->sha256, s->sha256, 32)) {
            for (size_t v = existing; v != ET_NONE; v = g->source[v].next_context) {
                g->source[v].state = EJ_UNREADABLE;
                g->source[v].edges_complete = 0;
            }
            g->roots_complete = 0;
            g->graph_incomplete = 1;
            return EG_INVALID;
        }
        if (s->state != old->state) {
            size_t count = 0, k = 0;
            char **whys = NULL;
            for (size_t v = existing; v != ET_NONE; v = g->source[v].next_context) count++;
            if (s->why) {
                const char *src_why = strlen(s->why) <= 4096 ? s->why : "Source read refusal.";
                whys = calloc(count, sizeof *whys);
                if (!whys) return EG_NOMEM;
                for (size_t j = 0; j < count; j++) {
                    whys[j] = strdup(src_why);
                    if (!whys[j]) {
                        for (size_t m = 0; m < j; m++) free(whys[m]);
                        free(whys);
                        return EG_NOMEM;
                    }
                }
            }
            for (size_t v = existing; v != ET_NONE; v = g->source[v].next_context, k++) {
                free(g->source[v].why);
                g->source[v].why = whys ? whys[k] : NULL;
                g->source[v].state = s->state;
                g->source[v].edges_complete = 0;
            }
            free(whys);
            g->roots_complete = 0;
            g->graph_incomplete = 1;
        }
        if (index) *index = existing;
        return EG_ACCEPT;
    }
    g->roots_complete = 0;
    g->graph_incomplete = 1;
    if (s->why) {
        why = strdup(strlen(s->why) <= 4096 ? s->why : "Source read refusal.");
        if (!why) return EG_NOMEM;
    }
    rc = grow((void **)&g->source, &g->csource, g->nsource + 1,
              sizeof *g->source, EG_MAX_SOURCES);
    if (rc == EG_ACCEPT) rc = grow_members(g);
    if (rc != EG_ACCEPT) { free(why); return rc; }
    i = g->nsource++;
    memset(&g->source[i], 0, sizeof g->source[i]);
    g->source[i].member = s->member;
    g->source[i].page_member = ET_NONE;
    g->source[i].next_context = ET_NONE;
    g->source[i].why = why;
    g->source[i].mode = s->mode;
    g->source[i].size = (size_t)s->size;
    memcpy(g->source[i].sha256, s->sha256, 32);
    g->source[i].state = s->state;
    g->source[i].first_edge = ET_NONE;
    at = member_slot(s->member, g->cmember);
    while (g->by_member[at].member != ET_NONE) at = (at + 1) & (g->cmember - 1);
    g->by_member[at].member = s->member;
    g->by_member[at].source = i;
    g->nmember++;
    if (index) *index = i;
    g->roots_complete = 0;
    g->graph_incomplete = 1;
    return EG_ACCEPT;
}

int eg_init(eg_graph *g, const ej_inventory *v, const ep_payload *p) {
    size_t main = ET_NONE;
    int rc;
    if (!g || !v || !p || (v->n && !v->source)) return EG_INVALID;
    memset(g, 0, sizeof *g);
    g->main_source = ET_NONE;
    g->graph_incomplete = 1;
    for (size_t i = 0; i < v->n; i++) {
        if (v->source[i].member == ET_NONE) continue;
        rc = eg_add_file(g, &v->source[i], NULL);
        if (rc != EG_ACCEPT) { eg_free(g); return rc; }
    }
    if (p->main_attempt) {
        g->main_place = strdup(strlen(p->main_attempt) <= 4096 ?
                               p->main_attempt : "Main attempt exceeds the path limit.");
        if (!g->main_place) { eg_free(g); return EG_NOMEM; }
    }
    if (p->main_state == EP_OK) {
        main = eg_find_member(g, p->main);
        if (main == ET_NONE) g->missing_main = 1;
        else { g->source[main].root = 1; g->main_source = main; }
    } else g->missing_main = 1;
    return EG_ACCEPT;
}

void eg_free(eg_graph *g) {
    if (!g) return;
    for (size_t i = 0; i < g->nsource; i++) {
        free(g->source[i].page_url);
        free(g->source[i].context_key);
        free(g->source[i].why);
    }
    for (size_t i = 0; i < g->ntarget; i++) free(g->target[i].specifier);
    for (size_t i = 0; i < g->norigin; i++) {
        free(g->origin[i].reason);
        free(g->origin[i].place);
    }
    for (size_t i = 0; i < g->nunknown_root; i++) {
        free(g->unknown_root[i].reason);
        free(g->unknown_root[i].place);
    }
    free(g->source); free(g->edge); free(g->target); free(g->by_member);
    free(g->origin); free(g->unknown_root); free(g->main_place);
    memset(g, 0, sizeof *g);
}

static int hash_loaded(const ej_loaded *bytes, size_t *n, unsigned char digest[32]) {
    if (!bytes || !bytes->bytes || bytes->n > ((size_t)64 << 20)) return EG_INVALID;
#ifdef EG_TEST_HOOK
    eg_loaded_hashes++;
#endif
    CC_SHA256(bytes->bytes, (CC_LONG)bytes->n, digest);
    *n = bytes->n;
    return EG_ACCEPT;
}

static int matches(const eg_source *s, const ej_loaded *bytes) {
    unsigned char digest[32];
    size_t n;
    return s->state == EJ_READY && bytes && s->mode == bytes->mode &&
           hash_loaded(bytes, &n, digest) == EG_ACCEPT && n == s->size && !memcmp(digest, s->sha256, 32);
}

static int reject_inline(eg_graph *g) {
    if (g) { g->roots_complete = 0; g->graph_incomplete = 1; }
    return EG_INVALID;
}

int eg_add_inline(eg_graph *g, size_t page_member, size_t start, size_t end,
                  const char *url, const ej_loaded *page_bytes,
                  const ej_loaded *script_bytes, size_t *index) {
    unsigned char digest[32];
    size_t n, i, page_index;
    char *url_copy;
    int rc;
    if (!g || page_member == ET_NONE || !url || strlen(url) > 4096 ||
        start >= end || !page_bytes || !script_bytes ||
        page_bytes->mode != EJ_PAGE_BYTES ||
        (script_bytes->mode != EJ_SCRIPT && script_bytes->mode != EJ_MODULE))
        return reject_inline(g);
    page_index = eg_find_member(g, page_member);
    if (page_index == ET_NONE || !matches(&g->source[page_index], page_bytes) ||
        end > page_bytes->n || !page_bytes->bytes ||
        hash_loaded(script_bytes, &n, digest) != EG_ACCEPT || n != end - start ||
        memcmp(page_bytes->bytes + start, script_bytes->bytes, n))
        return reject_inline(g);
    for (i = 0; i < g->nsource; i++) {
        eg_source *s = &g->source[i];
        if (s->member == ET_NONE && s->page_member == page_member &&
            s->page_start == start && s->page_end == end && !strcmp(s->page_url, url)) {
            if (s->size != n || s->mode != script_bytes->mode ||
                memcmp(s->sha256, digest, 32)) {
                s->state = EJ_UNREADABLE;
                s->edges_complete = 0;
                return reject_inline(g);
            }
            if (index) *index = i;
            return EG_ACCEPT;
        }
    }
    g->roots_complete = 0;
    g->graph_incomplete = 1;
    url_copy = strdup(url);
    if (!url_copy) return EG_NOMEM;
    rc = grow((void **)&g->source, &g->csource, g->nsource + 1,
              sizeof *g->source, EG_MAX_SOURCES);
    if (rc != EG_ACCEPT) { free(url_copy); return rc; }
    i = g->nsource++;
    memset(&g->source[i], 0, sizeof g->source[i]);
    g->source[i].member = ET_NONE;
    g->source[i].page_member = page_member;
    g->source[i].page_start = start;
    g->source[i].page_end = end;
    g->source[i].page_url = url_copy;
    g->source[i].next_context = ET_NONE;
    g->source[i].mode = script_bytes->mode;
    g->source[i].size = n;
    memcpy(g->source[i].sha256, digest, 32);
    g->source[i].state = EJ_READY;
    g->source[i].first_edge = ET_NONE;
    if (index) *index = i;
    g->roots_complete = 0;
    g->graph_incomplete = 1;
    return EG_ACCEPT;
}

static const char *norm_key(const char *key) {
    return key && *key ? key : NULL;
}

static int keys_equal(const char *a, const char *b) {
    a = norm_key(a); b = norm_key(b);
    if (!a || !b) return a == b;
    return !strcmp(a, b);
}

static int root_matches_context(eg_root kind, const eg_source *s) {
    switch (kind) {
        case EG_ROOT_PRELOAD: return s->context == EG_CTX_PRELOAD;
        case EG_ROOT_PAGE:
            return s->context == EG_CTX_PAGE_SCRIPT ||
                   s->context == EG_CTX_PAGE_MODULE;
        case EG_ROOT_WORKER: return s->context == EG_CTX_WORKER;
        case EG_ROOT_CHILD: return s->context == EG_CTX_CHILD;
        default: return 0;
    }
}

static int call_matches_context(eg_call call, const eg_source *s) {
    if (s->context == EG_CTX_UNKNOWN) return 1;
    switch (call) {
        case EG_REQUIRE:
            return s->context == EG_CTX_COMMONJS;
        case EG_STATIC_IMPORT:
            return s->context == EG_CTX_MODULE ||
                   s->context == EG_CTX_PAGE_MODULE;
        case EG_DYNAMIC_IMPORT:
            return s->context == EG_CTX_COMMONJS ||
                   s->context == EG_CTX_MODULE ||
                   s->context == EG_CTX_PAGE_MODULE;
        case EG_PRELOAD:
            return s->context == EG_CTX_PRELOAD;
        case EG_PAGE:
            return s->context == EG_CTX_PAGE_SCRIPT ||
                   s->context == EG_CTX_PAGE_MODULE;
        case EG_WORKER:
            return s->context == EG_CTX_WORKER;
        case EG_CHILD:
            return s->context == EG_CTX_CHILD;
        default:
            return 0;
    }
}

size_t eg_find_context(const eg_graph *g, size_t member,
                       eg_context_kind context, const char *context_key) {
    size_t base;
    if (!g || member == ET_NONE || (unsigned)context == EG_CTX_UNKNOWN ||
        (unsigned)context > EG_CTX_CHILD ||
        (context_key && strlen(context_key) > 4096))
        return ET_NONE;
    base = eg_find_member(g, member);
    if (base == ET_NONE) return ET_NONE;
    for (size_t v = g->source[base].next_context; v != ET_NONE; v = g->source[v].next_context) {
        if (g->source[v].context == context &&
            keys_equal(g->source[v].context_key, context_key))
            return v;
    }
    return ET_NONE;
}

int eg_add_context(eg_graph *g, size_t member, eg_context_kind context,
                   const char *context_key, size_t *index) {
    size_t base, existing, i;
    char *key_copy = NULL, *why_copy = NULL;
    int rc;
    if (!g || member == ET_NONE || (unsigned)context == EG_CTX_UNKNOWN ||
        (unsigned)context > EG_CTX_CHILD ||
        (context_key && strlen(context_key) > 4096))
        return EG_INVALID;
    base = eg_find_member(g, member);
    if (base == ET_NONE || g->source[base].mode == EJ_PAGE_BYTES)
        return EG_INVALID;
    existing = eg_find_context(g, member, context, context_key);
    if (existing != ET_NONE) {
        if (index) *index = existing;
        return EG_ACCEPT;
    }
    context_key = norm_key(context_key);
    if (context_key) {
        key_copy = strdup(context_key);
        if (!key_copy) return EG_NOMEM;
    }
    if (g->source[base].why) {
        why_copy = strdup(g->source[base].why);
        if (!why_copy) { free(key_copy); return EG_NOMEM; }
    }
    rc = grow((void **)&g->source, &g->csource, g->nsource + 1,
              sizeof *g->source, EG_MAX_SOURCES);
    if (rc != EG_ACCEPT) { free(key_copy); free(why_copy); return rc; }
    i = g->nsource++;
    memset(&g->source[i], 0, sizeof g->source[i]);
    g->source[i].member = g->source[base].member;
    g->source[i].page_member = ET_NONE;
    g->source[i].context = context;
    g->source[i].context_key = key_copy;
    g->source[i].next_context = g->source[base].next_context;
    g->source[base].next_context = i;
    g->source[i].why = why_copy;
    g->source[i].mode = g->source[base].mode;
    g->source[i].size = g->source[base].size;
    memcpy(g->source[i].sha256, g->source[base].sha256, 32);
    g->source[i].state = g->source[base].state;
    g->source[i].first_edge = ET_NONE;
    g->source[base].edges_complete = 0;
    g->roots_complete = 0;
    g->graph_incomplete = 1;
    if (index) *index = i;
    return EG_ACCEPT;
}

int eg_add_root(eg_graph *g, size_t source, eg_root kind, int qualified) {
    if (!g || source >= g->nsource || (unsigned)kind > EG_ROOT_CHILD ||
        kind == EG_ROOT_MAIN || !qualified) return EG_INVALID;
    if ((g->source[source].context == EG_CTX_UNKNOWN &&
         g->source[source].next_context != ET_NONE) ||
        (g->source[source].context != EG_CTX_UNKNOWN &&
         !root_matches_context(kind, &g->source[source]))) {
        g->source[source].edges_complete = 0;
        g->graph_incomplete = 1;
        return EG_INVALID;
    }
    g->source[source].root = 1;
    g->source[source].has_other_root = 1;
    g->graph_incomplete = 1;
    return EG_ACCEPT;
}

int eg_qualify_main(eg_graph *g, size_t view, int qualified) {
    size_t base;
    if (!g || view >= g->nsource || !qualified || g->missing_main ||
        g->main_source == ET_NONE || g->main_source >= g->nsource)
        return EG_INVALID;
    base = g->main_source;
    if (g->source[base].context != EG_CTX_UNKNOWN ||
        g->source[view].member == ET_NONE ||
        g->source[view].member != g->source[base].member ||
        (g->source[view].context != EG_CTX_COMMONJS &&
         g->source[view].context != EG_CTX_MODULE)) {
        g->graph_incomplete = 1;
        return EG_INVALID;
    }
    if (!g->source[base].has_other_root) g->source[base].root = 0;
    g->source[view].root = 1;
    g->main_source = view;
    g->roots_complete = 0;
    g->graph_incomplete = 1;
    return EG_ACCEPT;
}

int eg_add_unknown_root(eg_graph *g, eg_root kind, size_t source,
                        size_t start, size_t end, const char *reason,
                        const char *place) {
    eg_origin *o;
    int rc;
    if (!g) return EG_INVALID;
    g->graph_incomplete = 1;
    if ((unsigned)kind <= EG_ROOT_MAIN || (unsigned)kind > EG_ROOT_CHILD ||
        !reason || strlen(reason) > 4096 || (place && strlen(place) > 4096) ||
        (source == ET_NONE ? (start != 0 || end != 0) :
         (source >= g->nsource || start >= end || end > g->source[source].size))) {
        g->root_loss = 1;
        return EG_INVALID;
    }
    rc = grow((void **)&g->unknown_root, &g->cunknown_root,
              g->nunknown_root + 1, sizeof *g->unknown_root, EG_MAX_ORIGINS);
    if (rc != EG_ACCEPT) { g->root_loss = 1; return rc; }
    o = &g->unknown_root[g->nunknown_root];
    memset(o, 0, sizeof *o);
    o->kind = EG_ORIGIN_ROOT; o->root_kind = kind;
    o->source = source; o->start = start; o->end = end;
    o->reason = strdup(reason);
    o->place = place ? strdup(place) : NULL;
    if (!o->reason || (place && !o->place)) {
        free(o->reason); free(o->place);
        memset(o, 0, sizeof *o);
        g->root_loss = 1;
        return EG_NOMEM;
    }
    g->nunknown_root++;
    return EG_ACCEPT;
}

void eg_roots_qualified(eg_graph *g) {
    if (g) g->roots_complete = 1;
}

int eg_cover_source(eg_graph *g, size_t source, const ej_loaded *bytes,
                     int semantic_coverage_qualified) {
    if (!g || source >= g->nsource) return EG_INVALID;
    if ((g->source[source].context == EG_CTX_UNKNOWN &&
         g->source[source].next_context != ET_NONE) ||
        !semantic_coverage_qualified || !matches(&g->source[source], bytes)) {
        g->source[source].edges_complete = 0;
        g->graph_incomplete = 1;
        return EG_INVALID;
    }
    g->source[source].edges_complete = 1;
    return EG_ACCEPT;
}

/* Deterministic ordering and deduplication before records are allocated. */
static int target_cmp(const void *a, const void *b) {
    const eg_target *x = a, *y = b;
    int d = strcmp(x->specifier, y->specifier);
    if (d) return d;
    if (x->binding != y->binding) return x->binding < y->binding ? -1 : 1;
    return x->target < y->target ? -1 : x->target > y->target;
}

static void free_targets(eg_target *t, size_t n) {
    for (size_t i = 0; i < n; i++) free(t[i].specifier);
    free(t);
}

/* File-local only. Both callers verify source identity and spans first. */
static int insert_fact(eg_graph *g, size_t source, const eg_fact *fact,
                       const size_t *target_sources, int use_target_sources,
                       int distinct) {
    eg_target *tmp = NULL;
    size_t n = 0, records, at;
    int rc, unknown = 0, external_unread = 0, resource_limited = 0, was_complete;
    was_complete = g->source[source].edges_complete;
    g->source[source].edges_complete = 0;
    g->graph_incomplete = 1;
    resource_limited = fact->n > EG_MAX_CANDIDATES ||
                       fact->n > EG_MAX_TARGETS - g->ntarget;
    /* An oversized enumerable input is represented as unknown, never truncated. */
    if (resource_limited || !fact->n) unknown = 1;
    else {
        if (!fact->candidate || (use_target_sources && !target_sources))
            return EG_INVALID;
        tmp = calloc(fact->n, sizeof *tmp);
        if (!tmp) return EG_NOMEM;
        for (size_t i = 0; i < fact->n; i++) {
            const eg_candidate *c = &fact->candidate[i];
            size_t target = ET_NONE;
            if (!c->specifier || strlen(c->specifier) > 4096 || c->binding > EG_BIND_UNKNOWN) {
                free_targets(tmp, n); return EG_INVALID;
            }
            if (c->binding == EG_BIND_MEMBER) {
                if (use_target_sources) {
                    size_t view = target_sources[i];
                    if (view < g->nsource && g->source[view].member != ET_NONE &&
                        g->source[view].member == c->member &&
                        call_matches_context(fact->call, &g->source[view]))
                        target = view;
                } else {
                    target = eg_find_member(g, c->member);
                }
                if (target == ET_NONE) unknown = 1;
            }
            tmp[n].specifier = strdup(c->specifier);
            if (!tmp[n].specifier) { free_targets(tmp, n); return EG_NOMEM; }
            tmp[n].binding = c->binding == EG_BIND_MEMBER && target == ET_NONE ?
                             EG_BIND_UNKNOWN : c->binding;
            tmp[n].target = target;
            n++;
            if (c->binding == EG_BIND_UNKNOWN) unknown = 1;
            if (c->binding == EG_BIND_EXTERNAL_UNREAD) {
                unknown = 1;
                external_unread = 1;
            }
        }
        qsort(tmp, n, sizeof *tmp, target_cmp);
        size_t keep = 0;
        for (size_t i = 0; i < n; i++) {
            if (keep && target_cmp(&tmp[keep - 1], &tmp[i]) == 0) free(tmp[i].specifier);
            else { if (keep != i) tmp[keep] = tmp[i]; keep++; }
        }
        n = keep;
    }
    /* A repeated identical place is harmless; differing evidence needs a new fact. */
    for (size_t e = distinct ? ET_NONE : g->source[source].first_edge; e != ET_NONE; e = g->edge[e].next) {
#ifdef EG_TEST_HOOK
        eg_dedup_checks++;
#endif
        eg_edge *old = &g->edge[e];
        if (old->start == fact->start && old->end == fact->end &&
            old->call == fact->call && old->subtype == fact->subtype &&
            old->total == n && old->unknown == (unsigned)unknown &&
            old->resource_limited == (unsigned)resource_limited &&
            old->external_unread == (unsigned)external_unread) {
            int same = 1;
            for (size_t i = 0; i < n; i++) {
                eg_target *a = &g->target[old->first_candidate + i];
                if (target_cmp(a, &tmp[i])) { same = 0; break; }
            }
            if (same) {
                free_targets(tmp, n);
                g->source[source].edges_complete = was_complete;
                return EG_ACCEPT;
            }
        }
    }
    records = n ? 1 + (n - 1) / EG_RECORD_CANDIDATES : 1;
    if (records > EG_MAX_RECORDS - g->nedge || n > EG_MAX_TARGETS - g->ntarget) {
        free_targets(tmp, n); return EG_INVALID;
    }
    rc = grow((void **)&g->edge, &g->cedge, g->nedge + records,
              sizeof *g->edge, EG_MAX_RECORDS);
    if (rc == EG_ACCEPT) rc = grow((void **)&g->target, &g->ctarget, g->ntarget + n,
                                   sizeof *g->target, EG_MAX_TARGETS);
    if (rc != EG_ACCEPT) { free_targets(tmp, n); return rc; }
    at = 0;
    for (size_t j = 0; j < records; j++) {
        size_t count = n - at > EG_RECORD_CANDIDATES ? EG_RECORD_CANDIDATES : n - at;
        eg_edge *e = &g->edge[g->nedge++];
        e->source = source; e->start = fact->start; e->end = fact->end;
        e->call = fact->call; e->subtype = fact->subtype;
        e->first_candidate = g->ntarget + at;
        e->n = count; e->total = j == 0 ? n : ET_NONE; e->unknown = unknown;
        e->resource_limited = resource_limited;
        e->external_unread = external_unread;
        e->next = g->source[source].first_edge;
        g->source[source].first_edge = g->nedge - 1;
        at += count;
    }
    if (n) memcpy(g->target + g->ntarget, tmp, n * sizeof *tmp);
    g->ntarget += n;
    free(tmp);
    g->source[source].edges_complete = 0;
    g->graph_incomplete = 1;
    return EG_ACCEPT;
}

static int add_fact_impl(eg_graph *g, size_t source, const ej_loaded *bytes,
                         const eg_fact *fact, const size_t *target_sources,
                         int use_target_sources, int qualified) {
    if (!g || source >= g->nsource) return EG_INVALID;
    if (!fact || !qualified || !matches(&g->source[source], bytes) ||
        fact->call > EG_CHILD || (unsigned)fact->subtype > EG_SUB_COMPUTED_REQUIRE ||
        fact->start >= fact->end || fact->end > bytes->n) {
        g->source[source].edges_complete = 0;
        g->graph_incomplete = 1;
        return EG_INVALID;
    }
    return insert_fact(g, source, fact, target_sources, use_target_sources, 0);
}

int eg_add_loader_sites(eg_graph *g, size_t view, const ej_loaded *bytes,
                        const eg_loader_site *sites, size_t count, size_t *accepted) {
    if (!accepted) return EG_INVALID;
    *accepted = 0;
    if (!g || view >= g->nsource) return EG_INVALID;
    eg_source *src = &g->source[view];
    src->edges_complete = 0;
    g->graph_incomplete = 1;
    if (count > EG_MAX_LOADER_SITES || (count && !sites) ||
        src->context == EG_CTX_UNKNOWN || (unsigned)src->context > EG_CTX_CHILD ||
        (src->mode != EJ_SCRIPT && src->mode != EJ_MODULE) || !matches(src, bytes))
        return EG_INVALID;
    /* On a fresh view, equal spans in sorted input form one contiguous run.
     * Decide for the whole batch before mutating the edge list. */
    int ordered = src->first_edge == ET_NONE;
    for (size_t i = 0; i < count; i++) {
        const eg_loader_site *s = &sites[i];
        if (i && (sites[i - 1].start > s->start ||
                  (sites[i - 1].start == s->start && sites[i - 1].end > s->end)))
            ordered = 0;
        if (s->start >= s->end || s->end > bytes->n ||
            (unsigned)s->call > EG_CHILD || (unsigned)s->subtype > EG_SUB_COMPUTED_REQUIRE)
            return EG_INVALID;
    }
    unsigned char seen[EG_CHILD + 1][EG_SUB_COMPUTED_REQUIRE + 1];
    for (size_t i = 0; i < count; i++) {
        const eg_loader_site *s = &sites[i];
        if (ordered) {
            if (!i || sites[i - 1].start != s->start || sites[i - 1].end != s->end)
                memset(seen, 0, sizeof seen);
            /* Equal spans give identical unknown candidates. At the target
             * cap insert_fact instead records a distinct resource refusal. */
            unsigned char bit = g->ntarget == EG_MAX_TARGETS ? 2 : 1;
            if (seen[s->call][s->subtype] & bit) {
                (*accepted)++;
                continue;
            }
            seen[s->call][s->subtype] |= bit;
        }
        size_t n = s->end - s->start;
        const uint8_t *raw = bytes->bytes + s->start;
        char text[4097];
        const char *spec;
        if (n >= sizeof text) spec = "<oversized-specifier>";
        else if (memchr(raw, 0, n)) spec = "<binary-specifier>";
        else {
            memcpy(text, raw, n);
            text[n] = 0;
            spec = text;
        }
        /* Loader syntax never supplies a resolved candidate or a target. */
        const eg_candidate candidate = {spec, ET_NONE, EG_BIND_UNKNOWN};
        const eg_fact fact = {s->start, s->end, s->call, &candidate, 1, s->subtype};
        const size_t target = ET_NONE;
        int rc = insert_fact(g, view, &fact, &target, 1, ordered);
        if (rc != EG_ACCEPT) return rc;
        (*accepted)++;
    }
    return EG_ACCEPT;
}

int eg_add_fact(eg_graph *g, size_t source, const ej_loaded *bytes,
                const eg_fact *fact, int qualified) {
    return add_fact_impl(g, source, bytes, fact, NULL, 0, qualified);
}

int eg_add_context_fact(eg_graph *g, size_t source, const ej_loaded *bytes,
                        const eg_fact *fact, const size_t *target_sources,
                        int qualified) {
    return add_fact_impl(g, source, bytes, fact, target_sources, 1, qualified);
}

static void clear_origins(eg_graph *g) {
    for (size_t i = 0; i < g->norigin; i++) {
        free(g->origin[i].reason);
        free(g->origin[i].place);
    }
    g->norigin = 0;
}

static int add_origin(eg_graph *g, eg_origin_kind kind, size_t source,
                      size_t start, size_t end, const char *reason, const char *place) {
    eg_origin *o;
    int rc = grow((void **)&g->origin, &g->corigin, g->norigin + 1,
                  sizeof *g->origin, EG_MAX_ORIGINS);
    if (rc != EG_ACCEPT) return rc;
    o = &g->origin[g->norigin];
    memset(o, 0, sizeof *o);
    o->kind = kind; o->source = source; o->start = start; o->end = end;
    o->reason = strdup(reason);
    o->place = place ? strdup(place) : NULL;
    if (!o->reason || (place && !o->place)) {
        free(o->reason); free(o->place);
        return EG_NOMEM;
    }
    g->norigin++;
#ifdef EG_TEST_HOOK
    eg_origin_adds++;
#endif
    return EG_ACCEPT;
}

static int origin_cmp(const void *a, const void *b) {
    const eg_origin *x = a, *y = b;
    int d;
    if (x->kind != y->kind) return x->kind < y->kind ? -1 : 1;
    if (x->kind == EG_ORIGIN_ROOT && x->root_kind != y->root_kind)
        return x->root_kind < y->root_kind ? -1 : 1;
    if (x->source != y->source) return x->source < y->source ? -1 : 1;
    if (x->start != y->start) return x->start < y->start ? -1 : 1;
    if (x->end != y->end) return x->end < y->end ? -1 : 1;
    d = strcmp(x->reason, y->reason);
    if (d) return d;
    return strcmp(x->place ? x->place : "", y->place ? y->place : "");
}

static void dedup_origins(eg_graph *g) {
    size_t keep = 0;
    qsort(g->origin, g->norigin, sizeof *g->origin, origin_cmp);
    for (size_t i = 0; i < g->norigin; i++) {
        if (keep && !origin_cmp(&g->origin[keep - 1], &g->origin[i])) {
            free(g->origin[i].reason);
            free(g->origin[i].place);
        } else {
            if (keep != i) g->origin[keep] = g->origin[i];
            keep++;
        }
    }
    g->norigin = keep;
}

int eg_evaluate(eg_graph *g) {
    size_t *queue, read = 0, write = 0;
    int spread = 0, incomplete, rc;
    if (!g) return EG_INVALID;
    queue = g->nsource ? EG_EVAL_ALLOC(g->nsource * sizeof *queue) : NULL;
    if (g->nsource && !queue) {
        for (size_t i = 0; i < g->nsource; i++) g->source[i].may_reach = 1;
        g->outside = g->graph_incomplete = 1;
        return EG_NOMEM;
    }
    clear_origins(g);
    g->outside = 0;
    g->graph_incomplete = 1;
    incomplete = !g->roots_complete || g->missing_main ||
                 g->root_loss || g->nunknown_root != 0;
    if (g->missing_main) {
        rc = add_origin(g, EG_ORIGIN_MAIN, ET_NONE, 0, 0,
                        "The main source is missing or unresolved.", g->main_place);
        if (rc != EG_ACCEPT) goto fail;
    }
    for (size_t i = 0; i < g->nunknown_root; i++) {
        eg_origin *root = &g->unknown_root[i];
        rc = add_origin(g, EG_ORIGIN_ROOT, root->source, root->start,
                        root->end, root->reason, root->place);
        if (rc != EG_ACCEPT) goto fail;
        g->origin[g->norigin - 1].root_kind = root->root_kind;
    }
    for (size_t i = 0; i < g->nsource; i++) {
        g->source[i].may_reach = g->source[i].root;
        if (g->source[i].root) queue[write++] = i;
    }
    if (g->missing_main || g->root_loss || g->nunknown_root) spread = 1;
    while (read < write || spread) {
        /* Each source enters the queue once. After the first spread, all
         * are queued, but each still needs its own origin and edge checks. */
        if (spread && write < g->nsource) {
#ifdef EG_TEST_HOOK
            eg_spread_scans++;
#endif
            for (size_t i = 0; i < g->nsource; i++) {
                if (!g->source[i].may_reach) {
                    g->source[i].may_reach = 1;
                    queue[write++] = i;
                }
            }
        }
        spread = 0;
        if (read == write) break;
        size_t i = queue[read++];
        eg_source *s = &g->source[i];
        if (s->state != EJ_READY || !s->edges_complete) {
            const char *why = s->state != EJ_READY ?
                (s->why ? s->why : "Source bytes are unreadable.") :
                "Semantic loader coverage is not qualified.";
            rc = add_origin(g, EG_ORIGIN_SOURCE, i, 0, 0, why, NULL);
            if (rc != EG_ACCEPT) goto fail;
            incomplete = 1; spread = 1;
        }
        for (size_t j = s->first_edge; j != ET_NONE; j = g->edge[j].next) {
            eg_edge *e = &g->edge[j];
            if (e->unknown && e->total != ET_NONE) {
                const char *why = e->resource_limited ?
                    "Candidate enumeration exceeded the resource limit." :
                    e->external_unread ? "External JavaScript is unreadable." :
                    "Loader target is unresolved.";
                rc = add_origin(g, EG_ORIGIN_EDGE, i, e->start, e->end, why, NULL);
                if (rc != EG_ACCEPT) goto fail;
                incomplete = 1; spread = 1;
            }
            for (size_t k = 0; k < e->n; k++) {
                eg_target *t = &g->target[e->first_candidate + k];
                if (t->binding == EG_BIND_MEMBER && !g->source[t->target].may_reach) {
                    g->source[t->target].may_reach = 1;
                    queue[write++] = t->target;
                }
            }
        }
    }
    dedup_origins(g);
    g->outside = g->norigin != 0 || g->root_loss;
    g->graph_incomplete = incomplete || g->outside;
    free(queue);
    return EG_ACCEPT;
fail:
    for (size_t i = 0; i < g->nsource; i++) g->source[i].may_reach = 1;
    g->outside = 1;
    g->graph_incomplete = 1;
    free(queue);
    return rc;
}
