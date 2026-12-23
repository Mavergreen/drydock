/*
 * drydock-macho-rewrite — one mutating form, driven by a script, beside five read-only
 * queries.
 *
 * The grammar this build implements, verbatim:
 *
 *   drydock-macho-rewrite FILE OUT            statements on stdin; the ONLY way to change
 *                                   anything
 *   drydock-macho-rewrite info FILE
 *   drydock-macho-rewrite verify FILE
 *   drydock-macho-rewrite imports FILE
 *   drydock-macho-rewrite exports FILE
 *   drydock-macho-rewrite loads [--root DIR] [--floor FLOOR] FILE
 *   drydock-macho-rewrite weak-defs [--root DIR] [--floor FLOOR] FILE [LIB...]
 *   drydock-macho-rewrite cxx-runtimes [--root DIR] [--floor FLOOR] FILE|DIR
 *   drydock-macho-rewrite symbols [--root DIR] [--floor FLOOR] [--exports TABLE] FILE
 *
 * `drydock-macho-rewrite --capabilities` is the machine-readable truth about what this
 * build accepts, so a wrapper and this binary never have to move in lockstep
 * (docs/PROPOSAL.md "Migration"). See print_capabilities() below for the exact
 * format.
 *
 * DELEGATION, not reimplementation, is still the rule for what remains.
 * `verify` and `info` call straight into mg_plausible and
 * mi_open/mi_each_lc; `exports` into mexp_report (src/exports.h); `imports` calls straight into mimp_report
 * (src/imports.h), which itself is a thin, read-only front onto
 * mo_bind_observe -- the same bind-opcode decode the renumberer uses; the
 * script forms reach ms_parse
 * (src/script.h) and me_run (src/edit.h), which reach the in-memory cores of
 * every rewrite this repo implements -- so the ordinal-renumbering logic that
 * has twice shipped loader-crashing bugs (docs/PROPOSAL.md "verify") is
 * exercised exactly once, however it is reached.
 *
 * NOTHING HERE WRITES ITS INPUT: a mutating form names OUT as the positional
 * right after FILE. bad_out holds the refusals each one makes about OUT before
 * it reads anything.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <errno.h>
#include <limits.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/stat.h>
#include <mach-o/loader.h>
#include <mach-o/nlist.h>

/* rewrite.h is here for MR_REFUSED/MR_FAIL alone -- the two typedefs below
 * pin them equal to this file's own exit codes, and me_run hands them back. */
#include "image.h"
#include "ordinals.h"
#include "imports.h"
#include "exports.h"
#include "grow.h"
#include "lc_kinds.h"
#include "atomic_write.h"
#include "rewrite.h"
#include "mach_compat.h"
#include "script.h"
#include "edit.h"
#include "swift_retag.h"
#include "objc_meth.h"
#include "fat.h"
#include "arch_names.h"
#include "linkedit_order.h"
#include "uuid.h"
#include "loads.h"
#include "weakdef.h"

/* Exit codes: 0 ok; EX_REFUSED (1) when drydock-macho-rewrite examined FILE
 * and declined on purpose; EX_FAIL (2) when something went wrong running it.
 * The highest code means "could not do its job", as with diff, grep and cmp,
 * so a caller can tell "this file just isn't one it will touch" from "retry,
 * or investigate" without scraping stderr. A caller checking only nonzero
 * needs nothing more.
 *
 * EX_REFUSED is used ONLY at a point where drydock-macho-rewrite itself examined the input
 * and made that call; it is never used for a genuine operational failure (a
 * syscall that failed, a bad number of command-line arguments), save the one
 * allocation fold described below -- EX_FAIL is that catch-all, named the
 * same way as EX_REFUSED so a future change to either touches one place.
 * That includes me_run (src/edit.h), which cmd_script hands back: it draws the
 * SAME line itself, in the shared rewrite vocabulary (rewrite.h's
 * MR_REFUSED/MR_FAIL block states the rule), returning MR_REFUSED
 * (== EX_REFUSED, enforced below) for a considered refusal -- "not a 64-bit
 * Mach-O" in any of its forms, no room to grow, a rewrite's own cross-check
 * failing, and more -- and MR_FAIL (== EX_FAIL, enforced below) for
 * open/fstat/read/write/malloc itself failing. Forwarding either verbatim is
 * exact, not an approximation, with one deliberate exception src/rewrite.c's
 * own comment carries: an allocation failure INSIDE mg_grow_header
 * or mg_plausible (src/grow.c) is folded into MR_REFUSED, same as every
 * other reason either one refuses, not split out to MR_FAIL. So a failed
 * allocation that is checked at all is
 * EX_FAIL when it is mi_open's or mi_open_slack's, mfat_parse's,
 * wa_write_new's temp-name buffer, or one src/rewrite.c's
 * own drivers make (rewrite.h's MR_FAIL comment names them); EX_REFUSED
 * when it is inside mg_grow_header or mg_plausible, by design (see
 * rewrite.c's comment on the fold for why); and no exit code at all when it
 * is wa_write_new's copy of an extended attribute, which only warns. A
 * caller that only checks "== 0" or "!= 0" still needs no changes;
 * --capabilities documents all three codes (see print_capabilities below)
 * and tests/README.md repeats it for humans. */
#define EX_REFUSED 1
#define EX_FAIL    2

/* MR_REFUSED (rewrite.h) is forwarded verbatim by cmd_script as this binary's
 * own exit code, so it has to equal EX_REFUSED or --capabilities' documented
 * refused=1 would be a lie for every refusal a script run makes. A mismatch
 * here is a build failure, not a hope. */
typedef char mr_refused_is_ex_refused[(MR_REFUSED == EX_REFUSED) ? 1 : -1];

/* Same coupling, same reason, for the other half of that vocabulary: every
 * operational failure a script run reports is MR_FAIL (rewrite.h), forwarded
 * verbatim by the same call site, so it has to equal EX_FAIL or
 * --capabilities' documented failed=2 would be a lie for exactly those
 * failures. */
typedef char mr_fail_is_ex_fail[(MR_FAIL == EX_FAIL) ? 1 : -1];

/* THE TWO THINGS OUT MUST NOT BE, once, for the one form that reads FILE and
 * writes OUT. Both are mistakes about what the tool does rather than about
 * this file's content, so both are refused UP FRONT -- before any read, and
 * before whatever else that form validates -- which is the difference between
 * "refused, nothing happened" and a refusal that arrives after the work.
 *
 * OUT MUST NOT BE FILE. wa_write_new refuses that again at the write (a path
 * can change in between), but that answer arrives in atomic_write.c's words,
 * after the rewrite; this one arrives in the verb's own, immediately.
 *
 * OUT MUST NOT BEGIN WITH '-'. Nothing here treats a positional as a flag, so
 * a caller reaching for a flag-first habit would otherwise CREATE a file
 * named after the flag and
 * exit 0, having done something the caller plainly did not ask for. Silently
 * obeying that is the shape of failure this whole toolkit is written to
 * refuse. A caller who really does mean a file whose name starts with a dash
 * can spell it `./-name`, which the message says. FILE gets no such check: it
 * is only read, and mi_open's own failure names it.
 *
 * `verb` is always "edit", the prefix src/edit.c's report carries, so a
 * refusal before the script is read reads like the ones after it.
 * tests/cli_test.sh greps for "never writes its input" and for "which
 * begins with '-'".
 *
 * Returns 1 when it printed a refusal (the caller returns EX_FAIL), else 0. */
