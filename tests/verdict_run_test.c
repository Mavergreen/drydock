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
    int n = snprintf(cmd, sizeof cmd, "'%s' %s", cc, args);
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

/* Capture stderr during a block. */
typedef struct { int saved, fd; char path[768]; } cap_t;
static void cap_begin(cap_t *c, const char *name) {
    fflush(stderr);
    snprintf(c->path, sizeof c->path, "%s/%s.err", tmpdir, name);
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
    snprintf(b, sizeof b, "%s/bld", tmpdir);
    mk_dir(b);
    snprintf(app_path, apsz, "%s/App.app", tmpdir);
    mk_dir(app_path);
    snprintf(p, sizeof p, "%s/Contents", app_path); mk_dir(p);
    snprintf(p, sizeof p, "%s/Contents/MacOS", app_path); mk_dir(p);
    snprintf(p, sizeof p, "%s/Contents/Resources", app_path); mk_dir(p);
    snprintf(p, sizeof p, "%s/Contents/Frameworks", app_path); mk_dir(p);
    snprintf(p, sizeof p, "%s/Contents/Frameworks/App Helper.app", app_path); mk_dir(p);
    snprintf(p, sizeof p, "%s/Contents/Frameworks/App Helper.app/Contents", app_path); mk_dir(p);
    snprintf(p, sizeof p, "%s/Contents/Frameworks/App Helper.app/Contents/MacOS", app_path); mk_dir(p);
    snprintf(p, sizeof p, "%s/Contents/Frameworks/Electron Framework.framework", app_path); mk_dir(p);
    snprintf(p, sizeof p, "%s/Contents/Frameworks/Electron Framework.framework/Versions", app_path); mk_dir(p);
    snprintf(p, sizeof p, "%s/Contents/Frameworks/Electron Framework.framework/Versions/A", app_path); mk_dir(p);
    snprintf(p, sizeof p, "%s/Contents/Frameworks/CleanDep.framework", app_path); mk_dir(p);
    snprintf(p, sizeof p, "%s/Contents/Frameworks/CleanDep.framework/Versions", app_path); mk_dir(p);
    snprintf(p, sizeof p, "%s/Contents/Frameworks/CleanDep.framework/Versions/A", app_path); mk_dir(p);
    snprintf(p, sizeof p, "%s/Contents/Frameworks/CleanDep.framework/Versions/A/Resources", app_path); mk_dir(p);
    snprintf(p, sizeof p, "%s/Contents/Frameworks/CleanDep.framework/Versions/A/Libraries", app_path); mk_dir(p);
    snprintf(p, sizeof p, "%s/Contents/Frameworks/ObjcDep.framework", app_path); mk_dir(p);
    snprintf(p, sizeof p, "%s/Contents/Frameworks/ObjcDep.framework/Versions", app_path); mk_dir(p);
    snprintf(p, sizeof p, "%s/Contents/Frameworks/ObjcDep.framework/Versions/A", app_path); mk_dir(p);
    snprintf(p, sizeof p, "%s/Contents/Frameworks/Both.framework", app_path); mk_dir(p);
    snprintf(p, sizeof p, "%s/Contents/Frameworks/Both.framework/Versions", app_path); mk_dir(p);
    snprintf(p, sizeof p, "%s/Contents/Frameworks/Both.framework/Versions/A", app_path); mk_dir(p);

    snprintf(p, sizeof p, "%s/Contents/Info.plist", app_path);
    write_text(p, "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
                  "<!DOCTYPE plist PUBLIC \"-//Apple//DTD PLIST 1.0//EN\" \"http://www.apple.com/DTDs/PropertyList-1.0.dtd\">\n"
                  "<plist version=\"1.0\"><dict><key>CFBundleExecutable</key><string>App</string></dict></plist>\n");

    snprintf(p, sizeof p, "%s/cleandep.c", b); write_text(p, "int CleanDep(void) { return 1; }\n");
    snprintf(p, sizeof p, "%s/kept.c", b);     write_text(p, "int Kept(void) { return 2; }\n");
    snprintf(p, sizeof p, "%s/both.c", b);     write_text(p, "int Both(void) { return 3; }\n");
    snprintf(p, sizeof p, "%s/shipit.c", b);   write_text(p, "int main(void) { return 0; }\n");
    snprintf(p, sizeof p, "%s/objcdep.c", b);
    write_text(p, "#include <objc/runtime.h>\n#include <objc/message.h>\n"
                  "int ObjcDep(void) { return ((void *(*)(void *, SEL))objc_msgSend)((void *)objc_getClass(\"NSVisualEffectView\"), sel_registerName(\"new\")) != 0; }\n");
    snprintf(p, sizeof p, "%s/addon.c", b);
    write_text(p, "#include <objc/runtime.h>\n#include <objc/message.h>\n"
                  "int addon(void) { return ((void *(*)(void *, SEL))objc_msgSend)((void *)objc_getClass(\"NSVisualEffectView\"), sel_registerName(\"new\")) != 0; }\n");
    snprintf(p, sizeof p, "%s/ef.c", b);
    write_text(p, "int CleanDep(void); int ObjcDep(void); int Both(void);\n"
                  "int ef(void) { return CleanDep() + ObjcDep() + Both(); }\n");
    snprintf(p, sizeof p, "%s/helper.c", b);
    write_text(p, "int ef(void); int main(void) { return ef(); }\n");
    snprintf(p, sizeof p, "%s/main.c", b);
    write_text(p, "int ef(void); int Both(void); int Kept(void);\n"
                  "int main(void) { return ef() + Both() + Kept(); }\n");

    const char *fw_fmt = "'%s/Contents/Frameworks/%s'";
    char cleandep[768], kept[768], both[768], shipit[768], objcdep[768], ef[768], helper[768], mainbin[768], addon[768];
    snprintf(cleandep, sizeof cleandep, fw_fmt, app_path, "CleanDep.framework/Versions/A/CleanDep");
    snprintf(kept, sizeof kept, fw_fmt, app_path, "CleanDep.framework/Versions/A/Libraries/Kept.dylib");
    snprintf(shipit, sizeof shipit, fw_fmt, app_path, "CleanDep.framework/Versions/A/Resources/ShipIt");
    snprintf(objcdep, sizeof objcdep, fw_fmt, app_path, "ObjcDep.framework/Versions/A/ObjcDep");
    snprintf(both, sizeof both, fw_fmt, app_path, "Both.framework/Versions/A/Both");
    snprintf(ef, sizeof ef, fw_fmt, app_path, "Electron Framework.framework/Versions/A/Electron Framework");
    snprintf(helper, sizeof helper, fw_fmt, app_path, "App Helper.app/Contents/MacOS/App Helper");
    snprintf(mainbin, sizeof mainbin, "'%s/Contents/MacOS/App'", app_path);
    snprintf(addon, sizeof addon, "'%s/Contents/Resources/addon.node'", app_path);

    snprintf(args, sizeof args, "-O1 -dynamiclib -install_name '@rpath/CleanDep.framework/Versions/A/CleanDep' -o %s '%s/cleandep.c'", cleandep, b);
    run_cc(args);
    snprintf(args, sizeof args, "-O1 -dynamiclib -install_name '@rpath/CleanDep.framework/Versions/A/Libraries/Kept.dylib' -o %s '%s/kept.c'", kept, b);
    run_cc(args);
    snprintf(args, sizeof args, "-O1 -o %s '%s/shipit.c'", shipit, b);
    run_cc(args);
    snprintf(args, sizeof args, "-O1 -dynamiclib -install_name '@rpath/ObjcDep.framework/Versions/A/ObjcDep' -o %s '%s/objcdep.c' -lobjc", objcdep, b);
    run_cc(args);
    snprintf(args, sizeof args, "-O1 -dynamiclib -install_name '@rpath/Both.framework/Versions/A/Both' -o %s '%s/both.c'", both, b);
    run_cc(args);
    snprintf(args, sizeof args, "-O1 -mmacosx-version-min=12.0 -Wl,-fixup_chains -dynamiclib "
                                "-install_name '@rpath/Electron Framework.framework/Versions/A/Electron Framework' "
                                "-o %s '%s/ef.c' %s %s %s", ef, b, cleandep, objcdep, both);
    run_cc(args);
    snprintf(args, sizeof args, "-O1 -mmacosx-version-min=12.0 -Wl,-fixup_chains -o %s '%s/helper.c' %s -Wl,-rpath,@executable_path/../../..",
             helper, b, ef);
    run_cc(args);
    snprintf(args, sizeof args, "-O1 -o %s '%s/main.c' %s %s %s -Wl,-rpath,@executable_path/../Frameworks",
             mainbin, b, ef, both, kept);
    run_cc(args);
    snprintf(args, sizeof args, "-O1 -bundle -o %s '%s/addon.c' -lobjc", addon, b);
    run_cc(args);
}

