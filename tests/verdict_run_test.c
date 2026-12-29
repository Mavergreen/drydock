/*
 * tests/verdict_run_test.c -- vd_run: only_electron (VD_EL_YES, VD_EL_UNKNOWN, 0), broken zip beside Electron,
 * electron_left_out (chained-fixups runtime not lowered; runtime and runtime-only images skip objc while an addon
 * still gets its objc findings), tool name in every stderr message, and the also walk visitor.
 */
/* platform: mkdtemp, strdup, setenv under -std=c99: _XOPEN_SOURCE on glibc, _DARWIN_C_SOURCE keeps the rest visible
 * on a Mac */
#define _XOPEN_SOURCE 700
#define _DARWIN_C_SOURCE
#include "verdict/checks.h"
#include "verdict/inventory.h"
#include "verdict/recaulk.h"
#include "verdict/run.h"

#include <dirent.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static int fails = 0;
static char tmpdir[512];
static const char *root;
static const char *cc;
static char floor_path[768], exports_path[768], objc_refs[768], res_refs[768];

static void check(const char *name, int ok, const char *why) {
    if (ok) printf("PASS %s\n", name);
    else { printf("FAIL %s: %s\n", name, why); fails++; }
}

static void die(const char *msg) {
    fprintf(stderr, "verdict_run_test setup failed: %s\n", msg);
    exit(1);
}

/* Keep fixture paths bounded even when the temporary directory is longer than expected. */
static __attribute__((noinline, format(printf, 3, 4)))
int checked_format(char *dst, size_t cap, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(dst, cap, fmt, ap);
    va_end(ap);
    if (n < 0 || (size_t)n >= cap) die("formatted text too long");
    return n;
}

static void mk_dir(const char *path) {
    if (mkdir(path, 0700) != 0) die(path);
}

static void write_bytes(const char *path, const void *buf, size_t n) {
    FILE *f = fopen(path, "wb");
    if (!f || (n && fwrite(buf, 1, n, f) != n) || fclose(f) != 0) die(path);
}

static void write_text(const char *path, const char *s) {
    write_bytes(path, s, strlen(s));
}

static void run_cc(const char *args) {
    char cmd[4096];
    int n = checked_format(cmd, sizeof cmd, "'%s' %s", cc, args);
    if (n < 0 || (size_t)n >= sizeof cmd) die("cc cmd too long");
    if (system(cmd) != 0) die(cmd);
}

/* Corrupts the first LC_SEGMENT_64's nsects in a thin 64-bit Mach-O so mi_malformed_64 refuses it. */
static void corrupt_nsects(const char *path) {
    FILE *f = fopen(path, "r+b");
    if (!f) die(path);
    uint8_t h[32];
    if (fread(h, 1, sizeof h, f) != sizeof h) die("read header");
    uint32_t ncmds = (uint32_t)h[16] | (uint32_t)h[17] << 8 | (uint32_t)h[18] << 16 | (uint32_t)h[19] << 24;
    uint32_t off = 32;
    for (uint32_t i = 0; i < ncmds; i++) {
        uint8_t lc[8];
        if (fseek(f, (long)off, SEEK_SET) != 0 || fread(lc, 1, sizeof lc, f) != sizeof lc) die("read lc");
        uint32_t cmd = (uint32_t)lc[0] | (uint32_t)lc[1] << 8 | (uint32_t)lc[2] << 16 | (uint32_t)lc[3] << 24;
        uint32_t sz = (uint32_t)lc[4] | (uint32_t)lc[5] << 8 | (uint32_t)lc[6] << 16 | (uint32_t)lc[7] << 24;
        if (cmd == 0x19u) {
            uint8_t ns[4];
            if (fseek(f, (long)(off + 64), SEEK_SET) != 0 || fread(ns, 1, 4, f) != 4) die("read nsects");
            uint32_t v = ((uint32_t)ns[0] | (uint32_t)ns[1] << 8 | (uint32_t)ns[2] << 16 | (uint32_t)ns[3] << 24) + 1;
            ns[0] = (uint8_t)v; ns[1] = (uint8_t)(v >> 8); ns[2] = (uint8_t)(v >> 16); ns[3] = (uint8_t)(v >> 24);
            if (fseek(f, (long)(off + 64), SEEK_SET) != 0 || fwrite(ns, 1, 4, f) != 4) die("write nsects");
            fclose(f);
            return;
        }
        off += sz;
    }
    fclose(f);
    die("no LC_SEGMENT_64 found");
}

static const vd_member *find_member(const vd_inventory *inv, const char *addr) {
    for (size_t i = 0; i < inv->n; i++)
        if (!strcmp(inv->m[i].address, addr)) return &inv->m[i];
    return NULL;
}

static size_t count_findings(const vd_findings *fs, const char *addr, const char *chk) {
    size_t n = 0;
    for (size_t i = 0; i < vd_findings_n(fs); i++) {
        const vd_finding *f = vd_finding_at(fs, i);
        if ((!addr || !strcmp(f->address, addr)) && (!chk || !strcmp(f->check, chk))) n++;
    }
    return n;
}

static const vd_finding *find_finding(const vd_findings *fs, const char *addr, const char *chk) {
    for (size_t i = 0; i < vd_findings_n(fs); i++) {
        const vd_finding *f = vd_finding_at(fs, i);
        if (!strcmp(f->address, addr) && !strcmp(f->check, chk)) return f;
    }
    return NULL;
}

static const char *ev_val(const vd_finding *f, const char *key) {
    if (!f) return NULL;
    for (size_t i = 0; i < f->nev; i++)
        if (!strcmp(f->ev[i].key, key) && f->ev[i].n > 0) return f->ev[i].values[0];
    return NULL;
}

/* Minimal stored (method 0) ZIP writer with real CRC-32; emits only file entries, no directory entries. */
typedef struct { char *name; uint32_t crc, size, off; } zip_ent;
typedef struct { FILE *fp; zip_ent *e; size_t n, cap; uint32_t pos; } zip_w;

static uint32_t crc32_buf(const uint8_t *p, size_t n) {
    uint32_t c = 0xffffffffu;
    for (size_t i = 0; i < n; i++) {
        c ^= p[i];
        for (int k = 0; k < 8; k++) c = (c >> 1) ^ (0xedb88320u & (uint32_t)-(int32_t)(c & 1u));
    }
    return ~c;
}

static void w16(FILE *f, uint16_t v) { uint8_t b[2] = { (uint8_t)v, (uint8_t)(v >> 8) }; if (fwrite(b, 1, 2, f) != 2) die("zip w16"); }
static void w32(FILE *f, uint32_t v) {
    uint8_t b[4] = { (uint8_t)v, (uint8_t)(v >> 8), (uint8_t)(v >> 16), (uint8_t)(v >> 24) };
    if (fwrite(b, 1, 4, f) != 4) die("zip w32");
}

static void zip_open(zip_w *z, const char *path) {
    memset(z, 0, sizeof *z);
    if (!(z->fp = fopen(path, "wb"))) die(path);
}

