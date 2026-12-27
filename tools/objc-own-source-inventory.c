/* objc-own-source-inventory.c -- a receipt of the Objective-C sends in an artifact's own preprocessed units, each at
 * the position the compiler gives its call. The format and the options are in cli/drydock-objc.c's header
 * (own-receipt). A receipt is worse for a wrong row than for a missing one, so whatever this can't read is blocked. */
/* objc-source-inventory.c's bytes are its receipts' identity, so its helpers are shared by including it. */
#define main objc_source_inventory_unused_main
#include "objc-source-inventory.c"
#undef main

#define OWN_INPUT_MAX (16u << 20)
#define COLUMN_MAX 100000u
#define UNIT_DIR "/own-source/"   /* no such directory: each unit is parsed from memory, under this name */

static void refuse(const char *format, ...) __attribute__((noreturn, format(printf, 1, 2)));
static void refuse(const char *format, ...) {
    va_list ap;
    fprintf(stderr, "objc-own-source-inventory: ");
    va_start(ap, format);
    vfprintf(stderr, format, ap);
    va_end(ap);
    fputc('\n', stderr);
    exit(4);
}

/* spec: RFC 1321 */
static void md5_block(uint32_t h[4], const unsigned char *b) {
    static const uint32_t K[64] = {
        0xd76aa478, 0xe8c7b756, 0x242070db, 0xc1bdceee, 0xf57c0faf, 0x4787c62a, 0xa8304613, 0xfd469501,
        0x698098d8, 0x8b44f7af, 0xffff5bb1, 0x895cd7be, 0x6b901122, 0xfd987193, 0xa679438e, 0x49b40821,
        0xf61e2562, 0xc040b340, 0x265e5a51, 0xe9b6c7aa, 0xd62f105d, 0x02441453, 0xd8a1e681, 0xe7d3fbc8,
        0x21e1cde6, 0xc33707d6, 0xf4d50d87, 0x455a14ed, 0xa9e3e905, 0xfcefa3f8, 0x676f02d9, 0x8d2a4c8a,
        0xfffa3942, 0x8771f681, 0x6d9d6122, 0xfde5380c, 0xa4beea44, 0x4bdecfa9, 0xf6bb4b60, 0xbebfbc70,
        0x289b7ec6, 0xeaa127fa, 0xd4ef3085, 0x04881d05, 0xd9d4d039, 0xe6db99e5, 0x1fa27cf8, 0xc4ac5665,
        0xf4292244, 0x432aff97, 0xab9423a7, 0xfc93a039, 0x655b59c3, 0x8f0ccc92, 0xffeff47d, 0x85845dd1,
        0x6fa87e4f, 0xfe2ce6e0, 0xa3014314, 0x4e0811a1, 0xf7537e82, 0xbd3af235, 0x2ad7d2bb, 0xeb86d391};
    static const unsigned char R[4][4] = {{7, 12, 17, 22}, {5, 9, 14, 20}, {4, 11, 16, 23}, {6, 10, 15, 21}};
    uint32_t w[16], a = h[0], x = h[1], c = h[2], d = h[3], f, t;
    int i, g;
    for (i = 0; i < 16; i++) w[i] = b[4 * i] | (uint32_t)b[4 * i + 1] << 8 | (uint32_t)b[4 * i + 2] << 16 | (uint32_t)b[4 * i + 3] << 24;
    for (i = 0; i < 64; i++) {
        switch (i / 16) {
        case 0: f = (x & c) | (~x & d); g = i; break;
        case 1: f = (d & x) | (~d & c); g = (5 * i + 1) % 16; break;
        case 2: f = x ^ c ^ d; g = (3 * i + 5) % 16; break;
        default: f = c ^ (x | ~d); g = 7 * i % 16; break;
        }
        t = a + f + K[i] + w[g];
        a = d; d = c; c = x;
        x += t << R[i / 16][i % 4] | t >> (32 - R[i / 16][i % 4]);
    }
    h[0] += a; h[1] += x; h[2] += c; h[3] += d;
}
static void md5(const void *p, size_t n, char out[33]) {
    uint32_t h[4] = {0x67452301, 0xefcdab89, 0x98badcfe, 0x10325476};
    const unsigned char *s = p;
    unsigned char tail[128] = {0};
    size_t i, left = n % 64, len = left < 56 ? 64 : 128;
    for (i = 0; i + 64 <= n; i += 64) md5_block(h, s + i);
    if (left) memcpy(tail, s + i, left);
    tail[left] = 0x80;
    for (i = 0; i < 8; i++) tail[len - 8 + i] = (unsigned char)((uint64_t)n * 8 >> (8 * i));
    for (i = 0; i < len; i += 64) md5_block(h, tail + i);
    for (i = 0; i < 16; i++) snprintf(out + 2 * i, 3, "%02x", (unsigned)(h[i / 4] >> (8 * (i % 4)) & 0xff));
}

typedef struct { unsigned line, col, offset; } Place;
typedef struct { Place start, end; } Span;
typedef struct { Place at; Span expr; int unmodelled; char *text; } Send;
typedef struct { char *selector, *cls, *protocol; CXCursor decl; int direct; } Method;   /* CLS or PROTOCOL is NULL */
typedef struct { char *name, *super; } Class;
typedef struct { char *cls, *protocol, *adopts; } Adoption;   /* by a class, or by a protocol that inherits it; the other is NULL */
typedef struct {
    CXTranslationUnit tu;
    const char *label, *buf;
    size_t size;
    Send *sends; size_t nsends, capsends;
    Place *calls; size_t ncalls, capcalls;   /* where each call that isn't a send by name starts */
    unsigned *supers; size_t nsupers, capsupers;   /* offsets of each `super`, and of the `[` before one, ascending */
    int directs;   /* whether a token could make a method direct */
    unsigned *cleanups; size_t ncleanups, capcleanups;   /* offsets of each cleanup attribute's name, ascending */
    int cleanup_pragma;   /* whether one is in a #pragma, which gives it to variables anywhere */
    int declared;   /* whether these four are read */
    Method *methods; size_t nmethods, capmethods;
    Class *classes; size_t nclasses, capclasses;   /* each class that has a superclass */
    Adoption *adoptions; size_t nadoptions, capadoptions;
    unsigned *direct_properties; size_t ndirect_properties, capdirect_properties;   /* the offset of each @property(direct)'s name */
    char **protocols; size_t nprotocols, capprotocols;   /* those that a send row names, and those they inherit from */
} Unit;

/* ARRAY with room for one more after its N */
static void *room(void *array, size_t n, size_t *cap, size_t size) {
    if (n < *cap) return array;
    *cap = *cap ? *cap * 2 : 256;
    if (!(array = realloc(array, *cap * size))) refuse("out of memory");
    return array;
}
static Place place(CXSourceLocation loc) {
    Place p;
    clang_getExpansionLocation(loc, NULL, &p.line, &p.col, &p.offset);
    return p;
}
static Span span(CXCursor c) {
    CXSourceRange r = clang_getCursorExtent(c);
    Span s;
    s.start = place(clang_getRangeStart(r));
    s.end = place(clang_getRangeEnd(r));
    return s;
}
static char *taken(CXString s) {
    char *r = copy(clang_getCString(s) ? clang_getCString(s) : "");
    clang_disposeString(s);
    return r;
}

/* ---- what is refused before the walk ---- */

/* Whatever makes the compiler's lines and tokens differ from their bytes, and so could hide a directive from scan_tokens.
 * `clang -E -P` leaves the last three only inside a literal. */