static int bad_out(const char *verb, const char *path, const char *out) {
    if (out[0] == '-') {
        fprintf(stderr, "drydock-macho-rewrite %s: OUT is '%s', which begins with '-'; OUT is the "
                        "positional right after FILE, not a flag. Write './%s' if a "
                        "file of that name is really meant.\n", verb, out, out);
        return 1;
    }
    if (wa_is_input(path, out)) {
        fprintf(stderr, "drydock-macho-rewrite %s: %s is %s; drydock-macho-rewrite never writes its input\n", verb, out, path);
        return 1;
    }
    return 0;
}

/* ---- capabilities -------------------------------------------------------
 *
 * Stable, line-oriented, greppable -- shell is the wrapper's own language, so
 * this is not JSON. Contract:
 *
 *   line 1: "format <N>"       -- bump N only if a later build changes this
 *                                  TEXT's shape in a way old parsing breaks.
 *   line 2: "exitcodes ok=0 refused=<N> failed=<M>" -- what this binary's own
 *       exit codes mean: ok=0 always; refused=EX_REFUSED is used wherever
 *       drydock-macho-rewrite (or a shared rewrite driver it calls into) examined FILE and
 *       declined on purpose -- bad magic, implausible, an unsupported KIND/
 *       version, a grow mg_grow_header itself refused, new load commands
 *       that don't fit and can't be grown, an unmatched statement in a
 *       script without `allow-unmatched`, and more (rewrite.h's comment on
 *       mr_apply_image names the sites; its MR_REFUSED/MR_FAIL block has the
 *       one exception -- an allocation failure inside mg_grow_header or
 *       mg_plausible themselves stays refused=EX_REFUSED, not failed, same as
 *       every other reason either one refuses, on verify as well as a script run);
 *       failed=EX_FAIL is everything else (syscall/malloc failure, usage
 *       error, an unparseable script -- EX_REFUSED's own comment above has the
 *       exact allocation breakdown). A script run returns me_run's own
 *       code verbatim, and
 *       me_run uses this SAME EX_REFUSED/EX_FAIL split (as MR_REFUSED/MR_FAIL,
 *       rewrite.h, enforced equal to these two by the typedefs above) -- so
 *       its exit codes ARE covered by this line.
 *   line 3: "output positional=2 never-writes-input" -- the shape every
 *       mutating form's positionals take: FILE, then OUT as the positional
 *       right after it, and OUT=FILE (by path, symlink or hard link) is
 *       always refused. `positional=2` is OUT's position counting from 1;
 *       this line exists so a wrapper checks for it instead of assuming the
 *       shape. It holds for the bare `drydock-macho-rewrite FILE OUT` form too: FILE is
 *       argv[1] there rather than argv[2], but OUT is still the positional
 *       right after it, and still never FILE.
 *   line 4: "mutate bare script=stdin" -- the ONE mutating form, and the only
 *       line that names it. `bare` is the grammar: no verb word, FILE and OUT
 *       as the first two positionals (the `output` line above gives their
 *       shape). `script=stdin` is where the statements come from. Without this
 *       line a machine-readable caller could read every `statement` row and
 *       still have no advertised way to send one.
 *   line 5+: "verb <name> [key=value ...]"
 *       one line per verb this build actually implements. A verb's absence
 *       means "not implemented" -- never advertise one that errors out. Only
 *       the read-only queries are listed (verify, info, imports, exports,
 *       loads, weak-defs). `flags=` is the one attribute in use.
 *   line N+: "statement <kind> <op> <nargs>"
 *       one line per row of src/script.c's MS_TABLE -- the statement
 *       vocabulary ms_parse accepts, and so the whole mutating surface.
 *       Generated by looping over ms_table_row, the same table ms_parse
 *       matches statements against. `nargs` is the operand
 *       count after `<kind> <op>` ("1+" for a list of one or more), e.g. "statement dylib replace 2" means `dylib
 *       replace OLD NEW`. One row's second field is a PROFILE rather than an
 *       op -- "statement target 10.9 0" is the `target 10.9` line, and a
 *       wrapper reads which profiles this build knows the same way it reads
 *       which ops each kind takes. Directives (arch, allow-unmatched)
 *       are deliberately not listed here -- that is a later decision. */
static int print_capabilities(void) {
    printf("format 1\n");
    printf("exitcodes ok=0 refused=%d failed=%d\n", EX_REFUSED, EX_FAIL);
    /* Every mutating form reads FILE and writes OUT, the positional right
     * after it, and refuses an OUT that is FILE: drydock-macho-rewrite never writes its
     * input. A wrapper checks for this line rather than assume the shape. */
    printf("output positional=2 never-writes-input\n");
    /* The only mutating form, and NO flags= at all: it accepts none. `output`
     * and `dry-run` were advertised while OUT was a flag and a run could skip
     * its write, and `verbose` while a run could be asked to say nothing; all
     * three are gone, and advertising any of them would tell a wrapper it may
     * pass something this build refuses. */
    printf("mutate bare script=stdin\n");
    printf("verb verify\n");
    printf("verb info flags=--thin\n");
    printf("verb imports\n");
    printf("verb exports\n");
    printf("verb loads flags=--root,--floor\n");
    printf("verb weak-defs flags=--root,--floor\n");
    printf("verb cxx-runtimes flags=--root,--floor\n");
    printf("verb symbols flags=--root,--floor,--exports\n");
    {
        /* NOT a hand-maintained copy of ordinals.c's MO_KINDS. MO_KIND_CANDIDATES
         * (ordinals.h) is every LC_* mach-o/loader.h defines for a
         * library/dylib/framework load command, not just the ones MO_KINDS
         * recognizes today; offering each to mo_kind_name and printing only
         * the ones that come back non-NULL means MO_KINDS growing a fifth
         * entry surfaces here with NO edit to this file. See
         * MO_KIND_CANDIDATES' own comment for what still needs a test to
         * catch: mo_kind_name and mo_is_ordinal_lc disagreeing about one of
         * these values (tests/relations_test.c's
         * test_capabilities_kinds_track_mo_is_ordinal_lc). */
        static const uint32_t candidates[] = { MO_KIND_CANDIDATES };
        size_t i;
        printf("dylib-kinds");
        for (i = 0; i < sizeof candidates / sizeof candidates[0]; i++) {
            const char *name = mo_kind_name(candidates[i]);
            if (name) printf(" %s", name);
        }
        printf("\n");
    }
    {
        int i;
        const char *kind, *op, *flag;
        int nargs;
        unsigned modes, disturbs;
        for (i = 0; ms_table_row(i, &kind, &op, &nargs, &flag, &modes, &disturbs); i++)
            if (nargs == MS_ONE_OR_MORE) printf("statement %s %s 1+\n", kind, op);
            else printf("statement %s %s %d\n", kind, op, nargs);
    }
    return 0;
}

