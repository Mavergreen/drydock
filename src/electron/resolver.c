/* resolver.c -- evidence-pinned Electron resolver rules (CI run 52947066824). */
#include "electron/resolver.h"

#include <string.h>

static const er_rule_entry g_rules[] = {
    { "loadfile-relative-app-path", "4.0.0, 28.3.3, 44.12.2 (Linux/macOS)", 1,
      "ci-52947066824 rel_here",
      "Relative loadFile resolves against app.getAppPath(), never process.cwd()." },
    { "loadfile-symlink-url", "4.0.0, 28.3.3, 44.12.2 (Linux/macOS)", 1,
      "ci-52947066824 abs_symlink",
      "Single-hop symlink preserves declared URL path in getURL() while following target bytes." },
    { "case-folding-divergence", "4.0.0, 28.3.3, 44.12.2 (Linux vs macOS)", 1,
      "ci-52947066824 abs_case_lower",
      "case.html fails -6 on Linux and loads on macOS; stays ambiguous cross-host." },
    { "e4-cjs-resolve-paths-opt", "4.0.0 (Node 10.11.0)", 1,
      "ci-52947066824 cjs.{exact,noext,noext_js}",
      "require.resolve(rel, {paths}) fails MODULE_NOT_FOUND while require() loads." },
    { "e4-chrome69-preload-quirks", "4.0.0 (Chrome 69.0.3497.106)", 1,
      "ci-52947066824 abs_here, abs_missing_preload",
      "globalThis is undefined; preload_error remained null for missing.js and globalThis." },
    { "e28-no-import-meta-resolve", "28.3.3 (Node 18.18.2, run-as-node)", 1,
      "ci-52947066824 esm",
      "import.meta.resolve is unavailable unflagged on Node 18.18.2." },
    { "e44-import-meta-resolve-url-only", "44.12.2 (Node 24.23.0, run-as-node)", 1,
      "ci-52947066824 esm.{noext,missing}",
      "import.meta.resolve returns file:// URLs for missing targets; never proves load." },
    { "unverified-loadfile-rel-exists", "all versions", 0,
      "UNVERIFIED",
      "Existing relative loadFile target under app.getAppPath() was not tested." },
    { "unverified-asar-unpacked", "all versions", 0,
      "UNVERIFIED",
      "ASAR and .asar.unpacked resolution is unmeasured." },
    { "unverified-package-exports", "all versions", 0,
      "UNVERIFIED",
      "Bare specifiers and package.json exports/conditions are unmeasured." },
    { "unverified-query-fragment-csp", "all versions", 0,
      "UNVERIFIED",
      "file: URL query/fragment/encoding, non-ASCII/control bytes, and CSP are unmeasured." },
    { "unverified-non-node-esm", "all versions", 0,
      "UNVERIFIED",
      "Electron main/renderer ESM was not measured (probe used ELECTRON_RUN_AS_NODE=1)." },
    { "unverified-other-versions", "versions other than 4.0.0, 28.3.3, 44.12.2", 0,
      "UNVERIFIED",
      "Electron releases outside the three measured versions fail closed." }
};

const er_rule_entry *er_rule_table(size_t *out_count) {
    if (out_count) *out_count = sizeof g_rules / sizeof g_rules[0];
    return g_rules;
}

unsigned er_profile_quirks(const er_profile *p) {
    unsigned q = 0;
    if (!p) return ER_QUIRK_CROSS_HOST_CASE_AMBIGUOUS;
    if (p->version == ER_VER_4)
        q |= ER_QUIRK_RESOLVE_PATHS_OPT_FAILS_REL |
             ER_QUIRK_NO_GLOBALTHIS |
             ER_QUIRK_PRELOAD_ERROR_SILENT;
    else if (p->version == ER_VER_28)
        q |= ER_QUIRK_NO_IMPORT_META_RESOLVE;
    else if (p->version == ER_VER_44)
        q |= ER_QUIRK_IMPORT_META_RESOLVE_NONEXISTENT;
    if (p->cross_host || p->fs_case == ER_CASE_UNKNOWN)
        q |= ER_QUIRK_CROSS_HOST_CASE_AMBIGUOUS;
    return q;
}

static unsigned char ascii_lower(unsigned char c) {
    return (c >= 'A' && c <= 'Z') ? (unsigned char)(c + ('a' - 'A')) : c;
}

