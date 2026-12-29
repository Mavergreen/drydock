/* addon.c -- imports and registration of one x86_64 native image. */
#define _XOPEN_SOURCE 700
#define _DARWIN_C_SOURCE
#include "electron/addon.h"

#include "exports.h"
#include "image.h"
#include "imports.h"
#include "ordinals.h"

#include <mach-o/nlist.h>
#include <stdlib.h>
#include <string.h>

typedef struct { char *symbol, *install; int ordinal, weak; } en_bind;
typedef struct { en_bind *v; size_t n, cap; int oom; } en_binds;
typedef struct { int napi, modules, ambiguous, version, static_cxx; } en_register;

static char *en_copy(const char *s) {
    size_t n = strlen(s) + 1;
    char *v = malloc(n);
    if (v) memcpy(v, s, n);
    return v;
}

void en_free(en_addon *a) {
    if (!a) return;
    for (size_t i = 0; i < a->nrefused; i++) free(a->refused[i]);
    free(a->refused);
    free(a->why);
    memset(a, 0, sizeof *a);
}

static int en_reason(en_addon *a, en_kind kind, const char *why) {
    a->kind = kind;
    a->why = en_copy(why);
    return a->why ? 0 : -1;
}

static int en_refuse(en_addon *a, const char *symbol) {
    for (size_t i = 0; i < a->nrefused; i++) if (!strcmp(a->refused[i], symbol)) return 0;
    char **v = realloc(a->refused, (a->nrefused + 1) * sizeof *v);
    if (!v) return -1;
    a->refused = v;
    v[a->nrefused] = en_copy(symbol);
    if (!v[a->nrefused]) return -1;
    a->nrefused++;
    return 0;
}

static void en_bind_row(const mimp_row *r, void *ctx) {
    en_binds *b = ctx;
    if (b->oom) return;
    if (b->n == b->cap) {
        size_t cap = b->cap ? b->cap * 2 : 16;
        en_bind *v = realloc(b->v, cap * sizeof *v);
        if (!v) { b->oom = 1; return; }
        b->v = v; b->cap = cap;
    }
    en_bind x = { en_copy(r->symbol), en_copy(r->install_name), r->ordinal, r->weak };
    if (!x.symbol || !x.install) { free(x.symbol); free(x.install); b->oom = 1; return; }
    b->v[b->n++] = x;
}

static void en_binds_free(en_binds *b) {
    for (size_t i = 0; i < b->n; i++) { free(b->v[i].symbol); free(b->v[i].install); }
    free(b->v);
}

static void en_export_row(const mexp_row *r, void *ctx) {
    en_register *a = ctx;
    if (!strcmp(r->symbol, "_napi_register_module_v1")) a->napi = 1;
    if (!strcmp(r->symbol, "_node_api_module_get_api_version_v1")) a->version = 1;
    if (!strncmp(r->symbol, "__ZNSt3__1", 10)) a->static_cxx = 1;
    const char *prefix = "_node_register_module_v";
    size_t n = strlen(prefix);
    if (!strncmp(r->symbol, prefix, n)) {
        const char *p = r->symbol + n;
        unsigned v = 0;
        if (!*p) { a->ambiguous = 1; return; }
        for (; *p; p++) {
            if (*p < '0' || *p > '9' || v > 10000) { a->ambiguous = 1; return; }
            v = v * 10 + (unsigned)(*p - '0');
        }
        if (!v || (a->modules && a->modules != (int)v)) a->ambiguous = 1;
        else a->modules = (int)v;
    }
}

typedef struct { const char *symbol; int found; } en_want;
static void en_want_export(const mexp_row *r, void *ctx) {
    en_want *w = ctx;
    if (!strcmp(r->symbol, w->symbol)) w->found = 1;
}

typedef struct { const struct symtab_command *st; } en_symbols;
static int en_symtab_lc(const struct load_command *lc, void *ctx) {
    if (lc->cmd == LC_SYMTAB) ((en_symbols *)ctx)->st = (const struct symtab_command *)lc;
    return 0;
}

/* Export tries omit local definitions. A local libc++ symbol still proves
 * that the image carries a static C++ runtime. */
static int en_static_cxx(const uint8_t *thin, size_t n) {
    mi_image im;
    en_symbols s = { NULL };
    if (mi_wrap((uint8_t *)thin, n, &im)) return -1;
    mi_each_lc(&im, en_symtab_lc, &s);
    if (!s.st) return 0;
    const struct symtab_command *st = s.st;
    if ((uint64_t)st->symoff + (uint64_t)st->nsyms * sizeof(struct nlist_64) > n ||
        (uint64_t)st->stroff + st->strsize > n) return -1;
    for (uint32_t i = 0; i < st->nsyms; i++) {
        struct nlist_64 sym;
        memcpy(&sym, thin + st->symoff + (size_t)i * sizeof sym, sizeof sym);
        if ((sym.n_type & N_STAB) || (sym.n_type & N_TYPE) != N_SECT) continue;
        if (sym.n_un.n_strx >= st->strsize) return -1;
        const char *name = (const char *)thin + st->stroff + sym.n_un.n_strx;
        size_t left = st->strsize - sym.n_un.n_strx;
        const char *end = memchr(name, 0, left);
        if (!end) return -1;
        if ((size_t)(end - name) >= 10 && !memcmp(name, "__ZNSt3__1", 10)) return 1;
    }
    return 0;
}

