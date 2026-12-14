#include "settings.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "bplist.h"
#include "defaults.h"
#include "xcconfig.h"

#define XS_MAX_DEPTH 256
/* Expansion frames on the C stack in all, a reference to a setting and a reference nested in a value each one: at
 * most a few hundred bytes a frame (no frame holds a message buffer), so the stack stays well under 1 MB. */
#define XS_MAX_FRAMES 1024

/* L_RULE: Xcode's rules that stand above every level, each reading the levels' value as $(inherited). */
enum { L_RULE, L_OPT, L_TARGET, L_TARGET_XC, L_PROJECT, L_PROJECT_XC, L_DEFAULT, L_BUILTIN, NLEVELS };

/* A rule applied to an assignment's expanded value (see rules()). */
enum { RULE_NONE, RULE_SEARCH_PATHS, RULE_COMPILER, RULE_VALID_ARCHS, RULE_ARCHS_STANDARD, RULE_UNOPTIMIZED,
       RULE_DEPLOYMENT };

typedef struct {
    const char *value;   /* NULL: needs the option `need` */
    const char *need;
    const char *origin;
    const char *spelled; /* NAME[cond]... as written */
    const char *ckey;    /* the conditions, canonical */
    int ncond, literal, ordered, rule, unmodelled;
} Asg;

typedef struct {
    const char *name;
    Asg *lv[NLEVELS];
    unsigned char shadows[NLEVELS];  /* the level also assigns it otherwise, under conditions that apply */
    char *memo[NLEVELS];
    size_t mlen[NLEVELS];
    unsigned depth[NLEVELS];
    unsigned char state[NLEVELS];    /* 0, 1 expanding, 2 done */
    const char *spliced[NLEVELS];    /* the setting a reference to which put a space, tab, quote or backslash in the
                                      * value, if one did; a kept reference (kKept) aside */
    const char *split_in[NLEVELS];   /* the first such reference that put more than spaces in, or not a whole word,
                                      * through an operator, or with a kept reference's space */
    unsigned char *kept[NLEVELS];    /* per byte of memo, 1 where a kept reference put it; NULL when none did */
    const char *kept_from[NLEVELS];  /* the kept reference that put a space or tab in the value, if one did */
    unsigned char own[NLEVELS];      /* the value is Xcode's own: a built-in, default or option, referring to such alone */
    int shown;
    int touched;                     /* a reference in the target's own levels names it */
    const char *refused;             /* not shown: why, when an option or the product type left it out */
    const char *croot;               /* the census's: the root of the refusal that refused it */
    const char *cond, *cond_origin;  /* the first assignment of it with a condition, applying or not, and where */
} Ent;

struct XSettings {
    Ent **slots;
    size_t cap, n;
    Ent **shown;
    size_t nshown;
    Ent **unresolved;
    size_t nunresolved;
    char **strs;
    size_t nstrs, capstrs;
    const char *xcode, *kind, *target;
    XSettingsOpts opts;
};

typedef struct {
    XSettings *s;
    const XSettingsOpts *o;
    const char *config, *sdk, *kind;
    char *why;
    size_t whysz;
    int failed, need_failed;
    size_t bytes, live, cap;
    struct { Ent *e; int lv; } stk[XS_MAX_DEPTH + 1];
    int sp, frames;
    const char **spliced;   /* the value being expanded's Ent.spliced */
    /* The census: where its lines are, the refusals added, the latest message, the frame a cycle begins at, and
     * whether a refusal stops the target. */
    XRefusals *census;
    const char *where, *msg;
    size_t nadded;
    int cycle_at, fatal;
} R;

typedef struct { char *s; size_t n, cap; unsigned char *m; /* per byte, kept; NULL when none is */ } Buf;

/* What a refusal is about: a setting being expanded (the stack says which), a setting named as the levels are read,
 * or the target as a whole, which stops the resolve. */
enum { F_EXPAND, F_SETTING, F_FATAL };

static void census(R *r, int kind, const char *key, char *msg);

static int vfail(R *r, int kind, const char *key, const char *fmt, va_list ap) {
    char *msg;
    if (r->failed) return -1;
    r->failed = 1;
    if (!r->census) {
        vsnprintf(r->why, r->whysz, fmt, ap);
        return -1;
    }
    if (!(msg = malloc(r->whysz ? r->whysz : 1))) {
        census(r, F_FATAL, "(memory)", NULL);
        return -1;
    }
    vsnprintf(msg, r->whysz ? r->whysz : 1, fmt, ap);
    census(r, kind, key, msg);
    return -1;
}

static int fail(R *r, const char *fmt, ...) {
    va_list ap;
    int rc;
    va_start(ap, fmt);
    rc = vfail(r, r->sp ? F_EXPAND : F_FATAL, "(target)", fmt, ap);
    va_end(ap);
    return rc;
}

static int fatal(R *r, const char *key, const char *fmt, ...) {
    va_list ap;
    int rc;
    va_start(ap, fmt);
    rc = vfail(r, F_FATAL, key, fmt, ap);
    va_end(ap);
    return rc;
}

static int oom(R *r) { return fatal(r, "(memory)", "out of memory"); }

static char *keep(R *r, char *s) {
    XSettings *x = r->s;
    if (!s) { oom(r); return NULL; }
    if (x->nstrs == x->capstrs) {
        size_t nc = x->capstrs ? x->capstrs * 2 : 64;
        char **m = realloc(x->strs, nc * sizeof *m);
        if (!m) { free(s); oom(r); return NULL; }
        x->strs = m;
        x->capstrs = nc;
    }
    return x->strs[x->nstrs++] = s;
}

static int is_name_char(char c) {
    return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_';
}

static char *dup_n(const char *s, size_t n) {
    char *d = malloc(n + 1);
    if (d) { memcpy(d, s, n); d[n] = 0; }
    return d;
}

static char *kdup(R *r, const char *s) { return keep(r, dup_n(s, strlen(s))); }

static Ent *ent(R *r, const char *name);

/* A frame's setting is one a level sets, whose refusal is the target's: needing an option not given, it is refused,
 * where a built-in or default would be left out (a rule stands for the level below it that sets the setting). */
static int project_set(const Ent *e, int lv) {
    int set = lv;
    if (lv == L_RULE)
        for (set = L_RULE + 1; set < NLEVELS && !e->lv[set]; set++) {}
    return set < L_DEFAULT && set != L_OPT;
}

static void mark(R *r, Ent *e, const char *root, const char *why, int dependant) {
    if (e->croot) return;
    e->croot = root;
    e->refused = why;
    if (dependant && xr_note_dependant(r->census, root, e->name)) r->fatal = 1;
}

/* The census's refusal MSG (malloc'd, taken; NULL out of memory) of KIND about KEY: added rooted at the setting it is
 * about, which is refused, with the settings referring to it, while a built-in or default needing an option not given
 * is left out, as without the census. */
static void census(R *r, int kind, const char *key, char *msg) {
    Ent *root = NULL;
    int k = 0, i;
    if (!msg || !keep(r, msg)) {
        r->fatal = 1;
        if (!r->nadded++) snprintf(r->why, r->whysz, "out of memory");
        (void)xr_add(r->census, r->where, NULL, "(memory)", "out of memory");
        return;
    }
    r->msg = msg;
    if (kind == F_EXPAND && r->sp) {
        if (r->need_failed) {
            if (!project_set(r->stk[0].e, r->stk[0].lv)) return;
            for (k = r->sp - 1; k > 0 && !project_set(r->stk[k].e, r->stk[k].lv); k--) {}
        } else k = r->cycle_at >= 0 ? r->cycle_at : r->sp - 1;
        root = r->stk[k].e;
        key = root->name;
    } else if (kind != F_SETTING) r->fatal = 1;
    if (!r->nadded++) snprintf(r->why, r->whysz, "%s", msg);
    if (xr_add(r->census, r->where, NULL, key, msg)) { r->fatal = 1; return; }
    if (kind == F_SETTING) {
        const char *p = key;
        while (is_name_char(*p)) p++;
        if (!*p && *key && !(*key >= '0' && *key <= '9')) {
            if (!(root = ent(r, key))) r->fatal = 1;
            else mark(r, root, root->name, msg, 0);
        }
        return;
    }
    if (!root) return;
    mark(r, root, root->name, msg, 0);
    if (r->cycle_at >= 0)
        for (i = k + 1; i < r->sp; i++) mark(r, r->stk[i].e, root->name, msg, 0);
    for (i = k - 1; i >= 0; i--)
        if (r->stk[i].e != root) mark(r, r->stk[i].e, root->name, msg, 1);
}

/* A reference reaching E, which the census refused: the settings referring to it are refused through its root. */
static int through(R *r, const Ent *e) {
    int i;
    if (r->failed) return -1;
    r->failed = 1;
    for (i = r->sp - 1; i >= 0; i--) mark(r, r->stk[i].e, e->croot, e->refused, 1);
    return -1;
}

/* A refusal about the setting SPELLED names (NAME[cond]...): -1 without the census, or 1, the census having it, the
 * setting refused and the level's assignment left out. */
static int refuse_key(R *r, const char *spelled, const char *fmt, ...) {
    va_list ap;
    const char *p = spelled;
    char *name;
    int rc;
    while (is_name_char(*p)) p++;
    if (!r->census) name = NULL;
    else if (!(name = keep(r, dup_n(spelled, (size_t)(p - spelled)))) || !*name) name = (char *)spelled;
    va_start(ap, fmt);
    rc = vfail(r, F_SETTING, name, fmt, ap);
    va_end(ap);
    if (!r->census || r->fatal) return rc;
    r->failed = 0;
    return 1;
}