static int ascii_eq_ci(const char *a, const char *b) {
    for (; *a && *b; a++, b++) {
        if (ascii_lower((unsigned char)*a) != ascii_lower((unsigned char)*b))
            return 0;
    }
    return *a == *b;
}

static int ascii_mem_eq_ci(const char *a, const char *b, size_t n) {
    for (size_t i = 0; i < n; i++) {
        if (ascii_lower((unsigned char)a[i]) != ascii_lower((unsigned char)b[i]))
            return 0;
    }
    return 1;
}

static int has_unverified_url_chars(const char *s) {
    for (; *s; s++) {
        unsigned char c = (unsigned char)*s;
        if (c < 0x20 || c >= 0x7f ||
            c == '?' || c == '#' || c == '%' || c == '\\')
            return 1;
    }
    return 0;
}

static int has_asar_segment(const char *p) {
    const char *s = p;
    if (!p) return 0;
    while (*s) {
        const char *end = s;
        size_t len;
        while (*end && *end != '/') end++;
        len = (size_t)(end - s);
        if ((len >= 5 && ascii_mem_eq_ci(end - 5, ".asar", 5)) ||
            (len >= 14 && ascii_mem_eq_ci(end - 14, ".asar.unpacked", 14)))
            return 1;
        s = *end ? end + 1 : end;
    }
    return 0;
}

static int is_asar_member(const et_member *m) {
    return m->archive != ET_NONE || m->kind == MW_ASAR ||
           m->unpacked || m->twin != ET_NONE || m->source != ET_NONE ||
           has_asar_segment(m->path);
}

static int has_suffix_ci(const char *s, const char *sfx) {
    size_t sl = strlen(s), xl = strlen(sfx);
    return sl >= xl && ascii_mem_eq_ci(s + sl - xl, sfx, xl);
}

static int is_relative_dot_spec(const char *s) {
    return (s[0] == '.' && (s[1] == '/' || s[1] == '\0')) ||
           (s[0] == '.' && s[1] == '.' && (s[2] == '/' || s[2] == '\0'));
}

static int is_non_js_cjs_ext(const char *p) {
    return has_suffix_ci(p, ".mjs") ||
           has_suffix_ci(p, ".json") ||
           has_suffix_ci(p, ".node");
}

/* Split and normalize REL on top of BASE into OUT. Rejects ".." that would
 * climb above BASE (or root when BASE is NULL), trailing "/", overflow, or
 * invalid bytes. Returns 0 on success, -1 on refusal. */
static int normalize_join(const char *base, const char *rel, char out[ER_PATH_MAX]) {
    const char *parts[256];
    size_t lens[256], nparts = 0, base_depth = 0;
    size_t pos = 0;
    const char *s;

    if (!rel || !rel[0] || has_unverified_url_chars(rel)) return -1;
    if (rel[strlen(rel) - 1] == '/') return -1;

    if (base && base[0]) {
        if (base[0] == '/' || has_unverified_url_chars(base)) return -1;
        for (s = base; *s; ) {
            const char *end;
            size_t len;
            while (*s == '/') s++;
            if (!*s) break;
            end = s;
            while (*end && *end != '/') end++;
            len = (size_t)(end - s);
            if (len == 1 && s[0] == '.') {
                /* skip */
            } else if (len == 2 && s[0] == '.' && s[1] == '.') {
                if (nparts == 0) return -1;
                nparts--;
            } else {
                if (nparts == sizeof parts / sizeof parts[0]) return -1;
                parts[nparts] = s;
                lens[nparts] = len;
                nparts++;
            }
            s = end;
        }
        base_depth = nparts;
    }

    for (s = rel; *s; ) {
        const char *end;
        size_t len;
        while (*s == '/') s++;
        if (!*s) break;
        end = s;
        while (*end && *end != '/') end++;
        len = (size_t)(end - s);
        if (len == 1 && s[0] == '.') {
            /* skip */
        } else if (len == 2 && s[0] == '.' && s[1] == '.') {
            if (nparts <= base_depth) return -1;
            nparts--;
        } else {
            if (nparts == sizeof parts / sizeof parts[0]) return -1;
            parts[nparts] = s;
            lens[nparts] = len;
            nparts++;
        }
        s = end;
    }
    if (nparts == 0) return -1;
    for (size_t i = 0; i < nparts; i++) {
        if (pos + (i ? 1 : 0) + lens[i] + 1 > ER_PATH_MAX) return -1;
        if (i) out[pos++] = '/';
        memcpy(out + pos, parts[i], lens[i]);
        pos += lens[i];
    }
    out[pos] = '\0';
    return 0;
}

