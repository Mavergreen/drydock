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

#define GATE_OUT_MAX       ((size_t)16 << 20)
#define READ_LIMIT         ((size_t)64 << 20)
#define MAX_PAGES          4096u
#define CLI_MAX_CANDIDATES 4096u

typedef struct {
    const char *lexbor_gate;
    const char *oxc_gate;
    epg_candidate *cands;
} cli_ctx;

typedef struct {
    size_t main_member;
    ep_main main_state;
    int main_module;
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

static eg_context_kind cli_context_cb(void *ctx, const ej_source *src) {
    const ctx_info *ci = ctx;
    if (ci && ci->main_state == EP_OK && src && src->member == ci->main_member)
        return ci->main_module ? EG_CTX_MODULE : EG_CTX_COMMONJS;
    return EG_CTX_UNKNOWN;
}

static int cli_js_cb(void *ctx, const ej_source *src,
                     const ej_loaded *js_bytes, eg_context_kind context,
                     char **out_json, size_t *out_len) {
    const cli_ctx *c = ctx;
    const char *mode;
    (void)src;
    (void)context;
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
    epl_opts opts;
    eg_graph g;
    epl_summary sum;
    int tree_init = 0, pay_init = 0, inv_init = 0, g_init = 0;

    memset(&tree, 0, sizeof tree);
    memset(&payload, 0, sizeof payload);
    memset(&eff_payload, 0, sizeof eff_payload);
    memset(&inv, 0, sizeof inv);
    memset(&cctx, 0, sizeof cctx);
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

    cctx.lexbor_gate = lexbor_gate;
    cctx.oxc_gate = oxc_gate;
    ci.main_member = run_payload->main;
    ci.main_state = run_payload->main_state;
    ci.main_module = run_payload->module;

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
