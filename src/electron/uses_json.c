/* Validate wire structure and source provenance before projecting any rows.
 * The gate remains responsible for JS parsing, scope and symbol identity. */
#include "electron/uses_json.h"
#include <string.h>

enum {
    MAX_SOURCE = 2 << 20,
    MAX_OUTPUT = 16 << 20,
    MAX_USES = 1024,
    MAX_PROPERTIES = 256,
    MAX_ITEMS = 64,
    MAX_TEXT = 256
};

typedef struct {
    const unsigned char *bytes;
    size_t start, end;
} span;

#define get json_object_get
#define REQUIRE(expr)                                                                              \
    do {                                                                                           \
        if (!(expr))                                                                               \
            return 0;                                                                              \
    } while (0)

static int is(json_t *v, const char *name) {
    return json_is_string(v) && json_string_length(v) == strlen(name) &&
           !memcmp(json_string_value(v), name, strlen(name));
}

/* The parser sorts enabled privileges by their full UTF-8 bytes. */
static int precedes(json_t *a, json_t *b) {
    size_t na = json_string_length(a), nb = json_string_length(b);
    int cmp = memcmp(json_string_value(a), json_string_value(b), na < nb ? na : nb);
    return cmp < 0 || (!cmp && na < nb);
}

static int range(span parent, json_t *a, json_t *b, span *out) {
    json_int_t start = json_integer_value(a), end = json_integer_value(b);
    REQUIRE(json_is_integer(a) && json_is_integer(b) && start >= (json_int_t)parent.start &&
            end > start && end <= (json_int_t)parent.end);
    const unsigned char *p = parent.bytes;
    REQUIRE((p[start] & 0xc0) != 0x80 &&
            (end == (json_int_t)parent.end || (p[end] & 0xc0) != 0x80));
    *out = (span){p, (size_t)start, (size_t)end};
    return 1;
}

static int read_span(span parent, json_t *v, span *out) {
    return json_array_size(v) == 2 &&
           range(parent, json_array_get(v, 0), json_array_get(v, 1), out);
}

static int same(span a, span b) { return a.start == b.start && a.end == b.end; }

static int equal_text(span s, const char *text) {
    return text && s.end - s.start == strlen(text) &&
           !memcmp(s.bytes + s.start, text, s.end - s.start);
}

static int enclosed(span s, char left, char right) {
    return s.end - s.start >= 2 && s.bytes[s.start] == left && s.bytes[s.end - 1] == right;
}

static int quoted(span s) { return enclosed(s, '"', '"') || enclosed(s, '\'', '\''); }

static int plain(span s) { return !memchr(s.bytes + s.start, '\\', s.end - s.start); }

static int text_matches(span s, json_t *name, int literal) {
    REQUIRE(plain(s));
    if (literal) {
        REQUIRE(quoted(s));
        s.start++;
        s.end--;
    }
    return json_is_string(name) && json_string_length(name) == s.end - s.start &&
           !memcmp(s.bytes + s.start, json_string_value(name), s.end - s.start);
}

static int identifier(span s) {
    for (size_t i = s.start; i < s.end; i++) {
        unsigned char c = s.bytes[i];
        REQUIRE(c >= 128 || c == '_' || c == '$' || (c >= 'a' && c <= 'z') ||
                (c >= 'A' && c <= 'Z') || (i > s.start && c >= '0' && c <= '9'));
    }
    return 1;
}

/* The cursor is bounded by the source span being checked. */
static int consume(span *s, const char *token) {
    size_t n = strlen(token);
    if (n > s->end - s->start || memcmp(s->bytes + s->start, token, n))
        return 0;
    s->start += n;
    return 1;
}

static int line_break(span *s) {
    if (s->start == s->end)
        return 0;
    unsigned char c = s->bytes[s->start];
    if (c == '\r' || c == '\n') {
        s->start++;
        return 1;
    }
    return c == 0xe2 && (consume(s, "\u2028") || consume(s, "\u2029"));
}

/* Each gap starts after a token. In a script the HTML close marker
 * requires a line break, possibly inside a preceding comment. */
static int trivia(span *s, int module) {
    const unsigned char *p = s->bytes;
    int line_start = 0;
    while (s->start < s->end) {
        unsigned char c = p[s->start];
        if (line_break(s))
            line_start = 1;
        else if (c == ' ' || c == '\t' || c == '\v' || c == '\f')
            s->start++;
        else if (consume(s, "/*")) {
            while (!consume(s, "*/")) {
                REQUIRE(s->start < s->end);
                if (line_break(s))
                    line_start = 1;
                else
                    s->start++;
            }
        } else if (consume(s, "//") ||
                   (!module && (consume(s, "<!--") || (line_start && consume(s, "-->"))))) {
            while (!line_break(s)) {
                REQUIRE(s->start < s->end);
                s->start++;
            }
            line_start = 1;
        } else if (c >= 128 &&
                   (consume(s, "\u00a0") || consume(s, "\u1680") || consume(s, "\u202f") ||
                    consume(s, "\u205f") || consume(s, "\u3000") || consume(s, "\ufeff"))) {
            continue;
        } else if (s->end - s->start >= 3 && c == 0xe2 && p[s->start + 1] == 0x80 &&
                   p[s->start + 2] >= 0x80 && p[s->start + 2] <= 0x8a)
            s->start += 3;
        else
            break;
    }
    return 1;
}

static int static_member(span base, span name, int module) {
    span gap = {base.bytes, base.end, name.start};
    return gap.start < gap.end && trivia(&gap, module) && consume(&gap, ".") &&
           trivia(&gap, module) && gap.start == gap.end;
}

static int script_token(span *s, const char *text) { return trivia(s, 0) && consume(s, text); }

/* For destructuring, skip remaining siblings up to the closing brace.
 * Simple patterns can include quoted keys containing braces. */
static int require_initializer(span decl, span binding, span literal, int named) {
    span before = {decl.bytes, decl.start + 5, literal.start};
    span after = {decl.bytes, literal.end, decl.end};
    REQUIRE(before.start <= binding.start && binding.end < literal.start);
    if (named) {
        REQUIRE(script_token(&before, "{") && before.start <= binding.start);
        before.start = binding.end;
        while (!script_token(&before, "}")) {
            REQUIRE(before.start < before.end);
            unsigned char c = before.bytes[before.start++];
            if (c == '\'' || c == '"') {
                while (before.start < before.end && before.bytes[before.start] != c)
                    before.start++;
                REQUIRE(before.start < before.end);
                before.start++;
            } else
                REQUIRE(c != '{' && c != '=');
        }
    } else {
        REQUIRE(before.start < binding.start && trivia(&before, 0) && before.start == binding.start);
        before.start = binding.end;
    }
    REQUIRE(script_token(&before, "=") && script_token(&before, "require") &&
            script_token(&before, "(") && trivia(&before, 0) && before.start == literal.start);
    REQUIRE(trivia(&after, 0));
    consume(&after, ",");
    REQUIRE(script_token(&after, ")") && trivia(&after, 0));
    consume(&after, ";");
    return after.start == after.end;
}