static void find_matches(const et_tree *t, const char *path,
                         size_t *exact, size_t *ci_first, size_t *ci_count) {
    *exact = ET_NONE;
    *ci_first = ET_NONE;
    *ci_count = 0;
    for (size_t i = 0; i < t->n; i++) {
        const et_member *m = &t->m[i];
        if (!m->path || !m->path[0] || m->removed) continue;
        if (strcmp(m->path, path) == 0) {
            if (*exact == ET_NONE) *exact = i;
        }
        if (ascii_eq_ci(m->path, path)) {
            if (*ci_first == ET_NONE) *ci_first = i;
            (*ci_count)++;
        }
    }
}

/* Refuse if any directory prefix of PATH is a symlink (unmeasured in 52947066824). */
static int has_symlink_ancestor(const et_tree *t, const er_profile *p,
                                const char *path) {
    char prefix[ER_PATH_MAX];
    size_t len = strlen(path);
    if (len >= sizeof prefix) return 1;
    for (size_t i = 0; i < len; i++) {
        if (path[i] != '/') continue;
        memcpy(prefix, path, i);
        prefix[i] = '\0';
        for (size_t j = 0; j < t->n; j++) {
            const et_member *m = &t->m[j];
            if (!m->path || !m->path[0] || m->removed || m->kind != MW_LINK)
                continue;
            if (strcmp(m->path, prefix) == 0) return 1;
            if ((p->cross_host || p->fs_case != ER_CASE_SENSITIVE) &&
                ascii_eq_ci(m->path, prefix))
                return 1;
        }
    }
    return 0;
}

static void set_res(er_result *out, er_status status, size_t member,
                    const char *rule_id, const char *reason) {
    out->status = status;
    out->bytes_member = member;
    out->rule_id = rule_id;
    out->reason = reason;
}

static int select_member_checked(const et_tree *t, const er_profile *p,
                                 const char *path, int is_rel_loadfile,
                                 int is_symlink_target, er_result *out,
                                 size_t *out_idx) {
    size_t exact, ci_first, ci_count;

    if (has_unverified_url_chars(path)) {
        set_res(out, ER_UNVERIFIED, ET_NONE, "unverified-query-fragment-csp",
                "Target path contains unverified URL, control, or non-ASCII characters.");
        return 0;
    }
    if (has_asar_segment(path)) {
        set_res(out, ER_UNVERIFIED, ET_NONE, "unverified-asar-unpacked",
                "ASAR and .asar.unpacked resolution is unverified.");
        return 0;
    }
    if (has_symlink_ancestor(t, p, path)) {
        set_res(out, ER_UNVERIFIED, ET_NONE, "loadfile-symlink-url",
                "Intermediate directory symlink resolution is unverified.");
        return 0;
    }

    find_matches(t, path, &exact, &ci_first, &ci_count);
    if (exact != ET_NONE && ci_count > 1 &&
        (p->cross_host || p->fs_case != ER_CASE_SENSITIVE)) {
        out->quirks |= ER_QUIRK_CROSS_HOST_CASE_AMBIGUOUS;
        set_res(out, ER_AMBIGUOUS, ET_NONE, "case-folding-divergence",
                "Multiple case-colliding entries under cross-host or case-insensitive rules.");
        return 0;
    }
    if (exact == ET_NONE) {
        if (ci_count == 0) {
            set_res(out, ER_MISSING, ET_NONE,
                    is_symlink_target ? "loadfile-symlink-url"
                    : (is_rel_loadfile ? "loadfile-relative-app-path" : NULL),
                    is_symlink_target ? "Symlink target is missing."
                    : (is_rel_loadfile
                           ? "Relative loadFile target missing under app.getAppPath()."
                           : "Target not found in tree."));
            return 0;
        }
        if (p->fs_case == ER_CASE_SENSITIVE && !p->cross_host) {
            set_res(out, ER_MISSING, ET_NONE, "case-folding-divergence",
                    "Case-variant entry does not match on case-sensitive Linux.");
            return 0;
        }
        if (p->fs_case == ER_CASE_INSENSITIVE && !p->cross_host && ci_count == 1) {
            *out_idx = ci_first;
            return 1;
        }
        out->quirks |= ER_QUIRK_CROSS_HOST_CASE_AMBIGUOUS;
        set_res(out, ER_AMBIGUOUS, ET_NONE, "case-folding-divergence",
                "Case-variant entry diverges between Linux and macOS; stays ambiguous.");
        return 0;
    }
    *out_idx = exact;
    return 1;
}

