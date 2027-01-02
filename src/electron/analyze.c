#include "electron/analyze.h"
#include "electron/uses.h"
#include "electron/hfsname.h"
#include "script.h"
#include "verdict/inventory.h"
#include "verdict/plist.h"
#include "verdict/run.h"

#include <fcntl.h>
#include <inttypes.h>
#include <mach-o/loader.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

#define FRAMEWORK "Contents/Frameworks/Electron Framework.framework"
#define PLIST "Contents/Info.plist"
#define PLIST_MAX ((size_t)64 << 20)
#define FRAMEWORK_MAX ((size_t)2 << 30)
#define ONLY_ASAR "only_load_app_from_asar"
/* 10.9.5's LaunchServices refuses an app that asks for 10.9.6. */
#define LAST_10_9 0x000A0905u

static int said(const et_member *m, const char *problem) { return m->problem && !strcmp(m->problem, problem); }
static int alias_equal(const char *actual, const char *wanted, void *ctx) {
    const ec_content *content = ctx;
    char *a = hn_fold(content, actual), *b = hn_fold(content, wanted);
    int result = a && b ? !strcmp(a, b) : -1;
    free(a);
    free(b);
    return result;
}
static int is_shut(const et_member *m) { return m->kind == MW_ZIP || m->kind == MW_AR; }
/* Whether the converted bundle has M, apart from the copy in X.asar.unpacked of what X.asar lists. */
static int stays(const et_member *m) { return !m->removed && m->twin == ET_NONE; }

static int exists(const char *app, const char *below, int folder) {
    size_t n = strlen(app) + strlen(below) + 2;
    char *path = malloc(n);
    struct stat st;
    int rc;
    if (!path) return -1;
    snprintf(path, n, "%s/%s", app, below);
    rc = !stat(path, &st) && (!folder || S_ISDIR(st.st_mode));
    free(path);
    return rc;
}

/* --- Info.plist --- */

/* The bytes of the file at PATH. 0, 1 when there is none that can be read, -1. */
static int bytes_at(const et_tree *t, const char *path, size_t max, size_t *at, uint8_t **b, size_t *n) {
    int rc = et_open(t, 0, path, at);
    if (rc) return rc < 0 ? -1 : 1;
    return et_bytes(t, *at, max, b, n);
}

static int plist_at(const et_tree *t, const char *path, size_t *at, BpNode **root) {
    uint8_t *b = NULL;
    size_t n;
    char why[256];
    int rc = bytes_at(t, path, PLIST_MAX, at, &b, &n);
    *root = NULL;
    if (rc) return rc;
    rc = vd_plist_read(b, n, root, why, sizeof why);
    free(b);
    if (rc && !strcmp(why, "out of memory")) return -1;
    if (!rc && bp_type(*root) != BP_DICT) { bp_free(*root); *root = NULL; rc = 1; }
    return rc != 0;
}

static int is_identifier(const char *s) {
    size_t n = strlen(s);
    if (!n || n > 255) return 0;
    for (;; s++) {
        size_t k = strspn(s, "0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz_-");
        if (!k) return 0;
        s += k;
        if (*s != '.') return !*s;
    }
}

static int minimum(ea_report *r, const char *key, const char *v) {
    uint32_t version;
    if (!v) return 0;
    if (ms_parse_version(v, &version, NULL))
        return ea_add(r, EA_WILL_ADAPT, "minimum-system", PLIST, NULL, "%s is \"%.64s\", which isn't a version.", key, v);
    return version <= LAST_10_9 ? 0
         : ea_add(r, EA_WILL_ADAPT, "minimum-system", PLIST, NULL, "%s asks for macOS %.64s.", key, v);
}

static int read_info(ea_report *r) {
    BpNode *root;
    const BpNode *by_arch;
    const char *id, *version, *exe;
    size_t at;
    int rc = plist_at(&r->tree, PLIST, &at, &root);
    if (rc < 0) return -1;
    if (rc) {
        if (et_find(&r->tree, PLIST) == ET_NONE)
            return ea_add(r, EA_UNSUPPORTED, "bundle-identifier", PLIST, NULL, "The app has no Info.plist, so it has no identifier.")
                || ea_add(r, EA_UNRESOLVED, "not-read", PLIST, NULL, "It isn't there, so the app's program isn't known.");
        return ea_add(r, EA_UNRESOLVED, "bundle-identifier", PLIST, NULL, "It can't be read as a property list, so the app's identifier isn't known.")
            || ea_add(r, EA_UNRESOLVED, "not-read", PLIST, NULL, "It can't be read as a property list.");
    }
    id = vd_plist_string(vd_plist_last(root, "CFBundleIdentifier"));
    version = vd_plist_string(vd_plist_last(root, "CFBundleShortVersionString"));
    exe = vd_plist_string(vd_plist_last(root, "CFBundleExecutable"));
    by_arch = vd_plist_last(root, "LSMinimumSystemVersionByArchitecture");
    if (!id) rc = ea_add(r, EA_UNSUPPORTED, "bundle-identifier", PLIST, NULL, "It has no CFBundleIdentifier.");
    else if (!is_identifier(id))
        rc = ea_add(r, EA_UNSUPPORTED, "bundle-identifier", PLIST, NULL, "CFBundleIdentifier is \"%.255s\", which conversion doesn't take.", id);
    else if (!(r->identifier = strdup(id))) rc = -1;
    if (!rc && version && *version && strlen(version) <= 255 && !(r->version = strdup(version))) rc = -1;
    if (!rc && exe && *exe && strlen(exe) <= 255 && !strchr(exe, '/') && strcmp(exe, ".") && strcmp(exe, ".."))
        rc = (r->executable = strdup(exe)) ? 0 : -1;
    else if (!rc)
        rc = ea_add(r, EA_UNRESOLVED, "not-read", PLIST, NULL, "CFBundleExecutable doesn't name the app's program.");
    if (!rc) rc = minimum(r, "LSMinimumSystemVersion", vd_plist_string(vd_plist_last(root, "LSMinimumSystemVersion")));
    if (!rc && by_arch && bp_type(by_arch) == BP_DICT)
        rc = minimum(r, "LSMinimumSystemVersionByArchitecture for Intel", vd_plist_string(vd_plist_last(by_arch, "x86_64")));
    bp_free(root);
    return rc;
}