static char *kfmt(R *r, const char *fmt, ...) {
    va_list ap;
    int n;
    char *s;
    va_start(ap, fmt);
    n = vsnprintf(NULL, 0, fmt, ap);
    va_end(ap);
    if (n < 0 || !(s = malloc((size_t)n + 1))) { oom(r); return NULL; }
    va_start(ap, fmt);
    vsnprintf(s, (size_t)n + 1, fmt, ap);
    va_end(ap);
    return keep(r, s);
}

static size_t hash(const char *s) {
    size_t h = 2166136261u;
    for (; *s; s++) h = (h ^ (unsigned char)*s) * 16777619u;
    return h;
}

static Ent *find(const XSettings *x, const char *name) {
    size_t i;
    if (!x->cap) return NULL;
    for (i = hash(name) & (x->cap - 1); x->slots[i]; i = (i + 1) & (x->cap - 1))
        if (strcmp(x->slots[i]->name, name) == 0) return x->slots[i];
    return NULL;
}

static size_t hash_n(const char *s, size_t n) {
    size_t h = 2166136261u, i;
    for (i = 0; i < n; i++) h = (h ^ (unsigned char)s[i]) * 16777619u;
    return h;
}

/* As find, for a name of N bytes not NUL-terminated. */
static Ent *find_n(const XSettings *x, const char *name, size_t n) {
    size_t i;
    if (!x->cap) return NULL;
    for (i = hash_n(name, n) & (x->cap - 1); x->slots[i]; i = (i + 1) & (x->cap - 1))
        if (strncmp(x->slots[i]->name, name, n) == 0 && x->slots[i]->name[n] == 0) return x->slots[i];
    return NULL;
}

static Ent *ent(R *r, const char *name) {
    XSettings *x = r->s;
    Ent *e = find(x, name);
    size_t i;
    if (e) return e;
    if (2 * (x->n + 1) > x->cap) {
        size_t nc = x->cap ? x->cap * 2 : 64, j;
        Ent **m = calloc(nc, sizeof *m);
        if (!m) { oom(r); return NULL; }
        for (j = 0; j < x->cap; j++)
            if (x->slots[j]) {
                for (i = hash(x->slots[j]->name) & (nc - 1); m[i]; i = (i + 1) & (nc - 1)) {}
                m[i] = x->slots[j];
            }
        free(x->slots);
        x->slots = m;
        x->cap = nc;
    }
    if (!(e = calloc(1, sizeof *e))) { oom(r); return NULL; }
    if (!(e->name = kdup(r, name))) { free(e); return NULL; }
    for (i = hash(name) & (x->cap - 1); x->slots[i]; i = (i + 1) & (x->cap - 1)) {}
    x->slots[i] = e;
    x->n++;
    return e;
}

/* ---- conditions ---- */

/* A condition's value: a word, possibly ending in one *. */
static int cond_value_ok(const char *v, size_t n) {
    size_t i;
    if (!n) return 0;
    for (i = 0; i < n; i++) {
        if (v[i] == '[' || v[i] == ']' || v[i] == '=' || v[i] == ',' || v[i] == '|' || v[i] == ' ') return 0;
        if (v[i] == '*' && i + 1 != n) return 0;
    }
    return 1;
}

/* An sdk condition's value: a platform's name and a *, or * alone, the forms the goldens pin. */
static int sdk_value_ok(const char *v, size_t n) {
    size_t i;
    if (!n || v[n - 1] != '*') return 0;
    for (i = 0; i + 1 < n; i++)
        if (v[i] < 'a' || v[i] > 'z') return 0;
    return 1;
}

static int pat_match(const char *pat, size_t n, const char *s) {
    if (!s) return 0;
    if (n && pat[n - 1] == '*') return strncmp(pat, s, n - 1) == 0;
    return strlen(s) == n && strncmp(pat, s, n) == 0;
}

/* SPELLED is NAME[key=value]...: 0 with the name in *name (kept), *applies, *ncond and the canonical *ckey; -1 refused
 * naming it at ORIGIN, or 1 the census having the refusal. */
static int parse_key(R *r, const char *spelled, const char *origin, const char **name, int *applies, int *ncond,
                     const char **ckey) {
    const char *p = spelled, *k[3] = {NULL, NULL, NULL};
    size_t kl[3] = {0, 0, 0}, nl;
    static const char *const keys[3] = {"arch", "config", "sdk"};
    int i;
    while (is_name_char(*p)) p++;
    nl = (size_t)(p - spelled);
    if (!nl || (spelled[0] >= '0' && spelled[0] <= '9'))
        return refuse_key(r, spelled, "%s (%s): not a setting's name", spelled, origin);
    *ncond = 0;
    *applies = 1;
    while (*p) {
        const char *eqs, *end;
        if (*p != '[' || !(end = strchr(p, ']')) || !(eqs = memchr(p, '=', (size_t)(end - p))))
            return refuse_key(r, spelled, "%s (%s): not NAME[condition=value]...", spelled, origin);
        for (i = 0; i < 3; i++)
            if ((size_t)(eqs - p - 1) == strlen(keys[i]) && strncmp(p + 1, keys[i], strlen(keys[i])) == 0) break;
        if (i == 3)
            return refuse_key(r, spelled, "%s (%s): drydock does not know the condition %.*s; it knows sdk, arch and "
                              "config", spelled, origin, (int)(eqs - p - 1), p + 1);
        if (k[i]) return refuse_key(r, spelled, "%s (%s): the condition %s twice", spelled, origin, keys[i]);
        if (!cond_value_ok(eqs + 1, (size_t)(end - eqs - 1)))
            return refuse_key(r, spelled, "%s (%s): no golden pins the condition value %.*s; a word, maybe ending in *",
                              spelled, origin, (int)(end - eqs - 1), eqs + 1);
        if (i == 2 && !sdk_value_ok(eqs + 1, (size_t)(end - eqs - 1)))
            return refuse_key(r, spelled, "%s (%s): no golden pins the sdk condition value %.*s; a platform's name and "
                              "*, or *", spelled, origin, (int)(end - eqs - 1), eqs + 1);
        k[i] = eqs + 1;
        kl[i] = (size_t)(end - eqs - 1);
        ++*ncond;
        p = end + 1;
    }
    if (k[0] && !(r->o->arch && pat_match(k[0], kl[0], r->o->arch))) *applies = 0;
    if (k[1] && !pat_match(k[1], kl[1], r->config)) *applies = 0;
    if (k[2] && !pat_match(k[2], kl[2], r->sdk)) *applies = 0;
    if (!(*name = keep(r, dup_n(spelled, nl)))) return -1;
    *ckey = kfmt(r, "%.*s;%.*s;%.*s", (int)kl[0], k[0] ? k[0] : "", (int)kl[1], k[1] ? k[1] : "", (int)kl[2],
                 k[2] ? k[2] : "");
    return *ckey ? 0 : -1;
}

static const char *const kLevelName[NLEVELS] = {"Xcode's rules", "the options", "the target's configuration", "the target's .xcconfig",
                                                 "the project's configuration", "the project's .xcconfig",
                                                 "the defaults", "the built-ins"};

/* One assignment at level LV, in its level's order: the level's assignment of a name is the one that applies with
 * the most conditions; in an .xcconfig (ORDERED), of equal conditions the later. What no golden pins is refused: two
 * that apply with different conditions of the same number, and in an .xcconfig a later one with fewer conditions. */
static int assign(R *r, int lv, const char *spelled, const char *value, const char *origin, int ordered) {
    const char *name, *ckey;
    int applies, ncond;
    Ent *e;
    Asg *a, *cur;
    int rc = parse_key(r, spelled, origin, &name, &applies, &ncond, &ckey);
    if (rc) return rc < 0 ? -1 : 0;
    if (ncond) {
        if (!(e = ent(r, name))) return -1;
        if (!e->cond) {
            e->cond = spelled;
            e->cond_origin = origin;
        }
    }
    if (!applies) return 0;
    if (!(e = ent(r, name))) return -1;
    if (!(a = calloc(1, sizeof *a))) return oom(r);
    if (!keep(r, (char *)a)) return -1;
    a->value = value;
    a->origin = origin;
    a->spelled = spelled;
    a->ckey = ckey;
    a->ncond = ncond;
    a->ordered = ordered;
    if (!(cur = e->lv[lv])) { e->lv[lv] = a; return 0; }
    e->shadows[lv] = 1;
    if (ncond > cur->ncond) e->lv[lv] = a;
    else if (ncond == cur->ncond && strcmp(ckey, cur->ckey) == 0) e->lv[lv] = a;
    else if (ncond == cur->ncond)
        rc = refuse_key(r, spelled, "%s (%s) and %s (%s) both apply in %s; no golden pins which wins", cur->spelled,
                        cur->origin, spelled, origin, kLevelName[lv]);
    else if (ordered)
        rc = refuse_key(r, spelled, "%s (%s) follows %s (%s), which has more conditions; no golden pins which wins",
                        spelled, origin, cur->spelled, cur->origin);
    return rc < 0 ? -1 : 0;
}