static void usage(const char *prog) {
    fprintf(stderr,
        "usage: %s --capabilities\n"
        "       %s FILE OUT                                 apply the statements on stdin to FILE,\n"
        "                                                    writing OUT -- the only way to change\n"
        "                                                    anything. FILE is only read; OUT must\n"
        "                                                    not be FILE. A script in a file is\n"
        "                                                    '%s FILE OUT < script'.\n"
        "                                                    --capabilities lists every statement\n"
        "                                                    this build accepts\n"
        "       %s info [--thin] FILE\n"
        "       %s verify FILE\n"
        "       %s imports FILE                             TSV: arch, ordinal, kind,\n"
        "                                                    install_name, symbol, weak,\n"
        "                                                    stream -- one row per bind\n"
        "       %s exports FILE                             TSV: arch, symbol, kind, weak,\n"
        "                                                    source -- one row per export\n"
        "       %s loads [--root DIR] [--floor FLOOR] FILE  TSV: depth, loader, kind,\n"
        "                                                    install_name, path, status, via --\n"
        "                                                    the dylibs 10.9's dyld would load\n"
        "       %s weak-defs [--root DIR] [--floor FLOOR] FILE [LIB...]\n"
        "                                                    TSV: arch, symbol, library,\n"
        "                                                    announced -- FILE's strong\n"
        "                                                    definitions its libraries define\n"
        "                                                    weakly, then, if any is not announced,\n"
        "                                                    weak-def announce-colliding LIB...\n"
        "       %s cxx-runtimes [--root DIR] [--floor FLOOR] FILE|DIR\n"
        "                                                    TSV: entry, root_kind, role,\n"
        "                                                    install_name, path, machinery,\n"
        "                                                    loaded_by -- exit 1 when a process\n"
        "                                                    reaches two C++ ABI runtimes\n"
        "       %s symbols [--root DIR] [--floor FLOOR] [--exports TABLE] FILE\n"
        "                                                    TSV: arch, install_name, symbol,\n"
        "                                                    weak, status -- each import against\n"
        "                                                    10.9's exports\n",
        prog, prog, prog, prog, prog, prog, prog, prog, prog, prog, prog);
}

/* ---- verify: a thin shell over mg_plausible -----------------------------
 *
 * The verb adds no logic of its own beyond opening the file and reporting
 * the result.
 */
static int cmd_verify(const char *path) {
    mi_image im;
    int mo_rc = mi_open(path, &im);
    if (mo_rc == MI_IO_ERROR) {
        fprintf(stderr, "drydock-macho-rewrite verify: %s: cannot open or read\n", path);
        return EX_FAIL;
    }
    if (mo_rc != 0) {
        fprintf(stderr, "drydock-macho-rewrite verify: %s: not a readable 64-bit Mach-O\n", path);
        return EX_REFUSED;
    }
    int rc = mg_plausible(im.buf, im.size);
    printf("%s: %s\n", path, rc == 0 ? "OK" : "FAILED (see above)");
    mi_close(&im);
    return rc == 0 ? 0 : EX_REFUSED;
}

/* ---- info: dump load commands, ordinals, pads ---------------------------
 *
 * No existing tool does this dump, so unlike verify this is new code --
 * but it is a pure reader: everything it walks comes from mi_open/mi_each_lc
 * (image.h) and mo_is_ordinal_lc (ordinals.h), never from re-deriving what
 * "ordinal-bearing" or "the header pad" mean. Output is deliberately stable
 * and greppable: tests/cli_test.sh asserts on it directly, which
 * tests/README.md's host-portability rules prefer over parsing otool/nm. */
struct info_ctx {
    int idx;
    int ordinal;
};

/* dylib_command/rpath_command names are an lc_str offset relative to the
 * command's own start; the bounds check against cmdsize lives once, in
 * mo_lc_str_at (ordinals.h), which rewrite.c's mr_build_lcs_lc and
 * mo_map_build also call -- so this dump can't drift out of agreement with
 * what the rewriters consider in-bounds. */
static const char *lc_str_at(const struct load_command *lc, uint32_t offset) {
    const char *s = mo_lc_str_at(lc, offset);
    return s ? s : "(malformed: no name inside the command)";
}

static int info_cb(const struct load_command *lc, void *ctx_) {
    struct info_ctx *ctx = ctx_;
    const char *name = lc_cmd_name(lc->cmd);
    if (name) printf("LC[%d] %s cmdsize=%u\n", ctx->idx, name, lc->cmdsize);
    else      printf("LC[%d] 0x%08x cmdsize=%u\n", ctx->idx, lc->cmd, lc->cmdsize);

    if (lc->cmd == LC_SEGMENT_64) {
        const struct segment_command_64 *seg = (const struct segment_command_64 *)lc;
        printf("  segname=%.16s vmaddr=0x%llx vmsize=0x%llx fileoff=%llu filesize=%llu nsects=%u\n",
               seg->segname, (unsigned long long)seg->vmaddr, (unsigned long long)seg->vmsize,
               (unsigned long long)seg->fileoff, (unsigned long long)seg->filesize, seg->nsects);
        /* In bounds: mi_wrap checked cmdsize against nsects. */
        const struct section_64 *sect = (const struct section_64 *)(seg + 1);
        for (uint32_t k = 0; k < seg->nsects; k++)
            printf("    sectname=%.16s\n", sect[k].sectname);
    }
    if (mo_is_ordinal_lc(lc->cmd)) {
        ctx->ordinal++;
        const struct dylib_command *dc = (const struct dylib_command *)lc;
        printf("  ordinal=%d path=%s\n", ctx->ordinal, lc_str_at(lc, dc->dylib.name.offset));
    }
    if (lc->cmd == LC_ID_DYLIB) {
        const struct dylib_command *dc = (const struct dylib_command *)lc;
        printf("  id=%s\n", lc_str_at(lc, dc->dylib.name.offset));
    }
    if (lc->cmd == LC_RPATH) {
        const struct rpath_command *rc = (const struct rpath_command *)lc;
        printf("  rpath=%s\n", lc_str_at(lc, rc->path.offset));
    }
    if (lc->cmd == LC_VERSION_MIN_MACOSX) {
        const struct version_min_command *vc = (const struct version_min_command *)lc;
        printf("  version=%u.%u.%u sdk=%u.%u.%u\n",
               vc->version >> 16, (vc->version >> 8) & 0xff, vc->version & 0xff,
               vc->sdk >> 16, (vc->sdk >> 8) & 0xff, vc->sdk & 0xff);
    }
    if (lc->cmd == LC_BUILD_VERSION) {
        const struct mc_build_version *bv = (const struct mc_build_version *)lc;
        printf("  platform=%u minos=%u.%u.%u sdk=%u.%u.%u\n", bv->platform,
               bv->minos >> 16, (bv->minos >> 8) & 0xff, bv->minos & 0xff,
               bv->sdk >> 16, (bv->sdk >> 8) & 0xff, bv->sdk & 0xff);
    }
    ctx->idx++;
    return 0;   /* prints every command; never needs to stop early */
}