/* --- the framework --- */

static int evidence(ea_report *r, size_t member, const char *format, const char *a, const char *b) {
    char text[256];
    ea_evidence *e = &r->evidence[r->nevidence];
    snprintf(text, sizeof text, format, a, b);
    e->member = member;
    if (!(e->text = strdup(text))) return -1;
    r->nevidence++;
    return 0;
}

static int read_framework(ea_report *r) {
    static const char *const what[] = {"Electron", "Chrome", "Node"};
    static const char *const code[] = {"electron-version", "chrome-version", "node-version"};
    ef_info *f = &r->framework;
    BpNode *root;
    uint8_t *b = NULL;
    size_t n, at, info;
    const char *version = NULL, *none = NULL;
    int rc = plist_at(&r->tree, FRAMEWORK "/Resources/Info.plist", &info, &root);
    if (rc < 0) return -1;
    if (root) version = vd_plist_string(vd_plist_last(root, "CFBundleVersion"));
    rc = bytes_at(&r->tree, FRAMEWORK "/Electron Framework", FRAMEWORK_MAX, &at, &b, &n);
    if (rc > 0) none = "the framework's own program can't be read";
    else if (!rc) rc = ef_read(r->tree.content, b, n, version, f);
    free(b);
    if (rc >= 0) rc = 0;
    if (!rc && *f->v.electron)
        rc = evidence(r, at, "Chrome/%s Electron/%s", f->v.chrome, f->v.electron)
          || evidence(r, info, "CFBundleVersion %s%s", version, "");
    if (!rc && *f->v.node) rc = evidence(r, at, "node-v%s-headers.tar.gz%s", f->v.node, "");
    bp_free(root);
    for (int i = 0; i < 3 && !rc; i++)
        if (none || f->why[i])
            rc = ea_add(r, EA_UNRESOLVED, code[i], FRAMEWORK, NULL, "The version of %s isn't known: %s.", what[i], none ? none : f->why[i]);
    if (!rc && (none || f->fuse_why))
        rc = ea_add(r, EA_UNRESOLVED, "fuses", FRAMEWORK, NULL, "Electron's fuses aren't known: %s.", none ? none : f->fuse_why);
    return rc;
}

static const char *known_id(const ea_report *r, const char *id) { return ec_has_id(r->tree.content, id) ? id : NULL; }

static int judge_versions(ea_report *r) {
    const ec_content *c = r->tree.content;
    const char *electron = r->framework.v.electron, *node = r->framework.v.node;
    const ec_node *to;
    char *end;
    long major, minor;
    if (*electron && !ec_release_known(c, electron)
        && ea_add(r, EA_UNSUPPORTED, "electron-release", FRAMEWORK, NULL, "Drydock's tables don't have Electron %s.", electron))
        return -1;
    if (!*node) return 0;
    major = strtol(node, &end, 10);
    minor = strtol(end + 1, NULL, 10);
    to = ec_node_for(c, major > 1000000 ? 1000000 : (int)major);
    if (to->major != major)
        return ea_add(r, EA_UNRESOLVED, "node-major", "", known_id(r, "cap:node-major"),
                      "The app was made for Node %s, and it would run on Node %d.", node, to->major);
    return minor <= to->minor ? 0
         : ea_add(r, EA_UNRESOLVED, "node-minor", "", known_id(r, "cap:node-minor"),
                  "The app was made for Node %s, and it may run on one as old as %d.%d.", node, to->major, to->minor);
}

static ep_fuse only_asar(const ef_info *f) {
    if (!*f->v.electron || f->fuse_why) return EP_FUSE_UNKNOWN;
    for (size_t i = 0; i < f->nfuse; i++)
        if (!strcmp(f->fuse[i].name, ONLY_ASAR)) return f->fuse[i].state == '1' ? EP_FUSE_ON : EP_FUSE_OFF;
    return EP_FUSE_OFF;
}

/* --- what is left out --- */

static int leave_out(ea_report *r, size_t i, const char *reason) {
    et_tree *t = &r->tree;
    size_t lo, hi;
    if (t->m[i].removed) return 0;
    if (r->nremoved == r->cap_removed) {
        size_t cap = r->cap_removed ? 2 * r->cap_removed : 32;
        ea_removal *more = realloc(r->removed, cap * sizeof *more);
        if (!more) return -1;
        r->removed = more;
        r->cap_removed = cap;
    }
    r->removed[r->nremoved++] = (ea_removal){i, reason};
    t->m[i].removed = 1;
    if (t->m[i].kind != MW_DIR && t->m[i].kind != MW_ASAR) return 0;
    if (et_below(t, t->m[i].path, &lo, &hi)) return -1;
    for (; lo < hi; lo++) t->m[t->by_path[lo]].removed = 1;
    return 0;
}