static int put(R *r, int lv, const char *name, const char *value, int literal, const char *need, const char *origin,
               int rule) {
    Ent *e = ent(r, name);
    Asg *a;
    if (!e) return -1;
    if (!(a = calloc(1, sizeof *a))) return oom(r);
    if (!keep(r, (char *)a)) return -1;
    a->value = value;
    a->need = need;
    a->origin = origin;
    a->spelled = e->name;
    a->ckey = ";;";
    a->literal = literal;
    a->rule = rule;
    e->lv[lv] = a;
    return 0;
}

static int builtin(R *r, int lv, const char *name, const char *value, int literal, const char *need) {
    return put(r, lv, name, value, literal, need, "builtin", RULE_NONE);
}

/* ---- expansion ---- */

static int buf_add(R *r, Buf *b, const char *s, size_t n) {
    if (r->bytes + r->live + n > r->cap || r->bytes + r->live + n < n)
        return fatal(r, "(output cap)", "%s (%s): the settings would expand to more than %lu bytes",
                     r->stk[r->sp - 1].e->name, r->stk[r->sp - 1].e->lv[r->stk[r->sp - 1].lv]->origin,
                     (unsigned long)r->cap);
    if (b->n + n + 1 > b->cap) {
        size_t nc = b->cap ? b->cap : 64;
        char *m;
        while (nc < b->n + n + 1) nc *= 2;
        if (!(m = realloc(b->s, nc))) return oom(r);
        b->s = m;
        if (b->m) {
            unsigned char *k = realloc(b->m, nc);
            if (!k) return oom(r);
            b->m = k;
        }
        b->cap = nc;
    }
    memcpy(b->s + b->n, s, n);
    if (b->m) memset(b->m + b->n, 0, n);
    b->n += n;
    b->s[b->n] = 0;
    r->live += n;
    return 0;
}

static void buf_drop(R *r, Buf *b) {
    r->live -= b->n;
    free(b->s);
    free(b->m);
    b->s = NULL;
    b->m = NULL;
    b->n = b->cap = 0;
}

/* B's bytes from AT on marked kept: each as KEEP has it, or every one when KEEP is NULL. */
static int buf_keep(R *r, Buf *b, size_t at, const unsigned char *keep) {
    if (at >= b->n) return 0;
    if (!b->m && !(b->m = calloc(b->cap, 1))) return oom(r);
    if (keep) memcpy(b->m + at, keep, b->n - at);
    else memset(b->m + at, 1, b->n - at);
    return 0;
}

#define MSG 1024

/* The frames from FROM to the top, "A (origin) -> B (origin)", malloc'd: only a refusal calls it, so no expansion
 * frame holds a buffer for it. NULL when out of memory. */
static char *chain(R *r, int from) {
    size_t used = 0, outsz = MSG;
    char *out = malloc(MSG);
    int i;
    if (!out) return NULL;
    out[0] = 0;
    for (i = from; i < r->sp && used < outsz; i++) {
        int n = snprintf(out + used, outsz - used, "%s%s (%s)", i > from ? " -> " : "", r->stk[i].e->name,
                         r->stk[i].e->lv[r->stk[i].lv]->origin);
        if (n < 0) break;
        used += (size_t)n;
    }
    return out;
}

/* A refusal, "CHAIN: MESSAGE", the chain being the settings being expanded. */
static int failc(R *r, const char *fmt, ...) {
    va_list ap;
    char *ctx, *msg;
    if (r->failed) return -1;
    ctx = chain(r, 0);
    msg = malloc(MSG);
    if (!ctx || !msg) {
        free(ctx);
        free(msg);
        return oom(r);
    }
    va_start(ap, fmt);
    vsnprintf(msg, MSG, fmt, ap);
    va_end(ap);
    fail(r, "%s: %s", ctx, msg);
    free(ctx);
    free(msg);
    return -1;
}

static int value_at(R *r, Ent *e, int lv, const char **out, size_t *outn, unsigned *depth);

static int top_level(const Ent *e, int from) {
    int lv;
    for (lv = from; lv < NLEVELS; lv++)
        if (e->lv[lv]) return lv;
    return -1;
}

static int is_ascii(const char *s, size_t n) {
    size_t i;
    for (i = 0; i < n; i++)
        if ((unsigned char)s[i] >= 0x80) return 0;
    return 1;
}

/* Operator OP applied to V (N bytes), into B. */
static int apply_op(R *r, const char *ref, int refn, const char *op, size_t opn, const char *v, size_t n, Buf *b) {
    size_t i;
#define OPIS(s) (opn == strlen(s) && strncmp(op, s, opn) == 0)
    if (!(OPIS("lower") || OPIS("upper") || OPIS("identifier") || OPIS("c99extidentifier") ||
          OPIS("rfc1034identifier") || OPIS("standardizepath")))
        return failc(r, "$(%.*s): drydock does not know the operator %.*s", refn, ref, (int)opn, op);
    if (!is_ascii(v, n))
        return failc(r, "$(%.*s): no golden pins the operator on a value that is not ASCII", refn, ref);
    if (OPIS("standardizepath")) {
        /* Lexically: empty and . components go, a .. takes the one before it, a trailing / goes. */
        size_t *starts = NULL, *lens = NULL, k = 0, pos = 0;
        int abs = n && v[0] == '/', rc = 0;
        if (n && v[0] == '~') return failc(r, "$(%.*s): no golden pins standardizepath on a ~ path", refn, ref);
        if (n && (!(starts = malloc(n * sizeof *starts)) || !(lens = malloc(n * sizeof *lens)))) {
            free(starts);
            return oom(r);
        }
        while (pos < n) {
            size_t s0 = pos;
            while (pos < n && v[pos] != '/') pos++;
            if (pos - s0 == 0 || (pos - s0 == 1 && v[s0] == '.')) {}
            else if (pos - s0 == 2 && v[s0] == '.' && v[s0 + 1] == '.') {
                if (!k) { rc = failc(r, "$(%.*s): no golden pins standardizepath on a .. above the start", refn, ref); break; }
                k--;
            } else starts[k] = s0, lens[k++] = pos - s0;
            pos++;
        }
        if (!rc && abs && k && lens[0] == 7 && strncmp(v + starts[0], "private", 7) == 0)
            rc = failc(r, "$(%.*s): no golden pins standardizepath on a /private path", refn, ref);
        if (!rc && n && !abs && !k) rc = failc(r, "$(%.*s): no golden pins standardizepath to an empty path", refn, ref);
        for (i = 0; !rc && i < k; i++)
            if ((abs || i) && buf_add(r, b, "/", 1)) rc = -1;
            else if (buf_add(r, b, v + starts[i], lens[i])) rc = -1;
        if (!rc && abs && !k) rc = buf_add(r, b, "/", 1);
        free(starts);
        free(lens);
        return rc;
    }
    if ((OPIS("identifier") || OPIS("c99extidentifier")) && n && v[0] >= '0' && v[0] <= '9')
        return failc(r, "$(%.*s): no golden pins the operator on a value beginning with a digit", refn, ref);
    for (i = 0; i < n; i++) {
        char c = v[i];
        if (OPIS("lower")) c = c >= 'A' && c <= 'Z' ? (char)(c - 'A' + 'a') : c;
        else if (OPIS("upper")) c = c >= 'a' && c <= 'z' ? (char)(c - 'a' + 'A') : c;
        else if (OPIS("rfc1034identifier")) c = is_name_char(c) && c != '_' ? c : '-';
        else c = is_name_char(c) ? c : '_';
        if (buf_add(r, b, &c, 1)) return -1;
    }
    return 0;
#undef OPIS
}

static int expand(R *r, Ent *e, int lv, const char *s, size_t n, Buf *b, unsigned *depth);

/* The settings a reference to keeps whole in a split value, as settings-spaced's goldens show Xcode 27.2 keeping a
 * space in each: GCC_PREPROCESSOR_DEFINITIONS DIR=$(PROJECT_DIR) is one -D, HEADER_SEARCH_PATHS $(SRCROOT)/inc one -I,
 * and Xcode's $(BUILT_PRODUCTS_DIR) one -I and one -F, under a directory with a space. Each is kept only as Xcode
 * derives it (L_BUILTIN, and Ent.own: its value refers only to built-ins, defaults and the options, no level setting any of
 * them, so its space is the project's location or --build-dir's, as the capture's command-line SYMROOT), with no operator applied. */
static const char *const kKept[] = {"BUILT_PRODUCTS_DIR", "PROJECT_DIR", "SRCROOT"};

static int is_kept(const Ent *t, int tl, const char *colon) {
    size_t i;
    if (colon || tl != L_BUILTIN || !t->own[tl]) return 0;
    for (i = 0; i < sizeof kKept / sizeof *kKept; i++)
        if (strcmp(t->name, kKept[i]) == 0) return 1;
    return 0;
}

/* Does S (N bytes) hold a byte that splits a value, or quotes or escapes in it? */
static int splits(const char *s, size_t n) {
    size_t i;
    for (i = 0; i < n; i++)
        if (s[i] == ' ' || s[i] == '\t' || s[i] == '"' || s[i] == '\'' || s[i] == '\\') return 1;
    return 0;
}

/* Do S's N bytes hold no tab, quote or backslash? */
static int unquoted(const char *s, size_t n) {
    size_t i;
    for (i = 0; i < n; i++)
        if (s[i] == '\t' || s[i] == '"' || s[i] == '\'' || s[i] == '\\') return 0;
    return 1;
}

/* The reference REF (N bytes, already expanded), NAME or NAME:OP, made in E's assignment at LV, into B; WHOLE when
 * a space or the value's start is before it and a space or its end after. */
