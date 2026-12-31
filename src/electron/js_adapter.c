/* js_adapter.c -- conservative Oxc 0.163.0 JSON/IPC adapter into eg_graph. */
#include "electron/js_adapter.h"

#include <CommonCrypto/CommonDigest.h>
#include <jansson.h>
#include <stdlib.h>
#include <string.h>

enum { EJA_MAX_JSON = 16u * 1024u * 1024u, EJA_MAX_SITES = 65536u, EJA_MAX_SPEC = 4096u };

static int mark_incomplete(eg_graph *g, size_t source_view, eja_result *out,
                           eja_status st) {
    out->status = st;
    out->resource_limited = (st == EJA_STATUS_RESOURCE);
    out->coverage_closed = 0;
    g->source[source_view].edges_complete = 0;
    g->graph_incomplete = 1;
    return EG_ACCEPT;
}

static int parse_status(const char *s, eja_status *out) {
    if (!strcmp(s, "complete")) { *out = EJA_STATUS_COMPLETE; return 0; }
    if (!strcmp(s, "invalid"))  { *out = EJA_STATUS_INVALID;  return 0; }
    if (!strcmp(s, "unread"))   { *out = EJA_STATUS_UNREAD;   return 0; }
    if (!strcmp(s, "resource")) { *out = EJA_STATUS_RESOURCE; return 0; }
    return -1;
}

static int valid_kind_binding(const char *kind, const char *bind) {
    if (!strcmp(kind, "require") || !strcmp(kind, "require_resolve"))
        return !strcmp(bind, "bound") || !strcmp(bind, "shadowed") ||
               !strcmp(bind, "unresolved");
    if (!strcmp(kind, "import") || !strcmp(kind, "export_from"))
        return !strcmp(bind, "bound") || !strcmp(bind, "unresolved");
    if (!strcmp(kind, "dynamic_import") ||
        !strcmp(kind, "require_resolve_opts") ||
        !strcmp(kind, "create_require") ||
        !strcmp(kind, "worker") ||
        !strcmp(kind, "import_scripts") ||
        !strcmp(kind, "service_worker") ||
        !strcmp(kind, "eval") ||
        !strcmp(kind, "function_ctor") ||
        !strcmp(kind, "with_stmt") ||
        !strcmp(kind, "computed_require"))
        return !strcmp(bind, "unresolved");
    return 0;
}

static eg_call call_for_kind(const char *kind) {
    if (!strcmp(kind, "import") || !strcmp(kind, "export_from"))
        return EG_STATIC_IMPORT;
    if (!strcmp(kind, "dynamic_import") || !strcmp(kind, "eval") ||
        !strcmp(kind, "function_ctor") || !strcmp(kind, "with_stmt"))
        return EG_DYNAMIC_IMPORT;
    if (!strcmp(kind, "worker") || !strcmp(kind, "service_worker") ||
        !strcmp(kind, "import_scripts"))
        return EG_WORKER;
    return EG_REQUIRE;
}

static eg_loader_subtype subtype_for_kind(const char *kind) {
    if (!strcmp(kind, "require")) return EG_SUB_REQUIRE;
    if (!strcmp(kind, "require_resolve")) return EG_SUB_REQUIRE_RESOLVE;
    if (!strcmp(kind, "require_resolve_opts")) return EG_SUB_REQUIRE_RESOLVE_OPTS;
    if (!strcmp(kind, "create_require")) return EG_SUB_CREATE_REQUIRE;
    if (!strcmp(kind, "import")) return EG_SUB_IMPORT;
    if (!strcmp(kind, "export_from")) return EG_SUB_EXPORT_FROM;
    if (!strcmp(kind, "dynamic_import")) return EG_SUB_DYNAMIC_IMPORT;
    if (!strcmp(kind, "worker")) return EG_SUB_WORKER;
    if (!strcmp(kind, "import_scripts")) return EG_SUB_IMPORT_SCRIPTS;
    if (!strcmp(kind, "service_worker")) return EG_SUB_SERVICE_WORKER;
    if (!strcmp(kind, "eval")) return EG_SUB_EVAL;
    if (!strcmp(kind, "function_ctor")) return EG_SUB_FUNCTION_CTOR;
    if (!strcmp(kind, "with_stmt")) return EG_SUB_WITH_STMT;
    if (!strcmp(kind, "computed_require")) return EG_SUB_COMPUTED_REQUIRE;
    return EG_SUB_NONE;
}