static int read_file(const char *verb, const char *path, uint8_t **out, size_t *outlen);

static int info_uuid_cb(const struct load_command *lc, void *ctx_) {
    if (lc->cmd != LC_UUID) return 0;
    *(const uint8_t **)ctx_ = ((const struct uuid_command *)lc)->uuid;
    return 1;
}

/* One image's report: the same lines for a thin file and for each slice of a
 * fat container, so there is one description of what info says and not two.
 * `label` heads it -- the path for a thin file, `slice NAME` for a slice. */
static void info_image(mi_image *im, const char *label) {
    printf("%s: %zu bytes, %u load commands, filetype=%u\n",
           label, im->size, im->hdr->ncmds, im->hdr->filetype);
    struct info_ctx ctx = { 0, 0 };
    mi_each_lc(im, info_cb, &ctx);

    {
        const uint8_t *u = NULL;
        mi_each_lc(im, info_uuid_cb, &u);
        if (!u) {
            printf("uuid: none\n");
        } else {
            char text[MUU_STRLEN];
            unsigned major, minor;
            muu_format(u, text);
            if (muu_stamped_by(u, &major, &minor))
                printf("uuid: %s, stamped by drydock %u.%u\n", text, major, minor);
            else
                printf("uuid: %s\n", text);
        }
    }

    int tagged = mswift_stable_tagged_image(im);
    if (tagged == MSWIFT_CHAINED)
        printf("swift-abi: unknown (pointers are chained; fixups set classic first)\n");
    else if (tagged > 0)
        printf("swift-abi: class records carry the stable-ABI tag\n");
    else
        printf("swift-abi: no class records carry the stable-ABI tag\n");

    {
        mml_walk w;
        int rc = mml_walk_image(im, &w);
        if (rc != MML_OK)
            printf("objc-methods: not walked: %s\n", w.why);
        else if (w.relative + w.absolute == 0)
            printf("objc-methods: none\n");
        else
            printf("objc-methods: %u relative, %u absolute\n", w.relative, w.absolute);
        mml_walk_free(&w);
    }

    uint32_t first_sect_off = mg_first_sect_off(im->buf, im->size);
    if (first_sect_off == MG_NO_SECTION_DATA) {
        /* Nothing in the image says where the pad ends, so no number would
         * be true; the rewriting verbs refuse such an image for the same
         * reason. */
        printf("header pad: unknown (no section data bounds it)\n");
    } else if (first_sect_off != UINT32_MAX && first_sect_off > im->size) {
        /* The offset is read from the file, and a pad measured to a point
         * past the end of the image would be a number no write could use;
         * the rewriting verbs refuse this image too. */
        printf("header pad: unknown (the first section lies past the end of the image)\n");
    } else if (first_sect_off != UINT32_MAX) {
        uint32_t lc_end = (uint32_t)sizeof(struct mach_header_64) + im->hdr->sizeofcmds;
        uint32_t pad = first_sect_off > lc_end ? first_sect_off - lc_end : 0;
        printf("header pad: %u bytes available (LC end=%u, first sect=%u)\n",
               pad, lc_end, first_sect_off);
    }
}

/* Whether 10.9's codesign_allocate can re-sign the whole file, and whether
 * any host's would re-sign it corrupt. */
static void info_resign(const uint8_t *buf, size_t size) {
    char refusal[256], corrupt[4096];
    mlo_file_verdict(buf, size, refusal, sizeof refusal, corrupt, sizeof corrupt);
    printf("resign 10.9: %s\n", refusal);
    if (corrupt[0]) printf("resign corrupt: %s\n", corrupt);
}

static int cmd_info(const char *path, int thin_only) {
    mi_image im;
    int mo_rc = mi_open(path, &im);
    if (mo_rc == MI_IO_ERROR) {
        fprintf(stderr, "drydock-macho-rewrite info: %s: cannot open or read\n", path);
        return EX_FAIL;
    }
    if (mo_rc == 0) {
        info_image(&im, path);
        info_resign(im.buf, im.size);
        mi_close(&im);
        return 0;
    }

    if (thin_only) {
        fprintf(stderr, "drydock-macho-rewrite info: %s: not a readable 64-bit Mach-O\n", path);
        return EX_REFUSED;
    }

    {
        uint8_t *buf = NULL;
        size_t size = 0;
        uint32_t narch = 0, i;
        int swapped = 0, rrc;

        rrc = read_file("info", path, &buf, &size);
        if (rrc != 0) return rrc;

        {
            int frc = mfat_parse(buf, size, &narch, &swapped);
            if (frc == MFAT_IO_ERROR) {
                /* A malloc failure inside mfat_parse, not a verdict on FILE. */
                free(buf);
                fprintf(stderr, "drydock-macho-rewrite info: %s: cannot open or read\n", path);
                return EX_FAIL;
            }
            if (frc != 0) {
                free(buf);
                fprintf(stderr, "drydock-macho-rewrite info: %s: not a readable 64-bit Mach-O\n", path);
                return EX_REFUSED;
            }
        }

        for (i = 0; i < narch; i++) {
            mfat_arch a;
            char name[32];
            mfat_get(buf, swapped, i, &a);
            if (!mi_malformed_64(buf + a.offset, a.size)) continue;
            ma_describe(a.cputype, a.cpusubtype, name);
            free(buf);
            fprintf(stderr, "drydock-macho-rewrite info: %s: slice %s is not a readable 64-bit Mach-O\n",
                    path, name);
            return EX_REFUSED;
        }

        printf("%s: %zu bytes, %u slices\n", path, size, narch);
        for (i = 0; i < narch; i++) {
            mfat_arch a;
            mi_image sl;
            char name[32], label[64];
            mfat_get(buf, swapped, i, &a);
            ma_describe(a.cputype, a.cpusubtype, name);
            /* mfat_parse proved offset+size is in bounds, so this slicing
             * needs no further check of its own. */
            if (mi_wrap(buf + a.offset, a.size, &sl) != 0) {
                printf("slice %s: %s; passed through unchanged\n", name,
                       (a.cputype & CPU_ARCH_ABI64) ? "not a 64-bit Mach-O" : "32-bit");
                continue;
            }
            snprintf(label, sizeof label, "slice %s", name);
            info_image(&sl, label);
            mi_close(&sl);   /* mi_wrap's image is unowned (owned=0); frees nothing */
        }
        if (narch) info_resign(buf, size);
        free(buf);
        return 0;
    }
}

/* ---- imports: every (install_name, symbol) pair this image binds, as TSV --
 *
 * A thin delegation to src/imports.h's mimp_report -- this function's whole
 * job is reading FILE into memory (mimp_report takes a buffer, not a path,
 * since it walks a fat container's slices out of the same bytes it was
 * given) and turning each mimp_row into one line of output. Nothing here
 * decides what counts as an import, what a special ordinal prints as, or
 * when to refuse -- that is all mimp_report's, so this dump can't drift out
 * of agreement with it the way a second, hand-rolled reader could.
 */
