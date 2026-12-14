/*
 * drydock-xcode -- reads Xcode projects.
 *
 *   drydock-xcode plist-dump FILE
 *     prints the OpenStep ASCII plist FILE (a project.pbxproj, say) one line per leaf, PATH<TAB>TYPE<TAB>VALUE,
 *     keys sorted by their bytes (see src/xcode/plist_dump.h). An XML or binary plist is refused, naming it.
 *
 *   drydock-xcode inputs --project ABS.xcodeproj --target NAME [--target NAME...] --output FILE.json
 *     writes the targets' Sources, Headers and Resources phases as shipyard's mavericks-xcode-inputs does, byte for
 *     byte (see src/xcode/write_inputs.h), through FILE.json.tmp, so FILE.json is whole or as it was.
 *
 *   drydock-xcode export [-r] -t NAME [-t NAME...] [sexport] PROJECT.xcodeproj
 *     prints the targets' Sources, Headers and Resources phases as mulle-xcode-to-cmake -r -t NAME... sexport
 *     prints them, byte for byte (see src/xcode/write_export.h); -r and sexport are taken and ignored, so shipyard's
 *     invocation of mulle works unchanged. It refuses whatever inputs refuses, and what no golden pins.
 *
 *   drydock-xcode settings [--configuration C] [--sdk S] [--arch A] [--xcode N] [--build-dir D] [--sdk-path P]
 *                          [--developer-dir D] [--all-refusals] --target T PROJECT.xcodeproj
 *     prints target T's build settings, NAME = value, sorted, as Xcode's -showBuildSettings (see src/xcode/settings.h);
 *     with --all-refusals, a refused target lists every refusal, one per root, not only the first (see
 *     src/xcode/refusals.h).
 *
 *   drydock-xcode flags [settings' options] --target T --language c|objective-c|c++|objective-c++ PROJECT.xcodeproj
 *     prints the clang arguments T's settings give a compile in that language, one per line, in the order of Xcode
 *     27.2's compile line (see src/xcode/flags.h); --arch is x86_64 by default. With --all-refusals, every refusal of
 *     the settings, the header maps and the arguments, as settings lists them.
 *
 *   --origins, for testing, makes settings print NAME<TAB>ORIGIN<TAB>VALUE and flags ARG<TAB>SETTING, as describe
 *   pairs them.
 *
 *   drydock-xcode describe [settings' options] --target T [--target T...] PROJECT.xcodeproj
 *     prints each target's kind, its settings with their origins, the names it leaves unresolved, the clang
 *     arguments of each language its sources use with the settings they came from, and its sources, headers and
 *     resources, as one JSON document (see src/xcode/describe.h); --arch is x86_64 by default. With --all-refusals,
 *     every refusal of every target, as flags lists them, one naming each language it blocks.
 *
 *   drydock-xcode hmap [settings' options] --build-dir D --target T PROJECT.xcodeproj
 *     writes the header maps Xcode 27.2 writes for T, at its paths under D (see src/xcode/hmap.h); prints nothing;
 *     --arch is x86_64 by default, as for flags, whose arguments name these maps. With --all-refusals, every refusal
 *     of the settings and the header maps, as settings lists them.
 *
 *   drydock-xcode hmap-dump FILE
 *     prints the header map FILE as key<TAB>prefix<TAB>suffix lines, sorted bytewise.
 *
 *   drydock-xcode classify NAME...
 *     for testing: prints NAME<TAB>translated, no-effect or unknown, how flags classifies each setting.
 *
 *   drydock-xcode xcconfig-dump FILE --root DIR
 *     for testing: prints the .xcconfig FILE's assignments, includes spliced in, one per line,
 *     FILE:LINE<TAB>NAME<TAB>CONDITIONS<TAB>VALUE (see src/xcode/xcconfig.h); an include outside DIR is refused.
 *
 * Exit status: 0 printed or written; 1 refused or failed, the reason on stderr, nothing written; 2 usage.
 */