typedef struct { char **addrs; size_t n, cap; int dup, before_ok, stop_at; const vd_inventory *inv; } also_rec;

static int record_member(const mw_member *m, void *ctx) {
    also_rec *r = ctx;
    if (r->inv && r->inv->n != r->n) r->before_ok = 0;
    if (r->stop_at > 0 && (int)r->n == r->stop_at) return 7;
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
    snprintf(dirp, sizeof dirp, "%s/src/verdict", root);
    DIR *d = opendir(dirp);
    if (!d) die(dirp);
    int hits = 0;
    char hit_list[1024] = "";
    struct dirent *e;
    while ((e = readdir(d)) != NULL) {
        size_t l = strlen(e->d_name);
        if (l < 3 || strcmp(e->d_name + l - 2, ".c")) continue;
        char fp[1024];
        snprintf(fp, sizeof fp, "%s/%s", dirp, e->d_name);
        FILE *f = fopen(fp, "r");
        if (!f) die(fp);
        char line[2048];
        int ln = 0;
        while (fgets(line, sizeof line, f)) {
            ln++;
            if (strstr(line, "fprintf(stderr") && strstr(line, "\"drydock-verdict")) {
                hits++;
                size_t hl = strlen(hit_list);
                snprintf(hit_list + hl, sizeof hit_list - hl, "%s:%d ", e->d_name, ln);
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
    snprintf(txt, sizeof txt, "%s/not-macho.txt", tmpdir);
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
    if (prev) snprintf(oldtmp, sizeof oldtmp, "%s", prev);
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
    snprintf(nowhere, sizeof nowhere, "%s/no-stage", tmpdir);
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
    snprintf(floor_path, sizeof floor_path, "%s/reference/loads/floor.tsv", root);
    snprintf(exports_path, sizeof exports_path, "%s/reference/loads/exports.tsv.gz", root);
    snprintf(objc_refs, sizeof objc_refs, "%s/reference/objc", root);
    snprintf(res_refs, sizeof res_refs, "%s/reference/resources", root);

    const char *tmp = getenv("TMPDIR");
    snprintf(tmpdir, sizeof tmpdir, "%s/verdict-run-test.XXXXXX", tmp && *tmp ? tmp : "/tmp");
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
        also_rec rec = { NULL, 0, 0, 0, 1, 0, &res.inv };
        char *tool_copy = strdup("drydock-electron");
        vd_run_opts o = { tool_copy, floor_path, exports_path, objc_refs, res_refs, NULL, NULL, 1, 1,
                          record_member, &rec };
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

            check("only_electron: CleanDep has no findings of its own", count_findings(res.fs, A_CLEAN, NULL) == 0, "has findings");
            check("only_electron: CleanDep is VD_EL_YES even with no finding", m_clean && m_clean->only_electron == VD_EL_YES, "not VD_EL_YES");
            check("only_electron: ShipIt (unloaded program in CleanDep.framework) is VD_EL_YES",
                  m_shipit && m_shipit->only_electron == VD_EL_YES, "not VD_EL_YES");
            check("only_electron: Kept.dylib (loaded by App, inside CleanDep.framework) is 0",
                  m_kept && m_kept->only_electron == 0, "not 0");
            check("only_electron: ObjcDep (only runtime loads it) is VD_EL_YES",
                  m_objc && m_objc->only_electron == VD_EL_YES, "not VD_EL_YES");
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
        vd_run_opts o = { "drydock-verdict", floor_path, exports_path, objc_refs, res_refs, NULL, NULL, 1, 0, NULL, NULL };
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

    /* ---- Case 2: also returning nonzero stops the walk ---- */
    {
        also_rec rec = { NULL, 0, 0, 0, 1, 2, NULL };
        vd_run_opts o = { "drydock-electron", floor_path, exports_path, objc_refs, res_refs, NULL, NULL, 0, 0,
                          record_member, &rec };
        vd_run_result res;
        int rc = vd_run(inputs, 1, NULL, &o, &res);
        check("also: nonzero return stops the walk and vd_run returns 4", rc == 4 && rec.n == 2, "did not stop");
        also_free(&rec);
    }

    /* ---- Case 3: broken zip beside the app: only_electron is STILL VD_EL_YES ---- */
    {
        char bzip[768];
        snprintf(bzip, sizeof bzip, "%s/Contents/Resources/broken.zip", app);
        write_bytes(bzip, "PK\003\004bad", 7);
        vd_run_opts o = { "drydock-electron", floor_path, exports_path, objc_refs, res_refs, NULL, NULL, 0, 1, NULL, NULL };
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
        snprintf(src, sizeof src, "%s/bld/bad.c", tmpdir);
        write_text(src, "int bad(void) { return 0; }\n");
        snprintf(badimg, sizeof badimg, "%s/Contents/Resources/bad.node", app);
        snprintf(cmd, sizeof cmd, "-O1 -bundle -o '%s' '%s'", badimg, src);
        run_cc(cmd);
        corrupt_nsects(badimg);

        vd_run_opts o = { "drydock-electron", floor_path, exports_path, objc_refs, res_refs, NULL, NULL, 1, 1, NULL, NULL };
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

    char rm[768];
    snprintf(rm, sizeof rm, "rm -rf '%s'", tmpdir);
    if (system(rm) != 0) fails++;
    printf("verdict_run_test: %d failure(s)\n", fails);
    if (fails) return 1;
    printf("PASS verdict_run_test\n");
    return 0;
}
