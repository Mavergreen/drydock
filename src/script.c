#include "script.h"
#include "arch_names.h"
#include "lc_kinds.h"
#include "ordinals.h"
#include "relations.h"
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int ms_err(char *err, size_t errsz, const char *msg) {
    if (err && errsz) snprintf(err, errsz, "%s", msg);
    return -1;
}

int ms_split(char *line, char **argv, int max, char *err, size_t errsz) {
    char *r = line;              /* read cursor */
    int   n = 0;
    for (;;) {
        while (*r == ' ' || *r == '\t') r++;
        if (*r == '\0' || *r == '#') break;   /* end of line, or a comment */
        if (n >= max) return ms_err(err, errsz, "too many fields on one line");

        char *w = r;             /* write cursor: always <= r, so in place */
        argv[n++] = w;
        while (*r && *r != ' ' && *r != '\t') {
            if (*r == '\'') {
                r++;
                while (*r != '\'') {
                    if (*r == '\0') return ms_err(err, errsz, "unterminated '");
                    *w++ = *r++;
                }
                r++;
            } else if (*r == '"') {
                r++;
                while (*r != '"') {
                    if (*r == '\0') return ms_err(err, errsz, "unterminated \"");
                    if (*r == '\\' && (r[1] == '"' || r[1] == '\\' ||
                                       r[1] == '$' || r[1] == '`')) r++;
                    *w++ = *r++;
                }
                r++;
            } else if (*r == '\\') {
                if (r[1] == '\0') return ms_err(err, errsz, "trailing backslash");
                r++;
                *w++ = *r++;
            } else {
                *w++ = *r++;
            }
        }
        /* r now points at the separator or the NUL. Capture it before the
         * terminator overwrites it -- w can equal r when nothing was
         * unquoted, and then *w = '\0' would clobber what we are about to
         * read. */
        char sep = *r;
        *w = '\0';
        if (sep == '\0') break;
        r++;
    }
    return n;
}

/* The operation table -- ONE table, for statements and for the `dylib` and
 * `rpath` verbs alike. Data, not a strcmp chain, because --capabilities is
 * GENERATED from these rows rather than maintained beside them: this repo has
 * already had a defect from two such lists disagreeing, and the second list
 * was cli/drydock-macho-rewrite.c's own DYLIB_OPS, which is what this table absorbed.
 * Adding an operation here is the whole of adding an operation -- to both
 * front-ends, to what --capabilities advertises, and (the disturbs column) to
 * what a run of it is known to invalidate. Every row is a "<kind> <op>" the
 * language accepts.
 *
 * The `target 10.9` row's second field is a PROFILE name, not a
 * verb. It sits in the op column because that is what makes the profile part
 * of this one table: an unknown profile is refused by the same lookup that
 * refuses an unknown op, `target 10.9 extra` by the same arity check, and
 * --capabilities advertises which profiles this build knows without a second
 * list to keep in step with this one. Adding `target 10.10` one day is one
 * row here and one case in src/edit.c's expansion. */
/* Every row is written through this macro, whose arguments are, in order:
 *
 *   KIND  KENUM  OP  OENUM  NARGS  FLAG  MODES  OPS_ORD  DISTURBS
 *
 * FLAG/MODES are the verb spelling of the same operation and which verbs
 * offer it (cli/drydock-macho-rewrite.c's `dylib` and `rpath` parse their operations out
 * of this table, so a verb and a statement cannot accept different things);
 * NULL/0 for a row no verb offers. OPS_ORD is that row's position in
 * --capabilities' "ops=" list, which is frozen interface text in an order
 * that disagrees with this table's row order -- itself the equally frozen
 * order of the "statement " lines -- so one of the two needs an explicit key
 * and this is it (unused, 0, where FLAG is NULL).
 *
 * DISTURBS IS WHY THIS IS A MACRO AND NOT A BRACED INITIALIZER. A row added
 * without a disturbs mask invokes MS_ROW with eight arguments instead of
 * nine, which is a COMPILE ERROR ("macro requires 9 arguments, but only 8
 * given") -- not a test failure found later, and not a silent zero. Several
 * rows really do disturb nothing, so "nothing" cannot be the value a row
 * gets by saying nothing; it has to be spelled MREL_NONE. This is the same
 * move src/linkedit.h makes with ML_PLAIN_OFFSET_LCS, which turns one class
 * of table mistake into a duplicate-case-value compile error rather than a
 * behaviour change. The `declared` field below is the second, weaker half:
 * it catches a row appended to the array by hand, around the macro.
 *
 * Each mask was derived from the code that implements the operation, not
 * from the operation's name; see ms_disturbs and tests/script_test.c's
 * test_disturbs_matches_the_spec_table, which pins every row with the
 * reason for each. */