int eja_ingest_json(eg_graph *g, size_t source_view, const ej_loaded *bytes,
                    const char *json, size_t json_len, eja_result *out) {
    json_error_t err;
    json_t *root, *jstatus, *jsites;
    eja_status status;
    size_t n;
    if (!g || source_view >= g->nsource || !bytes || !bytes->bytes ||
        !json || !out || json_len > EJA_MAX_JSON)
        return EG_INVALID;
    /* Decision 1: require an explicit execution-context view over a JS source. */
    if (g->source[source_view].context == EG_CTX_UNKNOWN ||
        (bytes->mode != EJ_SCRIPT && bytes->mode != EJ_MODULE))
        return EG_INVALID;
    if (g->source[source_view].state != EJ_READY ||
        g->source[source_view].mode != bytes->mode ||
        bytes->n > ((size_t)64 << 20))
        return EG_INVALID;
    {
        unsigned char digest[32];
        CC_SHA256(bytes->bytes, (CC_LONG)bytes->n, digest);
        if (bytes->n != g->source[source_view].size ||
            memcmp(digest, g->source[source_view].sha256, 32) != 0)
            return EG_INVALID;
    }
    memset(out, 0, sizeof *out);
    g->source[source_view].edges_complete = 0;
    g->graph_incomplete = 1;

    if (bytes->n > EJA_MAX_JS_BYTES) {
        return mark_incomplete(g, source_view, out, EJA_STATUS_RESOURCE);
    }

    root = json_loadb(json, json_len, JSON_REJECT_DUPLICATES, &err);
    if (!root || !json_is_object(root)) {
        if (root) json_decref(root);
        return mark_incomplete(g, source_view, out, EJA_STATUS_MALFORMED);
    }
    jstatus = json_object_get(root, "status");
    jsites = json_object_get(root, "sites");
    if (!json_is_string(jstatus) || !json_is_array(jsites) ||
        parse_status(json_string_value(jstatus), &status) != 0) {
        json_decref(root);
        return mark_incomplete(g, source_view, out, EJA_STATUS_MALFORMED);
    }
    if (status != EJA_STATUS_COMPLETE) {
        json_decref(root);
        return mark_incomplete(g, source_view, out, status);
    }

    n = json_array_size(jsites);
    if (n > EJA_MAX_SITES) {
        json_decref(root);
        return mark_incomplete(g, source_view, out, EJA_STATUS_RESOURCE);
    }

    /* Validate all sites before inserting any fact so partial malformed JSON never commits. */
    for (size_t i = 0; i < n; i++) {
        json_t *item = json_array_get(jsites, i);
        json_t *jkind, *jbind, *jstart, *jend;
        const char *kind, *bind;
        json_int_t a, b;
        if (!json_is_object(item)) {
            json_decref(root);
            return mark_incomplete(g, source_view, out, EJA_STATUS_MALFORMED);
        }
        jkind = json_object_get(item, "kind");
        jbind = json_object_get(item, "binding");
        jstart = json_object_get(item, "start");
        jend = json_object_get(item, "end");
        if (!json_is_string(jkind) || !json_is_string(jbind) ||
            !json_is_integer(jstart) || !json_is_integer(jend)) {
            json_decref(root);
            return mark_incomplete(g, source_view, out, EJA_STATUS_MALFORMED);
        }
        kind = json_string_value(jkind);
        bind = json_string_value(jbind);
        if (!valid_kind_binding(kind, bind)) {
            json_decref(root);
            return mark_incomplete(g, source_view, out, EJA_STATUS_MALFORMED);
        }
        a = json_integer_value(jstart);
        b = json_integer_value(jend);
        if (a < 0 || b <= a || (uint64_t)b > bytes->n) {
            json_decref(root);
            return mark_incomplete(g, source_view, out, EJA_STATUS_MALFORMED);
        }
    }

    for (size_t i = 0; i < n; i++) {
        json_t *item = json_array_get(jsites, i);
        const char *kind = json_string_value(json_object_get(item, "kind"));
        const char *bind = json_string_value(json_object_get(item, "binding"));
        size_t a = (size_t)json_integer_value(json_object_get(item, "start"));
        size_t b = (size_t)json_integer_value(json_object_get(item, "end"));
        size_t slen = b - a;
        char *spec;
        eg_candidate cand;
        eg_fact fact;
        int rc;

        if (slen > EJA_MAX_SPEC) {
            /* Oversized literal stays conservative/unresolved without truncating. */
            spec = strdup("<oversized-specifier>");
        } else if (memchr(bytes->bytes + a, '\0', slen) != NULL) {
            /* Avoid silent strdup truncation on embedded NUL bytes. */
            spec = strdup("<binary-specifier>");
        } else {
            spec = malloc(slen + 1);
            if (spec) {
                memcpy(spec, bytes->bytes + a, slen);
                spec[slen] = '\0';
            }
        }
        if (!spec) {
            json_decref(root);
            return EG_NOMEM;
        }
        size_t target_view = ET_NONE;
        /* Decision 2: bound, shadowed, and unresolved calls all remain
         * EG_BIND_UNKNOWN until value flow and a resolver-plus-load rule exist. */
        cand.specifier = spec;
        cand.member = ET_NONE;
        cand.binding = EG_BIND_UNKNOWN;
        fact.start = a;
        fact.end = b;
        fact.call = call_for_kind(kind);
        fact.subtype = subtype_for_kind(kind);
        fact.candidate = &cand;
        fact.n = 1;
        rc = eg_add_context_fact(g, source_view, bytes, &fact, &target_view, 1);
        free(spec);
        if (rc != EG_ACCEPT) {
            json_decref(root);
            return rc == EG_NOMEM ? EG_NOMEM :
                   mark_incomplete(g, source_view, out, EJA_STATUS_RESOURCE);
        }
        out->sites_added++;
        if ((!strcmp(kind, "require") || !strcmp(kind, "require_resolve")) &&
            !strcmp(bind, "shadowed"))
            out->shadowed_kept_unknown++;
        if (!strcmp(kind, "require_resolve")) out->require_resolve_sites++;
        else if (!strcmp(kind, "require_resolve_opts")) out->require_resolve_opts_sites++;
        else if (!strcmp(kind, "create_require")) out->create_require_sites++;
        else if (!strcmp(kind, "worker")) out->worker_sites++;
        else if (!strcmp(kind, "import_scripts")) out->import_scripts_sites++;
        else if (!strcmp(kind, "service_worker")) out->service_worker_sites++;
        else if (!strcmp(kind, "eval")) out->eval_sites++;
        else if (!strcmp(kind, "function_ctor")) out->function_ctor_sites++;
        else if (!strcmp(kind, "with_stmt")) out->with_stmt_sites++;
        else if (!strcmp(kind, "computed_require")) out->computed_require_sites++;
    }

    json_decref(root);
    out->status = EJA_STATUS_COMPLETE;
    out->coverage_closed = 0;
    /* Scratch Oxc output never closes edges_complete until full site coverage is proved. */
    g->source[source_view].edges_complete = 0;
    g->graph_incomplete = 1;
    return EG_ACCEPT;
}