static void zip_add_buf(zip_w *z, const char *name, const uint8_t *data, size_t n) {
    if (z->n == z->cap) {
        z->cap = z->cap ? z->cap * 2 : 32;
        if (!(z->e = realloc(z->e, z->cap * sizeof *z->e))) die("zip oom");
    }
    uint32_t crc = crc32_buf(data, n);
    uint16_t nl = (uint16_t)strlen(name);
    zip_ent *e = &z->e[z->n++];
    if (!(e->name = strdup(name))) die("zip strdup");
    e->crc = crc; e->size = (uint32_t)n; e->off = z->pos;
    w32(z->fp, 0x04034b50u); w16(z->fp, 20); w16(z->fp, 0); w16(z->fp, 0); w16(z->fp, 0); w16(z->fp, 0);
    w32(z->fp, crc); w32(z->fp, (uint32_t)n); w32(z->fp, (uint32_t)n); w16(z->fp, nl); w16(z->fp, 0);
    if (fwrite(name, 1, nl, z->fp) != nl || (n && fwrite(data, 1, n, z->fp) != n)) die("zip write");
    z->pos += 30u + nl + (uint32_t)n;
}

static void zip_add_file(zip_w *z, const char *zname, const char *src_path) {
    FILE *f = fopen(src_path, "rb");
    if (!f) die(src_path);
    if (fseek(f, 0, SEEK_END) != 0) die("fseek");
    long sz = ftell(f);
    if (sz < 0 || fseek(f, 0, SEEK_SET) != 0) die("ftell");
    uint8_t *buf = malloc(sz ? (size_t)sz : 1);
    if (!buf) die("zip read oom");
    if (sz && fread(buf, 1, (size_t)sz, f) != (size_t)sz) die("fread");
    fclose(f);
    zip_add_buf(z, zname, buf, (size_t)sz);
    free(buf);
}

static void zip_add_dir(zip_w *z, const char *prefix, const char *dir_path) {
    DIR *d = opendir(dir_path);
    if (!d) die(dir_path);
    struct dirent *de;
    while ((de = readdir(d)) != NULL) {
        if (!strcmp(de->d_name, ".") || !strcmp(de->d_name, "..")) continue;
        char fp[1024], zp[1024];
        checked_format(fp, sizeof fp, "%s/%s", dir_path, de->d_name);
        checked_format(zp, sizeof zp, "%s/%s", prefix, de->d_name);
        struct stat st;
        if (lstat(fp, &st) != 0) die(fp);
        if (S_ISDIR(st.st_mode)) zip_add_dir(z, zp, fp);
        else if (S_ISREG(st.st_mode)) zip_add_file(z, zp, fp);
    }
    closedir(d);
}

static void zip_close(zip_w *z) {
    uint32_t cd_off = z->pos, cd_sz = 0;
    for (size_t i = 0; i < z->n; i++) {
        zip_ent *e = &z->e[i];
        uint16_t nl = (uint16_t)strlen(e->name);
        w32(z->fp, 0x02014b50u); w16(z->fp, 20); w16(z->fp, 20); w16(z->fp, 0); w16(z->fp, 0); w16(z->fp, 0); w16(z->fp, 0);
        w32(z->fp, e->crc); w32(z->fp, e->size); w32(z->fp, e->size); w16(z->fp, nl); w16(z->fp, 0); w16(z->fp, 0);
        w16(z->fp, 0); w16(z->fp, 0); w32(z->fp, 0); w32(z->fp, e->off);
        if (fwrite(e->name, 1, nl, z->fp) != nl) die("zip cd");
        cd_sz += 46u + nl;
        free(e->name);
    }
    w32(z->fp, 0x06054b50u); w16(z->fp, 0); w16(z->fp, 0); w16(z->fp, (uint16_t)z->n); w16(z->fp, (uint16_t)z->n);
    w32(z->fp, cd_sz); w32(z->fp, cd_off); w16(z->fp, 0);
    if (fclose(z->fp) != 0) die("zip close");
    free(z->e);
    memset(z, 0, sizeof *z);
}

/* Capture stderr during a block. */
typedef struct { int saved, fd; char path[768]; } cap_t;
static void cap_begin(cap_t *c, const char *name) {
    fflush(stderr);
    checked_format(c->path, sizeof c->path, "%s/%s.err", tmpdir, name);
    c->fd = open(c->path, O_RDWR | O_CREAT | O_TRUNC, 0600);
    if (c->fd < 0) die("cap open");
    c->saved = dup(2);
    if (c->saved < 0 || dup2(c->fd, 2) < 0) die("cap dup2");
}
static void cap_end(cap_t *c, char *buf, size_t bufsz) {
    fflush(stderr);
    if (dup2(c->saved, 2) < 0) die("cap restore");
    close(c->saved);
    lseek(c->fd, 0, SEEK_SET);
    ssize_t n = read(c->fd, buf, bufsz - 1);
    buf[n > 0 ? n : 0] = '\0';
    close(c->fd);
    unlink(c->path);
}

/* Build the fixture app at DIR/App.app:
 * - CleanDep.framework/Versions/A/CleanDep: clean 10.9 dylib (0 findings), loaded only by Electron Framework
 * - CleanDep.framework/Versions/A/Resources/ShipIt: clean 10.9 program, nothing loads it
 * - CleanDep.framework/Versions/A/Libraries/Kept.dylib: clean 10.9 dylib, loaded by App
 * - ObjcDep.framework/Versions/A/ObjcDep: 10.9 dylib with post-10.9 ObjC send, loaded only by Electron Framework
 * - Both.framework/Versions/A/Both: clean 10.9 dylib, loaded by both Electron Framework and App
 * - App Helper.app/Contents/MacOS/App Helper: chained-fixups helper sorting before Electron Framework.framework
 * - Electron Framework.framework/Versions/A/Electron Framework: chained-fixups runtime loading CleanDep, ObjcDep, Both
 * - MacOS/App: main executable loading Electron Framework, Both, Kept
 * - Resources/addon.node: bundle with post-10.9 ObjC send
 */