#define MS_TABLE_ROWS(R) \
  R("load-command", MS_LOAD_COMMAND, "delete",   MS_DELETE,       1, NULL,        0,             0, MREL_HEADER_PAD) \
  R("segment",      MS_SEGMENT,      "rename",   MS_RENAME,       2, NULL,        0,             0, MREL_NONE) \
  R("swift-abi",    MS_SWIFT_ABI,    "set",      MS_SET,          1, NULL,        0,             0, MREL_NONE) \
  R("fixups",       MS_FIXUPS,       "set",      MS_SET,          1, NULL,        0,             0, MREL_FILE_OFF | MREL_BASE_REL | MREL_HEADER_PAD) \
  R("dylib",        MS_DYLIB,        "replace",  MS_REPLACE,      2, "-replace",  MS_MODE_DYLIB, 0, MREL_HEADER_PAD) \
  R("dylib",        MS_DYLIB,        "append",   MS_APPEND,       1, "-append",   MS_MODE_DYLIB, 2, MREL_HEADER_PAD) \
  R("dylib",        MS_DYLIB,        "insert",   MS_INSERT,       1, "-insert",   MS_MODE_DYLIB, 3, MREL_ORDINAL | MREL_HEADER_PAD) \
  R("dylib",        MS_DYLIB,        "delete",   MS_DELETE,       1, "-delete",   MS_MODE_DYLIB, 1, MREL_ORDINAL | MREL_HEADER_PAD) \
  R("dylib",        MS_DYLIB,        "reexport", MS_REEXPORT,     1, "-reexport", MS_MODE_DYLIB, 4, MREL_NONE) \
  R("dylib",        MS_DYLIB,        "retype",   MS_RETYPE,       2, NULL,        0,             0, MREL_NONE) \
  R("rpath",        MS_RPATH,        "replace",  MS_REPLACE,      2, "-replace",  MS_MODE_RPATH, 0, MREL_HEADER_PAD) \
  R("rpath",        MS_RPATH,        "delete",   MS_DELETE,       1, "-delete",   MS_MODE_RPATH, 1, MREL_HEADER_PAD) \
  R("rpath",        MS_RPATH,        "append",   MS_APPEND,       1, "-append",   MS_MODE_RPATH, 2, MREL_HEADER_PAD) \
  R("rpath",        MS_RPATH,        "insert",   MS_INSERT,       1, "-insert",   MS_MODE_RPATH, 3, MREL_HEADER_PAD) \
  /* MREL_NONE here means "nothing OF ITS OWN": `target 10.9` expands, against
   * the image in front of it, into other statements (me_expand_10_9,
   * src/edit.c), and each of those declares its own mask through this same
   * table. No static mask can describe this row, and a bare 0 would read as a
   * default nobody reviewed -- which is what the tripwire above exists to
   * prevent -- so it is spelled, with this sentence. */ \
  R("target",       MS_TARGET,       "10.9",     MS_PROFILE_10_9, 0, NULL,        0,             0, MREL_NONE) \
  R("import",       MS_IMPORT,       "redirect", MS_REDIRECT,     3, NULL,        0,             0, MREL_FILE_OFF) \
  R("minos",        MS_MINOS,        "at-most",  MS_AT_MOST,      1, NULL,        0,             0, MREL_HEADER_PAD) \
  R("minos",        MS_MINOS,        "if-absent", MS_IF_ABSENT,   1, NULL,        0,             0, MREL_HEADER_PAD) \
  R("objc-methods", MS_OBJC_METHODS, "set",      MS_SET,          1, NULL,        0,             0, MREL_FILE_OFF) \
  R("symbol",       MS_SYMBOL,       "rename",   MS_RENAME,       2, NULL,        0,             0, MREL_NONE) \
  R("uuid",         MS_UUID,         "set",      MS_SET,          1, NULL,        0,             0, MREL_NONE) \
  R("vnodeop",      MS_VNODEOP,      "replace",  MS_REPLACE,      2, NULL,        0,             0, MREL_NONE) \
  R("weak-def",     MS_WEAK_DEF,     "announce", MS_ANNOUNCE,     MS_ONE_OR_MORE, NULL, 0,         0, MREL_FILE_OFF) \
  R("import",       MS_IMPORT,       "weaken",   MS_WEAKEN,       2, NULL,        0,             0, MREL_FILE_OFF) \
  R("import",       MS_IMPORT,       "flatten",  MS_FLATTEN,      2, NULL,        0,             0, MREL_FILE_OFF) \
  R("weak-def",     MS_WEAK_DEF,     "announce-colliding", MS_ANNOUNCE_COLLIDING, MS_ONE_OR_MORE, NULL, 0, 0, MREL_FILE_OFF) \
  R("vnodeop",      MS_VNODEOP,      "wrap",     MS_WRAP,         2, NULL,        0,             0, MREL_FILE_OFF | MREL_HEADER_PAD)

