#include "electron/main_graph.h"
#include "electron/graph_report_ea.h"
#include "electron/js_adapter.h"
#include <string.h>

/* The adapter checks the kind/binding vocabulary and the snapshot digest.
 * Keep only the four protocol fields and verify source order before exposing
 * the original lexical distinctions. No target is resolved by this pass. */
static int ordered(json_t *sites, const ej_loaded *input, size_t *distinct) {
    json_t *item;
    size_t i;
    json_int_t start = -1, end = -1;
    const char *kind = "";
    json_array_foreach(sites, i, item) {
        json_t *a = json_object_get(item, "start"), *b = json_object_get(item, "end");
        const char *name = json_string_value(json_object_get(item, "kind"));
        json_int_t x = json_integer_value(a), y = json_integer_value(b);
        if (json_object_size(item) != 4 || !name || !json_is_integer(a) || !json_is_integer(b) ||
            !json_is_string(json_object_get(item, "binding")) ||
            x < 0 || y <= x || (uint64_t)y > input->n ||
            (input->bytes[x] & 0xc0) == 0x80 ||
            ((size_t)y < input->n && (input->bytes[y] & 0xc0) == 0x80) ||
            x < start || (x == start && (y < end || (y == end && strcmp(name, kind) < 0))))
            return 0;
        /* Repeated observations with the same span and loader kind
         * share one unknown graph edge. Preserve every lexical row. */
        if (x != start || y != end || strcmp(name, kind)) (*distinct)++;
        start = x;
        end = y;
        kind = name;
    }
    return 1;
}

json_t *emg_unknown(const char *status) {
    return json_pack("{s:s,s:b,s:[]}", "status", status, "coverage_closed", 0, "sites");
}

json_t *emg_ingest(ea_report *report, const ej_source *src, const ej_loaded *input,
                   const char *wire, size_t len, int code, size_t remaining) {
    const ep_payload *payload = &report->payload;
    if (payload->unsure || payload->code == ET_NONE || payload->main_state != EP_OK ||
        payload->main == ET_NONE || payload->main != src->member || !(src->origin & EJ_ORIGIN_MAIN) ||
        src->state != EJ_READY || src->mode != (payload->module ? EJ_MODULE : EJ_SCRIPT) ||
        input->mode != src->mode || !input->bytes)
        return emg_unknown("unqualified");
    if (input->n > EJA_MAX_JS_BYTES || len > (16u << 20)) return emg_unknown("resource");
    if (!wire || !len || wire[len - 1] != '\n' || memchr(wire, '\n', len - 1))
        return emg_unknown("gate-error");
    json_t *frame = json_loadb(wire, len - 1, JSON_REJECT_DUPLICATES, NULL);
    json_t *sites = json_object_get(frame, "sites");
    const char *status = json_string_value(json_object_get(frame, "status"));
    json_t *out = NULL;
    eg_graph graph = {.source = NULL};
    const char *why = "gate-error";
    int rc = EG_INVALID;
    if (json_object_size(frame) != 2 || !status || !json_is_array(sites)) goto done;
    if (code != 0) {
        if (!json_array_size(sites) &&
            ((code == 1 && (!strcmp(status, "invalid") || !strcmp(status, "unread"))) ||
             (code == 2 && !strcmp(status, "resource"))))
            out = emg_unknown(status);
        else goto done;
        why = NULL;
        goto done;
    }
    if (strcmp(status, "complete")) goto done;
    if (json_array_size(sites) > remaining) {
        why = "budget";
        goto done;
    }
    size_t distinct = 0;
    if (!ordered(sites, input, &distinct)) goto done;
    size_t view;
    eg_context_kind ctx = payload->module ? EG_CTX_MODULE : EG_CTX_COMMONJS;
    why = "unqualified";
    rc = eg_init(&graph, &report->javascript_sources, payload);
    if (rc != EG_ACCEPT) goto done;
    rc = eg_add_context(&graph, src->member, ctx, NULL, &view);
    if (rc != EG_ACCEPT || eg_qualify_main(&graph, view, 1) != EG_ACCEPT) goto done;
    eja_result result;
    rc = eja_ingest_json(&graph, view, input, wire, len, &result);
    if (rc != EG_ACCEPT) goto done;
    why = result.status == EJA_STATUS_RESOURCE ? "resource" : "gate-error";
    if (result.status != EJA_STATUS_COMPLETE || result.sites_added != json_array_size(sites) ||
        graph.nedge != distinct) goto done;
    for (size_t i = 0; i < graph.nedge; i++)
        if (!graph.edge[i].unknown || graph.edge[i].source != view) goto done;
    rc = eg_evaluate(&graph);
    if (rc != EG_ACCEPT) goto done;
    rc = epr_project_to_ea_report(&graph, NULL, report);
    if (rc != EG_ACCEPT) goto done;
    why = NULL;
    out = json_pack("{s:s,s:b,s:s,s:I,s:I,s:O}",
                    "status", "observed", "coverage_closed", 0,
                    "context", payload->module ? "module" : "commonjs",
                    "unresolved_edges", (json_int_t)graph.nedge,
                    "unknown_origins", (json_int_t)graph.norigin, "sites", sites);
done:
    eg_free(&graph);
    json_decref(frame);
    if (rc == EG_NOMEM) return NULL;
    return why ? emg_unknown(why) : out;
}

