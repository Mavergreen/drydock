/* drydock-electron-graph.c -- opt-in Piece 3 CLI runner.
 * Runs the existing Drydock tree/payload/inventory readers plus vendored
 * drydock-lexbor-gate and drydock-oxc-gate binaries through epl_run(), and emits
 * either canonical Piece 3 JSON (epr_emit_json) or a fail-closed RFC 8785 JCS
 * ea_report projection (epr_project_to_ea_report + ea_json).
 * Leaves ea_analyze() and drydock-electron completely untouched (C = 0). */
#include "electron/content_digests.h"
#include "electron/graph_report.h"
#include "electron/graph_report_ea.h"

#include <errno.h>
#include <fcntl.h>
#include <jansson.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/wait.h>
#include <unistd.h>
#ifdef __APPLE__
#include <malloc/malloc.h>
#endif

#define GATE_OUT_MAX       ((size_t)16 << 20)
#define READ_LIMIT         ((size_t)64 << 20)
#define MAX_PAGES          4096u
#define CLI_MAX_CANDIDATES 4096u
#define CLI_PROP_MAX_FILES 512u
#define CLI_PROP_MAX_HOPS  16u
#define CLI_PROP_MAX_SPEC  4096u
#define CLI_PROP_MAX_SEGS  256u
#define CLI_FRONTIER_MAX_UNIQUE 64u

#define PROP_BIT_CJS       1u
#define PROP_BIT_MOD       2u

typedef struct {
    size_t count;
    int truncated;
    char *items[CLI_FRONTIER_MAX_UNIQUE];
    size_t nitems;
} frontier_bucket;

typedef struct {
    frontier_bucket node_prefixed;
    frontier_bucket electron_builtin;
    frontier_bucket bare_package;
    frontier_bucket local_unresolved;
    frontier_bucket dynamic_import;
    frontier_bucket esm_static_unfollowed;
    frontier_bucket shadowed_or_unresolved_binding;
    frontier_bucket refused_hazard_or_symlink;
} prop_frontier;

typedef struct {
    size_t member;
    eg_context_kind ctx;
    char *json;
    size_t len;
} prop_cache_entry;

typedef struct {
    size_t tree_n;
    uint8_t *ctx_mask;
    uint8_t *visited;
    size_t entry_member;
    eg_context_kind entry_ctx;
    prop_cache_entry *cache;
    size_t ncache;
    size_t ccache;
    size_t files_discovered;
    size_t edges_followed;
    size_t conflicts;
    size_t hazard_skipped;
    size_t skipped_unresolvable;
    int limit_hit;
    prop_frontier frontier;
} prop_state;

typedef struct {
    const char *path;
    size_t inv_idx;
} inv_path_entry;

typedef struct {
    size_t member;
    size_t inv_idx;
    eg_context_kind ctx;
    size_t hop;
} prop_queue_entry;

typedef struct {
    const char *lexbor_gate;
    const char *oxc_gate;
    epg_candidate *cands;
    const prop_state *prop;
} cli_ctx;

typedef struct {
    size_t main_member;
    ep_main main_state;
    int main_module;
    const prop_state *prop;
} ctx_info;

static int has_html_ext(const char *path) {
    const char *dot;
    if (!path) return 0;
    dot = strrchr(path, '.');
    if (!dot) return 0;
    return strcasecmp(dot, ".html") == 0 || strcasecmp(dot, ".htm") == 0;
}

static int run_gate(const char *gate, const char *mode_arg,
                    const uint8_t *bytes, size_t nbytes,
                    char **out_json, size_t *out_len) {
    const char *tmpdir = getenv("TMPDIR");
    char tmpl[1024];
    int fd = -1, pfd[2] = { -1, -1 }, devnull = -1;
    int tmpl_created = 0;
    pid_t pid = -1;
    char *buf = NULL;
    size_t len = 0, cap = 4096;
    int status = 0, rc = -1;

    *out_json = NULL;
    *out_len = 0;
    if (!gate || !gate[0] || !bytes) return -1;
    if (!tmpdir || !tmpdir[0]) tmpdir = "/tmp";
    {
        int n = snprintf(tmpl, sizeof tmpl, "%s/dd-eg-in-XXXXXX", tmpdir);
        if (n <= 0 || (size_t)n >= sizeof tmpl) return -1;
    }

    fd = mkstemp(tmpl);
    if (fd < 0) return -1;
    tmpl_created = 1;
    {
        size_t off = 0;
        while (off < nbytes) {
            ssize_t w = write(fd, bytes + off, nbytes - off);
            if (w < 0) {
                if (errno == EINTR) continue;
                goto done;
            }
            off += (size_t)w;
        }
    }
    close(fd);
    fd = -1;

    if (pipe(pfd) != 0) goto done;
    pid = fork();
    if (pid < 0) goto done;
    if (pid == 0) {
        char *argv[4];
        close(pfd[0]);
        if (pfd[1] != STDOUT_FILENO) {
            if (dup2(pfd[1], STDOUT_FILENO) < 0) _exit(127);
            close(pfd[1]);
        }
        devnull = open("/dev/null", O_RDWR);
        if (devnull >= 0) {
            (void)dup2(devnull, STDIN_FILENO);
            (void)dup2(devnull, STDERR_FILENO);
            if (devnull != STDIN_FILENO && devnull != STDERR_FILENO)
                close(devnull);
        }
        argv[0] = (char *)gate;
        argv[1] = tmpl;
        argv[2] = (char *)mode_arg;
        argv[3] = NULL;
        execv(gate, argv);
        _exit(127);
    }
    close(pfd[1]);
    pfd[1] = -1;

    buf = malloc(cap);
    if (!buf) goto done;
    for (;;) {
        size_t avail;
        ssize_t r;
        if (len == GATE_OUT_MAX) {
            char extra;
            r = read(pfd[0], &extra, 1);
            if (r < 0) {
                if (errno == EINTR) continue;
                goto done;
            }
            if (r == 0) break;
            goto done; /* exceeded GATE_OUT_MAX */
        }
        if (len + 1 >= cap) {
            size_t ncap = cap * 2;
            char *nbuf;
            if (ncap > GATE_OUT_MAX + 1) ncap = GATE_OUT_MAX + 1;
            nbuf = realloc(buf, ncap);
            if (!nbuf) goto done;
            buf = nbuf;
            cap = ncap;
        }
        avail = cap - len - 1;
        if (avail > GATE_OUT_MAX - len) avail = GATE_OUT_MAX - len;
        r = read(pfd[0], buf + len, avail);
        if (r < 0) {
            if (errno == EINTR) continue;
            goto done;
        }
        if (r == 0) break;
        len += (size_t)r;
    }
    buf[len] = '\0';
    close(pfd[0]);
    pfd[0] = -1;

    while (waitpid(pid, &status, 0) < 0) {
        if (errno != EINTR) goto done;
    }
    pid = -1;

    if (!WIFEXITED(status)) goto done;
    {
        int ex = WEXITSTATUS(status);
        if (ex != 0 && ex != 1 && ex != 2) goto done;
    }
    if (len == 0) goto done;

    *out_json = buf;
    *out_len = len;
    buf = NULL;
    rc = 0;

done:
    if (fd >= 0) close(fd);
    if (pfd[0] >= 0) close(pfd[0]);
    if (pfd[1] >= 0) close(pfd[1]);
    if (pid > 0) {
        if (rc != 0) (void)kill(pid, SIGKILL);
        while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {}
    }
    if (tmpl_created) (void)unlink(tmpl);
    free(buf);
    return rc;
}

static int flag_bit(json_t *flags, const char *name, unsigned bit, unsigned *out) {
    json_t *v;
    json_int_t iv;
    if (!flags || !json_is_object(flags)) return -1;
    v = json_object_get(flags, name);
    if (!v || !json_is_integer(v)) return -1;
    iv = json_integer_value(v);
    if (iv != 0 && iv != 1) return -1;
    if (iv == 1) *out |= bit;
    return 0;
}

static int parse_size_field(json_t *obj, const char *name, size_t *out) {
    json_t *v = json_object_get(obj, name);
    json_int_t iv;
    if (!v || !json_is_integer(v)) return -1;
    iv = json_integer_value(v);
    if (iv < 0 || (uint64_t)iv > (uint64_t)SIZE_MAX) return -1;
    *out = (size_t)iv;
    return 0;
}