struct imports_ctx { int header_printed; };

/* THE HEADER ROW IS THE CONTRACT: a consumer selects a column BY NAME, never
 * by position, so columns may be APPENDED to this line in the future but
 * never reordered, renamed or removed -- tests/cli_test.sh asserts this by
 * awk-ing the header row for a column's index rather than assuming one,
 * which is what makes a future reorder fail loudly instead of silently
 * moving a consumer's data underneath it.
 *
 * FIELDS NEVER CONTAIN A TAB OR NEWLINE, BY REFUSAL, NOT ESCAPING.
 * install_name and symbol are both attacker-controlled file content (an
 * lc_str, and a bind stream's trailing symbol name); either byte would
 * corrupt a column-by-name consumer's row -- a TAB raggeds it, a NEWLINE
 * forges a new one, and a bind-stream editor taking this output as its
 * selector list would then act on the WRONG symbol. mimp_report
 * (src/imports.c's mimp_check_field) refuses the whole report (EX_REFUSED)
 * rather than emit an escaped or truncated field: this module has no
 * escaping convention, and inventing one now, with zero consumers to weigh
 * against, would itself become contract the append-only column rule above
 * does not cover. Decided here, once, rather than left for a future reorder
 * to discover the hard way. */
static void imports_print_header(void) {
    printf("arch\tordinal\tkind\tinstall_name\tsymbol\tweak\tstream\n");
}

/* Printed lazily, on the first row, so a refusal that arrives before any row
 * would have been emitted (see mimp_report's own contract: a refusal is
 * always all-or-nothing) never leaves a header line sitting above nothing.
 * cmd_imports prints it itself, after a successful call that emitted zero
 * rows, for exactly the case that lazy printing alone would miss: "no bind
 * stream at all" is a successful report of zero rows, header line included,
 * not the absence of one. */
static void imports_row(const mimp_row *row, void *ctx_) {
    struct imports_ctx *ctx = ctx_;
    if (!ctx->header_printed) { imports_print_header(); ctx->header_printed = 1; }
    if (row->ordinal >= 1) {
        printf("%s\t%d\t%s\t%s\t%s\t%d\t%s\n", row->arch, row->ordinal, row->kind,
               row->install_name, row->symbol, row->weak, row->stream);
        return;
    }
    const char *special;
    switch (row->ordinal) {
    case MO_ORD_SELF: special = "self"; break;
    case MO_ORD_EXE:  special = "exe";  break;
    case MO_ORD_FLAT: special = "flat"; break;
    /* MO_ORD_WEAK_LOOKUP, MO_ORD_UNKNOWN, or anything else this build does
     * not itself assign a meaning to: printed as "unknown", never a number. */
    default:          special = "unknown"; break;
    }
    printf("%s\t%s\t%s\t%s\t%s\t%d\t%s\n", row->arch, special, row->kind,
           row->install_name, row->symbol, row->weak, row->stream);
}

static int cmd_imports(const char *path) {
    int fd = open(path, O_RDONLY);
    if (fd < 0) {
        fprintf(stderr, "drydock-macho-rewrite imports: %s: cannot open or read\n", path);
        return EX_FAIL;
    }
    struct stat st;
    if (fstat(fd, &st) != 0 || st.st_size < 0) {
        fprintf(stderr, "drydock-macho-rewrite imports: %s: cannot open or read\n", path);
        close(fd);
        return EX_FAIL;
    }
    size_t size = (size_t)st.st_size;
    uint8_t *buf = malloc(size ? size : 1);
    if (!buf) {
        fprintf(stderr, "drydock-macho-rewrite imports: out of memory\n");
        close(fd);
        return EX_FAIL;
    }
    size_t off = 0;
    while (off < size) {
        ssize_t n = read(fd, buf + off, size - off);
        if (n <= 0) {
            fprintf(stderr, "drydock-macho-rewrite imports: %s: cannot open or read\n", path);
            close(fd);
            free(buf);
            return EX_FAIL;
        }
        off += (size_t)n;
    }
    close(fd);

    struct imports_ctx ctx = { 0 };
    int rc = mimp_report(buf, size, imports_row, &ctx);
    free(buf);
    if (rc != MIMP_OK) {
        /* mimp_report already named the specific reason (chained fixups, a
         * bind stream out of bounds) on stderr in its own words when it has
         * one; this line is what names the FILE for every refusal, including
         * "not a readable 64-bit Mach-O (thin or fat) at all", which
         * mimp_report itself never sees a path to report on. */
        fprintf(stderr, "drydock-macho-rewrite imports: %s: not a readable 64-bit Mach-O, "
                        "or refused (see above)\n", path);
        return EX_REFUSED;
    }
    /* Zero rows is success too -- an image with no bind stream at all is a
     * clean, header-only report, never a refusal. imports_row never fired,
     * so the header hasn't been printed yet. */
    if (!ctx.header_printed) imports_print_header();
    return 0;
}

/* ---- exports: every symbol this image exports, as TSV --------------------
 *
 * drydock-macho-rewrite(1) "Queries": columns are only ever appended. */
struct exports_ctx { int header_printed; };

static void exports_print_header(void) {
    printf("arch\tsymbol\tkind\tweak\tsource\n");
}

static void exports_row(const mexp_row *row, void *ctx_) {
    struct exports_ctx *ctx = ctx_;
    if (!ctx->header_printed) { exports_print_header(); ctx->header_printed = 1; }
    printf("%s\t%s\t%s\t%d\t%s\n", row->arch, row->symbol, row->kind, row->weak,
           row->source);
}

static int read_file(const char *verb, const char *path, uint8_t **out, size_t *outlen) {
    int fd = open(path, O_RDONLY);
    struct stat st;
    if (fd < 0 || fstat(fd, &st) != 0 || st.st_size < 0) {
        fprintf(stderr, "drydock-macho-rewrite %s: %s: cannot open or read\n", verb, path);
        if (fd >= 0) close(fd);
        return EX_FAIL;
    }
    size_t size = (size_t)st.st_size;
    uint8_t *buf = malloc(size ? size : 1);
    if (!buf) {
        fprintf(stderr, "drydock-macho-rewrite %s: out of memory\n", verb);
        close(fd);
        return EX_FAIL;
    }
    size_t off = 0;
    while (off < size) {
        ssize_t n = read(fd, buf + off, size - off);
        if (n <= 0) {
            fprintf(stderr, "drydock-macho-rewrite %s: %s: cannot open or read\n", verb, path);
            close(fd);
            free(buf);
            return EX_FAIL;
        }
        off += (size_t)n;
    }
    close(fd);
    *out = buf;
    *outlen = size;
    return 0;
}

static int cmd_exports(const char *path) {
    uint8_t *buf;
    size_t size;
    int rrc = read_file("exports", path, &buf, &size);
    if (rrc != 0) return rrc;
    struct exports_ctx ctx = { 0 };
    int rc = mexp_report(buf, size, exports_row, &ctx);
    free(buf);
    if (rc != MEXP_OK) {
        fprintf(stderr, "drydock-macho-rewrite exports: %s: not a readable 64-bit Mach-O, "
                        "or refused (see above)\n", path);
        return EX_REFUSED;
    }
    if (!ctx.header_printed) exports_print_header();
    return 0;
}