static int reference(R *r, Ent *e, int lv, const char *ref, size_t n, Buf *b, unsigned *depth, int whole) {
    const char *colon = memchr(ref, ':', n), *v = "";
    size_t nl = colon ? (size_t)(colon - ref) : n, vn = 0, i, at = b->n;
    unsigned d = 0;
    int shown = (int)(n > 200 ? 200 : n);
    Ent *t = NULL;
    int tl;
    for (i = 0; i < nl; i++)
        if (!is_name_char(ref[i])) break;
    if (!nl || i < nl || (ref[0] >= '0' && ref[0] <= '9'))
        return failc(r, "$(%.*s) does not name a setting", shown, ref);
    if (colon && memchr(colon + 1, ':', n - nl - 1))
        return failc(r, "$(%.*s): no golden pins more than one operator", shown, ref);
    if (nl == 9 && memcmp(ref, "inherited", 9) == 0) {
        if (e->shadows[lv])
            return failc(r, "$(inherited) where %s also assigns %s otherwise; no golden pins what it inherits",
                         kLevelName[lv], e->name);
        t = e;
        tl = top_level(e, lv + 1);
    } else {
        t = find_n(r->s, ref, nl);
        if (t && lv >= L_TARGET && lv <= L_PROJECT_XC) t->touched = 1;
        if (t && t->croot) return through(r, t);
        tl = t ? top_level(t, 0) : -1;
    }
    if (tl >= 0 && value_at(r, t, tl, &v, &vn, &d)) return -1;
    if (d > *depth) *depth = d;
    if (colon ? apply_op(r, ref, shown, colon + 1, n - nl - 1, v, vn, b) : buf_add(r, b, v, vn)) return -1;
    if (tl >= 0 && !t->own[tl]) e->own[lv] = 0;
    /* What the reference put in the value: $(inherited) passes on what its value holds; a kept reference's bytes are
     * marked kept; another's spaces, tabs, quotes and backslashes are the referred-to setting's. */
    if (r->spliced && tl >= 0) {
        if (t == e && !colon) {
            if (!*r->spliced) *r->spliced = t->spliced[tl];
            if (!e->split_in[lv]) e->split_in[lv] = t->split_in[tl];
            if (!e->kept_from[lv]) e->kept_from[lv] = t->kept_from[tl];
            if (t->kept[tl] && buf_keep(r, b, at, t->kept[tl])) return -1;
        } else if (is_kept(t, tl, colon)) {
            if (buf_keep(r, b, at, NULL)) return -1;
            if (!e->kept_from[lv] && (memchr(b->s + at, ' ', b->n - at) || memchr(b->s + at, '\t', b->n - at)))
                e->kept_from[lv] = t->name;
        } else if (t == e ? t->spliced[tl] || t->kept[tl] : splits(b->s + at, b->n - at)) {
            if (!*r->spliced) *r->spliced = t == e && t->spliced[tl] ? t->spliced[tl] : t->name;
            if (!e->split_in[lv] && (t == e || colon || !whole || t->split_in[tl] || t->kept_from[tl] ||
                                     !unquoted(b->s + at, b->n - at)))
                e->split_in[lv] = t == e && t->spliced[tl] ? t->spliced[tl] : t->name;
        }
    }
    return 0;
}

static int expand_body(R *r, Ent *e, int lv, const char *s, size_t n, Buf *b, unsigned *depth);

/* One frame: a frame of expand_body, which recurses into a reference nested in a value. */
static int frame_in(R *r) {
    if (r->frames >= XS_MAX_FRAMES)
        return failc(r, "references, and references nested in values, go deeper than %d in all", XS_MAX_FRAMES);
    r->frames++;
    return 0;
}

static int expand(R *r, Ent *e, int lv, const char *s, size_t n, Buf *b, unsigned *depth) {
    int rc;
    if (frame_in(r)) return -1;
    rc = expand_body(r, e, lv, s, n, b, depth);
    r->frames--;
    return rc;
}

static int expand_body(R *r, Ent *e, int lv, const char *s, size_t n, Buf *b, unsigned *depth) {
    size_t i = 0;
    while (i < n) {
        size_t j, run = i;
        char stack[64];
        int sp = 0;
        Buf inner = {NULL, 0, 0, NULL};
        int rc;
        while (run < n && s[run] != '$') run++;
        if (run > i && buf_add(r, b, s + i, run - i)) return -1;
        if ((i = run) >= n) break;
        if (i + 1 >= n || (s[i + 1] != '(' && s[i + 1] != '{'))
            return failc(r, "a $ not before ( or {; no golden pins it");
        stack[sp++] = s[i + 1] == '(' ? ')' : '}';
        for (j = i + 2; j < n; j++) {
            if (s[j] == '$' && j + 1 < n && (s[j + 1] == '(' || s[j + 1] == '{')) {
                if (sp == (int)sizeof stack)
                    return failc(r, "references nest deeper than %d within one value", (int)sizeof stack);
                stack[sp++] = s[j + 1] == '(' ? ')' : '}';
                j++;
            } else if (s[j] == stack[sp - 1] && --sp == 0) break;
        }
        if (j >= n) return failc(r, "an unterminated reference");
        rc = expand(r, e, lv, s + i + 2, j - i - 2, &inner, depth);
        if (!rc)
            rc = reference(r, e, lv, inner.s ? inner.s : "", inner.n, b, depth,
                           (!b->n || b->s[b->n - 1] == ' ') && (j + 1 >= n || s[j + 1] == ' '));
        buf_drop(r, &inner);
        if (rc) return -1;
        i = j + 1;
    }
    return 0;
}

static int value_body(R *r, Ent *e, int lv, const char **out, size_t *outn, unsigned *depth);

/* NAME's value, "" when nothing sets it; *origin where it is set, "" when nothing sets it. */
static int setting(R *r, const char *name, const char **v, size_t *vn, const char **origin) {
    Ent *t = find(r->s, name);
    int tl = t ? top_level(t, 0) : -1;
    unsigned d = 0;
    if (t && t->croot) return through(r, t);
    *v = "";
    *vn = 0;
    *origin = "";
    if (tl < 0) return 0;
    *origin = t->lv[tl]->origin;
    return value_at(r, t, tl, v, vn, &d);
}

/* The words of S (N bytes), split at spaces: is W (WN bytes) one of them? */
static int has_word(const char *s, size_t n, const char *w, size_t wn) {
    size_t i = 0;
    while (i < n) {
        size_t j;
        while (i < n && s[i] == ' ') i++;
        for (j = i; j < n && s[j] != ' '; j++) {}
        if (j > i && j - i == wn && memcmp(s + i, w, wn) == 0) return 1;
        i = j;
    }
    return 0;
}

/* A rule of Xcode 27.2's, read off the goldens, applied to E's expanded value at LV, in *B:
 * RULE_SEARCH_PATHS: Xcode puts $(BUILT_PRODUCTS_DIR)/include before HEADER_SEARCH_PATHS, and $(BUILT_PRODUCTS_DIR)
 *   before FRAMEWORK_SEARCH_PATHS and LIBRARY_SEARCH_PATHS, whatever level sets them, the levels' value after one
 *   space (iterm2-3.2.9's iTerm2 sets `. ThirdParty`, and prints `@BUILD@/Deployment/include . ThirdParty`; with
 *   nothing set it is `@BUILD@/Release/include `), while ENABLE_DEFAULT_HEADER_SEARCH_PATHS or
 *   ENABLE_DEFAULT_SEARCH_PATHS is YES, its default: any other value no golden pins, so it is refused.
 * RULE_COMPILER: an empty GCC_VERSION is DEFAULT_COMPILER (every iTerm2 target sets GCC_VERSION = "" at the target
 *   level, and prints com.apple.compilers.llvm.clang.1_0); any other value than DEFAULT_COMPILER is refused.
 * RULE_VALID_ARCHS: ARCHS keeps only the architectures VALID_ARCHS names (iTerm2's VALID_ARCHS = x86_64 makes
 *   ARCHS_STANDARD's arm64 x86_64 into x86_64); a level's ARCHS that would lose one is refused, as no golden sets one.
 *   ONLY_ACTIVE_ARCH = YES changes none of it: settings-debug's Debug prints its arm64 on the arm64 runner,
 *   settings-debug-archs' Both its x86_64 arm64 and settings-debug-old's Std ARCHS_STANDARD's arm64 x86_64, whole, and
 *   its Valid x86_64, as VALID_ARCHS keeps it.
 * RULE_ARCHS_STANDARD: ARCHS_STANDARD by MACOSX_DEPLOYMENT_TARGET, as kDeployment has it; another is refused.
 * RULE_DEPLOYMENT: LLVM_TARGET_TRIPLE_OS_VERSION and its _NO are refused for a MACOSX_DEPLOYMENT_TARGET kDeployment
 *   lacks, as no golden prints them for it.
 * RULE_UNOPTIMIZED: IS_UNOPTIMIZED_BUILD is YES for a GCC_OPTIMIZATION_LEVEL of 0 and NO for s, 3 or none, in the
 *   product types kUnoptimized names for each (settings-flipped's, settings-compile's, settings-compile-app's,
 *   settings-compile-tool's, settings-compile-framework-off's, settings-optimization-types' and every golden leaving it
 *   unset); for another level or product type, or a GCC_OPTIMIZATION_LEVEL assigned under a condition anywhere in
 *   the configuration, applying or not, it is left out, as a default no golden shows is. */