static epg_script_type parse_script_type(json_t *it) {
    json_t *tv = it ? json_object_get(it, "script_type") : NULL;
    const char *ts;
    if (!tv || !json_is_string(tv)) return EPG_SCRIPT_UNKNOWN;
    ts = json_string_value(tv);
    if (strcmp(ts, "classic") == 0) return EPG_SCRIPT_CLASSIC;
    if (strcmp(ts, "module") == 0) return EPG_SCRIPT_MODULE;
    return EPG_SCRIPT_UNKNOWN;
}

static int cli_page_cb(void *ctx, const ej_loaded *page_bytes,
                       const char *page_url, epg_extraction *ex) {
    cli_ctx *c = ctx;
    char *raw = NULL;
    size_t raw_len = 0, i, n = 0;
    json_t *root = NULL, *flags, *cands, *v;
    json_error_t err;
    epg_candidate *arr = NULL;
    int rc = -1;

    (void)page_url;
    memset(ex, 0, sizeof *ex);
    free(c->cands);
    c->cands = NULL;

    if (run_gate(c->lexbor_gate, NULL, page_bytes->bytes, page_bytes->n,
                 &raw, &raw_len) != 0)
        return -1;
    root = json_loadb(raw, raw_len, JSON_REJECT_DUPLICATES, &err);
    if (!root || !json_is_object(root)) goto done;

    /* Fail closed if coverage is ever not explicitly false. */
    v = json_object_get(root, "coverage");
    if (!v || !json_is_false(v)) goto done;

    v = json_object_get(root, "bom");
    if (v && json_is_integer(v)) {
        json_int_t bv = json_integer_value(v);
        if (bv == 0) ex->bom = EPG_BOM_NONE;
        else if (bv == 8) ex->bom = EPG_BOM_UTF8;
        else if (bv == 16) ex->bom = EPG_BOM_UTF16;
        else ex->bom = EPG_BOM_OTHER;
    } else {
        ex->bom = EPG_BOM_OTHER;
    }

    v = json_object_get(root, "bytes");
    if (!v || !json_is_integer(v) || json_integer_value(v) < 0 ||
        (uint64_t)json_integer_value(v) != (uint64_t)page_bytes->n)
        goto done;

    /* Key strictly on charset_safe (NOT prescan_valid_utf8 alone). */
    v = json_object_get(root, "charset_safe");
    ex->charset_safe = (v && json_is_integer(v) && json_integer_value(v) == 1) ? 1 : 0;

    flags = json_object_get(root, "flags");
    if (flag_bit(flags, "noscript", EPG_FLAG_NOSCRIPT, &ex->flags) != 0 ||
        flag_bit(flags, "iframe_srcdoc", EPG_FLAG_IFRAME_SRCDOC, &ex->flags) != 0 ||
        flag_bit(flags, "base", EPG_FLAG_BASE, &ex->flags) != 0 ||
        flag_bit(flags, "meta_refresh", EPG_FLAG_META_REFRESH, &ex->flags) != 0 ||
        flag_bit(flags, "event_attr", EPG_FLAG_EVENT_ATTR, &ex->flags) != 0 ||
        flag_bit(flags, "js_url", EPG_FLAG_JS_URL, &ex->flags) != 0 ||
        flag_bit(flags, "object_embed", EPG_FLAG_OBJECT_EMBED, &ex->flags) != 0 ||
        flag_bit(flags, "template", EPG_FLAG_TEMPLATE, &ex->flags) != 0 ||
        flag_bit(flags, "webview", EPG_FLAG_WEBVIEW, &ex->flags) != 0 ||
        flag_bit(flags, "malformed_script_end", EPG_FLAG_MALFORMED_SCRIPT_END, &ex->flags) != 0 ||
        flag_bit(flags, "unclosed_script", EPG_FLAG_UNCLOSED_SCRIPT, &ex->flags) != 0 ||
        flag_bit(flags, "foreign_content", EPG_FLAG_FOREIGN_CONTENT, &ex->flags) != 0 ||
        flag_bit(flags, "meta_content_type", EPG_FLAG_META_CONTENT_TYPE, &ex->flags) != 0 ||
        flag_bit(flags, "duplicate_src", EPG_FLAG_DUPLICATE_SRC, &ex->flags) != 0)
        goto done;

    v = flags ? json_object_get(flags, "ok") : NULL;
    ex->ok = (v && json_is_integer(v) && json_integer_value(v) == 1) ? 1 : 0;

    cands = json_object_get(root, "candidates");
    if (!cands || !json_is_array(cands)) goto done;
    n = json_array_size(cands);
    if (n > CLI_MAX_CANDIDATES) {
        ex->truncated = 1;
        rc = 0;
        goto done;
    }
    if (n > 0) {
        arr = calloc(n, sizeof *arr);
        if (!arr) goto done;
        for (i = 0; i < n; i++) {
            json_t *it = json_array_get(cands, i);
            json_t *kind = it ? json_object_get(it, "kind") : NULL;
            const char *ks = (kind && json_is_string(kind)) ? json_string_value(kind) : NULL;
            if (!ks) goto done;
            if (strcmp(ks, "external") == 0) {
                arr[i].kind = EPG_CAND_EXTERNAL;
                arr[i].script_type = parse_script_type(it);
                if (parse_size_field(it, "tag_start", &arr[i].tag_start) != 0 ||
                    parse_size_field(it, "tag_end", &arr[i].tag_end) != 0 ||
                    parse_size_field(it, "name_start", &arr[i].name_start) != 0 ||
                    parse_size_field(it, "name_end", &arr[i].name_end) != 0 ||
                    parse_size_field(it, "value_start", &arr[i].value_start) != 0 ||
                    parse_size_field(it, "value_end", &arr[i].value_end) != 0)
                    goto done;
            } else if (strcmp(ks, "inline") == 0) {
                arr[i].kind = EPG_CAND_INLINE;
                arr[i].script_type = parse_script_type(it);
                if (parse_size_field(it, "tag_start", &arr[i].tag_start) != 0 ||
                    parse_size_field(it, "body_start", &arr[i].body_start) != 0 ||
                    parse_size_field(it, "body_end", &arr[i].body_end) != 0)
                    goto done;
            } else {
                goto done;
            }
        }
        c->cands = arr;
        arr = NULL;
        ex->candidates = c->cands;
        ex->n = n;
    }
    rc = 0;

done:
    free(arr);
    if (root) json_decref(root);
    free(raw);
    return rc;
}

static const prop_cache_entry *prop_cache_find(const prop_state *ps,
                                               size_t member,
                                               eg_context_kind ctx) {
    size_t i;
    if (!ps) return NULL;
    for (i = 0; i < ps->ncache; i++) {
        if (ps->cache[i].member == member && ps->cache[i].ctx == ctx)
            return &ps->cache[i];
    }
    return NULL;
}

static eg_context_kind cli_context_cb(void *ctx, const ej_source *src) {
    const ctx_info *ci = ctx;
    if (!ci || ci->main_state != EP_OK || !src) return EG_CTX_UNKNOWN;
    if (src->member == ci->main_member)
        return ci->main_module ? EG_CTX_MODULE : EG_CTX_COMMONJS;
    if (ci->prop && src->member < ci->prop->tree_n) {
        uint8_t mask = ci->prop->ctx_mask[src->member];
        if (mask == PROP_BIT_CJS) return EG_CTX_COMMONJS;
        if (mask == PROP_BIT_MOD) return EG_CTX_MODULE;
    }
    return EG_CTX_UNKNOWN;
}

static int cli_js_cb(void *ctx, const ej_source *src,
                     const ej_loaded *js_bytes, eg_context_kind context,
                     char **out_json, size_t *out_len) {
    const cli_ctx *c = ctx;
    const prop_cache_entry *hit;
    const char *mode;
    if (c->prop && src) {
        hit = prop_cache_find(c->prop, src->member, context);
        if (hit && hit->json) {
            char *copy = malloc(hit->len + 1);
            if (!copy) return -1;
            memcpy(copy, hit->json, hit->len + 1);
            *out_json = copy;
            *out_len = hit->len;
            return 0;
        }
    }
    mode = (js_bytes->mode == EJ_MODULE) ? "module" : "script";
    return run_gate(c->oxc_gate, mode, js_bytes->bytes, js_bytes->n,
                    out_json, out_len);
}

