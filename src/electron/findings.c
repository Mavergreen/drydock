#include "electron/findings.h"
#include "electron/content_internal.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define OPAQUE "cap:opaque-electron-use"
static const char *const contexts[] = {"main", "node", "preload", "renderer", "service-worker", "utility", "worker"};
enum { NCTX = sizeof contexts / sizeof *contexts, ID_SIZE = 129 };

typedef struct owner {
    const char *name;
    const struct owner *parent;
    unsigned mask;
    int bare;
    const char *own[NCTX];
} owner;
typedef struct {
    const char *id;
    char name[ID_SIZE];
    const owner *holder;
    const char *target;
    const json_t *via;
    char target_sep;
    int event, context;
    char sep;
} member;
struct efi_index {
    owner *owners;
    member *members;
    size_t nowners, nmembers;
};

static int context_id(const char *s) {
    for (int i = 0; i < NCTX; i++) if (s && !strcmp(s, contexts[i])) return i;
    return -1;
}

static int by_owner(const void *a, const void *b) {
    return strcmp(((const owner *)a)->name, ((const owner *)b)->name);
}

static owner *lookup(const efi_index *x, const char *name) {
    owner key = {.name = name};
    return bsearch(&key, x->owners, x->nowners, sizeof *x->owners, by_owner);
}

static int by_member(const void *a, const void *b) {
    const member *p = a, *q = b;
    int cmp = strcmp(p->name, q->name);
    return cmp ? cmp : strcmp(p->id, q->id);
}

void efi_free(efi_index *x) {
    if (!x) return;
    free(x->owners);
    free(x->members);
    free(x);
}

static int add_id(efi_index *x, const char *id) {
    int event = !strncmp(id, "event:", 6);
    char text[ID_SIZE], *suffix, *name;
    if (!strncmp(id, "cap:", 4)) return 0;
    if ((!event && strncmp(id, "api:", 4)) || strlen(id) >= sizeof text) return 1;
    strcpy(text, id + (event ? 6 : 4));
    suffix = strchr(text, '@');
    if (suffix) *suffix++ = 0;
    name = strpbrk(text, ".#");
    char sep = name ? *name : 0;
    if (name) *name++ = 0;
    owner *o = lookup(x, text);
    if (!o) return 1;
    int c = suffix ? context_id(suffix) : o->bare;
    if (c < 0 || !(o->mask & (1u << c))) return 1;
    if (!name) {
        if (event || o->own[c]) return 1;
        o->own[c] = id;
    } else {
        member *m = &x->members[x->nmembers++];
        m->id = id;
        m->holder = o;
        m->sep = sep;
        m->event = event;
        m->context = c;
        strcpy(m->name, name);
    }
    return 0;
}

/* The pinned aliases are ordered by surface, without the api: prefix
 * or the context suffix. A surface can occur in several contexts. */
static int bind_aliases(efi_index *x, const json_t *doc) {
    json_t *rows = json_object_get(doc, "aliases"), *row;
    if (!json_is_array(rows)) return 1;
    size_t i;
    const char *previous = NULL;
    json_array_foreach(rows, i, row) {
        const char *from = json_string_value(json_object_get(row, "from"));
        const char *to = json_string_value(json_object_get(row, "to"));
        json_t *via = json_object_get(row, "via"), *op;
        if (!from || !*from || (previous && strcmp(previous, from) >= 0) ||
            !to || !lookup(x, to) || !json_array_size(via)) return 1;
        previous = from;
        size_t j;
        json_array_foreach(via, j, op) {
            const char *s = json_string_value(op);
            if (!s || (strcmp(s, "property") && strcmp(s, "call") && strcmp(s, "await")
                       && strcmp(s, "each") && strcmp(s, "class"))) return 1;
        }
    }
    for (i = 0; i < x->nmembers; i++) {
        member *m = &x->members[i];
        if (m->event) continue;
        char surface[ID_SIZE];
        strcpy(surface, m->id + 4);
        surface[strcspn(surface, "@")] = 0;
        size_t lo = 0, hi = json_array_size(rows);
        while (lo < hi) {
            size_t mid = lo + (hi - lo) / 2;
            row = json_array_get(rows, mid);
            int cmp = strcmp(surface, json_string_value(json_object_get(row, "from")));
            if (!cmp) {
                m->target = json_string_value(json_object_get(row, "to"));
                m->via = json_object_get(row, "via");
                int klass = !strcmp(json_string_value(json_array_get(m->via, 0)), "class");
                m->target_sep = klass || (m->target[0] >= 'a' && m->target[0] <= 'z') ? '.' : '#';
                break;
            }
            if (cmp < 0) hi = mid;
            else lo = mid + 1;
        }
    }
    return 0;
}