static void check_bytes(const char *label, const char *buf, size_t size) {
    size_t i, end;
    unsigned line = 1;
    for (i = 0; i < size; i++) {
        if (buf[i] == '\n') line++;
        else if (!buf[i]) refuse("%s:%u: a NUL byte; remove it, or leave this unit out", label, line);
        else if (buf[i] == '\r') refuse("%s:%u: a carriage return; end lines with a newline alone, or leave this unit out", label, line);
        else if (size - i >= 3 && !memcmp(buf + i, "?\?/", 3))
            refuse("%s:%u: the trigraph ?\?/, a backslash to some compilers; rewrite the string, or leave this unit out", label, line);
        else if (buf[i] == '\\') {
            for (end = i + 1; end < size && (buf[end] == ' ' || (buf[end] >= '\t' && buf[end] <= '\f' && buf[end] != '\n')); end++) ;
            if (end < size && buf[end] == '\n')
                refuse("%s:%u: a backslash continues this line; rewrite the string, or leave this unit out", label, line);
        }
    }
}
/* Every directive but #pragma is refused: a preprocessed unit has none, and one here could move a line or include text. */
static void scan_tokens(Unit *u) {
    CXToken *toks = NULL;
    unsigned nt = 0, i, directive_line = 0, bracket = 0;
    enum { NONE, HASH, PRAGMA, CLANG } state = NONE;
    char before = 0;   /* the last token, when it is `@` or `[` */
    unsigned depth = 0;   /* the parentheses open in an __attribute__ */
    int opening = 0, scoped = 0;   /* whether the last token was __attribute__; was `::` */
    clang_tokenize(u->tu, clang_getCursorExtent(clang_getTranslationUnitCursor(u->tu)), &toks, &nt);
    for (i = 0; i < nt; i++) {
        CXString spelling = clang_getTokenSpelling(u->tu, toks[i]);
        const char *s = clang_getCString(spelling);
        Place p = place(clang_getTokenLocation(u->tu, toks[i]));
        if (!s) refuse("%s:%u: an unreadable token", u->label, p.line);
        /* #pragma mark takes its line as text, so a comment or raw string that opens there hides code the compiler sees. */
        if (p.line == directive_line && strchr(s, '\n')) refuse("%s:%u: a token opened in a #pragma runs past its line", u->label, p.line);
        if (!strncmp(s, "//", 2) || !strncmp(s, "/*", 2)) {
            clang_disposeString(spelling);
            continue;
        }
        if (state == HASH && strcmp(s, "pragma")) refuse("%s:%u: a preprocessor directive other than #pragma", u->label, directive_line);
        if ((state == CLANG && !strcmp(s, "module")) || (before == '@' && !strcmp(s, "import")))
            refuse("%s:%u: a module import", u->label, p.line);
        state = state == HASH ? PRAGMA : state == PRAGMA && !strcmp(s, "clang") ? CLANG : NONE;
        /* Any # on a line, not only its first token: a Unicode space is a token here, and whitespace to the compiler. */
        if ((!strcmp(s, "#") || !strcmp(s, "%:")) && p.line != directive_line) { state = HASH; directive_line = p.line; }
        if (!strcmp(s, "_Pragma")) refuse("%s:%u: _Pragma, which preprocessing replaces", u->label, p.line);
        if (!strcmp(s, "objc_runtime_name") || !strcmp(s, "__objc_runtime_name__"))
            refuse("%s:%u: %s gives a class another name in the binary", u->label, p.line, s);
        u->directs |= !strcmp(s, "direct") || strstr(s, "objc_direct") != NULL;
        if ((depth || scoped) && (!strcmp(s, "cleanup") || !strcmp(s, "__cleanup__"))) {
            u->cleanups = room(u->cleanups, u->ncleanups, &u->capcleanups, sizeof *u->cleanups);
            u->cleanups[u->ncleanups++] = p.offset;
            u->cleanup_pragma |= p.line == directive_line;
        }
        scoped = !strcmp(s, "::");
        if (!strcmp(s, "(")) depth += depth || opening;
        else if (!strcmp(s, ")")) depth -= depth > 0;
        opening = !strcmp(s, "__attribute__") || !strcmp(s, "__attribute");
        if (!strcmp(s, "super")) {
            u->supers = room(u->supers, u->nsupers + 1, &u->capsupers, sizeof *u->supers);
            if (before == '[') u->supers[u->nsupers++] = bracket;
            u->supers[u->nsupers++] = p.offset;
        }
        before = !strcmp(s, "@") ? '@' : !strcmp(s, "[") || !strcmp(s, "<:") ? '[' : 0;
        if (before == '[') bracket = p.offset;
        clang_disposeString(spelling);
    }
    if (state == HASH) refuse("%s:%u: a preprocessor directive other than #pragma", u->label, directive_line);
    if (toks) clang_disposeTokens(u->tu, toks, nt);
}
static void inclusion(CXFile f, CXSourceLocation *stack, unsigned depth, CXClientData data) {
    const Unit *u = data;
    char *name = taken(clang_getFileName(f));
    (void)stack;
    if (depth) refuse("%s includes %s", u->label, name);
    free(name);
}
static void check_diagnostics(const Unit *u) {
    unsigned d;
    for (d = 0; d < clang_getNumDiagnostics(u->tu); d++) {
        CXDiagnostic g = clang_getDiagnostic(u->tu, d);
        if (clang_getDiagnosticSeverity(g) >= CXDiagnostic_Error) {
            char *t = taken(clang_formatDiagnostic(g, clang_defaultDiagnosticDisplayOptions()));
            if (!strncmp(t, UNIT_DIR, strlen(UNIT_DIR))) refuse("%s", t + strlen(UNIT_DIR));
            refuse("%s: %s", u->label, t);
        }
        clang_disposeDiagnostic(g);
    }
}

/* ---- rows ---- */

/* What the source says of a send's receiver: CLS is NULL for a blocked row, and TYPE is then why. */
typedef struct { char *cls, *type; const char *kind, *state; int qualified; } Receiver;   /* QUALIFIED: a C<P> *, CLS being C */

static Receiver blocked(const char *why) {
    Receiver r = {NULL, copy(why), "?", "blocked", 0};
    return r;
}
/* Whether T is an id<...>, and *OBJECT then what it points to. */
static int is_protocol_id(CXType t, CXType *object) {
    CXType c = clang_getCanonicalType(t);
    return c.kind == CXType_ObjCObjectPointer && (*object = clang_getPointeeType(c)).kind == CXType_ObjCObject &&
           clang_Type_getObjCObjectBaseType(*object).kind == CXType_ObjCId && clang_Type_getNumObjCProtocolRefs(*object);
}
static Receiver receiver(CXType t) {
    Receiver r = blocked("");
    CXType c;
    int meta;
    free(r.type);
    r.type = taken(clang_getTypeSpelling(t));
    if ((r.cls = receiver_class(t, &meta))) {
        r.kind = meta ? "+" : "-";
        r.state = "typed";
        c = clang_getPointeeType(clang_getCanonicalType(t));
        r.qualified = c.kind == CXType_ObjCObject && clang_Type_getNumObjCProtocolRefs(c);
    } else if (is_protocol_id(t, &c)) {
        unsigned i, n = clang_Type_getNumObjCProtocolRefs(c);
        char **names = allocate(n * sizeof *names);
        for (i = 0; i < n; i++) names[i] = taken(clang_getCursorSpelling(clang_Type_getObjCProtocolDecl(c, i)));
        qsort(names, n, sizeof *names, compare);
        r.cls = copy("");
        for (i = 0; i < n; i++) {
            char *longer = format("%s%s%s", r.cls, i ? "," : "", names[i]);
            free(r.cls); free(names[i]);
            r.cls = longer;
        }
        free(names);
        r.kind = "-";
        r.state = "protocol";
    }
    return r;
}
static int name_char(char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '$' || (c & 0x80);
}
static int selector_ok(const char *s) {
    if (!*s) return 0;
    while (name_char(*s) || *s == ':') s++;
    return !*s;
}
static void name_protocol(Unit *u, const char *name, size_t length) {
    char *s = allocate(length + 1);
    size_t i;
    memcpy(s, name, length);
    for (i = 0; i < u->nprotocols; i++) if (!strcmp(u->protocols[i], s)) { free(s); return; }
    u->protocols = room(u->protocols, u->nprotocols, &u->capprotocols, sizeof *u->protocols);
    u->protocols[u->nprotocols++] = s;
}
static int class_declares(Unit *u, const char *cls, const char *selector);
/* Adds the row of C's send at AT, and frees R and SELECTOR (NULL for one that can't be read). */
static void emit_send(Unit *u, CXCursor c, Place at, const char *form, char *selector, Receiver r) {
    Send *s;
    char *t;
    const char *why = NULL;
    if (selector && !selector_ok(selector)) { free(selector); selector = NULL; }
    if (at.col > COLUMN_MAX) { at.col = COLUMN_MAX; why = "a column over 100000"; }
    else if (!selector && r.cls) why = "no readable selector";
    else if (r.qualified && !class_declares(u, r.cls, selector)) why = "a method of its protocols";
    if (why) { free(r.cls); free(r.type); r = blocked(why); }
    for (t = r.type; *t; t++) if (*t == '\t' || *t == '\n') *t = ' ';
    if (!strcmp(r.state, "protocol"))
        for (t = r.cls; *t; t += strcspn(t, ","), t += *t == ',') name_protocol(u, t, strcspn(t, ","));
    u->sends = room(u->sends, u->nsends, &u->capsends, sizeof *u->sends);
    s = &u->sends[u->nsends++];
    s->at = at;
    s->expr = span(c);
    s->unmodelled = !strcmp(form, "unmodelled");
    s->text = format("send\t%s\t%u:%u\t%s\t%s\t%s\t%s\t%s\t%s", u->label, at.line, at.col, form, r.kind, selector ? selector : "?",
                     r.cls ? r.cls : "-", r.state, *r.type ? r.type : "-");
    free(selector); free(r.cls); free(r.type);
}