#include <errno.h>
#include <limits.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "asciiplist.h"
#include "describe.h"
#include "flags.h"
#include "hmap.h"
#include "pbxproj.h"
#include "plist_dump.h"
#include "refusals.h"
#include "settings.h"
#include "write_export.h"
#include "write_inputs.h"
#include "xcconfig.h"

#define PLIST_MAX ((size_t)1 << 28)

#define INPUTS_USAGE "drydock-xcode inputs --project ABS.xcodeproj --target NAME [--target NAME...] --output FILE.json"
#define EXPORT_USAGE "drydock-xcode export [-r] -t NAME [-t NAME...] [sexport] PROJECT.xcodeproj"
#define SETTINGS_USAGE "drydock-xcode settings [--configuration C] [--sdk S] [--arch A] [--xcode N] [--build-dir D]" \
    " [--sdk-path P] [--developer-dir D] [--all-refusals] --target T PROJECT.xcodeproj"
#define FLAGS_USAGE "drydock-xcode flags [--configuration C] [--sdk S] [--arch A] [--xcode N] [--build-dir D]" \
    " [--sdk-path P] [--developer-dir D] [--all-refusals] --target T --language c|objective-c|c++|objective-c++" \
    " PROJECT.xcodeproj"
#define DESCRIBE_USAGE "drydock-xcode describe [--configuration C] [--sdk S] [--arch A] [--xcode N] [--build-dir D]" \
    " [--sdk-path P] [--developer-dir D] [--all-refusals] --target T [--target T...] PROJECT.xcodeproj"
#define HMAP_USAGE "drydock-xcode hmap [--configuration C] [--sdk S] [--arch A] [--xcode N] --build-dir D" \
    " [--sdk-path P] [--developer-dir D] [--all-refusals] --target T PROJECT.xcodeproj"
#define HMAP_DUMP_USAGE "drydock-xcode hmap-dump FILE"
#define CLASSIFY_USAGE "drydock-xcode classify NAME..."
#define XCCONFIG_USAGE "drydock-xcode xcconfig-dump FILE --root DIR"

static int usage(void) {
    fprintf(stderr, "usage: drydock-xcode plist-dump FILE\n       " INPUTS_USAGE "\n       " EXPORT_USAGE "\n       " SETTINGS_USAGE
            "\n       " FLAGS_USAGE "\n       " DESCRIBE_USAGE "\n       " HMAP_USAGE "\n       " HMAP_DUMP_USAGE "\n       " CLASSIFY_USAGE "\n       " XCCONFIG_USAGE "\n");
    return 2;
}

static int inputs_usage(void) {
    fprintf(stderr, "usage: " INPUTS_USAGE "\n");
    return 2;
}

/* The whole file; NULL with a reason printed. */
static uint8_t *read_file(const char *path, size_t *outn) {
    FILE *f;
    uint8_t *buf = NULL, *more;
    size_t n = 0, cap = 1 << 16;
    if (!(f = fopen(path, "rb"))) {
        fprintf(stderr, "drydock-xcode: %s: cannot read: %s\n", path, strerror(errno));
        return NULL;
    }
    for (;;) {
        if (!(more = realloc(buf, cap))) { fprintf(stderr, "drydock-xcode: out of memory\n"); goto fail; }
        buf = more;
        n += fread(buf + n, 1, cap - n, f);
        if (n < cap) break;
        if (cap >= PLIST_MAX) {
            fprintf(stderr, "drydock-xcode: %s: larger than %lu bytes\n", path, (unsigned long)PLIST_MAX);
            goto fail;
        }
        cap *= 2;
    }
    if (ferror(f)) { fprintf(stderr, "drydock-xcode: %s: cannot read: %s\n", path, strerror(errno)); goto fail; }
    fclose(f);
    *outn = n;
    return buf;
fail:
    free(buf);
    fclose(f);
    return NULL;
}