/* ---- loads: the load graph, as TSV ---------------------------------------
 *
 * drydock-macho-rewrite(1) "Load graphs". Exit 3, not EX_REFUSED, for an
 * unreadable or malformed FILE or floor table: the exit codes this verb
 * shares with cxx-runtimes. */
#define EX_LOADS_BAD 3

static void loads_row(const mld_row *r, void *ctx) {
    int *header_printed = ctx;
    if (!*header_printed) {
        printf("depth\tloader\tkind\tinstall_name\tpath\tstatus\tvia\n");
        *header_printed = 1;
    }
    printf("%d\t%s\t%s\t%s\t%s\t%s\t%s\n", r->depth, r->loader, r->kind, r->install_name,
           r->path, r->status, r->via);
}

static int cmd_loads(const char *path, const char *root, const char *floor_path) {
    char where[PATH_MAX];
    mld_floor *floor;
    if (!floor_path && !(floor_path = mld_default_floor(where, sizeof where))) {
        fprintf(stderr, "drydock-macho-rewrite loads: no floor table beside this binary "
                        "(share/drydock/loads/reference/floor.tsv); name one with --floor\n");
        return EX_LOADS_BAD;
    }
    if (mld_floor_open(floor_path, &floor) != MLD_OK) return EX_LOADS_BAD;
    int header_printed = 0;
    int rc = mld_resolve(path, root, floor, loads_row, &header_printed);
    mld_floor_free(floor);
    return rc == MLD_OK ? 0 : EX_LOADS_BAD;
}

/* ---- symbols: each import against the exports table ----------------------- */
static void symbols_header(int *printed) {
    if (!*printed) printf("arch\tinstall_name\tsymbol\tweak\tstatus\n");
    *printed = 1;
}

static void symbols_row(const mld_sym_row *r, void *ctx) {
    symbols_header(ctx);
    printf("%s\t%s\t%s\t%d\t%s\n", r->arch, r->install_name, r->symbol, r->weak, r->status);
}

static int cmd_symbols(const char *path, const char *root, const char *floor_path, const char *exports_path) {
    char where[PATH_MAX], beside[PATH_MAX];
    mld_floor *floor;
    mld_exports *ex;
    struct stat st;
    if (!floor_path && !(floor_path = mld_default_floor(where, sizeof where))) {
        fprintf(stderr, "drydock-macho-rewrite symbols: no floor table beside this binary "
                        "(share/drydock/loads/reference/floor.tsv); name one with --floor\n");
        return EX_LOADS_BAD;
    }
    if (!exports_path) {
        const char *slash = strrchr(floor_path, '/');
        int dir = slash ? (int)(slash - floor_path) + 1 : 0;
        if ((size_t)snprintf(beside, sizeof beside, "%.*sexports.tsv.gz", dir, floor_path) >= sizeof beside) {
            fprintf(stderr, "drydock-macho-rewrite symbols: %s: the path is too long\n", floor_path);
            return EX_LOADS_BAD;
        }
        if (stat(beside, &st) != 0) {
            fprintf(stderr, "drydock-macho-rewrite symbols: no exports table %s beside the floor table; "
                            "name one with --exports\n", beside);
            return EX_LOADS_BAD;
        }
        exports_path = beside;
    }
    if (mld_floor_open(floor_path, &floor) != MLD_OK) return EX_LOADS_BAD;
    if (mld_exports_open(exports_path, floor, &ex) != MLD_OK) { mld_floor_free(floor); return EX_LOADS_BAD; }
    int printed = 0;
    int rc = mld_symbols(path, root, floor, ex, symbols_row, &printed);
    if (rc == MLD_OK) symbols_header(&printed);
    mld_exports_free(ex);
    mld_floor_free(floor);
    return rc == MLD_OK ? 0 : EX_LOADS_BAD;
}

/* ---- cxx-runtimes: one C++ ABI runtime per process -------------------------
 *
 * drydock-macho-rewrite(1) "C++ runtimes". */
static void cxx_row(const mld_cxx_row *r, void *ctx) {
    (void)ctx;
    printf("%s\t%s\t%s\t%s\t%s\t%s\t%s\n", r->entry, r->root_kind, r->role, r->install_name,
           r->path, r->machinery, r->loaded_by);
}

static int cmd_cxx_runtimes(const char *target, const char *root, const char *floor_path) {
    char where[PATH_MAX];
    mld_floor *floor;
    if (!floor_path && !(floor_path = mld_default_floor(where, sizeof where))) {
        fprintf(stderr, "drydock-macho-rewrite cxx-runtimes: no floor table beside this binary "
                        "(share/drydock/loads/reference/floor.tsv); name one with --floor\n");
        return EX_LOADS_BAD;
    }
    if (mld_floor_open(floor_path, &floor) != MLD_OK) return EX_LOADS_BAD;
    printf("entry\troot_kind\trole\tinstall_name\tpath\tmachinery\tloaded_by\n");
    int rc = mld_cxx_runtimes(target, root, floor, cxx_row, NULL);
    mld_floor_free(floor);
    return rc == 0 ? 0 : rc == 1 ? 1 : EX_LOADS_BAD;
}

/* ---- weak-defs: what FILE has not announced -------------------------------
 *
 * drydock-macho-rewrite(1) "Reporting unannounced definitions". Every LIB named,
 * and every image `loads` finds for FILE, once each by real path, named by its
 * directory's real path and its own file name, so a link such as
 * libc++.1.dylib keeps its name; floor images record no exports and are only
 * counted. */
struct wds_ctx { char **paths, **labels; size_t n, cap; int floor_images, unread, unread_needed, oom; };

static int wds_add(struct wds_ctx *x, const char *path) {
    char real[PATH_MAX], dir[PATH_MAX], rdir[PATH_MAX];
    if (!realpath(path, real)) return EX_LOADS_BAD;
    for (size_t i = 0; i < x->n; i++)
        if (!strcmp(x->paths[i], real)) return 0;
    const char *slash = strrchr(path, '/'), *leaf = slash ? slash + 1 : path;
    snprintf(dir, sizeof dir, "%.*s", slash ? (int)(slash - path) + 1 : 1, slash ? path : ".");
    if (!realpath(dir, rdir)) return EX_LOADS_BAD;
    if (x->n == x->cap) {
        size_t c = x->cap ? x->cap * 2 : 16;
        char **v = realloc(x->paths, c * sizeof *v), **w;
        if (!v) return EX_FAIL;
        x->paths = v;
        if (!(w = realloc(x->labels, c * sizeof *w))) return EX_FAIL;
        x->labels = w;
        x->cap = c;
    }
    size_t len = strlen(rdir) + 1 + strlen(leaf) + 1;
    char *label = malloc(len);
    if (!label) return EX_FAIL;
    snprintf(label, len, "%s%s%s", rdir, strcmp(rdir, "/") ? "/" : "", leaf);
    if (!(x->paths[x->n] = strdup(real))) { free(label); return EX_FAIL; }
    x->labels[x->n] = label;
    x->n++;
    return 0;
}