/* ---- expressions ---- */

/* C's only expression child, or a null cursor. */
static CXCursor only_child(CXCursor c) {
    CXCursor e[2];
    e[0] = e[1] = clang_getNullCursor();
    clang_visitChildren(c, only_expr, e);
    return clang_Cursor_isNull(e[1]) ? e[0] : clang_getNullCursor();
}
/* What C implicitly casts, or a null cursor. A literal and va_arg are UnexposedExprs too, but wider than their child. */
static CXCursor implicit_operand(CXCursor c) {
    CXCursor e;
    Span a, b;
    if (clang_getCursorKind(c) != CXCursor_UnexposedExpr || clang_Cursor_isNull(e = only_child(c))) return clang_getNullCursor();
    a = span(c); b = span(e);
    return a.start.offset == b.start.offset && a.end.offset == b.end.offset ? e : clang_getNullCursor();
}
/* C without its parentheses, implicit casts and (if CASTS) explicit ones. */
static CXCursor strip(CXCursor c, int casts) {
    for (;;) {
        enum CXCursorKind k = clang_getCursorKind(c);
        CXCursor e = k == CXCursor_ParenExpr || (casts && k == CXCursor_CStyleCastExpr) ? only_child(c) : implicit_operand(c);
        if (clang_Cursor_isNull(e)) return c;
        c = e;
    }
}
static int is_pseudo_object(CXCursor c) {
    char *t = taken(clang_getTypeSpelling(clang_getCursorType(c)));
    int yes = !strcmp(t, "<pseudo-object type>");
    free(t);
    return yes;
}
static int is_property(CXCursor c) {
    enum CXCursorKind k = clang_getCursorKind(clang_getCursorReferenced(c));
    return clang_getCursorKind(c) == CXCursor_MemberRefExpr &&
           (k == CXCursor_ObjCPropertyDecl || k == CXCursor_ObjCInstanceMethodDecl || k == CXCursor_ObjCClassMethodDecl);
}
static int by_offset(const void *x, const void *y) {
    unsigned a = *(const unsigned *)x, b = *(const unsigned *)y;
    return a < b ? -1 : a > b;
}
/* Whether C starts with `super` or `[super`. */
static int is_super(const Unit *u, CXCursor c) {
    unsigned at = span(c).start.offset;
    return u->nsupers && bsearch(&at, u->supers, u->nsupers, sizeof at, by_offset) != NULL;
}

/* The NSNumber method that boxes a value of type T, or NULL: clang chooses by the names BOOL, NSInteger and NSUInteger,
 * and libclang can't look for one through __auto_type or __typeof__. */
static char *number_selector(CXType t) {
    static const struct { enum CXTypeKind kind; const char *selector; } KINDS[] = {
        {CXType_Bool, "numberWithBool:"}, {CXType_Char_S, "numberWithChar:"}, {CXType_SChar, "numberWithChar:"},
        {CXType_Char_U, "numberWithUnsignedChar:"}, {CXType_UChar, "numberWithUnsignedChar:"}, {CXType_Short, "numberWithShort:"},
        {CXType_UShort, "numberWithUnsignedShort:"}, {CXType_Int, "numberWithInt:"}, {CXType_UInt, "numberWithUnsignedInt:"},
        {CXType_Long, "numberWithLong:"}, {CXType_ULong, "numberWithUnsignedLong:"}, {CXType_LongLong, "numberWithLongLong:"},
        {CXType_ULongLong, "numberWithUnsignedLongLong:"}, {CXType_Float, "numberWithFloat:"}, {CXType_Double, "numberWithDouble:"}};
    static const struct { const char *name, *selector; } NAMES[] = {
        {"BOOL", "numberWithBool:"}, {"NSInteger", "numberWithInteger:"}, {"NSUInteger", "numberWithUnsignedInteger:"}};
    size_t i;
    if (clang_getCanonicalType(t).kind == CXType_Enum) t = clang_getEnumDeclIntegerType(clang_getTypeDeclaration(clang_getCanonicalType(t)));
    while (t.kind == CXType_Typedef) {
        CXCursor d = clang_getTypeDeclaration(t);
        char *name = taken(clang_getCursorSpelling(d));
        for (i = 0; i < sizeof NAMES / sizeof *NAMES && strcmp(name, NAMES[i].name); i++) ;
        free(name);
        if (i < sizeof NAMES / sizeof *NAMES) return copy(NAMES[i].selector);
        t = clang_getTypedefDeclUnderlyingType(d);
    }
    for (i = 0; i < sizeof KINDS / sizeof *KINDS; i++) if (t.kind == KINDS[i].kind) return copy(KINDS[i].selector);
    return NULL;
}
/* @[...], @{...}, @(...) and @1: the class is the literal's own type. */
static void literal(Unit *u, CXCursor c) {
    Receiver r = receiver(clang_getCursorType(c));
    char *selector = NULL;
    if (r.cls && !strcmp(r.cls, "NSArray")) selector = copy("arrayWithObjects:count:");
    else if (r.cls && !strcmp(r.cls, "NSDictionary")) selector = copy("dictionaryWithObjects:forKeys:count:");
    else if (r.cls && !strcmp(r.cls, "NSString")) selector = copy("stringWithUTF8String:");
    else if (r.cls && !strcmp(r.cls, "NSValue")) selector = copy("valueWithBytes:objCType:");
    else if (r.cls && !strcmp(r.cls, "NSNumber")) {
        CXCursor value = only_child(c), ref;
        if (!clang_Cursor_isNull(value)) {
            CXType t = clang_getCursorType(value);
            /* Dot syntax without a @property refers to the getter itself. A @property's own type isn't its getter's when a
             * subclass or category declares another, so that stays a pseudo-object, which has no selector here. */
            if (is_property(strip(value, 0)) && clang_getCursorKind(ref = clang_getCursorReferenced(strip(value, 0))) != CXCursor_ObjCPropertyDecl)
                t = clang_getCursorResultType(ref);
            selector = number_selector(t);
        }
    }
    if (r.cls) r.kind = "+";
    emit_send(u, c, span(c).start, "literal", selector, r);
}