static int leave_out_electron(ea_report *r) {
    static char app[] = "A";
    char *const bundle[] = {app};
    et_tree *t = &r->tree;
    size_t frameworks, i;
    int rc = et_open(t, 0, "Contents/Frameworks", &frameworks);
    if (rc < 0) return -1;
    for (i = 0; i < t->n && !rc; i++) {
        const et_member *m = &t->m[i];
        char *address;
        if (m->parent != frameworks || m->archive != ET_NONE) continue;
        if (!(address = malloc(strlen(m->path) + 3))) return -1;
        strcpy(address, "A/");
        strcat(address, m->path);
        if (vd_electron_runtime(address, bundle, 1))
            rc = leave_out(r, i, strcmp(et_name(m), "Electron Framework.framework") ? "It is Electron's helper." : "It is Electron.");
        free(address);
    }
    if (rc > 0) rc = 0;
    if (!rc && r->executable) {
        size_t macos;
        if ((rc = et_open(t, 0, "Contents/MacOS", &macos)) < 0) return -1;
        if (rc == ET_FOUND) {
            if (et_child(t, macos, r->executable, 0, &i)) return -1;
            if (i != ET_NONE) return leave_out(r, i, "The converted app has its own launcher.");
        }
        rc = 0;
    }
    return rc;
}

static int is_arm(const char *name) { return !strcmp(name, "app-arm64.asar") || !strcmp(name, "app-arm64"); }

/* Whether Resources' entry I, named NAME, is somewhere that an app's code is put. */
static int holds_code(const et_member *m, const char *name) {
    size_t n = strlen(name);
    if (!strcasecmp(name, "app") || !strcasecmp(name, "app.asar")) return 1;
    return (m->kind == MW_ASAR && n > 9 && !strncmp(name, "app-", 4) && !strcmp(name + n - 5, ".asar"))
        || (m->kind == MW_DIR && (!strcmp(name, "app-x64") || !strcmp(name, "app-arm64")));
}

static int leave_out_code(ea_report *r) {
    et_tree *t = &r->tree;
    const ep_payload *p = &r->payload;
    size_t dir = p->resources;
    if (p->chosen == ET_NONE) return 0;
    for (size_t i = 0; i < t->n; i++) {
        const char *name = et_name(&t->m[i]), *why;
        size_t with;
        char *unpacked;
        int rc;
        if (t->m[i].parent != dir) continue;
        if (!strcmp(name, "default_app.asar")) {
            if (leave_out(r, i, "It is Electron's own, for when there is no app.")) return -1;
            continue;
        }
        if (i == p->chosen || i == p->code || !holds_code(&t->m[i], name)) continue;
        why = i == p->root ? "It only loads the code beside it." : is_arm(name) ? "It is for Macs with Apple silicon."
            : "Electron doesn't load it.";
        if (p->universal && !strcasecmp(name, "app")) {
            /* the app is refused for it */
            if (ea_add(r, EA_NOTE, "payload-not-loaded", t->m[i].path, NULL, "%s", why)) return -1;
            continue;
        }
        if (ea_add(r, EA_NOTE, "payload-not-loaded", t->m[i].path, NULL, "%s The converted app doesn't have it.", why)
            || leave_out(r, i, why)) return -1;
        if (t->m[i].kind != MW_ASAR) continue;
        if (!(unpacked = malloc(strlen(name) + 10))) return -1;
        strcpy(unpacked, name);
        strcat(unpacked, ".unpacked");
        rc = et_child(t, dir, unpacked, 1, &with);
        free(unpacked);
        if (rc || (with != ET_NONE && leave_out(r, with, "It belongs to an archive that is left out."))) return -1;
    }
    return 0;
}

/* --- the payload --- */

static int judge_payload(ea_report *r) {
    const et_tree *t = &r->tree;
    const ep_payload *p = &r->payload;
    size_t app = ET_NONE, arm = ET_NONE, arm_dir = ET_NONE, stock = ET_NONE;
    const char *place;
    if (p->unsure) return ea_add(r, EA_UNRESOLVED, "payload-order", "Contents/Resources", NULL, "%s", p->why);
    if (p->resources != ET_NONE
        && (et_child(t, p->resources, "app", 1, &app) || et_child(t, p->resources, "app-arm64.asar", 1, &arm)
            || et_child(t, p->resources, "app-arm64", 1, &arm_dir) || et_child(t, p->resources, "default_app.asar", 1, &stock)))
        return -1;
    if (p->chosen == ET_NONE)
        return ea_add(r, EA_UNSUPPORTED, "no-payload", "Contents/Resources", NULL,
                      arm != ET_NONE || arm_dir != ET_NONE ? "The app's code is only for Macs with Apple silicon."
                      : app != ET_NONE && only_asar(&r->framework) == EP_FUSE_ON
                          ? "This app's Electron only loads app.asar, and there is none that it can load."
                      : stock != ET_NONE ? "This is Electron without an app: it only has default_app.asar."
                      : "There is no app or app.asar that Electron can load.");
    place = t->m[p->chosen].path;
    if (p->universal && app != ET_NONE
        && ea_add(r, EA_UNSUPPORTED, "app-name-taken", t->m[app].path, NULL,
                  "The converted app needs this name for a link to %s.", et_name(&t->m[p->chosen])))
        return -1;
    switch (p->main_state) {
    case EP_OK: return 0;
    case EP_OUTSIDE: return ea_add(r, EA_UNSUPPORTED, "main-outside", place, NULL, "%s", p->why);
    case EP_MISSING: return ea_add(r, EA_UNSUPPORTED, "main-missing", place, NULL, "%s", p->why);
    default: return ea_add(r, EA_UNRESOLVED, "main-missing", place, NULL, "%s", p->why);
    }
}