static const struct { const char *kind; int k; const char *op; int o; int nargs;
                      const char *flag; unsigned modes; int ops_ord;
                      unsigned disturbs; int declared; }
MS_TABLE[] = {
#define MS_ROW(K, KE, O, OE, N, F, M, ORD, D) { K, KE, O, OE, N, F, M, ORD, (unsigned)(D), 1 },
    MS_TABLE_ROWS(MS_ROW)
#undef MS_ROW
};
static const int MS_TABLE_N = (int)(sizeof MS_TABLE / sizeof MS_TABLE[0]);

int ms_table_row(int i, const char **kind, const char **op, int *nargs,
                 const char **flag, unsigned *modes, unsigned *disturbs) {
    if (i < 0 || i >= MS_TABLE_N) return 0;
    *kind = MS_TABLE[i].kind; *op = MS_TABLE[i].op; *nargs = MS_TABLE[i].nargs;
    *flag = MS_TABLE[i].flag; *modes = MS_TABLE[i].modes;
    *disturbs = MS_TABLE[i].disturbs;
    return 1;
}

unsigned ms_disturbs(int kind, int op) {
    int i;
    for (i = 0; i < MS_TABLE_N; i++)
        if (MS_TABLE[i].k == kind && MS_TABLE[i].o == op)
            return MS_TABLE[i].disturbs;
    return ~0u;
}

int ms_row_disturbs_declared(int i) {
    if (i < 0 || i >= MS_TABLE_N) return 0;
    return MS_TABLE[i].declared;
}

const char *ms_kind_name(int kind) {
    int i;
    for (i = 0; i < MS_TABLE_N; i++)
        if (MS_TABLE[i].k == kind) return MS_TABLE[i].kind;
    return "unknown";
}

/* The profile names MS_TABLE carries for `target`, comma-separated, for the
 * refusal that names what this build actually accepts. Read out of the table
 * rather than written beside it, for the reason the table exists. */
static void ms_target_list(char *out, size_t outsz) {
    size_t o = 0;
    int i, first = 1;
    if (!outsz) return;
    out[0] = '\0';
    for (i = 0; i < MS_TABLE_N && o + 1 < outsz; i++) {
        if (MS_TABLE[i].k != MS_TARGET) continue;
        int w = snprintf(out + o, outsz - o, "%s%s", first ? "" : ", ", MS_TABLE[i].op);
        if (w < 0) break;
        o += (size_t)w;
        first = 0;
    }
}

const char *ms_op_name(int op) {
    int i;
    for (i = 0; i < MS_TABLE_N; i++)
        if (MS_TABLE[i].o == op) return MS_TABLE[i].op;
    return "unknown";
}