static int plist_dump_file(const char *path) {
    uint8_t *buf;
    size_t n;
    BpNode *root;
    char why[512];
    int rc;
    if (!(buf = read_file(path, &n))) return 1;
    rc = ap_read(buf, n, &root, why, sizeof why);
    free(buf);
    if (rc) { fprintf(stderr, "drydock-xcode: %s: %s\n", path, why); return 1; }
    rc = plist_dump(root, stdout);
    bp_free(root);
    if (rc == -2) { fprintf(stderr, "drydock-xcode: out of memory\n"); return 1; }
    if (rc) { fprintf(stderr, "drydock-xcode: cannot write the dump\n"); return 1; }
    return 0;
}

/* xcode-project-inputs.m's arguments: FLAG VALUE pairs, the last --project and --output winning. */
static int inputs(int argc, char **argv) {
    const char *project = NULL, *output = NULL, **names;
    size_t n = 0, i;
    XProject *p;
    char why[1024], *tmp;
    FILE *f;
    int rc, ok;
    if (!(names = malloc((size_t)argc * sizeof *names))) { fprintf(stderr, "drydock-xcode: out of memory\n"); return 1; }
    for (i = 2; i < (size_t)argc; i += 2) {
        if (i + 1 >= (size_t)argc) { free(names); return inputs_usage(); }
        if (!strcmp(argv[i], "--project")) project = argv[i + 1];
        else if (!strcmp(argv[i], "--target")) names[n++] = argv[i + 1];
        else if (!strcmp(argv[i], "--output")) output = argv[i + 1];
        else { free(names); return inputs_usage(); }
    }
    if (!project || !output || !n || project[0] != '/') { free(names); return inputs_usage(); }
    rc = xp_open(project, names, n, &p, why, sizeof why);
    free(names);
    if (rc) { fprintf(stderr, "drydock-xcode: %s\n", why); return 1; }
    {
        size_t *order = malloc(xp_count(p) * sizeof *order);
        if (!order) { xp_close(p); fprintf(stderr, "drydock-xcode: out of memory\n"); return 1; }
        rc = inputs_order(p, order, why, sizeof why);
        free(order);
        if (rc) { xp_close(p); fprintf(stderr, "drydock-xcode: %s\n", why); return 1; }
    }
    if (!(tmp = malloc(strlen(output) + 5))) { xp_close(p); fprintf(stderr, "drydock-xcode: out of memory\n"); return 1; }
    sprintf(tmp, "%s.tmp", output);
    if (!(f = fopen(tmp, "wb"))) {
        fprintf(stderr, "drydock-xcode: cannot write %s: %s\n", tmp, strerror(errno));
        xp_close(p);
        free(tmp);
        return 1;
    }
    rc = write_inputs(p, f, why, sizeof why);
    xp_close(p);
    ok = fclose(f) == 0 && rc == 0;
    if (ok && rename(tmp, output) != 0) {
        fprintf(stderr, "drydock-xcode: cannot write %s: %s\n", output, strerror(errno));
        ok = 0;
    } else if (!ok && (rc == -3 || rc == -4)) {
        fprintf(stderr, "drydock-xcode: %s\n", why);
    } else if (!ok) {
        fprintf(stderr, "drydock-xcode: cannot write %s%s\n", tmp, rc == -2 ? ": out of memory" : "");
    }
    if (!ok) unlink(tmp);
    free(tmp);
    return ok ? 0 : 1;
}

static int export_usage(void) {
    fprintf(stderr, "usage: " EXPORT_USAGE "\n");
    return 2;
}