/* A disk path can cancel a component with .. only after entering an ordinary directory. */
static int unsafe_parent_step(const et_tree *t, size_t root, size_t at, const char *path) {
    char *copy, *state, *part;
    int rc = 0;
    if (!strstr(path, "..")) return 0;
    if (!(copy = strdup(path))) return -1;
    for (part = strtok_r(copy, "/", &state); part; part = strtok_r(NULL, "/", &state)) {
        if (!strcmp(part, ".")) continue;
        if (!strcmp(part, "..")) {
            if (at == ET_NONE || at == root) { rc = 1; break; }
            at = t->m[at].parent;
        } else if (at != ET_NONE) {
            if (et_child(t, at, part, 1, &at)) { rc = -1; break; }
            if (at != ET_NONE && (t->m[at].kind != MW_DIR || t->m[at].problem)) at = ET_NONE;
        }
    }
    free(copy);
    return rc;
}

/* A disk link starts at its parent, an ASAR link at the archive root. Compare one hop on both sides. */
static int links_differ(const et_tree *t, size_t dir, const et_member *h, const et_member *e) {
    const char *parent = t->m[h->parent].path + strlen(t->m[dir].path);
    char *disk, *archive, *left, *right;
    int outside, rc;
    if (!h->link_text || !e->link_text || h->link_text[0] == '/' || e->link_text[0] == '/') return 1;
    rc = unsafe_parent_step(t, dir, h->parent, h->link_text);
    if (rc) return rc;
    disk = et_plain(parent, h->link_text, &outside);
    if (!disk) return outside ? 1 : -1;
    archive = et_plain("", e->link_text, &outside);
    if (!archive) { free(disk); return outside ? 1 : -1; }
    left = hn_fold(t->content, disk);
    right = hn_fold(t->content, archive);
    rc = left && right ? strcmp(left, right) != 0 : -1;
    free(left);
    free(right);
    free(disk);
    free(archive);
    return rc;
}

/* Why H, on the disk below X.asar.unpacked, isn't E, X.asar's entry for it; or NULL. */
static const char *differs(const et_member *h, const et_member *e) {
    if (h->kind == MW_LINK) return "It is a link, and in the archive it isn't one.";
    if (e->kind == MW_LINK) return "In the archive it is a link.";
    if ((h->kind == MW_DIR) != (e->kind == MW_DIR)) return "It is a folder in one place, and a file in the other.";
    if (h->kind == MW_DIR || e->unpacked || (h->size == e->size && !memcmp(h->sha256, e->sha256, 32))) return NULL;
    return "The archive has this file too, with other contents.";
}

static int judge_unpacked(ea_report *r) {
    const et_tree *t = &r->tree;
    size_t code = r->payload.code, lo, hi, dir;
    char *path;
    int rc;
    if (r->payload.chosen == ET_NONE || t->m[code].kind != MW_ASAR) return 0;
    for (size_t i = 0; i < t->n; i++)
        if (t->m[i].archive == code && said(&t->m[i], "unpacked file missing")
            && ea_add(r, EA_UNRESOLVED, "unpacked-missing", t->m[i].path, NULL,
                      "The archive lists this file as one beside it, and it isn't there."))
            return -1;
    if (!(path = malloc(strlen(t->m[code].raw) + 10))) return -1;
    strcpy(path, t->m[code].raw);
    strcat(path, ".unpacked");
    rc = et_child(t, t->m[code].parent, path, 1, &dir);
    free(path);
    if (rc) return -1;
    if (dir == ET_NONE) return 0;
    if (t->m[dir].kind != MW_DIR)
        return ea_add(r, EA_UNSUPPORTED, "unpacked-differs", t->m[dir].path, NULL,
                      "It is %s, and the archive needs a folder.", t->m[dir].kind == MW_LINK ? "a link" : "a file");
    if (et_below(t, t->m[dir].path, &lo, &hi)) return -1;
    for (; lo < hi; lo++) {
        const et_member *m = &t->m[t->by_path[lo]];
        const char *why;
        if (m->archive != ET_NONE || m->odd) continue;
        if (m->twin == ET_NONE) {
            if (m->kind != MW_DIR && ea_add(r, EA_UNSUPPORTED, "unpacked-unlisted", m->path, NULL,
                                            "%s doesn't list it.", et_name(&t->m[code]))) return -1;
            continue;
        }
        const et_member *entry = &t->m[m->twin];
        if (m->kind == MW_LINK && entry->kind == MW_LINK) {
            rc = links_differ(t, dir, m, entry);
            if (rc < 0) return -1;
            why = rc ? "It is a link, and the archive has it as a link to something else." : NULL;
        } else why = differs(m, entry);
        if (why && ea_add(r, EA_UNSUPPORTED, "unpacked-differs", m->path, NULL, "%s", why)) return -1;
    }
    return 0;
}