static void build_app(char *app_path, size_t apsz) {
    char b[768], p[768], args[3500];
    checked_format(b, sizeof b, "%s/bld", tmpdir);
    mk_dir(b);
    checked_format(app_path, apsz, "%s/App.app", tmpdir);
    mk_dir(app_path);
    checked_format(p, sizeof p, "%s/Contents", app_path); mk_dir(p);
    checked_format(p, sizeof p, "%s/Contents/MacOS", app_path); mk_dir(p);
    checked_format(p, sizeof p, "%s/Contents/Resources", app_path); mk_dir(p);
    checked_format(p, sizeof p, "%s/Contents/Frameworks", app_path); mk_dir(p);
    checked_format(p, sizeof p, "%s/Contents/Frameworks/App Helper.app", app_path); mk_dir(p);
    checked_format(p, sizeof p, "%s/Contents/Frameworks/App Helper.app/Contents", app_path); mk_dir(p);
    checked_format(p, sizeof p, "%s/Contents/Frameworks/App Helper.app/Contents/MacOS", app_path); mk_dir(p);
    checked_format(p, sizeof p, "%s/Contents/Frameworks/Electron Framework.framework", app_path); mk_dir(p);
    checked_format(p, sizeof p, "%s/Contents/Frameworks/Electron Framework.framework/Versions", app_path); mk_dir(p);
    checked_format(p, sizeof p, "%s/Contents/Frameworks/Electron Framework.framework/Versions/A", app_path); mk_dir(p);
    checked_format(p, sizeof p, "%s/Contents/Frameworks/CleanDep.framework", app_path); mk_dir(p);
    checked_format(p, sizeof p, "%s/Contents/Frameworks/CleanDep.framework/Versions", app_path); mk_dir(p);
    checked_format(p, sizeof p, "%s/Contents/Frameworks/CleanDep.framework/Versions/A", app_path); mk_dir(p);
    checked_format(p, sizeof p, "%s/Contents/Frameworks/CleanDep.framework/Versions/A/Resources", app_path); mk_dir(p);
    checked_format(p, sizeof p, "%s/Contents/Frameworks/CleanDep.framework/Versions/A/Libraries", app_path); mk_dir(p);
    checked_format(p, sizeof p, "%s/Contents/Frameworks/ObjcDep.framework", app_path); mk_dir(p);
    checked_format(p, sizeof p, "%s/Contents/Frameworks/ObjcDep.framework/Versions", app_path); mk_dir(p);
    checked_format(p, sizeof p, "%s/Contents/Frameworks/ObjcDep.framework/Versions/A", app_path); mk_dir(p);
    checked_format(p, sizeof p, "%s/Contents/Frameworks/Both.framework", app_path); mk_dir(p);
    checked_format(p, sizeof p, "%s/Contents/Frameworks/Both.framework/Versions", app_path); mk_dir(p);
    checked_format(p, sizeof p, "%s/Contents/Frameworks/Both.framework/Versions/A", app_path); mk_dir(p);

    checked_format(p, sizeof p, "%s/Contents/Info.plist", app_path);
    write_text(p, "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
                  "<!DOCTYPE plist PUBLIC \"-//Apple//DTD PLIST 1.0//EN\" \"http://www.apple.com/DTDs/PropertyList-1.0.dtd\">\n"
                  "<plist version=\"1.0\"><dict><key>CFBundleExecutable</key><string>App</string></dict></plist>\n");

    checked_format(p, sizeof p, "%s/cleandep.c", b); write_text(p, "int CleanDep(void) { return 1; }\n");
    checked_format(p, sizeof p, "%s/kept.c", b);     write_text(p, "int Kept(void) { return 2; }\n");
    checked_format(p, sizeof p, "%s/both.c", b);     write_text(p, "int Both(void) { return 3; }\n");
    checked_format(p, sizeof p, "%s/shipit.c", b);   write_text(p, "int main(void) { return 0; }\n");
    checked_format(p, sizeof p, "%s/objcdep.c", b);
    write_text(p, "#include <objc/runtime.h>\n#include <objc/message.h>\n"
                  "int ObjcDep(void) { return ((void *(*)(void *, SEL))objc_msgSend)((void *)objc_getClass(\"NSVisualEffectView\"), sel_registerName(\"new\")) != 0; }\n");
    checked_format(p, sizeof p, "%s/addon.c", b);
    write_text(p, "#include <objc/runtime.h>\n#include <objc/message.h>\n"
                  "int addon(void) { return ((void *(*)(void *, SEL))objc_msgSend)((void *)objc_getClass(\"NSVisualEffectView\"), sel_registerName(\"new\")) != 0; }\n");
    checked_format(p, sizeof p, "%s/ef.c", b);
    write_text(p, "int CleanDep(void); int ObjcDep(void); int Both(void);\n"
                  "int ef(void) { return CleanDep() + ObjcDep() + Both(); }\n");
    checked_format(p, sizeof p, "%s/helper.c", b);
    write_text(p, "int ef(void); int main(void) { return ef(); }\n");
    checked_format(p, sizeof p, "%s/main.c", b);
    write_text(p, "int ef(void); int Both(void); int Kept(void);\n"
                  "int main(void) { return ef() + Both() + Kept(); }\n");

    const char *fw_fmt = "'%s/Contents/Frameworks/%s'";
    char cleandep[768], kept[768], both[768], shipit[768], objcdep[768], ef[768], helper[768], mainbin[768], addon[768];
    checked_format(cleandep, sizeof cleandep, fw_fmt, app_path, "CleanDep.framework/Versions/A/CleanDep");
    checked_format(kept, sizeof kept, fw_fmt, app_path, "CleanDep.framework/Versions/A/Libraries/Kept.dylib");
    checked_format(shipit, sizeof shipit, fw_fmt, app_path, "CleanDep.framework/Versions/A/Resources/ShipIt");
    checked_format(objcdep, sizeof objcdep, fw_fmt, app_path, "ObjcDep.framework/Versions/A/ObjcDep");
    checked_format(both, sizeof both, fw_fmt, app_path, "Both.framework/Versions/A/Both");
    checked_format(ef, sizeof ef, fw_fmt, app_path, "Electron Framework.framework/Versions/A/Electron Framework");
    checked_format(helper, sizeof helper, fw_fmt, app_path, "App Helper.app/Contents/MacOS/App Helper");
    checked_format(mainbin, sizeof mainbin, "'%s/Contents/MacOS/App'", app_path);
    checked_format(addon, sizeof addon, "'%s/Contents/Resources/addon.node'", app_path);

    checked_format(args, sizeof args, "-O1 -dynamiclib -install_name '@rpath/CleanDep.framework/Versions/A/CleanDep' -o %s '%s/cleandep.c'", cleandep, b);
    run_cc(args);
    checked_format(args, sizeof args, "-O1 -dynamiclib -install_name '@rpath/CleanDep.framework/Versions/A/Libraries/Kept.dylib' -o %s '%s/kept.c'", kept, b);
    run_cc(args);
    checked_format(args, sizeof args, "-O1 -o %s '%s/shipit.c'", shipit, b);
    run_cc(args);
    checked_format(args, sizeof args, "-O1 -dynamiclib -install_name '@rpath/ObjcDep.framework/Versions/A/ObjcDep' -o %s '%s/objcdep.c' -lobjc", objcdep, b);
    run_cc(args);
    checked_format(args, sizeof args, "-O1 -dynamiclib -install_name '@rpath/Both.framework/Versions/A/Both' -o %s '%s/both.c'", both, b);
    run_cc(args);
    checked_format(args, sizeof args, "-O1 -mmacosx-version-min=12.0 -Wl,-fixup_chains -dynamiclib "
                                "-install_name '@rpath/Electron Framework.framework/Versions/A/Electron Framework' "
                                "-o %s '%s/ef.c' %s %s %s", ef, b, cleandep, objcdep, both);
    run_cc(args);
    checked_format(args, sizeof args, "-O1 -mmacosx-version-min=12.0 -Wl,-fixup_chains -o %s '%s/helper.c' %s -Wl,-rpath,@executable_path/../../..",
             helper, b, ef);
    run_cc(args);
    checked_format(args, sizeof args, "-O1 -o %s '%s/main.c' %s %s %s -Wl,-rpath,@executable_path/../Frameworks",
             mainbin, b, ef, both, kept);
    run_cc(args);
    checked_format(args, sizeof args, "-O1 -bundle -o %s '%s/addon.c' -lobjc", addon, b);
    run_cc(args);
}

typedef struct { char **addrs; size_t n, cap; int dup, before_ok, stop_at, stop_rc; const vd_inventory *inv; } also_rec;

static int record_member(const mw_member *m, void *ctx) {
    also_rec *r = ctx;
    if (r->inv && r->inv->n != r->n) r->before_ok = 0;
    if (r->stop_at > 0 && (int)r->n == r->stop_at) return r->stop_rc ? r->stop_rc : 7;
    for (size_t i = 0; i < r->n; i++)
        if (!strcmp(r->addrs[i], m->address)) r->dup = 1;
    if (r->n == r->cap) {
        size_t cap = r->cap ? r->cap * 2 : 64;
        char **na = realloc(r->addrs, cap * sizeof *na);
        if (!na) return MW_NOMEM;
        r->addrs = na;
        r->cap = cap;
    }
    if (!(r->addrs[r->n] = strdup(m->address))) return MW_NOMEM;
    r->n++;
    return 0;
}