static int token(span *s, int module, const char *text) {
    return trivia(s, module) && consume(s, text);
}

static int arguments(span whole, span callee, json_t *args, int command, int allow_optional,
                     int module) {
    size_t i;
    json_t *a;
    REQUIRE(json_is_array(args) && (!command || json_array_size(args) <= MAX_ITEMS));
    if (callee.end == whole.end)
        return !json_array_size(args);
    span suffix = {whole.bytes, callee.end, whole.end};
    REQUIRE(whole.bytes[whole.end - 1] == ')' && trivia(&suffix, module));
    if (allow_optional && consume(&suffix, "?."))
        REQUIRE(trivia(&suffix, module));
    REQUIRE(consume(&suffix, "("));
    size_t prev = suffix.start - 1;
    json_array_foreach(args, i, a) {
        span s;
        REQUIRE(json_object_size(a) == (command ? 4u : 3u) && read_span(whole, get(a, "span"), &s));
        REQUIRE(prev < s.start && s.end < whole.end);
        if (i) REQUIRE(token(&suffix, module, ","));
        REQUIRE(trivia(&suffix, module) && suffix.start == s.start);
        suffix.start = s.end;
        prev = s.end;
        int spread = s.end - s.start >= 3 && !memcmp(s.bytes + s.start, "...", 3);
        REQUIRE(get(a, "spread") == json_boolean(spread));
        if (!command) {
            REQUIRE(is(get(a, "value"), "unknown"));
        } else if (is(get(a, "kind"), "literal")) {
            REQUIRE(s.end - s.start <= MAX_TEXT + 2 && text_matches(s, get(a, "text"), 1));
        } else {
            REQUIRE(is(get(a, "kind"), "unknown") && json_is_null(get(a, "text")));
        }
    }
    REQUIRE(trivia(&suffix, module));
    if (json_array_size(args)) consume(&suffix, ",");
    REQUIRE(token(&suffix, module, ")") && suffix.start == suffix.end);
    return 1;
}

static int slot(json_t *v, json_t *args, size_t index) {
    json_t *a = json_array_get(args, index);
    REQUIRE(json_object_size(v) == 3);
    for (size_t i = 0; i <= index; i++) {
        if (json_is_true(get(json_array_get(args, i), "spread")))
            return is(get(v, "kind"), "unknown") && json_is_null(get(v, "text")) &&
                   json_is_null(get(v, "span"));
    }
    if (!a)
        return is(get(v, "kind"), "missing") && json_is_null(get(v, "text")) &&
               json_is_null(get(v, "span"));
    return json_equal(get(v, "kind"), get(a, "kind")) &&
           json_equal(get(v, "text"), get(a, "text")) && json_equal(get(v, "span"), get(a, "span"));
}

static int command_line(span source, span row, span receiver, json_t *v) {
    span whole, callee, object, app, line, method;
    json_t *args = get(v, "arguments"), *name = get(v, "method");
    REQUIRE(json_object_size(v) == 12 && json_is_false(get(v, "truncated")) &&
            read_span(source, get(v, "span"), &whole) && whole.start == row.start &&
            read_span(whole, get(v, "callee_span"), &callee) && callee.start == row.start &&
            callee.end < whole.end && read_span(callee, get(v, "receiver_span"), &object) &&
            same(row, object) && read_span(object, get(v, "app_span"), &app) &&
            static_member(receiver, app, 0) && equal_text(app, "app") &&
            read_span(object, get(v, "command_line_span"), &line) && static_member(app, line, 0) &&
            line.end == row.end && equal_text(line, "commandLine") &&
            read_span(callee, get(v, "method_span"), &method) && static_member(line, method, 0) &&
            method.end == callee.end && text_matches(method, name, 0) &&
            arguments(whole, callee, args, 1, 0, 0));
    if (is(name, "appendSwitch"))
        return slot(get(v, "name"), args, 0) && slot(get(v, "value"), args, 1) &&
               json_is_null(get(v, "argument"));
    return is(name, "appendArgument") && json_is_null(get(v, "name")) &&
           json_is_null(get(v, "value")) && slot(get(v, "argument"), args, 0);
}

/* Both object formats retain source order, including duplicate keys. */
static int property(span object, json_t *p, size_t *prev, span *value) {
    span site, key;
    json_t *kind = get(p, "kind"), *name = get(p, "key");
    REQUIRE(read_span(object, get(p, "span"), &site) && site.start > *prev &&
            site.end < object.end);
    *prev = site.end;
    if (is(kind, "spread")) {
        REQUIRE(json_is_null(name) && json_is_null(get(p, "key_span")) &&
                read_span(site, get(p, "value_span"), value) && value->start >= site.start + 3 &&
                !memcmp(site.bytes + site.start, "...", 3));
        return 1;
    }
    REQUIRE(read_span(site, get(p, "key_span"), &key));
    REQUIRE(json_is_null(name) || text_matches(key, name, quoted(key)));
    if (is(kind, "method") || is(kind, "get") || is(kind, "set"))
        return json_is_null(get(p, "value_span"));
    REQUIRE(read_span(site, get(p, "value_span"), value));
    return is(kind, "shorthand") ? same(key, *value) : key.end < value->start;
}

/* Oxc owns symbol identity. Independently check each claimed source token
 * and the complete helper body before exposing a filename spelling. */
static int ascii_name(span *s, span *name) {
    *name = *s;
    while (s->start < s->end) {
        unsigned c = s->bytes[s->start];
        if (!(c == '_' || c == '$' || (c >= 'A' && c <= 'Z') ||
              (c >= 'a' && c <= 'z') ||
              (s->start > name->start && c >= '0' && c <= '9'))) break;
        s->start++;
    }
    name->end = s->start;
    return name->start < name->end;
}

static int preload_join(span join, int module, span dir, span file) {
    span s = join, name;
    REQUIRE(ascii_name(&s, &name));
    do {
        REQUIRE(token(&s, module, ".") && trivia(&s, module) &&
                ascii_name(&s, &name) && trivia(&s, module));
    } while (s.start < s.end && s.bytes[s.start] == '.');
    REQUIRE(equal_text(name, "join") && consume(&s, "(") && trivia(&s, module) &&
            s.start == dir.start && consume(&s, "__dirname") &&
            token(&s, module, ",") && trivia(&s, module) &&
            s.start + 1 == file.start && file.end < s.end);
    unsigned char quote = s.bytes[s.start];
    REQUIRE((quote == 39 || quote == '"') && s.bytes[file.end] == quote);
    s.start = file.end + 1;
    REQUIRE(trivia(&s, module));
    consume(&s, ",");
    return token(&s, module, ")") && s.start == s.end;
}