/* 1 when a linked image exports SYMBOL, 0 when it does not, -1 when unreadable. */
static int en_link_has(const en_linked *l, const mld_exports *system, const char *symbol) {
    if (l->thin) {
        en_want w = { symbol, 0 };
        return mexp_report(l->thin, l->n, en_want_export, &w) == MEXP_OK ? w.found : -1;
    }
    const char *status = mld_symbol_status_in(system, l->install, symbol);
    if (!status || !strcmp(status, "not-floor")) return -1;
    return !strcmp(status, "present");
}

/* Whether the named library, or any linked library for a flat bind, supplies the symbol. */
static int en_from_link(const en_bind *b, const en_linked *linked, size_t nlinked,
                        const mld_exports *system) {
    if (b->ordinal != MO_ORD_FLAT) return 0;
    int uncertain = 0;
    for (size_t k = 0; k < nlinked; k++) {
        int status = en_link_has(&linked[k], system, b->symbol);
        if (status > 0) return 1;
        if (status < 0) uncertain = 1;
    }
    return uncertain ? -1 : 0;
}

/* The function's first bytes, from its symtab n_value and file-backed segment. */
static int en_function(const uint8_t *buf, size_t n, const char *name,
                       const uint8_t **body, size_t *left) {
    mi_image im;
    if (mi_wrap((uint8_t *)buf, n, &im)) return -1;
    struct symtab_command st;
    memset(&st, 0, sizeof st);
    size_t off = sizeof(struct mach_header_64), end = off + im.hdr->sizeofcmds;
    while (off < end) {
        struct load_command lc;
        memcpy(&lc, buf + off, sizeof lc);
        if (lc.cmd == LC_SYMTAB) memcpy(&st, buf + off, sizeof st);
        off += lc.cmdsize;
    }
    if (!st.cmd || (uint64_t)st.symoff + (uint64_t)st.nsyms * sizeof(struct nlist_64) > n ||
        (uint64_t)st.stroff + st.strsize > n) return 0;
    uint64_t addr = 0;
    for (uint32_t i = 0; i < st.nsyms; i++) {
        struct nlist_64 s;
        memcpy(&s, buf + st.symoff + (size_t)i * sizeof s, sizeof s);
        if (s.n_un.n_strx >= st.strsize || (s.n_type & N_TYPE) != N_SECT || (s.n_type & N_STAB)) continue;
        const char *str = (const char *)buf + st.stroff + s.n_un.n_strx;
        if (!memchr(str, 0, st.strsize - s.n_un.n_strx)) return -1;
        if (!strcmp(str, name)) { addr = s.n_value; break; }
    }
    if (!addr) return 0;
    off = sizeof(struct mach_header_64);
    while (off < end) {
        struct load_command lc;
        memcpy(&lc, buf + off, sizeof lc);
        if (lc.cmd == LC_SEGMENT_64) {
            struct segment_command_64 seg;
            memcpy(&seg, buf + off, sizeof seg);
            if (addr >= seg.vmaddr && addr - seg.vmaddr < seg.filesize) {
                uint64_t file = seg.fileoff + addr - seg.vmaddr;
                if (file >= n) return -1;
                *body = buf + (size_t)file;
                *left = n - (size_t)file;
                return 1;
            }
        }
        off += lc.cmdsize;
    }
    return 0;
}

static int en_constant(const uint8_t *b, size_t n, int *out) {
    size_t at = 0;
    if (n >= 11 && b[0] == 0x55 && b[1] == 0x48 && b[2] == 0x89 && b[3] == 0xe5 &&
        b[9] == 0x5d && b[10] == 0xc3) at = 4;
    else if (n < 6 || b[5] != 0xc3) return 0;
    if (b[at] != 0xb8) return 0;
    uint32_t v = (uint32_t)b[at+1] | (uint32_t)b[at+2] << 8 | (uint32_t)b[at+3] << 16 | (uint32_t)b[at+4] << 24;
    if (v > 2147483647u) return 0;
    *out = (int)v;
    return 1;
}