static void also_free(also_rec *r) {
    for (size_t i = 0; i < r->n; i++) free(r->addrs[i]);
    free(r->addrs);
    memset(r, 0, sizeof *r);
}

/* Verify no C source in src/verdict hardcodes fprintf(stderr, "drydock-verdict. */
static void check_source_messages(void) {
    char dirp[768];
    checked_format(dirp, sizeof dirp, "%s/src/verdict", root);
    DIR *d = opendir(dirp);
    if (!d) die(dirp);
    int hits = 0;
    char hit_list[1024] = "";
    struct dirent *e;
    while ((e = readdir(d)) != NULL) {
        size_t l = strlen(e->d_name);
        if (l < 3 || strcmp(e->d_name + l - 2, ".c")) continue;
        char fp[1024];
        checked_format(fp, sizeof fp, "%s/%s", dirp, e->d_name);
        FILE *f = fopen(fp, "r");
        if (!f) die(fp);
        char line[2048];
        int ln = 0;
        while (fgets(line, sizeof line, f)) {
            ln++;
            if (strstr(line, "fprintf(stderr") && strstr(line, "\"drydock-verdict")) {
                hits++;
                size_t hl = strlen(hit_list);
                checked_format(hit_list + hl, sizeof hit_list - hl, "%s:%d ", e->d_name, ln);
            }
        }
        fclose(f);
    }
    closedir(d);
    check("tool: no fprintf(stderr) in src/verdict/*.c hardcodes drydock-verdict", hits == 0, hit_list);
}

static void check_tool_stderr(const char *app_path) {
    const char *TNAME = "custom-tool";
    char err[2048];
    cap_t cap;
    vd_run_result res;
    const char *in[1] = { app_path };

    /* 1. vd_run: bad floor */
    vd_run_opts o;
    memset(&o, 0, sizeof o);
    o.tool = TNAME;
    o.floor = "/nonexistent/floor.tsv";
    o.exports = exports_path;
    cap_begin(&cap, "floor");
    int rc = vd_run(in, 1, NULL, &o, &res);
    cap_end(&cap, err, sizeof err);
    check("tool: vd_run bad floor uses tool name", rc == 4 && !strncmp(err, "custom-tool: ", 13) && !strstr(err, "drydock-verdict"), err);

    /* 2. vd_run: bad recaulk (recaulk.c) */
    memset(&o, 0, sizeof o);
    o.tool = TNAME;
    o.floor = floor_path;
    o.exports = exports_path;
    o.recaulk = "/nonexistent/recaulk";
    cap_begin(&cap, "recaulk");
    rc = vd_run(in, 1, NULL, &o, &res);
    cap_end(&cap, err, sizeof err);
    check("tool: recaulk.c uses tool name", rc == 4 && !strncmp(err, "custom-tool: ", 13) && !strstr(err, "drydock-verdict"), err);

    /* 3. vd_run: bad executable (check_loads.c -- non-Mach-O file) */
    char txt[768];
    checked_format(txt, sizeof txt, "%s/not-macho.txt", tmpdir);
    write_text(txt, "hello\n");
    memset(&o, 0, sizeof o);
    o.tool = TNAME;
    o.floor = floor_path;
    o.exports = exports_path;
    o.references = objc_refs;
    o.resource_references = res_refs;
    o.executable = txt;
    cap_begin(&cap, "exec");
    rc = vd_run(in, 1, NULL, &o, &res);
    cap_end(&cap, err, sizeof err);
    vd_run_free(&res);
    check("tool: check_loads.c --executable warning uses tool name",
          rc == 0 && !strncmp(err, "custom-tool: ", 13) && !strstr(err, "drydock-verdict"), err);

    /* 4. inventory.c: bad TMPDIR stage creation */
    char oldtmp[768] = "";
    const char *prev = getenv("TMPDIR");
    if (prev) checked_format(oldtmp, sizeof oldtmp, "%s", prev);
    setenv("TMPDIR", "/nonexistent/stage-parent", 1);
    memset(&o, 0, sizeof o);
    o.tool = TNAME;
    o.floor = floor_path;
    o.exports = exports_path;
    cap_begin(&cap, "stage");
    rc = vd_run(in, 1, NULL, &o, &res);
    cap_end(&cap, err, sizeof err);
    if (prev) setenv("TMPDIR", oldtmp, 1); else unsetenv("TMPDIR");
    check("tool: inventory.c stage error uses tool name",
          rc == 4 && !strncmp(err, "custom-tool: ", 13) && !strstr(err, "drydock-verdict"), err);

    /* 5. check_objc.c, check_members.c, check_loads.c, check_image.c direct stderr messages with c.tool */
    vd_inventory inv;
    memset(&inv, 0, sizeof inv);
    char nowhere[768];
    checked_format(nowhere, sizeof nowhere, "%s/no-stage", tmpdir);
    inv.stage = nowhere;
    vd_ctx c;
    memset(&c, 0, sizeof c);
    c.inv = &inv;
    c.fs = vd_findings_new();
    c.full = 1;
    c.references = objc_refs;
    c.tool = TNAME;

    cap_begin(&cap, "objc_stage");
    rc = vd_check_objc(&c);
    cap_end(&cap, err, sizeof err);
    check("tool: check_objc.c stage write error uses tool name",
          rc == VD_SAID && !strncmp(err, "custom-tool: ", 13) && !strstr(err, "drydock-verdict"), err);

    cap_begin(&cap, "objc_ingest");
    rc = vd_objc_ingest(&c, "a.dylib", -1, "/nonexistent");
    cap_end(&cap, err, sizeof err);
    check("tool: check_objc.c ingest error uses tool name",
          rc == VD_SAID && !strncmp(err, "custom-tool: ", 13) && !strstr(err, "drydock-verdict"), err);

    cap_begin(&cap, "res_ingest");
    rc = vd_resources_ingest(&c, 0, -1, "/nonexistent");
    cap_end(&cap, err, sizeof err);
    check("tool: check_members.c nib ingest error uses tool name",
          rc == VD_SAID && !strncmp(err, "custom-tool: ", 13) && !strstr(err, "drydock-verdict"), err);

    vd_resolve rv;
    cap_begin(&cap, "loads_stage");
    rc = vd_resolve_open(&c, &rv);
    cap_end(&cap, err, sizeof err);
    check("tool: check_loads.c stage error uses tool name",
          rc == 4 && !strncmp(err, "custom-tool: ", 13) && !strstr(err, "drydock-verdict"), err);

    vd_member imgm;
    memset(&imgm, 0, sizeof imgm);
    char img_addr[] = "x.dylib", bad_staged[] = "/nonexistent/no-such-staged-file";
    imgm.address = img_addr;
    imgm.kind = MW_MACHO;
    imgm.staged = bad_staged;
    inv.m = &imgm;
    inv.n = 1;
    cap_begin(&cap, "image_stage");
    rc = vd_check_image(&c);
    cap_end(&cap, err, sizeof err);
    check("tool: check_image.c stage read error uses tool name",
          rc == 4 && !strncmp(err, "custom-tool: ", 13) && !strstr(err, "drydock-verdict"), err);

    vd_findings_free(c.fs);
    check_source_messages();
}