static void wds_row(const mld_row *r, void *ctx) {
    struct wds_ctx *x = ctx;
    if (r->depth == 0) return;
    if (!strcmp(r->status, "floor")) x->floor_images++;
    else if (strcmp(r->status, "found")) {
        x->unread++;
        if (strcmp(r->kind, "weak") && !mld_is_system(r->install_name)) {
            fprintf(stderr, "drydock-macho-rewrite weak-defs: %s loads %s, which is %s; its weak "
                            "definitions cannot be compared (see `loads`)\n",
                    r->loader, r->install_name, r->status);
            x->unread_needed++;
        }
    }
    else if (wds_add(x, r->path) == EX_FAIL) x->oom = 1;
}

static int cmd_weak_defs(const char *path, const char *root, const char *floor_path,
                         char *const *libs, int nlibs) {
    char where[PATH_MAX], file[PATH_MAX];
    mld_floor *floor;
    struct wds_ctx x;
    int rc = 0;
    memset(&x, 0, sizeof x);
    if (!realpath(path, file)) {
        fprintf(stderr, "drydock-macho-rewrite weak-defs: %s: cannot open or read\n", path);
        return EX_LOADS_BAD;
    }
    if (!floor_path && !(floor_path = mld_default_floor(where, sizeof where))) {
        fprintf(stderr, "drydock-macho-rewrite weak-defs: no floor table beside this binary "
                        "(share/drydock/loads/reference/floor.tsv); name one with --floor\n");
        return EX_LOADS_BAD;
    }
    for (int i = 0; i < nlibs && !rc; i++)
        if ((rc = wds_add(&x, libs[i])) == EX_LOADS_BAD)
            fprintf(stderr, "drydock-macho-rewrite weak-defs: %s: cannot open or read\n", libs[i]);
    if (!rc && mld_floor_open(floor_path, &floor) != MLD_OK) rc = EX_LOADS_BAD;
    if (!rc) {
        if (mld_resolve(file, root, floor, wds_row, &x) != MLD_OK) rc = EX_LOADS_BAD;
        else if (x.oom) rc = EX_FAIL;
        else if (x.unread_needed) rc = EX_LOADS_BAD;
        mld_floor_free(floor);
    }
    if (!rc)
        fprintf(stderr, "drydock-macho-rewrite weak-defs: %d floor image%s not compared: the floor "
                        "table records no exports\n", x.floor_images, x.floor_images == 1 ? "" : "s");
    if (!rc && x.unread)
        fprintf(stderr, "drydock-macho-rewrite weak-defs: %d load%s not compared: nothing was read "
                        "for %s (see `loads`)\n", x.unread, x.unread == 1 ? "" : "s",
                x.unread == 1 ? "it" : "them");

    mwd_library *lib = calloc(x.n ? x.n : 1, sizeof *lib);
    uint8_t *prog = NULL;
    size_t psize = 0, nlib = 0;
    if (!rc && !lib) rc = EX_FAIL;
    if (!rc) rc = read_file("weak-defs", file, &prog, &psize) ? EX_LOADS_BAD : 0;
    for (size_t i = 0; i < x.n && !rc; i++) {
        uint8_t *b;
        size_t sz;
        if (!strcmp(x.paths[i], file)) continue;
        if (read_file("weak-defs", x.paths[i], &b, &sz)) { rc = EX_LOADS_BAD; break; }
        lib[nlib].label = x.labels[i];
        lib[nlib].buf = b;
        lib[nlib].size = sz;
        nlib++;
    }
    if (rc == EX_FAIL) fprintf(stderr, "drydock-macho-rewrite weak-defs: out of memory\n");
    if (!rc) {
        mwd_collisions c;
        memset(&c, 0, sizeof c);
        int crc = mwd_collide(file, prog, psize, lib, (int)nlib, &c);
        if (crc == MR_REFUSED) rc = EX_LOADS_BAD;
        else if (crc) rc = EX_FAIL;
        else {
            int any = mwd_print(&c, stdout);
            rc = any < 0 ? EX_FAIL : any ? EX_REFUSED : 0;
        }
        mwd_collisions_free(&c);
    }
    for (size_t i = 0; i < nlib; i++) free((void *)lib[i].buf);
    free(lib);
    free(prog);
    for (size_t i = 0; i < x.n; i++) { free(x.paths[i]); free(x.labels[i]); }
    free(x.paths);
    free(x.labels);
    return rc;
}

/* ---- the bare form: parse the script on stdin and run it through me_run ---
 *
 * `drydock-macho-rewrite FILE OUT`, and there is no other way to change a byte. It
 * takes NO FLAGS and no verb word: its two tokens are FILE and OUT, in that
 * order, and the statements come from stdin. A script that lives in a file is
 * `drydock-macho-rewrite FILE OUT < script` -- the redirection is the shell's job.
 *
 * A `--`-prefixed token in either position is refused by name rather than
 * opened as a file: this form has no flags. tests/cli_test.sh pins
 * `--dry-run`, `--output` and `--verbose`.
 *
 * A SINGLE dash is not a flag: every historical tool open()ed whatever argv
 * handed it, so a file really named "-dashy" is a file name, and
 * tests/wrapper_test.sh pins `change_dylib -dashy ...` for that reason. A
 * FILE whose real name starts with "--" has no escape here; reference it
 * through a path that doesn't, e.g. "./--name" (the same remedy bad_out
 * already names for an OUT beginning with '-').
 *
 * OUT IS CHECKED BEFORE THE SCRIPT IS READ -- bad_out, before any input is
 * opened. ms_parse then runs, and can fail, before anything is written -- see
 * edit.h's own header comment, which states that as the property this module
 * exists for: nothing is written unless every statement succeeds and the final
 * verify passes. A parse error is reported here, prefixed the way src/edit.c's
 * own diagnostics are, and returns EX_FAIL: an unparseable script is an
 * operational failure (a typo in the script), not a considered refusal about
 * what FILE contains. me_run's own return (0 / MR_REFUSED / MR_FAIL) is
 * forwarded verbatim past that point.
 */
enum { ME_READ_OK = 0, ME_READ_IO = -1, ME_READ_MEM = -2 };

/* Reads all of `f` into a malloc'd buffer, growing as needed. There is no
 * size cap -- an edit script can be as long as its author wrote, same as
 * ms_parse's own contract. */
static int me_read_all(FILE *f, uint8_t **out, size_t *outlen) {
    size_t cap = 65536, len = 0;
    uint8_t *buf = malloc(cap);
    if (!buf) return ME_READ_MEM;
    for (;;) {
        if (len == cap) {
            size_t ncap = cap * 2;
            uint8_t *nbuf = realloc(buf, ncap);
            if (!nbuf) { free(buf); return ME_READ_MEM; }
            buf = nbuf;
            cap = ncap;
        }
        size_t n = fread(buf + len, 1, cap - len, f);
        len += n;
        if (n == 0) {
            if (ferror(f)) { free(buf); return ME_READ_IO; }
            break;   /* EOF */
        }
    }
    *out = buf;
    *outlen = len;
    return ME_READ_OK;
}