static void resolve_member_target(const et_tree *t, const er_profile *p,
                                  const char *declared, int is_rel_loadfile,
                                  int allow_symlink, er_result *out) {
    size_t idx = ET_NONE;
    const et_member *m;

    if (!select_member_checked(t, p, declared, is_rel_loadfile, 0, out, &idx))
        return;

    if (is_rel_loadfile) {
        set_res(out, ER_UNVERIFIED, ET_NONE, "unverified-loadfile-rel-exists",
                "Existing relative loadFile target under app.getAppPath() is unverified.");
        return;
    }

    m = &t->m[idx];
    if (is_asar_member(m)) {
        set_res(out, ER_UNVERIFIED, ET_NONE, "unverified-asar-unpacked",
                "ASAR and .asar.unpacked resolution is unverified.");
        return;
    }
    if (m->problem || m->removed) {
        set_res(out, ER_UNVERIFIED, ET_NONE, NULL,
                "Matched member is unreadable or removed.");
        return;
    }
    if (m->kind == MW_LINK) {
        size_t tgt_idx = ET_NONE;
        const et_member *tm;
        if (!allow_symlink) {
            set_res(out, ER_UNVERIFIED, ET_NONE, "loadfile-symlink-url",
                    "Symlink resolution for this loader kind is unverified.");
            return;
        }
        if (!m->target || !m->target[0]) {
            set_res(out, ER_UNVERIFIED, ET_NONE, "loadfile-symlink-url",
                    "Symlink target escapes root.");
            return;
        }
        out->followed_symlink = 1;
        /* Only a single symlink hop was measured (alias.html -> here.html). */
        if (!select_member_checked(t, p, m->target, 0, 1, out, &tgt_idx))
            return;
        tm = &t->m[tgt_idx];
        if (is_asar_member(tm)) {
            set_res(out, ER_UNVERIFIED, ET_NONE, "unverified-asar-unpacked",
                    "Symlink target lies inside ASAR or .asar.unpacked.");
            return;
        }
        if (tm->problem || tm->removed) {
            set_res(out, ER_UNVERIFIED, ET_NONE, "loadfile-symlink-url",
                    "Symlink target is unreadable or removed.");
            return;
        }
        if (tm->kind == MW_LINK) {
            set_res(out, ER_UNVERIFIED, ET_NONE, "loadfile-symlink-url",
                    "Multi-hop symlink chain or cycle is unverified.");
            return;
        }
        if (tm->kind == MW_DIR) {
            set_res(out, ER_UNVERIFIED, ET_NONE, "loadfile-symlink-url",
                    "Symlink target is a directory (unverified).");
            return;
        }
        set_res(out, ER_RESOLVED, tgt_idx, "loadfile-symlink-url",
                "Symlink URL preserved while following target bytes.");
        return;
    }
    if (m->kind == MW_DIR) {
        set_res(out, ER_UNVERIFIED, ET_NONE, NULL,
                "Directory target resolution is unverified.");
        return;
    }
    set_res(out, ER_RESOLVED, idx, NULL, "Exact retained member matched.");
}

static void resolve_cjs_direct(const et_tree *t, const er_profile *p,
                               er_result *out) {
    char cand[ER_PATH_MAX];
    size_t len;

    if (has_asar_segment(out->declared_path)) {
        set_res(out, ER_UNVERIFIED, ET_NONE, "unverified-asar-unpacked",
                "ASAR and .asar.unpacked resolution is unverified.");
        return;
    }
    if (is_non_js_cjs_ext(out->declared_path)) {
        set_res(out, ER_UNVERIFIED, ET_NONE, NULL,
                "Non-JS/CJS target (.mjs/.json/.node) is unverified.");
        return;
    }
    resolve_member_target(t, p, out->declared_path, 0, 0, out);
    if (out->status == ER_MISSING &&
        !has_suffix_ci(out->declared_path, ".js") &&
        !has_suffix_ci(out->declared_path, ".cjs")) {
        len = strlen(out->declared_path);
        if (len + 4 <= sizeof cand) {
            er_result ext;
            memcpy(cand, out->declared_path, len);
            memcpy(cand + len, ".js", 4);
            memset(&ext, 0, sizeof ext);
            ext.quirks = out->quirks;
            memcpy(ext.declared_path, cand, len + 4);
            resolve_member_target(t, p, cand, 0, 0, &ext);
            if (ext.status != ER_MISSING) {
                *out = ext;
            }
        }
    }
}