int main(int argc, char **argv) {
    if (argc < 2) die("usage: verdict_run_test REPO_ROOT");
    root = argv[1];
    cc = getenv("CC");
    if (!cc || !*cc) die("CC not set (run through tests/lib/toolchain.sh)");
    checked_format(floor_path, sizeof floor_path, "%s/reference/loads/floor.tsv", root);
    checked_format(exports_path, sizeof exports_path, "%s/reference/loads/exports.tsv.gz", root);
    checked_format(objc_refs, sizeof objc_refs, "%s/reference/objc", root);
    checked_format(res_refs, sizeof res_refs, "%s/reference/resources", root);

    const char *tmp = getenv("TMPDIR");
    checked_format(tmpdir, sizeof tmpdir, "%s/verdict-run-test.XXXXXX", tmp && *tmp ? tmp : "/tmp");
    if (!mkdtemp(tmpdir)) die("mkdtemp");

    char app[768];
    build_app(app, sizeof app);
    const char *inputs[1] = { app };

    const char *A_CLEAN  = "App.app/Contents/Frameworks/CleanDep.framework/Versions/A/CleanDep";
    const char *A_SHIPIT = "App.app/Contents/Frameworks/CleanDep.framework/Versions/A/Resources/ShipIt";
    const char *A_KEPT   = "App.app/Contents/Frameworks/CleanDep.framework/Versions/A/Libraries/Kept.dylib";
    const char *A_OBJC   = "App.app/Contents/Frameworks/ObjcDep.framework/Versions/A/ObjcDep";
    const char *A_BOTH   = "App.app/Contents/Frameworks/Both.framework/Versions/A/Both";
    const char *A_EF     = "App.app/Contents/Frameworks/Electron Framework.framework/Versions/A/Electron Framework";
    const char *A_HELPER = "App.app/Contents/Frameworks/App Helper.app/Contents/MacOS/App Helper";
    const char *A_MAIN   = "App.app/Contents/MacOS/App";
    const char *A_ADDON  = "App.app/Contents/Resources/addon.node";

    /* ---- Case 1: full=1, electron_left_out=1, also visitor ---- */
    {
        vd_run_result res;
        also_rec rec = { NULL, 0, 0, 0, 1, 0, 0, &res.inv };
        char *tool_copy = strdup("drydock-electron");
        vd_run_opts o = { tool_copy, floor_path, exports_path, objc_refs, res_refs, NULL, NULL, 1, 1,
                          record_member, &rec, NULL, 0 };
        int rc = vd_run(inputs, 1, NULL, &o, &res);
        free(tool_copy);
        check("electron_left_out: vd_run returns 0", rc == 0, "rc != 0");
        if (rc == 0) {
            check("meta: owns tool string and digests after caller frees opts",
                  res.meta.tool && !strncmp(res.meta.tool, "drydock-electron ", 17) &&
                  res.meta.floor_sha256 && res.meta.exports_sha256 && res.meta.objc_manifest_sha256 && res.exports != NULL,
                  "meta invalid");
            const vd_member *m_clean  = find_member(&res.inv, A_CLEAN);
            const vd_member *m_shipit = find_member(&res.inv, A_SHIPIT);
            const vd_member *m_kept   = find_member(&res.inv, A_KEPT);
            const vd_member *m_objc   = find_member(&res.inv, A_OBJC);
            const vd_member *m_both   = find_member(&res.inv, A_BOTH);
            const vd_member *m_ef     = find_member(&res.inv, A_EF);
            const vd_member *m_helper = find_member(&res.inv, A_HELPER);
            const vd_member *m_main   = find_member(&res.inv, A_MAIN);
            const vd_member *m_addon  = find_member(&res.inv, A_ADDON);
            const vd_member *m_objc_fw = find_member(&res.inv, "App.app/Contents/Frameworks/ObjcDep.framework");
            const vd_member *m_clean_fw = find_member(&res.inv, "App.app/Contents/Frameworks/CleanDep.framework");
            const vd_member *m_clean_res = find_member(&res.inv, "App.app/Contents/Frameworks/CleanDep.framework/Versions/A/Resources");

            check("only_electron: CleanDep has no findings of its own", count_findings(res.fs, A_CLEAN, NULL) == 0, "has findings");
            check("only_electron: CleanDep is VD_EL_YES even with no finding", m_clean && m_clean->only_electron == VD_EL_YES, "not VD_EL_YES");
            check("only_electron: ShipIt (unloaded program in CleanDep.framework) is VD_EL_YES",
                  m_shipit && m_shipit->only_electron == VD_EL_YES, "not VD_EL_YES");
            check("only_electron: Kept.dylib (loaded by App, inside CleanDep.framework) is 0",
                  m_kept && m_kept->only_electron == 0, "not 0");
            check("only_electron: ObjcDep (only runtime loads it) is VD_EL_YES",
                  m_objc && m_objc->only_electron == VD_EL_YES, "not VD_EL_YES");
            check("only_electron: ObjcDep.framework directory (no kept image inside) is VD_EL_YES",
                  m_objc_fw && m_objc_fw->only_electron == VD_EL_YES, "not VD_EL_YES");
            check("only_electron: CleanDep.framework directory (holds Kept.dylib) is 0",
                  m_clean_fw && m_clean_fw->only_electron == 0, "not 0");
            check("only_electron: CleanDep.framework/Versions/A/Resources directory (no kept image below) is VD_EL_YES",
                  m_clean_res && m_clean_res->only_electron == VD_EL_YES, "not VD_EL_YES");
            check("only_electron: Both (App also reaches it) is 0", m_both && m_both->only_electron == 0, "not 0");
            check("only_electron: Electron Framework is VD_EL_YES", m_ef && m_ef->only_electron == VD_EL_YES, "not VD_EL_YES");
            check("only_electron: App Helper is VD_EL_YES", m_helper && m_helper->only_electron == VD_EL_YES, "not VD_EL_YES");
            check("only_electron: main executable is 0", m_main && m_main->only_electron == 0, "not 0");
            check("only_electron: addon.node is 0", m_addon && m_addon->only_electron == 0, "not 0");

            check("electron_left_out: chained Electron Framework is not lowered (staged by load commands alone)",
                  m_ef && !m_ef->img[0].lowered && !m_ef->staged && m_ef->img[0].graph_copy != NULL, "was lowered or staged");
            check("electron_left_out: chained App Helper (sorting before Electron Framework) is not lowered",
                  m_helper && !m_helper->img[0].lowered && !m_helper->staged && m_helper->img[0].graph_copy != NULL,
                  "was lowered or staged");
            check("electron_left_out: ObjcDep gets no objc finding", count_findings(res.fs, A_OBJC, "objc") == 0, "got objc finding");
            check("electron_left_out: addon.node beside it still gets its objc finding",
                  count_findings(res.fs, A_ADDON, "objc") >= 1, "missing objc finding");

            int match = rec.n == res.inv.n && !rec.dup && rec.before_ok;
            for (size_t i = 0; match && i < rec.n; i++)
                if (strcmp(rec.addrs[i], res.inv.m[i].address)) match = 0;
            check("also: sees each member once in walk order before inventory", match, "mismatch, duplicate, or after inventory");
            vd_run_free(&res);
        }
        also_free(&rec);
    }

    /* ---- Control: full=1, electron_left_out=0: runtime IS lowered and ObjcDep DOES get objc finding ---- */
    {
        vd_run_opts o = { "drydock-verdict", floor_path, exports_path, objc_refs, res_refs, NULL, NULL, 1, 0, NULL, NULL, NULL, 0 };
        vd_run_result res;
        int rc = vd_run(inputs, 1, NULL, &o, &res);
        check("control: vd_run without electron_left_out returns 0", rc == 0, "rc != 0");
        if (rc == 0) {
            const vd_member *m_ef = find_member(&res.inv, A_EF);
            check("control: chained Electron Framework is lowered when electron_left_out=0",
                  m_ef && m_ef->img[0].lowered && m_ef->staged != NULL, "not lowered");
            check("control: ObjcDep gets its objc finding when electron_left_out=0",
                  count_findings(res.fs, A_OBJC, "objc") >= 1, "missing objc finding");
            vd_run_free(&res);
        }
    }

    /* ---- Case 2: also returning nonzero (and specifically MW_UNREADABLE) stops the walk cleanly ---- */
    {
        also_rec rec = { NULL, 0, 0, 0, 1, 2, 7, NULL };
        vd_run_opts o = { "drydock-electron", floor_path, exports_path, objc_refs, res_refs, NULL, NULL, 0, 0,
                          record_member, &rec, NULL, 0 };
        vd_run_result res;
        int rc = vd_run(inputs, 1, NULL, &o, &res);
        check("also: nonzero return stops the walk and vd_run returns 4", rc == 4 && rec.n == 2, "did not stop");
        also_free(&rec);
    }
    {
        also_rec rec = { NULL, 0, 0, 0, 1, 1, MW_UNREADABLE, NULL };
        vd_run_opts o = { "drydock-electron", floor_path, exports_path, objc_refs, res_refs, NULL, NULL, 0, 0,
                          record_member, &rec, NULL, 0 };
        vd_run_result res;
        char err[512];
        cap_t cap;
        cap_begin(&cap, "also_unreadable");
        int rc = vd_run(inputs, 1, NULL, &o, &res);
        cap_end(&cap, err, sizeof err);
        check("also: returning MW_UNREADABLE does not print a false unreadable-input error",
              rc == 4 && rec.n == 1 && err[0] == '\0', err);
        also_free(&rec);
    }

    /* ---- Case 3: broken zip beside the app: only_electron is STILL VD_EL_YES ---- */
    {
        char bzip[768];
        checked_format(bzip, sizeof bzip, "%s/Contents/Resources/broken.zip", app);
        write_bytes(bzip, "PK\003\004bad", 7);
        vd_run_opts o = { "drydock-electron", floor_path, exports_path, objc_refs, res_refs, NULL, NULL, 0, 1, NULL, NULL, NULL, 0 };
        vd_run_result res;
        int rc = vd_run(inputs, 1, NULL, &o, &res);
        check("broken zip: vd_run returns 0", rc == 0, "rc != 0");
        if (rc == 0) {
            const vd_member *m_clean  = find_member(&res.inv, A_CLEAN);
            const vd_member *m_shipit = find_member(&res.inv, A_SHIPIT);
            const vd_member *m_both   = find_member(&res.inv, A_BOTH);
            check("broken zip: CleanDep is still VD_EL_YES", m_clean && m_clean->only_electron == VD_EL_YES, "not VD_EL_YES");
            check("broken zip: ShipIt is still VD_EL_YES", m_shipit && m_shipit->only_electron == VD_EL_YES, "not VD_EL_YES");
            check("broken zip: Both is still 0", m_both && m_both->only_electron == 0, "not 0");
            vd_run_free(&res);
        }
        unlink(bzip);
    }

    /* ---- Case 4: image whose load commands cannot be read: VD_EL_UNKNOWN ---- */
    {
        char badimg[768], src[768], cmd[2048];
        checked_format(src, sizeof src, "%s/bld/bad.c", tmpdir);
        write_text(src, "int bad(void) { return 0; }\n");
        checked_format(badimg, sizeof badimg, "%s/Contents/Resources/bad.node", app);
        checked_format(cmd, sizeof cmd, "-O1 -bundle -o '%s' '%s'", badimg, src);
        run_cc(cmd);
        corrupt_nsects(badimg);

        vd_run_opts o = { "drydock-electron", floor_path, exports_path, objc_refs, res_refs, NULL, NULL, 1, 1, NULL, NULL, NULL, 0 };
        vd_run_result res;
        int rc = vd_run(inputs, 1, NULL, &o, &res);
        check("unreadable load commands: vd_run returns 0", rc == 0, "rc != 0");
        if (rc == 0) {
            const vd_member *m_clean  = find_member(&res.inv, A_CLEAN);
            const vd_member *m_shipit = find_member(&res.inv, A_SHIPIT);
            const vd_member *m_objc   = find_member(&res.inv, A_OBJC);
            const vd_member *m_both   = find_member(&res.inv, A_BOTH);
            const vd_member *m_ef     = find_member(&res.inv, A_EF);
            const vd_member *m_addon  = find_member(&res.inv, A_ADDON);
            check("unreadable load commands: CleanDep is VD_EL_UNKNOWN",
                  m_clean && m_clean->only_electron == VD_EL_UNKNOWN, "not VD_EL_UNKNOWN");
            check("unreadable load commands: ShipIt is VD_EL_UNKNOWN",
                  m_shipit && m_shipit->only_electron == VD_EL_UNKNOWN, "not VD_EL_UNKNOWN");
            check("unreadable load commands: ObjcDep is VD_EL_UNKNOWN and still gets objc finding",
                  m_objc && m_objc->only_electron == VD_EL_UNKNOWN && count_findings(res.fs, A_OBJC, "objc") >= 1,
                  "not VD_EL_UNKNOWN or skipped objc");
            check("unreadable load commands: Both (reached by App) is 0", m_both && m_both->only_electron == 0, "not 0");
            check("unreadable load commands: Electron Framework is still VD_EL_YES",
                  m_ef && m_ef->only_electron == VD_EL_YES, "not VD_EL_YES");
            check("unreadable load commands: addon.node is 0", m_addon && m_addon->only_electron == 0, "not 0");
            vd_run_free(&res);
        }
        unlink(badimg);
    }

    /* ---- Case 5: tool name in every stderr message ---- */
    check_tool_stderr(app);

    /* ---- Case 6 (review #1 & #3): App.zip without directory entries: synthesized Main.storyboardc cited AND
     * Helper sorting before Electron Framework is not lowered under electron_left_out=1 ---- */
    {
        char azip[768], sb_src[768], sb_dst[768];
        checked_format(azip, sizeof azip, "%s/App.zip", tmpdir);
        zip_w zw;
        zip_open(&zw, azip);
        zip_add_dir(&zw, "App.app", app);
        static const char *const sbf[] = { "Info.plist", "DDFixtureScene.nib", "Svc-aa-001-view-Svw-aa-003.nib" };
        for (size_t k = 0; k < sizeof sbf / sizeof *sbf; k++) {
            checked_format(sb_src, sizeof sb_src, "%s/tests/resources/fixtures/nib/Main.storyboardc/%s", root, sbf[k]);
            checked_format(sb_dst, sizeof sb_dst, "App.app/Contents/Frameworks/ObjcDep.framework/Versions/A/Resources/Main.storyboardc/%s", sbf[k]);
            zip_add_file(&zw, sb_dst, sb_src);
        }
        zip_close(&zw);
        const char *zin[1] = { azip };
        vd_run_opts o = { "drydock-verdict", floor_path, exports_path, objc_refs, res_refs, NULL, NULL, 0, 0, NULL, NULL, NULL, 0 };
        vd_run_result res;
        int rc = vd_run(zin, 1, NULL, &o, &res);
        const char *sb_addr = "App.zip!App.app/Contents/Frameworks/ObjcDep.framework/Versions/A/Resources/Main.storyboardc";
        const vd_finding *f = rc == 0 ? find_finding(res.fs, sb_addr, "nibs") : NULL;
        const char *cited = ev_val(f, "electron_finding_at");
        check("review #1: synthesized Main.storyboardc directory in zip becomes speculative citing Electron app",
              rc == 0 && f && f->severity == VD_SPECULATIVE && cited && !strcmp(cited, "App.zip!App.app"),
              f ? (cited ? cited : vd_severity_name(f->severity)) : "finding missing");
        if (rc == 0) vd_run_free(&res);

        o.electron_left_out = 1;
        rc = vd_run(zin, 1, NULL, &o, &res);
        const vd_member *z_ef = rc == 0 ? find_member(&res.inv, "App.zip!App.app/Contents/Frameworks/Electron Framework.framework/Versions/A/Electron Framework") : NULL;
        const vd_member *z_hp = rc == 0 ? find_member(&res.inv, "App.zip!App.app/Contents/Frameworks/App Helper.app/Contents/MacOS/App Helper") : NULL;
        check("review #3: electron_left_out=1 in App.zip does not lower Electron Framework",
              rc == 0 && z_ef && !z_ef->img[0].lowered && !z_ef->staged && z_ef->img[0].graph_copy != NULL, "lowered");
        check("review #3: electron_left_out=1 in App.zip does not lower Helper sorting before Electron Framework",
              rc == 0 && z_hp && !z_hp->img[0].lowered && !z_hp->staged && z_hp->img[0].graph_copy != NULL, "lowered");
        if (rc == 0) vd_run_free(&res);
        unlink(azip);

        /* Control for #3: a non-Electron app with a Helper app still lowers its Helper under electron_left_out=1. */
        char plain[768], pp[768], args[2048];
        checked_format(plain, sizeof plain, "%s/Plain.app", tmpdir); mk_dir(plain);
        checked_format(pp, sizeof pp, "%s/Contents", plain); mk_dir(pp);
        checked_format(pp, sizeof pp, "%s/Contents/Frameworks", plain); mk_dir(pp);
        checked_format(pp, sizeof pp, "%s/Contents/Frameworks/Plain Helper.app", plain); mk_dir(pp);
        checked_format(pp, sizeof pp, "%s/Contents/Frameworks/Plain Helper.app/Contents", plain); mk_dir(pp);
        checked_format(pp, sizeof pp, "%s/Contents/Frameworks/Plain Helper.app/Contents/MacOS", plain); mk_dir(pp);
        checked_format(args, sizeof args, "-O1 -mmacosx-version-min=12.0 -Wl,-fixup_chains -o '%s/Contents/Frameworks/Plain Helper.app/Contents/MacOS/Plain Helper' '%s/bld/shipit.c'", plain, tmpdir);
        run_cc(args);
        const char *pin[1] = { plain };
        rc = vd_run(pin, 1, NULL, &o, &res);
        const vd_member *ph = rc == 0 ? find_member(&res.inv, "Plain.app/Contents/Frameworks/Plain Helper.app/Contents/MacOS/Plain Helper") : NULL;
        check("review #3 control: non-Electron Helper app is still lowered under electron_left_out=1",
              rc == 0 && ph && ph->img[0].lowered && ph->staged != NULL, "not lowered");
        if (rc == 0) vd_run_free(&res);
    }

    /* ---- Case 7 (review #2): nested Electron app attributes each citation to its own app ---- */
    {
        char outer[768], inner[768], p[768], args[3500];
        checked_format(outer, sizeof outer, "%s/Outer.app", tmpdir); mk_dir(outer);
        checked_format(p, sizeof p, "%s/Contents", outer); mk_dir(p);
        checked_format(p, sizeof p, "%s/Contents/MacOS", outer); mk_dir(p);
        checked_format(p, sizeof p, "%s/Contents/Frameworks", outer); mk_dir(p);
        checked_format(p, sizeof p, "%s/Contents/Frameworks/Electron Framework.framework", outer); mk_dir(p);
        checked_format(p, sizeof p, "%s/Contents/Frameworks/Electron Framework.framework/Versions", outer); mk_dir(p);
        checked_format(p, sizeof p, "%s/Contents/Frameworks/Electron Framework.framework/Versions/A", outer); mk_dir(p);
        checked_format(p, sizeof p, "%s/Contents/Frameworks/OuterDep.framework", outer); mk_dir(p);
        checked_format(p, sizeof p, "%s/Contents/Frameworks/OuterDep.framework/Versions", outer); mk_dir(p);
        checked_format(p, sizeof p, "%s/Contents/Frameworks/OuterDep.framework/Versions/A", outer); mk_dir(p);
        checked_format(inner, sizeof inner, "%s/Contents/Frameworks/Inner.app", outer); mk_dir(inner);
        checked_format(p, sizeof p, "%s/Contents", inner); mk_dir(p);
        checked_format(p, sizeof p, "%s/Contents/MacOS", inner); mk_dir(p);
        checked_format(p, sizeof p, "%s/Contents/Frameworks", inner); mk_dir(p);
        checked_format(p, sizeof p, "%s/Contents/Frameworks/Electron Framework.framework", inner); mk_dir(p);
        checked_format(p, sizeof p, "%s/Contents/Frameworks/Electron Framework.framework/Versions", inner); mk_dir(p);
        checked_format(p, sizeof p, "%s/Contents/Frameworks/Electron Framework.framework/Versions/A", inner); mk_dir(p);
        checked_format(p, sizeof p, "%s/Contents/Frameworks/InnerDep.framework", inner); mk_dir(p);
        checked_format(p, sizeof p, "%s/Contents/Frameworks/InnerDep.framework/Versions", inner); mk_dir(p);
        checked_format(p, sizeof p, "%s/Contents/Frameworks/InnerDep.framework/Versions/A", inner); mk_dir(p);

        checked_format(p, sizeof p, "%s/bld/odep.c", tmpdir); write_text(p, "int ODep(void) { return 1; }\n");
        checked_format(p, sizeof p, "%s/bld/idep.c", tmpdir); write_text(p, "int IDep(void) { return 2; }\n");
        checked_format(p, sizeof p, "%s/bld/oef.c", tmpdir);  write_text(p, "int ODep(void); int oef(void) { return ODep(); }\n");
        checked_format(p, sizeof p, "%s/bld/ief.c", tmpdir);  write_text(p, "int IDep(void); int ief(void) { return IDep(); }\n");
        checked_format(p, sizeof p, "%s/bld/om.c", tmpdir);   write_text(p, "int oef(void); int main(void) { return oef(); }\n");
        checked_format(p, sizeof p, "%s/bld/im.c", tmpdir);   write_text(p, "int ief(void); int main(void) { return ief(); }\n");

        char odep[768], idep[768], oef[768], ief[768];
        checked_format(odep, sizeof odep, "%s/Contents/Frameworks/OuterDep.framework/Versions/A/OuterDep", outer);
        checked_format(idep, sizeof idep, "%s/Contents/Frameworks/InnerDep.framework/Versions/A/InnerDep", inner);
        checked_format(oef, sizeof oef, "%s/Contents/Frameworks/Electron Framework.framework/Versions/A/Electron Framework", outer);
        checked_format(ief, sizeof ief, "%s/Contents/Frameworks/Electron Framework.framework/Versions/A/Electron Framework", inner);

        checked_format(args, sizeof args, "-O1 -mmacosx-version-min=11.0 -dynamiclib -install_name '@rpath/OuterDep.framework/Versions/A/OuterDep' -o '%s' '%s/bld/odep.c'", odep, tmpdir); run_cc(args);
        checked_format(args, sizeof args, "-O1 -mmacosx-version-min=11.0 -dynamiclib -install_name '@rpath/InnerDep.framework/Versions/A/InnerDep' -o '%s' '%s/bld/idep.c'", idep, tmpdir); run_cc(args);
        checked_format(args, sizeof args, "-O1 -dynamiclib -install_name '@rpath/Electron Framework.framework/Versions/A/Electron Framework' -o '%s' '%s/bld/oef.c' '%s'", oef, tmpdir, odep); run_cc(args);
        checked_format(args, sizeof args, "-O1 -dynamiclib -install_name '@rpath/Electron Framework.framework/Versions/A/Electron Framework' -o '%s' '%s/bld/ief.c' '%s'", ief, tmpdir, idep); run_cc(args);
        checked_format(args, sizeof args, "-O1 -o '%s/Contents/MacOS/Outer' '%s/bld/om.c' '%s' -Wl,-rpath,@executable_path/../Frameworks", outer, tmpdir, oef); run_cc(args);
        checked_format(args, sizeof args, "-O1 -o '%s/Contents/MacOS/Inner' '%s/bld/im.c' '%s' -Wl,-rpath,@executable_path/../Frameworks", inner, tmpdir, ief); run_cc(args);

        const char *oin[1] = { outer };
        vd_run_opts o = { "drydock-verdict", floor_path, exports_path, objc_refs, res_refs, NULL, NULL, 0, 0, NULL, NULL, NULL, 0 };
        vd_run_result res;
        int rc = vd_run(oin, 1, NULL, &o, &res);
        const vd_finding *fo = rc == 0 ? find_finding(res.fs, "Outer.app/Contents/Frameworks/OuterDep.framework/Versions/A/OuterDep", "floor") : NULL;
        const vd_finding *fi = rc == 0 ? find_finding(res.fs, "Outer.app/Contents/Frameworks/Inner.app/Contents/Frameworks/InnerDep.framework/Versions/A/InnerDep", "floor") : NULL;
        const char *co = ev_val(fo, "electron_finding_at"), *ci = ev_val(fi, "electron_finding_at");
        check("review #2: OuterDep cites Outer.app",
              rc == 0 && fo && fo->severity == VD_SPECULATIVE && co && !strcmp(co, "Outer.app"), co ? co : "missing");
        check("review #2: InnerDep cites Inner.app, not Outer.app",
              rc == 0 && fi && fi->severity == VD_SPECULATIVE && ci && !strcmp(ci, "Outer.app/Contents/Frameworks/Inner.app"),
              ci ? ci : "missing");
        if (rc == 0) vd_run_free(&res);
    }

    /* ---- Case 8 (review #4): valid zip inside Electron app containing malformed Mach-O does not blind graph ---- */
    {
        char badm[768], src[768], vzip[768], cmd[2048];
        checked_format(src, sizeof src, "%s/bld/badzip.c", tmpdir);
        write_text(src, "int badzip(void) { return 0; }\n");
        checked_format(badm, sizeof badm, "%s/bld/bad.dylib", tmpdir);
        checked_format(cmd, sizeof cmd, "-O1 -dynamiclib -o '%s' '%s'", badm, src);
        run_cc(cmd);
        corrupt_nsects(badm);
        checked_format(vzip, sizeof vzip, "%s/Contents/Resources/valid.zip", app);
        zip_w zw;
        zip_open(&zw, vzip);
        zip_add_file(&zw, "bad.dylib", badm);
        zip_close(&zw);

        vd_run_opts o = { "drydock-electron", floor_path, exports_path, objc_refs, res_refs, NULL, NULL, 0, 1, NULL, NULL, NULL, 0 };
        vd_run_result res;
        int rc = vd_run(inputs, 1, NULL, &o, &res);
        const vd_member *m_clean  = rc == 0 ? find_member(&res.inv, A_CLEAN) : NULL;
        const vd_member *m_shipit = rc == 0 ? find_member(&res.inv, A_SHIPIT) : NULL;
        check("review #4: malformed Mach-O inside valid zip keeps CleanDep VD_EL_YES",
              rc == 0 && m_clean && m_clean->only_electron == VD_EL_YES, "became UNKNOWN or 0");
        check("review #4: malformed Mach-O inside valid zip keeps ShipIt VD_EL_YES",
              rc == 0 && m_shipit && m_shipit->only_electron == VD_EL_YES, "became UNKNOWN or 0");
        if (rc == 0) vd_run_free(&res);
        unlink(vzip);
    }

    /* ---- Case 9 (review #5): vd_run_result is movable by value without dangling meta pointers ---- */
    {
        char exe[768];
        checked_format(exe, sizeof exe, "%s/Contents/MacOS/App", app);
        vd_run_opts o = { "drydock-verdict", floor_path, exports_path, objc_refs, res_refs, NULL, exe, 1, 1, NULL, NULL, NULL, 0 };
        vd_run_result orig, moved;
        int rc = vd_run(inputs, 1, NULL, &o, &orig);
        check("review #5: vd_run for move test returns 0", rc == 0, "rc != 0");
        if (rc == 0) {
            unsigned char want_fl[32], want_ex[32], want_ob[32], want_ee[32];
            memcpy(want_fl, orig.meta.floor_sha256, 32);
            memcpy(want_ex, orig.meta.exports_sha256, 32);
            memcpy(want_ob, orig.meta.objc_manifest_sha256, 32);
            memcpy(want_ee, orig.meta.executable_sha256, 32);
            moved = orig;
            memset(&orig, 0x55, sizeof orig);
            int ok = !memcmp(moved.meta.floor_sha256, want_fl, 32) &&
                     !memcmp(moved.meta.exports_sha256, want_ex, 32) &&
                     !memcmp(moved.meta.objc_manifest_sha256, want_ob, 32) &&
                     !memcmp(moved.meta.executable_sha256, want_ee, 32);
            uint8_t *json = NULL;
            size_t jn = 0;
            if (ok) ok = vd_report_json(&moved.inv, moved.fs, &moved.meta, &json, &jn) == 0 && jn > 0;
            free(json);
            check("review #5: moving vd_run_result by value keeps meta digests valid", ok, "dangling meta pointer");
            vd_run_free(&moved);
        }
    }

    /* ---- Case 10 (review #7): direct vd_check_electron() cleans up lazy electron_state ---- */
    {
        vd_inventory inv;
        mld_floor *fl = NULL;
        mld_exports *ex = NULL;
        int rc = vd_inventory_build(inputs, 1, &MW_DEFAULT_LIMITS, &inv);
        if (rc == MW_OK && mld_floor_open(floor_path, &fl) == MLD_OK && mld_exports_open(exports_path, fl, &ex) == MLD_OK) {
            vd_ctx c;
            memset(&c, 0, sizeof c);
            c.inv = &inv;
            c.fs = vd_findings_new();
            c.floor = fl;
            c.ex = ex;
            int cr = vd_check_loads(&c) || vd_check_electron(&c);
            check("review #7: direct vd_check_electron() leaves c.electron_state NULL",
                  cr == 0 && c.electron_state == NULL, "leaked electron_state");
            vd_deps_free(&c.deps);
            free(c.judged);
            vd_findings_free(c.fs);
        } else {
            check("review #7: direct setup", 0, "setup failed");
        }
        mld_exports_free(ex);
        mld_floor_free(fl);
        vd_inventory_free(&inv);
    }

    char rm[768];
    checked_format(rm, sizeof rm, "rm -rf '%s'", tmpdir);
    if (system(rm) != 0) fails++;
    printf("verdict_run_test: %d failure(s)\n", fails);
    if (fails) return 1;
    printf("PASS verdict_run_test\n");
    return 0;
}