/* mulle-xcode-to-cmake's -r -t NAME... sexport PROJECT; a relative PROJECT is taken from the current directory. */
static int export_(int argc, char **argv) {
    const char **names;
    char *project = NULL, why[1024], cwd[4096];
    size_t n = 0, *order;
    int i, rc;
    XProject *p;
    if (!(names = malloc((size_t)argc * sizeof *names))) { fprintf(stderr, "drydock-xcode: out of memory\n"); return 1; }
    for (i = 2; i < argc && argv[i][0] == '-'; i++) {
        if (!strcmp(argv[i], "-r")) continue;
        if (strcmp(argv[i], "-t") || i + 1 >= argc) { free(names); return export_usage(); }
        names[n++] = argv[++i];
    }
    if (i + 2 == argc && !strcmp(argv[i], "sexport")) i++;
    if (i + 1 != argc || !strcmp(argv[i], "sexport") || !n) { free(names); return export_usage(); }
    if (argv[i][0] == '/') project = argv[i];
    else if (!getcwd(cwd, sizeof cwd) || !(project = malloc(strlen(cwd) + strlen(argv[i]) + 2))) {
        free(names);
        fprintf(stderr, "drydock-xcode: cannot name the current directory\n");
        return 1;
    } else sprintf(project, "%s/%s", cwd, argv[i]);
    /* Refusal is the union: what inputs refuses (it reads the last of two same-named targets), then mulle's reading. */
    if (!(rc = xp_open(project, names, n, &p, why, sizeof why))) {
        xp_close(p);
        rc = xp_open_flags(project, names, n, XP_FIRST_TARGET, &p, why, sizeof why);
    }
    free(names);
    if (project != argv[i]) free(project);
    if (rc) { fprintf(stderr, "drydock-xcode: %s\n", why); return 1; }
    if (!(order = malloc(xp_count(p) * sizeof *order))) rc = 1, snprintf(why, sizeof why, "out of memory");
    else rc = inputs_order(p, order, why, sizeof why) || write_export(p, stdout, why, sizeof why);
    free(order);
    xp_close(p);
    if (rc) { fprintf(stderr, "drydock-xcode: %s\n", why); return 1; }
    return 0;
}

static int settings_usage(void) {
    fprintf(stderr, "usage: " SETTINGS_USAGE "\n");
    return 2;
}

static int flags_usage(void) {
    fprintf(stderr, "usage: " FLAGS_USAGE "\n");
    return 2;
}

/* The settings options, --target and the project, and --language where LANGUAGE is given: 0, or 2 on a usage error.
 * Where TARGETS is given, each --target goes in it, *NTARGETS of them, and *target is the first. */
static int settings_args(int argc, char **argv, XSettingsOpts *o, const char **target, const char **project,
                         const char **language, const char **targets, size_t *ntargets) {
    int a;
    memset(o, 0, sizeof *o);
    *target = *project = NULL;
    if (ntargets) *ntargets = 0;
    for (a = 2; a < argc; a++) {
        const char **slot = NULL;
        if (!strcmp(argv[a], "--configuration")) slot = &o->configuration;
        else if (!strcmp(argv[a], "--sdk")) slot = &o->sdk;
        else if (!strcmp(argv[a], "--arch")) slot = &o->arch;
        else if (!strcmp(argv[a], "--xcode")) slot = &o->xcode;
        else if (!strcmp(argv[a], "--build-dir")) slot = &o->build_dir;
        else if (!strcmp(argv[a], "--sdk-path")) slot = &o->sdk_path;
        else if (!strcmp(argv[a], "--developer-dir")) slot = &o->developer_dir;
        else if (!strcmp(argv[a], "--target")) slot = target;
        else if (language && !strcmp(argv[a], "--language")) slot = language;
        else if (argv[a][0] == '-' || *project) return 2;
        else { *project = argv[a]; continue; }
        if (a + 1 >= argc || (*slot && !(targets && slot == target)) || !argv[a + 1][0]) return 2;
        if (targets && slot == target) targets[(*ntargets)++] = argv[a + 1];
        if (!*slot) *slot = argv[a + 1];
        a++;
    }
    if (!*target || !*project) return 2;
    if ((o->build_dir && o->build_dir[0] != '/') || (o->sdk_path && o->sdk_path[0] != '/') ||
        (o->developer_dir && o->developer_dir[0] != '/'))
        return 2;
    return 0;
}

/* Takes FLAG out of argv, once: 1 if it was there. */
static int take_flag(int *argc, char **argv, const char *flag) {
    int a;
    for (a = 2; a < *argc; a++) {
        if (strcmp(argv[a], flag)) continue;
        memmove(&argv[a], &argv[a + 1], (size_t)(*argc - a) * sizeof *argv);
        (*argc)--;
        return 1;
    }
    return 0;
}