static const struct {
    const char *level, *type, *value;
} kUnoptimized[] = {
    {"", "com.apple.product-type.application", "NO"},     {"", "com.apple.product-type.framework", "NO"},
    {"", "com.apple.product-type.library.static", "NO"},  {"", "com.apple.product-type.tool", "NO"},
    {"", "com.apple.product-type.bundle", "NO"},          {"", "com.apple.product-type.bundle.unit-test", "NO"},
    {"", "com.apple.product-type.library.dynamic", "NO"},
    {"0", "com.apple.product-type.library.static", "YES"}, {"0", "com.apple.product-type.application", "YES"},
    {"3", "com.apple.product-type.application", "NO"},    {"s", "com.apple.product-type.application", "NO"},
    {"3", "com.apple.product-type.tool", "NO"},           {"s", "com.apple.product-type.tool", "NO"},
    {"s", "com.apple.product-type.framework", "NO"},
    {"3", "com.apple.product-type.library.static", "NO"}, {"s", "com.apple.product-type.library.static", "NO"},
};

/* The deployment targets a golden shows, each with Xcode 27.2's ARCHS_STANDARD for it: settings-deployment-range's,
 * settings-deployment-range-more's, settings-deployment's 10.9, settings-deployment-12's 12.0 and the default 27.2. */
static const struct {
    const char *target, *archs;
} kDeployment[] = {
    {"10.7", "arm64 x86_64"},  {"10.8", "arm64 x86_64"},  {"10.9", "arm64 x86_64"},  {"10.10", "arm64 x86_64"},
    {"10.11", "arm64 x86_64"}, {"10.12", "arm64 x86_64"}, {"10.13", "arm64 x86_64"}, {"10.14", "arm64 x86_64"},
    {"10.15", "arm64 x86_64"}, {"11.0", "arm64 x86_64"},  {"12.0", "arm64 x86_64"},  {"12.3", "arm64 x86_64"},
    {"13.0", "arm64 x86_64"},  {"14.0", "arm64 x86_64"},  {"15.0", "arm64 x86_64"},  {"26.0", "arm64 x86_64"},
    {"27.0", "arm64"},         {"27.2", "arm64"},
};
#define DEPLOYMENT_PINNED "10.7 to 10.15, 11.0, 12.0, 12.3, 13.0, 14.0, 15.0, 26.0, 27.0 and 27.2"

static const char *deployment_archs(const char *v, size_t vn) {
    size_t i;
    for (i = 0; i < sizeof kDeployment / sizeof *kDeployment; i++)
        if (vn == strlen(kDeployment[i].target) && memcmp(v, kDeployment[i].target, vn) == 0)
            return kDeployment[i].archs;
    return NULL;
}

int xs_deployment_pinned(const char *target) { return target && deployment_archs(target, strlen(target)) != NULL; }

static int rules(R *r, Ent *e, int lv, Buf *b) {
    Asg *a = e->lv[lv];
    const char *v, *origin, *s = b->s ? b->s : "";
    size_t vn, i;
    Buf nb = {NULL, 0, 0, NULL};
    if (a->rule == RULE_SEARCH_PATHS) {
        const char *gate = strcmp(e->name, "HEADER_SEARCH_PATHS") == 0 ? "ENABLE_DEFAULT_HEADER_SEARCH_PATHS"
                                                                       : "ENABLE_DEFAULT_SEARCH_PATHS";
        if (setting(r, gate, &v, &vn, &origin)) return -1;
        if (vn != 3 || memcmp(v, "YES", 3) != 0)
            return failc(r, "%s is %s (%s); no golden pins Xcode's search paths then", gate, v, origin);
        return 0;
    }
    if (a->rule == RULE_COMPILER) {
        if (setting(r, "DEFAULT_COMPILER", &v, &vn, &origin)) return -1;
        if (b->n == 0) return buf_add(r, b, v, vn);
        if (b->n == vn && memcmp(s, v, vn) == 0) return 0;
        return failc(r, "GCC_VERSION %s is not DEFAULT_COMPILER %s; no golden pins another compiler", s, v);
    }
    if (a->rule == RULE_VALID_ARCHS) {
        int below = top_level(e, lv + 1), lost = 0;
        /* The gates on it, each at a value the goldens have: ONLY_ACTIVE_ARCH either. */
        static const struct { const char *name, *want, *shown; } gates[] = {
            {"ONLY_ACTIVE_ARCH", "NO", "NO or YES"}, {"ENFORCE_VALID_ARCHS", "YES", "YES"},
            {"EXCLUDED_ARCHS", "", "empty"}};
        for (i = 0; i < sizeof gates / sizeof *gates; i++) {
            if (setting(r, gates[i].name, &v, &vn, &origin)) return -1;
            if (i == 0 && vn == 3 && memcmp(v, "YES", 3) == 0) continue;
            if (vn != strlen(gates[i].want) || memcmp(v, gates[i].want, vn) != 0)
                return failc(r, "%s is %s (%s); no golden pins ARCHS unless it is %s", gates[i].name, v,
                             *origin ? origin : "unset", gates[i].shown);
        }
        if (setting(r, "VALID_ARCHS", &v, &vn, &origin)) return -1;
        for (i = 0; i < b->n;) {
            size_t j;
            while (i < b->n && s[i] == ' ') i++;
            for (j = i; j < b->n && s[j] != ' '; j++) {}
            if (j == i) break;
            if (!has_word(v, vn, s + i, j - i)) lost = 1;
            else if ((nb.n && buf_add(r, &nb, " ", 1)) || buf_add(r, &nb, s + i, j - i)) {
                buf_drop(r, &nb);
                return -1;
            }
            i = j;
        }
        if (lost && below >= 0 && below < L_DEFAULT) {
            buf_drop(r, &nb);
            return failc(r, "ARCHS (%s) names an architecture VALID_ARCHS (%s) lacks; no golden pins it",
                         e->lv[below]->origin, origin);
        }
        if (!nb.n) {
            buf_drop(r, &nb);
            return failc(r, "VALID_ARCHS (%s) leaves ARCHS no architecture; no golden pins it", origin);
        }
        buf_drop(r, b);
        *b = nb;
        return 0;
    }
    if (a->rule == RULE_UNOPTIMIZED) {
        const Ent *gl = find(r->s, "GCC_OPTIMIZATION_LEVEL");
        if (gl && gl->cond) {
            r->need_failed = 1;
            return failc(r, "drydock does not model Xcode %s's IS_UNOPTIMIZED_BUILD for %s (%s): no golden shows "
                         "whether Xcode derives it per condition", r->s->xcode, gl->cond, gl->cond_origin);
        }
        if (setting(r, "GCC_OPTIMIZATION_LEVEL", &v, &vn, &origin)) return -1;
        for (i = 0; i < sizeof kUnoptimized / sizeof *kUnoptimized; i++)
            if (strcmp(kUnoptimized[i].type, r->kind) == 0 && (*origin != 0) == (*kUnoptimized[i].level != 0) &&
                vn == strlen(kUnoptimized[i].level) && memcmp(v, kUnoptimized[i].level, vn) == 0) {
                buf_drop(r, b);
                return buf_add(r, b, kUnoptimized[i].value, strlen(kUnoptimized[i].value));
            }
        r->need_failed = 1;
        return failc(r, "drydock does not model Xcode %s's IS_UNOPTIMIZED_BUILD for GCC_OPTIMIZATION_LEVEL = %.*s "
                     "(%s) in a %s: no golden shows it", r->s->xcode, (int)vn, v, origin, r->kind);
    }
    if (a->rule == RULE_ARCHS_STANDARD) {
        const char *archs = deployment_archs(s, b->n);
        if (setting(r, "MACOSX_DEPLOYMENT_TARGET", &v, &vn, &origin)) return -1;
        if (!archs)
            return failc(r, "MACOSX_DEPLOYMENT_TARGET is %s (%s); no golden pins Xcode 27.2's ARCHS_STANDARD for it, "
                         "only for " DEPLOYMENT_PINNED, s, origin);
        buf_drop(r, b);
        return buf_add(r, b, archs, strlen(archs));
    }
    if (a->rule == RULE_DEPLOYMENT) {
        if (setting(r, "MACOSX_DEPLOYMENT_TARGET", &v, &vn, &origin)) return -1;
        if (deployment_archs(v, vn)) return 0;
        return failc(r, "MACOSX_DEPLOYMENT_TARGET is %.*s (%s); no golden pins Xcode 27.2's %s for it, only for "
                     DEPLOYMENT_PINNED, (int)vn, v, origin, e->name);
    }
    return 0;
}

static int value_at(R *r, Ent *e, int lv, const char **out, size_t *outn, unsigned *depth) {
    int rc;
    if (frame_in(r)) return -1;
    rc = value_body(r, e, lv, out, outn, depth);
    r->frames--;
    return rc;
}