static const char *base_name(const char *path) {
    const char *slash = strrchr(path, '/');
    return (slash && slash[1]) ? slash + 1 : path;
}

static int collect_pages(const et_tree *t, ej_source **out_src,
                         epl_page_input **out_pins, char ***out_urls,
                         size_t *out_n) {
    size_t i, cap = 0, n = 0;
    ej_source *srcs = NULL;
    epl_page_input *pins = NULL;
    char **urls = NULL;

    for (i = 1; i < t->n; i++) {
        const et_member *m = &t->m[i];
        char *url;
        size_t ulen;
        if (m->kind != MW_OPAQUE || m->removed || m->odd || m->twin != ET_NONE) continue;
        if (!has_html_ext(m->path)) continue;
        if (n >= MAX_PAGES) break;
        if (n == cap) {
            size_t ncap = cap ? cap * 2 : 16;
            ej_source *ns = realloc(srcs, ncap * sizeof *ns);
            epl_page_input *np = realloc(pins, ncap * sizeof *np);
            char **nu = realloc(urls, ncap * sizeof *nu);
            if (!ns || !np || !nu) {
                char **u = nu ? nu : urls;
                while (n > 0) free(u[--n]);
                free(ns ? ns : srcs);
                free(np ? np : pins);
                free(u);
                return -1;
            }
            srcs = ns;
            pins = np;
            urls = nu;
            cap = ncap;
        }
        memset(&srcs[n], 0, sizeof srcs[n]);
        srcs[n].member = i;
        srcs[n].path = m->path;
        srcs[n].size = m->size;
        memcpy(srcs[n].sha256, m->sha256, 32);
        srcs[n].mode = EJ_PAGE_BYTES;
        srcs[n].origin = EJ_ORIGIN_PAGE;
        srcs[n].state = EJ_READY;
        ulen = strlen("file:///") + strlen(m->path) + 1;
        url = malloc(ulen);
        if (!url) {
            while (n > 0) free(urls[--n]);
            free(srcs);
            free(pins);
            free(urls);
            return -1;
        }
        snprintf(url, ulen, "file:///%s", m->path);
        urls[n] = url;
        pins[n].source = &srcs[n]; /* patched after loop in case of realloc */
        pins[n].url = url;
        n++;
    }
    for (i = 0; i < n; i++) pins[i].source = &srcs[i];
    *out_src = srcs;
    *out_pins = pins;
    *out_urls = urls;
    *out_n = n;
    return 0;
}

static int parse_resolver_profile(const char *name, er_profile *out) {
    memset(out, 0, sizeof *out);
    out->fs_case = ER_CASE_UNKNOWN;
    out->cross_host = 1;
    out->run_as_node = 0;
    if (strcmp(name, "xhost") == 0) {
        out->version = ER_VER_OTHER;
        return 0;
    }
    if (strcmp(name, "e4") == 0) {
        out->version = ER_VER_4;
        return 0;
    }
    if (strcmp(name, "e28") == 0) {
        out->version = ER_VER_28;
        return 0;
    }
    if (strcmp(name, "e44") == 0) {
        out->version = ER_VER_44;
        return 0;
    }
    return -1;
}

static int validate_entry_rel(const char *rel) {
    const char *p = rel, *seg;
    size_t len;
    if (!rel || !rel[0]) return -1;
    len = strlen(rel);
    if (len > 4096) return -1;
    if (rel[0] == '/' || rel[len - 1] == '/') return -1;
    for (p = rel; *p; p++) {
        unsigned char c = (unsigned char)*p;
        if (c < 0x20 || c == 0x7f || c == '\\') return -1;
    }
    p = rel;
    while (*p) {
        size_t slen;
        seg = p;
        while (*p && *p != '/') p++;
        slen = (size_t)(p - seg);
        if (slen == 0) return -1;
        if (slen == 1 && seg[0] == '.') return -1;
        if (slen == 2 && seg[0] == '.' && seg[1] == '.') return -1;
        if (*p == '/') p++;
    }
    return 0;
}

static int resolve_entry_override(const et_tree *tree, const ej_inventory *inv,
                                  const char *entry_rel, size_t *out_member,
                                  size_t *out_inv_idx) {
    size_t i, found_idx = ET_NONE, found_member = ET_NONE;
    for (i = 0; i < inv->n; i++) {
        const ej_source *s = &inv->source[i];
        if (s->member == ET_NONE || !s->path) continue;
        if (strcmp(s->path, entry_rel) == 0) {
            if (found_idx != ET_NONE) return -1; /* ambiguous duplicate */
            found_idx = i;
            found_member = s->member;
        }
    }
    if (found_idx == ET_NONE || found_member >= tree->n) return -1;
    {
        const et_member *m = &tree->m[found_member];
        if (m->kind != MW_OPAQUE || m->problem || m->odd || m->removed ||
            m->twin != ET_NONE || !m->js)
            return -1;
    }
    if (inv->source[found_idx].mode != EJ_SCRIPT &&
        inv->source[found_idx].mode != EJ_MODULE)
        return -1;
    *out_member = found_member;
    *out_inv_idx = found_idx;
    return 0;
}

static const char *main_state_name(ep_main st) {
    switch (st) {
    case EP_OK: return "ok";
    case EP_MISSING: return "missing";
    case EP_OUTSIDE: return "outside";
    case EP_UNSURE: return "unsure";
    }
    return "unknown";
}

static void frontier_bucket_free(frontier_bucket *b) {
    size_t i;
    for (i = 0; i < b->nitems; i++) free(b->items[i]);
    memset(b, 0, sizeof *b);
}

static void frontier_free(prop_frontier *f) {
    frontier_bucket_free(&f->node_prefixed);
    frontier_bucket_free(&f->electron_builtin);
    frontier_bucket_free(&f->bare_package);
    frontier_bucket_free(&f->local_unresolved);
    frontier_bucket_free(&f->dynamic_import);
    frontier_bucket_free(&f->esm_static_unfollowed);
    frontier_bucket_free(&f->shadowed_or_unresolved_binding);
    frontier_bucket_free(&f->refused_hazard_or_symlink);
}

static int cmp_cstr_ptr(const void *a, const void *b) {
    const char *const *x = a;
    const char *const *y = b;
    return strcmp(*x, *y);
}

static int frontier_add(frontier_bucket *b, const char *spec) {
    size_t i;
    char *dup;
    b->count++;
    if (!spec || !spec[0]) return 0;
    for (i = 0; i < b->nitems; i++) {
        if (strcmp(b->items[i], spec) == 0) return 0;
    }
    if (b->nitems >= CLI_FRONTIER_MAX_UNIQUE) {
        b->truncated = 1;
        return 0;
    }
    dup = strdup(spec);
    if (!dup) return -1;
    b->items[b->nitems++] = dup;
    return 0;
}

static json_t *frontier_bucket_to_json(frontier_bucket *b) {
    json_t *obj = json_object();
    json_t *arr = json_array();
    size_t i;
    if (!obj || !arr) {
        if (obj) json_decref(obj);
        if (arr) json_decref(arr);
        return NULL;
    }
    if (b->nitems > 1)
        qsort(b->items, b->nitems, sizeof b->items[0], cmp_cstr_ptr);
    for (i = 0; i < b->nitems; i++) {
        json_t *jv = json_string(b->items[i]);
        if (!jv) jv = json_string("<non-utf8>");
        if (!jv || json_array_append_new(arr, jv) != 0) {
            json_decref(arr);
            json_decref(obj);
            return NULL;
        }
    }
    /* json_object_set_new always steals arr on both success and error. */
    if (json_object_set_new(obj, "items", arr) != 0 ||
        json_object_set_new(obj, "count", json_integer((json_int_t)b->count)) != 0 ||
        json_object_set_new(obj, "unique", json_integer((json_int_t)b->nitems)) != 0 ||
        json_object_set_new(obj, "truncated", json_boolean(b->truncated)) != 0) {
        json_decref(obj);
        return NULL;
    }
    return obj;
}