/* --- names --- */

static int judge_collisions(ea_report *r) {
    const et_tree *t = &r->tree;
    const et_kid *first = NULL;
    for (size_t i = 0; i < t->nnamed; i++) {
        const et_kid *k = &t->named[i];
        if (!stays(&t->m[k->member])) continue;
        if (!first || first->parent != k->parent || strcmp(first->fold, k->fold)) { first = k; continue; }
        if (!strcmp(t->m[first->member].path, t->m[k->member].path)
                ? ea_add(r, EA_UNSUPPORTED, "names-collide", t->m[k->member].path, NULL, "There are two of this name.")
                : ea_add(r, EA_UNSUPPORTED, "names-collide", t->m[k->member].path, NULL,
                         "On a Mac's disk, \"%s\" and \"%s\" are one name.", et_name(&t->m[first->member]), et_name(&t->m[k->member])))
            return -1;
    }
    return 0;
}

/* Whether opening M by the name the converted app uses, its NFC, reaches the name on the disk. */
static int openable(const et_tree *t, const et_member *m) {
    char *disk = hn_stored(t->content, m->raw), *nfc = hn_stored(t->content, et_name(m));
    int rc = disk && nfc ? !strcmp(disk, nfc) : -1;
    free(disk);
    free(nfc);
    return rc;
}

static int judge_names(ea_report *r) {
    const et_tree *t = &r->tree;
    size_t of[2] = {ET_NONE, r->payload.main}, macos;
    if (r->executable) {
        int rc = et_open(t, 0, "Contents/MacOS", &macos);
        if (rc < 0 || (rc == ET_FOUND && et_child(t, macos, r->executable, 0, &of[0]))) return -1;
    }
    for (int k = 0; k < 2; k++)
        for (size_t i = of[k]; i != ET_NONE && i; i = t->m[i].parent) {
            int ok = openable(t, &t->m[i]);
            if (ok < 0) return -1;
            if (!ok && ea_add(r, EA_UNSUPPORTED, "name-not-openable", t->m[i].path, NULL,
                              "A Mac's disk spells this name in a way that the converted app can't open.")) return -1;
        }
    return 0;
}

/* --- the other files --- */

typedef struct { const uint8_t *p; size_t n; } ea_map;

static int map_stage(const char *path, ea_map *m) {
    struct stat st;
    int fd;
    m->p = NULL;
    m->n = 0;
    if (!path || (fd = open(path, O_RDONLY | O_NONBLOCK)) < 0) return 1;
    if (fstat(fd, &st) || !S_ISREG(st.st_mode) || st.st_size <= 0 || (uint64_t)st.st_size > SIZE_MAX) {
        close(fd);
        return 1;
    }
    void *p = mmap(NULL, (size_t)st.st_size, PROT_READ, MAP_PRIVATE, fd, 0);
    close(fd);
    if (p == MAP_FAILED) return 1;
    m->p = p;
    m->n = (size_t)st.st_size;
    return 0;
}

static void unmap_stage(ea_map *m) { if (m->p) munmap((void *)m->p, m->n); }

static int native_facts(ea_report *r, const vd_run_result *vd, size_t vi, en_addon *out) {
    const vd_member *v = &vd->inv.m[vi];
    ea_map own;
    if (map_stage(v->staged, &own)) {
        memset(out, 0, sizeof *out);
        out->kind = EN_UNREADABLE;
        return 0;
    }
    en_linked *linked = calloc(vd->deps.n + 1, sizeof *linked);
    ea_map *mapped = calloc(vd->deps.n + 1, sizeof *mapped);
    if (!linked || !mapped) { free(linked); free(mapped); unmap_stage(&own); return -1; }
    size_t nlinked = 0;
    for (size_t i = 0; i < vd->deps.n; i++) {
        const vd_dep *d = &vd->deps.d[i];
        if (d->loader != vi || d->h || !d->install) continue;
        linked[nlinked].install = d->install;
        if (d->target < vd->inv.n && !strcmp(d->status, "found") &&
            !map_stage(vd->inv.m[d->target].staged, &mapped[nlinked])) {
            linked[nlinked].thin = mapped[nlinked].p;
            linked[nlinked].n = mapped[nlinked].n;
        }
        nlinked++;
    }
    long major = strtol(r->framework.v.node, NULL, 10);
    const ec_node *node = major > 0 && major <= 1000000 ? ec_node_for(r->tree.content, (int)major) : NULL;
    int rc = en_read(node, r->tree.content, own.p, own.n, linked, nlinked, vd->exports, out);
    for (size_t i = 0; i < nlinked; i++) unmap_stage(&mapped[i]);
    free(mapped);
    free(linked);
    unmap_stage(&own);
    return rc;
}

static int native_finding(ea_report *r, ea_native *n, const char *code, const char *why) {
    n->outcome = EA_UNRESOLVED;
    return ea_add(r, EA_UNRESOLVED, code, r->tree.m[n->member].path, NULL, "%s", why);
}