int ms_parse_version(const char *s, uint32_t *out, uint32_t *mask) {
    static const unsigned long max[3] = { 65535, 255, 255 };
    static const uint32_t masks[3] = { 0xFFFF0000u, 0xFFFFFF00u, 0xFFFFFFFFu };
    unsigned long part[3] = { 0, 0, 0 };
    int n = 0;
    for (;;) {
        unsigned long v = 0;
        if (*s < '0' || *s > '9') return -1;
        while (*s >= '0' && *s <= '9') {
            v = v * 10 + (unsigned long)(*s++ - '0');
            if (v > max[n]) return -1;
        }
        part[n++] = v;
        if (*s == '\0') break;
        if (*s != '.' || n == 3) return -1;
        s++;
    }
    *out = (uint32_t)(part[0] << 16 | part[1] << 8 | part[2]);
    if (mask) *mask = masks[n - 1];
    return 0;
}

/* Formats "line N: " + the given message into err (best-effort; silently
 * truncated if errsz is too small, same as every other ms_err use in this
 * file), THEN frees `stmts` and `text` and zeros *out, and returns -1.
 *
 * The order matters: `fmt`'s varargs are frequently a field straight out of
 * the line just rejected (e.g. fields[0]), and those fields point into
 * `text` -- so formatting has to happen before `text` is freed, not after.
 * Freeing here rather than at each call site also means every ms_parse
 * failure that stems from a specific source line goes through the exact
 * same sequence, so none of them can get the order wrong, forget to free,
 * or forget the "line N" prefix every such error carries. `stmts` may be NULL
 * (cap == 0: pass 1 found no non-blank, non-comment line); `text` is never
 * NULL here (pass 2 only starts once it's allocated). free(NULL) is a
 * no-op either way. */
static int ms_failf(ms_stmt *stmts, char *text, const char **pool, ms_script *out,
                     char *err, size_t errsz, int line, const char *fmt, ...) {
    if (err && errsz) {
        int off = snprintf(err, errsz, "line %d: ", line);
        if (off > 0 && (size_t)off < errsz) {
            va_list ap;
            va_start(ap, fmt);
            vsnprintf(err + off, errsz - (size_t)off, fmt, ap);
            va_end(ap);
        }
    }
    free(stmts);
    free(text);
    free(pool);
    memset(out, 0, sizeof *out);
    return -1;
}