static void emit_frontier_stderr(prop_frontier *f) {
    json_t *root = json_object();
    char *s = NULL;
    if (!root) return;
    if (json_object_set_new(root, "schema", json_string("drydock.electron.cli.frontier.v1")) != 0 ||
        json_object_set_new(root, "node_prefixed", frontier_bucket_to_json(&f->node_prefixed)) != 0 ||
        json_object_set_new(root, "electron_builtin", frontier_bucket_to_json(&f->electron_builtin)) != 0 ||
        json_object_set_new(root, "bare_package", frontier_bucket_to_json(&f->bare_package)) != 0 ||
        json_object_set_new(root, "local_unresolved", frontier_bucket_to_json(&f->local_unresolved)) != 0 ||
        json_object_set_new(root, "dynamic_import", frontier_bucket_to_json(&f->dynamic_import)) != 0 ||
        json_object_set_new(root, "esm_static_unfollowed", frontier_bucket_to_json(&f->esm_static_unfollowed)) != 0 ||
        json_object_set_new(root, "shadowed_or_unresolved_binding", frontier_bucket_to_json(&f->shadowed_or_unresolved_binding)) != 0 ||
        json_object_set_new(root, "refused_hazard_or_symlink", frontier_bucket_to_json(&f->refused_hazard_or_symlink)) != 0) {
        json_decref(root);
        return;
    }
    s = json_dumps(root, JSON_COMPACT | JSON_SORT_KEYS);
    if (s) {
        fprintf(stderr, "drydock-electron-graph: frontier: %s\n", s);
        free(s);
    }
    json_decref(root);
}

static void prop_free(prop_state *ps) {
    size_t i;
    if (!ps) return;
    frontier_free(&ps->frontier);
    free(ps->ctx_mask);
    free(ps->visited);
    for (i = 0; i < ps->ncache; i++) free(ps->cache[i].json);
    free(ps->cache);
    memset(ps, 0, sizeof *ps);
}

static int prop_cache_add(prop_state *ps, size_t member, eg_context_kind ctx,
                          char *json, size_t len) {
    if (ps->ncache == ps->ccache) {
        size_t ncap = ps->ccache ? ps->ccache * 2 : 16;
        prop_cache_entry *nc = realloc(ps->cache, ncap * sizeof *nc);
        if (!nc) return -1;
        ps->cache = nc;
        ps->ccache = ncap;
    }
    ps->cache[ps->ncache].member = member;
    ps->cache[ps->ncache].ctx = ctx;
    ps->cache[ps->ncache].json = json;
    ps->cache[ps->ncache].len = len;
    ps->ncache++;
    return 0;
}

static int cmp_inv_path(const void *a, const void *b) {
    const inv_path_entry *x = a, *y = b;
    return strcmp(x->path, y->path);
}

static int cmp_inv_path_key(const void *key, const void *elem) {
    const char *k = key;
    const inv_path_entry *e = elem;
    return strcmp(k, e->path);
}

static int find_inv_by_path(const inv_path_entry *idx, size_t nidx,
                            const char *path, size_t *out_inv_idx) {
    const inv_path_entry *hit;
    size_t pos;
    if (!idx || !nidx || !path) return 0;
    hit = bsearch(path, idx, nidx, sizeof *idx, cmp_inv_path_key);
    if (!hit) return 0;
    pos = (size_t)(hit - idx);
    if ((pos > 0 && strcmp(idx[pos - 1].path, path) == 0) ||
        (pos + 1 < nidx && strcmp(idx[pos + 1].path, path) == 0))
        return -1; /* ambiguous duplicate inventory path */
    *out_inv_idx = hit->inv_idx;
    return 1;
}

static int has_exact_ext(const char *path, const char *ext) {
    size_t plen, elen;
    if (!path || !ext) return 0;
    plen = strlen(path);
    elen = strlen(ext);
    return plen > elen && strcmp(path + plen - elen, ext) == 0;
}

static int extract_quoted_any(const uint8_t *bytes, size_t start, size_t end,
                              char *out, size_t out_cap) {
    uint8_t q;
    size_t i, n;
    if (!bytes || start >= end || end - start < 2) return -1;
    q = bytes[start];
    if ((q != '\'' && q != '"') || bytes[end - 1] != q) return -1;
    n = end - start - 2;
    if (n == 0 || n > CLI_PROP_MAX_SPEC || n + 1 > out_cap) return -1;
    for (i = 0; i < n; i++) {
        uint8_t c = bytes[start + 1 + i];
        if (c < 0x20 || c == 0x7f || c == '\\' || c == q)
            return -1;
        out[i] = (char)c;
    }
    out[n] = '\0';
    return 0;
}

/* Case-sensitive check for "node:" followed by a non-empty name with no
 * whitespace, backslash, or control bytes. Diagnostic only: never proves a
 * specifier is a valid builtin for an unmeasured Node/Electron version. */
static int is_valid_node_prefixed(const char *s) {
    const char *p;
    if (!s || strncmp(s, "node:", 5) != 0 || s[5] == '\0') return 0;
    for (p = s + 5; *p; p++) {
        unsigned char c = (unsigned char)*p;
        if (c <= 0x20 || c == 0x7f || c == '\\') return 0;
    }
    return 1;
}

static int ascii_starts_ci(const char *s, const char *pfx) {
    for (; *pfx; s++, pfx++) {
        unsigned char a = (unsigned char)*s, b = (unsigned char)*pfx;
        if (a >= 'A' && a <= 'Z') a = (unsigned char)(a + ('a' - 'A'));
        if (b >= 'A' && b <= 'Z') b = (unsigned char)(b + ('a' - 'A'));
        if (a != b) return 0;
    }
    return 1;
}

static int has_non_node_url_scheme(const char *s) {
    if (!s) return 0;
    if (strstr(s, "://") != NULL) return 1;
    return ascii_starts_ci(s, "file:") || ascii_starts_ci(s, "data:") ||
           ascii_starts_ci(s, "http:") || ascii_starts_ci(s, "https:") ||
           ascii_starts_ci(s, "blob:") || ascii_starts_ci(s, "about:") ||
           ascii_starts_ci(s, "javascript:");
}

static int extract_plain_spec(const uint8_t *bytes, size_t start, size_t end,
                              eg_context_kind ctx,
                              char *out, size_t out_cap) {
    size_t n;
    if (extract_quoted_any(bytes, start, end, out, out_cap) != 0) return -1;
    n = strlen(out);
    if (strchr(out, '?') || strchr(out, '#')) return -1;
    if (ctx == EG_CTX_MODULE && strchr(out, '%')) return -1;
    if (!(strncmp(out, "./", 2) == 0 || strncmp(out, "../", 3) == 0))
        return -1;
    if (out[n - 1] == '/') return -1;
    if (n >= 2 && strcmp(out + n - 2, "/.") == 0) return -1;
    if (n >= 3 && strcmp(out + n - 3, "/..") == 0) return -1;
    return 0;
}

static int push_dir_segs(const char *dir, const char **segs, size_t *lens,
                         size_t *depth) {
    const char *p = dir;
    if (!dir || !dir[0]) return 0;
    while (*p) {
        const char *seg = p;
        size_t slen;
        while (*p && *p != '/') p++;
        slen = (size_t)(p - seg);
        if (slen == 0 || *depth >= CLI_PROP_MAX_SEGS) return -1;
        if (slen == 1 && seg[0] == '.') return -1;
        if (slen == 2 && seg[0] == '.' && seg[1] == '.') return -1;
        segs[*depth] = seg;
        lens[*depth] = slen;
        (*depth)++;
        if (*p == '/') p++;
    }
    return 0;
}