/* The census's refusals on stderr, then freed: 1, or 1 with "out of memory" where the census could not keep them. */
static int census_refused(XRefusals *census, int oom) {
    if (oom || xr_print(census, stderr))
        fprintf(stderr, "drydock-xcode: %s\n", oom ? "out of memory" : "cannot write the refusals");
    xr_free(census);
    return 1;
}

/* Target T's settings, NAME = value per line, or NAME<TAB>ORIGIN<TAB>VALUE with --origins; nothing printed on a
 * refusal, and with --all-refusals every refusal printed, one per root. */
static int settings(int argc, char **argv) {
    XSettingsOpts o;
    const char *target, *project;
    XProject *p;
    XSettings *s;
    XRefusals *census = NULL;
    char why[2048], *where = NULL;
    size_t i, total = 0;
    int origins = take_flag(&argc, argv, "--origins"), all = take_flag(&argc, argv, "--all-refusals"), rc;
    if (settings_args(argc, argv, &o, &target, &project, NULL, NULL, NULL)) return settings_usage();
    if (all && !(census = xr_new())) { fprintf(stderr, "drydock-xcode: out of memory\n"); return 1; }
    o.census = census;
    if (xp_open(project, &target, 1, &p, why, sizeof why)) {
        xr_free(census);
        fprintf(stderr, "drydock-xcode: %s\n", why);
        return 1;
    }
    rc = xs_resolve(p, 0, &o, &s, why, sizeof why);
    if (rc && census && s && !xr_count(census)) {   /* a refusal the census could not keep */
        xs_free(s);
        xp_close(p);
        return census_refused(census, 1);
    }
    if (rc && (!census || !s)) {
        xp_close(p);
        if (census && xr_count(census)) return census_refused(census, 0);
        xr_free(census);
        fprintf(stderr, "drydock-xcode: target %s: %s\n", target, why);
        return 1;
    }
    if (census) {
        if (!(where = malloc(strlen(target) + 8))) {
            xs_free(s);
            xp_close(p);
            return census_refused(census, 1);
        }
        sprintf(where, "target %s", target);
    }
    /* -showBuildSettings prints no setting whose value is empty; one line per setting cannot carry a line break. */
    for (i = 0; i < xs_count(s); i++) {
        if (!*xs_value(s, i)) continue;
        if (strpbrk(xs_value(s, i), "\n\r") && census) {
            snprintf(why, sizeof why, "%s (%s) has a value with a line break, which one setting per line cannot carry",
                     xs_name(s, i), xs_origin(s, i));
            if (!xr_add(census, where, NULL, xs_name(s, i), why)) continue;
            free(where);
            xs_free(s);
            xp_close(p);
            return census_refused(census, 1);
        }
        if (strpbrk(xs_value(s, i), "\n\r")) {
            fprintf(stderr, "drydock-xcode: target %s: %s (%s) has a value with a line break, which one setting per line "
                    "cannot carry\n", target, xs_name(s, i), xs_origin(s, i));
            xs_free(s);
            xp_close(p);
            return 1;
        }
        total += strlen(xs_name(s, i)) + strlen(xs_value(s, i)) + 4 + (origins ? strlen(xs_origin(s, i)) : 0);
    }
    if (total > xp_output_cap() && !(census && xr_count(census))) {
        fprintf(stderr, "drydock-xcode: target %s: its settings would make more than %lu bytes of output\n", target,
                (unsigned long)xp_output_cap());
        xs_free(s);
        xp_close(p);
        free(where);
        xr_free(census);
        return 1;
    }
    free(where);
    if (census && xr_count(census)) {
        xs_free(s);
        xp_close(p);
        return census_refused(census, 0);
    }
    xr_free(census);
    for (i = 0; i < xs_count(s); i++)
        if (!*xs_value(s, i)) continue;
        else if (origins) printf("%s\t%s\t%s\n", xs_name(s, i), xs_origin(s, i), xs_value(s, i));
        else printf("%s = %s\n", xs_name(s, i), xs_value(s, i));
    xs_free(s);
    xp_close(p);
    if (fflush(stdout) || ferror(stdout)) { fprintf(stderr, "drydock-xcode: cannot write the settings\n"); return 1; }
    return 0;
}