int ms_parse(const char *buf, size_t len, ms_script *out, char *err, size_t errsz) {
    memset(out, 0, sizeof *out);

    /* Pass 1: an upper bound on the statement count, from a disposable
     * per-line copy. It does not try to tell a directive line from a
     * statement line -- that distinction doesn't matter yet, since counting
     * a directive only costs the final array one unused slot, which is
     * harmless, and skipping the distinction keeps this pass simple. It
     * likewise does not fail when ms_split reports a syntax error on some
     * line: it just doesn't count that line, and moves on. Reporting is
     * pass 2's job entirely (see pass 2's own comment for why), so a script
     * with an early semantic error and a later syntax error still gets the
     * earlier one reported, in source order, regardless of which pass would
     * otherwise have noticed which problem first. There is no fixed cap:
     * the array is sized from the script, however long that is. */
    char *scratch = len ? malloc(len + 1) : NULL;
    if (len && !scratch) return ms_err(err, errsz, "out of memory");
    int cap = 0;
    size_t poolcap = 0, maxfields = 2;
    const char **aux = NULL;
    char **fields = NULL;
    {
        size_t i = 0;
        while (i < len) {
            size_t e = i;
            while (e < len && buf[e] != '\n') e++;
            if ((e - i) / 2 + 2 > maxfields) maxfields = (e - i) / 2 + 2;
            i = e + 1;
        }
    }
    fields = malloc(maxfields * sizeof *fields);
    if (!fields) { free(scratch); return ms_err(err, errsz, "out of memory"); }
    {
        size_t i = 0;
        while (i < len) {
            size_t start = i;
            while (i < len && buf[i] != '\n') i++;
            size_t linelen = i - start;
            int n;
            memcpy(scratch, buf + start, linelen);
            scratch[linelen] = '\0';
            if (i < len) i++;   /* skip the newline */
            n = ms_split(scratch, fields, (int)maxfields, NULL, 0);
            if (n > 0) { cap++; poolcap += (size_t)n; }
        }
    }
    free(scratch);
    free(fields);
    fields = NULL;

    ms_stmt *stmts = cap ? malloc(sizeof(ms_stmt) * (size_t)cap) : NULL;
    if (cap && !stmts) return ms_err(err, errsz, "out of memory");

    char *text = malloc(len + 1);
    if (!text) { free(stmts); return ms_err(err, errsz, "out of memory"); }
    aux = malloc((poolcap + maxfields) * sizeof *aux);
    if (!aux) { free(stmts); free(text); return ms_err(err, errsz, "out of memory"); }
    fields = (char **)(aux + poolcap);
    size_t pool_used = 0;
    memcpy(text, buf, len);
    text[len] = '\0';

    /* Pass 2: fills the array, this time from `text` itself -- every
     * ms_stmt.a/.b ends up pointing straight into it, so ms_free frees
     * exactly two allocations (this and `stmts`). This is the ONLY pass
     * that reports an error, and it walks the script strictly in source
     * order, one line at a time, so the FIRST line with a problem is always
     * the one reported -- never a later line whose problem some earlier
     * check happened to notice first. Within a single line, the checks
     * still run in a fixed order -- an embedded control byte, then
     * ms_split's syntax, then the semantic rules (unknown statement, wrong
     * arity, a directive out of place, a value outside the accepted
     * vocabulary) -- so if a line manages to fail more than one of those,
     * which one gets reported depends on that order, not on source
     * position (they're all on the same line). */
    int n_stmts = 0;
    int allow_unmatched = 0, seen_operation = 0, seen_target = 0, seen_stamp = 0;
    unsigned arch_mask = 0;
    size_t i = 0;
    int lineno = 0;
    while (i < len) {
        lineno++;
        size_t start = i;
        /* A NUL or other control byte (CR included) partway through a line
         * would make ms_split stop early and silently hand back a truncated
         * field instead of the error this is -- so this has to catch it
         * BEFORE ms_split ever sees the line. Tab is a field separator and
         * newline is the line separator; both are fine. */
        while (i < len && text[i] != '\n') {
            unsigned char c = (unsigned char)text[i];
            if (c == '\0' || (c < 0x20 && c != '\t') || c == 0x7f)
                return ms_failf(stmts, text, aux, out, err, errsz, lineno,
                    "control character");
            i++;
        }
        int had_nl = (i < len);
        char *line = text + start;
        char lerr[128] = {0};
        int n, t, found, nargs;

        text[i] = '\0';
        if (had_nl) i++;

        n = ms_split(line, fields, (int)maxfields, lerr, sizeof lerr);
        if (n < 0)
            return ms_failf(stmts, text, aux, out, err, errsz, lineno, "%s", lerr);
        if (n == 0) continue;   /* blank or comment */

        if (strcmp(fields[0], "arch") == 0) {
            if (n != 2)
                return ms_failf(stmts, text, aux, out, err, errsz, lineno,
                    "directive 'arch' takes exactly one operand, an arch name");
            if (seen_operation)
                return ms_failf(stmts, text, aux, out, err, errsz, lineno,
                    "directive 'arch' must precede every operation");
            int row = ma_lookup(fields[1]);
            if (row < 0) {
                char names[128];
                ma_list(names, sizeof names);
                return ms_failf(stmts, text, aux, out, err, errsz, lineno,
                    "unknown arch '%s' (expected one of: %s)", fields[1], names);
            }
            arch_mask |= 1u << row;
            continue;
        }

        if (strcmp(fields[0], "allow-unmatched") == 0) {
            if (n != 1)
                return ms_failf(stmts, text, aux, out, err, errsz, lineno,
                    "directive '%s' takes no operands", fields[0]);
            if (seen_operation)
                return ms_failf(stmts, text, aux, out, err, errsz, lineno,
                    "directive '%s' must precede every operation", fields[0]);
            allow_unmatched = 1;
            continue;
        }

        /* `target` names a profile where every other statement names an op,
         * so both of the next two refusals word it as a profile: "unknown
         * statement 'target 10.10'" would read as though the whole line were
         * unrecognized, when what this build does not know is the 10.10 part.
         * An unknown profile is refused rather than quietly given 10.9's
         * work, which is the whole point of naming one. */
        if (strcmp(fields[0], "target") == 0 && n < 2) {
            char profiles[64];
            ms_target_list(profiles, sizeof profiles);
            return ms_failf(stmts, text, aux, out, err, errsz, lineno,
                "target names a profile (%s)", profiles);
        }

        if (n < 2)
            return ms_failf(stmts, text, aux, out, err, errsz, lineno,
                "unknown statement '%s'", fields[0]);

        found = -1;
        for (t = 0; t < MS_TABLE_N; t++) {
            if (strcmp(fields[0], MS_TABLE[t].kind) == 0 &&
                strcmp(fields[1], MS_TABLE[t].op) == 0) { found = t; break; }
        }
        if (found < 0 && strcmp(fields[0], "target") == 0) {
            char profiles[64];
            ms_target_list(profiles, sizeof profiles);
            return ms_failf(stmts, text, aux, out, err, errsz, lineno,
                "unknown target '%s' (this build knows: %s)", fields[1], profiles);
        }
        if (found < 0)
            return ms_failf(stmts, text, aux, out, err, errsz, lineno,
                "unknown statement '%s %s'", fields[0], fields[1]);

        nargs = n - 2;
        if (MS_TABLE[found].nargs == MS_ONE_OR_MORE) {
            if (nargs < 1)
                return ms_failf(stmts, text, aux, out, err, errsz, lineno,
                    "%s %s takes one or more arguments (got 0)", fields[0], fields[1]);
        } else if (nargs != MS_TABLE[found].nargs)
            return ms_failf(stmts, text, aux, out, err, errsz, lineno,
                "%s %s takes %d argument%s (got %d)", fields[0], fields[1],
                MS_TABLE[found].nargs, MS_TABLE[found].nargs == 1 ? "" : "s",
                nargs);

        {
            int kind = MS_TABLE[found].k, op = MS_TABLE[found].o;
            uint32_t ver;

            if (kind == MS_LOAD_COMMAND && op == MS_DELETE) {
                uint32_t cmd;
                if (lc_kind_by_name(fields[2], &cmd) != 0)
                    return ms_failf(stmts, text, aux, out, err, errsz, lineno,
                        "load-command delete: unknown kind '%s'", fields[2]);
            } else if (kind == MS_MINOS && ms_parse_version(fields[2], &ver, NULL) != 0) {
                return ms_failf(stmts, text, aux, out, err, errsz, lineno,
                    "minos %s: '%s' is not a version (MAJOR[.MINOR[.PATCH]], "
                    "at most 65535.255.255)", fields[1], fields[2]);
            } else if (kind == MS_SWIFT_ABI && op == MS_SET &&
                       strcmp(fields[2], "legacy") != 0) {
                return ms_failf(stmts, text, aux, out, err, errsz, lineno,
                    "swift-abi set accepts only 'legacy' (got '%s')", fields[2]);
            } else if (kind == MS_FIXUPS && op == MS_SET &&
                       strcmp(fields[2], "classic") != 0) {
                return ms_failf(stmts, text, aux, out, err, errsz, lineno,
                    "fixups set accepts only 'classic' (got '%s')", fields[2]);
            } else if (kind == MS_DYLIB && op == MS_RETYPE &&
                       mo_kind_from_name(fields[3]) == 0) {
                if (strcmp(fields[3], "lazy") == 0)
                    return ms_failf(stmts, text, aux, out, err, errsz, lineno,
                        "dylib retype: 'lazy' is not a retype target -- an "
                        "image carrying LC_LAZY_LOAD_DYLIB is refused, because "
                        "whether it takes a slot in the ordinal sequence has "
                        "never been established");
                return ms_failf(stmts, text, aux, out, err, errsz, lineno,
                    "dylib retype: unknown kind '%s'; accepted: load, weak, "
                    "reexport, upward", fields[3]);
            } else if (kind == MS_IMPORT && op == MS_REDIRECT &&
                       strcmp(fields[3], fields[4]) == 0) {
                return ms_failf(stmts, text, aux, out, err, errsz, lineno,
                    "import redirect: FROM-LIB and TO-LIB are both '%s'", fields[3]);
            } else if ((kind == MS_SYMBOL || kind == MS_VNODEOP) &&
                       (fields[2][0] == '\0' || fields[3][0] == '\0')) {
                return ms_failf(stmts, text, aux, out, err, errsz, lineno,
                    "%s %s: %s is empty; name a symbol as the symbol table spells it",
                    fields[0], fields[1], op == MS_WRAP ? (fields[2][0] == '\0' ? "OP" : "SYMBOL")
                                                        : (fields[2][0] == '\0' ? "OLD" : "NEW"));
            } else if (kind == MS_VNODEOP && strcmp(fields[2], fields[3]) == 0) {
                return ms_failf(stmts, text, aux, out, err, errsz, lineno, op == MS_WRAP
                    ? "vnodeop wrap: OP and SYMBOL are both '%s'" : "vnodeop replace: OLD and NEW are both '%s'",
                    fields[2]);
            } else if (kind == MS_OBJC_METHODS && op == MS_SET &&
                       strcmp(fields[2], "absolute") != 0) {
                return ms_failf(stmts, text, aux, out, err, errsz, lineno,
                    "objc-methods set accepts only 'absolute' (got '%s')", fields[2]);
            } else if (kind == MS_UUID && op == MS_SET &&
                       strcmp(fields[2], "stamped") != 0) {
                return ms_failf(stmts, text, aux, out, err, errsz, lineno,
                    "uuid set accepts only 'stamped' (got '%s')", fields[2]);
            }

            /* The stamp is applied once, after the last statement, wherever
             * it is written (see src/edit.c), so a second one would say
             * nothing the first did not. */
            if (kind == MS_UUID) {
                if (seen_stamp)
                    return ms_failf(stmts, text, aux, out, err, errsz, lineno,
                        "one uuid set stamped per script");
                seen_stamp = 1;
            }

            /* One target per script. Two would each expand against the image
             * the other left, so the second would be answering a question the
             * first had already changed the answer to -- and a script naming
             * two profiles has not decided what it is porting to. */
            if (kind == MS_TARGET) {
                if (seen_target)
                    return ms_failf(stmts, text, aux, out, err, errsz, lineno,
                        "a script names at most one target");
                seen_target = 1;
            }
            /* Wrapping one OP twice with one SYMBOL would run that wrapper twice per call; another SYMBOL chains. */
            if (kind == MS_VNODEOP && op == MS_WRAP)
                for (int j = 0; j < n_stmts; j++)
                    if (stmts[j].kind == MS_VNODEOP && stmts[j].op == MS_WRAP && strcmp(stmts[j].a, fields[2]) == 0
                        && strcmp(stmts[j].b, fields[3]) == 0)
                        return ms_failf(stmts, text, aux, out, err, errsz, lineno,
                            "vnodeop wrap: line %d wraps %s with %s again (line %d)", lineno, fields[2], fields[3],
                            stmts[j].line);

            stmts[n_stmts].kind = kind;
            stmts[n_stmts].op = op;
            stmts[n_stmts].a = nargs >= 1 ? fields[2] : NULL;
            stmts[n_stmts].b = nargs >= 2 ? fields[3] : NULL;
            stmts[n_stmts].c = nargs >= 3 ? fields[4] : NULL;
            stmts[n_stmts].line = lineno;
            stmts[n_stmts].argv = (const char **)(aux + pool_used);
            stmts[n_stmts].argc = nargs;
            {
                int k;
                for (k = 0; k < nargs; k++) aux[pool_used++] = fields[2 + k];
            }
            n_stmts++;
            seen_operation = 1;
        }
    }

    out->stmts = stmts;
    out->n = n_stmts;
    out->allow_unmatched = allow_unmatched;
    out->arch_mask = arch_mask;
    out->text = text;
    out->argv_pool = aux;
    return 0;
}

void ms_free(ms_script *s) {
    if (!s) return;
    free(s->stmts);
    free(s->text);
    free(s->argv_pool);
    s->argv_pool = NULL;
    s->stmts = NULL;
    s->text = NULL;
    s->n = 0;
}