int efi_open(const ec_content *content, const char *version, efi_index **out) {
    *out = NULL;
    if (ec_inventory_lookup(content, version, OPAQUE) <= EC_INV_ABSENT) return 1;
    const json_t *doc = ec_inventory_json(content);
    json_t *owners = json_object_get(doc, "owners"), *entries = json_object_get(doc, "entries"), *v;
    size_t i;
    if (!json_array_size(owners)) return 1;
    efi_index *x = calloc(1, sizeof *x);
    if (!x) return -1;
    x->nowners = json_array_size(owners);
    x->owners = calloc(x->nowners, sizeof *x->owners);
    x->members = calloc(json_array_size(entries), sizeof *x->members);
    if (!x->owners || !x->members) { efi_free(x); return -1; }
    json_array_foreach(owners, i, v) {
        owner *o = &x->owners[i];
        json_t *list = json_object_get(v, "contexts"), *item;
        size_t j;
        o->name = json_string_value(json_object_get(v, "name"));
        if (!o->name || !*o->name || (i && strcmp(x->owners[i-1].name, o->name) >= 0)) goto invalid;
        json_array_foreach(list, j, item) {
            int c = context_id(json_string_value(item));
            if (c < 0) goto invalid;
            o->mask |= 1u << c;
        }
        item = json_object_get(v, "bare_context");
        o->bare = context_id(json_string_value(item));
        if (!o->mask || (!json_is_null(item) && (o->bare < 0 || !(o->mask & (1u << o->bare))))) goto invalid;
    }
    json_array_foreach(owners, i, v) {
        json_t *base = json_object_get(v, "extends");
        if (json_is_null(base)) continue;
        if (!json_is_string(base) || !(x->owners[i].parent = lookup(x, json_string_value(base)))) goto invalid;
        size_t depth = 0;
        for (const owner *p = &x->owners[i]; p; p = p->parent)
            if (++depth > x->nowners) goto invalid;
    }
    json_array_foreach(entries, i, v) {
        const char *id = json_string_value(json_object_get(v, "id"));
        if (ec_inventory_lookup(content, version, id) > EC_INV_ABSENT && add_id(x, id)) goto invalid;
    }
    if (bind_aliases(x, ec_aliases_json(content))) goto invalid;
    qsort(x->members, x->nmembers, sizeof *x->members, by_member);
    *out = x;
    return 0;
invalid:
    efi_free(x);
    return 1;
}

/* The matching name occupies one contiguous slice in id order. */
static size_t first_bytes(const efi_index *x, const char *name, size_t len) {
    size_t lo = 0, hi = x->nmembers;
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        const char *key = x->members[mid].name;
        size_t n = strlen(key);
        int cmp = memcmp(key, name, n < len ? n : len);
        if (cmp < 0 || (!cmp && n < len)) lo = mid + 1;
        else hi = mid;
    }
    return lo;
}

static size_t first_named(const efi_index *x, const char *name) {
    return first_bytes(x, name, strlen(name));
}

int efi_event_listed(const efi_index *x, const char *who, const char *bytes, size_t length) {
    if (!x || !who || !*who || !bytes || !length) return 0;
    const owner *o = lookup(x, who);
    if (!o) return 0;
    char sep = *who >= 'A' && *who <= 'Z' ? '#' : '.';
    for (size_t i = first_bytes(x, bytes, length); i < x->nmembers; i++) {
        const member *m = &x->members[i];
        if (strlen(m->name) != length || memcmp(m->name, bytes, length)) break;
        if (!m->event || m->sep != sep) continue;
        for (const owner *p = o; p; p = sep == '#' ? p->parent : NULL)
            if (m->holder == p) return 1;
    }
    return 0;
}

efi_step efi_follow(const efi_index *x, const char *context, const char *who,
                    const char *name, const char *const *via, size_t count) {
    efi_step result = {NULL, NULL, 0};
    int c = context_id(context);
    if (!x || !who || !name || c < 0 || (*name != '.' && *name != '#')) return result;
    char sep = *name++;
    size_t first = first_named(x, name);
    for (const owner *p = lookup(x, who); p; p = sep == '#' ? p->parent : NULL) {
        for (size_t i = first; i < x->nmembers; i++) {
            const member *m = &x->members[i];
            if (strcmp(m->name, name)) break;
            if (m->holder != p || m->event || m->context != c || m->sep != sep) continue;
            /* F1 stops at remote for a module reached through it. Class
             * instances returned by remote methods are separate aliases. */
            if (!strcmp(who, "remote") && m->target && m->target[0] >= 'a' && m->target[0] <= 'z') {
                result.id = p->own[c];
                return result;
            }
            result.id = m->id;
            if (!m->via || !via || count != json_array_size(m->via)) return result;
            for (size_t j = 0; j < count; j++)
                if (!via[j] || strcmp(via[j], json_string_value(json_array_get(m->via, j)))) return result;
            result.target = m->target;
            result.sep = m->target_sep;
            return result;
        }
    }
    return result;
}