/* ---- what a property or a subscript evaluates to ---- */

typedef struct { enum CXCursorKind kind; CXCursor found; } Find;
static enum CXChildVisitResult find_kind(CXCursor c, CXCursor parent, CXClientData data) {
    Find *f = data;
    (void)parent;
    if (clang_getCursorKind(c) != f->kind) return CXChildVisit_Continue;
    f->found = c;
    return CXChildVisit_Break;
}
/* The name that C's first child of KIND refers to, or NULL. */
static char *child_refers_to(CXCursor c, enum CXCursorKind kind) {
    Find f;
    f.kind = kind;
    f.found = clang_getNullCursor();
    clang_visitChildren(c, find_kind, &f);
    return clang_Cursor_isNull(f.found) ? NULL : taken(clang_getCursorSpelling(clang_getCursorReferenced(f.found)));
}
/* The class that C, an @interface, @implementation or category, is of, or NULL. */
static char *class_of(CXCursor c) {
    switch (clang_getCursorKind(c)) {
    case CXCursor_ObjCInterfaceDecl: case CXCursor_ObjCImplementationDecl: return taken(clang_getCursorSpelling(c));
    case CXCursor_ObjCCategoryDecl: case CXCursor_ObjCCategoryImplDecl: return child_refers_to(c, CXCursor_ObjCClassRef);
    default: return NULL;
    }
}
typedef struct { const Unit *u; const char *name; size_t length; int found; } Attribute;
static enum CXChildVisitResult find_attribute(CXCursor c, CXCursor parent, CXClientData data) {
    Attribute *a = data;
    Span s = span(c);
    size_t at;
    (void)parent;
    if (clang_getCursorKind(c) != CXCursor_UnexposedAttr) return CXChildVisit_Continue;
    for (at = s.start.offset; at + a->length <= s.end.offset; at++) a->found |= !memcmp(a->u->buf + at, a->name, a->length);
    return a->found ? CXChildVisit_Break : CXChildVisit_Continue;
}
static int has_attribute(const Unit *u, CXCursor c, const char *name) {
    Attribute a;
    a.u = u; a.name = name; a.length = strlen(name); a.found = 0;
    clang_visitChildren(c, find_attribute, &a);
    return a.found;
}
/* Whether the property C says `direct` in its parentheses: libclang has no flag for it. */
static int says_direct(const Unit *u, CXCursor c) {
    CXToken *toks = NULL;
    unsigned nt = 0, i;
    int found = 0, end = 0;
    clang_tokenize(u->tu, clang_getCursorExtent(c), &toks, &nt);
    for (i = 2; i < nt && !found && !end; i++) {   /* after @property */
        char *s = taken(clang_getTokenSpelling(u->tu, toks[i]));
        found = !strcmp(s, "direct");
        end = !strcmp(s, ")") || (i == 2 && strcmp(s, "("));
        free(s);
    }
    if (toks) clang_disposeTokens(u->tu, toks, nt);
    return found;
}
typedef struct { Unit *u; const char *cls, *protocol; int direct; } Container;   /* DIRECT: marked objc_direct_members */
/* Whether REF names a protocol that the declaration OF adopts, and not one inside a type argument, as in `: Box<id<P>>`. */
static int is_adopted(const Unit *u, CXCursor of, CXCursor ref) {
    size_t at = place(clang_getCursorLocation(of)).offset, end = span(ref).start.offset;
    int depth = 0;
    for (; at < end; at++) depth += (u->buf[at] == '<') - (u->buf[at] == '>');
    return depth == 1;
}
static enum CXChildVisitResult read_method(CXCursor c, CXCursor parent, CXClientData data) {
    Container *in = data;
    Unit *u = in->u;
    Method *m;
    if (u->directs && clang_getCursorKind(c) == CXCursor_ObjCPropertyDecl && says_direct(u, c)) {
        u->direct_properties = room(u->direct_properties, u->ndirect_properties, &u->capdirect_properties, sizeof *u->direct_properties);
        u->direct_properties[u->ndirect_properties++] = place(clang_getCursorLocation(c)).offset;
    }
    if (clang_getCursorKind(c) == CXCursor_ObjCProtocolRef && is_adopted(u, parent, c)) {
        Adoption *a;
        u->adoptions = room(u->adoptions, u->nadoptions, &u->capadoptions, sizeof *u->adoptions);
        a = &u->adoptions[u->nadoptions++];
        a->cls = in->cls ? copy(in->cls) : NULL;
        a->protocol = in->protocol ? copy(in->protocol) : NULL;
        a->adopts = taken(clang_getCursorSpelling(c));
    }
    if (clang_getCursorKind(c) != CXCursor_ObjCInstanceMethodDecl && clang_getCursorKind(c) != CXCursor_ObjCClassMethodDecl) return CXChildVisit_Continue;
    u->methods = room(u->methods, u->nmethods, &u->capmethods, sizeof *u->methods);
    m = &u->methods[u->nmethods++];
    m->selector = taken(clang_getCursorSpelling(c));
    m->cls = in->cls ? copy(in->cls) : NULL;
    m->protocol = in->protocol ? copy(in->protocol) : NULL;
    m->decl = c;
    /* An attribute that clang adds by itself, as for objc_direct_members, has no cursor, but is counted. */
    m->direct = u->directs && clang_Cursor_hasAttrs(c) && (in->direct || has_attribute(u, c, "objc_direct"));
    return CXChildVisit_Continue;
}
static enum CXChildVisitResult read_declaration(CXCursor c, CXCursor parent, CXClientData data) {
    Unit *u = data;
    Container in;
    char *cls = class_of(c), *protocol = NULL, *super;
    (void)parent;
    if (!cls && clang_getCursorKind(c) != CXCursor_ObjCProtocolDecl) return CXChildVisit_Continue;
    if (clang_getCursorKind(c) == CXCursor_ObjCInterfaceDecl && (super = child_refers_to(c, CXCursor_ObjCSuperClassRef))) {
        u->classes = room(u->classes, u->nclasses, &u->capclasses, sizeof *u->classes);
        u->classes[u->nclasses].name = copy(cls);
        u->classes[u->nclasses++].super = super;
    }
    if (!cls) protocol = taken(clang_getCursorSpelling(c));
    in.u = u;
    in.cls = cls;
    in.protocol = protocol;
    in.direct = u->directs && has_attribute(u, c, "objc_direct_members");
    clang_visitChildren(c, read_method, &in);
    free(cls); free(protocol);
    return CXChildVisit_Continue;
}
static const char *superclass(const Unit *u, const char *cls) {
    size_t i;
    for (i = 0; i < u->nclasses && strcmp(u->classes[i].name, cls); i++) ;
    return i < u->nclasses ? u->classes[i].super : NULL;
}
static int is_or_inherits(const Unit *u, const char *cls, const char *from) {
    while (cls && strcmp(cls, from)) cls = superclass(u, cls);
    return cls != NULL;
}
static void read_declarations(Unit *u) {
    size_t i, k;
    if (u->declared) return;
    u->declared = 1;
    clang_visitChildren(clang_getTranslationUnitCursor(u->tu), read_declaration, u);
    /* Its accessors are declared at the property's name. */
    for (i = 0; u->ndirect_properties && i < u->nmethods; i++) {
        unsigned at = place(clang_getCursorLocation(u->methods[i].decl)).offset;
        for (k = 0; k < u->ndirect_properties; k++) u->methods[i].direct |= at == u->direct_properties[k];
    }
}
/* Adds to the N NAMES, each once, the protocols that the class CLS adopts, or that the protocol PROTOCOL inherits. */
static size_t adopted(const Unit *u, const char *cls, const char *protocol, const char **names, size_t n) {
    size_t i, k;
    for (i = 0; i < u->nadoptions; i++) {
        const Adoption *a = &u->adoptions[i];
        const char *by = cls ? a->cls : a->protocol;
        if (!by || strcmp(by, cls ? cls : protocol)) continue;
        for (k = 0; k < n && strcmp(names[k], a->adopts); k++) ;
        if (k == n) names[n++] = a->adopts;
    }
    return n;
}
/* Whether CLS, an ancestor of it, or a protocol that one of them adopts declares -SELECTOR. */
static int class_declares(Unit *u, const char *cls, const char *selector) {
    const char **names, *at;
    size_t n = 0, i, k;
    int found = 0;
    read_declarations(u);
    names = allocate((u->nadoptions + 1) * sizeof *names);
    for (at = cls; at; at = superclass(u, at)) n = adopted(u, at, NULL, names, n);
    for (i = 0; i < n; i++) n = adopted(u, NULL, names[i], names, n);
    for (i = 0; i < u->nmethods && !found; i++) {
        const Method *m = &u->methods[i];
        if (strcmp(m->selector, selector) || clang_getCursorKind(m->decl) != CXCursor_ObjCInstanceMethodDecl) continue;
        if (m->cls) found = is_or_inherits(u, cls, m->cls);
        for (k = 0; !m->cls && k < n; k++) found |= !strcmp(names[k], m->protocol);
    }
    free(names);
    return found;
}
/* Whether SELECTOR is a direct method of CLS, META a class method: the compiler refuses a subclass one of the same name. */
static int is_direct(Unit *u, const char *cls, int meta, const char *selector) {
    size_t i;
    if (!u->directs || !cls || !selector) return 0;
    read_declarations(u);
    for (i = 0; i < u->nmethods; i++) {
        const Method *m = &u->methods[i];
        if (m->direct && m->cls && meta == (clang_getCursorKind(m->decl) == CXCursor_ObjCClassMethodDecl) &&
            !strcmp(m->selector, selector) && is_or_inherits(u, cls, m->cls)) return 1;
    }
    return 0;
}
static int is_direct_on(Unit *u, CXType receiver, const char *selector) {
    int meta, yes;
    char *cls = receiver_class(receiver, &meta);
    yes = is_direct(u, cls, meta, selector);
    free(cls);
    return yes;
}
static CXType no_type(void) { return clang_getCursorType(clang_getNullCursor()); }
/* Whether the selector S is in the method family NAME, as the compiler tells families. */
static int in_family(const char *s, const char *name) {
    size_t n = strlen(name);
    while (*s == '_') s++;
    return !strncmp(s, name, n) && !(s[n] >= 'a' && s[n] <= 'z');
}
/* What METHOD is declared to return, or no type where the compiler gives a send of it another: the argument of a type
 * parameter, or the receiver's own type for a method of these families. */