static int cmd_script(const char *file, const char *out) {
    const char *flag = NULL;
    if (strncmp(file, "--", 2) == 0) flag = file;
    else if (strncmp(out, "--", 2) == 0) flag = out;
    if (flag) {
        fprintf(stderr, "drydock-macho-rewrite edit: unknown flag '%s'\n", flag);
        return EX_FAIL;
    }

    /* Before the script is read, and before FILE is opened -- see bad_out. */
    if (bad_out("edit", file, out)) return EX_FAIL;

    uint8_t *buf = NULL;
    size_t len = 0;
    int rrc = me_read_all(stdin, &buf, &len);
    /* Captured before anything else can touch errno and clobber whatever
     * fread()/ferror() just set for a genuine read failure. */
    int read_errno = errno;
    if (rrc == ME_READ_MEM) {
        fprintf(stderr, "drydock-macho-rewrite edit: stdin: out of memory\n");
        return EX_FAIL;
    }
    if (rrc == ME_READ_IO) {
        fprintf(stderr, "drydock-macho-rewrite edit: stdin: %s\n", strerror(read_errno));
        return EX_FAIL;
    }

    ms_script s;
    char perr[256];
    if (ms_parse((const char *)buf, len, &s, perr, sizeof perr) != 0) {
        fprintf(stderr, "drydock-macho-rewrite edit: stdin: %s\n", perr);
        free(buf);
        return EX_FAIL;
    }
    free(buf);

    me_opts o;
    memset(&o, 0, sizeof o);
    o.log = stderr;

    int rc = me_run(file, out, &s, &o);
    ms_free(&s);
    return rc;
}

int main(int argc, char **argv) {
    if (argc >= 2 && strcmp(argv[1], "--capabilities") == 0)
        return print_capabilities();

    if (argc < 2) { usage(argv[0]); return EX_FAIL; }
    const char *verb = argv[1];

    if (strcmp(verb, "verify") == 0) {
        if (argc != 3) { fprintf(stderr, "usage: %s verify FILE\n", argv[0]); return EX_FAIL; }
        return cmd_verify(argv[2]);
    }
    if (strcmp(verb, "info") == 0) {
        int thin_only = 0, ai = 2;
        if (argc > 2 && strcmp(argv[2], "--thin") == 0) { thin_only = 1; ai = 3; }
        if (argc != ai + 1) {
            fprintf(stderr, "usage: %s info [--thin] FILE\n", argv[0]);
            return EX_FAIL;
        }
        return cmd_info(argv[ai], thin_only);
    }
    if (strcmp(verb, "imports") == 0) {
        if (argc != 3) { fprintf(stderr, "usage: %s imports FILE\n", argv[0]); return EX_FAIL; }
        return cmd_imports(argv[2]);
    }
    if (strcmp(verb, "exports") == 0) {
        if (argc != 3) { fprintf(stderr, "usage: %s exports FILE\n", argv[0]); return EX_FAIL; }
        return cmd_exports(argv[2]);
    }
    if (strcmp(verb, "loads") == 0) {
        const char *root = NULL, *floor_path = NULL;
        int ai = 2;
        while (ai + 1 < argc && (!strcmp(argv[ai], "--root") || !strcmp(argv[ai], "--floor"))) {
            if (!strcmp(argv[ai], "--root")) root = argv[ai + 1];
            else floor_path = argv[ai + 1];
            ai += 2;
        }
        if (argc != ai + 1 || argv[ai][0] == '-') {
            fprintf(stderr, "usage: %s loads [--root DIR] [--floor FLOOR] FILE\n", argv[0]);
            return EX_FAIL;
        }
        return cmd_loads(argv[ai], root, floor_path);
    }
    if (strcmp(verb, "weak-defs") == 0) {
        const char *root = NULL, *floor_path = NULL;
        int ai = 2;
        while (ai + 1 < argc && (!strcmp(argv[ai], "--root") || !strcmp(argv[ai], "--floor"))) {
            if (!strcmp(argv[ai], "--root")) root = argv[ai + 1];
            else floor_path = argv[ai + 1];
            ai += 2;
        }
        if (argc < ai + 1 || argv[ai][0] == '-') {
            fprintf(stderr, "usage: %s weak-defs [--root DIR] [--floor FLOOR] FILE [LIB...]\n", argv[0]);
            return EX_FAIL;
        }
        return cmd_weak_defs(argv[ai], root, floor_path, argv + ai + 1, argc - ai - 1);
    }
    if (strcmp(verb, "cxx-runtimes") == 0) {
        const char *root = NULL, *floor_path = NULL;
        int ai = 2;
        while (ai + 1 < argc && (!strcmp(argv[ai], "--root") || !strcmp(argv[ai], "--floor"))) {
            if (!strcmp(argv[ai], "--root")) root = argv[ai + 1];
            else floor_path = argv[ai + 1];
            ai += 2;
        }
        if (argc != ai + 1 || argv[ai][0] == '-') {
            fprintf(stderr, "usage: %s cxx-runtimes [--root DIR] [--floor FLOOR] FILE|DIR\n", argv[0]);
            return EX_FAIL;
        }
        return cmd_cxx_runtimes(argv[ai], root, floor_path);
    }
    if (strcmp(verb, "symbols") == 0) {
        const char *root = NULL, *floor_path = NULL, *exports_path = NULL;
        int ai = 2;
        while (ai + 1 < argc && (!strcmp(argv[ai], "--root") || !strcmp(argv[ai], "--floor") ||
                                 !strcmp(argv[ai], "--exports"))) {
            if (!strcmp(argv[ai], "--root")) root = argv[ai + 1];
            else if (!strcmp(argv[ai], "--floor")) floor_path = argv[ai + 1];
            else exports_path = argv[ai + 1];
            ai += 2;
        }
        if (argc != ai + 1 || argv[ai][0] == '-') {
            fprintf(stderr, "usage: %s symbols [--root DIR] [--floor FLOOR] [--exports TABLE] FILE\n", argv[0]);
            return EX_FAIL;
        }
        return cmd_symbols(argv[ai], root, floor_path, exports_path);
    }
    /* The bare form: `drydock-macho-rewrite FILE OUT`, statements on stdin, and the
     * only way to change anything.
     *
     * It sits below every verb arm, so a verb always wins and this can never
     * shadow one: `drydock-macho-rewrite info f` stays the info query even when a file
     * named `info` is sitting right there. A FILE whose name collides with a
     * verb is spelled `./info`, the same remedy bad_out already names for an
     * OUT beginning with '-'. Reaching here means argv[1] matched no verb, so
     * there is nothing left for it to be but a file name. */
    if (argc == 3) return cmd_script(argv[1], argv[2]);

    fprintf(stderr, "drydock-macho-rewrite: unknown verb '%s'\n", verb);
    usage(argv[0]);
    return EX_FAIL;
}