static int value_body(R *r, Ent *e, int lv, const char **out, size_t *outn, unsigned *depth) {
    Asg *a = e->lv[lv];
    Buf b = {NULL, 0, 0, NULL};
    unsigned d = 0;
    int i;
    const char **outer = r->spliced;
    if (e->croot) return through(r, e);
    if (e->state[lv] == 2) {
        *out = e->memo[lv] ? e->memo[lv] : "";
        *outn = e->mlen[lv];
        *depth = e->depth[lv];
        return 0;
    }
    if (e->state[lv] == 1) {
        for (i = 0; i < r->sp; i++)
            if (r->stk[i].e == e && r->stk[i].lv == lv) break;
        {
            char *ctx = chain(r, i);
            if (!ctx) return oom(r);
            r->cycle_at = i;
            fail(r, "a reference cycle: %s -> %s", ctx, e->name);
            free(ctx);
            return -1;
        }
    }
    if (r->sp == XS_MAX_DEPTH) return failc(r, "references nest deeper than %d", XS_MAX_DEPTH);
    r->stk[r->sp].e = e;
    r->stk[r->sp].lv = lv;
    r->sp++;
    e->state[lv] = 1;
    e->spliced[lv] = NULL;
    e->split_in[lv] = NULL;
    e->kept_from[lv] = NULL;
    e->own[lv] = lv == L_OPT || lv == L_DEFAULT || lv == L_BUILTIN;
    r->spliced = &e->spliced[lv];
    if (!a->value) {
        r->need_failed = 1;
        if (a->unmodelled == 1)
            failc(r, "drydock does not model Xcode %s's %s for a %s, which the product type, the host or the project "
                  "gives", r->s->xcode, e->name, r->kind);
        else if (a->unmodelled)
            failc(r, "drydock does not model Xcode %s's %s for a %s: no golden of one shows its default", r->s->xcode,
                  e->name, r->kind);
        else failc(r, "needs %s, which was not given", a->need);
        goto fail;
    }
    if (a->literal) {
        if (buf_add(r, &b, a->value, strlen(a->value))) goto fail;
    } else if (expand(r, e, lv, a->value, strlen(a->value), &b, &d)) goto fail;
    if (a->rule && rules(r, e, lv, &b)) goto fail;
    if (d + 1 > XS_MAX_DEPTH) {
        failc(r, "references nest deeper than %d", XS_MAX_DEPTH);
        goto fail;
    }
    r->spliced = outer;
    r->sp--;
    r->live -= b.n;
    r->bytes += b.n;
    e->memo[lv] = b.s;
    e->kept[lv] = b.m;
    e->mlen[lv] = b.n;
    e->depth[lv] = d + 1;
    e->state[lv] = 2;
    *out = b.s ? b.s : "";
    *outn = b.n;
    *depth = d + 1;
    return 0;
fail:
    r->spliced = outer;
    buf_drop(r, &b);
    r->sp--;
    e->state[lv] = 0;
    return -1;
}

/* ---- the levels ---- */

static const char *str_at(const BpNode *d, const char *key) {
    const BpNode *v = d && bp_type(d) == BP_DICT ? bp_get(d, key) : NULL;
    size_t n;
    const char *s;
    if (!v || bp_type(v) != BP_STRING) return NULL;
    s = (const char *)bp_bytes(v, &n);
    return memchr(s, 0, n) ? NULL : s;
}

/* The configuration named CONFIG in list LIST's buildConfigurations, or NULL with why. */
static const BpNode *config_of(R *r, const XProject *p, const char *owner, const char *list_id, const char **id) {
    const BpNode *list = xp_object(p, list_id), *cfgs;
    size_t i;
    if (!list_id || !list) { fail(r, "%s has no build configuration list", owner); return NULL; }
    cfgs = bp_get(list, "buildConfigurations");
    if (!cfgs || bp_type(cfgs) != BP_ARRAY) { fail(r, "%s's configuration list %s has no buildConfigurations", owner, list_id); return NULL; }
    for (i = 0; i < bp_count(cfgs); i++) {
        const BpNode *c;
        size_t cn;
        const char *cid = bp_type(bp_at(cfgs, i)) == BP_STRING ? (const char *)bp_bytes(bp_at(cfgs, i), &cn) : NULL;
        if (!cid || !(c = xp_object(p, cid)) || bp_type(c) != BP_DICT) {
            fail(r, "%s's configuration list %s names %s, which is not a configuration", owner, list_id, cid ? cid : "(none)");
            return NULL;
        }
        if (str_at(c, "name") && strcmp(str_at(c, "name"), r->config) == 0) { *id = cid; return c; }
    }
    fail(r, "%s has no configuration %s", owner, r->config);
    return NULL;
}

/* A configuration's buildSettings at LV; each value a string, or a list of strings joined with one space. */
static int dict_level(R *r, int lv, const BpNode *cfg, const char *cid, const char *who) {
    const BpNode *bs = bp_get(cfg, "buildSettings");
    const char *origin;
    size_t i, j;
    if (!bs) return 0;
    if (bp_type(bs) != BP_DICT) return fail(r, "configuration %s's buildSettings is not a dictionary", cid);
    if (!(origin = kfmt(r, "%s:%s", who, r->config))) return -1;
    for (i = 0; i < bp_count(bs); i++) {
        const BpNode *k = bp_key_at(bs, i), *v = bp_value_at(bs, i);
        size_t n;
        const char *key = (const char *)bp_bytes(k, &n), *value = NULL;
        if (memchr(key, 0, n)) return fail(r, "configuration %s has a setting whose name holds NUL", cid);
        if (bp_type(v) == BP_STRING) {
            const char *s = (const char *)bp_bytes(v, &n);
            if (memchr(s, 0, n)) {
                if (refuse_key(r, key, "%s (%s) holds NUL", key, origin) < 0) return -1;
                continue;
            }
            value = s;
        } else if (bp_type(v) == BP_ARRAY) {
            Buf b = {NULL, 0, 0, NULL};
            size_t total = 0;
            int bad = 0;
            for (j = 0; j < bp_count(v) && !bad; j++) {
                const BpNode *el = bp_at(v, j);
                const char *s;
                if (bp_type(el) != BP_STRING) {
                    bad = refuse_key(r, key, "%s (%s) is a list holding a non-string", key, origin);
                    continue;
                }
                s = (const char *)bp_bytes(el, &n);
                if (memchr(s, 0, n)) bad = refuse_key(r, key, "%s (%s) holds NUL", key, origin);
                else total += n + 1;
            }
            if (bad < 0) return -1;
            if (bad) continue;
            if (!(b.s = malloc(total + 1))) return oom(r);
            for (j = 0; j < bp_count(v); j++) {
                const char *s = (const char *)bp_bytes(bp_at(v, j), &n);
                if (j) b.s[b.n++] = ' ';
                memcpy(b.s + b.n, s, n);
                b.n += n;
            }
            b.s[b.n] = 0;
            if (!(value = keep(r, b.s))) return -1;
        } else {
            if (refuse_key(r, key, "%s (%s) is neither a string nor a list of strings", key, origin) < 0) return -1;
            continue;
        }
        if (assign(r, lv, key, value, origin, 0)) return -1;
    }
    return 0;
}

/* A configuration's baseConfigurationReference, read at LV. */
static int xcconfig_level(R *r, const XProject *p, int lv, const BpNode *cfg, const char *who) {
    const char *ref = str_at(cfg, "baseConfigurationReference"), *rel;
    char inner[1024], *path;
    XcAssign *a;
    size_t n, i;
    if (!ref) return 0;
    if (xp_ref_path(p, ref, &rel, inner, sizeof inner))
        return fatal(r, who, "the %s configuration %s's .xcconfig (%s): %s", lv == L_TARGET_XC ? "target's" : "project's",
                    r->config, who, inner);
    if (!(path = kfmt(r, "%s/%s", xp_dir(p), rel))) return -1;
    if (xc_read(path, xp_dir(p), &a, &n, inner, sizeof inner))
        return fatal(r, rel, "the %s configuration %s's .xcconfig (%s): %s", lv == L_TARGET_XC ? "target's" : "project's",
                    r->config, who, inner);
    for (i = 0; i < n; i++) {
        const char *spelled = kfmt(r, "%s%s", a[i].name, a[i].cond), *value = kdup(r, a[i].value),
                   *origin = kfmt(r, "%s:%s:%u", who, a[i].file, a[i].line);
        if (!spelled || !value || !origin || assign(r, lv, spelled, value, origin, 1)) { xc_free(a, n); return -1; }
    }
    xc_free(a, n);
    return 0;
}

static int era(R *r, const XProject *p) {
    const BpNode *root = xp_object(p, xp_root_id(p)), *attrs = root ? bp_get(root, "attributes") : NULL;
    const char *luc = attrs && bp_type(attrs) == BP_DICT ? str_at(attrs, "LastUpgradeCheck") : NULL;
    const char *const *eras;
    size_t i, n = xd_tables(&eras), used = 0;
    char have[256];
    have[0] = 0;
    for (i = 0; i < n && used < sizeof have; i++) {
        int k = snprintf(have + used, sizeof have - used, "%sXcode %s", i ? ", " : "", eras[i]);
        if (k < 0) break;
        used += (size_t)k;
    }
    if (r->o->xcode) {
        for (i = 0; i < n; i++)
            if (strcmp(eras[i], r->o->xcode) == 0) return r->s->xcode = eras[i], 0;
        return fail(r, "--xcode %s: drydock has no defaults table for Xcode %s; it has tables for %s", r->o->xcode,
                    r->o->xcode, have);
    }
    if (!luc || !*luc || strspn(luc, "0123456789") != strlen(luc) || strlen(luc) > 6)
        return fail(r, "the project has no LastUpgradeCheck of digits, so no Xcode era; drydock has tables for %s; "
                    "give --xcode", have);
    if ((r->s->xcode = xd_era(luc))) return 0;
    return fail(r, "the project's LastUpgradeCheck %s is Xcode %ld's, for which drydock has no defaults table; it has "
                "tables for %s; give --xcode", luc, strtol(luc, NULL, 10) / 100, have);
}