static CXType returned_type(CXCursor method) {
    CXType t = clang_getCursorResultType(method);
    char *s = taken(clang_getCursorSpelling(method));
    int related = clang_getCursorKind(method) == CXCursor_ObjCClassMethodDecl
                      ? in_family(s, "alloc") || in_family(s, "new")
                      : in_family(s, "init") || in_family(s, "self") || in_family(s, "retain") || in_family(s, "autorelease");
    free(s);
    return related || t.kind == CXType_ObjCTypeParam ? no_type() : t;
}
/* What SELECTOR returns when sent to a RECEIVER, DECLARED being a property's own type or no type. The compiler picks one
 * method and libclang doesn't say which, so every one it could pick has to agree: those of the class, of its ancestors,
 * and of any protocol. For an id it could pick any in the unit, so there is no answer. */
static CXType sent_type(Unit *u, CXType receiver, const char *selector, CXType declared) {
    CXType t = declared, result, object;
    int meta;
    char *cls = receiver_class(receiver, &meta);
    size_t i, found = 0;
    if (!cls && !is_protocol_id(receiver, &object)) return no_type();
    read_declarations(u);
    for (i = 0; i < u->nmethods; i++) {
        const Method *m = &u->methods[i];
        if (strcmp(m->selector, selector) || (m->cls && !(cls && is_or_inherits(u, cls, m->cls)))) continue;
        result = returned_type(m->decl);
        if (t.kind == CXType_Invalid) t = result;
        found++;
        if (result.kind == CXType_Invalid || !clang_equalTypes(clang_getCanonicalType(result), clang_getCanonicalType(t))) { found = 0; break; }
    }
    free(cls);
    return found ? t : no_type();
}
static int is_subscript(CXCursor c, Kids *kids) {
    memset(kids, 0, sizeof *kids);
    if (clang_getCursorKind(c) != CXCursor_UnexposedExpr || !is_pseudo_object(c)) return 0;
    clang_visitChildren(c, collect_kids, kids);
    return kids->n == 2;
}
/* The method that a subscript of INDEX's type calls, or NULL. */
static const char *subscript_selector(CXType index, int set) {
    enum CXTypeKind k = clang_getCanonicalType(index).kind;
    if (k == CXType_Enum || (k >= CXType_Bool && k <= CXType_Int128)) return set ? "setObject:atIndexedSubscript:" : "objectAtIndexedSubscript:";
    if (k == CXType_ObjCObjectPointer || k == CXType_ObjCId || k == CXType_ObjCClass) return set ? "setObject:forKeyedSubscript:" : "objectForKeyedSubscript:";
    return NULL;
}
/* The type C has when it is read: none for a property or a subscript whose method isn't certain. */
static CXType value_type(Unit *u, CXCursor c) {
    CXType t = no_type();
    CXCursor ref;
    Kids kids;
    if (!is_pseudo_object(c)) return clang_getCursorType(c);
    c = strip(c, 0);
    if (is_property(c)) {
        ref = clang_getCursorReferenced(c);
        if (is_super(u, c)) return t;
        if (clang_getCursorKind(ref) == CXCursor_ObjCPropertyDecl) {
            char *getter = taken(clang_Cursor_getObjCPropertyGetterName(ref));
            t = sent_type(u, clang_Cursor_getReceiverType(c), getter, clang_getCursorType(ref));
            free(getter);
        } else t = returned_type(ref);
    } else if (is_subscript(c, &kids)) {
        const char *selector = subscript_selector(value_type(u, kids.k[1]), 0);
        if (selector) t = sent_type(u, value_type(u, kids.k[0]), selector, t);
    }
    return t;
}
static Receiver value_receiver(Unit *u, CXCursor c) {
    CXType t = value_type(u, c);
    return t.kind == CXType_Invalid ? blocked("a property or subscript of no certain type") : receiver(t);
}

/* ---- literals, runtime calls and subscripts ---- */

/* An UnexposedExpr is an implicit cast, a literal, a subscript or an expression that sends nothing itself. */
static void unexposed(Unit *u, CXCursor c) {
    Place start = span(c).start;
    CXCursor first = clang_getNullCursor();
    if (!clang_Cursor_isNull(implicit_operand(c))) return;
    if (is_pseudo_object(c)) { emit_send(u, c, start, "unmodelled", NULL, blocked("an unread expression")); return; }
    clang_visitChildren(c, first_child, &first);
    /* `@1 ?: x` begins with `@` as well, and so does its first child. */
    if (start.offset < u->size && u->buf[start.offset] == '@' && (clang_Cursor_isNull(first) || span(first).start.offset != start.offset))
        literal(u, c);
}