/* TARGET's settings with a census: 0 with *s, or 1 having printed every refusal (as settings does) and freed it. */
static int census_resolve(const XProject *p, const char *target, XSettingsOpts *o, XRefusals *census, XSettings **s) {
    char why[2048];
    o->census = census;
    if (!xs_resolve(p, 0, o, s, why, sizeof why) || (*s && xr_count(census))) return 0;
    if (*s) {   /* a refusal the census could not keep */
        xs_free(*s);
        *s = NULL;
        return census_refused(census, 1);
    }
    if (xr_count(census)) return census_refused(census, 0);
    xr_free(census);
    fprintf(stderr, "drydock-xcode: target %s: %s\n", target, why);
    return 1;
}

/* Target T's clang arguments for one language, one per line; nothing printed on a refusal, and with --all-refusals
 * every refusal printed, one per root: the settings', the header maps', the arguments'. */
static int flags(int argc, char **argv) {
    XSettingsOpts o;
    const char *target, *project, *language = NULL;
    XProject *p;
    XSettings *s;
    XRefusals *census = NULL, *maps = NULL;
    XArg *a;
    char why[2048];
    size_t i, n, total = 0;
    int rc, met = 0, origins = take_flag(&argc, argv, "--origins"), all = take_flag(&argc, argv, "--all-refusals");
    if (settings_args(argc, argv, &o, &target, &project, &language, NULL, NULL) || !language ||
        (strcmp(language, "c") && strcmp(language, "objective-c") && strcmp(language, "c++") &&
         strcmp(language, "objective-c++")))
        return flags_usage();
    if (!o.arch) o.arch = "x86_64";
    if (all && !(census = xr_new())) { fprintf(stderr, "drydock-xcode: out of memory\n"); return 1; }
    if (xp_open(project, &target, 1, &p, why, sizeof why)) {
        xr_free(census);
        fprintf(stderr, "drydock-xcode: %s\n", why);
        return 1;
    }
    if (census) {
        if (census_resolve(p, target, &o, census, &s)) { xp_close(p); return 1; }
        /* The header maps' refusals, as the plain run words them, then the arguments' past them. A refusal met that
         * the census could not keep is memory run out: refused all the same. */
        rc = !(maps = xr_new());
        if (!rc) {
            met = xh_check_census(p, 0, s, maps);
            rc = xr_add_all(census, maps, language, "flags needs the header maps hmap cannot write: ");
            xr_free(maps);
        }
        if (!rc) {
            met |= xf_flags_census(s, language, census, &a, &n);
            if (met || xr_count(census)) xf_free(a, n), a = NULL, n = 0;
        }
        xs_free(s);
        xp_close(p);
        if (rc || met || xr_count(census)) return census_refused(census, rc || !xr_count(census));
        xr_free(census);
    } else {
        if (xs_resolve(p, 0, &o, &s, why, sizeof why)) {
            xp_close(p);
            fprintf(stderr, "drydock-xcode: target %s: %s\n", target, why);
            return 1;
        }
        /* The arguments pass the header maps; where hmap would not write them, a compile would go on without them. */
        if (xh_check(p, 0, s, why, sizeof why)) {
            xs_free(s);
            xp_close(p);
            fprintf(stderr, "drydock-xcode: target %s, %s: flags needs the header maps hmap cannot write: %s\n", target,
                    language, why);
            return 1;
        }
        rc = xf_flags(s, language, &a, &n, why, sizeof why);
        xs_free(s);
        xp_close(p);
        if (rc) { fprintf(stderr, "drydock-xcode: target %s, %s: %s\n", target, language, why); return 1; }
    }
    for (i = 0; i < n; i++) total += strlen(a[i].arg) + 1 + (origins ? strlen(a[i].setting) + 1 : 0);
    if (total > xp_output_cap()) {
        fprintf(stderr, "drydock-xcode: target %s, %s: its arguments would make more than %lu bytes of output\n",
                target, language, (unsigned long)xp_output_cap());
        xf_free(a, n);
        return 1;
    }
    for (i = 0; i < n; i++) {
        if (origins) printf("%s\t%s\n", a[i].arg, a[i].setting);
        else printf("%s\n", a[i].arg);
    }
    xf_free(a, n);
    if (fflush(stdout) || ferror(stdout)) { fprintf(stderr, "drydock-xcode: cannot write the arguments\n"); return 1; }
    return 0;
}