/* The defaults of the era's table, and Xcode's rules (see rules()), each set at "default:ERA". */
static int defaults(R *r) {
    const char *origin = kfmt(r, "default:%s", r->s->xcode), *name, *value;
    size_t i;
    int unseen;
    if (!origin) return -1;
    for (i = 0; (name = xd_name(r->s->xcode, i)); i++) {
        if (!(value = xd_default(r->s->xcode, name)))
            return fail(r, "drydock's Xcode %s defaults table is not sorted at %s", r->s->xcode, name);
        if (put(r, L_DEFAULT, name, value, 0, NULL, origin, RULE_NONE)) return -1;
    }
    for (i = 0; (name = xd_refused(r->s->xcode, r->kind, i, &unseen)); i++) {
        Ent *e;
        if (put(r, L_DEFAULT, name, NULL, 0, NULL, origin, RULE_NONE) || !(e = find(r->s, name))) return -1;
        e->lv[L_DEFAULT]->unmodelled = unseen ? 2 : 1;
    }
    for (i = 0; (name = xd_typed(r->s->xcode, r->kind, i, &value)); i++)
        if (put(r, L_DEFAULT, name, value, 0, NULL, origin, RULE_NONE)) return -1;
    if (put(r, L_DEFAULT, "ARCHS_STANDARD", "$(MACOSX_DEPLOYMENT_TARGET)", 0, NULL, origin, RULE_ARCHS_STANDARD) ||
        put(r, L_DEFAULT, "IS_UNOPTIMIZED_BUILD", "$(GCC_OPTIMIZATION_LEVEL)", 0, NULL, origin, RULE_UNOPTIMIZED) ||
        put(r, L_RULE, "ARCHS", "$(inherited)", 0, NULL, origin, RULE_VALID_ARCHS) ||
        put(r, L_RULE, "GCC_VERSION", "$(inherited)", 0, NULL, origin, RULE_COMPILER) ||
        put(r, L_RULE, "HEADER_SEARCH_PATHS", "$(BUILT_PRODUCTS_DIR)/include $(inherited)", 0, NULL, origin,
            RULE_SEARCH_PATHS) ||
        put(r, L_RULE, "FRAMEWORK_SEARCH_PATHS", "$(BUILT_PRODUCTS_DIR) $(inherited)", 0, NULL, origin,
            RULE_SEARCH_PATHS) ||
        put(r, L_RULE, "LIBRARY_SEARCH_PATHS", "$(BUILT_PRODUCTS_DIR) $(inherited)", 0, NULL, origin,
            RULE_SEARCH_PATHS))
        return -1;
    for (i = 0; i < 2; i++) {
        Ent *e;
        name = i ? "LLVM_TARGET_TRIPLE_OS_VERSION_NO" : "LLVM_TARGET_TRIPLE_OS_VERSION";
        e = find(r->s, name);
        if (!e || !e->lv[L_DEFAULT]) return fail(r, "drydock's Xcode %s defaults table has no %s", r->s->xcode, name);
        e->lv[L_DEFAULT]->rule = RULE_DEPLOYMENT;
    }
    return 0;
}

/* The built-ins, as Xcode 27.2 derives them (read off the goldens); the options' directories stand above every level,
 * as the capture's command-line SYMROOT and OBJROOT do, and SDKROOT is the SDK's path, as Xcode resolves it. */
static int builtins(R *r, const XProject *p, const char *target) {
    const XSettingsOpts *o = r->o;
    const BpNode *root = xp_object(p, xp_root_id(p));
    const char *dirpath = str_at(root, "projectDirPath"), *xp = xp_path(p), *base, *file, *name;
    size_t n = strlen(xp);
    while (n > 1 && xp[n - 1] == '/') n--;
    for (base = xp + n; base > xp && base[-1] != '/'; base--) {}
    if (dirpath && *dirpath) return fail(r, "the project's projectDirPath is %s; no golden pins PROJECT_DIR then", dirpath);
    if ((size_t)(xp + n - base) <= strlen(".xcodeproj") || strncmp(xp + n - strlen(".xcodeproj"), ".xcodeproj", strlen(".xcodeproj")))
        return fail(r, "%s is not named NAME.xcodeproj", xp);
    if (!(file = kfmt(r, "%s/%.*s", xp_dir(p), (int)(xp + n - base), base)) ||
        !(name = kfmt(r, "%.*s", (int)(xp + n - base - (long)strlen(".xcodeproj")), base)))
        return -1;
    if (builtin(r, L_OPT, "SYMROOT", o->build_dir, 1, "--build-dir") ||
        builtin(r, L_OPT, "OBJROOT", o->build_dir, 1, "--build-dir") ||
        builtin(r, L_OPT, "SDKROOT", o->sdk_path, 1, "--sdk-path") ||
        builtin(r, L_OPT, "DEVELOPER_DIR", o->developer_dir, 1, "--developer-dir") ||
        builtin(r, L_BUILTIN, "PROJECT_DIR", xp_dir(p), 1, NULL) ||
        builtin(r, L_BUILTIN, "SRCROOT", "$(PROJECT_DIR)", 0, NULL) ||
        builtin(r, L_BUILTIN, "SOURCE_ROOT", "$(PROJECT_DIR)", 0, NULL) ||
        builtin(r, L_BUILTIN, "PROJECT_NAME", name, 1, NULL) ||
        builtin(r, L_BUILTIN, "PROJECT_FILE_PATH", file, 1, NULL) ||
        builtin(r, L_BUILTIN, "TARGET_NAME", target, 1, NULL) ||
        builtin(r, L_BUILTIN, "TARGETNAME", "$(TARGET_NAME)", 0, NULL) ||
        builtin(r, L_BUILTIN, "PRODUCT_NAME", "", 1, NULL) ||
        builtin(r, L_BUILTIN, "CONFIGURATION", r->config, 1, NULL) ||
        builtin(r, L_BUILTIN, "PLATFORM_NAME", "macosx", 1, NULL) ||
        builtin(r, L_BUILTIN, "CURRENT_ARCH", o->arch ? o->arch : "undefined_arch", 1, NULL) ||
        builtin(r, L_BUILTIN, "ARCHS", "$(ARCHS_STANDARD)", 0, NULL) ||
        builtin(r, L_BUILTIN, "SDK_DIR", "$(SDKROOT)", 0, NULL) ||
        builtin(r, L_BUILTIN, "CONFIGURATION_BUILD_DIR", "$(SYMROOT)/$(CONFIGURATION)", 0, NULL) ||
        builtin(r, L_BUILTIN, "BUILT_PRODUCTS_DIR", "$(CONFIGURATION_BUILD_DIR)", 0, NULL) ||
        builtin(r, L_BUILTIN, "TARGET_BUILD_DIR", "$(CONFIGURATION_BUILD_DIR)", 0, NULL) ||
        builtin(r, L_BUILTIN, "PROJECT_TEMP_DIR", "$(OBJROOT)/$(PROJECT_NAME).build", 0, NULL) ||
        builtin(r, L_BUILTIN, "TARGET_TEMP_DIR", "$(PROJECT_TEMP_DIR)/$(CONFIGURATION)/$(TARGET_NAME).build", 0, NULL) ||
        builtin(r, L_BUILTIN, "DERIVED_FILE_DIR", "$(TARGET_TEMP_DIR)/DerivedSources", 0, NULL) ||
        builtin(r, L_BUILTIN, "DERIVED_FILES_DIR", "$(DERIVED_FILE_DIR)", 0, NULL))
        return -1;
    return 0;
}

static int by_name(const void *a, const void *b) {
    return strcmp((*(Ent *const *)a)->name, (*(Ent *const *)b)->name);
}