static int preload_expression(span source, span value, int module, json_t *v) {
    span dir, file;
    REQUIRE(value.end - value.start <= 4096 &&
            read_span(source, get(v, "dirname_span"), &dir) && equal_text(dir, "__dirname") &&
            read_span(source, get(v, "component_span"), &file) &&
            file.end - file.start <= MAX_TEXT && !equal_text(file, ".") && !equal_text(file, ".."));
    for (size_t i = file.start; i < file.end; i++) {
        unsigned c = file.bytes[i];
        REQUIRE((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                (c >= '0' && c <= '9') || c == '_' || c == '-' || c == '@' || c == '.');
    }
    if (is(get(v, "kind"), "dirname_template")) {
        span s = value;
        return json_object_size(v) == 3 && consume(&s, "`${") && s.start == dir.start &&
               consume(&s, "__dirname}/") && s.start == file.start && file.end + 1 == value.end &&
               s.bytes[file.end] == '`';
    }
    span decl, binding, callee, ret, join, name, s = value;
    REQUIRE(is(get(v, "kind"), "helper_join") && json_object_size(v) == 8 &&
            read_span(value, get(v, "callee_span"), &callee) &&
            ascii_name(&s, &name) && same(name, callee) &&
            token(&s, module, "(") && token(&s, module, ")") && s.start == s.end &&
            read_span(source, get(v, "declaration_span"), &decl) && decl.end - decl.start <= 4096 &&
            (decl.end <= value.start || decl.start >= value.end) &&
            read_span(decl, get(v, "binding_span"), &binding) &&
            read_span(decl, get(v, "return_span"), &ret) &&
            read_span(ret, get(v, "join_span"), &join));
    s = decl;
    REQUIRE(consume(&s, "function") && s.start < binding.start && trivia(&s, module) &&
            ascii_name(&s, &name) && same(name, binding) &&
            binding.end - binding.start == callee.end - callee.start &&
            !memcmp(source.bytes + binding.start, source.bytes + callee.start, binding.end - binding.start) &&
            token(&s, module, "(") && token(&s, module, ")") && token(&s, module, "{") &&
            trivia(&s, module) && s.start == ret.start && consume(&s, "return") && s.start < join.start);
    size_t gap = s.start;
    REQUIRE(trivia(&s, module) && s.start == join.start);
    /* A line terminator after return inserts a statement boundary. */
    span between = {s.bytes, gap, s.start};
    while (between.start < between.end) {
        REQUIRE(!line_break(&between));
        between.start++;
    }
    REQUIRE(preload_join(join, module, dir, file));
    s.start = join.end;
    if (s.start != ret.end) REQUIRE(token(&s, module, ";") && s.start == ret.end);
    return token(&s, module, "}") && s.start == s.end;
}

static int options(span source, int module, span expected, json_t *v, size_t *budget, int outer) {
    span obj;
    json_t *props = get(v, "properties"), *p;
    REQUIRE(json_object_size(v) == 3 && json_is_false(get(v, "truncated")) &&
            read_span(expected, get(v, "span"), &obj) && same(expected, obj) &&
            enclosed(obj, '{', '}') && json_is_array(props) && json_array_size(props) <= *budget);
    *budget -= json_array_size(props);
    size_t i, prev = obj.start;
    span cursor = obj;
    cursor.start++;
    json_array_foreach(props, i, p) {
        span value = {NULL, 0, 0};
        json_t *kind = get(p, "kind"), *syntax = get(p, "value_kind"),
               *nested = get(p, "web_preferences");
        json_t *preload = get(p, "preload_expression");
        REQUIRE(json_object_size(p) == (preload ? 9u : 8u) && property(obj, p, &prev, &value) &&
                json_is_boolean(get(p, "computed")));
        /* A skipped spread or later write can change the winning value. */
        span site;
        REQUIRE(read_span(obj, get(p, "span"), &site) &&
                (!i || token(&cursor, module, ",")) && trivia(&cursor, module) &&
                cursor.start == site.start);
        cursor.start = site.end;
        if (json_is_true(get(p, "computed")))
            REQUIRE(json_is_null(get(p, "key")));
        if (is(kind, "data") && json_is_string(get(p, "key"))) {
            span key;
            REQUIRE(read_span(site, get(p, "key_span"), &key) && site.start == key.start &&
                    site.end == value.end);
            span gap = {site.bytes, key.end, value.start};
            REQUIRE(token(&gap, module, ":") && trivia(&gap, module) && gap.start == gap.end);
        }
        if (is(kind, "spread") || is(kind, "get") || is(kind, "set") || is(kind, "method")) {
            REQUIRE(is(syntax, "opaque"));
        } else {
            REQUIRE(is(kind, "data") || is(kind, "prototype") || is(kind, "escaped_key") ||
                    is(kind, "shorthand"));
            REQUIRE(is(syntax, "dynamic") || is(syntax, "number") ||
                    (is(syntax, "string") && quoted(value)) ||
                    (is(syntax, "boolean") &&
                     (equal_text(value, "true") || equal_text(value, "false"))) ||
                    (is(syntax, "null") && equal_text(value, "null")) ||
                    (is(syntax, "object") && enclosed(value, '{', '}')) ||
                    (is(syntax, "array") && enclosed(value, '[', ']')));
        }
        if (preload)
            REQUIRE(!outer && is(kind, "data") && is(get(p, "key"), "preload") &&
                    is(syntax, "dynamic") && preload_expression(source, value, module, preload));
        if (outer && is(kind, "data") && is(get(p, "key"), "webPreferences") &&
            is(syntax, "object"))
            REQUIRE(options(source, module, value, nested, budget, 0));
        else
            REQUIRE(json_is_null(nested));
    }
    REQUIRE(trivia(&cursor, module));
    if (i) consume(&cursor, ",");
    return token(&cursor, module, "}") && cursor.start == cursor.end;
}

static int scheme_name(span source, span value, json_t *v) {
    span s, literal, decl, binding;
    REQUIRE(json_object_size(v) == 6 && read_span(value, get(v, "span"), &s) && same(s, value) &&
            read_span(source, get(v, "literal_span"), &literal) &&
            literal.end - literal.start <= MAX_TEXT + 2 &&
            text_matches(literal, get(v, "name"), 1));
    if (is(get(v, "origin"), "literal"))
        return same(s, literal) && json_is_null(get(v, "binding_span")) &&
               json_is_null(get(v, "declaration_span"));
    return is(get(v, "origin"), "const") && read_span(source, get(v, "declaration_span"), &decl) &&
           decl.end <= s.start && read_span(decl, get(v, "binding_span"), &binding) &&
           binding.end < literal.start && literal.end <= decl.end && identifier(s) &&
           binding.end - binding.start == s.end - s.start &&
           !memcmp(s.bytes + s.start, s.bytes + binding.start, s.end - s.start);
}

static int scheme_object(span source, span expected, json_t *v, size_t *budget, int flags) {
    span obj;
    json_t *props = get(v, "properties"), *p, *scheme = get(v, "scheme"),
           *priv = get(v, "privileges");
    REQUIRE(json_object_size(v) == (flags ? 4u : 6u) && read_span(expected, get(v, "span"), &obj) &&
            same(obj, expected) && enclosed(obj, '{', '}') && json_is_array(props) &&
            json_array_size(props) <= *budget);
    *budget -= json_array_size(props);
    size_t i, prev = obj.start, enabled_count = 0;
    span name_value = {NULL, 0, 0}, priv_value = {NULL, 0, 0};
    int ambiguous = 0, bad = 0;
    json_array_foreach(props, i, p) {
        span value = {NULL, 0, 0};
        json_t *kind = get(p, "kind"), *key = get(p, "key"), *b = get(p, "boolean");
        REQUIRE(json_object_size(p) == 6 &&
                (is(kind, "data") || is(kind, "spread") || is(kind, "shorthand") ||
                 is(kind, "method") || is(kind, "computed")) &&
                property(obj, p, &prev, &value) && json_string_length(key) <= MAX_TEXT);
        if (is(kind, "data") && (equal_text(value, "true") || equal_text(value, "false")))
            REQUIRE(b == json_boolean(equal_text(value, "true")));
        else
            REQUIRE(json_is_null(b));
        if (!json_is_string(key) || is(key, "__proto__") ||
            !(is(kind, "data") || (!flags && is(kind, "shorthand") && is(key, "scheme")))) {
            ambiguous = 1;
            continue;
        }
        for (size_t j = 0; j < i; j++)
            if (json_equal(key, get(json_array_get(props, j), "key")))
                ambiguous = 1;
        if (flags) {
            if (json_is_true(b))
                enabled_count++;
            if (json_is_null(b))
                bad = 1;
        } else if (is(key, "scheme"))
            name_value = value;
        else if (is(key, "privileges") && enclosed(value, '{', '}'))
            priv_value = value;
        else
            bad = 1;
    }
    if (flags) {
        json_t *enabled = get(v, "enabled"), *name;
        if (bad || ambiguous)
            REQUIRE(json_is_null(enabled));
        else {
            REQUIRE(json_is_array(enabled) && json_array_size(enabled) == enabled_count);
            json_array_foreach(enabled, i, name) {
                REQUIRE(json_is_string(name) &&
                        (!i || precedes(json_array_get(enabled, i - 1), name)));
                size_t j;
                json_array_foreach(props, j, p) {
                    if (json_is_true(get(p, "boolean")) && json_equal(name, get(p, "key")))
                        break;
                }
                REQUIRE(j < json_array_size(props));
            }
        }
    } else {
        REQUIRE(is(get(v, "kind"), "object"));
        if (!json_is_null(scheme))
            REQUIRE(!ambiguous && name_value.bytes && scheme_name(source, name_value, scheme));
        if (!json_is_null(priv) && !ambiguous && priv_value.bytes)
            REQUIRE(scheme_object(source, priv_value, priv, budget, 1));
        else
            REQUIRE(json_is_null(priv));
        bad |= json_is_null(scheme) || !json_is_false(get(priv, "unresolved"));
    }
    return get(v, "unresolved") == json_boolean(bad || ambiguous);
}

static int schemes(span source, json_t *args, json_t *v) {
    span array;
    json_t *items = get(v, "items"), *item;
    REQUIRE(json_object_size(v) == 4 && json_is_false(get(v, "truncated")) &&
            json_is_array(items) && json_array_size(items) <= MAX_ITEMS);
    if (json_is_null(get(v, "span")))
        return !json_array_size(items) && json_is_true(get(v, "unresolved"));
    REQUIRE(json_array_size(args) == 1 &&
            json_equal(get(json_array_get(args, 0), "span"), get(v, "span")) &&
            read_span(source, get(v, "span"), &array) && enclosed(array, '[', ']'));
    size_t i, prev = array.start, budget = MAX_PROPERTIES;
    int bad = 0;
    json_array_foreach(items, i, item) {
        span s;
        json_t *kind = get(item, "kind");
        REQUIRE(read_span(array, get(item, "span"), &s) && s.start >= prev &&
                s.start > array.start && s.end < array.end);
        prev = s.end;
        if (is(kind, "object"))
            REQUIRE(scheme_object(source, s, item, &budget, 0));
        else
            REQUIRE(json_object_size(item) == 6 &&
                    (is(kind, "spread") || is(kind, "hole") || is(kind, "dynamic")) &&
                    json_is_array(get(item, "properties")) &&
                    !json_array_size(get(item, "properties")) &&
                    json_is_null(get(item, "scheme")) && json_is_null(get(item, "privileges")) &&
                    json_is_true(get(item, "unresolved")));
        bad |= json_is_true(get(item, "unresolved"));
    }
    return get(v, "unresolved") == json_boolean(bad);
}

static int reason_known(json_t *v, int module, int named) {
    static const char *const common[] = {"shadowed_alias",    "ambiguous_initializer",
                                         "dynamic_scope",     "escaped_spelling",
                                         "binding_write",     "member_write",
                                         "namespace_escape",  "computed",
                                         "optional",          "noncall",
                                         "implicit_arguments"};
    for (size_t i = 0; i < sizeof(common) / sizeof(*common); i++)
        if (is(v, common[i]))
            return 1;
    if (module)
        return is(v, "export_hazard") || is(v, "import_attributes") ||
               is(v, "unsupported_export") || is(v, "export_limit");
    return is(v, "wrapper_unknown") || is(v, "shadowed_require") || is(v, "mutable_binding") ||
           is(v, "before_declaration") ||
           (named ? is(v, "complex_pattern") : is(v, "constructor_chain"));
}

/* Oxc owns scope, declaration kind and argument ASTs. Validate the initializer
 * and every reported call against the original file, including references
 * outside the constructor and references nested inside another call. */
static int linked_call(span source, int module, span receiver, json_t *ref, int attach,
                       int contents) {
    span call;
    json_t *args = get(ref, "arguments");
    REQUIRE(read_span(source, get(ref, "call_span"), &call) && call.start == receiver.start &&
            call.end > receiver.end && json_array_size(args) == (attach ? 2u : 1u));
    span tail = {source.bytes, receiver.end, call.end};
    REQUIRE(trivia(&tail, module) && consume(&tail, ".") && trivia(&tail, module));
    if (contents)
        REQUIRE(attach && consume(&tail, "on"));
    else if (attach)
        REQUIRE(consume(&tail, "webContents") && trivia(&tail, module) && consume(&tail, ".") &&
                trivia(&tail, module) && consume(&tail, "on"));
    else
        REQUIRE(consume(&tail, "loadURL"));
    REQUIRE(trivia(&tail, module) && consume(&tail, "("));
    size_t i;
    json_t *a;
    json_array_foreach(args, i, a) {
        span arg;
        REQUIRE(trivia(&tail, module) && read_span(tail, a, &arg) && arg.start == tail.start &&
                !consume(&tail, "..."));
        if (attach && !i)
            REQUIRE(equal_text(arg, "'will-attach-webview'") ||
                    equal_text(arg, "\"will-attach-webview\""));
        tail.start = arg.end;
        REQUIRE(trivia(&tail, module) && (!attach || i || consume(&tail, ",")));
    }
    consume(&tail, ",");
    return trivia(&tail, module) && consume(&tail, ")") && tail.start == tail.end;
}

/* Compare an unresolved escaped identifier with the plain declaration.
 * The enclosing file has already passed UTF-8 validation. */
static int receiver_matches(span ref, span binding, int unresolved) {
    if (!unresolved || plain(ref))
        return ref.end - ref.start == binding.end - binding.start &&
               !memcmp(ref.bytes + ref.start, binding.bytes + binding.start, ref.end - ref.start);
    while (ref.start < ref.end) {
        REQUIRE(binding.start < binding.end);
        unsigned expected = binding.bytes[binding.start++];
        if (!consume(&ref, "\\u")) {
            REQUIRE(ref.bytes[ref.start++] == expected);
            continue;
        }
        if (expected >= 128) {
            expected &= expected < 224 ? 31u : expected < 240 ? 15u : 7u;
            while (binding.start < binding.end && (binding.bytes[binding.start] & 192) == 128)
                expected = (expected << 6) | (binding.bytes[binding.start++] & 63);
        }
        int braces = consume(&ref, "{");
        unsigned code = 0;
        size_t start = ref.start;
        while (ref.start < ref.end && (braces || ref.start - start < 4)) {
            unsigned c = ref.bytes[ref.start];
            if (braces && c == '}') break;
            if (c >= '0' && c <= '9') c -= '0';
            else if (c >= 'a' && c <= 'f') c -= 'a' - 10;
            else if (c >= 'A' && c <= 'F') c -= 'A' - 10;
            else return 0;
            ref.start++;
            code = code * 16 + c;
            REQUIRE(code <= 0x10ffff);
        }
        REQUIRE(code == expected && (braces ? ref.start > start && consume(&ref, "}")
                                            : ref.start - start == 4));
    }
    return binding.start == binding.end;
}


/* The gate checks JS identifier grammar and symbol identity. Walk the
 * remaining plain parameters to check the supplied first binding span. */
static int parameter(span *s, int module, span binding, int first) {
    REQUIRE(trivia(s, module));
    span name = *s;
    while (s->start < s->end) {
        unsigned c = s->bytes[s->start];
        if (c >= 128) {
            span next = *s;
            REQUIRE(trivia(&next, module));
            if (next.start != s->start) break;
        } else if (c != '$' && c != '_' && !(c >= 'a' && c <= 'z') &&
                   !(c >= 'A' && c <= 'Z') && !(c >= '0' && c <= '9')) break;
        s->start++;
    }
    name.end = s->start;
    return name.start < name.end && identifier(name) &&
           (first ? same(name, binding) : !receiver_matches(name, binding, 0));
}

static int listener_header(span listener, span body, span binding, int module) {
    span s = {listener.bytes, listener.start, body.start};
    REQUIRE(binding.end < body.start && identifier(binding));
    int bare = binding.start == s.start;
    int function = !bare && consume(&s, "function");
    if (!bare) {
        if (function) {
            REQUIRE(trivia(&s, module) && s.start < s.end);
            if (s.bytes[s.start] != '(') REQUIRE(parameter(&s, module, binding, 0));
        }
        REQUIRE(token(&s, module, "(") && trivia(&s, module) && s.start == binding.start);
    }
    REQUIRE(parameter(&s, module, binding, 1));
    if (!bare) {
        while (!token(&s, module, ")")) {
            REQUIRE(consume(&s, ","));
            if (token(&s, module, ")")) break;
            REQUIRE(parameter(&s, module, binding, 0));
        }
    }
    return (function || token(&s, module, "=>")) && trivia(&s, module) && s.start == s.end;
}

/* Oxc owns the expression. Its span excludes trailing whitespace. */
static int expression_end(span value, int module) {
    span last = value;
    last.start = last.end - 1;
    while (last.start > value.start && (last.bytes[last.start] & 0xc0) == 0x80)
        last.start--;
    return trivia(&last, module) && last.start < last.end;
}

/* Each operation belongs to exactly one parameter. An observed delete or
 * assignment says nothing about the value after other listeners run. */
static int guest_item(span statement, int module, json_t *item, span prefs, span params) {
    span receiver, key, value;
    json_t *target = get(item, "target"), *op = get(item, "op");
    json_t *kind = get(item, "value_kind"), *rhs = get(item, "value_span");
    int deletion = is(op, "delete");
    REQUIRE(json_object_size(item) == 7 && (deletion || is(op, "assign")) &&
            (is(target, "preferences") || is(target, "params")) &&
            read_span(statement, get(item, "receiver_span"), &receiver) &&
            read_span(statement, get(item, "key_span"), &key) &&
            receiver_matches(receiver, is(target, "preferences") ? prefs : params, 0));
    if (deletion) {
        REQUIRE(consume(&statement, "delete") && statement.start < receiver.start &&
                trivia(&statement, module) && json_is_null(kind) && json_is_null(rhs));
    }
    REQUIRE(statement.start == receiver.start);
    statement.start = receiver.end;
    REQUIRE(token(&statement, module, ".") && parameter(&statement, module, key, 1));
    if (!deletion) {
        REQUIRE(token(&statement, module, "=") && trivia(&statement, module) &&
                read_span(statement, rhs, &value) && value.start == statement.start &&
                value.bytes[value.start] != '=' && value.bytes[value.end - 1] != ';' &&
                expression_end(value, module));
        int literal = equal_text(value, "true") || equal_text(value, "false");
        REQUIRE(is(kind, literal ? "boolean" : "dynamic"));
        statement.start = value.end;
    }
    if (statement.start < statement.end) REQUIRE(token(&statement, module, ";"));
    return statement.start == statement.end;
}

static int guest_writes(span listener, span event, span body, span tail, int module,
                        json_t *obj, size_t *left) {
    span prefs, params, middle;
    json_t *items = get(obj, "items"), *between = get(obj, "intervening_span");
    span header = {listener.bytes, event.end, body.start};
    REQUIRE(json_object_size(obj) == 4 && json_array_size(items) &&
            json_array_size(items) <= *left &&
            read_span(header, get(obj, "preferences_binding_span"), &prefs) &&
            read_span(header, get(obj, "params_binding_span"), &params) &&
            token(&header, module, ",") && parameter(&header, module, prefs, 1) &&
            token(&header, module, ",") && parameter(&header, module, params, 1) &&
            !receiver_matches(prefs, params, 0));
    REQUIRE(trivia(&header, module));
    consume(&header, ",");
    REQUIRE(token(&header, module, ")"));
    if (!json_is_null(between)) {
        REQUIRE(read_span(tail, between, &middle) && middle.start == tail.start &&
                consume(&tail, "if") && token(&tail, module, "(") && tail.start < middle.end);
        tail.start = middle.end;
    }
    *left -= json_array_size(items);
    size_t i;
    json_t *item;
    json_array_foreach(items, i, item) {
        span statement;
        size_t previous = tail.start;
        REQUIRE(trivia(&tail, module));
        if (i && tail.bytes[previous - 1] != ';') {
            /* A line break inside a comment also permits semicolon insertion. */
            span gap = {tail.bytes, previous, tail.start};
            int found = 0;
            while (gap.start < gap.end) {
                if (line_break(&gap)) { found = 1; break; }
                gap.start++;
            }
            REQUIRE(found);
        }
        REQUIRE(read_span(tail, get(item, "span"), &statement) &&
                statement.start == tail.start && guest_item(statement, module, item, prefs, params));
        tail.start = statement.end;
    }
    return trivia(&tail, module) && tail.start == tail.end;
}

/* Check the observed statement shape only. A conditional's fallthrough
 * stays opaque, and neither form settles app-wide hook coverage. */
static int rejection(span listener, int module, json_t *obj, json_t *writes, size_t *left) {
    span binding, body, receiver, call, test, ret;
    json_t *condition = get(obj, "condition_span"), *result = get(obj, "return_span");
    REQUIRE(json_object_size(obj) == 6 &&
            read_span(listener, get(obj, "body_span"), &body) &&
            body.end == listener.end && enclosed(body, '{', '}') &&
            read_span(listener, get(obj, "binding_span"), &binding) &&
            listener_header(listener, body, binding, module) &&
            read_span(body, get(obj, "call_span"), &call) &&
            read_span(call, get(obj, "receiver_span"), &receiver) &&
            receiver.start == call.start && receiver_matches(receiver, binding, 0));
    span method = {call.bytes, receiver.end, call.end};
    REQUIRE(token(&method, module, ".") && token(&method, module, "preventDefault") &&
            token(&method, module, "(") && token(&method, module, ")") &&
            method.start == method.end);
    span s = {body.bytes, body.start + 1, body.end - 1};
    int conditional = !json_is_null(condition);
    if (conditional) {
        REQUIRE(read_span(s, condition, &test) && read_span(s, result, &ret) &&
                token(&s, module, "if") && token(&s, module, "(") &&
                trivia(&s, module) && s.start == test.start);
        REQUIRE(expression_end(test, module));
        s.start = test.end;
        REQUIRE(token(&s, module, ")") && token(&s, module, "{"));
    } else REQUIRE(json_is_null(result));
    REQUIRE(trivia(&s, module) && s.start == call.start && call.end <= s.end);
    s.start = call.end;
    REQUIRE(trivia(&s, module));
    consume(&s, ";");
    REQUIRE(trivia(&s, module));
    if (!conditional) return !writes && s.start == s.end;
    REQUIRE(s.start == ret.start && consume(&s, "return"));
    if (s.start < ret.end) REQUIRE(token(&s, module, ";"));
    REQUIRE(s.start == ret.end && token(&s, module, "}") && trivia(&s, module));
    if (writes) return guest_writes(listener, binding, body, s, module, writes, left);
    if (!consume(&s, "else")) return 1;
    /* A following identifier such as elsewhere is not an else clause. */
    REQUIRE(s.start < s.end);
    unsigned c = s.bytes[s.start];
    if (c >= 128) {
        size_t start = s.start;
        return trivia(&s, module) && s.start == start;
    }
    return c == '$' || c == '_' || c == '\\' || (c >= 'a' && c <= 'z') ||
           (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9');
}

static int references(span source, int module, span binding, const span *ctor,
                      json_t *refs, size_t *left) {
    REQUIRE(json_is_array(refs) && json_array_size(refs) <= *left);
    *left -= json_array_size(refs);
    size_t after = ctor ? ctor->end : binding.end;
    size_t i, prev = 0;
    json_t *ref;
    json_array_foreach(refs, i, ref) {
        span receiver;
        json_t *kind = get(ref, "kind");
        json_t *reject = get(ref, "rejection");
        json_t *writes = get(ref, "guest_writes");
        REQUIRE(!writes || reject);
        REQUIRE(!reject || is(kind, "will-attach-webview"));
        REQUIRE(json_object_size(ref) == 4u + !!reject + !!writes && json_is_array(get(ref, "arguments")) &&
                read_span(source, get(ref, "receiver_span"), &receiver) &&
                receiver.start >= prev &&
                (receiver.end <= binding.start || receiver.start >= (ctor ? ctor->start : binding.end)));
        prev = receiver.end;
        int unresolved = is(kind, "unresolved");
        REQUIRE(receiver_matches(receiver, binding, unresolved));
        REQUIRE(receiver.start >= after || receiver.end <= after);
        REQUIRE(unresolved || receiver.start >= after);
        if (unresolved || is(kind, "escape")) {
            REQUIRE(json_is_null(get(ref, "call_span")) && !json_array_size(get(ref, "arguments")));
        } else {
            int attach = is(kind, "will-attach-webview");
            REQUIRE((attach || is(kind, "loadURL")) &&
                    linked_call(source, module, receiver, ref, attach, !ctor));
            if (reject) {
                span listener;
                REQUIRE(read_span(source, json_array_get(get(ref, "arguments"), 1), &listener) &&
                        rejection(listener, module, reject, writes, left));
            }
        }
    }
    return 1;
}

static int instance(span source, int module, span site, json_t *obj, size_t *left) {
    span decl, binding;
    json_t *refs = get(obj, "references");
    REQUIRE(json_object_size(obj) == 3 &&
            read_span(source, get(obj, "declaration_span"), &decl) && decl.end == site.end &&
            read_span(decl, get(obj, "binding_span"), &binding) && binding.start == decl.start &&
            identifier(binding) && binding.end < site.start);
    span gap = {source.bytes, binding.end, site.start};
    REQUIRE(trivia(&gap, module) && consume(&gap, "=") && trivia(&gap, module) &&
            gap.start == gap.end);
    return references(source, module, binding, &site, refs, left);
}

/* The gate identifies the callback's second parameter. Its lexical scope
 * confines all references, even when the enclosing app binding escaped. */
static int contents_listener(span site, int module, span callee, json_t *args,
                             json_t *obj, size_t *left) {
    span event, listener, first, binding;
    span tail = {site.bytes, callee.end, site.end};
    REQUIRE(json_object_size(obj) == 3 && json_array_size(args) == 2 &&
            read_span(site, get(json_array_get(args, 0), "span"), &event) &&
            read_span(site, get(json_array_get(args, 1), "span"), &listener) &&
            (equal_text(event, "'web-contents-created'") ||
             equal_text(event, "\"web-contents-created\"")) &&
            read_span(listener, get(obj, "first_parameter_span"), &first) &&
            read_span(listener, get(obj, "binding_span"), &binding) &&
            listener.start < first.start && first.end < binding.start &&
            binding.end < listener.end && identifier(binding));
    REQUIRE(trivia(&tail, module) && consume(&tail, "(") && trivia(&tail, module) &&
            tail.start == event.start);
    tail.start = event.end;
    REQUIRE(trivia(&tail, module) && consume(&tail, ",") && trivia(&tail, module) &&
            tail.start == listener.start && !consume(&tail, "..."));
    tail.start = listener.end;
    REQUIRE(trivia(&tail, module));
    consume(&tail, ",");
    REQUIRE(trivia(&tail, module) && consume(&tail, ")") && tail.start == tail.end);
    span gap = {listener.bytes, first.end, binding.start};
    REQUIRE(trivia(&gap, module) && consume(&gap, ",") && trivia(&gap, module) &&
            gap.start == gap.end);
    span suffix = {listener.bytes, binding.end, listener.end};
    REQUIRE(trivia(&suffix, module) && (consume(&suffix, ",") || consume(&suffix, ")")));
    return references(listener, module, binding, NULL, get(obj, "references"), left);
}

static int assign_name(span s) {
    span name;
    return s.end - s.start <= MAX_TEXT && ascii_name(&s, &name) && s.start == s.end;
}

/* Check the syntax associated with the gate's symbol links. The overlay
 * and intervening references leave the effective options unknown. */
static int assign_options(span source, int module, span site, json_t *args, json_t *obj,
                          size_t *left) {
    span decl, binding, arg, actual, call, callee, first, overlay;
    json_t *initial = get(obj, "initial"), *refs = get(obj, "references"), *r;
    size_t budget = MAX_PROPERTIES, i;
    REQUIRE(json_object_size(obj) == 8 && json_array_size(args) == 1 &&
            read_span(source, get(obj, "declaration_span"), &decl) && decl.end <= site.start &&
            read_span(decl, get(obj, "binding_span"), &binding) && assign_name(binding) &&
            binding.start == decl.start && read_span(site, get(obj, "argument_span"), &arg) &&
            read_span(site, get(json_array_get(args, 0), "span"), &actual) && same(arg, actual) &&
            receiver_matches(arg, binding, 0) && read_span(decl, get(obj, "call_span"), &call) &&
            call.end == decl.end && binding.end < call.start &&
            read_span(call, get(obj, "callee_span"), &callee) && callee.start == call.start &&
            read_span(call, get(initial, "span"), &first) &&
            read_span(call, get(obj, "source_span"), &overlay) && assign_name(overlay) &&
            json_is_array(refs) && json_array_size(refs) <= *left);
    span gap = {source.bytes, binding.end, call.start}, cursor = call;
    REQUIRE(token(&gap, module, "=") && trivia(&gap, module) && gap.start == gap.end &&
            consume(&cursor, "Object") && token(&cursor, module, ".") &&
            token(&cursor, module, "assign") && cursor.start == callee.end &&
            token(&cursor, module, "(") && trivia(&cursor, module) && cursor.start == first.start &&
            options(source, module, first, initial, &budget, 1));
    cursor.start = first.end;
    REQUIRE(token(&cursor, module, ",") && trivia(&cursor, module) && cursor.start == overlay.start);
    cursor.start = overlay.end;
    REQUIRE(trivia(&cursor, module));
    consume(&cursor, ",");
    REQUIRE(token(&cursor, module, ")") && cursor.start == cursor.end);

    *left -= json_array_size(refs);
    span between = {source.bytes, decl.end, site.start};
    json_array_foreach(refs, i, r) {
        span expr, receiver, key;
        json_t *kind = get(r, "kind");
        int other = is(kind, "other");
        REQUIRE(json_object_size(r) == 5 && read_span(between, get(r, "span"), &expr) &&
                read_span(expr, get(r, "receiver_span"), &receiver) && receiver.start == expr.start &&
                receiver_matches(receiver, binding, other));
        between.start = receiver.end;
        if (other) {
            REQUIRE(same(expr, receiver) && json_is_null(get(r, "key")) &&
                    json_is_null(get(r, "key_span")));
            continue;
        }
        REQUIRE(read_span(expr, get(r, "key_span"), &key) && assign_name(key) &&
                static_member(receiver, key, module) && text_matches(key, get(r, "key"), 0));
        if (is(kind, "read")) {
            span after = {source.bytes, key.end, site.start};
            REQUIRE(expr.end == key.end && trivia(&after, module));
            if (consume(&after, "=")) REQUIRE(consume(&after, "="));
        } else {
            span rest = {source.bytes, key.end, expr.end};
            REQUIRE(is(kind, "assign") && token(&rest, module, "=") &&
                    !consume(&rest, "=") && !consume(&rest, ">") &&
                    trivia(&rest, module) && rest.start < rest.end);
        }
    }
    return 1;
}

static int validate_row(span source, int module, json_t *r, size_t *prev, size_t *left) {
    span site, receiver, callee, decl = {NULL, 0, 0}, binding, literal, key = {NULL, 0, 0},
                                 method = {NULL, 0, 0};
    json_t *inv = get(r, "invocation"), *args = get(r, "arguments"), *why = get(r, "reason");
    json_t *owner = get(r, "owner"), *member = get(r, "member"), *opts = get(r, "options");
    json_t *command = get(r, "command_line"), *registration = get(r, "schemes");
    int named = module || get(r, "destructured") != NULL;
    int attributed = is(get(r, "disposition"), "attributed");
    int ctor = is(inv, "new"), call = is(inv, "call");
    json_t *win = get(r, "instance");
    json_t *contents = get(r, "web_contents_created");
    json_t *assign = get(r, "assign_options");
    REQUIRE(!assign || (attributed && ctor && is(owner, "BrowserWindow") && json_is_null(opts)));
    REQUIRE(!win || (attributed && ctor && is(owner, "BrowserWindow")));
    REQUIRE(json_object_size(r) == 16u + !!assign + !!win + !!contents + 3u * named + !!command + !!registration &&
            range(source, get(r, "start"), get(r, "end"), &site) && site.start >= *prev &&
            read_span(site, get(r, "receiver_span"), &receiver));
    *prev = site.start;
    if (ctor) {
        REQUIRE(receiver.start >= site.start + 4 && !memcmp(site.bytes + site.start, "new", 3));
    } else
        REQUIRE(site.start == receiver.start);
    if (ctor || call) {
        REQUIRE(read_span(site, get(r, "callee_span"), &callee) && callee.start == receiver.start &&
                callee.end >= receiver.end && (!call || callee.end < site.end) &&
                arguments(site, callee, args, 0, call && !attributed, module));
    } else {
        REQUIRE(json_is_null(inv) && json_is_null(get(r, "callee_span")) && json_is_null(args));
        callee = site;
    }
    if (named) {
        REQUIRE(json_is_true(get(r, module ? "esm_named" : "destructured")));
        if (!json_is_null(get(r, "method_span")))
            REQUIRE(read_span(callee, get(r, "method_span"), &method) &&
                    receiver.end < method.start);
        else
            REQUIRE(same(receiver, callee));
    }
    if (json_is_null(get(r, "literal"))) {
        REQUIRE((is(why, "shadowed_alias") || is(why, "ambiguous_initializer")) &&
                json_is_null(get(r, "binding_span")) && json_is_null(get(r, "declaration_span")) &&
                (!named || json_is_null(get(r, "export_span"))));
    } else {
        REQUIRE(!is(why, "shadowed_alias") &&
                read_span(source, get(r, "declaration_span"), &decl) &&
                read_span(decl, get(r, "literal"), &literal) && quoted(literal) &&
                (!plain(literal) || equal_text(literal, "'electron'") ||
                 equal_text(literal, "\"electron\"")) &&
                read_span(decl, get(r, "binding_span"), &binding));
        if (named && !json_is_null(get(r, "export_span")))
            REQUIRE(read_span(decl, get(r, "export_span"), &key));
        if (attributed || command || contents) {
            const char *prefix = module ? "import" : "const";
            REQUIRE(decl.end - decl.start > strlen(prefix) &&
                    !memcmp(decl.bytes + decl.start, prefix, strlen(prefix)) && plain(literal) &&
                    identifier(receiver) && binding.end < literal.start &&
                    (module || require_initializer(decl, binding, literal, named)) &&
                    binding.end - binding.start == receiver.end - receiver.start &&
                    !memcmp(binding.bytes + binding.start, receiver.bytes + receiver.start,
                            binding.end - binding.start) &&
                    (decl.end <= site.start || (module && site.end <= decl.start)));
        }
    }
    if (contents) {
        REQUIRE(call && !command && !registration && decl.bytes);
        if (attributed)
            REQUIRE(is(owner, "app") && is(member, ".on"));
        else
            REQUIRE(module && is(why, "namespace_escape") && key.bytes && equal_text(key, "app") &&
                    (same(key, binding) || key.end < binding.start) &&
                    method.bytes && equal_text(method, "on") && method.end == callee.end &&
                    static_member(receiver, method, module));
        REQUIRE(contents_listener(site, module, callee, args, contents, left));
    }
    if (!attributed) {
        REQUIRE(is(get(r, "disposition"), "unresolved") && reason_known(why, module, named) &&
                json_is_null(owner) && json_is_null(member) && json_is_null(get(r, "owner_span")) &&
                json_is_null(get(r, "member_span")) && json_is_null(opts) && !registration);
        if (module && !json_is_null(get(r, "literal")))
            REQUIRE(key.bytes);
        if (is(why, "implicit_arguments"))
            REQUIRE(ctor && callee.end == site.end);
        if (is(why, "constructor_chain"))
            REQUIRE(ctor && callee.end < site.end);
        return !command || (!named && json_is_null(inv) && is(why, "noncall") &&
                            command_line(source, site, receiver, command));
    }
    span o, m;
    REQUIRE(json_is_null(why) && (call || ctor) && callee.end < site.end && !command &&
            read_span(named ? decl : callee, get(r, "owner_span"), &o) &&
            json_string_length(owner) > 0);
    if (named) {
        REQUIRE(same(o, key) && (same(key, binding) || key.end < binding.start) &&
                json_string_length(owner) <= MAX_TEXT &&
                (module ? !is(owner, "default") : !is(owner, "__proto__")));
    } else
        REQUIRE(static_member(receiver, o, module));
    int literal_key = named && !module && quoted(o);
    REQUIRE((literal_key || identifier(o)) && text_matches(o, owner, literal_key));
    if (ctor) {
        REQUIRE(json_is_null(member) && json_is_null(get(r, "member_span")) && !registration &&
                (named ? module && is(owner, "BrowserWindow") && same(receiver, callee)
                       : o.end == callee.end));
        if (win) REQUIRE(instance(source, module, site, win, left));
        if (assign) return assign_options(source, module, site, args, assign, left);
        span first;
        if (json_is_null(opts))
            return 1;
        if (is(owner, "BrowserWindow") && json_array_size(args) &&
            read_span(site, get(json_array_get(args, 0), "span"), &first) &&
            enclosed(first, '{', '}')) {
            size_t budget = MAX_PROPERTIES;
            return options(source, module, first, opts, &budget, 1);
        }
        return 0;
    }
    REQUIRE(json_is_null(opts) && read_span(callee, get(r, "member_span"), &m) &&
            m.end == callee.end && (!named || same(method, m)) &&
            static_member(named ? receiver : o, m, module) && json_is_string(member) &&
            json_string_value(member)[0] == '.' && identifier(m) &&
            json_string_length(member) == m.end - m.start + 1 &&
            equal_text(m, json_string_value(member) + 1));
    if (is(owner, "protocol") && is(member, ".registerSchemesAsPrivileged"))
        return schemes(source, args, registration);
    return !registration;
}

static int validate(json_t *doc, int code, span source, int module) {
    json_t *status = get(doc, "status"), *uses = get(doc, "uses"), *r;
    REQUIRE(json_object_size(doc) == 3 && json_is_false(get(doc, "coverage_closed")) &&
            json_is_array(uses) && json_array_size(uses) <= MAX_USES);
    if (code)
        return !json_array_size(uses) &&
               ((code == 1 && (is(status, "invalid") || is(status, "unread"))) ||
                (code == 2 && is(status, "resource")));
    REQUIRE(is(status, "parsed"));
    json_t *utf8 = json_stringn((const char *)source.bytes, source.end);
    REQUIRE(utf8);
    json_decref(utf8);
    size_t i, prev = 0;
    size_t left = MAX_USES - json_array_size(uses);
    json_array_foreach(uses, i, r) {
        size_t previous = prev;
        REQUIRE(validate_row(source, module, r, &prev, &left));
        /* The two script passes can retain a namespace row and a
         * destructured diagnostic for the same reference, in that order. */
        if (i && prev == previous) {
            json_t *last = json_array_get(uses, i - 1);
            REQUIRE(!module && !get(last, "destructured") && get(r, "destructured") &&
                    json_equal(get(last, "receiver_span"), get(r, "receiver_span")) &&
                    (is(get(last, "disposition"), "unresolved") ||
                     is(get(r, "disposition"), "unresolved")));
        }
    }
    return 1;
}

json_t *euj_parse(const char *buf, size_t len, int code, const unsigned char *bytes, size_t size,
                  const char *mode) {
    if (!buf || !len || len > MAX_OUTPUT || buf[len - 1] != '\n' || (!bytes && size) ||
        size > MAX_SOURCE || !mode || (strcmp(mode, "script") && strcmp(mode, "module")))
        return NULL;
    int string = 0;
    for (size_t i = 0; i < len - 1; i++) {
        if (string && buf[i] == '\\')
            i++;
        else if (buf[i] == '"')
            string = !string;
        else if (!string && (unsigned char)buf[i] <= ' ')
            return NULL;
    }
    json_t *doc = json_loadb(buf, len - 1, JSON_REJECT_DUPLICATES | JSON_ALLOW_NUL, NULL);
    span source = {bytes ? bytes : (const unsigned char *)"", 0, size};
    if (!doc || !validate(doc, code, source, !strcmp(mode, "module"))) {
        json_decref(doc);
        return NULL;
    }
    return doc;
}