static int addon_rebuild(ea_report *r, ea_native *n, const ec_node *node) {
    const en_addon *a = &n->addon;
    if (a->nrefused) {
        static const char prefix[] = "The addon imports unavailable or mixed Node names: ";
        size_t size = sizeof prefix;
        for (size_t i = 0; i < a->nrefused; i++) {
            size_t length = strlen(a->refused[i]);
            if (size > SIZE_MAX - 3 || length > SIZE_MAX - size - 3) return -1;
            size += length + 2;
        }
        char *why = malloc(size);
        if (!why) return -1;
        size_t at = sizeof prefix - 1;
        memcpy(why, prefix, at);
        for (size_t i = 0; i < a->nrefused; i++) {
            size_t length = strlen(a->refused[i]);
            if (i) { why[at++] = ','; why[at++] = ' '; }
            memcpy(why + at, a->refused[i], length);
            at += length;
        }
        why[at++] = '.';
        why[at] = 0;
        int rc = native_finding(r, n, "addon-rebuild", why);
        free(why);
        return rc;
    }
    if (a->kind == EN_MODULES && node) {
        char why[160];
        snprintf(why, sizeof why, "The addon registers module version %d; this Node uses %d.", a->modules, node->modules);
        return native_finding(r, n, "addon-rebuild", why);
    }
    if (a->kind == EN_NAPI && node) {
        char why[160];
        snprintf(why, sizeof why, "The addon requests Node-API version %d; this Node supports %d.", a->napi, node->napi);
        return native_finding(r, n, "addon-rebuild", why);
    }
    return native_finding(r, n, "addon-rebuild", a->why ? a->why : "The addon registration cannot be used.");
}

static int native_cap(ea_report *r, ea_native *n, const char *code, const char *id, const char *why) {
    n->outcome = EA_UNRESOLVED;
    return ea_add(r, EA_UNRESOLVED, code, r->tree.m[n->member].path, known_id(r, id), "%s", why);
}

static int native_address(const char *address, const vd_member *v) {
    if (!strcmp(address, v->address)) return 1;
    size_t n = strlen(v->address);
    return !strncmp(address, v->address, n) &&
           (!strcmp(address + n, "!x86_64") || !strcmp(address + n, "!x86_64h"));
}

static size_t verdict_index(const et_tree *t, size_t i) {
    size_t s = t->m[i].source;
    return t->m[s != ET_NONE && t->m[s].lent ? s : i].walk_index;
}

static int judge_native(ea_report *r, const vd_run_result *vd) {
    et_tree *t = &r->tree;
    long major = strtol(r->framework.v.node, NULL, 10);
    const ec_node *node = major > 0 && major <= 1000000 ? ec_node_for(t->content, (int)major) : NULL;
    for (size_t order = 0; order < t->n; order++) {
        size_t i = t->by_path[order];
        const et_member *m = &t->m[i];
        if (!stays(m) || (m->kind != MW_MACHO && m->kind != MW_FAT)) continue;
        size_t vi = verdict_index(t, i);
        if (vi >= vd->inv.n) return -1;
        const vd_member *v = &vd->inv.m[vi];
        if (v->only_electron == VD_EL_YES) {
            if (leave_out(r, i, "Only Electron loads it.")) return -1;
            continue;
        }
        if (r->nnative == r->cap_native) {
            size_t cap = r->cap_native ? r->cap_native * 2 : 16;
            ea_native *more = realloc(r->native, cap * sizeof *more);
            if (!more) return -1;
            r->native = more;
            r->cap_native = cap;
        }
        ea_native *n = &r->native[r->nnative++];
        memset(n, 0, sizeof *n);
        n->member = i;
        n->kind = v->filetype == MH_EXECUTE ? "helper" : "library";
        if (v->only_electron == VD_EL_UNKNOWN) {
            if (native_finding(r, n, "native-unplaced", "The native image's load path cannot be established.")) return -1;
            continue;
        }
        int x86 = 0;
        for (size_t k = 0; k < t->nslice; k++)
            if (t->slice[k].member == i && !strncmp(t->slice[k].arch, "x86_64", 6)) x86 = 1;
        if (!x86) {
            char plat[64];
            if (vd_other_platform(m->path, plat)) {
                if (ea_add(r, EA_NOTE, "native-other-platform", m->path, NULL,
                           "It names %s, which the converted Intel app does not load.", plat)) return -1;
            } else if (native_finding(r, n, "native-arch", "The native image has no Intel x86_64 code.")) return -1;
            continue;
        }
        if (native_facts(r, vd, vi, &n->addon)) return -1;
        if (n->addon.registered || (n->addon.kind != EN_NOT_ADDON &&
            (strlen(m->path) >= 5 && !strcmp(m->path + strlen(m->path) - 5, ".node")))) n->kind = "addon";
        for (int pass = 0; pass < 2 && n->outcome == EA_SUPPORTED; pass++)
            for (size_t k = 0; k < vd_findings_n(vd->fs); k++) {
                const vd_finding *f = vd_finding_at(vd->fs, k);
                if (!native_address(f->address, v) || f->severity != (pass ? VD_SPECULATIVE : VD_BLOCKER) ||
                    !strcmp(f->check, "electron") || !strcmp(f->check, "arch")) continue;
                char code[128];
                snprintf(code, sizeof code, "native-%.110s", f->check);
                const char *remedy = f->nrem ? f->rem[0].text : NULL;
                if (remedy && *remedy) {
                    n->outcome = EA_UNRESOLVED;
                    if (ea_add(r, EA_UNRESOLVED, code, m->path, NULL, "%s. %s", f->subject, remedy)) return -1;
                } else if (native_finding(r, n, code, f->subject)) return -1;
                break;
            }
        if (n->outcome != EA_SUPPORTED) continue;
        if (n->addon.kind == EN_REFUSED ||
            (n->addon.kind == EN_MODULES && node && n->addon.modules != node->modules) ||
            (n->addon.kind == EN_NAPI && node && (n->addon.napi < 1 || n->addon.napi > node->napi))) {
            if (addon_rebuild(r, n, node)) return -1;
            continue;
        } else if (n->addon.kind == EN_UNREADABLE) {
            if (native_finding(r, n, "addon-version", n->addon.why ? n->addon.why : "The addon cannot be read.")) return -1;
            continue;
        }
        if (n->addon.cxx != EN_CXX_NONE && n->addon.cxx != EN_CXX_LIBCXX22 &&
            native_finding(r, n, "addon-cxx-runtime", "The native image uses another C++ runtime.")) return -1;
        if (n->outcome != EA_SUPPORTED) continue;
        if (n->kind[0] == 'a' && n->addon.imports_dlopen &&
            native_cap(r, n, "node-addon-lookup", "cap:node-addon-lookup",
                       "The addon looks up functions by name at runtime.")) return -1;
        if (n->kind[0] == 'a' && n->addon.imports_keychain &&
            native_cap(r, n, "node-keychain", "cap:node-keychain",
                       "The addon uses Keychain functions.")) return -1;
    }
    return 0;
}