static int resolve_rel_path(const char *src_path, const char *spec,
                            const char *root_prefix, char *out, size_t out_cap) {
    const char *segs[CLI_PROP_MAX_SEGS];
    size_t lens[CLI_PROP_MAX_SEGS];
    size_t depth = 0, root_depth = 0, i, pos = 0;
    char base[CLI_PROP_MAX_SPEC + 1];
    const char *slash, *p;

    if (!src_path || !spec || !out || !out_cap) return -1;
    slash = strrchr(src_path, '/');
    if (slash) {
        size_t blen = (size_t)(slash - src_path);
        if (blen >= sizeof base) return -1;
        memcpy(base, src_path, blen);
        base[blen] = '\0';
    } else {
        base[0] = '\0';
    }
    if (root_prefix && root_prefix[0]) {
        size_t rlen = strlen(root_prefix);
        if (strncmp(base, root_prefix, rlen) != 0 ||
            (base[rlen] != '\0' && base[rlen] != '/'))
            return -1;
        if (push_dir_segs(root_prefix, segs, lens, &root_depth) != 0) return -1;
    }
    if (push_dir_segs(base, segs, lens, &depth) != 0) return -1;
    if (depth < root_depth) return -1;

    p = spec;
    {
        int seen_down = 0;
        while (*p) {
            const char *seg = p;
            size_t slen;
            while (*p && *p != '/') p++;
            slen = (size_t)(p - seg);
            if (slen == 0) return -1;
            if (slen == 1 && seg[0] == '.') {
                /* stay */
            } else if (slen == 2 && seg[0] == '.' && seg[1] == '.') {
                /* Refuse non-leading ".." so lexical collapse can never bypass
                 * symlink/non-dir checks on an intermediate component. */
                if (seen_down) return -1;
                if (depth <= root_depth) return -1; /* escape out of app root */
                depth--;
            } else {
                if (depth >= CLI_PROP_MAX_SEGS) return -1;
                seen_down = 1;
                segs[depth] = seg;
                lens[depth] = slen;
                depth++;
            }
            if (*p == '/') p++;
        }
    }
    if (depth == 0) return -1;
    for (i = 0; i < depth; i++) {
        if (i > 0) {
            if (pos + 1 >= out_cap) return -1;
            out[pos++] = '/';
        }
        if (pos + lens[i] >= out_cap) return -1;
        memcpy(out + pos, segs[i], lens[i]);
        pos += lens[i];
    }
    out[pos] = '\0';
    return 0;
}

/* Returns 1 if rel names a safe opaque file with no symlink/non-dir intermediates,
 * 0 if absent, or -1 if a symlink/dir/problem/unsafe component is encountered. */
static int tree_path_state(const et_tree *tree, const char *rel,
                           size_t *out_member) {
    size_t cur = 0;
    const char *p = rel;
    if (!tree || !rel || !rel[0]) return -1;
    while (*p) {
        char seg[CLI_PROP_MAX_SPEC + 1];
        size_t slen = 0, child = ET_NONE;
        int is_last;
        const et_member *m;
        while (*p && *p != '/') {
            if (slen + 1 >= sizeof seg) return -1;
            seg[slen++] = *p++;
        }
        seg[slen] = '\0';
        is_last = (*p == '\0');
        if (*p == '/') p++;
        if (slen == 0 || (slen == 1 && seg[0] == '.') ||
            (slen == 2 && seg[0] == '.' && seg[1] == '.'))
            return -1;
        if (et_child(tree, cur, seg, 0, &child) != 0) return -1;
        if (child == ET_NONE) return 0;
        m = &tree->m[child];
        if (!is_last) {
            if (m->kind != MW_DIR || m->problem || m->odd || m->removed ||
                m->twin != ET_NONE)
                return -1;
            cur = child;
        } else {
            if (m->kind != MW_OPAQUE || m->problem || m->odd || m->removed ||
                m->twin != ET_NONE)
                return -1;
            *out_member = child;
            return 1;
        }
    }
    return 0;
}

static int check_prop_candidate(const et_tree *tree, const ej_inventory *inv,
                                const inv_path_entry *idx, size_t nidx,
                                const char *cand_path, eg_context_kind ctx,
                                size_t *out_member, size_t *out_inv_idx) {
    size_t member = ET_NONE, inv_idx = ET_NONE;
    int trc, irc;
    const et_member *m;
    const ej_source *s;
    trc = tree_path_state(tree, cand_path, &member);
    if (trc <= 0) return trc; /* 0 absent, -1 unsafe/symlink/non-opaque */
    irc = find_inv_by_path(idx, nidx, cand_path, &inv_idx);
    if (irc <= 0) return -1; /* present file outside inventory or ambiguous */
    m = &tree->m[member];
    s = &inv->source[inv_idx];
    if (s->member != member || !m->js || s->state != EJ_READY ||
        s->size > EJA_MAX_JS_BYTES)
        return -1;
    if (ctx == EG_CTX_COMMONJS) {
        if (s->mode != EJ_SCRIPT ||
            (!has_exact_ext(cand_path, ".js") && !has_exact_ext(cand_path, ".cjs")))
            return -1;
    } else {
        if (s->mode != EJ_MODULE ||
            (!has_exact_ext(cand_path, ".mjs") && !has_exact_ext(cand_path, ".js")))
            return -1;
    }
    *out_member = member;
    *out_inv_idx = inv_idx;
    return 1;
}

/* Returns 2 if rel is a safe MW_DIR, 1 if any other non-removed entry exists,
 * 0 if absent, or -1 on unsafe/intermediate symlink/non-dir/error. */
static int tree_path_exists_any(const et_tree *tree, const char *rel) {
    size_t cur = 0;
    const char *p = rel;
    if (!tree || !rel || !rel[0]) return -1;
    while (*p) {
        char seg[CLI_PROP_MAX_SPEC + 1];
        size_t slen = 0, child = ET_NONE;
        int is_last;
        const et_member *m;
        while (*p && *p != '/') {
            if (slen + 1 >= sizeof seg) return -1;
            seg[slen++] = *p++;
        }
        seg[slen] = '\0';
        is_last = (*p == '\0');
        if (*p == '/') p++;
        if (slen == 0 || (slen == 1 && seg[0] == '.') ||
            (slen == 2 && seg[0] == '.' && seg[1] == '.'))
            return -1;
        if (et_child(tree, cur, seg, 0, &child) != 0) return -1;
        if (child == ET_NONE) return 0;
        m = &tree->m[child];
        if (!is_last) {
            if (m->kind != MW_DIR || m->problem || m->odd || m->removed ||
                m->twin != ET_NONE)
                return -1;
            cur = child;
        } else {
            if (m->removed) return 0;
            if (m->kind == MW_DIR && !m->problem && !m->odd && m->twin == ET_NONE)
                return 2;
            return 1;
        }
    }
    return 0;
}

static int resolve_prop_target(const et_tree *tree, const ej_inventory *inv,
                               const inv_path_entry *idx, size_t nidx,
                               const char *resolved, eg_context_kind ctx,
                               size_t *out_member, size_t *out_inv_idx) {
    if (ctx == EG_CTX_COMMONJS) {
        if (has_exact_ext(resolved, ".js") || has_exact_ext(resolved, ".cjs"))
            return check_prop_candidate(tree, inv, idx, nidx, resolved, ctx,
                                        out_member, out_inv_idx);
        if (has_exact_ext(resolved, ".mjs")) return 0;
        /* Fail closed if an extensionless file, .json, .node, or directory
         * package.json exists so we never skip Node's higher-precedence rules.
         * Node does not probe ".cjs" for extensionless require('./foo'). */
        {
            char cand[CLI_PROP_MAX_SPEC + 24];
            static const char *const block_exact[] = { "", ".json", ".node" };
            static const char *const block_dir[] = { "/package.json", "/index.json", "/index.node" };
            size_t i;
            int n, rc;
            for (i = 0; i < 3; i++) {
                n = snprintf(cand, sizeof cand, "%s%s", resolved, block_exact[i]);
                if (n <= 0 || (size_t)n >= sizeof cand) return -1;
                rc = tree_path_exists_any(tree, cand);
                if (rc != 0) {
                    /* Safe MW_DIR (block_exact[0]) may proceed to <dir>.js or <dir>/index.js;
                     * any file/symlink/archive or .json/.node fails closed. */
                    if (i == 0 && rc == 2) continue;
                    return -1;
                }
            }
            n = snprintf(cand, sizeof cand, "%s.js", resolved);
            if (n <= 0 || (size_t)n >= sizeof cand) return -1;
            rc = check_prop_candidate(tree, inv, idx, nidx, cand, ctx,
                                      out_member, out_inv_idx);
            if (rc != 0) return rc;
            for (i = 0; i < 3; i++) {
                n = snprintf(cand, sizeof cand, "%s%s", resolved, block_dir[i]);
                if (n <= 0 || (size_t)n >= sizeof cand) return -1;
                rc = tree_path_exists_any(tree, cand);
                if (rc != 0) return -1;
            }
            n = snprintf(cand, sizeof cand, "%s/index.js", resolved);
            if (n <= 0 || (size_t)n >= sizeof cand) return -1;
            return check_prop_candidate(tree, inv, idx, nidx, cand, ctx,
                                        out_member, out_inv_idx);
        }
    }
    if (!has_exact_ext(resolved, ".mjs") && !has_exact_ext(resolved, ".js"))
        return 0;
    return check_prop_candidate(tree, inv, idx, nidx, resolved, ctx,
                                out_member, out_inv_idx);
}