/* The targets' description, one JSON document; nothing printed on a refusal, and with --all-refusals every refusal
 * printed, one per root, of every target. */
static int describe(int argc, char **argv) {
    XSettingsOpts o;
    const char *target, *project, **targets;
    size_t nt, n;
    XProject *p;
    XRefusals *census = NULL;
    char why[2048], *doc;
    int rc, all = take_flag(&argc, argv, "--all-refusals");
    if (!(targets = malloc((size_t)argc * sizeof *targets))) { fprintf(stderr, "drydock-xcode: out of memory\n"); return 1; }
    if (settings_args(argc, argv, &o, &target, &project, NULL, targets, &nt)) {
        free(targets);
        fprintf(stderr, "usage: " DESCRIBE_USAGE "\n");
        return 2;
    }
    if (!o.arch) o.arch = "x86_64";
    if (all && !(census = xr_new())) { free(targets); fprintf(stderr, "drydock-xcode: out of memory\n"); return 1; }
    rc = xp_open(project, targets, nt, &p, why, sizeof why);
    free(targets);
    if (rc) { xr_free(census); fprintf(stderr, "drydock-xcode: %s\n", why); return 1; }
    o.census = census;
    rc = xd_describe(p, &o, &doc, &n, why, sizeof why);
    xp_close(p);
    if (rc && census && xr_count(census)) {
        if (xr_print(census, stderr)) fprintf(stderr, "drydock-xcode: cannot write the refusals\n");
        if (why[0]) fprintf(stderr, "drydock-xcode: %s\n", why);
        xr_free(census);
        return 1;
    }
    xr_free(census);
    if (rc) { fprintf(stderr, "drydock-xcode: %s\n", why[0] ? why : "out of memory"); return 1; }
    fwrite(doc, 1, n, stdout);
    free(doc);
    if (fflush(stdout) || ferror(stdout)) { fprintf(stderr, "drydock-xcode: cannot write the description\n"); return 1; }
    return 0;
}

/* Target T's header maps, written under --build-dir; nothing printed, and with --all-refusals every refusal printed,
 * one per root: the settings', the header maps'. */
static int hmap(int argc, char **argv) {
    XSettingsOpts o;
    const char *target, *project;
    XProject *p;
    XSettings *s;
    XRefusals *census = NULL;
    char why[2048];
    int rc, all = take_flag(&argc, argv, "--all-refusals");
    if (settings_args(argc, argv, &o, &target, &project, NULL, NULL, NULL) || !o.build_dir) {
        fprintf(stderr, "usage: " HMAP_USAGE "\n");
        return 2;
    }
    if (!o.arch) o.arch = "x86_64";
    if (all && !(census = xr_new())) { fprintf(stderr, "drydock-xcode: out of memory\n"); return 1; }
    if (xp_open(project, &target, 1, &p, why, sizeof why)) {
        xr_free(census);
        fprintf(stderr, "drydock-xcode: %s\n", why);
        return 1;
    }
    if (census) {
        if (census_resolve(p, target, &o, census, &s)) { xp_close(p); return 1; }
        if (xh_check_census(p, 0, s, census) || xr_count(census)) {
            xs_free(s);
            xp_close(p);
            return census_refused(census, !xr_count(census));
        }
        xr_free(census);
    } else if (xs_resolve(p, 0, &o, &s, why, sizeof why)) {
        xp_close(p);
        fprintf(stderr, "drydock-xcode: target %s: %s\n", target, why);
        return 1;
    }
    rc = xh_write(p, 0, s, why, sizeof why);
    xs_free(s);
    xp_close(p);
    if (rc) { fprintf(stderr, "drydock-xcode: target %s: %s\n", target, why); return 1; }
    return 0;
}