/* 1 for a system C++ runtime, 2 for libstdc++, 4 for libcxx22. */
static int en_cxx_install(const char *s) {
    const char *leaf = strrchr(s, '/');
    leaf = leaf ? leaf + 1 : s;
    if (!strcmp(s, "/usr/lib/libc++.1.dylib") || !strcmp(s, "/usr/lib/libc++abi.dylib")) return 1;
    if (!strcmp(s, "/usr/lib/libstdc++.6.dylib")) return 2;
    if (strstr(s, "/libcxx22/") && (!strcmp(leaf, "libc++.1.dylib") || !strcmp(leaf, "libc++abi.dylib"))) return 4;
    return 0;
}

int en_read(const ec_node *node, const ec_content *c, const uint8_t *thin, size_t n,
            const en_linked *linked, size_t nlinked, const mld_exports *system, en_addon *out) {
    if (!out) return -1;
    memset(out, 0, sizeof *out);
    if (!node || !c || !thin || !n || (nlinked && !linked))
        return en_reason(out, EN_UNREADABLE, "the Node or image is unavailable");
    en_register reg;
    en_binds binds;
    memset(&reg, 0, sizeof reg);
    memset(&binds, 0, sizeof binds);
    int rc = 0, cxx_bits = 0, old_register = 0, unread = 0;
    if (mexp_report(thin, n, en_export_row, &reg) != MEXP_OK ||
        mimp_report(thin, n, en_bind_row, &binds) != MIMP_OK) {
        rc = en_reason(out, EN_UNREADABLE, "the image's imports or exports cannot be read");
        goto done;
    }
    if (binds.oom) { rc = -1; goto done; }
    int static_cxx = en_static_cxx(thin, n);
    if (static_cxx < 0) {
        rc = en_reason(out, EN_UNREADABLE, "the image's symbol table cannot be read");
        goto done;
    }
    reg.static_cxx |= static_cxx;
    for (size_t i = 0; i < nlinked; i++) cxx_bits |= en_cxx_install(linked[i].install);
    if (reg.static_cxx) out->cxx = EN_CXX_STATIC;
    else if (cxx_bits == 1 || cxx_bits == 2) out->cxx = EN_CXX_SYSTEM;
    else if (cxx_bits == 4) out->cxx = EN_CXX_LIBCXX22;
    else if (cxx_bits) out->cxx = EN_CXX_SEVERAL;
    for (size_t i = 0; i < binds.n; i++) {
        const en_bind *b = &binds.v[i];
        if (!strcmp(b->symbol, "_dlopen") || !strcmp(b->symbol, "_dlsym")) out->imports_dlopen = 1;
        if (!strncmp(b->symbol, "_SecKeychain", 12) || !strncmp(b->symbol, "_SecItem", 8)) out->imports_keychain = 1;
        if (!strcmp(b->symbol, "-")) { unread = 1; continue; }
        if (b->ordinal >= 1 || b->ordinal == MO_ORD_SELF) continue;
        if (b->ordinal == MO_ORD_UNKNOWN || b->ordinal == 0) { unread = 1; continue; }
        int supplied = en_from_link(b, linked, nlinked, system);
        if (supplied > 0) continue;
        if (supplied < 0) { unread = 1; continue; }
        if (!strcmp(b->symbol, "_node_module_register")) old_register = 1;
        if (!ec_node_exports(c, node, b->symbol)) {
            if (!b->weak && en_refuse(out, b->symbol)) { rc = -1; goto done; }
        } else if (reg.napi && strncmp(b->symbol, "_napi_", 6) && strncmp(b->symbol, "_node_api_", 10) &&
                   en_refuse(out, b->symbol)) { rc = -1; goto done; }
    }
    out->registered = reg.napi || reg.modules || reg.ambiguous || old_register;
    if (unread) { rc = en_reason(out, EN_UNREADABLE, "an imported name cannot be placed"); goto done; }
    if (reg.ambiguous || (reg.napi && reg.modules)) {
        rc = en_reason(out, EN_REFUSED, "the image has conflicting registrations"); goto done;
    }
    if (!reg.napi && !reg.modules) {
        rc = en_reason(out, old_register ? EN_UNREADABLE : EN_NOT_ADDON,
                       old_register ? "the module version is only in registration data" : "the image has no addon registration");
        goto done;
    }
    if (reg.napi) {
        if (out->nrefused) { rc = en_reason(out, EN_REFUSED, "an N-API addon takes another or unavailable name"); goto done; }
        out->napi = 8;
        if (reg.version) {
            const uint8_t *body = NULL;
            size_t left = 0;
            int found = en_function(thin, n, "_node_api_module_get_api_version_v1", &body, &left);
            if (found != 1 || !en_constant(body, left, &out->napi)) {
                rc = en_reason(out, EN_UNREADABLE, "the API version function is not a readable constant"); goto done;
            }
        }
        out->kind = EN_NAPI;
    } else {
        out->modules = reg.modules;
        if (out->nrefused) { rc = en_reason(out, EN_REFUSED, "a module import is unavailable"); goto done; }
        out->kind = EN_MODULES;
    }
 done:
    en_binds_free(&binds);
    if (rc) en_free(out);
    return rc;
}