/* A call of one of the runtime's send functions, by its name alone: preprocessing drops what marks a system header. */
static int runtime_call(Unit *u, CXCursor c) {
    CXCursor callee = clang_getNullCursor(), arg;
    char *name, *selector = NULL;
    int n = clang_Cursor_getNumArguments(c), super;
    size_t i;
    clang_visitChildren(c, first_child, &callee);
    if (clang_Cursor_isNull(callee) || clang_getCursorKind(callee = strip(callee, 1)) != CXCursor_DeclRefExpr) return 0;
    name = taken(clang_getCursorSpelling(callee));
    for (i = 0; i < sizeof RUNTIME_SENDS / sizeof *RUNTIME_SENDS && strcmp(name, RUNTIME_SENDS[i]); i++) ;
    super = strstr(name, "Super") != NULL;
    free(name);
    if (i == sizeof RUNTIME_SENDS / sizeof *RUNTIME_SENDS) return 0;
    if (n >= 2 && clang_getCursorKind(arg = strip(clang_Cursor_getArgument(c, 1), 1)) == CXCursor_ObjCSelectorExpr)
        selector = selector_literal(u->tu, arg);
    if (selector && !selector_ok(selector)) { free(selector); selector = NULL; }
    if (!selector) emit_send(u, c, span(c).start, "runtime", NULL, blocked("no readable selector"));
    else if (super) emit_send(u, c, span(c).start, "runtime", selector, blocked("super"));
    else {
        arg = strip(clang_Cursor_getArgument(c, 0), 0);
        /* A subclass's own getter can have another type than the property, and libclang doesn't give it here. */
        emit_send(u, c, span(c).start, "runtime", selector,
                  is_pseudo_object(arg) ? blocked(is_property(arg) ? "a property" : "a subscript") : receiver(clang_getCursorType(arg)));
    }
    return 1;
}

/* ---- the walk ---- */

/* The row of a direct method's call, which sends nothing. Inlined from code without debug information, its body's own sends
 * are at the call's place, whatever their selectors, and nothing in this unit need say so. */
static void direct_row(Unit *u, CXCursor c, Place at, const char *form) {
    emit_send(u, c, at, form, NULL, blocked("a direct method, called and not sent"));
}
typedef enum { READ, SET, READ_SET, UNCLEAR } Use;   /* what an expression's parent does with it */
typedef struct { Unit *u; Use first, rest; int loose; } Children;   /* LOOSE: in the body of a for-in without braces */

static void property_row(Unit *u, CXCursor c, const char *form, char *selector, Use use) {
    if (is_direct_on(u, clang_Cursor_getReceiverType(c), selector)) {
        direct_row(u, c, place(clang_getCursorLocation(c)), form);
        free(selector);
        return;
    }
    emit_send(u, c, place(clang_getCursorLocation(c)), form, selector,
              is_super(u, c) ? blocked("super") : use == UNCLEAR ? blocked("read or written") : receiver(clang_Cursor_getReceiverType(c)));
}
/* The property's name as the source spells it at C, or NULL. */
static char *member_name(const Unit *u, CXCursor c) {
    size_t from = place(clang_getCursorLocation(c)).offset, to = from;
    char *name;
    while (to < u->size && name_char(u->buf[to])) to++;
    if (to == from || (to < u->size && u->buf[to] == '\\')) return NULL;
    name = allocate(to - from + 1);
    memcpy(name, u->buf + from, to - from);
    return name;
}
static void property_sends(Unit *u, CXCursor c, Use use) {
    CXCursor ref = clang_getCursorReferenced(c);
    char *getter, *setter;
    if (clang_getCursorKind(ref) == CXCursor_ObjCPropertyDecl) {
        getter = taken(clang_Cursor_getObjCPropertyGetterName(ref));
        setter = taken(clang_Cursor_getObjCPropertySetterName(ref));
    } else {   /* libclang names the setter alone when both are sent */
        char *name = taken(clang_getCursorSpelling(ref));
        int sets = *name && name[strlen(name) - 1] == ':';
        if (use == UNCLEAR) { free(name); property_row(u, c, "property-get", NULL, use); return; }
        getter = sets ? use == READ ? NULL : member_name(u, c) : copy(name);
        setter = sets ? copy(name) : NULL;
        free(name);
    }
    if (use != SET) property_row(u, c, "property-get", getter, use); else free(getter);
    if (use != READ) property_row(u, c, "property-set", setter, use); else free(setter);
}
typedef struct { unsigned offset; int found; } CallAt;
static enum CXChildVisitResult find_call(CXCursor c, CXCursor parent, CXClientData data) {
    CallAt *call = data;
    (void)parent;
    if (clang_getCursorKind(c) != CXCursor_CallExpr || span(c).start.offset != call->offset) return CXChildVisit_Recurse;
    call->found = 1;
    return CXChildVisit_Break;
}
static void subscript(Unit *u, CXCursor c, const Kids *kids, Use use) {
    CXType index = value_type(u, kids->k[1]);
    CallAt call = {span(c).start.offset, 0};
    int set;
    clang_visitChildren(c, find_call, &call);   /* that call can itself send, from the subscript's own position */
    for (set = 0; set < 2; set++) {
        const char *selector = subscript_selector(index, set);
        const char *form = set ? "subscript-set" : "subscript-get";
        if (use == (set ? READ : SET)) continue;
        if (is_direct_on(u, value_type(u, kids->k[0]), selector)) {
            direct_row(u, c, span(c).start, form);
            continue;
        }
        emit_send(u, c, span(c).start, form, selector ? copy(selector) : NULL,
                  use == UNCLEAR ? blocked("read or written")
                  : call.found   ? blocked("a call starts here too")
                                 : value_receiver(u, kids->k[0]));
    }
}
static int by_place(const Place *a, const Place *b) {
    if (a->line != b->line) return a->line < b->line ? -1 : 1;
    return a->col < b->col ? -1 : a->col > b->col;
}
static int places_order(const void *x, const void *y) { return by_place(x, y); }
static Place last_token(const Unit *u, CXCursor c) {
    CXToken *toks = NULL;
    unsigned nt = 0;
    Place p = span(c).start;
    clang_tokenize(u->tu, clang_getCursorExtent(c), &toks, &nt);
    if (nt) p = place(clang_getTokenLocation(u->tu, toks[nt - 1]));
    if (toks) clang_disposeTokens(u->tu, toks, nt);
    return p;
}
static enum CXChildVisitResult visit(CXCursor c, CXCursor parent, CXClientData data);
static void loop_row(Unit *u, CXCursor c, Place at, Receiver r) {
    emit_send(u, c, at, "for-in", copy("countByEnumeratingWithState:objects:count:"), r);
}
static void cleanup_row(Unit *u, CXCursor c, Place at) {
    emit_send(u, c, at, "for-in", NULL, blocked("a cleanup function's call can be here"));
}
static int has_cleanup(const Unit *u, unsigned from, unsigned to) {
    size_t i;
    for (i = 0; i < u->ncleanups && u->cleanups[i] < from; i++) ;
    return u->cleanup_pragma || (i < u->ncleanups && u->cleanups[i] < to);
}
/* The loop's first call is at its `for`. Its later ones are at a braced body's `}`, or at `for` if the body is `;`. After
 * any other body they are wherever the compiler was last, which can be another send's position. A cleanup function of the
 * loop's own variable is called where the later calls are, one of a braced body's variables at the body's `}`, and one of
 * another body's at the start or the end of that. */