static int judge_resources(ea_report *r, const vd_run_result *vd) {
    const et_tree *t = &r->tree;
    for (size_t i = 0; i < t->n; i++) {
        const et_member *m = &t->m[i];
        size_t vi = verdict_index(t, i);
        if (!stays(m) || vi >= vd->inv.n) continue;
        const vd_member *v = &vd->inv.m[vi];
        int kind = vd_resource_kind(&vd->inv, vi);
        const char *name = et_name(m);
        size_t len = strlen(name);
        int nib_dir = m->kind == MW_DIR &&
                      ((len >= 4 && !strcmp(name + len - 4, ".nib")) ||
                       (len >= 12 && !strcmp(name + len - 12, ".storyboardc")));
        if (kind != VD_RES_NIB && kind != VD_RES_CAR && !nib_dir) continue;
        for (int pass = 0; pass < 2; pass++) {
            int found = 0;
            for (size_t k = 0; k < vd_findings_n(vd->fs); k++) {
                const vd_finding *f = vd_finding_at(vd->fs, k);
                if (strcmp(f->address, v->address) || f->severity != (pass ? VD_SPECULATIVE : VD_BLOCKER)) continue;
                char code[128];
                snprintf(code, sizeof code, "native-%.110s", f->check);
                ea_outcome outcome = pass ? EA_UNRESOLVED : EA_UNSUPPORTED;
                if (ea_add(r, outcome, code, m->path, NULL, "%s", f->subject)) return -1;
                found = 1;
                break;
            }
            if (found) break;
        }
    }
    return 0;
}

static int judge_files(ea_report *r) {
    const et_tree *t = &r->tree;
    size_t packed = 0, archives = 0, shut = 0;
    for (size_t i = 0; i < t->n; i++) {
        const et_member *m = &t->m[i];
        const char *name = et_name(m);
        if (!stays(m)) continue;
        if (is_shut(m)) {
            archives++;
            packed += m->packed;
            shut += m->problem != NULL;
            continue;
        }
        if (m->problem ? !said(m, "duplicate name") && !said(m, "unpacked file missing") : m->odd) {
            if (ea_add(r, EA_UNRESOLVED, "not-read", m->path, NULL, "It wasn't checked: %s.",
                       m->problem ? m->problem : "no folder on a disk can hold this name")) return -1;
        }
        if (m->remote_hit && ea_add(r, EA_UNSUPPORTED, "remote-package", m->path,
                known_id(r, "cap:remote-package"),
                "Found @electron/remote@2.1.4 IPC channel %s (%s) at byte %" PRIu64 ".",
                et_remote_channel_name(m->remote_channel),
                m->remote_utf16 ? "utf16le" : "utf8",
                m->remote_offset)) return -1;
        if (((m->parent == r->payload.resources && m->parent != ET_NONE && !strcasecmp(name, "app-update.yml"))
             || (!strcmp(name, "electron-updater") && m->parent != ET_NONE && !strcmp(et_name(&t->m[m->parent]), "node_modules")))
            && ea_add(r, EA_NOTE, "updater", m->path, NULL,
                      "The app may update itself, and an update would replace the converted app.")) return -1;
    }
    if (archives) {
        char broken[64] = "";
        if (shut) snprintf(broken, sizeof broken, " %zu of the archives can't be opened.", shut);
        if (ea_add(r, EA_NOTE, "archive-members", "", NULL, "What is in zip, jar and .a files isn't checked: %zu file%s in %zu archive%s.%s",
                   packed, packed == 1 ? "" : "s", archives, archives == 1 ? "" : "s", broken)) return -1;
    }
    return 0;
}

static int judge_javascript(ea_report *r) {
    /* A ready byte stream is still unread JavaScript until parsing and the module graph account for it. */
    r->javascript = r->javascript_sources.n;
    if (r->static_analysis)
        return ea_add(r, EA_UNRESOLVED, "javascript-not-read", "", NULL,
                      "Static use coverage is incomplete. The module graph remains unresolved.");
    if (!r->javascript)
        return ea_add(r, EA_UNRESOLVED, "javascript-not-read", "", NULL,
                      "No JavaScript source is known; the module graph is incomplete.");
    return ea_add(r, EA_UNRESOLVED, "javascript-not-read", "", NULL,
                  "%zu known JavaScript source%s %s not been analyzed; the module graph is incomplete.",
                  r->javascript, r->javascript == 1 ? "" : "s", r->javascript == 1 ? "has" : "have");
}

