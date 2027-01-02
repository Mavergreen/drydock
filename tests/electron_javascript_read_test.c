#include "electron/javascript.h"
#include <CommonCrypto/CommonDigest.h>
#include <assert.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

extern void *(*ej_read_alloc)(size_t);
extern void (*ej_read_before_source)(size_t);
extern int ej_read_fail_restore;
static void *no_memory(size_t n) { (void)n; return NULL; }

static void digest(const void *p, size_t n, unsigned char out[32]) { CC_SHA256(p, (CC_LONG)n, out); }
static void write_file(const char *path, const void *p, size_t n) {
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0600);
    assert(fd >= 0 && write(fd, p, n) == (ssize_t)n && close(fd) == 0);
}
static char swap_path[512];
static const void *swap_bytes;
static size_t swap_len;
static void replace_before_second(size_t i) {
    if (i != 1) return;
    assert(unlink(swap_path) == 0);
    write_file(swap_path, swap_bytes, swap_len);
}
typedef struct { int found; uint64_t size, declared; } asar_capture;
static int capture_asar(const mw_member *m, void *ctx) {
    asar_capture *c = ctx;
    if (m->unpacked && strstr(m->address, "entry.js")) {
        c->found++;
        c->size = m->size;
        c->declared = m->asar_declared_size;
    }
    return 0;
}
static void member(et_member *m, const char *path, const char *raw, size_t parent, mw_kind kind) {
    memset(m, 0, sizeof *m);
    m->path = (char *)path; m->raw = (char *)raw; m->parent = parent; m->kind = kind;
    m->archive = m->source = m->twin = ET_NONE;
}
static void source(ej_inventory *v, size_t at) {
    memset(v, 0, sizeof *v);
    v->source = calloc(1, sizeof *v->source);
    assert(v->source);
    v->n = v->cap = 1;
    v->source[0].member = at;
    v->source[0].mode = EJ_SCRIPT;
    v->source[0].state = EJ_UNREADABLE;
    v->source[0].why = strdup("not read");
    assert(v->source[0].why);
}
static void free_source(ej_inventory *v) {
    free(v->source[0].path);
    free(v->source[0].why);
    free(v->source);
}
static void snapshot(ej_source *s, const et_member *m) {
    free(s->path);
    s->path = strdup(m->path);
    assert(s->path);
    s->size = m->size;
    memcpy(s->sha256, m->sha256, 32);
    s->state = EJ_READY;
}
int main(void) {
    char root[] = "/tmp/electron-js-read.XXXXXX", path[512], cwd[1024];
    et_member m[5]; et_tree t; ej_inventory v;
    static const unsigned char asar[] = {
        4,0,0,0, 12,0,0,0, 8,0,0,0, 2,0,0,0,
        '{','}',0,0, 'O','K'
    };
    assert(mkdtemp(root));
    assert(getcwd(cwd, sizeof cwd));
    memset(&t, 0, sizeof t); t.host = root; t.m = m; t.n = 3;
    struct stat root_stat; assert(stat(root, &root_stat) == 0);
    t.root_dev = root_stat.st_dev; t.root_ino = root_stat.st_ino; t.root_known = 1;
    member(&m[0], "", NULL, ET_NONE, MW_DIR);
    member(&m[1], "dir", "dir", 0, MW_DIR);
    member(&m[2], "dir/entry.js", "entry.js", 1, MW_OPAQUE);
    snprintf(path, sizeof path, "%s/dir", root); assert(mkdir(path, 0700) == 0);
    snprintf(path, sizeof path, "%s/dir/entry.js", root); write_file(path, "OK", 2);
    m[2].size = 2; digest("OK", 2, m[2].sha256);
    source(&v, 2);
    ej_read_alloc = no_memory;
    assert(ej_read_sources(&t, &v, 2) == -1 && v.source[0].state == EJ_UNREADABLE);
    ej_read_alloc = malloc;
    assert(ej_read_sources(&t, &v, 1) == 0 && v.source[0].state == EJ_TOO_LARGE);
    assert(ej_read_sources(&t, &v, 2) == 0 && v.source[0].state == EJ_READY);
    snapshot(&v.source[0], &m[2]);
    ej_loaded loaded;
    assert(ej_load_source(&t, &v.source[0], 2, &loaded) == EJ_LOAD_OK);
    assert(loaded.n == 2 && !memcmp(loaded.bytes, "OK", 2) && loaded.mode == EJ_SCRIPT);
    char after_load[1024];
    assert(getcwd(after_load, sizeof after_load) && !strcmp(after_load, cwd));
    ej_loaded_free(&loaded);
    ej_read_fail_restore = 1;
    assert(ej_load_source(&t, &v.source[0], 2, &loaded) == EJ_LOAD_WORK);
    ej_loaded_free(&loaded);
    assert(getcwd(after_load, sizeof after_load) && !strcmp(after_load, cwd));
    assert(ej_read_sources(&t, &v, 2) == EJ_LOAD_WORK);
    assert(getcwd(after_load, sizeof after_load) && !strcmp(after_load, cwd));
    ej_read_fail_restore = 0;
    ej_read_alloc = no_memory;
    assert(ej_load_source(&t, &v.source[0], 2, &loaded) == EJ_LOAD_NOMEM);
    ej_loaded_free(&loaded);
    ej_read_alloc = malloc;
    assert(ej_load_source(&t, &v.source[0], 1, &loaded) == EJ_LOAD_UNREAD);
    assert(loaded.bytes == NULL && loaded.why != NULL);
    ej_loaded_free(&loaded);
    m[2].size = ((uint64_t)64 << 20) + 1;
    snapshot(&v.source[0], &m[2]);
    assert(ej_load_source(&t, &v.source[0], SIZE_MAX, &loaded) == EJ_LOAD_UNREAD);
    ej_loaded_free(&loaded);
    m[2].size = 2;
    snapshot(&v.source[0], &m[2]);
    v.source[0].mode = EJ_UNKNOWN;
    assert(ej_load_source(&t, &v.source[0], 2, &loaded) == EJ_LOAD_UNREAD);
    ej_loaded_free(&loaded);
    v.source[0].mode = EJ_PAGE_BYTES;
    v.source[0].origin = EJ_ORIGIN_PAGE;
    assert(ej_load_source(&t, &v.source[0], 2, &loaded) == EJ_LOAD_UNREAD);
    ej_loaded_free(&loaded);
    assert(ej_load_page(&t, &v.source[0], 2, &loaded) == EJ_LOAD_OK);
    assert(loaded.n == 2 && !memcmp(loaded.bytes, "OK", 2) && loaded.mode == EJ_PAGE_BYTES);
    ej_loaded_free(&loaded);
    v.source[0].origin = 0;
    assert(ej_load_page(&t, &v.source[0], 2, &loaded) == EJ_LOAD_UNREAD);
    ej_loaded_free(&loaded);
    v.source[0].origin = EJ_ORIGIN_PAGE;
    assert(ej_load_page(&t, &v.source[0], 1, &loaded) == EJ_LOAD_UNREAD);
    ej_loaded_free(&loaded);
    ej_read_fail_restore = 1;
    assert(ej_load_page(&t, &v.source[0], 2, &loaded) == EJ_LOAD_WORK);
    ej_loaded_free(&loaded);
    ej_read_fail_restore = 0;
    assert(getcwd(after_load, sizeof after_load) && !strcmp(after_load, cwd));
    v.source[0].origin = 0;
    v.source[0].mode = EJ_SCRIPT;
    t.root_ino++;
    assert(ej_read_sources(&t, &v, 2) == 0 && v.source[0].state == EJ_UNREADABLE);
    t.root_ino--;
    write_file(path, "NO", 2);
    v.source[0].state = EJ_READY;
    assert(ej_load_source(&t, &v.source[0], 2, &loaded) == EJ_LOAD_UNREAD);
    assert(loaded.bytes == NULL && loaded.why != NULL);
    ej_loaded_free(&loaded);
    assert(ej_read_sources(&t, &v, 2) == 0 && v.source[0].state == EJ_UNREADABLE);
    char after[1024]; assert(getcwd(after, sizeof after) && !strcmp(after, cwd));
    write_file(path, "OK", 2);
    write_file(path, "", 0);
    m[2].size = 0; digest("", 0, m[2].sha256);
    snapshot(&v.source[0], &m[2]);
    assert(ej_load_source(&t, &v.source[0], 2, &loaded) == EJ_LOAD_OK);
    assert(loaded.bytes != NULL && loaded.n == 0 && loaded.bytes[0] == 0);
    ej_loaded_free(&loaded);
    write_file(path, "OK", 2); m[2].size = 2; digest("OK", 2, m[2].sha256);
    snapshot(&v.source[0], &m[2]);
    snprintf(path, sizeof path, "%s/dir", root);
    char moved[512]; snprintf(moved, sizeof moved, "%s/held", root);
    assert(rename(path, moved) == 0 && symlink(moved, path) == 0);
    assert(ej_read_sources(&t, &v, 2) == 0 && v.source[0].state == EJ_UNREADABLE);
    assert(unlink(path) == 0);
    snprintf(path, sizeof path, "%s/held/entry.js", root); assert(unlink(path) == 0);
    assert(rmdir(moved) == 0);
    free_source(&v);

    member(&m[1], "bundle.asar", "bundle.asar", 0, MW_ASAR);
    member(&m[2], "bundle.asar/entry.js", "entry.js", 1, MW_OPAQUE);
    m[2].archive = 1; m[2].asar_data_start = 20; m[2].asar_offset = 0;
    m[2].size = 2; digest("OK", 2, m[2].sha256);
    m[1].size = sizeof asar; digest(asar, sizeof asar, m[1].sha256);
    snprintf(path, sizeof path, "%s/bundle.asar", root); write_file(path, asar, sizeof asar);
    source(&v, 2);
    assert(ej_read_sources(&t, &v, 2) == 0 && v.source[0].state == EJ_READY);
    snapshot(&v.source[0], &m[2]);
    assert(ej_load_source(&t, &v.source[0], 2, &loaded) == EJ_LOAD_OK);
    assert(loaded.n == 2 && !memcmp(loaded.bytes, "OK", 2));
    ej_loaded_free(&loaded);
    ej_reader *reader = ej_reader_new(&t);
    assert(reader);
    for (int i = 0; i < 2; ++i) {
        assert(ej_reader_load(reader, &v.source[0], 2, &loaded) == EJ_LOAD_OK);
        assert(loaded.n == 2 && !memcmp(loaded.bytes, "OK", 2));
        ej_loaded_free(&loaded);
    }
    v.source[0].mode = EJ_PAGE_BYTES;
    v.source[0].origin = EJ_ORIGIN_PAGE;
    assert(ej_load_page(&t, &v.source[0], 2, &loaded) == EJ_LOAD_OK);
    assert(loaded.n == 2 && !memcmp(loaded.bytes, "OK", 2));
    ej_loaded_free(&loaded);
    v.source[0].mode = EJ_SCRIPT;
    v.source[0].origin = 0;
    v.source = realloc(v.source, 2 * sizeof *v.source); assert(v.source);
    memset(&v.source[1], 0, sizeof v.source[1]);
    v.source[1].member = 2; v.source[1].mode = EJ_SCRIPT;
    v.source[1].why = strdup("not read"); assert(v.source[1].why);
    v.n = v.cap = 2;
    snprintf(swap_path, sizeof swap_path, "%s", path);
    swap_bytes = asar; swap_len = sizeof asar;
    ej_read_before_source = replace_before_second;
    assert(ej_read_sources(&t, &v, 2) == 0);
    assert(v.source[0].state == EJ_READY && v.source[1].state == EJ_UNREADABLE);
    ej_read_before_source = NULL;
    assert(ej_reader_load(reader, &v.source[0], 2, &loaded) == EJ_LOAD_UNREAD);
    ej_loaded_free(&loaded);
    ej_reader_free(reader);
    free(v.source[1].why); v.n = 1;
    m[2].asar_offset = 100;
    assert(ej_read_sources(&t, &v, 2) == 0 && v.source[0].state == EJ_UNREADABLE);
    m[2].asar_offset = 0;
    unsigned char changed[sizeof asar]; memcpy(changed, asar, sizeof changed); changed[16] = '[';
    write_file(path, changed, sizeof changed);
    v.source[0].state = EJ_READY;
    assert(ej_load_source(&t, &v.source[0], 2, &loaded) == EJ_LOAD_UNREAD);
    ej_loaded_free(&loaded);
    assert(ej_read_sources(&t, &v, 2) == 0 && v.source[0].state == EJ_UNREADABLE);
    write_file(path, asar, sizeof asar);
    m[2].problem = "duplicate name";
    assert(ej_read_sources(&t, &v, 2) == 0 && v.source[0].state == EJ_UNREADABLE);
    m[2].problem = NULL;
    member(&m[3], "packed", "packed", 0, MW_DIR); t.n = 4; m[1].parent = 3;
    char packed[512], held_asar[512];
    snprintf(packed, sizeof packed, "%s/packed", root);
    snprintf(held_asar, sizeof held_asar, "%s/held-asar", root);
    assert(mkdir(packed, 0700) == 0);
    char inside[512]; snprintf(inside, sizeof inside, "%s/packed/bundle.asar", root);
    assert(rename(path, inside) == 0);
    assert(rename(packed, held_asar) == 0 && symlink(held_asar, packed) == 0);
    assert(ej_read_sources(&t, &v, 2) == 0 && v.source[0].state == EJ_UNREADABLE);
    assert(unlink(packed) == 0 && rename(held_asar, packed) == 0);
    assert(rename(inside, path) == 0 && rmdir(packed) == 0);
    t.n = 3; m[1].parent = 0;
    free_source(&v);
    member(&m[3], "bundle.asar.unpacked", "bundle.asar.unpacked", 0, MW_DIR);
    member(&m[4], "bundle.asar.unpacked/entry.js", "entry.js", 3, MW_OPAQUE);
    t.n = 5;
    m[2].unpacked = 1; m[2].source = 4; m[2].asar_declared_size = 2;
    m[4].size = 2; digest("OK", 2, m[4].sha256);
    snprintf(path, sizeof path, "%s/bundle.asar.unpacked", root); assert(mkdir(path, 0700) == 0);
    snprintf(path, sizeof path, "%s/bundle.asar.unpacked/entry.js", root); write_file(path, "OK", 2);
    source(&v, 2);
    assert(ej_read_sources(&t, &v, 2) == 0 && v.source[0].state == EJ_READY);
    snapshot(&v.source[0], &m[2]);
    assert(ej_load_source(&t, &v.source[0], 2, &loaded) == EJ_LOAD_OK);
    assert(loaded.n == 2 && !memcmp(loaded.bytes, "OK", 2));
    ej_loaded_free(&loaded);
    m[2].asar_declared_size = 3;
    assert(ej_read_sources(&t, &v, 3) == 0 && v.source[0].state == EJ_UNREADABLE);
    m[2].asar_declared_size = 2;
    m[4].size = 3;
    assert(ej_read_sources(&t, &v, 2) == 0 && v.source[0].state == EJ_UNREADABLE);
    m[4].size = 2;
    m[2].source = ET_NONE;
    assert(ej_read_sources(&t, &v, 2) == 0 && v.source[0].state == EJ_UNREADABLE);
    m[2].source = 4;
    write_file(path, "NO", 2);
    v.source[0].state = EJ_READY;
    assert(ej_load_source(&t, &v.source[0], 2, &loaded) == EJ_LOAD_UNREAD);
    ej_loaded_free(&loaded);
    assert(ej_read_sources(&t, &v, 2) == 0 && v.source[0].state == EJ_UNREADABLE);
    write_file(path, "OK", 2);
    m[2].sha256[0]++;
    assert(ej_read_sources(&t, &v, 2) == 0 && v.source[0].state == EJ_UNREADABLE);
    m[2].sha256[0]--;
    snprintf(path, sizeof path, "%s/bundle.asar", root);
    write_file(path, changed, sizeof changed);
    assert(ej_read_sources(&t, &v, 2) == 0 && v.source[0].state == EJ_UNREADABLE);
    write_file(path, asar, sizeof asar);
    free_source(&v);
    snprintf(path, sizeof path, "%s/bundle.asar.unpacked/entry.js", root); assert(unlink(path) == 0);
    snprintf(path, sizeof path, "%s/bundle.asar.unpacked", root); assert(rmdir(path) == 0);
    snprintf(path, sizeof path, "%s/bundle.asar", root); assert(unlink(path) == 0);
    unsigned char nested[20 + sizeof asar];
    memset(nested, 0, 20); memcpy(nested + 20, asar, sizeof asar);
    member(&m[1], "outer.asar", "outer.asar", 0, MW_ASAR);
    member(&m[2], "outer.asar/inner.asar", "inner.asar", 1, MW_ASAR);
    member(&m[3], "outer.asar/inner.asar/entry.js", "entry.js", 2, MW_OPAQUE);
    t.n = 4;
    m[1].size = sizeof nested; digest(nested, sizeof nested, m[1].sha256);
    m[2].archive = 1; m[2].asar_data_start = 20; m[2].size = sizeof asar;
    digest(asar, sizeof asar, m[2].sha256);
    m[3].archive = 2; m[3].asar_data_start = 20; m[3].size = 2;
    digest("OK", 2, m[3].sha256);
    snprintf(path, sizeof path, "%s/outer.asar", root); write_file(path, nested, sizeof nested);
    source(&v, 3);
    assert(ej_read_sources(&t, &v, 2) == 0 && v.source[0].state == EJ_READY);
    snapshot(&v.source[0], &m[3]);
    assert(ej_load_source(&t, &v.source[0], 2, &loaded) == EJ_LOAD_OK);
    assert(loaded.n == 2 && !memcmp(loaded.bytes, "OK", 2));
    assert(getcwd(after_load, sizeof after_load) && !strcmp(after_load, cwd));
    ej_loaded_free(&loaded);
    m[2].sha256[0]++;
    assert(ej_load_source(&t, &v.source[0], 2, &loaded) == EJ_LOAD_UNREAD);
    ej_loaded_free(&loaded);
    assert(ej_read_sources(&t, &v, 2) == 0 && v.source[0].state == EJ_UNREADABLE);
    free_source(&v);
    assert(unlink(path) == 0);
    char actual[512], archive_path[512], unpacked_dir[512], unpacked_file[512];
    snprintf(actual, sizeof actual, "%s/actual", root); assert(mkdir(actual, 0700) == 0);
    snprintf(archive_path, sizeof archive_path, "%s/actual/bundle.asar", root);
    snprintf(unpacked_dir, sizeof unpacked_dir, "%s/actual/bundle.asar.unpacked", root);
    snprintf(unpacked_file, sizeof unpacked_file, "%s/actual/bundle.asar.unpacked/entry.js", root);
    assert(mkdir(unpacked_dir, 0700) == 0);
    write_file(unpacked_file, "OK", 2);
    const char *json = "{\"files\":{\"entry.js\":{\"size\":3,\"unpacked\":true}}}";
    size_t j = strlen(json), h = j + 8;
    unsigned char valid[256] = {0};
    assert(j < 240);
    valid[0] = 4; valid[4] = (unsigned char)h; valid[8] = (unsigned char)(j + 4);
    valid[12] = (unsigned char)j;
    memcpy(valid + 16, json, j);
    write_file(archive_path, valid, 16 + j);
    asar_capture observed; memset(&observed, 0, sizeof observed);
    assert(mw_walk(actual, NULL, capture_asar, &observed) == 0);
    assert(observed.found == 1 && observed.size == 2 && observed.declared == 3);
    assert(unlink(unpacked_file) == 0 && rmdir(unpacked_dir) == 0);
    assert(unlink(archive_path) == 0 && rmdir(actual) == 0);
    assert(rmdir(root) == 0);
    return 0;
}