static void resolve_cjs(const et_tree *t, const er_profile *p,
                        const er_request *req, er_result *out) {
    if (!is_relative_dot_spec(req->spec)) {
        set_res(out, ER_UNVERIFIED, ET_NONE,
                req->spec[0] == '/' ? NULL : "unverified-package-exports",
                req->spec[0] == '/'
                    ? "Absolute CJS specifier is unverified."
                    : "Bare specifier and package.json exports resolution is unverified.");
        return;
    }
    if (!req->base_dir || !req->base_dir[0]) {
        set_res(out, ER_UNVERIFIED, ET_NONE, NULL,
                "base_dir is required for relative CJS resolution.");
        return;
    }
    if (normalize_join(req->base_dir, req->spec, out->declared_path) != 0) {
        set_res(out, ER_UNVERIFIED, ET_NONE, NULL,
                "CJS path escapes base_dir or is malformed.");
        return;
    }
    resolve_cjs_direct(t, p, out);
    if (req->kind == ER_CJS_RESOLVE_PATHS_OPT && p->version == ER_VER_4) {
        out->quirks |= ER_QUIRK_RESOLVE_PATHS_OPT_FAILS_REL;
        if (out->status == ER_RESOLVED) {
            set_res(out, ER_RESOLVE_LOAD_MISMATCH, out->bytes_member,
                    "e4-cjs-resolve-paths-opt",
                    "Node 10 require.resolve(rel, {paths}) fails MODULE_NOT_FOUND while require() loads.");
        } else if (out->status == ER_MISSING) {
            set_res(out, ER_MISSING, ET_NONE, "e4-cjs-resolve-paths-opt",
                    "Missing under both require.resolve(rel, {paths}) and require().");
        }
    }
}

static int parse_file_url_path(const char *spec, const char **out_rel) {
    if (strncmp(spec, "file:///", 8) != 0) return -1;
    if (spec[8] == '/') return -1; /* reject file:////... */
    *out_rel = spec + 8;
    return 0;
}