static int resolve(R *r, const XProject *p, size_t target) {
    const XTarget *t = xp_target(p, target);
    const BpNode *root, *tobj;
    const BpNode *tcfg, *pcfg;
    const char *tid, *tcid = NULL, *pcid = NULL;
    char *who;
    size_t i;
    if (!t || !(tid = xp_target_id(p, target)) || !(tobj = xp_object(p, tid)) || !(root = xp_object(p, xp_root_id(p))))
        return fail(r, "no target %lu", (unsigned long)target);
    if (strcmp(r->sdk, "macosx") != 0)
        return fail(r, "--sdk %s (the options): no golden pins an SDK other than macosx, its built-ins or its conditions",
                    r->sdk);
    if (era(r, p)) return -1;
    {
        /* The table's defaults are a static library's; what each product type a golden has refuses is the table's. */
        const char *type = NULL;
        char have[512];
        size_t used = 0;
        r->kind = str_at(tobj, "productType");
        for (i = 0; r->kind && (type = xd_product_type(r->s->xcode, i)); i++)
            if (strcmp(r->kind, type) == 0) break;
        if (!r->kind || !type) {
            have[0] = 0;
            for (i = 0; (type = xd_product_type(r->s->xcode, i)); i++) {
                int k = snprintf(have + used, sizeof have - used, "%s%s", i ? ", " : "", type);
                if (k < 0 || (size_t)k >= sizeof have - used) break;
                used += (size_t)k;
            }
            return fail(r, "target %s is a %s; drydock checked Xcode %s's defaults only for %s", t->name,
                        r->kind ? r->kind : "target with no productType", r->s->xcode, have);
        }
    }
    if (!r->config) {
        const BpNode *list = xp_object(p, str_at(root, "buildConfigurationList"));
        if (!(r->config = str_at(list, "defaultConfigurationName")))
            return fail(r, "the project names no defaultConfigurationName; give --configuration");
    }
    if (!(who = kfmt(r, "target %s", t->name)) || !(r->s->kind = kdup(r, r->kind))) return -1;
    if (!(tcfg = config_of(r, p, who, str_at(tobj, "buildConfigurationList"), &tcid))) return -1;
    if (!(pcfg = config_of(r, p, "the project", str_at(root, "buildConfigurationList"), &pcid))) return -1;
    if (builtins(r, p, t->name) || defaults(r) || dict_level(r, L_TARGET, tcfg, tcid, "target") ||
        xcconfig_level(r, p, L_TARGET_XC, tcfg, "target-xcconfig") || dict_level(r, L_PROJECT, pcfg, pcid, "project") ||
        xcconfig_level(r, p, L_PROJECT_XC, pcfg, "project-xcconfig"))
        return -1;
    {
        /* A level setting a name of the directory chain the table flattens: what drydock derives from it would not
         * follow it, as Xcode's would. */
        const char *name;
        for (i = 0; (name = xd_chain(r->s->xcode, i)); i++) {
            Ent *e = find(r->s, name);
            int lv = e ? top_level(e, L_OPT + 1) : -1;
            if (lv >= L_TARGET && lv <= L_PROJECT_XC &&
                refuse_key(r, name, "%s (%s): drydock derives Xcode %s's directories without it, so they would not follow "
                            "it; no golden pins %s set", name, e->lv[lv]->origin, r->s->xcode, name) < 0)
                return -1;
        }
    }
    {
        /* A product type whose defaults hold the testing search paths, as a unit test's do (settings-unit-test's
         * Tests: SYSTEM_FRAMEWORK_SEARCH_PATHS and LIBRARY_SEARCH_PATHS, as their values print), with no reference to
         * what Xcode makes them of: a level setting one of these would not move them, as it would Xcode's. */
        static const char *const kTesting[] = {"ENABLE_TESTING_SEARCH_PATHS", "TEST_FRAMEWORK_SEARCH_PATHS",
                                               "TEST_LIBRARY_SEARCH_PATHS"};
        const char *name, *value;
        int testing = 0;
        for (i = 0; (name = xd_typed(r->s->xcode, r->kind, i, &value)); i++)
            if (strcmp(name, "ENABLE_TESTING_SEARCH_PATHS") == 0) testing = 1;
        for (i = 0; testing && i < sizeof kTesting / sizeof *kTesting; i++) {
            Ent *e = find(r->s, kTesting[i]);
            int lv = e ? top_level(e, L_OPT + 1) : -1;
            if (lv >= L_TARGET && lv <= L_PROJECT_XC &&
                refuse_key(r, kTesting[i], "%s (%s) for a %s: drydock gives Xcode %s's testing search paths without "
                            "it, so they would not follow it; no golden pins it set", kTesting[i], e->lv[lv]->origin,
                            r->kind, r->s->xcode) < 0)
                return -1;
        }
    }
    /* Every setting, expanded; a built-in that needs an option not given is left out, and anything else refused. */
    if (!(r->s->shown = malloc((r->s->n ? r->s->n : 1) * sizeof *r->s->shown))) return oom(r);
    for (i = 0; i < r->s->cap; i++) {
        Ent *e = r->s->slots[i];
        const char *v;
        size_t vn;
        unsigned d;
        int tl;
        if (!e || e->croot || (tl = top_level(e, 0)) < 0) continue;
        if (value_at(r, e, tl, &v, &vn, &d)) {
            /* Needing an option not given, a built-in or default is left out; the census goes on past the rest. */
            int left_out = r->need_failed && !project_set(e, tl);
            if (r->census && !r->fatal && !left_out) {
                r->failed = r->need_failed = 0;
                r->cycle_at = -1;
                continue;
            }
            if (!left_out) return -1;
            r->failed = r->need_failed = 0;
            r->cycle_at = -1;
            if (!(e->refused = kdup(r, r->census ? r->msg : r->why))) return -1;
            continue;
        }
        e->shown = 1;
        r->s->shown[r->s->nshown++] = e;
    }
    qsort(r->s->shown, r->s->nshown, sizeof *r->s->shown, by_name);
    /* Left out, not refused: a built-in for want of an option, or a name the target's own levels set or refer to. */
    if (!(r->s->unresolved = malloc((r->s->n ? r->s->n : 1) * sizeof *r->s->unresolved))) return oom(r);
    for (i = 0; i < r->s->cap; i++) {
        Ent *e = r->s->slots[i];
        int tl, lv, own = 0;
        if (!e || e->shown || !e->refused || e->croot || (tl = top_level(e, 0)) < 0) continue;
        for (lv = L_TARGET; lv <= L_PROJECT_XC; lv++)
            if (e->lv[lv]) own = 1;
        if (own || e->touched || tl == L_OPT || tl == L_BUILTIN) r->s->unresolved[r->s->nunresolved++] = e;
    }
    qsort(r->s->unresolved, r->s->nunresolved, sizeof *r->s->unresolved, by_name);
    return 0;
}

int xs_resolve(const XProject *p, size_t target, const XSettingsOpts *o, XSettings **out, char *why, size_t whysz) {
    R r;
    static const XSettingsOpts none;
    memset(&r, 0, sizeof r);
    *out = NULL;
    if (!(r.s = calloc(1, sizeof *r.s))) { snprintf(why, whysz, "out of memory"); return 1; }
    r.o = o ? o : &none;
    r.s->opts = *r.o;
    r.config = r.o->configuration;
    r.sdk = r.o->sdk ? r.o->sdk : "macosx";
    r.why = why;
    r.whysz = whysz;
    r.cap = xp_output_cap();
    r.cycle_at = -1;
    if (xp_target(p, target) && !(r.s->target = kdup(&r, xp_target(p, target)->name))) {
        xs_free(r.s);
        return 1;
    }
    if (r.o->census) {
        const XTarget *t = xp_target(p, target);
        if (!(r.where = t ? kfmt(&r, "target %s", t->name) : kfmt(&r, "target %lu", (unsigned long)target))) {
            xs_free(r.s);
            return 1;
        }
        r.census = r.o->census;
    }
    if (resolve(&r, p, target) || r.failed) {
        if (!r.failed) snprintf(why, whysz, "out of memory");
        xs_free(r.s);
        return 1;
    }
    *out = r.s;
    return r.nadded != 0;
}

size_t xs_count(const XSettings *s) { return s->nshown; }
const char *xs_name(const XSettings *s, size_t i) { return i < s->nshown ? s->shown[i]->name : NULL; }

static int shown_level(const Ent *e) {
    int lv;
    for (lv = 0; lv < NLEVELS; lv++)
        if (e->lv[lv]) return lv;
    return 0;
}

/* Where the value is set: a rule's, the level below it that sets the setting, if one does above the defaults. */
static int origin_level(const Ent *e) {
    int lv = shown_level(e), below = lv == L_RULE ? top_level(e, L_RULE + 1) : -1;
    return below >= 0 && below < L_DEFAULT ? below : lv;
}

const char *xs_value(const XSettings *s, size_t i) {
    const Ent *e;
    if (i >= s->nshown) return NULL;
    e = s->shown[i];
    return e->memo[shown_level(e)] ? e->memo[shown_level(e)] : "";
}

const char *xs_origin(const XSettings *s, size_t i) {
    return i < s->nshown ? s->shown[i]->lv[origin_level(s->shown[i])]->origin : NULL;
}

const char *xs_get(const XSettings *s, const char *name) {
    const Ent *e = find(s, name);
    if (!e || !e->shown) return NULL;
    return e->memo[shown_level(e)] ? e->memo[shown_level(e)] : "";
}

const char *xs_spliced(const XSettings *s, const char *name) {
    const Ent *e = find(s, name);
    return e && e->shown ? e->spliced[shown_level(e)] : NULL;
}

const char *xs_split_in(const XSettings *s, const char *name) {
    const Ent *e = find(s, name);
    return e && e->shown ? e->split_in[shown_level(e)] : NULL;
}

const unsigned char *xs_kept(const XSettings *s, const char *name, const char **from) {
    const Ent *e = find(s, name);
    *from = e && e->shown ? e->kept_from[shown_level(e)] : NULL;
    return e && e->shown ? e->kept[shown_level(e)] : NULL;
}

int xs_unresolved(const XSettings *s, size_t i, const char **name, const char **reason) {
    if (i >= s->nunresolved) return 0;
    *name = s->unresolved[i]->name;
    *reason = s->unresolved[i]->refused;
    return 1;
}

const char *xs_target(const XSettings *s) { return s->target ? s->target : ""; }
const char *xs_xcode(const XSettings *s) { return s->xcode; }
const char *xs_product_type(const XSettings *s) { return s->kind; }
const XSettingsOpts *xs_opts(const XSettings *s) { return &s->opts; }

int xs_refused(const XSettings *s, const char *name, const char **reason) {
    const Ent *e = find(s, name);
    if (!e || e->shown || !e->refused) return 0;
    if (reason) *reason = e->refused;
    return 1;
}

void xs_free(XSettings *s) {
    size_t i;
    int lv;
    if (!s) return;
    for (i = 0; i < s->cap; i++)
        if (s->slots[i]) {
            for (lv = 0; lv < NLEVELS; lv++) {
                free(s->slots[i]->memo[lv]);
                free(s->slots[i]->kept[lv]);
            }
            free(s->slots[i]);
        }
    free(s->slots);
    free(s->shown);
    free(s->unresolved);
    for (i = 0; i < s->nstrs; i++) free(s->strs[i]);
    free(s->strs);
    free(s);
}