static int by_text(const void *a, const void *b) {
    return strcmp(*(const char *const *)a, *(const char *const *)b);
}

static json_t *candidates(json_t *ids, const char *key, const char *name) {
    if (!json_array_size(ids)) return ids;
    json_t *out = json_pack("[{s:O,s:s?}]", "candidates", ids, key, name);
    json_decref(ids);
    return out;
}

static json_t *findings(const efi_index *x, const char *who, const char *name,
                        int event, const char *const *ctx, size_t count, int direct) {
    const char *key = event ? "event" : "member";
    unsigned mask = 0;
    int order[NCTX], n = 0;
    if (!x || (count && !ctx) || (event != 0 && event != 1)) return NULL;
    for (size_t i = 0; i < count; i++) {
        int c = context_id(ctx[i]);
        if (c < 0) return NULL;
        if (!(mask & (1u << c))) order[n++] = c;
        mask |= 1u << c;
    }
    char sep = 0;
    if (who && name) {
        if (event) sep = *who >= 'A' && *who <= 'Z' ? '#' : '.';
        else {
            sep = *name++;
            if (sep != '.' && sep != '#') return NULL;
        }
    }
    if (!who && !name) return json_pack("[{s:s,s:b}]", "id", OPAQUE, "resolved", 0);
    size_t begin = name ? first_named(x, name) : x->nmembers, end = begin;
    while (end < x->nmembers && !strcmp(x->members[end].name, name)) end++;
    json_t *out = json_array();
    if (!out) return NULL;
    if (!who) {
        for (size_t i = begin; i < end; i++) {
            const member *m = &x->members[i];
            if (event == m->event && (!mask || (mask & (1u << m->context))))
                if (json_array_append_new(out, json_string(m->id))) goto fail;
        }
        return candidates(out, key, name);
    }

    const owner *o = lookup(x, who);
    const char *own[NCTX], *found[NCTX] = {0};
    size_t nown = 0;
    for (int c = 0; o && c < NCTX; c++)
        if (o->own[c]) own[nown++] = o->own[c];
    if (!nown) {
        json_decref(out);
        return json_pack("[{s:s,s:s?,s:b}]", "id", OPAQUE, key, name, "resolved", 0);
    }
    qsort(own, nown, sizeof *own, by_text);
    if (direct) memcpy(found, o->own, sizeof found);
    for (const owner *p = o; p; p = sep == '#' ? p->parent : NULL) {
        for (size_t i = begin; i < end; i++) {
            const member *m = &x->members[i];
            if (m->holder == p && m->event == event && m->sep == sep && !found[m->context])
                found[m->context] = m->id;
        }
    }
    if (!n) {
        const char *ids[NCTX];
        size_t used = 0;
        for (int c = 0; c < NCTX; c++) if (found[c]) ids[used++] = found[c];
        if (used) qsort(ids, used, sizeof *ids, by_text);
        for (size_t i = 0; i < (used ? used : nown); i++)
            if (json_array_append_new(out, json_string(used ? ids[i] : own[i]))) goto fail;
        return candidates(out, key, name);
    }
    const char *sent[NCTX];
    for (int i = 0; i < n; i++) {
        int c = order[i];
        const char *id = found[c] ? found[c] : o->own[c] ? o->own[c] : own[0];
        sent[i] = id;
        int j = 0;
        while (j < i && (sent[j] != id || !!found[order[j]] != !!found[c])) j++;
        if (j == i && json_array_append_new(out, json_pack("{s:s,s:b}", "id", id, "resolved", !!found[c]))) goto fail;
    }
    return out;
fail:
    json_decref(out);
    return NULL;
}

json_t *efi_findings(const efi_index *x, const char *who, const char *name,
                     int event, const char *const *ctx, size_t count) {
    return findings(x, who, name, event, ctx, count, 0);
}

json_t *efi_owner_findings(const efi_index *x, const char *who,
                           const char *const *ctx, size_t count) {
    return findings(x, who, NULL, 0, ctx, count, 1);
}