static int run_propagation(const et_tree *tree, const ej_inventory *inv,
                           const char *oxc_gate, const char *root_prefix,
                           size_t entry_member, eg_context_kind entry_ctx,
                           prop_state *ps) {
    inv_path_entry *idx = NULL;
    prop_queue_entry *q = NULL;
    size_t nidx = 0, qhead = 0, qtail = 0, qcap = 0, i, entry_inv = ET_NONE;
    uint8_t entry_bit = (entry_ctx == EG_CTX_MODULE) ? PROP_BIT_MOD : PROP_BIT_CJS;
    int rc = -1;

    memset(ps, 0, sizeof *ps);
    if (!tree || !inv || !oxc_gate || !tree->n || entry_member >= tree->n)
        return 0;
    if (root_prefix && root_prefix[0] && validate_entry_rel(root_prefix) != 0) {
        fprintf(stderr, "drydock-electron-graph: note: invalid --app-path '%s'; disabling context propagation\n", root_prefix);
        return 0;
    }

    ps->tree_n = tree->n;
    ps->ctx_mask = calloc(tree->n, 1);
    ps->visited = calloc(tree->n, 1);
    if (!ps->ctx_mask || !ps->visited) goto done;

    if (inv->n) {
        idx = calloc(inv->n, sizeof *idx);
        if (!idx) goto done;
        for (i = 0; i < inv->n; i++) {
            const ej_source *s = &inv->source[i];
            if (s->member == ET_NONE || !s->path) continue;
            idx[nidx].path = s->path;
            idx[nidx].inv_idx = i;
            nidx++;
            if (s->member == entry_member && entry_inv == ET_NONE)
                entry_inv = i;
        }
        if (nidx > 1) qsort(idx, nidx, sizeof *idx, cmp_inv_path);
    }
    if (entry_inv == ET_NONE) { rc = 0; goto done; }

    qcap = 64;
    q = malloc(qcap * sizeof *q);
    if (!q) goto done;
    ps->entry_member = entry_member;
    ps->entry_ctx = entry_ctx;
    ps->ctx_mask[entry_member] = entry_bit;
    ps->visited[entry_member] = entry_bit;
    ps->files_discovered = 1;
    q[qtail].member = entry_member;
    q[qtail].inv_idx = entry_inv;
    q[qtail].ctx = entry_ctx;
    q[qtail].hop = 0;
    qtail++;

    while (qhead < qtail) {
        prop_queue_entry cur = q[qhead++];
        const ej_source *src = &inv->source[cur.inv_idx];
        const et_member *m = &tree->m[cur.member];
        ej_loaded loaded;
        char *json = NULL;
        size_t json_len = 0, nsites, s_i;
        json_error_t jerr;
        json_t *root = NULL, *jstatus, *jsites;
        int has_hazard = 0;

        if (m->kind != MW_OPAQUE || m->problem || m->odd || m->removed ||
            m->twin != ET_NONE || !m->js || src->state != EJ_READY ||
            src->size > EJA_MAX_JS_BYTES) {
            ps->skipped_unresolvable++;
            continue;
        }
        if ((cur.ctx == EG_CTX_COMMONJS && src->mode != EJ_SCRIPT) ||
            (cur.ctx == EG_CTX_MODULE && src->mode != EJ_MODULE)) {
            ps->skipped_unresolvable++;
            continue;
        }
        memset(&loaded, 0, sizeof loaded);
        if (ej_load_source(tree, src, EJA_MAX_JS_BYTES, &loaded) != EJ_LOAD_OK) {
            ej_loaded_free(&loaded);
            ps->skipped_unresolvable++;
            continue;
        }
        if (run_gate(oxc_gate, cur.ctx == EG_CTX_MODULE ? "module" : "script",
                     loaded.bytes, loaded.n, &json, &json_len) != 0 || !json) {
            free(json);
            ej_loaded_free(&loaded);
            ps->skipped_unresolvable++;
            continue;
        }
        if (prop_cache_add(ps, cur.member, cur.ctx, json, json_len) != 0) {
            free(json);
            ej_loaded_free(&loaded);
            goto done;
        }
        if (cur.hop >= CLI_PROP_MAX_HOPS) {
            ps->limit_hit = 1;
            ej_loaded_free(&loaded);
            continue;
        }
        root = json_loadb(json, json_len, JSON_REJECT_DUPLICATES, &jerr);
        if (!root || !json_is_object(root)) {
            if (root) json_decref(root);
            ej_loaded_free(&loaded);
            continue;
        }
        jstatus = json_object_get(root, "status");
        jsites = json_object_get(root, "sites");
        if (!json_is_string(jstatus) ||
            strcmp(json_string_value(jstatus), "complete") != 0 ||
            !json_is_array(jsites)) {
            json_decref(root);
            ej_loaded_free(&loaded);
            continue;
        }
        nsites = json_array_size(jsites);
        /* Validate all site entries before propagating any edge (matches eja_ingest_json). */
        for (s_i = 0; s_i < nsites; s_i++) {
            json_t *it = json_array_get(jsites, s_i);
            json_t *jk, *jb, *js, *je;
            json_int_t a, b;
            const char *ks;
            if (!json_is_object(it)) { has_hazard = 1; break; }
            jk = json_object_get(it, "kind");
            jb = json_object_get(it, "binding");
            js = json_object_get(it, "start");
            je = json_object_get(it, "end");
            if (!json_is_string(jk) || !json_is_string(jb) ||
                !json_is_integer(js) || !json_is_integer(je)) {
                has_hazard = 1;
                break;
            }
            a = json_integer_value(js);
            b = json_integer_value(je);
            if (a < 0 || b <= a || (uint64_t)b > loaded.n) {
                has_hazard = 1;
                break;
            }
            ks = json_string_value(jk);
            if (strcmp(ks, "eval") == 0 || strcmp(ks, "function_ctor") == 0 ||
                strcmp(ks, "with_stmt") == 0) {
                has_hazard = 1;
                break;
            }
        }
        if (has_hazard) {
            ps->hazard_skipped++;
            if (frontier_add(&ps->frontier.refused_hazard_or_symlink, src->path) != 0) {
                json_decref(root);
                ej_loaded_free(&loaded);
                goto done;
            }
            json_decref(root);
            ej_loaded_free(&loaded);
            continue;
        }
        for (s_i = 0; s_i < nsites; s_i++) {
            json_t *it = json_array_get(jsites, s_i);
            json_t *jk = json_object_get(it, "kind");
            json_t *jb = json_object_get(it, "binding");
            json_t *js = json_object_get(it, "start");
            json_t *je = json_object_get(it, "end");
            const char *ks = json_string_value(jk);
            const char *bs = json_string_value(jb);
            json_int_t a = json_integer_value(js);
            json_int_t b = json_integer_value(je);
            char spec[CLI_PROP_MAX_SPEC + 1];
            char resolved[CLI_PROP_MAX_SPEC + 1];
            size_t tmember = ET_NONE, tinv = ET_NONE;
            uint8_t bit = (cur.ctx == EG_CTX_MODULE) ? PROP_BIT_MOD : PROP_BIT_CJS;
            uint8_t other = (cur.ctx == EG_CTX_MODULE) ? PROP_BIT_CJS : PROP_BIT_MOD;
            int rrc;

            if (strcmp(ks, "dynamic_import") == 0) {
                const char *lbl = extract_quoted_any(loaded.bytes, (size_t)a, (size_t)b,
                                                     spec, sizeof spec) == 0 ? spec : "<non-literal>";
                if (frontier_add(&ps->frontier.dynamic_import, lbl) != 0) {
                    json_decref(root); ej_loaded_free(&loaded); goto done;
                }
                continue;
            }
            if (strcmp(ks, "import") == 0 || strcmp(ks, "export_from") == 0) {
                if (strcmp(bs, "bound") != 0) {
                    const char *lbl = extract_quoted_any(loaded.bytes, (size_t)a, (size_t)b,
                                                         spec, sizeof spec) == 0 ? spec : "<non-literal>";
                    if (frontier_add(&ps->frontier.shadowed_or_unresolved_binding, lbl) != 0) {
                        json_decref(root); ej_loaded_free(&loaded); goto done;
                    }
                    continue;
                }
                if (cur.ctx != EG_CTX_MODULE) {
                    const char *lbl = extract_quoted_any(loaded.bytes, (size_t)a, (size_t)b,
                                                         spec, sizeof spec) == 0 ? spec : "<non-literal>";
                    if (frontier_add(&ps->frontier.esm_static_unfollowed, lbl) != 0) {
                        json_decref(root); ej_loaded_free(&loaded); goto done;
                    }
                    continue;
                }
            } else if (strcmp(ks, "require") == 0) {
                if (strcmp(bs, "bound") != 0 || cur.ctx != EG_CTX_COMMONJS) {
                    const char *lbl = extract_quoted_any(loaded.bytes, (size_t)a, (size_t)b,
                                                         spec, sizeof spec) == 0 ? spec : "<non-literal>";
                    if (frontier_add(&ps->frontier.shadowed_or_unresolved_binding, lbl) != 0) {
                        json_decref(root); ej_loaded_free(&loaded); goto done;
                    }
                    continue;
                }
            } else if (strcmp(ks, "require_resolve") == 0 ||
                       strcmp(ks, "require_resolve_opts") == 0 ||
                       strcmp(ks, "create_require") == 0 ||
                       strcmp(ks, "computed_require") == 0 ||
                       strcmp(ks, "worker") == 0 ||
                       strcmp(ks, "import_scripts") == 0 ||
                       strcmp(ks, "service_worker") == 0) {
                const char *lbl = extract_quoted_any(loaded.bytes, (size_t)a, (size_t)b,
                                                     spec, sizeof spec) == 0 ? spec : ks;
                if (frontier_add(&ps->frontier.shadowed_or_unresolved_binding, lbl) != 0) {
                    json_decref(root); ej_loaded_free(&loaded); goto done;
                }
                continue;
            } else {
                continue;
            }

            /* Bound require (CJS) or bound import/export_from (ESM): classify non-relative specs strictly. */
            if (extract_plain_spec(loaded.bytes, (size_t)a, (size_t)b,
                                   cur.ctx, spec, sizeof spec) != 0) {
                int f_rc = 0;
                if (extract_quoted_any(loaded.bytes, (size_t)a, (size_t)b,
                                       spec, sizeof spec) != 0) {
                    f_rc = frontier_add(&ps->frontier.shadowed_or_unresolved_binding, "<non-literal>");
                } else if (is_valid_node_prefixed(spec)) {
                    f_rc = frontier_add(&ps->frontier.node_prefixed, spec);
                } else if (strcmp(spec, "electron") == 0) {
                    f_rc = frontier_add(&ps->frontier.electron_builtin, spec);
                } else if (strncmp(spec, "node:", 5) == 0 || spec[0] == '/' ||
                           has_non_node_url_scheme(spec)) {
                    f_rc = frontier_add(&ps->frontier.shadowed_or_unresolved_binding, spec);
                } else if (strncmp(spec, "./", 2) == 0 || strncmp(spec, "../", 3) == 0 ||
                           strcmp(spec, ".") == 0 || strcmp(spec, "..") == 0) {
                    f_rc = frontier_add(&ps->frontier.refused_hazard_or_symlink, spec);
                } else {
                    f_rc = frontier_add(&ps->frontier.bare_package, spec);
                }
                if (f_rc != 0) { json_decref(root); ej_loaded_free(&loaded); goto done; }
                continue;
            }
            if (resolve_rel_path(src->path, spec, root_prefix,
                                 resolved, sizeof resolved) != 0) {
                ps->skipped_unresolvable++;
                if (frontier_add(&ps->frontier.refused_hazard_or_symlink, spec) != 0) {
                    json_decref(root); ej_loaded_free(&loaded); goto done;
                }
                continue;
            }
            rrc = resolve_prop_target(tree, inv, idx, nidx, resolved, cur.ctx,
                                      &tmember, &tinv);
            if (rrc <= 0) {
                ps->skipped_unresolvable++;
                if (frontier_add(rrc < 0 ? &ps->frontier.refused_hazard_or_symlink
                                         : &ps->frontier.local_unresolved, spec) != 0) {
                    json_decref(root); ej_loaded_free(&loaded); goto done;
                }
                continue;
            }
            if (tmember == ps->entry_member && cur.ctx != ps->entry_ctx) {
                ps->conflicts++;
                continue;
            }
            if (ps->ctx_mask[tmember] & other) {
                ps->ctx_mask[tmember] |= bit; /* 3 = conflict -> EG_CTX_UNKNOWN */
                ps->conflicts++;
                continue;
            }
            if (ps->visited[tmember] & bit) continue;
            if (ps->files_discovered >= CLI_PROP_MAX_FILES) {
                ps->limit_hit = 1;
                continue;
            }
            if (qtail == qcap) {
                size_t ncap = qcap * 2;
                prop_queue_entry *nq = realloc(q, ncap * sizeof *nq);
                if (!nq) { json_decref(root); ej_loaded_free(&loaded); goto done; }
                q = nq;
                qcap = ncap;
            }
            ps->ctx_mask[tmember] |= bit;
            ps->visited[tmember] |= bit;
            ps->files_discovered++;
            ps->edges_followed++;
            q[qtail].member = tmember;
            q[qtail].inv_idx = tinv;
            q[qtail].ctx = cur.ctx;
            q[qtail].hop = cur.hop + 1;
            qtail++;
        }
        json_decref(root);
        ej_loaded_free(&loaded);
    }
    rc = 0;

done:
    free(q);
    free(idx);
    if (rc != 0) prop_free(ps);
    return rc;
}