/* --- */

static int refuse(const char *app, const char *why) {
    fprintf(stderr, "drydock-electron: %s: %s\n", app, why);
    return 4;
}

static int refuse_work(const char *app, const char *why) {
    fprintf(stderr, "drydock-electron: %s: %s\n", app, why);
    return 5;
}

static int by_member(const void *a, const void *b, const et_tree *t) {
    return strcmp(t->m[((const ea_removal *)a)->member].path, t->m[((const ea_removal *)b)->member].path);
}

static void sort_removed(ea_report *r) {
    for (size_t i = 1; i < r->nremoved; i++)
        for (size_t j = i; j && by_member(&r->removed[j - 1], &r->removed[j], &r->tree) > 0; j--) {
            ea_removal x = r->removed[j];
            r->removed[j] = r->removed[j - 1];
            r->removed[j - 1] = x;
        }
}

static int analyze(ea_report *r, const vd_run_result *vd, const char *gate) {
    if (read_info(r) || read_framework(r) || judge_versions(r)
        || ep_choose(&r->tree, r->framework.v.electron, only_asar(&r->framework), &r->payload)
        || leave_out_electron(r) || leave_out_code(r) || judge_payload(r) || judge_unpacked(r) || judge_collisions(r)
        || judge_names(r) || judge_native(r, vd) || judge_resources(r, vd) || judge_files(r)) return -1;
    sort_removed(r);
    if (ej_collect(&r->tree, &r->payload, &r->javascript_sources)) return -1;
    int read_rc = ej_read_sources(&r->tree, &r->javascript_sources, (size_t)64 << 20);
    if (read_rc) return read_rc;
    if (gate) {
        int rc = eu_scan(r, gate);
        if (rc) return rc;
    }
    if (judge_javascript(r)) return -1;
    ea_sort(r);
    return 0;
}

int ea_analyze(const ea_opts *o, ea_report *r) {
    const char *dir, *name;
    char *buf;
    struct stat st;
    int rc, converted, electron;
    memset(r, 0, sizeof *r);
    r->tool = o->tool;
    r->replaced = o->replace;
    r->nreplaced = o->nreplace;
    r->payload.root = r->payload.chosen = r->payload.code = r->payload.main = r->payload.resources = ET_NONE;
    if (stat(o->app, &st) || (rc = vd_split_input(o->app, &buf, &dir, &name)) > 0) return refuse(o->app, "it can't be read.");
    if (!rc) {
        r->name = strdup(name);
        free(buf);
    }
    converted = exists(o->app, "Contents/Resources/drydock-electron/receipt.json", 0);
    electron = exists(o->app, FRAMEWORK, 1);
    if (rc || !r->name || converted < 0 || electron < 0) return refuse(o->app, "out of memory.");
    if (converted) return refuse(o->app, "it is already converted. Give the original app.");
    if (!electron) return refuse(o->app, "it isn't an Electron app. It has no " FRAMEWORK ".");
    if (et_begin(o->app, o->content, &r->tree)) return refuse(o->app, "out of memory.");
    for (size_t i = 0; i < o->nreplace; i++) {
        o->replace[i].alias_equal = alias_equal;
        o->replace[i].alias_ctx = (void *)o->content;
    }
    vd_run_opts opts;
    vd_run_result verdict;
    const char *inputs[] = {o->app};
    memset(&opts, 0, sizeof opts);
    opts.tool = "drydock-electron";
    opts.full = 1;
    opts.electron_left_out = 1;
    opts.also = et_visit;
    opts.also_ctx = &r->tree;
    opts.replace = o->replace;
    opts.nreplace = o->nreplace;
    rc = vd_run(inputs, 1, NULL, &opts, &verdict);
    int walked = et_finish(&r->tree, rc ? MW_UNREADABLE : MW_OK);
    if (rc || walked) {
        vd_run_free(&verdict);
        return refuse(o->app, "it can't be read.");
    }
    if (r->tree.truncated) {
        vd_run_free(&verdict);
        return refuse(o->app, "it has more than 1000000 files, which is too many.");
    }
    for (size_t i = 0; i < o->nreplace; i++) {
        size_t member = et_find(&r->tree, o->replace[i].address);
        size_t twins = 0;
        if (member != ET_NONE && r->tree.m[member].unpacked)
            for (size_t j = 0; j < r->tree.n; j++) twins += r->tree.m[j].twin == member;
        if (o->replace[i].used != 1 || member == ET_NONE || r->tree.m[member].twin != ET_NONE ||
            o->replace[i].alias_used > 1 || (r->tree.m[member].unpacked && o->replace[i].alias_used != twins)) {
            fprintf(stderr, "drydock-electron: --replace %s: it must name exactly one Mach-O file in the converted app.\n",
                    o->replace[i].address);
            vd_run_free(&verdict);
            return 2;
        }
    }
    rc = analyze(r, &verdict, o->oxc_gate);
    vd_run_free(&verdict);
    if (rc == -2) return refuse_work(o->app, "source reading could not preserve the working directory.");
    return rc ? refuse(o->app, "out of memory.") : 0;
}