static void for_in(Unit *u, CXCursor c, int loose) {
    Kids kids;
    Children in;
    Place at, first, last, *ends;
    size_t from, i, n;
    enum CXCursorKind body;
    int cleaned, inside;   /* whether a cleanup function is the loop's own variable's; is any variable's in the loop */
    memset(&kids, 0, sizeof kids);
    clang_visitChildren(c, collect_kids, &kids);
    at = span(c).start;
    if (kids.n != 3) refuse("%s:%u: a for-in this can't read", u->label, at.line);
    body = clang_getCursorKind(kids.k[2]);
    cleaned = has_cleanup(u, at.offset, span(kids.k[2]).start.offset);
    inside = has_cleanup(u, at.offset, span(kids.k[2]).end.offset);
    loop_row(u, c, at, loose ? blocked("in a loop without braces") : value_receiver(u, kids.k[1]));
    if (body == CXCursor_NullStmt && cleaned) cleanup_row(u, c, at);
    if (body == CXCursor_CompoundStmt) {
        unsigned width;
        at = span(kids.k[2]).end;
        width = u->buf[at.offset - 1] == '}' ? 1 : 2;   /* or %> */
        at.offset -= width;
        at.col -= width;
        if (inside) cleanup_row(u, c, at);
        else loop_row(u, c, at, loose ? blocked("in a loop without braces") : value_receiver(u, kids.k[1]));
    }
    in.u = u;
    in.first = in.rest = READ;
    in.loose = loose;
    visit(kids.k[0], c, &in);
    visit(kids.k[1], c, &in);
    from = u->nsends;
    if (body == CXCursor_CompoundStmt || body == CXCursor_NullStmt) { visit(kids.k[2], c, &in); return; }
    in.loose = 1;
    visit(kids.k[2], c, &in);
    n = u->nsends - from;
    ends = allocate((n + 2) * sizeof *ends);
    for (i = 0; i < n; i++) ends[i] = u->sends[from + i].at;
    ends[n++] = first = span(kids.k[2]).start;
    ends[n++] = last = last_token(u, kids.k[2]);
    qsort(ends, n, sizeof *ends, places_order);
    for (i = 0; i < n; i++) {
        if (i && !by_place(&ends[i], &ends[i - 1])) continue;
        if (cleaned || (inside && (!by_place(&ends[i], &first) || !by_place(&ends[i], &last)))) cleanup_row(u, c, ends[i]);
        else loop_row(u, c, ends[i], blocked("a loop without braces can go on from here"));
    }
    free(ends);
}
static enum CXChildVisitResult visit(CXCursor c, CXCursor parent, CXClientData data) {
    Children *of = data, sub;
    Unit *u = of->u;
    Use use = of->first;
    enum CXCursorKind k = clang_getCursorKind(c);
    (void)parent;
    of->first = of->rest;
    sub.u = u;
    sub.first = sub.rest = READ;
    sub.loose = of->loose;
    if (k == CXCursor_ObjCMessageExpr) {
        int super = is_super(u, c);
        CXCursor method = clang_getCursorReferenced(c);
        char *selector = taken(clang_getCursorSpelling(c)), *cls = class_of(clang_getCursorSemanticParent(method));
        /* By the method it names: `self` in a class method has no class of its own. */
        if (is_direct(u, cls, clang_getCursorKind(method) == CXCursor_ObjCClassMethodDecl, selector)) {
            direct_row(u, c, span(c).start, "message");
            free(selector);
        } else
            emit_send(u, c, span(c).start, super ? "super" : "message", selector,
                      super ? blocked("super") : receiver(clang_Cursor_getReceiverType(c)));
        free(cls);
    } else if (k == CXCursor_CallExpr) {
        if (!runtime_call(u, c)) {
            u->calls = room(u->calls, u->ncalls, &u->capcalls, sizeof *u->calls);
            u->calls[u->ncalls++] = span(c).start;
        }
    } else if (is_property(c)) property_sends(u, c, use);
    else if (k == CXCursor_ObjCForCollectionStmt) { for_in(u, c, of->loose); return CXChildVisit_Continue; }
    else if (k == CXCursor_UnexposedExpr) {
        Kids kids;
        if (is_subscript(c, &kids)) subscript(u, c, &kids, use);
        else {
            unexposed(u, c);
            if (use != READ) sub.first = sub.rest = UNCLEAR;
        }
    } else if (k == CXCursor_GenericSelectionExpr) { if (use != READ) sub.first = sub.rest = UNCLEAR; }
    else if (k == CXCursor_ParenExpr) sub.first = use;
    else if (k == CXCursor_CompoundAssignOperator) sub.first = READ_SET;
    else if (k == CXCursor_BinaryOperator) { if (clang_getCursorBinaryOperatorKind(c) == CXBinaryOperator_Assign) sub.first = SET; }
    else if (k == CXCursor_UnaryOperator) {
        enum CXUnaryOperatorKind op = clang_getCursorUnaryOperatorKind(c);
        if (op == CXUnaryOperator_Extension) sub.first = use;
        else if (op == CXUnaryOperator_PostInc || op == CXUnaryOperator_PostDec || op == CXUnaryOperator_PreInc || op == CXUnaryOperator_PreDec)
            sub.first = READ_SET;
    }
    clang_visitChildren(c, visit, &sub);
    return CXChildVisit_Continue;
}

/* ---- one unit's rows ---- */

static int sends_order(const void *x, const void *y) {
    const Send *a = x, *b = y;
    int r = by_place(&a->at, &b->at);
    if (!r) r = by_place(&a->expr.start, &b->expr.start);
    if (!r) r = by_place(&a->expr.end, &b->expr.end);
    return r ? r : strcmp(a->text, b->text);
}
/* `[x f](y)` puts the call of f's result at the message's own position, and that call can be a send too. */
static void block_shared_starts(Unit *u) {
    size_t i, j = 0, k, n = u->nsends;
    if (u->ncalls > 1) qsort(u->calls, u->ncalls, sizeof *u->calls, places_order);
    for (i = 0; i < u->ncalls; i++) {
        int unmodelled = 0;
        if (i && !by_place(&u->calls[i], &u->calls[i - 1])) continue;
        while (j < n && by_place(&u->sends[j].at, &u->calls[i]) < 0) j++;
        for (k = j; k < n && !by_place(&u->sends[k].at, &u->calls[i]); k++) unmodelled |= u->sends[k].unmodelled;
        if (k == j || unmodelled) continue;
        add_row(format("send\t%s\t%u:%u\tunmodelled\t?\t?\t-\tblocked\ta call of this expression's value", u->label, u->calls[i].line, u->calls[i].col));
    }
}
static void finish_sends(Unit *u) {
    size_t i;
    if (u->nsends > 1) qsort(u->sends, u->nsends, sizeof *u->sends, sends_order);
    block_shared_starts(u);
    /* libclang visits one expression more than once: the left side of `a ?: b` three times. */
    for (i = 0; i < u->nsends; i++) if (!i || sends_order(&u->sends[i], &u->sends[i - 1])) add_row(u->sends[i].text);
}

typedef struct { Unit *u; const char *name; } Protocol;
static enum CXChildVisitResult protocol_member(CXCursor c, CXCursor parent, CXClientData data) {
    Protocol *p = data;
    enum CXCursorKind k = clang_getCursorKind(c);
    char *name = taken(clang_getCursorSpelling(c));
    (void)parent;
    if (k == CXCursor_ObjCProtocolRef) {
        add_row(format("protocol\t%s\t%s\t-\t%s\tinherits", p->u->label, p->name, name));
        name_protocol(p->u, name, strlen(name));
    } else if (k == CXCursor_ObjCInstanceMethodDecl || k == CXCursor_ObjCClassMethodDecl)   /* a property's own methods included */
        add_row(format("protocol\t%s\t%s\t%s\t%s\t%s", p->u->label, p->name, k == CXCursor_ObjCClassMethodDecl ? "+" : "-", name,
                       clang_Cursor_isObjCOptional(c) ? "optional" : "required"));
    free(name);
    return CXChildVisit_Continue;
}
static enum CXChildVisitResult protocol_declaration(CXCursor c, CXCursor parent, CXClientData data) {
    Protocol *p = data;
    (void)parent;
    if (clang_getCursorKind(c) == CXCursor_ObjCProtocolDecl) {
        char *name = taken(clang_getCursorSpelling(c));
        if (!strcmp(name, p->name)) clang_visitChildren(c, protocol_member, p);
        free(name);
    }
    return CXChildVisit_Continue;
}
static void protocol_rows(Unit *u) {
    size_t i;
    for (i = 0; i < u->nprotocols; i++) {
        Protocol p;
        p.u = u;
        p.name = u->protocols[i];
        clang_visitChildren(clang_getTranslationUnitCursor(u->tu), protocol_declaration, &p);
    }
}