int er_resolve(const et_tree *t, const er_profile *profile,
               const er_request *req, er_result *out) {
    er_profile def;
    const er_profile *p;
    const char *spec;

    if (!t || !req || !out) return EG_INVALID;
    memset(out, 0, sizeof *out);
    out->bytes_member = ET_NONE;
    def.version = ER_VER_OTHER;
    def.fs_case = ER_CASE_UNKNOWN;
    def.cross_host = 1;
    def.run_as_node = 0;
    p = profile ? profile : &def;
    out->quirks = er_profile_quirks(p);

    if (p->version != ER_VER_4 && p->version != ER_VER_28 && p->version != ER_VER_44) {
        set_res(out, ER_UNVERIFIED, ET_NONE, "unverified-other-versions",
                "Electron version is outside measured 4.0.0/28.3.3/44.12.2 matrix.");
        return EG_ACCEPT;
    }
    spec = req->spec;
    if (!spec || !spec[0]) {
        set_res(out, ER_UNVERIFIED, ET_NONE, NULL, "Empty specifier.");
        return EG_ACCEPT;
    }
    if (has_unverified_url_chars(spec)) {
        set_res(out, ER_UNVERIFIED, ET_NONE, "unverified-query-fragment-csp",
                "Query, fragment, percent-encoding, control, or non-ASCII byte is unverified.");
        return EG_ACCEPT;
    }

    switch (req->kind) {
    case ER_LOAD_FILE: {
        int is_rel = (spec[0] != '/');
        /* Rule 1: relative loadFile resolves against app.getAppPath(), never process.cwd(). */
        if (is_rel && (!req->app_path || !req->app_path[0])) {
            set_res(out, ER_UNVERIFIED, ET_NONE, "loadfile-relative-app-path",
                    "app.getAppPath() is required for relative loadFile.");
            return EG_ACCEPT;
        }
        if (normalize_join(is_rel ? req->app_path : NULL,
                           is_rel ? spec : spec + 1,
                           out->declared_path) != 0) {
            set_res(out, ER_UNVERIFIED, ET_NONE, NULL,
                    "loadFile path escapes app root or is malformed.");
            return EG_ACCEPT;
        }
        resolve_member_target(t, p, out->declared_path, is_rel, !is_rel, out);
        return EG_ACCEPT;
    }
    case ER_PRELOAD:
        /* Run 52947066824 measured only absolute .js preload paths without symlinks. */
        if (spec[0] != '/') {
            set_res(out, ER_UNVERIFIED, ET_NONE, NULL,
                    "Relative preload resolution is unverified.");
            return EG_ACCEPT;
        }
        if (normalize_join(NULL, spec + 1, out->declared_path) != 0) {
            set_res(out, ER_UNVERIFIED, ET_NONE, NULL,
                    "Preload path escapes app root or is malformed.");
            return EG_ACCEPT;
        }
        if (!has_suffix_ci(out->declared_path, ".js")) {
            set_res(out, ER_UNVERIFIED, ET_NONE, NULL,
                    "Non-.js preload extension is unverified.");
            return EG_ACCEPT;
        }
        resolve_member_target(t, p, out->declared_path, 0, 0, out);
        if (p->version == ER_VER_4) {
            out->quirks |= ER_QUIRK_NO_GLOBALTHIS | ER_QUIRK_PRELOAD_ERROR_SILENT;
            if (!out->rule_id) out->rule_id = "e4-chrome69-preload-quirks";
        }
        return EG_ACCEPT;
    case ER_CJS_REQUIRE:
    case ER_CJS_RESOLVE_PATHS_OPT:
        resolve_cjs(t, p, req, out);
        return EG_ACCEPT;
    case ER_ESM_IMPORT_META_RESOLVE:
        if (!p->run_as_node) {
            set_res(out, ER_UNVERIFIED, ET_NONE, "unverified-non-node-esm",
                    "Electron main/renderer ESM is unverified (probe used ELECTRON_RUN_AS_NODE=1).");
        } else if (p->version == ER_VER_4) {
            set_res(out, ER_UNVERIFIED, ET_NONE, "unverified-other-versions",
                    "ESM is unavailable on Electron 4.0.0 / Node 10.11.0.");
        } else if (p->version == ER_VER_28) {
            out->quirks |= ER_QUIRK_NO_IMPORT_META_RESOLVE;
            set_res(out, ER_UNVERIFIED, ET_NONE, "e28-no-import-meta-resolve",
                    "import.meta.resolve is unavailable unflagged on Node 18.18.2.");
        } else if (strncmp(spec, "file:", 5) == 0) {
            const char *url_rel = NULL;
            if (parse_file_url_path(spec, &url_rel) != 0 ||
                normalize_join(NULL, url_rel, out->declared_path) != 0) {
                set_res(out, ER_UNVERIFIED, ET_NONE, NULL,
                        "Malformed or non-local file:// URL path.");
            } else {
                out->quirks |= ER_QUIRK_IMPORT_META_RESOLVE_NONEXISTENT;
                set_res(out, ER_URL_ONLY_UNPROVEN, ET_NONE,
                        "e44-import-meta-resolve-url-only",
                        "import.meta.resolve returns file:// URLs for missing targets without load proof.");
            }
        } else if (!is_relative_dot_spec(spec)) {
            set_res(out, ER_UNVERIFIED, ET_NONE, "unverified-package-exports",
                    "Non-file URL or bare ESM specifier is unverified.");
        } else {
            out->quirks |= ER_QUIRK_IMPORT_META_RESOLVE_NONEXISTENT;
            set_res(out, ER_URL_ONLY_UNPROVEN, ET_NONE,
                    "e44-import-meta-resolve-url-only",
                    "import.meta.resolve returns file:// URLs for missing targets without load proof.");
        }
        return EG_ACCEPT;
    case ER_ESM_DYNAMIC_IMPORT: {
        const char *url_rel = NULL;
        if (!p->run_as_node) {
            set_res(out, ER_UNVERIFIED, ET_NONE, "unverified-non-node-esm",
                    "Electron main/renderer ESM is unverified (probe used ELECTRON_RUN_AS_NODE=1).");
            return EG_ACCEPT;
        }
        if (p->version == ER_VER_4) {
            set_res(out, ER_UNVERIFIED, ET_NONE, "unverified-other-versions",
                    "ESM dynamic import is unavailable on Electron 4.0.0 / Node 10.11.0.");
            return EG_ACCEPT;
        }
        if (strncmp(spec, "file:", 5) == 0) {
            if (parse_file_url_path(spec, &url_rel) != 0 ||
                normalize_join(NULL, url_rel, out->declared_path) != 0) {
                set_res(out, ER_UNVERIFIED, ET_NONE, NULL,
                        "Malformed or non-local file:// URL path.");
                return EG_ACCEPT;
            }
        } else if (is_relative_dot_spec(spec)) {
            if (!req->base_dir || !req->base_dir[0]) {
                set_res(out, ER_UNVERIFIED, ET_NONE, NULL,
                        "base_dir is required for relative ESM import.");
                return EG_ACCEPT;
            }
            if (normalize_join(req->base_dir, spec, out->declared_path) != 0) {
                set_res(out, ER_UNVERIFIED, ET_NONE, NULL,
                        "ESM path escapes base_dir or is malformed.");
                return EG_ACCEPT;
            }
        } else {
            set_res(out, ER_UNVERIFIED, ET_NONE, "unverified-package-exports",
                    "Non-file URL or bare ESM specifier is unverified.");
            return EG_ACCEPT;
        }
        /* Check ASAR and symlink-ancestor guards BEFORE extension miss. */
        if (has_asar_segment(out->declared_path)) {
            set_res(out, ER_UNVERIFIED, ET_NONE, "unverified-asar-unpacked",
                    "ASAR and .asar.unpacked resolution is unverified.");
            return EG_ACCEPT;
        }
        if (has_symlink_ancestor(t, p, out->declared_path)) {
            set_res(out, ER_UNVERIFIED, ET_NONE, "loadfile-symlink-url",
                    "Intermediate directory symlink resolution is unverified.");
            return EG_ACCEPT;
        }
        if (has_suffix_ci(out->declared_path, ".cjs") ||
            has_suffix_ci(out->declared_path, ".json") ||
            has_suffix_ci(out->declared_path, ".node")) {
            set_res(out, ER_UNVERIFIED, ET_NONE, NULL,
                    "Non-.mjs/.js dynamic ESM target is unverified.");
            return EG_ACCEPT;
        }
        if (!has_suffix_ci(out->declared_path, ".mjs") &&
            !has_suffix_ci(out->declared_path, ".js")) {
            /* Match 52947066824: ./noext fails ERR_MODULE_NOT_FOUND without .js fallback. */
            set_res(out, ER_MISSING, ET_NONE, NULL,
                    "ESM import does not add extensions (ERR_MODULE_NOT_FOUND).");
            return EG_ACCEPT;
        }
        resolve_member_target(t, p, out->declared_path, 0, 0, out);
        return EG_ACCEPT;
    }
    }
    return EG_INVALID;
}

int er_record_fact(eg_graph *g, size_t source, const ej_loaded *bytes,
                   size_t start, size_t end, eg_call call,
                   const char *spec, const er_result *r, int qualified) {
    eg_candidate cand;
    eg_fact fact;

    if (!g || !bytes || !spec || !r) return EG_INVALID;
    memset(&cand, 0, sizeof cand);
    cand.specifier = spec;
    if (r->status == ER_RESOLVED && r->bytes_member != ET_NONE && qualified) {
        cand.binding = EG_BIND_MEMBER;
        cand.member = r->bytes_member;
    } else {
        cand.binding = EG_BIND_UNKNOWN;
        cand.member = ET_NONE;
    }
    memset(&fact, 0, sizeof fact);
    fact.start = start;
    fact.end = end;
    fact.call = call;
    fact.candidate = &cand;
    fact.n = 1;
    /* Pass qualified=1 to eg_add_fact so the conservative EG_BIND_UNKNOWN edge
     * is actually recorded (and keeps edges_complete=0, graph_incomplete=1). */
    return eg_add_fact(g, source, bytes, &fact, 1);
}