static void usage(void) {
    fprintf(stderr,
            "usage: drydock-electron-graph --content DIR --oxc-gate PATH "
            "--lexbor-gate PATH [--app-path REL] [--entry REL] "
            "[--resolver xhost|e4|e28|e44] [--ea-json] APP_DIR\n");
}

int main(int argc, char **argv) {
    const char *content_dir = NULL, *oxc_gate = NULL, *lexbor_gate = NULL;
    const char *app_path = NULL, *entry_rel = NULL, *app_dir = NULL, *resolver_name = NULL;
    er_profile rprof;
    int ea_mode = 0, i, rc = 4;
    char why[512];
    ec_content *content = NULL;
    et_tree tree;
    ep_payload payload, eff_payload;
    const ep_payload *run_payload = &payload;
    char *entry_dup = NULL;
    ej_inventory inv;
    ej_source *page_srcs = NULL;
    epl_page_input *pins = NULL;
    char **urls = NULL;
    size_t npages = 0;
    cli_ctx cctx;
    ctx_info ci;
    prop_state prop;
    epl_opts opts;
    eg_graph g;
    epl_summary sum;
    int tree_init = 0, pay_init = 0, inv_init = 0, g_init = 0, prop_init = 0;

    memset(&tree, 0, sizeof tree);
    memset(&payload, 0, sizeof payload);
    memset(&eff_payload, 0, sizeof eff_payload);
    memset(&inv, 0, sizeof inv);
    memset(&cctx, 0, sizeof cctx);
    memset(&prop, 0, sizeof prop);
    memset(&g, 0, sizeof g);
    memset(&sum, 0, sizeof sum);

    for (i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--content") == 0 && i + 1 < argc) content_dir = argv[++i];
        else if (strcmp(argv[i], "--oxc-gate") == 0 && i + 1 < argc) oxc_gate = argv[++i];
        else if (strcmp(argv[i], "--lexbor-gate") == 0 && i + 1 < argc) lexbor_gate = argv[++i];
        else if (strcmp(argv[i], "--app-path") == 0 && i + 1 < argc) app_path = argv[++i];
        else if (strcmp(argv[i], "--entry") == 0 && i + 1 < argc) {
            if (entry_rel) { usage(); return 2; }
            entry_rel = argv[++i];
        }
        else if (strcmp(argv[i], "--resolver") == 0 && i + 1 < argc) resolver_name = argv[++i];
        else if (strcmp(argv[i], "--ea-json") == 0) ea_mode = 1;
        else if (argv[i][0] == '-') { usage(); return 2; }
        else if (!app_dir) app_dir = argv[i];
        else { usage(); return 2; }
    }
    if (!content_dir || !oxc_gate || !lexbor_gate || !app_dir ||
        (resolver_name && parse_resolver_profile(resolver_name, &rprof) != 0)) {
        usage();
        return 2;
    }
    if (entry_rel && validate_entry_rel(entry_rel) != 0) {
        fprintf(stderr, "drydock-electron-graph: invalid --entry path (must be normalized relative path)\n");
        return 2;
    }

    if (ec_open(content_dir, ec_digests, sizeof ec_digests / sizeof ec_digests[0], &content, why, sizeof why) != 0) {
        fprintf(stderr, "drydock-electron-graph: content: %s\n", why);
        goto cleanup;
    }
    tree_init = 1;
    if (et_read(app_dir, content, &tree) != 0) {
        fprintf(stderr, "drydock-electron-graph: failed to read app tree\n");
        goto cleanup;
    }
#ifdef __APPLE__
    /* mw_walk()/mwi_read_all() transiently buffers large files (e.g. libnode.137.dylib)
     * and frees them before returning, but macOS libmalloc keeps large freed buffers
     * resident. Reclaim them before spawning drydock-oxc-gate / drydock-lexbor-gate.
     * Lowers current RSS (~161 -> ~15 MiB on Paseo) while peak RSS remains unchanged
     * (hit inside et_read() during mwi_read_all()). */
    malloc_zone_pressure_relief(NULL, 0);
#endif
    pay_init = 1;
    if (ep_choose(&tree, "", EP_FUSE_UNKNOWN, &payload) != 0) {
        fprintf(stderr, "drydock-electron-graph: ep_choose failed\n");
        goto cleanup;
    }
    inv_init = 1;
    if (ej_collect(&tree, &payload, &inv) != 0) {
        fprintf(stderr, "drydock-electron-graph: ej_collect failed\n");
        goto cleanup;
    }
    if (entry_rel) {
        size_t entry_member = ET_NONE, entry_inv_idx = ET_NONE;
        if (payload.chosen != ET_NONE) {
            fprintf(stderr,
                    "drydock-electron-graph: --entry is only permitted when ep_choose() did not select a payload\n");
            rc = 2;
            goto cleanup;
        }
        if (resolve_entry_override(&tree, &inv, entry_rel, &entry_member, &entry_inv_idx) != 0) {
            fprintf(stderr,
                    "drydock-electron-graph: --entry '%s' does not match a unique opaque JS member with known mode in inventory\n",
                    entry_rel);
            rc = 2;
            goto cleanup;
        }
        entry_dup = strdup(entry_rel);
        if (!entry_dup) {
            fprintf(stderr, "drydock-electron-graph: out of memory\n");
            goto cleanup;
        }
        /* Keep ep_choose()'s result strict and untouched; override only the
         * run copy fed to epl_run() and cli_context_cb(). */
        eff_payload = payload;
        eff_payload.main = entry_member;
        eff_payload.main_state = EP_OK;
        eff_payload.main_path = NULL;
        eff_payload.main_request = NULL;
        eff_payload.main_attempt = entry_dup;
        eff_payload.module = (inv.source[entry_inv_idx].mode == EJ_MODULE);
        inv.source[entry_inv_idx].origin |= EJ_ORIGIN_MAIN;
        run_payload = &eff_payload;
        fprintf(stderr,
                "drydock-electron-graph: note: ep_choose() remained strict "
                "(chosen=%s, unsure=%d, main_state=%s); "
                "overriding entry to '%s' (member=%zu, mode=%s)\n",
                payload.chosen == ET_NONE ? "none" : "set",
                payload.unsure,
                main_state_name(payload.main_state),
                entry_rel,
                entry_member,
                eff_payload.module ? "module" : "script");
    }
    if (ej_read_sources(&tree, &inv, READ_LIMIT) != 0) {
        fprintf(stderr, "drydock-electron-graph: ej_read_sources failed\n");
        goto cleanup;
    }
    if (collect_pages(&tree, &page_srcs, &pins, &urls, &npages) != 0) {
        fprintf(stderr, "drydock-electron-graph: collect_pages failed\n");
        goto cleanup;
    }

    if (run_payload->main_state == EP_OK && run_payload->main != ET_NONE) {
        eg_context_kind ectx = run_payload->module ? EG_CTX_MODULE : EG_CTX_COMMONJS;
        const char *prop_root = app_path;
        if (!prop_root && run_payload->code != ET_NONE && run_payload->code < tree.n)
            prop_root = tree.m[run_payload->code].path;
        if (prop_root && prop_root[0]) {
            if (run_propagation(&tree, &inv, oxc_gate, prop_root,
                                run_payload->main, ectx, &prop) != 0) {
                fprintf(stderr, "drydock-electron-graph: context propagation failed\n");
                goto cleanup;
            }
            prop_init = 1;
            fprintf(stderr,
                    "drydock-electron-graph: note: propagated local-relative contexts "
                    "(files=%zu, edges_followed=%zu, conflicts=%zu, hazard_skipped=%zu, "
                    "skipped_unresolvable=%zu, limit_hit=%d)\n",
                    prop.files_discovered, prop.edges_followed, prop.conflicts,
                    prop.hazard_skipped, prop.skipped_unresolvable, prop.limit_hit);
            emit_frontier_stderr(&prop.frontier);
        } else {
            fprintf(stderr,
                    "drydock-electron-graph: note: skipping context propagation "
                    "(no --app-path or resolved payload root boundary)\n");
        }
    }

    cctx.lexbor_gate = lexbor_gate;
    cctx.oxc_gate = oxc_gate;
    cctx.prop = prop_init ? &prop : NULL;
    ci.main_member = run_payload->main;
    ci.main_state = run_payload->main_state;
    ci.main_module = run_payload->module;
    ci.prop = prop_init ? &prop : NULL;

    memset(&opts, 0, sizeof opts);
    opts.tree = &tree;
    opts.payload = run_payload;
    opts.inventory = &inv;
    opts.read_limit = READ_LIMIT;
    opts.pages = pins;
    opts.npages = npages;
    opts.page_cb = cli_page_cb;
    opts.page_ctx = &cctx;
    opts.context_cb = cli_context_cb;
    opts.context_ctx = &ci;
    opts.js_cb = cli_js_cb;
    opts.js_ctx = &cctx;
    opts.resolver_profile = resolver_name ? &rprof : NULL;
    opts.app_path = app_path;

    if (epl_run(&opts, &g, &sum) != EG_ACCEPT) {
        fprintf(stderr, "drydock-electron-graph: epl_run failed\n");
        goto cleanup;
    }
    g_init = 1;

    if (ea_mode) {
        ea_report r;
        uint8_t *jout = NULL;
        size_t jlen = 0;
        memset(&r, 0, sizeof r);
        r.tool = "drydock-electron-graph";
        r.name = strdup(base_name(app_dir));
        r.tree.content = content;
        r.payload.root = ET_NONE;
        r.payload.chosen = ET_NONE;
        r.payload.main = ET_NONE;
        if (!r.name || epr_project_to_ea_report(&g, &sum, &r) != EG_ACCEPT ||
            ea_json(&r, &jout, &jlen) != 0) {
            fprintf(stderr, "drydock-electron-graph: ea_json failed\n");
            r.tree.content = NULL; /* borrowed */
            ea_free(&r);
            free(jout);
            goto cleanup;
        }
        if (fwrite(jout, 1, jlen, stdout) == jlen && putchar('\n') != EOF &&
            fflush(stdout) == 0 && !ferror(stdout))
            rc = 0;
        free(jout);
        r.tree.content = NULL; /* borrowed */
        ea_free(&r);
    } else {
        char *jout = NULL;
        size_t jlen = 0;
        if (epr_emit_json(&g, &sum, &jout, &jlen) != EG_ACCEPT) {
            fprintf(stderr, "drydock-electron-graph: epr_emit_json failed\n");
            goto cleanup;
        }
        if (fwrite(jout, 1, jlen, stdout) == jlen && putchar('\n') != EOF &&
            fflush(stdout) == 0 && !ferror(stdout))
            rc = 0;
        free(jout);
    }

cleanup:
    if (g_init) eg_free(&g);
    if (prop_init) prop_free(&prop);
    free(cctx.cands);
    for (i = 0; (size_t)i < npages; i++) free(urls[i]);
    free(urls);
    free(pins);
    free(page_srcs);
    if (inv_init) ej_free(&inv);
    free(entry_dup);
    if (pay_init) ep_free(&payload);
    if (tree_init) et_free(&tree);
    if (content) ec_free(content);
    return rc;
}