static void read_unit(CXIndex index, const char *path, const char *label, int arc, const char *sdk, const char *resource) {
    const char *args[] = {"-x", "objective-c", "-target", "x86_64-apple-macos10.9", "-isysroot", sdk, "-resource-dir", resource,
                          "-nostdinc", arc ? "-fobjc-arc" : "-fno-objc-arc", "-fblocks", "-Os", "-w"};
    struct CXUnsavedFile file;
    char sha[65], digest[33], *name = format(UNIT_DIR "%s", label), *buf;
    Unit u;
    Children top;
    enum CXErrorCode e;
    size_t i;
    memset(&u, 0, sizeof u);
    if (read_bounded(path, OWN_INPUT_MAX, &buf, &u.size)) refuse("%s: not a readable regular file of at most 16 MiB", path);
    check_bytes(label, buf, u.size);
    u.label = label;
    u.buf = buf;
    sha256(buf, u.size, sha);
    md5(buf, u.size, digest);
    file.Filename = name;
    file.Contents = buf;
    file.Length = u.size;
    /* selector_literal finds a macro in a selector through the detailed record. */
    e = clang_parseTranslationUnit2(index, name, args, (int)(sizeof args / sizeof *args), &file, 1, CXTranslationUnit_DetailedPreprocessingRecord, &u.tu);
    if (e != CXError_Success || !u.tu) refuse("%s: libclang could not parse it (%d)", label, e);
    scan_tokens(&u);
    clang_getInclusions(u.tu, inclusion, &u);
    check_diagnostics(&u);
    top.u = &u;
    top.first = top.rest = READ;
    top.loose = 0;
    clang_visitChildren(clang_getTranslationUnitCursor(u.tu), visit, &top);
    add_row(format("unit\t%s\t%s\t%s\t%s", label, sha, digest, arc ? "arc" : "noarc"));
    finish_sends(&u);
    protocol_rows(&u);
    clang_disposeTranslationUnit(u.tu);
    for (i = 0; i < u.nmethods; i++) { free(u.methods[i].selector); free(u.methods[i].cls); free(u.methods[i].protocol); }
    for (i = 0; i < u.nadoptions; i++) { free(u.adoptions[i].cls); free(u.adoptions[i].protocol); free(u.adoptions[i].adopts); }
    for (i = 0; i < u.nclasses; i++) { free(u.classes[i].name); free(u.classes[i].super); }
    for (i = 0; i < u.nprotocols; i++) free(u.protocols[i]);
    free(u.methods); free(u.classes); free(u.adoptions); free(u.direct_properties); free(u.protocols);
    free(u.sends); free(u.calls); free(u.supers); free(u.cleanups); free(name); free(buf);
}

/* ---- the receipt ---- */

static int own_usage(void) {
    fprintf(stderr, "usage: drydock-objc own-receipt --clang-prefix PREFIX --sdk FLOOR_SDK --unit FILE [--unit FILE]... [--arc FILE]... --output NEW_FILE\n");
    return 2;
}
static const char *base_name(const char *path) { const char *s = strrchr(path, '/'); return s ? s + 1 : path; }

static void write_receipt(const char *output, const char *sdk_sha, const char *tool) {
    static const char *const ORDER[] = {"unit\t", "protocol\t", "send\t"};
    char *temporary = format("%s.XXXXXX", output), *version = taken(clang_getClangVersion());
    FILE *out;
    size_t o, i, lines = 4;   /* the header's */
    int fd = mkstemp(temporary), failed;
    if (fd < 0 || !(out = fdopen(fd, "w"))) refuse("cannot create a temporary beside %s", output);
    if (nrows > 1) qsort(rows, nrows, sizeof *rows, compare);
    fprintf(out, "# objc-own-source-receipt 1\nlibclang\t%s\nsdk\t%s\ntool\t%s\n", version, sdk_sha, tool);
    for (o = 0; o < sizeof ORDER / sizeof *ORDER; o++)
        for (i = 0; i < nrows; i++) if (!strncmp(rows[i], ORDER[o], strlen(ORDER[o]))) { fprintf(out, "%s\n", rows[i]); lines++; }
    fprintf(out, "end\t%zu\n", lines);
    failed = fflush(out) || ferror(out) || fsync(fd);
    if (fclose(out) || failed) { unlink(temporary); refuse("cannot write the receipt"); }
    /* link(2), unlike rename(2), never replaces a file that appeared meanwhile. */
    if (link(temporary, output)) { int e = errno; unlink(temporary); refuse("cannot place the receipt at %s: %s", output, strerror(e)); }
    unlink(temporary);
    free(temporary); free(version);
}

int objc_own_source_inventory_main(int argc, char **argv) {
    const char *resource = NULL, *sdk = NULL, *tool = NULL, *output = NULL;
    const char **units = allocate((size_t)argc * sizeof *units), **arcs = allocate((size_t)argc * sizeof *arcs);
    size_t nunits = 0, narcs = 0, size, i, j;
    char *settings, *buf, sdk_sha[65];
    struct stat st;
    CXIndex index;
    int a;
    for (a = 1; a < argc; a += 2) {
        const char *o = argv[a], *v = a + 1 < argc ? argv[a + 1] : "";
        if (!*v) return own_usage();
        if (!strcmp(o, "--resource-dir") && !resource) resource = v;
        else if (!strcmp(o, "--sdk") && !sdk) sdk = v;
        else if (!strcmp(o, "--tool-id") && !tool) tool = v;
        else if (!strcmp(o, "--output") && !output) output = v;
        else if (!strcmp(o, "--unit")) units[nunits++] = v;
        else if (!strcmp(o, "--arc")) arcs[narcs++] = v;
        else return own_usage();
    }
    if (!resource || !sdk || !tool || !output || !nunits) return own_usage();
    for (i = 0; i < narcs; i++) {
        for (j = 0; j < nunits && strcmp(arcs[i], units[j]); j++) ;
        if (j == nunits) { fprintf(stderr, "objc-own-source-inventory: --arc %s is not a --unit\n", arcs[i]); return own_usage(); }
    }
    if (!lstat(output, &st) || errno != ENOENT) { fprintf(stderr, "objc-own-source-inventory: the output exists or is unusable: %s\n", output); return 2; }
    for (i = 0; i < nunits; i++) if (!label_ok(base_name(units[i]))) refuse("%s: its name has a character outside [A-Za-z0-9._+-]", units[i]);
    settings = format("%s/SDKSettings.plist", sdk);
    if (read_bounded(settings, INPUT_MAX, &buf, &size)) refuse("unreadable %s", settings);
    sha256(buf, size, sdk_sha);
    free(buf); free(settings);
    if (!(index = clang_createIndex(0, 0))) refuse("cannot create a libclang index");
    for (i = 0; i < nunits; i++) {
        size_t same = 1, arc = 0;
        char *label;
        for (j = 0; j < i; j++) same += !strcmp(base_name(units[j]), base_name(units[i]));
        for (j = 0; j < narcs; j++) arc |= !strcmp(arcs[j], units[i]);
        label = same > 1 ? format("%s#%zu", base_name(units[i]), same) : copy(base_name(units[i]));
        read_unit(index, units[i], label, arc != 0, sdk, resource);
        free(label);
    }
    clang_disposeIndex(index);
    write_receipt(output, sdk_sha, tool);
    fprintf(stderr, "objc-own-source-inventory: %zu units, receipt %s\n", nunits, output);
    free(units); free(arcs);
    return 0;
}
