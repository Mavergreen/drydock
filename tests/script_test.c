/*
 * tests/script_test.c — hermetic tests for src/script.c.
 *
 * Ground truth is hand-written script text and the field vector it must
 * produce, so this is host-agnostic: no fixture file, no toolchain
 * dependence. The quoting cases are the ones mt_quote (compat/translate.sh)
 * actually emits, so the generator and this parser cannot drift.
 */
#include "script.h"
#include "arch_names.h"
#include "relations.h"
#include "lc_kinds.h"
#include <mach-o/loader.h>
#include <stdio.h>
#include <string.h>
#include <stdint.h>

static int fails = 0;
#define CHECK(cond, msg, ...) do { if (!(cond)) { \
    printf("FAIL: " msg "\n", ##__VA_ARGS__); fails++; } } while (0)

static void split_is(const char *in, int want_n, const char *w0,
                     const char *w1, const char *w2) {
    char buf[512]; char *av[8]; char err[128] = {0};
    snprintf(buf, sizeof buf, "%s", in);
    int n = ms_split(buf, av, 8, err, sizeof err);
    CHECK(n == want_n, "[%s] -> %d fields, wanted %d (err: %s)", in, n, want_n, err);
    if (n != want_n) return;
    if (w0) CHECK(strcmp(av[0], w0) == 0, "[%s] field0 = '%s', wanted '%s'", in, av[0], w0);
    if (w1) CHECK(strcmp(av[1], w1) == 0, "[%s] field1 = '%s', wanted '%s'", in, av[1], w1);
    if (w2) CHECK(strcmp(av[2], w2) == 0, "[%s] field2 = '%s', wanted '%s'", in, av[2], w2);
}

static void test_plain_fields(void) {
    split_is("dylib replace A B", 4, "dylib", "replace", "A");
    split_is("  load-command   delete   uuid  ", 3, "load-command", "delete", "uuid");
}

static void test_blank_and_comment(void) {
    split_is("", 0, NULL, NULL, NULL);
    split_is("   ", 0, NULL, NULL, NULL);
    split_is("# a whole-line comment", 0, NULL, NULL, NULL);
    split_is("   # indented comment", 0, NULL, NULL, NULL);
    split_is("dylib append /x # trailing comment", 3, "dylib", "append", "/x");
}

/* mt_quote wraps anything outside [A-Za-z0-9_@%+=:,./-] in single quotes,
 * so every one of these is a shape the generator really emits. */
static void test_mt_quote_shapes(void) {
    split_is("dylib append '/a path/with spaces.dylib'", 3,
             "dylib", "append", "/a path/with spaces.dylib");
    split_is("dylib append '/has#hash'", 3, "dylib", "append", "/has#hash");
    split_is("dylib append '/has$(cmd)'", 3, "dylib", "append", "/has$(cmd)");
    split_is("dylib append '/has;semi'", 3, "dylib", "append", "/has;semi");
    split_is("dylib append ''", 3, "dylib", "append", "");
    /* mt_quote's '\'' idiom for an embedded single quote */
    split_is("dylib append '/it'\\''s'", 3, "dylib", "append", "/it's");
}

static void test_double_quotes_and_backslash(void) {
    split_is("dylib append \"/a path\"", 3, "dylib", "append", "/a path");
    split_is("dylib append \"/esc\\\"q\"", 3, "dylib", "append", "/esc\"q");
    split_is("dylib append /lead\\ space", 3, "dylib", "append", "/lead space");
}

static void test_unterminated_quote_is_an_error(void) {
    char buf[64]; char *av[8]; char err[128] = {0};
    snprintf(buf, sizeof buf, "dylib append '/unterminated");
    int n = ms_split(buf, av, 8, err, sizeof err);
    CHECK(n == -1, "an unterminated quote is an error (got %d)", n);
    CHECK(err[0] != 0, "and says so");
}

/* A backslash escapes the byte after it, so a line ending in one has
 * nothing to escape. ms_split must say so rather than copy the terminating
 * NUL as the escaped byte and keep reading past the end of the line. */
static void test_trailing_backslash_is_an_error(void) {
    /* Zeroed past the NUL, so a regression reads zeros rather than stack
     * garbage, and fails the same way every run. */
    char buf[64] = {0}; char *av[8]; char err[128] = {0};
    snprintf(buf, sizeof buf, "dylib append /x\\");
    int n = ms_split(buf, av, 8, err, sizeof err);
    CHECK(n == -1, "a trailing backslash is an error (got %d)", n);
    CHECK(strcmp(err, "trailing backslash") == 0,
          "and says so (got: %s)", err);
}

static void test_too_many_fields_is_an_error(void) {
    char buf[64]; char *av[2]; char err[128] = {0};
    snprintf(buf, sizeof buf, "a b c d");
    int n = ms_split(buf, av, 2, err, sizeof err);
    CHECK(n == -1, "overflowing the field vector is an error, not truncation (got %d)", n);
}

static void test_parses_the_production_script(void) {
    static const char src[] =
        "# Claude Code -> 10.9\n"
        "fixups        set      classic\n"
        "minos         at-most  10.9\n"
        "load-command  delete   uuid\n"
        "dylib         replace  /usr/lib/libSystem.B.dylib  @loader_path/../S.dylib\n";
    ms_script s; char err[256] = {0};
    int r = ms_parse(src, sizeof src - 1, &s, err, sizeof err);
    CHECK(r == 0, "the production script parses (got %d, err: %s)", r, err);
    if (r != 0) return;
    CHECK(s.n == 4, "four statements (got %d)", s.n);
    CHECK(s.stmts[0].kind == MS_FIXUPS && s.stmts[0].op == MS_SET, "stmt0 is fixups set");
    CHECK(s.stmts[1].kind == MS_MINOS && s.stmts[1].op == MS_AT_MOST, "stmt1 is minos at-most");
    CHECK(s.stmts[3].kind == MS_DYLIB && s.stmts[3].op == MS_REPLACE, "stmt3 is dylib replace");
    CHECK(strcmp(s.stmts[3].b, "@loader_path/../S.dylib") == 0, "stmt3 operand b");
    CHECK(s.stmts[3].line == 5, "stmt3 remembers its source line (got %d)", s.stmts[3].line);
    ms_free(&s);
}

static void test_directives_set_flags_and_are_not_statements(void) {
    static const char src[] = "arch x86_64\nallow-unmatched\nload-command delete uuid\n";
    ms_script s; char err[256] = {0};
    CHECK(ms_parse(src, sizeof src - 1, &s, err, sizeof err) == 0, "parses (%s)", err);
    CHECK(s.arch_mask != 0, "arch set the mask");
    CHECK(s.allow_unmatched == 1, "allow-unmatched set the flag");
    CHECK(s.n == 1, "directives are not statements (got n=%d)", s.n);
    ms_free(&s);
}

static void test_a_directive_after_an_operation_is_an_error(void) {
    static const char src[] = "load-command delete uuid\nallow-unmatched\n";
    ms_script s; char err[256] = {0};
    CHECK(ms_parse(src, sizeof src - 1, &s, err, sizeof err) == -1,
          "a directive after an operation is refused");
    CHECK(strstr(err, "line 2") != NULL, "and names the line (got: %s)", err);
}

static void test_unknown_statement_and_wrong_arity(void) {
    ms_script s; char err[256] = {0};
    static const char bad1[] = "frobnicate all\n";
    CHECK(ms_parse(bad1, sizeof bad1 - 1, &s, err, sizeof err) == -1, "unknown kind refused");
    static const char bad2[] = "segment rename __ONLYONE\n";
    CHECK(ms_parse(bad2, sizeof bad2 - 1, &s, err, sizeof err) == -1, "wrong arity refused");
    static const char bad3[] = "load-command delete not-a-kind\n";
    CHECK(ms_parse(bad3, sizeof bad3 - 1, &s, err, sizeof err) == -1, "unknown KIND refused");
}

static void test_no_operation_cap(void) {
    /* The old CLI capped at MR_MAX_OPS (32). A script sizes from what was
     * parsed instead, because the dominant real workload --
     * repointing every framework in frameworks.json at a stub -- is 32
     * dylib replaces plus everything else. */
    char big[64 * 1024]; size_t len = 0;
    for (int i = 0; i < 200; i++)
        len += (size_t)snprintf(big + len, sizeof big - len,
                                "dylib replace /a/%d.dylib /b/%d.dylib\n", i, i);
    ms_script s; char err[256] = {0};
    CHECK(ms_parse(big, len, &s, err, sizeof err) == 0, "200 statements parse (%s)", err);
    CHECK(s.n == 200, "all 200 kept (got %d)", s.n);
    ms_free(&s);
}

/* A use-after-free regression test. Every ms_parse failure path that quotes
 * a field in its message must format that message BEFORE freeing the
 * storage the field points into; ms_parse once freed first.
 *
 * On its own this assertion does not reliably catch a regression: libc's
 * allocator typically leaves a freed block's bytes untouched until that
 * memory is reused, so a use-after-free read here often reads back the
 * original text anyway, by pure luck. What makes it fail is
 * MallocScribble=1, which overwrites every freed block with 0x55 on free --
 * CMakeLists.txt sets that in script_test's ctest ENVIRONMENT property so
 * this test (and any future one like it) is exercised for real, not just
 * when someone happens to run the binary by hand with the right variable
 * set. */
static void test_error_message_quoting_survives_the_free(void) {
    static const char src[] = "frobnicate all\n";
    ms_script s; char err[256] = {0};
    CHECK(ms_parse(src, sizeof src - 1, &s, err, sizeof err) == -1, "unknown statement refused");
    CHECK(strstr(err, "frobnicate") != NULL,
          "the message still quotes the field, not freed/scribbled memory (got: %s)", err);
}

/* An embedded NUL used to make ms_split stop early and silently hand back a
 * truncated field -- e.g. "dylib replace /a /b\0.dylib" parsed with
 * b="/b". Now any control byte except tab (a field separator) and newline
 * (the line separator) is refused, CR included, which also closes the CRLF
 * case. */
static void test_embedded_nul_is_refused(void) {
    static const char src[] = "dylib replace /a /b\0.dylib\n";
    ms_script s; char err[256] = {0};
    CHECK(ms_parse(src, sizeof src - 1, &s, err, sizeof err) == -1,
          "an embedded NUL is refused, not silently truncated");
    CHECK(strstr(err, "line 1") != NULL, "and names the line (got: %s)", err);
    CHECK(strstr(err, "control character") != NULL, "and names what it is (got: %s)", err);
}

static void test_crlf_is_refused(void) {
    static const char src[] = "dylib replace /a /b\r\n";
    ms_script s; char err[256] = {0};
    CHECK(ms_parse(src, sizeof src - 1, &s, err, sizeof err) == -1,
          "a CR is refused, not folded into the operand");
    CHECK(strstr(err, "line 1") != NULL, "and names the line (got: %s)", err);
    CHECK(strstr(err, "control character") != NULL, "and names what it is (got: %s)", err);
}

/* The directive rules: repeating one is idempotent, and a directive
 * takes no operands. */

static void test_repeated_directive_is_accepted(void) {
    static const char src[] = "arch x86_64\narch x86_64\nallow-unmatched\nallow-unmatched\ndylib delete /x\n";
    ms_script s; char err[256] = {0};
    CHECK(ms_parse(src, sizeof src - 1, &s, err, sizeof err) == 0,
          "repeating a directive is idempotent, not an error (%s)", err);
    CHECK(s.arch_mask != 0, "arch still set");
    CHECK(s.allow_unmatched == 1, "allow-unmatched still set");
    CHECK(s.n == 1, "only the operation counts as a statement (got %d)", s.n);
    ms_free(&s);
}

static void test_directive_with_operand_is_refused(void) {
    static const char src[] = "allow-unmatched yes\n";
    ms_script s; char err[256] = {0};
    CHECK(ms_parse(src, sizeof src - 1, &s, err, sizeof err) == -1,
          "a directive given an operand is refused");
    CHECK(strstr(err, "line 1") != NULL, "and names the line (got: %s)", err);
    CHECK(strstr(err, "takes no operands") != NULL, "and names why (got: %s)", err);
}

/* `allow-grow` was a directive; growth needs no permission now, and a script
 * that still says it gets what any other unknown word gets -- no special
 * message. */
static void test_allow_grow_is_an_unknown_statement(void) {
    ms_script s;
    char err[256] = {0}, other[256] = {0};
    static const char gone[] = "allow-grow\n", never[] = "allow-grox\n";
    CHECK(ms_parse(gone, sizeof gone - 1, &s, err, sizeof err) == -1, "allow-grow is refused");
    CHECK(ms_parse(never, sizeof never - 1, &s, other, sizeof other) == -1,
          "so is a word that was never a directive");
    char *at = strstr(other, "allow-grox");
    if (at) at[9] = 'w';
    CHECK(strcmp(err, other) == 0, "with the same error (got '%s', unknown word gives '%s')",
          err, other);
    CHECK(strstr(err, "unknown statement 'allow-grow'") != NULL,
          "which calls it an unknown statement (got: %s)", err);
}

static void test_fatal_warnings_is_an_unknown_statement(void) {
    ms_script s; char err[256] = {0};
    static const char gone[] = "fatal-warnings\n", never[] = "fatal-warnox\n";
    CHECK(ms_parse(gone, sizeof gone - 1, &s, err, sizeof err) == -1,
          "fatal-warnings is refused");
    CHECK(strstr(err, "unknown statement 'fatal-warnings'") != NULL,
          "and as an unknown statement (got: %s)", err);
    memset(err, 0, sizeof err);
    CHECK(ms_parse(never, sizeof never - 1, &s, err, sizeof err) == -1,
          "a typo is refused too");
    CHECK(strstr(err, "unknown statement 'fatal-warnox'") != NULL,
          "the same way (got: %s)", err);
}

static void test_a_bare_script_does_not_allow_unmatched(void) {
    ms_script s; char err[256] = {0};
    static const char bare[] = "load-command delete uuid\n";
    CHECK(ms_parse(bare, sizeof bare - 1, &s, err, sizeof err) == 0,
          "bare script rejected: %s", err);
    CHECK(s.allow_unmatched == 0,
          "a script that said nothing must not allow unmatched operations");
    ms_free(&s);
}

/* The `if (s.n != 2) { ms_free(&s); return; }` guard this used to have,
 * placed right before `CHECK(s.n == 2, ...)`, made that CHECK unreachable
 * in its failing case -- a mutation dropping the final, newline-less line
 * still reported 0 failures. The s.n==2 CHECK now always runs; only the
 * stmts[1] INDEXING is guarded, and by a positive condition that doesn't
 * skip the count check it's guarding against. */
static void test_final_line_without_newline_parses(void) {
    static const char src[] = "load-command delete uuid\ndylib replace /a /b";
    ms_script s; char err[256] = {0};
    int r = ms_parse(src, sizeof src - 1, &s, err, sizeof err);
    CHECK(r == 0, "a final line without a trailing newline parses (%s)", err);
    if (r != 0) return;
    CHECK(s.n == 2, "both statements kept (got %d)", s.n);
    if (s.n == 2)
        CHECK(s.stmts[1].line == 2, "second stmt remembers line 2 (got %d)", s.stmts[1].line);
    ms_free(&s);
}

/* Guarded the same way as the test above, for the same reason: the count
 * CHECK must run even when the count is wrong. */
static void test_blank_and_comment_lines_dont_shift_line_numbers(void) {
    static const char src[] =
        "load-command delete uuid\n"
        "\n"
        "# a comment\n"
        "   \n"
        "dylib delete /x\n";
    ms_script s; char err[256] = {0};
    int r = ms_parse(src, sizeof src - 1, &s, err, sizeof err);
    CHECK(r == 0, "parses (%s)", err);
    if (r != 0) return;
    CHECK(s.n == 2, "two statements; blank/comment lines aren't counted (got %d)", s.n);
    if (s.n == 2) {
        CHECK(s.stmts[0].line == 1, "stmt0 is line 1 (got %d)", s.stmts[0].line);
        CHECK(s.stmts[1].line == 5, "stmt1 is line 5, not shifted by the skipped lines (got %d)", s.stmts[1].line);
    }
    ms_free(&s);
}

static void test_swift_abi_value_refusal(void) {
    static const char src[] = "swift-abi set native\n";
    ms_script s; char err[256] = {0};
    CHECK(ms_parse(src, sizeof src - 1, &s, err, sizeof err) == -1,
          "swift-abi set native is refused");
    CHECK(strstr(err, "legacy") != NULL, "names what is accepted (got: %s)", err);
}

static void test_fixups_value_refusal(void) {
    static const char src[] = "fixups set chained\n";
    ms_script s; char err[256] = {0};
    CHECK(ms_parse(src, sizeof src - 1, &s, err, sizeof err) == -1,
          "fixups set chained is refused");
    CHECK(strstr(err, "classic") != NULL, "names what is accepted (got: %s)", err);
}

static void test_kind_and_op_names(void) {
    CHECK(strcmp(ms_kind_name(MS_DYLIB), "dylib") == 0, "ms_kind_name(MS_DYLIB)");
    CHECK(strcmp(ms_kind_name(MS_LOAD_COMMAND), "load-command") == 0, "ms_kind_name(MS_LOAD_COMMAND)");
    CHECK(strcmp(ms_kind_name(MS_RPATH), "rpath") == 0, "ms_kind_name(MS_RPATH)");
    CHECK(strcmp(ms_op_name(MS_REPLACE), "replace") == 0, "ms_op_name(MS_REPLACE)");
    CHECK(strcmp(ms_op_name(MS_DELETE), "delete") == 0, "ms_op_name(MS_DELETE)");
    CHECK(strcmp(ms_op_name(MS_REEXPORT), "reexport") == 0, "ms_op_name(MS_REEXPORT)");
    CHECK(strcmp(ms_kind_name(-1), "unknown") == 0, "ms_kind_name of an out-of-table value");
    CHECK(strcmp(ms_op_name(-1), "unknown") == 0, "ms_op_name of an out-of-table value");
}

/* A line with a handful of stray extra fields is refused for its arity,
 * not with a generic overflow message. */
static void test_extra_fields_report_arity_not_overflow(void) {
    static const char src[] = "dylib replace a b c d e f\n";
    ms_script s; char err[256] = {0};
    CHECK(ms_parse(src, sizeof src - 1, &s, err, sizeof err) == -1, "extra fields refused");
    CHECK(strstr(err, "argument") != NULL, "names arity (got: %s)", err);
    CHECK(strstr(err, "too many fields") == NULL,
          "does not fall back to ms_split's generic overflow message (got: %s)", err);
}

static void test_list_statement_takes_forty_operands(void) {
    char src[1024] = "weak-def announce";
    ms_script s; char err[256] = {0};
    int i;
    for (i = 0; i < 40; i++) {
        char w[16];
        snprintf(w, sizeof w, " _sym%d", i);
        strcat(src, w);
    }
    strcat(src, "\n");
    CHECK(ms_parse(src, strlen(src), &s, err, sizeof err) == 0, "a 40-symbol line parses (%s)", err);
    if (s.n == 1) {
        CHECK(s.stmts[0].kind == MS_WEAK_DEF && s.stmts[0].op == MS_ANNOUNCE,
              "kind/op are weak-def announce");
        CHECK(s.stmts[0].argc == 40, "argc is 40 (got %d)", s.stmts[0].argc);
        if (s.stmts[0].argc == 40) {
            CHECK(strcmp(s.stmts[0].argv[0], "_sym0") == 0, "argv[0] is the first symbol");
            CHECK(strcmp(s.stmts[0].argv[39], "_sym39") == 0, "argv[39] is the last symbol");
        }
        CHECK(s.stmts[0].a != NULL && strcmp(s.stmts[0].a, "_sym0") == 0, "a is still the first operand");
    } else CHECK(0, "one statement (got %d)", s.n);
    ms_free(&s);
}

static void test_list_statement_needs_one(void) {
    static const char src[] = "weak-def announce\n";
    ms_script s; char err[256] = {0};
    CHECK(ms_parse(src, sizeof src - 1, &s, err, sizeof err) == -1, "no operand refused");
    CHECK(strstr(err, "takes one or more arguments") != NULL, "says so (got: %s)", err);
    CHECK(strstr(err, "(got 0)") != NULL, "names the count (got: %s)", err);
}

static void test_fixed_arity_row_with_many_fields_reports_arity(void) {
    char src[512] = "dylib replace";
    ms_script s; char err[256] = {0};
    int i;
    for (i = 0; i < 18; i++) strcat(src, " x");
    strcat(src, "\n");
    CHECK(ms_parse(src, strlen(src), &s, err, sizeof err) == -1, "20 fields refused");
    CHECK(strstr(err, "takes 2 arguments") != NULL, "names arity (got: %s)", err);
    CHECK(strstr(err, "too many fields") == NULL, "not the overflow message (got: %s)", err);
}

/* The FIRST error in source order must be reported, not whichever kind of
 * mistake (syntax vs. semantic) some earlier pass happened to notice first.
 * Line 2 here is a semantic error (unknown statement); line 4 is a syntax
 * error (unterminated quote). */
static void test_first_error_reported_is_earliest_in_line_order(void) {
    static const char src[] =
        "dylib delete /x\n"
        "frobnicate x\n"
        "\n"
        "dylib delete 'unterminated\n";
    ms_script s; char err[256] = {0};
    CHECK(ms_parse(src, sizeof src - 1, &s, err, sizeof err) == -1, "refused");
    CHECK(strstr(err, "line 2") != NULL,
          "names the earlier (semantic) error's line, not the later (syntax) one (got: %s)", err);
}

/* Walks ms_table_row directly, and each row round-trips through an actual
 * ms_parse. tests/cli_test.sh separately counts --capabilities' own
 * "statement " lines; together the two catch the generator
 * (cli/drydock-macho-rewrite.c's loop over ms_table_row) and the table itself going out
 * of step with each other -- a dropped, extra, or duplicated line on either
 * side. */
static void test_capabilities_table_round_trips(void) {
    int i, n_rows = 0;
    const char *kind, *op, *flag;
    int nargs;
    unsigned modes, disturbs;
    for (i = 0; ms_table_row(i, &kind, &op, &nargs, &flag, &modes, &disturbs); i++) {
        char line[256];
        const char *a = "x";
        const char *b = "y";
        const char *c = "z";
        /* Every value/KIND gate ms_parse enforces is a separate check from
         * arity, so a dummy operand has to satisfy it too, or this row
         * would be refused for a reason that has nothing to do with what
         * this test is proving. */
        if (strcmp(kind, "load-command") == 0 && strcmp(op, "delete") == 0) a = "uuid";
        else if (strcmp(kind, "minos") == 0) a = "10.9";
        else if (strcmp(kind, "swift-abi") == 0) a = "legacy";
        else if (strcmp(kind, "fixups") == 0) a = "classic";
        else if (strcmp(kind, "objc-methods") == 0) a = "absolute";
        else if (strcmp(kind, "uuid") == 0) a = "stamped";
        else if (strcmp(kind, "dylib") == 0 && strcmp(op, "retype") == 0) b = "weak";

        if (nargs == MS_ONE_OR_MORE)
            snprintf(line, sizeof line, "%s %s %s %s\n", kind, op, a, b);
        else if (nargs == 3)
            snprintf(line, sizeof line, "%s %s %s %s %s\n", kind, op, a, b, c);
        else if (nargs == 2)
            snprintf(line, sizeof line, "%s %s %s %s\n", kind, op, a, b);
        else if (nargs == 1)
            snprintf(line, sizeof line, "%s %s %s\n", kind, op, a);
        else
            snprintf(line, sizeof line, "%s %s\n", kind, op);

        {
            ms_script s; char err[256] = {0};
            int r = ms_parse(line, strlen(line), &s, err, sizeof err);
            CHECK(r == 0, "table row '%s %s' parses (%s)", kind, op, err);
            if (r == 0) {
                CHECK(s.n == 1, "table row '%s %s' yields one statement (got %d)", kind, op, s.n);
                if (s.n == 1) {
                    CHECK(strcmp(ms_kind_name(s.stmts[0].kind), kind) == 0,
                          "table row '%s %s': kind round-trips", kind, op);
                    CHECK(strcmp(ms_op_name(s.stmts[0].op), op) == 0,
                          "table row '%s %s': op round-trips", kind, op);
                }
                ms_free(&s);
            }
        }
        n_rows++;
    }
    CHECK(n_rows == 27, "the statement table has 27 rows (got %d)", n_rows);
}

/* One assertion per MS_TABLE row. Each mask below was read out of
 * the code that implements the operation, not reasoned from the operation's
 * name, and is pinned here because a regression would be SILENT otherwise:
 * "disturbs nothing" is a plausible-looking answer for every row, and a row
 * that wrongly says it repairs nothing switches off the follow-up work and
 * the checks that consult this column. What a user loses when one of these
 * moves is a repair or a verification that used to run on their binary. */
static void test_disturbs_matches_the_spec_table(void) {
    /* A rename writes only the fixed-width segname/sectname fields
     * (mseg_rename_lc, src/segname.c:16-36): no command changes size, no
     * offset moves. */
    CHECK(ms_disturbs(MS_SEGMENT, MS_RENAME) == MREL_NONE,
          "segment rename disturbs nothing; a rename-only run needs no repair");
    /* One tag bit per Objective-C class record (src/swift_retag.h): no load
     * command, no offset, no ordinal. */
    CHECK(ms_disturbs(MS_SWIFT_ABI, MS_SET) == MREL_NONE,
          "swift-abi set disturbs nothing; retagging moves no reference");

    /* reexport is an in-place promotion of LC_LOAD_DYLIB to LC_REEXPORT_DYLIB
     * (src/rewrite.h:20-21; the in-place-ness is in the code, not the header --
     * src/rewrite.c:360-364 sets ndc->cmd on the command already copied at its
     * own position, keeping the cmdsize it arrived with). Both kinds carry
     * ordinals (mo_is_ordinal_lc, src/ordinals.c:11-14), so membership, order
     * and length of the subsequence are all unchanged. */
    CHECK(ms_disturbs(MS_DYLIB, MS_REEXPORT) == MREL_NONE,
          "dylib reexport disturbs nothing; promoting a command in place moves no ordinal");

    /* retype rewrites only a dylib_command's `cmd` field in place, among the
     * four kinds mo_is_ordinal_lc counts (LC_LOAD_DYLIB, LC_LOAD_WEAK_DYLIB,
     * LC_REEXPORT_DYLIB, LC_LOAD_UPWARD_DYLIB -- see src/ordinals.h). All
     * four share the same dylib_command layout, so swapping among them
     * changes neither cmdsize nor which commands carry an ordinal: same
     * reasoning as reexport, one step more general. */
    CHECK(ms_disturbs(MS_DYLIB, MS_RETYPE) == MREL_NONE,
          "dylib retype disturbs nothing; swapping a command's kind in place moves no ordinal");

    /* append lands LAST (src/rewrite.h:48), taking the highest ordinal, so no
     * existing ordinal moves -- only the command region grows. */
    CHECK(ms_disturbs(MS_DYLIB, MS_APPEND) == MREL_HEADER_PAD,
          "dylib append disturbs the header pad only; it takes the highest ordinal");
    CHECK(ms_disturbs(MS_DYLIB, MS_REPLACE) == MREL_HEADER_PAD,
          "dylib replace keeps its position and ordinal; only a longer path costs pad");

    /* insert lands FIRST (src/rewrite.h:50) and inserted dylibs become
     * ordinals 1..n (src/rewrite.h:44), shifting every existing one; delete
     * removes a member and renumbers every survivor after it. */
    CHECK(ms_disturbs(MS_DYLIB, MS_INSERT) == (MREL_ORDINAL | MREL_HEADER_PAD),
          "dylib insert disturbs ordinals and the pad; without the ordinal bit, bound symbols go stale");
    CHECK(ms_disturbs(MS_DYLIB, MS_DELETE) == (MREL_ORDINAL | MREL_HEADER_PAD),
          "dylib delete disturbs ordinals and the pad; without the ordinal bit, bound symbols go stale");

    /* All four rpath operations, spelled out: LC_RPATH is absent from
     * mo_is_ordinal_lc's four kinds (src/ordinals.c:11-14), so only the
     * command count changes. One assertion per MS_TABLE row, because the
     * tripwire demands a mask per row and "the other three are like this one"
     * is not an assertion. */
    CHECK(ms_disturbs(MS_RPATH, MS_APPEND) == MREL_HEADER_PAD,
          "rpath append: rpath commands carry no ordinal, so only the pad moves");
    CHECK(ms_disturbs(MS_RPATH, MS_INSERT) == MREL_HEADER_PAD,
          "rpath insert: searched FIRST, but still carries no ordinal");
    CHECK(ms_disturbs(MS_RPATH, MS_REPLACE) == MREL_HEADER_PAD,
          "rpath replace: only a longer path costs pad");
    CHECK(ms_disturbs(MS_RPATH, MS_DELETE) == MREL_HEADER_PAD,
          "rpath delete: frees pad, shifts no ordinal");

    /* The five strippable kinds (LC_STRIP_KINDS, src/lc_kinds.c:11-17) are
     * none of mo_is_ordinal_lc's four, and their payload bytes stay where
     * they are, so the pad is the whole of it. */
    CHECK(ms_disturbs(MS_LOAD_COMMAND, MS_DELETE) == MREL_HEADER_PAD,
          "load-command delete frees pad and moves no section offset");

    /* THREE bits, not two. src/declassify.h:32-37: the conversion strips
     * LC_DYLD_EXPORTS_TRIE, LC_DYLD_CHAINED_FIXUPS and every LC_BUILD_VERSION,
     * then adds a 48-byte LC_DYLD_INFO_ONLY -- which is "frees pad" and
     * "appends a command", the same two reasons load-command delete and
     * minos at-most earn MREL_HEADER_PAD -- while rebuilding the rebase and
     * bind streams (base-relative content) and extending __LINKEDIT. Leaving
     * the pad bit off made the design's own table internally inconsistent, and
     * the bit is load-bearing: disturbing the pad is exactly the condition
     * under which a header grow becomes possible. */
    CHECK(ms_disturbs(MS_FIXUPS, MS_SET) ==
              (MREL_FILE_OFF | MREL_BASE_REL | MREL_HEADER_PAD),
          "fixups set classic rebuilds __LINKEDIT, re-bases, and costs pad");

    /* target 10.9 declares MREL_NONE, meaning "nothing OF ITS OWN". It is an
     * MS_TABLE row, not an ms_script field like allow-unmatched, so the tripwire
     * demands a mask -- and no static mask can describe it, because it expands
     * at run time against the image in front of it (me_expand_10_9,
     * src/edit.c). Each derived statement is one of the rows above and
     * declares its own mask, so the union is computed from what actually ran.
     * A bare 0 here would read as an unreviewed default, which is what the
     * tripwire exists to prevent. */
    CHECK(ms_disturbs(MS_TARGET, MS_PROFILE_10_9) == MREL_NONE,
          "target 10.9 disturbs nothing of its own; its expansion declares its own");

    /* A redirect rewrites ordinal opcodes and n_desc in place, which moves no
     * load command, no ordinal and no base-relative value -- but a bind stream
     * that outgrows its slot moves to the end of __LINKEDIT, which extends
     * over it (src/redirect.h), the same reason fixups set classic earns the
     * bit. */
    CHECK(ms_disturbs(MS_IMPORT, MS_REDIRECT) == MREL_FILE_OFF,
          "import redirect can move the bind stream within __LINKEDIT, and nothing else");

    CHECK(ms_disturbs(MS_MINOS, MS_AT_MOST) == MREL_HEADER_PAD,
          "minos at-most removes build-versions and may append a version-min: the pad");
    CHECK(ms_disturbs(MS_MINOS, MS_IF_ABSENT) == MREL_HEADER_PAD,
          "minos if-absent does the same, so it costs the same");

    /* The conversion adds no load command and moves no vm address below
     * __LINKEDIT, so neither the pad nor a base-relative value; it inserts
     * bytes where __LINKEDIT began, which moves every __LINKEDIT offset. */
    CHECK(ms_disturbs(MS_OBJC_METHODS, MS_SET) == MREL_FILE_OFF,
          "objc-methods set absolute moves __LINKEDIT's offsets, and nothing else");

    /* The rename appends to the string table, which is the file's tail, and
     * repoints n_strx: no offset another structure records moves. */
    CHECK(ms_disturbs(MS_SYMBOL, MS_RENAME) == MREL_NONE,
          "symbol rename moves no offset another structure records; the string table is the file tail");

    /* The stamp rewrites LC_UUID's 16 bytes where they lie: no load command
     * changes size, and nothing moves. */
    CHECK(ms_disturbs(MS_UUID, MS_SET) == MREL_NONE,
          "uuid set stamped overwrites LC_UUID in place, and disturbs nothing");

    /* The replace rewrites relocations and nlists where they lie and zeroes
     * the freed nlist: the file's size and every offset stay put. */
    CHECK(ms_disturbs(MS_VNODEOP, MS_REPLACE) == MREL_NONE,
          "vnodeop replace rewrites the symbol and relocation tables in place, and disturbs nothing");

    CHECK(ms_disturbs(MS_WEAK_DEF, MS_ANNOUNCE) == MREL_FILE_OFF,
          "weak-def announce grows the weak-bind stream, which moves the bytes after it");
    CHECK(ms_disturbs(MS_WEAK_DEF, MS_ANNOUNCE_COLLIDING) == MREL_FILE_OFF,
          "weak-def announce-colliding writes the weak-bind stream, as announce does");

    CHECK(ms_disturbs(MS_IMPORT, MS_WEAKEN) == MREL_FILE_OFF,
          "import weaken can move the bind stream within __LINKEDIT, and nothing else");

    CHECK(ms_disturbs(MS_IMPORT, MS_FLATTEN) == MREL_FILE_OFF,
          "import flatten can move the bind stream within __LINKEDIT, and nothing else");
}

static void test_uuid_set_takes_only_stamped(void) {
    ms_script s; char err[256] = {0};
    const char *ok = "uuid set stamped\n";
    CHECK(ms_parse(ok, strlen(ok), &s, err, sizeof err) == 0, "uuid set stamped rejected: %s", err);
    CHECK(s.n == 1 && s.stmts[0].kind == MS_UUID && s.stmts[0].op == MS_SET &&
          strcmp(s.stmts[0].a, "stamped") == 0, "uuid set stamped: wrong kind, op or operand");
    ms_free(&s);

    const char *other = "uuid set random\n";
    err[0] = 0;
    CHECK(ms_parse(other, strlen(other), &s, err, sizeof err) == -1 &&
          strstr(err, "uuid set accepts only 'stamped' (got 'random')") != NULL,
          "uuid set random: %s", err);

    const char *two = "uuid set stamped\nuuid set stamped\n";
    err[0] = 0;
    CHECK(ms_parse(two, strlen(two), &s, err, sizeof err) == -1 &&
          strstr(err, "line 2") != NULL && strstr(err, "one uuid set stamped per script") != NULL,
          "a second uuid set stamped: %s", err);
}

static void test_symbol_rename_refuses_an_empty_name(void) {
    ms_script s; char err[256] = {0};
    const char *ok = "symbol rename _foo _impl_foo\n";
    CHECK(ms_parse(ok, strlen(ok), &s, err, sizeof err) == 0 && s.n == 1 &&
          s.stmts[0].kind == MS_SYMBOL && strcmp(s.stmts[0].b, "_impl_foo") == 0,
          "symbol rename _foo _impl_foo rejected: %s", err);
    ms_free(&s);
    const char *bad[][2] = { { "symbol rename _foo ''\n", "NEW is empty" },
                             { "symbol rename \"\" _foo\n", "OLD is empty" },
                             { "symbol rename '' ''\n", "OLD is empty" } };
    for (size_t i = 0; i < sizeof bad / sizeof bad[0]; i++) {
        err[0] = 0;
        CHECK(ms_parse(bad[i][0], strlen(bad[i][0]), &s, err, sizeof err) == -1 &&
              strstr(err, bad[i][1]) != NULL, "%s: want \"%s\", got: %s", bad[i][0], bad[i][1], err);
    }
}

static void test_vnodeop_replace_parses(void) {
    ms_script s; char err[256] = {0};
    const char *ok = "vnodeop replace _vnop_renamex_desc _vnop_rename_desc\n";
    CHECK(ms_parse(ok, strlen(ok), &s, err, sizeof err) == 0 && s.n == 1 &&
          s.stmts[0].kind == MS_VNODEOP && s.stmts[0].op == MS_REPLACE &&
          strcmp(s.stmts[0].a, "_vnop_renamex_desc") == 0 && strcmp(s.stmts[0].b, "_vnop_rename_desc") == 0,
          "vnodeop replace _vnop_renamex_desc _vnop_rename_desc rejected: %s", err);
    ms_free(&s);
    CHECK(strcmp(ms_kind_name(MS_VNODEOP), "vnodeop") == 0, "ms_kind_name(MS_VNODEOP) is %s", ms_kind_name(MS_VNODEOP));
    const char *bad[][2] = { { "vnodeop replace _a ''\n", "vnodeop replace: NEW is empty" },
                             { "vnodeop replace '' _b\n", "vnodeop replace: OLD is empty" },
                             { "vnodeop replace _a _a\n", "vnodeop replace: OLD and NEW are both '_a'" },
                             { "vnodeop replace _a\n", "vnodeop replace takes 2 arguments (got 1)" },
                             { "vnodeop delete _a\n", "unknown statement 'vnodeop delete'" } };
    for (size_t i = 0; i < sizeof bad / sizeof bad[0]; i++) {
        err[0] = 0;
        CHECK(ms_parse(bad[i][0], strlen(bad[i][0]), &s, err, sizeof err) == -1 &&
              strstr(err, bad[i][1]) != NULL, "%s: want \"%s\", got: %s", bad[i][0], bad[i][1], err);
    }
}

static void test_vnodeop_wrap_parses(void) {
    ms_script s; char err[256] = {0};
    const char *ok = "vnodeop wrap _vnop_getattr_desc _w\nvnodeop wrap _vnop_lookup_desc _w\n"
                     "vnodeop wrap _vnop_getattr_desc _w2\n";
    CHECK(ms_parse(ok, strlen(ok), &s, err, sizeof err) == 0, "two vnodeop wrap lines rejected: %s", err);
    CHECK(s.n == 3 && s.stmts[0].kind == MS_VNODEOP && s.stmts[0].op == MS_WRAP &&
          strcmp(s.stmts[0].a, "_vnop_getattr_desc") == 0 && strcmp(s.stmts[0].b, "_w") == 0,
          "vnodeop wrap: wrong kind, op or operands");
    CHECK(strcmp(ms_op_name(MS_WRAP), "wrap") == 0, "ms_op_name(MS_WRAP) is %s", ms_op_name(MS_WRAP));
    ms_free(&s);
    CHECK(ms_disturbs(MS_VNODEOP, MS_WRAP) == (MREL_FILE_OFF | MREL_HEADER_PAD),
          "vnodeop wrap grows the load commands and __LINKEDIT's tables");
    const char *bad[][2] = { { "vnodeop wrap _a ''\n", "vnodeop wrap: SYMBOL is empty" },
                             { "vnodeop wrap '' _b\n", "vnodeop wrap: OP is empty" },
                             { "vnodeop wrap _a _a\n", "vnodeop wrap: OP and SYMBOL are both '_a'" },
                             { "vnodeop wrap _a _b\nvnodeop wrap _a _b\n", "vnodeop wrap: line 2 wraps _a with _b again (line 1)" },
                             { "vnodeop wrap _a _b\nvnodeop wrap _a _c\nvnodeop wrap _a _b\n",
                               "vnodeop wrap: line 3 wraps _a with _b again (line 1)" },
                             { "vnodeop wrap _a\n", "vnodeop wrap takes 2 arguments (got 1)" } };
    for (size_t i = 0; i < sizeof bad / sizeof bad[0]; i++) {
        err[0] = 0;
        CHECK(ms_parse(bad[i][0], strlen(bad[i][0]), &s, err, sizeof err) == -1 &&
              strstr(err, bad[i][1]) != NULL, "%s: want \"%s\", got: %s", bad[i][0], bad[i][1], err);
    }
}

static void test_objc_methods_set_takes_only_absolute(void) {
    ms_script s; char err[256] = {0};
    const char *ok = "objc-methods set absolute\n";
    CHECK(ms_parse(ok, strlen(ok), &s, err, sizeof err) == 0, "objc-methods set absolute rejected: %s", err);
    CHECK(s.n == 1 && s.stmts[0].kind == MS_OBJC_METHODS && s.stmts[0].op == MS_SET &&
          strcmp(s.stmts[0].a, "absolute") == 0, "objc-methods set absolute: wrong kind, op or operand");
    ms_free(&s);

    const char *rel = "objc-methods set relative\n";
    err[0] = 0;
    CHECK(ms_parse(rel, strlen(rel), &s, err, sizeof err) == -1 &&
          strstr(err, "objc-methods set accepts only 'absolute' (got 'relative')") != NULL,
          "objc-methods set relative: %s", err);

    const char *bare = "objc-methods set\n";
    err[0] = 0;
    CHECK(ms_parse(bare, strlen(bare), &s, err, sizeof err) == -1 &&
          strstr(err, "takes 1 argument (got 0)") != NULL, "objc-methods set with no value: %s", err);
}

static void test_import_redirect(void) {
    ms_script s; char err[256] = {0};
    const char *ok = "import redirect _getpid /usr/lib/libSystem.B.dylib /usr/local/lib/shim.dylib\n";
    CHECK(ms_parse(ok, strlen(ok), &s, err, sizeof err) == 0, "redirect rejected: %s", err);
    CHECK(s.n == 1 && s.stmts[0].kind == MS_IMPORT && s.stmts[0].op == MS_REDIRECT,
          "wrong kind/op");
    CHECK(s.n == 1 && strcmp(s.stmts[0].a, "_getpid") == 0 &&
          strcmp(s.stmts[0].b, "/usr/lib/libSystem.B.dylib") == 0 &&
          strcmp(s.stmts[0].c, "/usr/local/lib/shim.dylib") == 0,
          "operands are SYMBOL, FROM-LIB, TO-LIB in that order");
    ms_free(&s);

    const char *two = "import redirect _getpid /usr/lib/libSystem.B.dylib\n";
    err[0] = 0;
    CHECK(ms_parse(two, strlen(two), &s, err, sizeof err) == -1 &&
          strstr(err, "takes 3 arguments (got 2)") != NULL,
          "two operands refused for arity: %s", err);

    const char *same = "import redirect _getpid /usr/lib/libSystem.B.dylib /usr/lib/libSystem.B.dylib\n";
    err[0] = 0;
    CHECK(ms_parse(same, strlen(same), &s, err, sizeof err) == -1 &&
          strstr(err, "FROM-LIB and TO-LIB are both") != NULL,
          "the same library twice is refused: %s", err);
}

static void test_every_row_declares_its_disturbs(void) {
    /* "Nothing" is a real and common answer -- several rows -- so it must be
     * SPELLED. MS_TABLE_ROWS makes omitting it a compile error (a macro
     * invoked with eight arguments instead of nine), which is the enforcement;
     * this is the second, weaker half, and it catches the one path the macro
     * cannot: a row appended to the array initializer by hand, AROUND the
     * macro, whose disturbs column would then be a zero nobody chose. Such a
     * row would silently opt its operation out of every repair and every check
     * derived from this column. */
    int i = 0;
    const char *k, *o, *f;
    int n;
    unsigned modes, d;
    while (ms_table_row(i, &k, &o, &n, &f, &modes, &d)) {
        CHECK(ms_row_disturbs_declared(i),
              "row %d (%s %s) declares its disturbs explicitly; a defaulted zero would skip its repairs",
              i, k, o);
        i++;
    }
    CHECK(i > 0, "the operation table is not empty");
}

static void test_an_unknown_operation_disturbs_everything(void) {
    /* A kind/op pair with no row answers "everything", never "nothing": a
     * caller asking about an operation this table has never heard of must run
     * its checks, not skip them. Answering 0 here would make a missing row --
     * the exact mistake the tripwire is about -- invisible at the other end
     * too. */
    CHECK(ms_disturbs(MS_SEGMENT, MS_REEXPORT) == ~0u,
          "an operation with no row disturbs everything, so its checks still run");
}

static void test_arch_directive_names_rows(void) {
    static const char src[] = "arch x86_64\narch arm64\narch x86_64\nload-command delete uuid\n";
    ms_script s; char err[256] = {0};
    CHECK(ms_parse(src, sizeof src - 1, &s, err, sizeof err) == 0, "arch: parses (%s)", err);
    CHECK(s.arch_mask == ((1u << ma_lookup("x86_64")) | (1u << ma_lookup("arm64"))),
          "arch: the mask names x86_64 and arm64, a repeat harmlessly (got 0x%x)", s.arch_mask);
    CHECK(s.n == 1, "arch: directives are not statements (got %d)", s.n);
    ms_free(&s);
}

static void test_no_arch_directive_is_an_empty_mask(void) {
    static const char src[] = "load-command delete uuid\n";
    ms_script s; char err[256] = {0};
    CHECK(ms_parse(src, sizeof src - 1, &s, err, sizeof err) == 0, "no arch: parses (%s)", err);
    CHECK(s.arch_mask == 0, "no arch: the mask is empty (got 0x%x)", s.arch_mask);
    ms_free(&s);
}

static void test_arch_directive_errors(void) {
    ms_script s; char err[256];
    static const char bad1[] = "arch amd64\n";
    err[0] = 0;
    CHECK(ms_parse(bad1, sizeof bad1 - 1, &s, err, sizeof err) == -1, "arch amd64 is refused");
    CHECK(strstr(err, "line 1") && strstr(err, "amd64") && strstr(err, "x86_64, x86_64h"),
          "and names the line, the name, and what is accepted (got: %s)", err);
    static const char bad2[] = "arch\n";
    CHECK(ms_parse(bad2, sizeof bad2 - 1, &s, err, sizeof err) == -1, "arch with no name is refused");
    static const char bad3[] = "arch x86_64 arm64\n";
    CHECK(ms_parse(bad3, sizeof bad3 - 1, &s, err, sizeof err) == -1, "arch with two names is refused");
    static const char bad4[] = "load-command delete uuid\narch x86_64\n";
    CHECK(ms_parse(bad4, sizeof bad4 - 1, &s, err, sizeof err) == -1,
          "arch after an operation is refused");
    CHECK(strstr(err, "line 2") != NULL, "and names line 2 (got: %s)", err);
}

static void test_target_parses_and_is_positional(void) {
    static const char src[] = "allow-unmatched\ntarget 10.9\nload-command delete uuid\n";
    ms_script s; char err[256] = {0};
    CHECK(ms_parse(src, sizeof src - 1, &s, err, sizeof err) == 0, "parses (%s)", err);
    /* target IS a statement -- it occupies a position, because the expansion
     * lands where it is written and position changes what later statements
     * can do (fixups set classic rewrites __LINKEDIT, moving the header pad
     * available to every dylib replace after it). */
    CHECK(s.n == 2, "target occupies a statement slot (got n=%d)", s.n);
    CHECK(s.stmts[0].kind == MS_TARGET, "and it is the first of the two");
    CHECK(s.stmts[0].a == NULL && s.stmts[0].b == NULL,
          "the profile is the statement's op, not an operand");
    CHECK(strcmp(ms_kind_name(s.stmts[0].kind), "target") == 0 &&
          strcmp(ms_op_name(s.stmts[0].op), "10.9") == 0,
          "and both halves name themselves back (got '%s %s')",
          ms_kind_name(s.stmts[0].kind), ms_op_name(s.stmts[0].op));
    ms_free(&s);
}

static void test_two_targets_is_a_parse_error(void) {
    static const char src[] = "target 10.9\ntarget 10.9\n";
    ms_script s; char err[256] = {0};
    CHECK(ms_parse(src, sizeof src - 1, &s, err, sizeof err) == -1, "a second target is refused");
    CHECK(strstr(err, "line 2") != NULL, "and names the line (got: %s)", err);
}

static void test_unknown_target_is_refused_not_guessed(void) {
    static const char src[] = "target 10.10\n";
    ms_script s; char err[256] = {0};
    CHECK(ms_parse(src, sizeof src - 1, &s, err, sizeof err) == -1,
          "an unknown target errors rather than silently doing 10.9's work");
    CHECK(strstr(err, "10.10") != NULL && strstr(err, "10.9") != NULL,
          "and names both what was asked for and what this build knows (got: %s)", err);
    static const char bare[] = "target\n";
    err[0] = 0;
    CHECK(ms_parse(bare, sizeof bare - 1, &s, err, sizeof err) == -1,
          "and a target naming no profile at all is refused too");
    CHECK(strstr(err, "target") != NULL,
          "as a target, not as an unknown statement (got: %s)", err);
}

/* A directive describes the whole run, so it must precede every operation --
 * and `target` is an operation for that purpose. */
static void test_a_directive_after_target_is_an_error(void) {
    static const char src[] = "target 10.9\nallow-unmatched\n";
    ms_script s; char err[256] = {0};
    CHECK(ms_parse(src, sizeof src - 1, &s, err, sizeof err) == -1,
          "allow-unmatched after target is refused");
    CHECK(strstr(err, "line 2") != NULL, "and names line 2 (got: %s)", err);
}

static void test_dylib_retype(void) {
    ms_script s; char err[256] = {0};
    const char *ok = "dylib retype /usr/lib/libfoo.dylib weak\n";
    CHECK(ms_parse(ok, strlen(ok), &s, err, sizeof err) == 0,
          "retype rejected: %s", err);
    CHECK(s.n == 1, "wanted 1 statement, got %d", s.n);
    CHECK(s.stmts[0].kind == MS_DYLIB && s.stmts[0].op == MS_RETYPE,
          "wrong kind/op");
    CHECK(strcmp(s.stmts[0].a, "/usr/lib/libfoo.dylib") == 0, "wrong path");
    CHECK(strcmp(s.stmts[0].b, "weak") == 0, "wrong kind operand");
    ms_free(&s);

    /* Each of the four is accepted. */
    const char *kinds[] = { "load", "weak", "reexport", "upward" };
    for (size_t i = 0; i < 4; i++) {
        char line[128];
        snprintf(line, sizeof line, "dylib retype /x %s\n", kinds[i]);
        err[0] = 0;
        CHECK(ms_parse(line, strlen(line), &s, err, sizeof err) == 0,
              "%s rejected: %s", kinds[i], err);
        ms_free(&s);
    }

    /* lazy is refused BY NAME, and the message says why -- not just that it
     * was refused, but the actual reason (the ordinal sequence question is
     * unsettled for LC_LAZY_LOAD_DYLIB), so a message gutted down to just
     * "line 1: lazy" still fails this. */
    const char *lazy = "dylib retype /x lazy\n";
    err[0] = 0;
    CHECK(ms_parse(lazy, strlen(lazy), &s, err, sizeof err) == -1,
          "lazy was accepted");
    CHECK(strstr(err, "lazy") != NULL, "message does not name lazy: %s", err);
    CHECK(strstr(err, "line 1") != NULL, "message does not name the line: %s", err);
    CHECK(strstr(err, "ordinal") != NULL && strstr(err, "LC_LAZY_LOAD_DYLIB") != NULL,
          "message does not give the reason (ordinal sequence, LC_LAZY_LOAD_DYLIB): %s", err);

    /* An unknown kind is refused and the message lists ALL FOUR accepted
     * names, not just one -- a message truncated to "...accepted: upward"
     * still names upward, so every name is checked individually. */
    const char *bogus = "dylib retype /x sideways\n";
    err[0] = 0;
    CHECK(ms_parse(bogus, strlen(bogus), &s, err, sizeof err) == -1,
          "unknown kind accepted");
    CHECK(strstr(err, "load") != NULL, "message does not list 'load': %s", err);
    CHECK(strstr(err, "weak") != NULL, "message does not list 'weak': %s", err);
    CHECK(strstr(err, "reexport") != NULL, "message does not list 'reexport': %s", err);
    CHECK(strstr(err, "upward") != NULL, "message does not list 'upward': %s", err);

    /* More than one invalid spelling is refused, so a validation that
     * special-cased only "lazy" and "sideways" cannot pass: an empty operand,
     * and a wrong-case one -- mo_kind_from_name is case-sensitive by design,
     * so "LOAD" is not "load". */
    const char *invalid_lines[] = {
        "dylib retype /x ''\n",   /* empty operand, quoted so it is still one field */
        "dylib retype /x LOAD\n", /* wrong case: mo_kind_from_name is case-sensitive */
        "dylib retype /x Weak\n",
        "dylib retype /x LAZY\n",
    };
    for (size_t i = 0; i < sizeof invalid_lines / sizeof invalid_lines[0]; i++) {
        err[0] = 0;
        CHECK(ms_parse(invalid_lines[i], strlen(invalid_lines[i]), &s, err, sizeof err) == -1,
              "invalid kind line '%s' accepted", invalid_lines[i]);
    }

    /* Arity is two. */
    const char *short_form = "dylib retype /x\n";
    err[0] = 0;
    CHECK(ms_parse(short_form, strlen(short_form), &s, err, sizeof err) == -1,
          "one-operand retype accepted");

    /* rpath has no retype: it bears no cmd kind to change. */
    const char *rp = "rpath retype /x weak\n";
    err[0] = 0;
    CHECK(ms_parse(rp, strlen(rp), &s, err, sizeof err) == -1,
          "rpath retype accepted");
}

static void test_minos_at_most_and_if_absent_take_a_version(void) {
    static const char *ops[] = { "at-most", "if-absent" };
    const int op_enum[] = { MS_AT_MOST, MS_IF_ABSENT };
    static const char *good[] = { "10.9", "10.12", "10.9.5", "11", "65535.255.255", "0.0" };
    static const uint32_t packed[] = { 0x000A0900, 0x000A0C00, 0x000A0905, 0x000B0000,
                                       0xFFFFFFFF, 0 };
    static const uint32_t mask[] = { 0xFFFFFF00, 0xFFFFFF00, 0xFFFFFFFF, 0xFFFF0000,
                                     0xFFFFFFFF, 0xFFFFFF00 };
    static const char *bad[] = { "", "10.", ".9", "10..9", "10.9.5.1", "10.256",
                                 "65536", "-10.9", "+10", "10.9a", "ten", "10.9.256" };
    size_t o, i;
    for (o = 0; o < 2; o++) {
        for (i = 0; i < sizeof good / sizeof *good; i++) {
            char line[64], err[256] = {0};
            ms_script s;
            snprintf(line, sizeof line, "minos %s %s\n", ops[o], good[i]);
            CHECK(ms_parse(line, strlen(line), &s, err, sizeof err) == 0,
                  "minos %s %s parses (%s)", ops[o], good[i], err);
            if (s.n == 1)
                CHECK(s.stmts[0].kind == MS_MINOS && s.stmts[0].op == op_enum[o] &&
                      strcmp(s.stmts[0].a, good[i]) == 0,
                      "minos %s %s is one MS_MINOS statement carrying its operand", ops[o], good[i]);
            ms_free(&s);
        }
        for (i = 0; i < sizeof bad / sizeof *bad; i++) {
            char line[64], err[256] = {0};
            ms_script s;
            snprintf(line, sizeof line, "minos %s '%s'\n", ops[o], bad[i]);
            CHECK(ms_parse(line, strlen(line), &s, err, sizeof err) == -1 &&
                  strstr(err, "line 1") && strstr(err, "not a version") && strstr(err, ops[o]),
                  "minos %s '%s' is refused as not a version (got: %s)", ops[o], bad[i], err);
        }
    }
    for (i = 0; i < sizeof good / sizeof *good; i++) {
        uint32_t v = 1, m = 1;
        CHECK(ms_parse_version(good[i], &v, &m) == 0 && v == packed[i] && m == mask[i],
              "%s packs to 0x%08x with mask 0x%08x (got 0x%08x, 0x%08x)",
              good[i], packed[i], mask[i], v, m);
    }
    {
        uint32_t v = 0;
        CHECK(ms_parse_version("10.9", &v, NULL) == 0 && v == 0x000A0900,
              "a NULL mask is allowed");
    }
}

static void test_retired_minimum_statements_are_unknown(void) {
    static const char *lines[] = { "version-min set 10.9\n", "minos set 10.9\n",
                                   "minos at-mots 10.9\n" };
    static const char *said[] = { "line 1: unknown statement 'version-min set'",
                                  "line 1: unknown statement 'minos set'",
                                  "line 1: unknown statement 'minos at-mots'" };
    for (size_t i = 0; i < sizeof lines / sizeof *lines; i++) {
        ms_script s; char err[256] = {0};
        CHECK(ms_parse(lines[i], strlen(lines[i]), &s, err, sizeof err) == -1 &&
              strcmp(err, said[i]) == 0,
              "%s is refused as %s, with no message of its own (got: %s)", lines[i], said[i], err);
    }
}

/* A header grow that raises a dylib deletes its LC_SEGMENT_SPLIT_INFO, and
 * src/rewrite.c rebuilds the load commands after a grow expecting the same
 * statements to match them: so no statement may name that command. */
static void test_no_statement_names_split_info(void) {
    uint32_t cmd = 0;
    CHECK(lc_kind_by_name("uuid", &cmd) == 0 && cmd == LC_UUID,
          "load-command kinds: uuid names LC_UUID (got %#x)", cmd);
    for (size_t i = 0; i < LC_STRIP_KINDS_COUNT; i++)
        CHECK(LC_STRIP_KINDS[i].cmd != LC_SEGMENT_SPLIT_INFO,
              "load-command delete %s names LC_SEGMENT_SPLIT_INFO, which a grow may drop",
              LC_STRIP_KINDS[i].name);
}

int main(void) {
    test_plain_fields();
    test_blank_and_comment();
    test_mt_quote_shapes();
    test_double_quotes_and_backslash();
    test_unterminated_quote_is_an_error();
    test_trailing_backslash_is_an_error();
    test_too_many_fields_is_an_error();
    test_parses_the_production_script();
    test_directives_set_flags_and_are_not_statements();
    test_a_directive_after_an_operation_is_an_error();
    test_unknown_statement_and_wrong_arity();
    test_no_operation_cap();
    test_error_message_quoting_survives_the_free();
    test_embedded_nul_is_refused();
    test_crlf_is_refused();
    test_repeated_directive_is_accepted();
    test_directive_with_operand_is_refused();
    test_allow_grow_is_an_unknown_statement();
    test_fatal_warnings_is_an_unknown_statement();
    test_a_bare_script_does_not_allow_unmatched();
    test_final_line_without_newline_parses();
    test_blank_and_comment_lines_dont_shift_line_numbers();
    test_swift_abi_value_refusal();
    test_fixups_value_refusal();
    test_kind_and_op_names();
    test_extra_fields_report_arity_not_overflow();
    test_list_statement_takes_forty_operands();
    test_list_statement_needs_one();
    test_fixed_arity_row_with_many_fields_reports_arity();
    test_first_error_reported_is_earliest_in_line_order();
    test_capabilities_table_round_trips();
    test_disturbs_matches_the_spec_table();
    test_every_row_declares_its_disturbs();
    test_an_unknown_operation_disturbs_everything();
    test_arch_directive_names_rows();
    test_no_arch_directive_is_an_empty_mask();
    test_arch_directive_errors();
    test_target_parses_and_is_positional();
    test_two_targets_is_a_parse_error();
    test_unknown_target_is_refused_not_guessed();
    test_a_directive_after_target_is_an_error();
    test_dylib_retype();
    test_import_redirect();
    test_minos_at_most_and_if_absent_take_a_version();
    test_retired_minimum_statements_are_unknown();
    test_symbol_rename_refuses_an_empty_name();
    test_vnodeop_replace_parses();
    test_vnodeop_wrap_parses();
    test_objc_methods_set_takes_only_absolute();
    test_uuid_set_takes_only_stamped();
    test_no_statement_names_split_info();
    printf("script_test: %d failure(s)\n", fails);
    return fails ? 1 : 0;
}