static int hmap_dump(int argc, char **argv) {
    char why[2048];
    if (argc != 3 || (argv[2][0] == '-' && argv[2][1])) {
        fprintf(stderr, "usage: " HMAP_DUMP_USAGE "\n");
        return 2;
    }
    if (xh_dump(argv[2], stdout, why, sizeof why)) { fprintf(stderr, "drydock-xcode: %s\n", why); return 1; }
    if (fflush(stdout) || ferror(stdout)) { fprintf(stderr, "drydock-xcode: cannot write the dump\n"); return 1; }
    return 0;
}

/* The test-only classifier: NAME<TAB>class per name. */
static int classify(int argc, char **argv) {
    static const char *const names[] = {"unknown", "translated", "no-effect"};
    int a;
    if (argc < 3) { fprintf(stderr, "usage: " CLASSIFY_USAGE "\n"); return 2; }
    for (a = 2; a < argc; a++) printf("%s\t%s\n", argv[a], names[xf_classify(argv[a])]);
    if (fflush(stdout) || ferror(stdout)) { fprintf(stderr, "drydock-xcode: cannot write the classes\n"); return 1; }
    return 0;
}

/* The test-only reader: FILE:LINE<TAB>NAME<TAB>CONDITIONS<TAB>VALUE per assignment, nothing printed on a refusal. */
static int xcconfig_dump(int argc, char **argv) {
    char why[1024], root[PATH_MAX];
    XcAssign *a;
    size_t n, i;
    if (argc != 5 || strcmp(argv[3], "--root") || argv[2][0] == '-') {
        fprintf(stderr, "usage: " XCCONFIG_USAGE "\n");
        return 2;
    }
    if (!realpath(argv[4], root)) {
        fprintf(stderr, "drydock-xcode: %s: cannot read: %s\n", argv[4], strerror(errno));
        return 1;
    }
    if (xc_read(argv[2], root, &a, &n, why, sizeof why)) { fprintf(stderr, "drydock-xcode: %s\n", why); return 1; }
    for (i = 0; i < n; i++)
        printf("%s:%u\t%s\t%s\t%s\n", a[i].file, a[i].line, a[i].name, a[i].cond, a[i].value);
    xc_free(a, n);
    if (fflush(stdout) || ferror(stdout)) { fprintf(stderr, "drydock-xcode: cannot write the dump\n"); return 1; }
    return 0;
}

int main(int argc, char **argv) {
    if (argc >= 2 && !strcmp(argv[1], "inputs")) return inputs(argc, argv);
    if (argc >= 2 && !strcmp(argv[1], "export")) return export_(argc, argv);
    if (argc >= 2 && !strcmp(argv[1], "settings")) return settings(argc, argv);
    if (argc >= 2 && !strcmp(argv[1], "flags")) return flags(argc, argv);
    if (argc >= 2 && !strcmp(argv[1], "describe")) return describe(argc, argv);
    if (argc >= 2 && !strcmp(argv[1], "hmap")) return hmap(argc, argv);
    if (argc >= 2 && !strcmp(argv[1], "hmap-dump")) return hmap_dump(argc, argv);
    if (argc >= 2 && !strcmp(argv[1], "classify")) return classify(argc, argv);
    if (argc >= 2 && !strcmp(argv[1], "xcconfig-dump")) return xcconfig_dump(argc, argv);
    if (argc != 3 || strcmp(argv[1], "plist-dump") || (argv[2][0] == '-' && argv[2][1])) return usage();
    return plist_dump_file(argv[2]);
}
