#include "flags.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "defaults.h"
#include "hmap.h"

/* The languages, as bits. */
enum { LC = 1, LOBJC = 2, LCXX = 4, LOBJCXX = 8, ALL = 15, CFAM = LC | LOBJC, CXXFAM = LCXX | LOBJCXX, OBJ = LOBJC | LOBJCXX };

/* A cell: when a setting's value is so, these arguments. W_UNSET: no level, default or built-in gives it a value;
 * W_IS: its value is VALUE; W_DEFAULT_IS: VALUE, and Xcode gives it (its table, or the product type);
 * W_STATIC_REFUSED: the resolver refuses it for a static library, whose goldens these are, and no level sets it. COND,
 * when given, must have COND_VALUE (NULL: no value); TYPE, when given, is the product type. */
enum { W_UNSET = 1, W_IS, W_DEFAULT_IS, W_STATIC_REFUSED };
typedef struct {
    int when;
    const char *value, *cond, *cond_value;
    const char *a[2];
    const char *type;
} Cell;

/* A row's kind: its cells, or the rule named. */
enum { K_CELLS, K_STD, K_TARGET, K_SYSROOT, K_DEFINES, K_HMAPS, K_UPATHS, K_IPATHS, K_DERIVED, K_FPATHS, K_WORDS,
       K_CXXWORDS, K_PREFIX, K_EMPTY_ONLY, K_WARNING_CFLAGS, K_DEBUG, K_SYSFPATHS, K_MODULES, K_HARDENING };
typedef struct {
    const char *name;
    int kind, langs;
    Cell c[10];
} Row;

#define STATIC_LIBRARY "com.apple.product-type.library.static"
#define FRAMEWORK "com.apple.product-type.framework"
#define UNIT_TEST "com.apple.product-type.bundle.unit-test"
#define APPLICATION "com.apple.product-type.application"
#define TOOL "com.apple.product-type.tool"
#define UNSET(arg) {W_UNSET, NULL, NULL, NULL, {arg, NULL}, NULL}
#define ROW1(name, langs, arg) {name, K_CELLS, langs, {UNSET(arg)}}
#define IS(value, arg) {W_IS, value, NULL, NULL, {arg, NULL}, NULL}
#define DEFAULT_IS(value, arg) {W_DEFAULT_IS, value, NULL, NULL, {arg, NULL}, NULL}
/* Xcode's VALUE for a TYPE, whose golden shows its argument. */
#define TYPED_DEFAULT_IS(value, arg, type) {W_DEFAULT_IS, value, NULL, NULL, {arg, NULL}, type}
/* The product types whose goldens compile settings-compile's CLANG_ENABLE_MODULES = YES alike: a static library
 * (On), an application (settings-compile-app's AppOn) and a tool (settings-compile-tool's ToolOn); space-separated, as
 * a cell's type may be. A framework's (settings-compile-framework-on's FwOn) adds -fmodule-name= and a VFS overlay at
 * a path no golden pins. */
#define MODULES_TYPES STATIC_LIBRARY " " APPLICATION " " TOOL
/* Those whose goldens compile the rest of the On values and the Off values alike: the same (On, Off, AppOn, AppOff,
 * ToolOn, ToolOff) and a framework (FwOn, settings-compile-framework-off's FwOff). */
#define COMPILED_TYPES MODULES_TYPES " " FRAMEWORK
/* VALUE, an On or an Off value, in those, whose argument no golden of another product type shows. */
#define COMPILED_IS(value, arg) {W_IS, value, NULL, NULL, {arg, NULL}, COMPILED_TYPES}
/* VALUE with CLANG_ENABLE_MODULES at MODULES (NULL: unset). */
#define MODULES_IS(value, modules, arg) {W_IS, value, "CLANG_ENABLE_MODULES", modules, {arg, NULL}, NULL}
/* A warning settings-warnings sets: unset (settings-empty), YES and NO (its Census and Flipped). */
#define WARN(name, langs, unset, yes, no) {name, K_CELLS, langs, {UNSET(unset), IS("YES", yes), IS("NO", no)}}
/* The same warning in the languages whose goldens show no argument for it, set or not. */
#define WARN_NONE(name, langs) WARN(name, langs, NULL, NULL, NULL)

/* The settings flags translates, in the order of Xcode 27.2's compile line (settings-empty's goldens, in all four
 * languages, give the order of every argument a setting left unset makes; settings-standards', settings-objc's,
 * settings-defines' and settings-space-in-path's place the rest). A cell is a value a golden pins: unset, in
 * settings-empty's goldens (a static library that sets nothing), unless it says otherwise. LANGS are the languages
 * the setting governs: for a setting whose default makes an argument, those whose golden holds it; for the rest,
 * as named. Where no golden holds two arguments together, their order is drydock's, Xcode's specification order. */
static const Row kRows[] = {
    {"MACOSX_DEPLOYMENT_TARGET", K_TARGET, ALL, {{0, NULL, NULL, NULL, {NULL, NULL}, NULL}}},
    /* YES: Xcode's module arguments, straight after -target, in all four (settings-compile's On, a static library). */
    {"CLANG_ENABLE_MODULES", K_MODULES, ALL, {{0, NULL, NULL, NULL, {NULL, NULL}, NULL}}},
    ROW1("GCC_ENABLE_TRIGRAPHS", ALL, "-Wno-trigraphs"),
    ROW1("GCC_WARN_ABOUT_MISSING_FIELD_INITIALIZERS", ALL, "-Wno-missing-field-initializers"),
    WARN("GCC_WARN_ABOUT_MISSING_PROTOTYPES", ALL, "-Wno-missing-prototypes", "-Wmissing-prototypes",
         "-Wno-missing-prototypes"),
    /* YES_ERROR in Census, YES in Plain: settings-warnings' values other than YES and NO, here and below. */
    {"GCC_WARN_ABOUT_RETURN_TYPE", K_CELLS, ALL,
     {UNSET("-Wno-return-type"), IS("YES_ERROR", "-Werror=return-type"), IS("NO", "-Wno-return-type"),
      IS("YES", NULL)}},
    WARN("CLANG_WARN_UNREACHABLE_CODE", ALL, NULL, "-Wunreachable-code", NULL),
    ROW1("CLANG_WARN_OBJC_IMPLICIT_ATOMIC_PROPERTIES", OBJ, "-Wno-implicit-atomic-properties"),
    {"CLANG_WARN_DIRECT_OBJC_ISA_USAGE", K_CELLS, ALL,
     {UNSET(NULL), IS("YES_ERROR", "-Werror=deprecated-objc-isa-usage"), IS("NO", "-Wno-deprecated-objc-isa-usage"),
      IS("YES", NULL)}},
    ROW1("CLANG_WARN_OBJC_INTERFACE_IVARS", OBJ, "-Wno-objc-interface-ivars"),
    {"CLANG_WARN_OBJC_ROOT_CLASS", K_CELLS, ALL,
     {UNSET(NULL), IS("YES_ERROR", "-Werror=objc-root-class"), IS("NO", "-Wno-objc-root-class"), IS("YES", NULL)}},
    ROW1("CLANG_WARN_OBJC_REPEATED_USE_OF_WEAK", OBJ, "-Wno-arc-repeated-use-of-weak"),
    WARN("CLANG_WARN_OBJC_IMPLICIT_RETAIN_SELF", OBJ, NULL, "-Wimplicit-retain-self", NULL),
    WARN_NONE("CLANG_WARN_OBJC_IMPLICIT_RETAIN_SELF", LC | LCXX),
    ROW1("GCC_WARN_NON_VIRTUAL_DESTRUCTOR", CXXFAM, "-Wno-non-virtual-dtor"),
    ROW1("GCC_WARN_HIDDEN_VIRTUAL_FUNCTIONS", CXXFAM, "-Wno-overloaded-virtual"),
    ROW1("CLANG_WARN__EXIT_TIME_DESTRUCTORS", CXXFAM, "-Wno-exit-time-destructors"),
    WARN("CLANG_WARN__DUPLICATE_METHOD_MATCH", OBJ, NULL, "-Wduplicate-method-match", NULL),
    WARN_NONE("CLANG_WARN__DUPLICATE_METHOD_MATCH", LC | LCXX),
    WARN("GCC_WARN_TYPECHECK_CALLS_TO_PRINTF", ALL, NULL, NULL, "-Wno-format"),
    ROW1("GCC_WARN_INITIALIZER_NOT_FULLY_BRACKETED", ALL, "-Wno-missing-braces"),
    WARN("GCC_WARN_MISSING_PARENTHESES", ALL, "-Wparentheses", "-Wparentheses", "-Wno-parentheses"),
    ROW1("GCC_WARN_CHECK_SWITCH_STATEMENTS", ALL, "-Wswitch"),
    WARN("GCC_WARN_UNUSED_FUNCTION", ALL, "-Wno-unused-function", "-Wunused-function", "-Wno-unused-function"),
    WARN("GCC_WARN_UNUSED_LABEL", ALL, "-Wno-unused-label", "-Wunused-label", "-Wno-unused-label"),
    WARN("GCC_WARN_UNUSED_PARAMETER", ALL, "-Wno-unused-parameter", "-Wunused-parameter", "-Wno-unused-parameter"),
    WARN("GCC_WARN_UNUSED_VARIABLE", ALL, "-Wno-unused-variable", "-Wunused-variable", "-Wno-unused-variable"),
    WARN("GCC_WARN_UNUSED_VALUE", ALL, "-Wunused-value", "-Wunused-value", "-Wno-unused-value"),
    WARN("CLANG_WARN_EMPTY_BODY", ALL, "-Wno-empty-body", "-Wempty-body", "-Wno-empty-body"),
    {"GCC_WARN_UNINITIALIZED_AUTOS", K_CELLS, ALL,
     {UNSET("-Wno-uninitialized"), {W_IS, "YES_AGGRESSIVE", NULL, NULL, {"-Wuninitialized",
      "-Wconditional-uninitialized"}, NULL},
      IS("NO", "-Wno-uninitialized"), IS("YES", "-Wuninitialized")}},
    WARN("GCC_WARN_UNKNOWN_PRAGMAS", ALL, "-Wno-unknown-pragmas", "-Wunknown-pragmas", "-Wno-unknown-pragmas"),
    WARN("GCC_WARN_SHADOW", ALL, "-Wno-shadow", "-Wshadow", "-Wno-shadow"),
    WARN("GCC_WARN_FOUR_CHARACTER_CONSTANTS", ALL, "-Wno-four-char-constants", "-Wfour-char-constants",
         "-Wno-four-char-constants"),
    ROW1("CLANG_WARN_SUSPICIOUS_IMPLICIT_CONVERSION", ALL, "-Wno-conversion"),
    WARN("CLANG_WARN_CONSTANT_CONVERSION", ALL, "-Wno-constant-conversion", "-Wconstant-conversion",
         "-Wno-constant-conversion"),
    WARN("CLANG_WARN_INT_CONVERSION", ALL, "-Wno-int-conversion", "-Wint-conversion", "-Wno-int-conversion"),
    WARN("CLANG_WARN_BOOL_CONVERSION", ALL, "-Wno-bool-conversion", "-Wbool-conversion", "-Wno-bool-conversion"),
    WARN("CLANG_WARN_ENUM_CONVERSION", ALL, "-Wno-enum-conversion", "-Wenum-conversion", "-Wno-enum-conversion"),
    ROW1("CLANG_WARN_FLOAT_CONVERSION", ALL, "-Wno-float-conversion"),
    WARN("CLANG_WARN_NON_LITERAL_NULL_CONVERSION", ALL, "-Wno-non-literal-null-conversion",
         "-Wnon-literal-null-conversion",
         "-Wno-non-literal-null-conversion"),
    WARN("CLANG_WARN_OBJC_LITERAL_CONVERSION", ALL, "-Wno-objc-literal-conversion", "-Wobjc-literal-conversion",
         "-Wno-objc-literal-conversion"),
    WARN("GCC_WARN_SIGN_COMPARE", ALL, NULL, "-Wsign-compare", NULL),
    /* -showBuildSettings prints NO, from Xcode's table, which it reads with no arch; the x86_64 compiles warn. NO set
     * by a level does not (Census). */
    {"GCC_WARN_64_TO_32_BIT_CONVERSION", K_CELLS, ALL,
     {{W_DEFAULT_IS, "NO", NULL, NULL, {"-Wshorten-64-to-32", NULL}, NULL}, IS("NO", "-Wno-shorten-64-to-32"),
      IS("YES", "-Wshorten-64-to-32")}},
    ROW1("GCC_WARN_ABOUT_POINTER_SIGNEDNESS", CFAM, "-Wpointer-sign"),
    ROW1("GCC_WARN_ABOUT_MISSING_NEWLINE", ALL, "-Wno-newline-eof"),
    ROW1("GCC_WARN_MULTIPLE_DEFINITION_TYPES_FOR_SELECTOR", OBJ, "-Wno-selector"),
    ROW1("GCC_WARN_STRICT_SELECTOR_MATCH", OBJ, "-Wno-strict-selector-match"),
    WARN("GCC_WARN_UNDECLARED_SELECTOR", OBJ, "-Wno-undeclared-selector", "-Wundeclared-selector",
         "-Wno-undeclared-selector"),
    WARN_NONE("GCC_WARN_UNDECLARED_SELECTOR", LC | LCXX),
    WARN("CLANG_WARN_DEPRECATED_OBJC_IMPLEMENTATIONS", OBJ, "-Wno-deprecated-implementations",
         "-Wdeprecated-implementations",
         "-Wno-deprecated-implementations"),
    WARN_NONE("CLANG_WARN_DEPRECATED_OBJC_IMPLEMENTATIONS", LC | LCXX),
    ROW1("CLANG_WARN_CXX0X_EXTENSIONS", CXXFAM, "-Wno-c++11-extensions"),
    ROW1("CLANG_WARN_IMPLICIT_FALLTHROUGH", ALL, "-Wno-implicit-fallthrough"),
    {"SDKROOT", K_SYSROOT, ALL, {{0, NULL, NULL, NULL, {NULL, NULL}, NULL}}},
    ROW1("GCC_STRICT_ALIASING", ALL, "-fstrict-aliasing"),
    ROW1("GCC_WARN_ALLOW_INCOMPLETE_PROTOCOL", OBJ, "-Wprotocol"),
    ROW1("GCC_WARN_ABOUT_DEPRECATED_FUNCTIONS", ALL, "-Wdeprecated-declarations"),
    ROW1("GCC_WARN_ABOUT_INVALID_OFFSETOF_MACRO", CXXFAM, "-Winvalid-offsetof"),
    ROW1("CLANG_WARN_IMPLICIT_SIGN_CONVERSION", ALL, "-Wno-sign-conversion"),
    WARN("CLANG_WARN_INFINITE_RECURSION", ALL, "-Wno-infinite-recursion", "-Winfinite-recursion",
         "-Wno-infinite-recursion"),
    WARN("CLANG_WARN_SUSPICIOUS_MOVE", CXXFAM, "-Wno-move", "-Wmove", "-Wno-move"),
    WARN_NONE("CLANG_WARN_SUSPICIOUS_MOVE", CFAM),
    WARN("CLANG_WARN_COMMA", ALL, "-Wno-comma", "-Wcomma", "-Wno-comma"),
    WARN("CLANG_WARN_BLOCK_CAPTURE_AUTORELEASING", ALL, "-Wno-block-capture-autoreleasing",
         "-Wblock-capture-autoreleasing",
         "-Wno-block-capture-autoreleasing"),
    WARN("CLANG_WARN_STRICT_PROTOTYPES", ALL, "-Wno-strict-prototypes", "-Wstrict-prototypes",
         "-Wno-strict-prototypes"),
    WARN("CLANG_WARN_RANGE_LOOP_ANALYSIS", CXXFAM, "-Wno-range-loop-analysis", "-Wrange-loop-analysis",
         "-Wno-range-loop-analysis"),
    WARN_NONE("CLANG_WARN_RANGE_LOOP_ANALYSIS", CFAM),
    ROW1("CLANG_WARN_SEMICOLON_BEFORE_METHOD_BODY", ALL, "-Wno-semicolon-before-method-body"),
    /* settings-standards' Gnu99, C11 and Gnu11, in C; settings-compile's On and settings-standards-modules' (c99);
     * settings-std-explicit's Explicit (gnu17). */
    {"GCC_C_LANGUAGE_STANDARD", K_STD, CFAM,
     {{W_IS, "gnu99", NULL, NULL, {"-std=gnu99", NULL}, NULL}, {W_IS, "c11", NULL, NULL, {"-std=c11", NULL}, NULL},
      {W_IS, "gnu11", NULL, NULL, {"-std=gnu11", NULL}, NULL}, {W_IS, "c99", NULL, NULL, {"-std=c99", NULL}, NULL},
      {W_IS, "gnu17", NULL, NULL, {"-std=gnu17", NULL}, NULL}}},
    /* settings-standards' Gnu99 and C11, in C++; settings-compile's On and settings-standards-modules' (gnu++0x);
     * settings-std-explicit's Explicit (gnu++14). */
    {"CLANG_CXX_LANGUAGE_STANDARD", K_STD, CXXFAM,
     {{W_IS, "gnu++11", NULL, NULL, {"-std=gnu++11", NULL}, NULL}, {W_IS, "c++14", NULL, NULL, {"-std=c++14", NULL}, NULL},
      {W_IS, "gnu++0x", NULL, NULL, {"-std=gnu++11", NULL}, NULL},
      {W_IS, "gnu++14", NULL, NULL, {"-std=gnu++14", NULL}, NULL}}},
    /* settings-compile's On (libc++): -stdlib=libc++ in C++ and Objective-C++, nothing in C and Objective-C; a static
     * library's after WARNING_CFLAGS' words (settings-warnings-libcxx), another's refused beside them. */
    {"CLANG_CXX_LIBRARY", K_CELLS, CXXFAM, {UNSET(NULL), COMPILED_IS("libc++", "-stdlib=libc++")}},
    {"CLANG_CXX_LIBRARY", K_CELLS, CFAM, {UNSET(NULL), COMPILED_IS("libc++", NULL)}},
    /* settings-objc's Arc (YES) and NoArc (NO); in C (Arc's C golden) it gives nothing. */
    {"CLANG_ENABLE_OBJC_ARC", K_CELLS, OBJ,
     {UNSET(NULL), {W_IS, "YES", NULL, NULL, {"-fobjc-arc", NULL}, NULL}, {W_IS, "NO", NULL, NULL, {NULL, NULL}, NULL}}},
    /* settings-objc's Arc (YES with ARC), NoArc (NO without) and ArcWeakUnset (unset with ARC); settings-objc-weak's
     * WeakNoArc (YES without); settings-compile's On (YES, ARC unset) and Off (NO, ARC unset). */
    {"CLANG_ENABLE_OBJC_WEAK", K_CELLS, OBJ,
     {UNSET(NULL), {W_IS, "YES", "CLANG_ENABLE_OBJC_ARC", "YES", {"-fobjc-weak", NULL}, NULL},
      {W_IS, "YES", "CLANG_ENABLE_OBJC_ARC", "NO", {"-fobjc-weak", NULL}, NULL},
      {W_IS, "NO", "CLANG_ENABLE_OBJC_ARC", "NO", {NULL, NULL}, NULL},
      {W_IS, "YES", "CLANG_ENABLE_OBJC_ARC", NULL, {"-fobjc-weak", NULL}, COMPILED_TYPES},
      {W_IS, "NO", "CLANG_ENABLE_OBJC_ARC", NULL, {NULL, NULL}, COMPILED_TYPES}}},
    /* NO gives nothing: settings-compile's Off, a static library, in all four; settings-product-types' Fw, a
     * framework, in Objective-C. YES gives -fmodules in a static library, an application and a tool
     * (settings-compile's On, AppOn, ToolOn, in all four). */
    {"CLANG_ENABLE_MODULES", K_CELLS, ALL,
     {UNSET(NULL), IS("NO", NULL), {W_IS, "YES", NULL, NULL, {"-fmodules", NULL}, MODULES_TYPES}}},
    /* -fno-cxx-modules, as the standard and CLANG_ENABLE_MODULES give it together: the standard unset with YES, after
     * -fmodules (settings-warnings-beside's Modules), and nothing with modules unset (settings-empty); gnu++11 with
     * modules unset,
     * straight after -std= (settings-standards' Gnu99); gnu++0x with YES, after -fmodules (settings-compile's On), and
     * not with modules unset or NO (settings-standards-modules'); nothing for c++14 unset (C11) or NO (settings-compile's
     * Off), gnu++14 or compiler-default unset (settings-std-explicit's). Any other pair is refused. */
    {"CLANG_CXX_LANGUAGE_STANDARD", K_CELLS, CXXFAM,
     {{W_UNSET, NULL, "CLANG_ENABLE_MODULES", "YES", {"-fno-cxx-modules", NULL}, NULL},
      {W_UNSET, NULL, "CLANG_ENABLE_MODULES", NULL, {NULL, NULL}, NULL}, MODULES_IS("gnu++11", NULL, "-fno-cxx-modules"), MODULES_IS("gnu++0x", "YES", "-fno-cxx-modules"),
      MODULES_IS("gnu++0x", NULL, NULL), MODULES_IS("gnu++0x", "NO", NULL), MODULES_IS("c++14", NULL, NULL),
      MODULES_IS("c++14", "NO", NULL), MODULES_IS("gnu++14", NULL, NULL), MODULES_IS("compiler-default", NULL, NULL)}},
    /* -gmodules after -fmodules (and -fno-cxx-modules) for an application and a tool with CLANG_ENABLE_MODULES = YES and
     * this unset, as Xcode leaves it for them (settings-compile-app's AppOn, settings-compile-tool's ToolOn); a static
     * library's is Xcode's NO, which gives nothing (settings-compile's On). The resolver refuses it for a static library
     * (iterm2-3.0.15's SSKeychain prints none where settings-empty prints NO). Before WARNING_CFLAGS' row, whose words
     * settings-warnings-tool's Decoder puts before it, a tool's in C and Objective-C; elsewhere that row refuses them. */
    {"CLANG_ENABLE_MODULE_DEBUGGING", K_CELLS, ALL,
     {{W_UNSET, NULL, "CLANG_ENABLE_MODULES", "YES", {"-gmodules", NULL}, APPLICATION " " TOOL},
      {W_UNSET, NULL, "CLANG_ENABLE_MODULES", "NO", {NULL, NULL}, NULL},
      {W_UNSET, NULL, "CLANG_ENABLE_MODULES", NULL, {NULL, NULL}, NULL},
      {W_DEFAULT_IS, "NO", NULL, NULL, {NULL, NULL}, NULL}, {W_STATIC_REFUSED, NULL, NULL, NULL, {NULL, NULL}, NULL}}},
    /* settings-warnings' Census, Flipped and Plain: its words, after -Wno-semicolon-before-method-body. */
    {"WARNING_CFLAGS", K_WARNING_CFLAGS, ALL, {{0, NULL, NULL, NULL, {NULL, NULL}, NULL}}},
    /* GCC_OPTIMIZATION_LEVEL 0's libc++ hardening, in C++ and Objective-C++ (settings-optimization-types' Lib0 and App0). */
    {"GCC_OPTIMIZATION_LEVEL", K_HARDENING, CXXFAM, {{0, NULL, NULL, NULL, {NULL, NULL}, NULL}}},
    ROW1("GCC_ENABLE_PASCAL_STRINGS", ALL, "-fpascal-strings"),
    /* settings-compile's On (3) and Off (s), in all four; settings-flipped's O0 and O0Arc (0), in C and Objective-C,
     * and settings-optimization-types' (0 and 3) in all four. */
    {"GCC_OPTIMIZATION_LEVEL", K_CELLS, CFAM,
     {UNSET("-Os"), {W_IS, "s", NULL, NULL, {"-Os", NULL}, NULL}, {W_IS, "3", NULL, NULL, {"-O3", NULL}, NULL},
      {W_IS, "0", NULL, NULL, {"-O0", NULL}, NULL}}},
    {"GCC_OPTIMIZATION_LEVEL", K_CELLS, CXXFAM,
     {UNSET("-Os"), {W_IS, "s", NULL, NULL, {"-Os", NULL}, NULL}, {W_IS, "3", NULL, NULL, {"-O3", NULL}, NULL},
      {W_IS, "0", NULL, NULL, {"-O0", NULL}, NULL}}},
    /* settings-compile's On (YES) and Off (NO), here and in the next three settings' rows. */
    {"GCC_NO_COMMON_BLOCKS", K_CELLS, ALL, {UNSET(NULL), COMPILED_IS("YES", "-fno-common"), COMPILED_IS("NO", NULL)}},
    {"ENABLE_NS_ASSERTIONS", K_CELLS, OBJ,
     {UNSET(NULL), COMPILED_IS("NO", "-DNS_BLOCK_ASSERTIONS=1"), COMPILED_IS("YES", NULL)}},
    {"ENABLE_NS_ASSERTIONS", K_CELLS, LC | LCXX, {UNSET(NULL), COMPILED_IS("NO", NULL), COMPILED_IS("YES", NULL)}},
    /* settings-defines', settings-conditions' and settings-inherited-chain's, in C. */
    {"GCC_PREPROCESSOR_DEFINITIONS", K_DEFINES, ALL, {{0, NULL, NULL, NULL, {NULL, NULL}, NULL}}},
    {"ENABLE_STRICT_OBJC_MSGSEND", K_CELLS, OBJ,
     {UNSET("-DOBJC_OLD_DISPATCH_PROTOTYPES=1"), COMPILED_IS("YES", "-DOBJC_OLD_DISPATCH_PROTOTYPES=0"),
      COMPILED_IS("NO", "-DOBJC_OLD_DISPATCH_PROTOTYPES=1")}},
    {"ENABLE_STRICT_OBJC_MSGSEND", K_CELLS, LC | LCXX, {UNSET(NULL), COMPILED_IS("YES", NULL), COMPILED_IS("NO", NULL)}},
    {"GCC_ENABLE_OBJC_EXCEPTIONS", K_CELLS, OBJ,
     {UNSET(NULL), COMPILED_IS("NO", "-fno-objc-exceptions"), COMPILED_IS("YES", NULL)}},
    {"GCC_ENABLE_OBJC_EXCEPTIONS", K_CELLS, LC | LCXX, {UNSET(NULL), COMPILED_IS("NO", NULL), COMPILED_IS("YES", NULL)}},
    ROW1("GCC_CW_ASM_SYNTAX", ALL, "-fasm-blocks"),
    /* With DEBUG_INFORMATION_FORMAT: settings-empty's (unset, dwarf), Census' (YES, dwarf-with-dsym), Flipped's (NO,
     * dwarf). */
    {"GCC_GENERATE_DEBUGGING_SYMBOLS", K_DEBUG, ALL, {{0, NULL, NULL, NULL, {NULL, NULL}, NULL}}},
    /* Xcode's YES for an application and a tool (settings-product-types' App and Tool), in Objective-C, and in the
     * other three (settings-product-languages' App and Tool); unset for the other product types' goldens, in all four. */
    {"GCC_SYMBOLS_PRIVATE_EXTERN", K_CELLS, LOBJC, {UNSET(NULL), DEFAULT_IS("YES", "-fvisibility=hidden")}},
    {"GCC_SYMBOLS_PRIVATE_EXTERN", K_CELLS, LC | CXXFAM,
     {UNSET(NULL), TYPED_DEFAULT_IS("YES", "-fvisibility=hidden", APPLICATION),
      TYPED_DEFAULT_IS("YES", "-fvisibility=hidden", TOOL)}},
    /* Xcode's YES for every product type but a static library gives nothing in Objective-C (App, Tool, Fw, Bundle,
     * Tests) and in C (Dylib); in C++ and Objective-C++, -fvisibility-inlines-hidden for an application and a tool
     * (settings-product-languages' and settings-optimization-types' App0 and App3) and a framework
     * (settings-compile-framework-off's FwOff, settings-framework-modules' Fw), no compared golden showing another. */
    {"GCC_INLINES_ARE_PRIVATE_EXTERN", K_CELLS, CFAM, {UNSET(NULL), DEFAULT_IS("YES", NULL)}},
    {"GCC_INLINES_ARE_PRIVATE_EXTERN", K_CELLS, CXXFAM,
     {UNSET(NULL), TYPED_DEFAULT_IS("YES", "-fvisibility-inlines-hidden", APPLICATION),
      TYPED_DEFAULT_IS("YES", "-fvisibility-inlines-hidden", TOOL),
      TYPED_DEFAULT_IS("YES", "-fvisibility-inlines-hidden", FRAMEWORK)}},
    /* Xcode's NO for an application gives nothing in Objective-C (App), and in the other three
     * (settings-product-languages' App). */
    {"GCC_DYNAMIC_NO_PIC", K_CELLS, LOBJC, {UNSET(NULL), DEFAULT_IS("NO", NULL)}},
    {"GCC_DYNAMIC_NO_PIC", K_CELLS, LC | CXXFAM, {UNSET(NULL), TYPED_DEFAULT_IS("NO", NULL, APPLICATION)}},
    /* Xcode's NO, and a level's, gives nothing (settings-empty); YES gives nothing in C and Objective-C for a framework
     * with CLANG_ENABLE_MODULES = NO (settings-user-paths-types' Fw, as ColorPicker) or unset
     * (settings-framework-defines-module's FwDefines), and for a static library with it unset (settings-defines-module's
     * Lib). */
    {"DEFINES_MODULE", K_CELLS, CFAM,
     {UNSET(NULL), IS("NO", NULL), {W_IS, "YES", "CLANG_ENABLE_MODULES", "NO", {NULL, NULL}, FRAMEWORK},
      {W_IS, "YES", "CLANG_ENABLE_MODULES", NULL, {NULL, NULL}, FRAMEWORK " " STATIC_LIBRARY}}},
    {"DEFINES_MODULE", K_CELLS, CXXFAM, {UNSET(NULL), IS("NO", NULL)}},
    /* The header maps hmap writes, in every golden: -iquote generated-files, -I own-target-headers, -I
     * all-target-headers, -iquote project-headers. */
    {"USE_HEADERMAP", K_HMAPS, ALL, {{0, NULL, NULL, NULL, {NULL, NULL}, NULL}}},
    /* settings-user-paths': -iquote of each word under ALWAYS_SEARCH_USER_PATHS = NO (NoUser), -I under YES (User). */
    {"USER_HEADER_SEARCH_PATHS", K_UPATHS, ALL, {{0, NULL, NULL, NULL, {NULL, NULL}, NULL}}},
    /* Xcode's default, @BUILD@/Release/include, in every golden; settings-space-in-path's own. */
    {"HEADER_SEARCH_PATHS", K_IPATHS, ALL, {{0, NULL, NULL, NULL, {NULL, NULL}, NULL}}},
    /* Xcode's implicit -I of $(DERIVED_FILE_DIR)-$(CURRENT_VARIANT)/$(CURRENT_ARCH), $(DERIVED_FILE_DIR)/$(CURRENT_ARCH)
     * and $(DERIVED_FILE_DIR), in every golden. */
    {"DERIVED_FILE_DIR", K_DERIVED, ALL, {{0, NULL, NULL, NULL, {NULL, NULL}, NULL}}},
    /* Xcode's default, @BUILD@/Release, in every golden. */
    {"FRAMEWORK_SEARCH_PATHS", K_FPATHS, ALL, {{0, NULL, NULL, NULL, {NULL, NULL}, NULL}}},
    /* Empty but for a unit test's, Xcode's testing search paths: -iframework each, after -F and before OTHER_CFLAGS
     * (settings-unit-test's Tests, in Objective-C; settings-unit-test-more's, in C and Objective-C, with -DUT_FLAG). */
    {"SYSTEM_FRAMEWORK_SEARCH_PATHS", K_SYSFPATHS, ALL, {{0, NULL, NULL, NULL, {NULL, NULL}, NULL}}},
    /* settings-references', settings-xcconfig's, settings-inherited-*'s, settings-conditions', in C. */
    {"OTHER_CFLAGS", K_WORDS, CFAM, {{0, NULL, NULL, NULL, {NULL, NULL}, NULL}}},
    {"OTHER_CPLUSPLUSFLAGS", K_CXXWORDS, CXXFAM, {{0, NULL, NULL, NULL, {NULL, NULL}, NULL}}},
    /* settings-objc's Arc (precompiled) and NoArc. */
    {"GCC_PREFIX_HEADER", K_PREFIX, ALL, {{0, NULL, NULL, NULL, {NULL, NULL}, NULL}}},
    {"GCC_PRECOMPILE_PREFIX_HEADER", K_CELLS, ALL,
     {UNSET(NULL), {W_IS, "YES", NULL, NULL, {NULL, NULL}, NULL}, {W_IS, "NO", NULL, NULL, {NULL, NULL}, NULL}}},
    /* settings-compile's On (YES) and Off (NO): no argument. */
    {"CLANG_ENABLE_CODE_COVERAGE", K_CELLS, ALL, {UNSET(NULL), COMPILED_IS("YES", NULL), COMPILED_IS("NO", NULL)}},
    /* Xcode's DEFAULT_COMPILER, the only value settings gives it (an empty one is it, another refused): every golden
     * of every product type is compiled so, and none shows an argument for it. */
    {"GCC_VERSION", K_CELLS, ALL, {IS("com.apple.compilers.llvm.clang.1_0", NULL)}},
    /* Xcode 27.2 knows no such setting; settings-warnings' Census sets it NO, Flipped YES, and neither compile shows
     * an argument for it. */
    WARN_NONE("GCC_WARN_PROTOTYPE_CONVERSION", ALL),
    /* No golden sets it, so none shows where its arguments go: empty, or refused. It is not in CATALOG.txt, which
     * holds only what -showBuildSettings printed and the clang specification's names, but Xcode reads it. */
    {"SYSTEM_HEADER_SEARCH_PATHS", K_EMPTY_ONLY, ALL, {{0, NULL, NULL, NULL, {NULL, NULL}, NULL}}},
};

/* Settings read through others: what -target is made of, read by the MACOSX_DEPLOYMENT_TARGET row, the module
 * session file, read by the CLANG_ENABLE_MODULES row, and the testing search paths, which reach a compile only
 * through SYSTEM_FRAMEWORK_SEARCH_PATHS, a unit test's typed default (they refer to DEVELOPER_DIR, so checking them
 * would need --developer-dir for every compile). */
static const char *const kReadElsewhere[] = {"CLANG_MODULES_BUILD_SESSION_FILE", "CURRENT_ARCH",
                                             "DEBUG_INFORMATION_FORMAT", "LLVM_TARGET_TRIPLE_OS_VERSION",
                                             "LLVM_TARGET_TRIPLE_VENDOR", "TEST_FRAMEWORK_SEARCH_PATHS"};

/* Settings that bear on a compile and that no golden shows an argument for: each must be unset, Xcode's own value
 * (its table's, or a built-in), or a level's value equal to the table's; anything else is refused. Sorted bytewise. */
static const char *const kChecked[] = {
    "APPLICATION_EXTENSION_API_ONLY", "BUILD_VARIANTS", "CC", "CLANG_ADDRESS_SANITIZER",
    "CLANG_ADDRESS_SANITIZER_ALLOW_ERROR_RECOVERY", "CLANG_ADDRESS_SANITIZER_CONTAINER_OVERFLOW",
    "CLANG_ADDRESS_SANITIZER_USE_AFTER_SCOPE", "CLANG_ALLOW_NON_MODULAR_INCLUDES_IN_FRAMEWORK_MODULES",
    "CLANG_BOUNDS_SAFETY_BRINGUP_MISSING_CHECKS", "CLANG_BOUNDS_SAFETY_BRINGUP_MISSING_CHECKS_OPT_OUTS",
    "CLANG_BOUNDS_SAFETY_SOFT_TRAPS", "CLANG_CACHE_FINE_GRAINED_OUTPUTS", "CLANG_COHORT_ARCHS",
    "CLANG_COVERAGE_MAPPING", "CLANG_CXX_STANDARD_LIBRARY_HARDENING",
    "CLANG_DEBUG_INFORMATION_LEVEL", "CLANG_DEBUG_MODULES", "CLANG_DISABLE_CXX_MODULES", "CLANG_ENABLE_APP_EXTENSION",
    "CLANG_ENABLE_BOUNDS_ATTRIBUTES", "CLANG_ENABLE_BOUNDS_SAFETY", "CLANG_ENABLE_COMPILE_CACHE",
    "CLANG_ENABLE_CPLUSPLUS_TYPED_ALLOCATOR_SUPPORT",
    "CLANG_ENABLE_CPP_STATIC_DESTRUCTORS", "CLANG_ENABLE_C_TYPED_ALLOCATOR_SUPPORT", "CLANG_ENABLE_EXPLICIT_MODULES",
    "CLANG_ENABLE_MODULE_IMPLEMENTATION_OF", "CLANG_ENABLE_OBJC_ARC_EXCEPTIONS",
    "CLANG_ENABLE_PREFIX_MAPPING", "CLANG_ENABLE_PROJECT_PREFIX_MAPPING", "CLANG_ENABLE_SECURITY_COMPILER_WARNINGS",
    "CLANG_ENABLE_STACK_ZERO_INIT", "CLANG_INSTRUMENT_FOR_OPTIMIZATION_PROFILING", "CLANG_LIBFUZZER",
    "CLANG_MEMORY_TAGGING_ADDRESS_SANITIZER", "CLANG_MODULES_AUTOLINK", "CLANG_MODULES_DISABLE_PRIVATE_WARNING",
    "CLANG_MODULES_IGNORE_MACROS", "CLANG_MODULES_PRUNE_AFTER", "CLANG_MODULES_PRUNE_INTERVAL",
    "CLANG_MODULES_VALIDATE_SYSTEM_HEADERS", "CLANG_MODULE_LSV", "CLANG_OMIT_FRAME_POINTERS",
    "CLANG_OPTIMIZATION_PROFILE_FILE", "CLANG_OTHER_PREFIX_MAPPINGS", "CLANG_RETAIN_COMMENTS_FROM_SYSTEM_HEADERS",
    "CLANG_SANITIZER_COVERAGE", "CLANG_SCUDO_SANITIZER", "CLANG_TARGET_TRIPLE_ARCHS", "CLANG_TARGET_TRIPLE_VARIANTS",
    "CLANG_THREAD_SANITIZER", "CLANG_TOOLCHAIN_FLAGS", "CLANG_TRIVIAL_AUTO_VAR_INIT",
    "CLANG_UNDEFINED_BEHAVIOR_SANITIZER", "CLANG_UNDEFINED_BEHAVIOR_SANITIZER_INTEGER",
    "CLANG_UNDEFINED_BEHAVIOR_SANITIZER_NULLABILITY", "CLANG_UNDEFINED_BEHAVIOR_SANITIZER_TRAP_ON_SECURITY_ISSUES",
    "CLANG_UNDEFINED_BEHAVIOR_SANITIZER_TRAP_ON_SECURITY_ISSUES_OPT", "CLANG_USE_OPTIMIZATION_PROFILE",
    "CLANG_WARN_ASSIGN_ENUM", "CLANG_WARN_ATOMIC_IMPLICIT_SEQ_CST", "CLANG_WARN_COMPLETION_HANDLER_MISUSE",
    "CLANG_WARN_DELETE_NON_VIRTUAL_DTOR", "CLANG_WARN_DOCUMENTATION_COMMENTS",
    "CLANG_WARN_FRAMEWORK_INCLUDE_PRIVATE_FROM_PUBLIC", "CLANG_WARN_MISSING_NOESCAPE",
    "CLANG_WARN_NULLABLE_TO_NONNULL_CONVERSION", "CLANG_WARN_OBJC_EXPLICIT_OWNERSHIP_TYPE",
    "CLANG_WARN_OBJC_MISSING_PROPERTY_SYNTHESIS", "CLANG_WARN_PRAGMA_PACK", "CLANG_WARN_PRIVATE_MODULE",
    "CLANG_WARN_QUOTED_INCLUDE_IN_FRAMEWORK_HEADER", "CLANG_WARN_UNGUARDED_AVAILABILITY",
    "CLANG_WARN_UNSAFE_BUFFER_USAGE", "CLANG_WARN_VEXING_PARSE", "CLANG_WARN_XNU_TYPED_ALLOCATORS",
    "CLANG_WARN__ARC_BRIDGE_CAST_NONARC", "CLANG_X86_VECTOR_INSTRUCTIONS", "CPLUSPLUS", "CURRENT_VARIANT",
    "DEBUGGING_SYMBOLS", "DEBUG_INFORMATION_VERSION", "DEFAULT_COMPILER", "DEFAULT_SSE_LEVEL_3_NO",
    "DEFAULT_SSE_LEVEL_3_SUPPLEMENTAL_NO", "DEFAULT_SSE_LEVEL_3_SUPPLEMENTAL_YES", "DEFAULT_SSE_LEVEL_3_YES",
    "DEFAULT_SSE_LEVEL_4_1_NO", "DEFAULT_SSE_LEVEL_4_1_YES", "DEFAULT_SSE_LEVEL_4_2_NO", "DEFAULT_SSE_LEVEL_4_2_YES",
    "ENABLE_APPLE_KEXT_CODE_GENERATION", "ENABLE_BLOCKS", "ENABLE_CODE_COVERAGE",
    "ENABLE_COHORT_ARCHS", "ENABLE_CPLUSPLUS_BOUNDS_SAFE_BUFFERS", "ENABLE_C_BOUNDS_SAFETY",
    "ENABLE_DEFAULT_HEADER_SEARCH_PATHS", "ENABLE_DEFAULT_SEARCH_PATHS", "ENABLE_ENHANCED_SECURITY",
    "ENABLE_HARDWARE_CHECKED_POINTER_ARITHMETIC_SLICE", "ENABLE_POINTER_AUTHENTICATION",
    "ENABLE_SDK_IMPORTS", "ENABLE_SECURITY_COMPILER_WARNINGS", "ENABLE_SYSTEM_SANITIZERS", "ENABLE_TESTABILITY",
    "ENABLE_TESTING_SEARCH_PATHS", "EXCLUDED_RECURSIVE_SEARCH_PATH_SUBDIRECTORIES", "GCC3_VERSION",
    "GCC_CHAR_IS_UNSIGNED_CHAR", "GCC_DEBUG_INFORMATION_FORMAT", "GCC_DEBUG_INFORMATION_VERSION",
    "GCC_ENABLE_ASM_KEYWORD", "GCC_ENABLE_BUILTIN_FUNCTIONS", "GCC_ENABLE_CPP_EXCEPTIONS", "GCC_ENABLE_CPP_RTTI",
    "GCC_ENABLE_EXCEPTIONS", "GCC_ENABLE_FLOATING_POINT_LIBRARY_CALLS", "GCC_ENABLE_KERNEL_DEVELOPMENT",
    "GCC_ENABLE_SSE3_EXTENSIONS", "GCC_ENABLE_SSE41_EXTENSIONS",
    "GCC_ENABLE_SSE42_EXTENSIONS", "GCC_ENABLE_SUPPLEMENTAL_SSE3_INSTRUCTIONS", "GCC_FAST_MATH",
    "GCC_GENERATE_TEST_COVERAGE_FILES", "GCC_INCREASE_PRECOMPILED_HEADER_SHARING",
    "GCC_INPUT_FILETYPE", "GCC_INSTRUMENT_PROGRAM_FLOW_ARCS", "GCC_OBJC_ABI_VERSION",
    "GCC_OBJC_LEGACY_DISPATCH", "GCC_OPERATION", "GCC_PFE_FILE_C_DIALECTS",
    "GCC_PREPROCESSOR_DEFINITIONS_NOT_USED_IN_PRECOMPS", "GCC_PRODUCT_TYPE_PREPROCESSOR_DEFINITIONS",
    "GCC_REUSE_STRINGS", "GCC_SHORT_ENUMS", "GCC_THREADSAFE_STATICS",
    "GCC_TREAT_IMPLICIT_FUNCTION_DECLARATIONS_AS_ERRORS", "GCC_TREAT_INCOMPATIBLE_POINTER_TYPE_WARNINGS_AS_ERRORS",
    "GCC_TREAT_WARNINGS_AS_ERRORS", "GCC_UNROLL_LOOPS", "GCC_USE_GCC3_PFE_SUPPORT",
    "GCC_USE_STANDARD_INCLUDE_SEARCHING", "GCC_VERSION_IDENTIFIER", "GCC_WARN_INHIBIT_ALL_WARNINGS",
    "GCC_WARN_PEDANTIC", "GCC_WINDOWS_LIBC_RUNTIME", "GENERATE_PROFILING_CODE", "KASAN_CFLAGS_CLASSIC",
    "KASAN_CFLAGS_TBI", "KASAN_DEFAULT_CFLAGS", "LLVM_IMPLICIT_AGGRESSIVE_OPTIMIZATIONS", "LLVM_LTO",
    "LLVM_TARGET_TRIPLE_OS_VERSION_NO", "LLVM_TARGET_TRIPLE_OS_VERSION_YES", "NO_COMMON", "PASCAL_STRINGS",
    "PRECOMPS_INCLUDE_HEADERS_FROM_BUILT_PRODUCTS_DIR", "PROFILING_CODE", "RECURSIVE_SEARCH_PATHS_FOLLOW_SYMLINKS",
    "SUPPRESS_WARNINGS", "TOOLCHAINS", "USE_DYNAMIC_NO_PIC", "_CLANG_ENABLE_TYPED_ALLOCATOR_SUPPORT_DEFAULT",
    "_CLANG_ENABLE_TYPED_ALLOCATOR_SUPPORT_DEFAULT_ENHANCED_SECURITY_NO",
    "_CLANG_ENABLE_TYPED_ALLOCATOR_SUPPORT_DEFAULT_ENHANCED_SECURITY_YES", "_CLANG_TRIVIAL_AUTO_VAR_INIT_DEFAULT",
    "_CLANG_TRIVIAL_AUTO_VAR_INIT_DEFAULT_ENABLE_ZERO_INIT_NO",
    "_CLANG_TRIVIAL_AUTO_VAR_INIT_DEFAULT_ENABLE_ZERO_INIT_YES", "_UNSAFE_BUFFER_USAGE_DEFAULT",
    "_UNSAFE_BUFFER_USAGE_DEFAULT_ENABLE_SAFE_BUFFERS_NO", "_UNSAFE_BUFFER_USAGE_DEFAULT_ENABLE_SAFE_BUFFERS_YES",
    "__ENHANCED_SECURITY_OR_BOUNDS_SAFE_BUFFERS", "__ENHANCED_SECURITY_OR_BOUNDS_SAFE_BUFFERS_NO_NO",
    "__ENHANCED_SECURITY_OR_BOUNDS_SAFE_BUFFERS_NO_YES", "__ENHANCED_SECURITY_OR_BOUNDS_SAFE_BUFFERS_YES_NO",
    "__ENHANCED_SECURITY_OR_BOUNDS_SAFE_BUFFERS_YES_YES", "__LIBRARY_HARDENING_DEFAULT_VALUE",
    "__LIBRARY_HARDENING_DEFAULT_VALUE_OPT_LEVEL_0_ENHANCED_SECURITY_OR_BOUNDS_SAFE_BUFFERS_NO",
    "__LIBRARY_HARDENING_DEFAULT_VALUE_OPT_LEVEL_0_ENHANCED_SECURITY_OR_BOUNDS_SAFE_BUFFERS_YES",
    "__LIBRARY_HARDENING_DEFAULT_VALUE_OPT_LEVEL_1_ENHANCED_SECURITY_OR_BOUNDS_SAFE_BUFFERS_YES",
    "__LIBRARY_HARDENING_DEFAULT_VALUE_OPT_LEVEL_2_ENHANCED_SECURITY_OR_BOUNDS_SAFE_BUFFERS_YES",
    "__LIBRARY_HARDENING_DEFAULT_VALUE_OPT_LEVEL_3_ENHANCED_SECURITY_OR_BOUNDS_SAFE_BUFFERS_YES",
    "__LIBRARY_HARDENING_DEFAULT_VALUE_OPT_LEVEL_fast_ENHANCED_SECURITY_OR_BOUNDS_SAFE_BUFFERS_YES",
    "__LIBRARY_HARDENING_DEFAULT_VALUE_OPT_LEVEL_s_ENHANCED_SECURITY_OR_BOUNDS_SAFE_BUFFERS_YES",
    "__LIBRARY_HARDENING_DEFAULT_VALUE_OPT_LEVEL_z_ENHANCED_SECURITY_OR_BOUNDS_SAFE_BUFFERS_YES",
    "__ORIGINAL_SDK_DEFINED_LLVM_TARGET_TRIPLE_SYS",
};

/* What Xcode 27.2 knows (CATALOG.txt) that bears on no compile: signing, linking, installing, Info.plist and
 * resources, the analyzer and the index, Swift, Java and Metal, other platforms, Xcode's own plumbing (dependency
 * files, caches, diagnostics' format, which the goldens' capture drops), and paths and names that matter only
 * through the settings that refer to them. Sorted bytewise. */
static const char *const kNoEffect[] = {
    "ACTION", "AD_HOC_CODE_SIGNING_ALLOWED", "AGGREGATE_TRACKED_DOMAINS", "ALLOW_BUILD_REQUEST_OVERRIDES",
    "ALLOW_TARGET_PLATFORM_SPECIALIZATION", "ALTERNATE_GROUP", "ALTERNATE_MODE", "ALTERNATE_OWNER",
    "ALTERNATIVE_DISTRIBUTION_WEB", "ALWAYS_EMBED_SWIFT_STANDARD_LIBRARIES", "APPLY_RULES_IN_COPY_FILES",
    "APPLY_RULES_IN_COPY_HEADERS", "APP_SHORTCUTS_ENABLE_FLEXIBLE_MATCHING", "ARCHS", "ARCHS_BASE", "ARCHS_STANDARD",
    "ARCHS_STANDARD_32_64_BIT", "ARCHS_STANDARD_32_BIT", "ARCHS_STANDARD_64_BIT", "ARCHS_STANDARD_INCLUDING_64_BIT",
    "ARCH_COHORT_arm64e", "ARC_LINKER_ARG_LINKER_DRIVER", "ARC_LINKER_ARG_LINKER_DRIVER_clang",
    "ARC_LINKER_ARG_LINKER_DRIVER_swiftc", "ASSETCATALOG_COMPILER_APPICON_NAME", "AUTOMATICALLY_MERGE_DEPENDENCIES",
    "AUTOMATION_APPLE_EVENTS", "AVAILABLE_PLATFORMS", "BUILD_ACTIVE_RESOURCES_ONLY", "BUILD_COMPONENTS", "BUILD_DIR",
    "BUILD_LIBRARY_FOR_DISTRIBUTION", "BUILD_ONLY_KNOWN_LOCALIZATIONS", "BUILD_ROOT", "BUILD_STYLE",
    "BUILT_PRODUCTS_DIR", "BUNDLE_CONTENTS_FOLDER_PATH", "BUNDLE_CONTENTS_FOLDER_PATH_deep",
    "BUNDLE_EXECUTABLE_FOLDER_NAME_deep", "BUNDLE_EXECUTABLE_FOLDER_PATH", "BUNDLE_EXTENSIONS_FOLDER_PATH",
    "BUNDLE_FORMAT", "BUNDLE_FRAMEWORKS_FOLDER_PATH", "BUNDLE_PLUGINS_FOLDER_PATH",
    "BUNDLE_PRIVATE_HEADERS_FOLDER_PATH", "BUNDLE_PUBLIC_HEADERS_FOLDER_PATH", "CACHE_ROOT", "CCHROOT", "CHMOD",
    "CHOWN", "CLANG_ANALYZER_DEADCODE_DEADSTORES", "CLANG_ANALYZER_DEFINES", "CLANG_ANALYZER_DIVIDE_BY_ZERO",
    "CLANG_ANALYZER_EXEC", "CLANG_ANALYZER_GCD", "CLANG_ANALYZER_GCD_PERFORMANCE",
    "CLANG_ANALYZER_LIBKERN_RETAIN_COUNT", "CLANG_ANALYZER_LOCALIZABILITY_EMPTY_CONTEXT",
    "CLANG_ANALYZER_LOCALIZABILITY_NONLOCALIZED", "CLANG_ANALYZER_MALLOC", "CLANG_ANALYZER_MEMORY_MANAGEMENT",
    "CLANG_ANALYZER_MIG_CONVENTIONS", "CLANG_ANALYZER_NONNULL", "CLANG_ANALYZER_NULL_DEREFERENCE",
    "CLANG_ANALYZER_NUMBER_OBJECT_CONVERSION", "CLANG_ANALYZER_OBJC_ATSYNC", "CLANG_ANALYZER_OBJC_COLLECTIONS",
    "CLANG_ANALYZER_OBJC_DEALLOC", "CLANG_ANALYZER_OBJC_GENERICS", "CLANG_ANALYZER_OBJC_INCOMP_METHOD_TYPES",
    "CLANG_ANALYZER_OBJC_NSCFERROR", "CLANG_ANALYZER_OBJC_RETAIN_COUNT", "CLANG_ANALYZER_OBJC_SELF_INIT",
    "CLANG_ANALYZER_OBJC_UNUSED_IVARS", "CLANG_ANALYZER_OSOBJECT_C_STYLE_CAST", "CLANG_ANALYZER_OTHER_CHECKERS",
    "CLANG_ANALYZER_OTHER_FLAGS", "CLANG_ANALYZER_OUTPUT", "CLANG_ANALYZER_OUTPUT_DIR",
    "CLANG_ANALYZER_REPORT_MAIN_SOURCE_FILE", "CLANG_ANALYZER_SECURITY_BUFFER_OVERFLOW_EXPERIMENTAL",
    "CLANG_ANALYZER_SECURITY_FLOATLOOPCOUNTER", "CLANG_ANALYZER_SECURITY_INSECUREAPI_GETPW_GETS",
    "CLANG_ANALYZER_SECURITY_INSECUREAPI_MKSTEMP", "CLANG_ANALYZER_SECURITY_INSECUREAPI_RAND",
    "CLANG_ANALYZER_SECURITY_INSECUREAPI_STRCPY", "CLANG_ANALYZER_SECURITY_INSECUREAPI_UNCHECKEDRETURN",
    "CLANG_ANALYZER_SECURITY_INSECUREAPI_VFORK", "CLANG_ANALYZER_SECURITY_KEYCHAIN_API",
    "CLANG_ANALYZER_USE_AFTER_MOVE", "CLANG_CLANG_COVERAGE_MAPPING_LINKER_ARGS", "CLANG_COLOR_DIAGNOSTICS",
    "CLANG_COVERAGE_MAPPING_LINKER_ARGS", "CLANG_INDEX_STORE_COMPRESS", "CLANG_INDEX_STORE_ENABLE",
    "CLANG_INDEX_STORE_IGNORE_MACROS", "CLANG_INDEX_STORE_ONLY_PROJECT_FILES", "CLANG_INDEX_STORE_PATH",
    "CLANG_LINK_OBJC_RUNTIME", "CLANG_MACRO_BACKTRACE_LIMIT", "CLANG_MODULE_CACHE_PATH",
    "CLANG_STATIC_ANALYZER_MODE", "CLANG_STATIC_ANALYZER_MODE_ACTION_deep",
    "CLANG_STATIC_ANALYZER_MODE_ACTION_shallow", "CLANG_STATIC_ANALYZER_MODE_ON_ANALYZE_ACTION",
    "CLANG_TIDY_BUGPRONE_ASSERT_SIDE_EFFECT", "CLANG_TIDY_BUGPRONE_INFINITE_LOOP",
    "CLANG_TIDY_BUGPRONE_MOVE_FORWARDING_REFERENCE", "CLANG_TIDY_BUGPRONE_REDUNDANT_BRANCH_CONDITION",
    "CLANG_TIDY_MISC_REDUNDANT_EXPRESSION", "CLANG_USE_RESPONSE_FILE", "CLASS_FILE_DIR", "CLEAN_PRECOMPS",
    "CLONE_HEADERS", "CODESIGNING_FOLDER_PATH", "CODE_SIGNING_ALLOWED", "CODE_SIGNING_REQUIRED",
    "CODE_SIGNING_REQUIRES_TEAM", "CODE_SIGN_IDENTITY", "CODE_SIGN_IDENTITY_NO", "CODE_SIGN_IDENTITY_YES",
    "CODE_SIGN_INJECT_BASE_ENTITLEMENTS", "CODE_SIGN_STYLE", "COLOR_DIAGNOSTICS", "COMBINE_HIDPI_IMAGES",
    "COMPILATION_CACHE_CAS_PATH", "COMPILATION_CACHE_KEEP_CAS_DIRECTORY", "COMPILER_INDEX_STORE_ENABLE",
    "COMPOSITE_SDK_DIRS", "COMPRESS_PNG_FILES", "CONFIGURATION", "CONFIGURATION_BUILD_DIR", "CONFIGURATION_TEMP_DIR",
    "CONTENTS_FOLDER_PATH", "CONTENTS_FOLDER_PATH_SHALLOW_BUNDLE_NO", "CONTENTS_FOLDER_PATH_SHALLOW_BUNDLE_YES",
    "COPYING_PRESERVES_HFS_DATA", "COPY_HEADERS_RUN_UNIFDEF", "COPY_PHASE_STRIP", "CP",
    "CREATE_INFOPLIST_SECTION_IN_BINARY", "CURRENT_PROJECT_VERSION", "CURRENT_VERSION", "DEAD_CODE_STRIPPING",
    "DEFAULT_DEXT_INSTALL_PATH", "DEFAULT_KEXT_INSTALL_PATH", "DEPLOYMENT_LOCATION", "DEPLOYMENT_POSTPROCESSING",
    "DEPLOYMENT_TARGET_SETTING_NAME", "DEPLOYMENT_TARGET_SUGGESTED_VALUES", "DERIVED_FILES_DIR",
    "DERIVED_SOURCES_DIR", "DEVELOPER_APPLICATIONS_DIR", "DEVELOPER_BIN_DIR", "DEVELOPER_DIR",
    "DEVELOPER_FRAMEWORKS_DIR", "DEVELOPER_FRAMEWORKS_DIR_QUOTED", "DEVELOPER_LIBRARY_DIR", "DEVELOPER_SDK_DIR",
    "DEVELOPER_TOOLS_DIR", "DEVELOPER_USR_DIR", "DEVELOPMENT_LANGUAGE", "DEVELOPMENT_TEAM",
    "DIAGNOSE_MISSING_TARGET_DEPENDENCIES", "DIFF", "DOCUMENTATION_FOLDER_PATH", "DONT_GENERATE_INFOPLIST_FILE",
    "DRIVERKIT_DEPLOYMENT_TARGET", "DSTROOT", "DT_TOOLCHAIN_DIR", "DWARF_DSYM_FILE_NAME",
    "DWARF_DSYM_FILE_SHOULD_ACCOMPANY_PRODUCT", "DWARF_DSYM_FOLDER_PATH", "DYLIB_COMPATIBILITY_VERSION",
    "DYLIB_CURRENT_VERSION", "DYLIB_INSTALL_NAME_BASE", "DYLIB_INSTALL_NAME_BASE_apple", "DYNAMIC_LIBRARY_EXTENSION",
    "EAGER_COMPILATION_ALLOW_SCRIPTS", "EAGER_LINKING", "EMBEDDED_CONTENT_CONTAINS_SWIFT", "EMBEDDED_PROFILE_NAME",
    "EMBED_ASSET_PACKS_IN_PRODUCT_BUNDLE", "ENABLE_APP_SANDBOX", "ENABLE_DEBUG_DYLIB", "ENABLE_HARDENED_RUNTIME",
    "ENABLE_HEADER_DEPENDENCIES", "ENABLE_INCOMING_NETWORK_CONNECTIONS", "ENABLE_ON_DEMAND_RESOURCES",
    "ENABLE_OUTGOING_NETWORK_CONNECTIONS", "ENABLE_RESOURCE_ACCESS_AUDIO_INPUT", "ENABLE_RESOURCE_ACCESS_BLUETOOTH",
    "ENABLE_RESOURCE_ACCESS_CALENDARS", "ENABLE_RESOURCE_ACCESS_CAMERA", "ENABLE_RESOURCE_ACCESS_CONTACTS",
    "ENABLE_RESOURCE_ACCESS_LOCATION", "ENABLE_RESOURCE_ACCESS_PHOTO_LIBRARY", "ENABLE_RESOURCE_ACCESS_PRINTING",
    "ENABLE_RESOURCE_ACCESS_USB", "ENABLE_USER_SCRIPT_SANDBOXING", "ENFORCE_VALID_ARCHS", "ENTITLEMENTS_ALLOWED",
    "ENTITLEMENTS_DESTINATION", "ENTITLEMENTS_REQUIRED", "EXCLUDED_INSTALLSRC_SUBDIRECTORY_PATTERNS",
    "EXECUTABLES_FOLDER_PATH", "EXECUTABLE_EXTENSION", "EXECUTABLE_FOLDER_PATH",
    "EXECUTABLE_FOLDER_PATH_SHALLOW_BUNDLE_NO", "EXECUTABLE_FOLDER_PATH_SHALLOW_BUNDLE_YES", "EXECUTABLE_NAME",
    "EXECUTABLE_PATH", "EXECUTABLE_PREFIX", "EXECUTABLE_SUFFIX", "EXTENSIONS_FOLDER_PATH", "FILE_LIST",
    "FIXED_FILES_DIR", "FRAMEWORKS_FOLDER_PATH", "FRAMEWORK_FLAG_PREFIX", "FRAMEWORK_VERSION", "FULL_PRODUCT_NAME",
    "FUSE_BUILD_PHASES", "FUSE_BUILD_SCRIPT_PHASES", "GCC_LINK_WITH_DYNAMIC_LIBRARIES", "GENERATED_MODULEMAP_DIR",
    "GENERATED_TEST_ENTRY_POINT_PATH",
    "GENERATE_INFOPLIST_FILE", "GENERATE_INTERMEDIATE_TEXT_BASED_STUBS", "GENERATE_PKGINFO_FILE",
    "GENERATE_PRELINK_OBJECT_FILE", "GENERATE_TEXT_BASED_STUBS", "GID", "GROUP", "HOME", "HOST_ARCH", "HOST_PLATFORM",
    "ICONV", "IMPLICIT_DEPENDENCY_DOMAIN", "INDEX_ENABLE_OPTIMIZATION_LEVEL_OVERRIDE", "INDEX_STORE_COMPRESS",
    "INDEX_STORE_ONLY_PROJECT_FILES", "INFOPLIST_ENABLE_CFBUNDLEICONS_MERGE", "INFOPLIST_EXPAND_BUILD_SETTINGS",
    "INFOPLIST_FILE", "INFOPLIST_OUTPUT_FORMAT", "INFOPLIST_PATH", "INFOPLIST_PREPROCESS", "INFOSTRINGS_PATH",
    "INLINE_PRIVATE_FRAMEWORKS", "INSTALLAPI_IGNORE_SKIP_INSTALL", "INSTALLHDRS_COPY_PHASE",
    "INSTALLHDRS_SCRIPT_PHASE", "INSTALL_DIR", "INSTALL_GROUP", "INSTALL_MODE_FLAG", "INSTALL_OWNER", "INSTALL_PATH",
    "INSTALL_ROOT", "IOS_UNZIPPERED_TWIN_PREFIX_PATH", "IPHONEOS_DEPLOYMENT_TARGET", "IS_MACCATALYST",
    "IS_UNOPTIMIZED_BUILD", "JAVAC_DEFAULT_FLAGS", "JAVA_APP_STUB", "JAVA_ARCHIVE_CLASSES", "JAVA_ARCHIVE_TYPE",
    "JAVA_COMPILER", "JAVA_FOLDER_PATH", "JAVA_FRAMEWORK_RESOURCES_DIRS", "JAVA_JAR_FLAGS", "JAVA_SOURCE_SUBDIR",
    "JAVA_USE_DEPENDENCIES", "JAVA_ZIP_FLAGS", "JIKES_DEFAULT_FLAGS", "KEEP_PRIVATE_EXTERNS",
    "LD_DEPENDENCY_INFO_FILE", "LD_DYLIB_INSTALL_NAME", "LD_DYLIB_INSTALL_NAME_WHEN_BASE_",
    "LD_DYLIB_INSTALL_NAME_WHEN_BASE_NONEMPTY", "LD_EXPORT_SYMBOLS", "LD_GENERATE_MAP_FILE",
    "LD_MAP_FILE_PATH", "LD_NO_PIE", "LD_QUOTE_LINKER_ARGUMENTS_FOR_COMPILER_DRIVER", "LD_RUNPATH_SEARCH_PATHS",
    "LD_RUNPATH_SEARCH_PATHS_SHALLOW_BUNDLE_NO", "LD_RUNPATH_SEARCH_PATHS_SHALLOW_BUNDLE_YES",
    "LD_RUNPATH_SEARCH_PATHS_YES", "LD_SHARED_CACHE_ELIGIBLE", "LD_WARN_DUPLICATE_LIBRARIES", "LD_WARN_UNUSED_DYLIBS",
    "LEGACY_DEVELOPER_DIR", "LEX", "LIBRARY_DEXT_INSTALL_PATH", "LIBRARY_FLAG_NOSPACE", "LIBRARY_FLAG_PREFIX",
    "LIBRARY_KEXT_INSTALL_PATH", "LIBRARY_SEARCH_PATHS", "LINKER_DISPLAYS_MANGLED_NAMES",
    "LINK_FILE_LIST_normal_arm64", "LINK_FILE_LIST_normal_x86_64", "LINK_OBJC_RUNTIME",
    "LINK_WITH_STANDARD_LIBRARIES", "LLVM_OPTIMIZATION_LEVEL_VAL_0", "LLVM_OPTIMIZATION_LEVEL_VAL_1",
    "LLVM_OPTIMIZATION_LEVEL_VAL_2", "LLVM_OPTIMIZATION_LEVEL_VAL_3", "LLVM_OPTIMIZATION_LEVEL_VAL_fast",
    "LLVM_OPTIMIZATION_LEVEL_VAL_s", "LLVM_OPTIMIZATION_LEVEL_VAL_z", "LM_AUX_CONST_METADATA_LIST_PATH_normal_arm64",
    "LM_AUX_CONST_METADATA_LIST_PATH_normal_x86_64", "LOCALIZATION_EXPORT_SUPPORTED",
    "LOCALIZATION_PREFERS_STRING_CATALOGS", "LOCALIZED_RESOURCES_FOLDER_PATH", "LOCALIZED_STRING_CODE_COMMENTS",
    "LOCALIZED_STRING_MACRO_NAMES", "LOCALIZED_STRING_SWIFTUI_SUPPORT", "LOCAL_ADMIN_APPS_DIR", "LOCAL_APPS_DIR",
    "LOCAL_DEVELOPER_DIR", "LOCAL_LIBRARY_DIR", "LOCROOT", "LOCSYMROOT", "MACH_O_TYPE",
    "MAC_OS_X_PRODUCT_BUILD_VERSION", "MAC_OS_X_VERSION_ACTUAL", "MAC_OS_X_VERSION_MAJOR", "MAC_OS_X_VERSION_MINOR",
    "MAKE_MERGEABLE", "MERGEABLE_LIBRARY", "MERGED_BINARY_TYPE", "MERGE_LINKED_LIBRARIES", "METAL_LIBRARY_FILE_BASE",
    "METAL_LIBRARY_OUTPUT_DIR", "MODULES_FOLDER_PATH", "MTL_ENABLE_DEBUG_INFO", "NATIVE_ARCH", "NATIVE_ARCH_32_BIT",
    "NATIVE_ARCH_64_BIT", "NATIVE_ARCH_ACTUAL", "OBJECT_FILE_DIR", "OBJECT_FILE_DIR_normal", "OBJROOT",
    "ONLY_ACTIVE_ARCH", "ONLY_ARCH", "OS", "OSAC", "OTHER_CODE_SIGN_FLAGS", "OTHER_LDFLAGS", "OTHER_SWIFT_FLAGS",
    "PACKAGE_TYPE", "PATH",
    "PATH_PREFIXES_EXCLUDED_FROM_HEADER_DEPENDENCIES", "PBDEVELOPMENTPLIST_PATH", "PER_ARCH_MODULE_FILE_DIR",
    "PER_ARCH_OBJECT_FILE_DIR", "PER_VARIANT_OBJECT_FILE_DIR", "PKGINFO_FILE_PATH", "PKGINFO_PATH",
    "PLATFORM_DEVELOPER_APPLICATIONS_DIR", "PLATFORM_DEVELOPER_BIN_DIR", "PLATFORM_DEVELOPER_LIBRARY_DIR",
    "PLATFORM_DEVELOPER_SDK_DIR", "PLATFORM_DEVELOPER_TOOLS_DIR", "PLATFORM_DEVELOPER_USR_DIR", "PLATFORM_DIR",
    "PLATFORM_DISPLAY_NAME", "PLATFORM_FAMILY_NAME", "PLATFORM_NAME", "PLATFORM_PREFERRED_ARCH",
    "PLATFORM_PRODUCT_BUILD_VERSION", "PLATFORM_REQUIRES_SWIFT_AUTOLINK_EXTRACT",
    "PLATFORM_REQUIRES_SWIFT_MODULEWRAP", "PLATFORM_USES_DSYMS", "PLIST_FILE_OUTPUT_FORMAT", "PLUGINS_FOLDER_PATH",
    "PRECOMP_DESTINATION_DIR", "PRELINK_DEPENDENCY_INFO_FILE", "PRIVATE_HEADERS_FOLDER_PATH",
    "PROCESSED_INFOPLIST_PATH", "PRODUCT_BUNDLE_IDENTIFIER", "PRODUCT_BUNDLE_PACKAGE_TYPE", "PRODUCT_MODULE_NAME",
    "PRODUCT_NAME", "PRODUCT_SETTINGS_PATH", "PRODUCT_SPECIFIC_LDFLAGS", "PRODUCT_SPECIFIC_LDFLAGS_NO_XCTEST_NO",
    "PRODUCT_TYPE", "PRODUCT_TYPE_SWIFT_STDLIB_TOOL_FLAGS", "PRODUCT_TYPE_SWIFT_STDLIB_TOOL_FLAGS_NO_XCTEST_NO",
    "PROJECT", "PROJECT_DERIVED_FILE_DIR", "PROJECT_DIR",
    "PROJECT_FILE_PATH", "PROJECT_GUID", "PROJECT_NAME", "PROJECT_TEMP_DIR", "PROJECT_TEMP_ROOT",
    "PROVISIONING_PROFILE_REQUIRED", "PROVISIONING_PROFILE_REQUIRED_YES_YES", "PROVISIONING_PROFILE_SUPPORTED",
    "PUBLIC_HEADERS_FOLDER_PATH", "RECOMMENDED_MACOSX_DEPLOYMENT_TARGET", "REMOVE_CVS_FROM_RESOURCES",
    "REMOVE_GIT_FROM_RESOURCES", "REMOVE_HEADERS_FROM_EMBEDDED_BUNDLES", "REMOVE_HG_FROM_RESOURCES",
    "REMOVE_STATIC_EXECUTABLES_FROM_EMBEDDED_BUNDLES", "REMOVE_SVN_FROM_RESOURCES",
    "RESCHEDULE_INDEPENDENT_HEADERS_PHASES", "REZ_COLLECTOR_DIR", "REZ_EXECUTABLE", "REZ_OBJECTS_DIR",
    "REZ_SEARCH_PATHS", "RPATH_ORIGIN", "RUNTIME_EXCEPTION_ALLOW_DYLD_ENVIRONMENT_VARIABLES",
    "RUNTIME_EXCEPTION_ALLOW_JIT", "RUNTIME_EXCEPTION_ALLOW_UNSIGNED_EXECUTABLE_MEMORY",
    "RUNTIME_EXCEPTION_DEBUGGING_TOOL", "RUNTIME_EXCEPTION_DISABLE_EXECUTABLE_PAGE_PROTECTION",
    "RUNTIME_EXCEPTION_DISABLE_LIBRARY_VALIDATION", "RUN_CLANG_STATIC_ANALYZER", "SCANNING_PCM_KEEP_CACHE_DIRECTORY",
    "SCAN_ALL_SOURCE_FILES_FOR_INCLUDES", "SCRIPTS_FOLDER_PATH", "SDK_DIR", "SDK_DIR_macosx", "SDK_DIR_macosx27_2",
    "SDK_NAME", "SDK_NAMES", "SDK_PRODUCT_BUILD_VERSION", "SDK_STAT_CACHE_DIR", "SDK_STAT_CACHE_ENABLE",
    "SDK_STAT_CACHE_PATH", "SDK_VERSION", "SDK_VERSION_ACTUAL", "SDK_VERSION_MAJOR", "SDK_VERSION_MINOR", "SED",
    "SEPARATE_STRIP", "SEPARATE_SYMBOL_EDIT", "SET_DIR_MODE_OWNER_GROUP", "SET_FILE_MODE_OWNER_GROUP",
    "SHALLOW_BUNDLE", "SHALLOW_BUNDLE_PLATFORM", "SHALLOW_BUNDLE_TRIPLE", "SHALLOW_BUNDLE_ios_macabi",
    "SHALLOW_BUNDLE_macos", "SHARED_DERIVED_FILE_DIR", "SHARED_FRAMEWORKS_FOLDER_PATH", "SHARED_PRECOMPS_DIR",
    "SHARED_SUPPORT_FOLDER_PATH", "SKIP_COPYING_TEST_FRAMEWORKS", "SKIP_INSTALL",
    "SKIP_MERGEABLE_LIBRARY_BUNDLE_HOOK", "SOURCE_ROOT", "SRCROOT", "STRINGSDATA_DIR", "STRINGSDATA_ROOT",
    "STRINGS_FILE_INFOPLIST_RENAME", "STRINGS_FILE_OUTPUT_ENCODING", "STRING_CATALOG_GENERATE_SYMBOLS",
    "STRIP_BITCODE_FROM_COPIED_FILES", "STRIP_INSTALLED_PRODUCT", "STRIP_PNG_TEXT", "STRIP_STYLE",
    "STRIP_SWIFT_SYMBOLS", "SUPPORTED_PLATFORMS", "SUPPORTS_MACCATALYST", "SUPPORTS_ON_DEMAND_RESOURCES",
    "SUPPORTS_TEXT_BASED_API", "SWIFTC_CLANG_COVERAGE_MAPPING_LINKER_ARGS", "SWIFTC_PASS_SDKROOT",
    "SWIFTC_PASS_SYSROOT", "SWIFT_COLOR_DIAGNOSTICS", "SWIFT_COMPILE_FOR_STATIC_LINKING",
    "SWIFT_EMIT_CONST_VALUE_PROTOCOLS", "SWIFT_EMIT_LOC_STRINGS", "SWIFT_ENABLE_EXPLICIT_MODULES",
    "SWIFT_INSTALL_MODULE_FOR_DEPLOYMENT", "SWIFT_PLATFORM_TARGET_PREFIX", "SWIFT_RESPONSE_FILE_PATH_normal_arm64",
    "SWIFT_RESPONSE_FILE_PATH_normal_x86_64", "SWIFT_SYSTEM_INCLUDE_PATHS", "SYMROOT", "SYSROOT",
    "SYSTEM_ADMIN_APPS_DIR", "SYSTEM_APPS_DIR",
    "SYSTEM_CORE_SERVICES_DIR", "SYSTEM_DEMOS_DIR", "SYSTEM_DEVELOPER_APPS_DIR", "SYSTEM_DEVELOPER_BIN_DIR",
    "SYSTEM_DEVELOPER_DEMOS_DIR", "SYSTEM_DEVELOPER_DIR", "SYSTEM_DEVELOPER_DOC_DIR",
    "SYSTEM_DEVELOPER_GRAPHICS_TOOLS_DIR", "SYSTEM_DEVELOPER_JAVA_TOOLS_DIR",
    "SYSTEM_DEVELOPER_PERFORMANCE_TOOLS_DIR", "SYSTEM_DEVELOPER_RELEASENOTES_DIR", "SYSTEM_DEVELOPER_TOOLS",
    "SYSTEM_DEVELOPER_TOOLS_DOC_DIR", "SYSTEM_DEVELOPER_TOOLS_RELEASENOTES_DIR", "SYSTEM_DEVELOPER_USR_DIR",
    "SYSTEM_DEVELOPER_UTILITIES_DIR", "SYSTEM_DEXT_INSTALL_PATH", "SYSTEM_DOCUMENTATION_DIR",
    "SYSTEM_EXTENSIONS_FOLDER_PATH", "SYSTEM_EXTENSIONS_FOLDER_PATH_SHALLOW_BUNDLE_NO",
    "SYSTEM_EXTENSIONS_FOLDER_PATH_SHALLOW_BUNDLE_YES", "SYSTEM_KEXT_INSTALL_PATH", "SYSTEM_LIBRARY_DIR",
    "TAPI_DEMANGLE", "TAPI_ENABLE_PROJECT_HEADERS", "TAPI_LANGUAGE", "TAPI_LANGUAGE_STANDARD", "TAPI_USE_SRCROOT",
    "TAPI_VERIFY_MODE", "TARGETNAME", "TARGET_BUILD_DIR", "TARGET_NAME", "TEMP_DIR",
    "TEMP_FILES_DIR", "TEMP_FILE_DIR", "TEMP_ROOT", "TEMP_SANDBOX_DIR", "TEST_LIBRARY_SEARCH_PATHS", "TOOLCHAIN_DIR",
    "TREAT_MISSING_BASELINES_AS_TEST_FAILURES", "TREAT_MISSING_SCRIPT_PHASE_OUTPUTS_AS_ERRORS",
    "TVOS_DEPLOYMENT_TARGET", "UID", "UNINSTALLED_PRODUCTS_DIR", "UNLOCALIZED_RESOURCES_FOLDER_PATH",
    "UNLOCALIZED_RESOURCES_FOLDER_PATH_SHALLOW_BUNDLE_NO", "UNLOCALIZED_RESOURCES_FOLDER_PATH_SHALLOW_BUNDLE_YES",
    "UNSTRIPPED_PRODUCT", "USER", "USER_APPS_DIR", "USER_LIBRARY_DIR", "VALIDATE_DEVELOPMENT_ASSET_PATHS",
    "VALIDATE_PRODUCT", "VALID_ARCHS", "VERBOSE_PBXCP", "VERSIONING_SYSTEM", "VERSIONPLIST_PATH",
    "VERSIONS_FOLDER_PATH", "VERSIONS_FOLDER_PATH_SHALLOW_BUNDLE_NO", "VERSIONS_FOLDER_PATH_SHALLOW_BUNDLE_YES",
    "VERSION_INFO_BUILDER", "VERSION_INFO_FILE", "VERSION_INFO_STRING", "WATCHOS_DEPLOYMENT_TARGET", "WORKSPACE_DIR",
    "WRAPPER_EXTENSION", "WRAPPER_NAME", "WRAPPER_SUFFIX", "WRAP_ASSET_PACKS_IN_SEPARATE_DIRECTORIES",
    "XCODE_APP_SUPPORT_DIR", "XCODE_PRODUCT_BUILD_VERSION", "XCODE_VERSION_ACTUAL", "XCODE_VERSION_MAJOR",
    "XCODE_VERSION_MINOR", "XPCSERVICES_FOLDER_PATH", "XROS_DEPLOYMENT_TARGET", "YACC", "_BOOL_", "_BOOL_NO",
    "_BOOL_YES", "_DEVELOPMENT_TEAM_IS_EMPTY", "_DISCOVER_COMMAND_LINE_LINKER_INPUTS",
    "_DISCOVER_COMMAND_LINE_LINKER_INPUTS_INCLUDE_WL", "_IS_EMPTY_", "_LD_MULTIARCH",
    "_MACOSX_DEPLOYMENT_TARGET_IS_EMPTY", "_SWIFT_EXPLICIT_MODULES_ALLOW_CXX_INTEROP", "_WRAPPER_CONTENTS_DIR",
    "_WRAPPER_CONTENTS_DIR_SHALLOW_BUNDLE_NO", "_WRAPPER_PARENT_PATH", "_WRAPPER_PARENT_PATH_SHALLOW_BUNDLE_NO",
    "_WRAPPER_RESOURCES_DIR", "_WRAPPER_RESOURCES_DIR_SHALLOW_BUNDLE_NO", "__ARCHS__",
    "__CLANG_ANALYZER_DIVIDE_BY_ZERO_NO_SILENCE_STRING", "__CLANG_ANALYZER_DIVIDE_BY_ZERO_YES_SILENCE_STRING",
    "__CLANG_ANALYZER_NULL_DEREFERENCE_NO_SILENCE_STRING", "__CLANG_ANALYZER_NULL_DEREFERENCE_YES_SILENCE_STRING",
    "__CLANG_ANALYZER_SILENCE_CHECKERS", "__CLANG_ANALYZER_SILENCE_CHECKERS_LIST", "__DIAGNOSE_DEPRECATED_ARCHS",
    "__DIAGNOSE_INVALID_DEPLOYMENT_TARGET_AS_ERROR", "__IS_NOT_MACOS", "__IS_NOT_MACOS_macosx", "__IS_NOT_SIMULATOR",
    "__IS_NOT_SIMULATOR_simulator", "arch", "diagnostic_message_length", "print_note_include_stack", "variant",
};

#define COUNT(a) (sizeof(a) / sizeof *(a))

static int by_str(const void *k, const void *e) { return strcmp((const char *)k, *(const char *const *)e); }

static int in(const char *const *list, size_t n, const char *name) {
    return bsearch(name, list, n, sizeof *list, by_str) != NULL;
}

int xf_classify(const char *name) {
    size_t i;
    for (i = 0; i < COUNT(kRows); i++)
        if (strcmp(kRows[i].name, name) == 0) return XF_TRANSLATED;
    for (i = 0; i < COUNT(kReadElsewhere); i++)
        if (strcmp(kReadElsewhere[i], name) == 0) return XF_TRANSLATED;
    if (in(kChecked, COUNT(kChecked), name) || xh_setting(name)) return XF_TRANSLATED;
    if (in(kNoEffect, COUNT(kNoEffect), name)) return XF_NO_EFFECT;
    return XF_UNKNOWN;
}

/* ---- translating ---- */

typedef struct {
    const XSettings *s;
    const char *lang;
    XArg *a;
    size_t n, cap;
    char *why;
    size_t whysz;
    int failed;
    /* The census: each refusal added at WHERE, in LANG, rooted at ROOT (the row's setting, unless it names another),
     * the rows going on past it, unless FATAL. */
    XRefusals *census;
    const char *where, *root;
    size_t met;
    int fatal;
} F;

/* A setting as flags sees it: its value (NULL: none), where it is set, and whether the resolver refused it. */
typedef struct {
    const char *v, *origin, *reason;
    int refused;
} Val;

/* A census line's room: drydock-xcode's, so that it is cut where the refusal without the census is. */
#define XF_WHY 2048

static void census_add(F *f, const char *root, const char *reason) {
    f->met++;
    if (strcmp(reason, "out of memory") == 0) f->fatal = 1, root = "(memory)";
    if (xr_add(f->census, f->where, f->lang, root, reason)) f->fatal = 1;
}

static int vfail(F *f, const char *root, const char *fmt, va_list ap) {
    char reason[XF_WHY];
    if (f->failed) return -1;
    f->failed = 1;
    if (!f->census) {
        vsnprintf(f->why, f->whysz, fmt, ap);
        return -1;
    }
    vsnprintf(reason, sizeof reason, fmt, ap);
    census_add(f, root, reason);
    return -1;
}

static int fail(F *f, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vfail(f, f->root, fmt, ap);
    va_end(ap);
    return -1;
}

/* A refusal about NAME, not the row's setting. */
static int fail_at(F *f, const char *name, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vfail(f, name, fmt, ap);
    va_end(ap);
    return -1;
}

/* xh_path's refusal, in f->why: the header maps flags passes cannot be written. */
static int no_maps(F *f) {
    const char *root = xh_refused_setting(f->s);
    char *reason;
    f->failed = 1;
    if (!f->census) return -1;
    if (!(reason = malloc(strlen(f->why) + 64))) {
        census_add(f, "(memory)", "out of memory");
        return -1;
    }
    sprintf(reason, "flags needs the header maps hmap cannot write: %s", f->why);
    census_add(f, root ? root : f->root, reason);
    free(reason);
    return -1;
}

static void val(const XSettings *s, const char *name, Val *o) {
    size_t lo = 0, hi = xs_count(s);
    o->v = xs_get(s, name);
    o->origin = "unset";
    o->reason = NULL;
    o->refused = !o->v && xs_refused(s, name, &o->reason);
    while (o->v && lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        int c = strcmp(xs_name(s, mid), name);
        if (c == 0) { o->origin = xs_origin(s, mid); break; }
        if (c < 0) lo = mid + 1;
        else hi = mid;
    }
}

static int from_xcode(const Val *o) {
    return strncmp(o->origin, "default:", 8) == 0 || strcmp(o->origin, "builtin") == 0;
}

/* Takes ARG (malloc'd; NULL means out of memory). */
static int push(F *f, char *arg, const char *setting) {
    if (!arg) return fail(f, "out of memory");
    if (strpbrk(arg, "\n\r")) {
        fail(f, "%s gives an argument with a line break, which one argument per line cannot carry", setting);
        free(arg);
        return -1;
    }
    if (f->n == f->cap) {
        size_t nc = f->cap ? f->cap * 2 : 64;
        XArg *m = realloc(f->a, nc * sizeof *m);
        if (!m) { free(arg); return fail(f, "out of memory"); }
        f->a = m;
        f->cap = nc;
    }
    f->a[f->n].arg = arg;
    f->a[f->n].setting = setting;
    f->n++;
    return 0;
}

static char *cat(const char *a, const char *b) {
    size_t na = strlen(a), nb = strlen(b);
    char *s = malloc(na + nb + 1);
    if (s) { memcpy(s, a, na); memcpy(s + na, b, nb + 1); }
    return s;
}

static int push2(F *f, const char *a, const char *b, const char *setting) { return push(f, cat(a, b), setting); }

static int refused(F *f, const char *name, const Val *o) {
    return fail_at(f, name, "%s, which flags translates, has no value drydock can give it: %s", name, o->reason);
}

static int unpinned(F *f, const char *name, const Val *o) {
    if (o->refused) return refused(f, name, o);
    if (!o->v)
        return fail(f, "%s is unset, and no golden pins its clang arguments in %s for a %s", name, f->lang,
                    xs_product_type(f->s));
    return fail(f, "%s = %s (%s): no golden pins its clang arguments in %s", name, o->v, o->origin, f->lang);
}

int xf_split(const char *v, const unsigned char *kept, int mode, char ***words, size_t *n, const char **bad_out) {
    size_t len = strlen(v), cap = len / 2 + 1, k = 0, cn = 0, part = 0, i;
    char **w = malloc(cap * sizeof *w), *cur = malloc(len + 1);
    char q = 0;       /* the quote open, or 0 */
    int any = 0;      /* the word has begun */
    int quoted = 0;   /* the word holds a quoted part: 1 opening it, 2 within it */
    int esc = 0;      /* the word holds a \" */
    const char *bad = NULL;
    *words = NULL;
    *n = 0;
    if (!w || !cur) { free(w); free(cur); *bad_out = "out of memory"; return 1; }
    for (i = 0;; i++) {
        char c = v[i];
        int kc = kept && c && kept[i];
        if (c == 0 || (c == ' ' && !q && !kc)) {
            if (q) { bad = q == '"' ? "an unterminated double quote" : "an unterminated single quote"; break; }
            if (any) {
                if (!(w[k] = malloc(cn + 1))) { bad = "out of memory"; break; }
                memcpy(w[k], cur, cn);
                w[k++][cn] = 0;
            }
            cn = 0;
            any = quoted = esc = 0;
            if (c == 0) break;
            continue;
        }
        any = 1;
        if (c == '\t' || c == '\n' || c == '\r') { bad = "a tab or line break"; break; }
        if (c == '$') { bad = "a $ left after expanding"; break; }
        if (kc) {
            if (c == '"' || c == '\'' || c == '\\') { bad = "a quote or backslash a reference put in it"; break; }
            cur[cn++] = c;
        } else if (q) {
            if (c == q) {
                int end = v[i + 1] == 0 || (v[i + 1] == ' ' && !(kept && kept[i + 1]));
                if (cn == part) { bad = quoted == 1 ? "an empty quoted word" : "an empty quoted part"; break; }
                if (quoted == 1 && !end) {
                    bad = q == '"' ? "a double quote closing within a word" : "a single quote closing within a word";
                    break;
                }
                q = 0;
            } else if (c == '\\') { bad = "a backslash within quotes"; break; }
            else if (c == '"' || c == '\'') {
                bad = q == '"' ? "a single quote within double quotes" : "a double quote within single quotes";
                break;
            } else cur[cn++] = c;
        } else if (c == '"' || c == '\'') {
            if (quoted) { bad = "a second quoted part within a word"; break; }
            if (!cn && c == '\'' && !(mode & XF_SINGLE_WORDS)) { bad = "a single quote opening a word"; break; }
            if (cn && !(mode & XF_WITHIN_WORDS) && !(c == '"' && (mode & XF_WITHIN_DOUBLE))) {
                bad = c == '"' ? "a double quote opening within a word" : "a single quote opening within a word";
                break;
            }
            if (esc) { bad = "a quote opening in a word holding a backslash"; break; }
            quoted = cn ? 2 : 1;
            part = cn;
            q = c;
        } else if (c == '\\') {
            if (v[i + 1] != '"' || (kept && kept[i + 1])) {
                bad = "a backslash before other than a double quote";
                break;
            }
            if (quoted) { bad = "a backslash in a word holding a quoted part"; break; }
            esc = 1;
            cur[cn++] = v[++i];
        } else cur[cn++] = c;
    }
    free(cur);
    if (bad) {
        xf_free_words(w, k);
        *bad_out = bad;
        return 1;
    }
    *words = w;
    *n = k;
    return 0;
}

void xf_free_words(char **w, size_t n) {
    while (n) free(w[--n]);
    free(w);
}

/* The settings whose values settings-spaced's goldens show split with a kept reference's space in a word (xs_kept):
 * GCC_PREPROCESSOR_DEFINITIONS' DIR=$(PROJECT_DIR), HEADER_SEARCH_PATHS' $(SRCROOT)/inc and Xcode's
 * $(BUILT_PRODUCTS_DIR)/include, and FRAMEWORK_SEARCH_PATHS' $(BUILT_PRODUCTS_DIR), each one argument; and
 * settings-spaced-flags' OTHER_CFLAGS -DOC=$(SRCROOT)/o and USER_HEADER_SEARCH_PATHS $(SRCROOT)/uinc, each one
 * argument. Its WARNING_CFLAGS -DWC=$(SRCROOT)/w goes elsewhere (warning_cflags), and no golden keeps a -W word's
 * space, so WARNING_CFLAGS is not here. */
static const char *const kKeepsSpaces[] = {"FRAMEWORK_SEARCH_PATHS", "GCC_PREPROCESSOR_DEFINITIONS",
                                           "HEADER_SEARCH_PATHS",    "OTHER_CFLAGS",
                                           "USER_HEADER_SEARCH_PATHS"};

/* The settings whose quoted parts may open within a word, and which: settings-quotes' GCC_PREPROCESSOR_DEFINITIONS
 * and settings-quotes-cflags' OTHER_CFLAGS (-DQ=x"y -Dz"w and -DR=x'y -Dv'u make -DQ=xy -Dzw and -DR=xy -Dvu) either
 * quote; settings-quotes-paths' search paths (f"a b"c, q"a b"c and u"a b"c) a double quote. */
static const struct {
    const char *name;
    int mode;
} kWithinWords[] = {{"FRAMEWORK_SEARCH_PATHS", XF_WITHIN_DOUBLE},
                    {"GCC_PREPROCESSOR_DEFINITIONS", XF_WITHIN_WORDS},
                    {"HEADER_SEARCH_PATHS", XF_WITHIN_DOUBLE},
                    {"OTHER_CFLAGS", XF_WITHIN_WORDS},
                    {"USER_HEADER_SEARCH_PATHS", XF_WITHIN_DOUBLE}};

/* The settings settings-quotes-paths' Multi shows split at the spaces a reference, a whole word, put in them, as at
 * their own: GCC_PREPROCESSOR_DEFINITIONS = "$(MULTI) M3" with MULTI = "M1 M2=two" makes -DM1 -DM2=two -DM3, and
 * OTHER_CFLAGS likewise. */
static const char *const kSplitsSpliced[] = {"GCC_PREPROCESSOR_DEFINITIONS", "OTHER_CFLAGS"};

/* The words of O's value, split by xf_split; the bytes a kept reference put in it, each a byte of its word; quotes
 * opening within a word as kWithinWords has them; the spaces another reference put in it split as kSplitsSpliced
 * has them, when each such reference is a whole word (xs_split_in) and the value holds no tab, quote or backslash
 * and no kept reference's space. Refused too: a space,
 * tab, quote or backslash another reference put in it otherwise, and a kept reference's space in a setting
 * kKeepsSpaces lacks. 0 with *words (free with xf_free_words) and *n. */
static int split(F *f, const char *name, const Val *o, char ***words, size_t *n) {
    const char *from = xs_spliced(f->s, name), *kfrom, *bad;
    const unsigned char *kept = xs_kept(f->s, name, &kfrom);
    size_t i;
    int mode = 0;
    *words = NULL;
    *n = 0;
    for (i = 0; from && !kfrom && i < COUNT(kSplitsSpliced) && strcmp(name, kSplitsSpliced[i]) != 0; i++) {}
    if (from && !kfrom && i < COUNT(kSplitsSpliced) && !xs_split_in(f->s, name) &&
        !strpbrk(o->v ? o->v : "", "\t\"'\\"))
        from = NULL;
    if (from) {
        const char *fv = xs_get(f->s, from);
        return fail(f, "%s = %s (%s): %s, which it refers to, puts a space, tab, quote or backslash in it (%s), and no "
                    "golden pins how Xcode splits a value after expanding it", name, o->v, o->origin, from,
                    fv ? fv : "");
    }
    for (i = 0; kfrom && i < COUNT(kKeepsSpaces) && strcmp(name, kKeepsSpaces[i]) != 0; i++) {}
    if (kfrom && i == COUNT(kKeepsSpaces)) {
        const char *fv = xs_get(f->s, kfrom);
        return fail(f, "%s = %s (%s): %s, which it refers to, puts a space in it (%s), and no golden pins how Xcode "
                    "splits %s then", name, o->v, o->origin, kfrom, fv ? fv : "", name);
    }
    for (i = 0; i < COUNT(kWithinWords); i++)
        if (strcmp(name, kWithinWords[i].name) == 0) mode = kWithinWords[i].mode;
    if (!xf_split(o->v ? o->v : "", kept, mode, words, n, &bad)) return 0;
    if (strcmp(bad, "out of memory") == 0) return fail(f, "out of memory");
    return fail(f, "%s = %s (%s): no golden pins how Xcode splits a value with %s", name, o->v, o->origin, bad);
}

/* Each word of NAME's value, after PREFIX (a search path's FLAG, then the word as an argument of its own, when FLAG). */
static int words_as(F *f, const char *name, const char *prefix, const char *flag, int paths) {
    Val o;
    char **w;
    size_t n, i;
    val(f->s, name, &o);
    if (o.refused) return refused(f, name, &o);
    if (split(f, name, &o, &w, &n)) return -1;
    for (i = 0; i < n; i++) {
        if (paths && strstr(w[i], "**")) {
            fail(f, "%s = %s (%s): no golden pins a recursive search path, %s", name, o.v, o.origin, w[i]);
            break;
        }
        if (flag ? push2(f, "", flag, name) || push2(f, "", w[i], name) : push2(f, prefix, w[i], name)) break;
    }
    xf_free_words(w, n);
    return f->failed ? -1 : 0;
}

static int words(F *f, const char *name, const char *prefix, int paths) { return words_as(f, name, prefix, NULL, paths); }

/* Move the arguments from WAS to the end so that they start at AT (AT <= WAS). */
static int move_to(F *f, size_t at, size_t was) {
    XArg *moved;
    if (at == was || f->n == was) return 0;
    if (!(moved = malloc((f->n - was) * sizeof *moved))) return fail(f, "out of memory");
    memcpy(moved, f->a + was, (f->n - was) * sizeof *moved);
    memmove(f->a + at + (f->n - was), f->a + at, (was - at) * sizeof *moved);
    memcpy(f->a + at, moved, (f->n - was) * sizeof *moved);
    free(moved);
    return 0;
}

/* GCC_PREPROCESSOR_DEFINITIONS: -D and each word, after GCC_NO_COMMON_BLOCKS' -fno-common and before
 * ENABLE_NS_ASSERTIONS' -DNS_BLOCK_ASSERTIONS=1, as settings-compile-defines' OnDefs has them. */
static int defines(F *f, const Row *r) {
    size_t at = f->n, was;
    if (at && strcmp(f->a[at - 1].setting, "ENABLE_NS_ASSERTIONS") == 0) at--;
    was = f->n;
    if (words(f, r->name, "-D", 0)) return -1;
    return move_to(f, at, was);
}

/* USER_HEADER_SEARCH_PATHS, as ALWAYS_SEARCH_USER_PATHS has it searched: by #include <...> too (YES), or by #include
 * "..." alone (NO). */
static int upaths(F *f) {
    Val a;
    val(f->s, "ALWAYS_SEARCH_USER_PATHS", &a);
    if (a.refused) return refused(f, "ALWAYS_SEARCH_USER_PATHS", &a);
    if (a.v && strcmp(a.v, "YES") == 0) return words(f, "USER_HEADER_SEARCH_PATHS", "-I", 1);
    if (a.v && strcmp(a.v, "NO") == 0) return words_as(f, "USER_HEADER_SEARCH_PATHS", "", "-iquote", 1);
    return fail_at(f, "ALWAYS_SEARCH_USER_PATHS", "ALWAYS_SEARCH_USER_PATHS = %s (%s): no golden pins where "
                   "USER_HEADER_SEARCH_PATHS go then (YES or NO)", a.v ? a.v : "", a.origin);
}

static int has_word(const char *list, const char *w);
static int lang_bit(const char *l);

/* Does C match O, the product type aside when ANY_TYPE? A cell's type may name several, space-separated. */
static int cell_matches(F *f, const Cell *c, const Val *o, int any_type) {
    if (c->when == W_UNSET && (o->v || o->refused)) return 0;
    if ((c->when == W_IS || c->when == W_DEFAULT_IS) && (!o->v || strcmp(o->v, c->value) != 0)) return 0;
    if (c->when == W_DEFAULT_IS && strncmp(o->origin, "default:", 8) != 0) return 0;
    if (c->when == W_STATIC_REFUSED && (!o->refused || strcmp(xs_product_type(f->s), STATIC_LIBRARY) != 0)) return 0;
    if (!any_type && c->type && !has_word(c->type, xs_product_type(f->s))) return 0;
    if (c->cond) {
        Val cv;
        val(f->s, c->cond, &cv);
        if (c->cond_value ? !cv.v || strcmp(cv.v, c->cond_value) != 0 : cv.v || cv.refused) return 0;
    }
    return 1;
}

static int cells(F *f, const Row *r) {
    Val o;
    size_t i, j, n;
    char types[8][48];
    val(f->s, r->name, &o);
    /* A standard left unset, or compiler-default, where Xcode passes no -std=: the one Apple clang 27.2 then takes, as
     * settings-std-default's golden.macros.Default.LANGUAGE.txt give it, and settings-std-explicit's CompilerDefault
     * ones alike (__STDC_VERSION__ or __cplusplus, no __STRICT_ANSI__). The C row reaches only C and Objective-C, the
     * C++ row only C++ and Objective-C++. */
    if (r->kind == K_STD && ((!o.v && !o.refused) || strcmp(o.v ? o.v : "", "compiler-default") == 0))
        return push2(f, "", strcmp(f->lang, "c") == 0 ? "-std=gnu17"
                            : strcmp(f->lang, "objective-c") == 0 ? "-std=gnu11" : "-std=gnu++14", r->name);
    for (i = 0; i < COUNT(r->c) && r->c[i].when; i++)
        if (cell_matches(f, &r->c[i], &o, 0)) {
            for (j = 0; j < COUNT(r->c[i].a) && r->c[i].a[j]; j++)
                if (push2(f, "", r->c[i].a[j], r->name)) return -1;
            return 0;
        }
    /* The product types the cells matching but for their type pin, each named (no two such cells share a type). */
    for (i = 0, n = 0; o.v && i < COUNT(r->c) && r->c[i].when; i++)
        if (cell_matches(f, &r->c[i], &o, 1) && r->c[i].type) {
            const char *t = r->c[i].type;
            while (*t) {
                size_t k = strcspn(t, " ");
                if (n < COUNT(types) && k < sizeof types[0]) {
                    memcpy(types[n], t, k);
                    types[n++][k] = 0;
                }
                t += k + (t[k] == ' ');
            }
        }
    if (n) {
        char only[COUNT(types) * (sizeof types[0] + 4)];
        size_t at = 0;
        for (j = 0; j < n; j++)
            at += (size_t)snprintf(only + at, sizeof only - at, "%sa %s", j ? ", " : "", types[j]);
        return fail(f, "%s = %s (%s): no golden pins its clang arguments in %s for a %s, only for %s", r->name, o.v,
                    o.origin, f->lang, xs_product_type(f->s), only);
    }
    return unpinned(f, r->name, &o);
}

/* -target ARCH-apple-macosVERSION, as every golden's x86_64-apple-macos27.2 and settings-deployment-12's
 * x86_64-apple-macos12.0; for another deployment target whose settings a golden shows, inferred alike (see the man
 * page). */
static int target(F *f) {
    Val dt, vendor, os;
    char *t;
    val(f->s, "MACOSX_DEPLOYMENT_TARGET", &dt);
    val(f->s, "LLVM_TARGET_TRIPLE_VENDOR", &vendor);
    val(f->s, "LLVM_TARGET_TRIPLE_OS_VERSION", &os);
    if (dt.refused) return refused(f, "MACOSX_DEPLOYMENT_TARGET", &dt);
    if (vendor.refused) return refused(f, "LLVM_TARGET_TRIPLE_VENDOR", &vendor);
    if (os.refused) return refused(f, "LLVM_TARGET_TRIPLE_OS_VERSION", &os);
    if (!dt.v || !*dt.v) return fail(f, "MACOSX_DEPLOYMENT_TARGET is empty; no golden pins -target then");
    if (!vendor.v || strcmp(vendor.v, "apple") != 0)
        return fail(f, "LLVM_TARGET_TRIPLE_VENDOR = %s (%s): no golden pins -target but for apple",
                    vendor.v ? vendor.v : "", vendor.origin);
    if (!os.v || strncmp(os.v, "macos", 5) != 0 || strcmp(os.v + 5, dt.v) != 0)
        return fail(f, "LLVM_TARGET_TRIPLE_OS_VERSION = %s (%s) is not macos and MACOSX_DEPLOYMENT_TARGET %s (%s); no "
                    "golden pins -target then", os.v ? os.v : "", os.origin, dt.v, dt.origin);
    if (!xs_deployment_pinned(dt.v))
        return fail(f, "MACOSX_DEPLOYMENT_TARGET = %s (%s): no golden pins Xcode 27.2's settings for it, so flags "
                    "cannot say its -target", dt.v, dt.origin);
    if (push2(f, "", "-target", "MACOSX_DEPLOYMENT_TARGET")) return -1;
    if (!(t = malloc(strlen("x86_64-apple-") + strlen(os.v) + 1))) return fail(f, "out of memory");
    sprintf(t, "x86_64-apple-%s", os.v);
    return push(f, t, "MACOSX_DEPLOYMENT_TARGET");
}

static int sysroot(F *f) {
    Val o;
    val(f->s, "SDKROOT", &o);
    if (o.refused) return refused(f, "SDKROOT", &o);
    if (!o.v || !*o.v) return fail(f, "SDKROOT is empty; no golden pins a compile without -isysroot");
    if (push2(f, "", "-isysroot", "SDKROOT")) return -1;
    return push2(f, "", o.v, "SDKROOT");
}

/* OTHER_CPLUSPLUSFLAGS, Xcode's $(OTHER_CFLAGS) (every settings golden prints it so): only empty is pinned, by the
 * C++ and Objective-C++ goldens, none of which sets OTHER_CFLAGS. */
static int cxxwords(F *f) {
    Val o, c;
    char **w;
    size_t n;
    val(f->s, "OTHER_CPLUSPLUSFLAGS", &o);
    if (o.v && !from_xcode(&o)) {
        if (split(f, "OTHER_CPLUSPLUSFLAGS", &o, &w, &n)) return -1;
        xf_free_words(w, n);
        return n ? fail(f, "OTHER_CPLUSPLUSFLAGS = %s (%s): no golden pins its place in a %s compile", o.v, o.origin,
                        f->lang)
                 : 0;
    }
    val(f->s, "OTHER_CFLAGS", &c);
    if (c.refused) return refused(f, "OTHER_CFLAGS", &c);
    if (split(f, "OTHER_CFLAGS", &c, &w, &n)) return -1;
    xf_free_words(w, n);
    if (n)
        return fail(f, "OTHER_CPLUSPLUSFLAGS, which Xcode makes of OTHER_CFLAGS = %s (%s): no golden shows it in a %s "
                    "compile", c.v, c.origin, f->lang);
    return 0;
}

/* -include and the prefix header, relative to the project's directory (settings-objc's prefix.h); precompiled or
 * not, the header itself, as drydock does not precompile. */
static int prefix(F *f) {
    Val o;
    const char *dir;
    char *path;
    val(f->s, "GCC_PREFIX_HEADER", &o);
    if (o.refused) return refused(f, "GCC_PREFIX_HEADER", &o);
    if (!o.v || !*o.v) return 0;
    if (strpbrk(o.v, "\"'\\"))
        return fail(f, "GCC_PREFIX_HEADER = %s (%s): no golden pins a prefix header with a quote or backslash", o.v,
                    o.origin);
    if (push2(f, "", "-include", "GCC_PREFIX_HEADER")) return -1;
    if (o.v[0] == '/') return push2(f, "", o.v, "GCC_PREFIX_HEADER");
    if (!(dir = xs_get(f->s, "PROJECT_DIR"))) return fail(f, "PROJECT_DIR has no value");
    if (!(path = malloc(strlen(dir) + strlen(o.v) + 2))) return fail(f, "out of memory");
    sprintf(path, "%s/%s", dir, o.v);
    return push(f, path, "GCC_PREFIX_HEADER");
}

/* The header maps' arguments, as hmap names the files, each "builtin"; none with USE_HEADERMAP = NO. */
static int hmaps(F *f) {
    static const struct { int map; const char *flag; } kArgs[] = {
        {XH_GENERATED_FILES, "-iquote"}, {XH_OWN_TARGET_HEADERS, "-I"}, {XH_ALL_TARGET_HEADERS, "-I"},
        {XH_PROJECT_HEADERS, "-iquote"}};
    size_t i;
    char *path;
    for (i = 0; i < COUNT(kArgs); i++) {
        if (xh_path(f->s, kArgs[i].map, &path, f->why, f->whysz)) return no_maps(f);
        if (!xh_used(f->s)) {
            free(path);
            continue;
        }
        if (kArgs[i].flag[1] == 'i') {
            if (push2(f, "", kArgs[i].flag, "builtin")) { free(path); return -1; }
            if (push(f, path, "builtin")) return -1;
        } else if (push2(f, kArgs[i].flag, path, "builtin")) { free(path); return -1; }
        else free(path);
    }
    return 0;
}

/* Xcode's implicit search paths in DERIVED_FILE_DIR (xh_path checks it is Xcode's), each "builtin". */
static int derived(F *f) {
    const char *dir = xs_get(f->s, "DERIVED_FILE_DIR"), *variant = xs_get(f->s, "CURRENT_VARIANT"),
               *arch = xs_get(f->s, "CURRENT_ARCH");
    char *path, *a;
    if (xh_path(f->s, XH_GENERATED_FILES, &path, f->why, f->whysz)) return no_maps(f);
    free(path);
    if (!variant || !*variant) return fail(f, "CURRENT_VARIANT has no value");
    if (!(a = malloc(strlen(dir) + strlen(variant) + strlen(arch) + 3))) return fail(f, "out of memory");
    sprintf(a, "%s-%s/%s", dir, variant, arch);
    if (push2(f, "-I", a, "builtin")) { free(a); return -1; }
    sprintf(a, "%s/%s", dir, arch);
    if (push2(f, "-I", a, "builtin")) { free(a); return -1; }
    free(a);
    return push2(f, "-I", dir, "builtin");
}

static int empty_only(F *f, const Row *r) {
    Val o;
    char **w;
    size_t n;
    val(f->s, r->name, &o);
    if (o.refused) return refused(f, r->name, &o);
    if (split(f, r->name, &o, &w, &n)) return -1;
    xf_free_words(w, n);
    return n ? fail(f, "%s = %s (%s): no golden shows where its arguments go", r->name, o.v, o.origin) : 0;
}

/* Is A an argument Xcode passes from a setting that a golden puts after WARNING_CFLAGS' words in F's language and
 * product type: settings-warnings-beside's a -std= of a standard set (Std), the -fno-cxx-modules beside it or beside
 * -fmodules (Std, Modules), -fobjc-arc (Arc), -fobjc-weak (ArcWeak) or -fmodules (Modules), in any;
 * settings-warnings-tool's -gmodules, a tool's in C and Objective-C (Decoder); or settings-warnings-libcxx's
 * -stdlib=libc++, a static library's in C++ and Objective-C++ (Shared, SharedArc)? */
static int after_warnings(const F *f, const XArg *a) {
    static const struct { const char *setting, *arg; int langs; const char *type; } kAfter[] = {
        {"CLANG_CXX_LANGUAGE_STANDARD", "-fno-cxx-modules", ALL, NULL}, {"CLANG_ENABLE_OBJC_ARC", "-fobjc-arc", ALL, NULL},
        {"CLANG_ENABLE_OBJC_WEAK", "-fobjc-weak", ALL, NULL}, {"CLANG_ENABLE_MODULES", "-fmodules", ALL, NULL},
        {"CLANG_ENABLE_MODULE_DEBUGGING", "-gmodules", CFAM, TOOL},
        {"CLANG_CXX_LIBRARY", "-stdlib=libc++", CXXFAM, STATIC_LIBRARY}};
    size_t i;
    if (strstr(a->setting, "_LANGUAGE_STANDARD") && strncmp(a->arg, "-std=", 5) == 0) return 1;
    for (i = 0; i < COUNT(kAfter); i++)
        if (strcmp(a->setting, kAfter[i].setting) == 0 && strcmp(a->arg, kAfter[i].arg) == 0 &&
            (lang_bit(f->lang) & kAfter[i].langs) &&
            (!kAfter[i].type || strcmp(xs_product_type(f->s), kAfter[i].type) == 0))
            return 1;
    return 0;
}

/* WARNING_CFLAGS' words, where settings-warnings' and the settings-warnings-* fixtures' goldens put them: straight
 * after -Wno-semicolon-before-method-body, before what Xcode passes there of the standard, the C++ library, ARC, weak
 * references, modules and module debugging (after_warnings). The -std= drydock says for a standard left unset or
 * compiler-default is no argument of Xcode's, and stays before them. No golden holds them beside another argument of
 * that place, or beside one of those in another language or product type, so one there refuses them. A word not
 * starting -W is refused: settings-spaced-flags' -DWC=$(SRCROOT)/w goes after Xcode's implicit search paths instead,
 * and that one golden does not tell whether its -D or its space moves it. */
static int warning_cflags(F *f, const Row *r) {
    Val o, v;
    char **w;
    size_t n, i, at, k, was;
    val(f->s, r->name, &o);
    if (o.refused) return refused(f, r->name, &o);
    if (split(f, r->name, &o, &w, &n)) return -1;
    for (i = 0; i < n && strncmp(w[i], "-W", 2) == 0; i++) {}
    if (i < n) {
        fail(f, "%s = %s (%s): no golden pins where Xcode puts %s, a word not starting -W", r->name, o.v, o.origin,
             w[i]);
        xf_free_words(w, n);
        return -1;
    }
    xf_free_words(w, n);
    if (!n) return 0;
    for (i = f->n; i > 0 && strcmp(f->a[i - 1].setting, "CLANG_WARN_SEMICOLON_BEFORE_METHOD_BODY") != 0; i--) {}
    if (i == 0) return f->met ? -1 : fail(f, "%s = %s (%s): no -Wno-semicolon-before-method-body to put it after",
                                         r->name, o.v, o.origin);
    at = i;
    if (at < f->n && strstr(f->a[at].setting, "_LANGUAGE_STANDARD")) {
        val(f->s, f->a[at].setting, &v);
        if (!v.refused && (!v.v || strcmp(v.v, "compiler-default") == 0)) at++;
    }
    for (k = at; k < f->n; k++)
        if (!after_warnings(f, &f->a[k]))
            return fail(f, "%s = %s (%s): no golden shows where its arguments go beside %s's %s", r->name, o.v,
                        o.origin, f->a[k].setting, f->a[k].arg);
    was = f->n;
    if (words(f, r->name, "", 0)) return -1;
    return move_to(f, at, was);
}

/* GCC_OPTIMIZATION_LEVEL = 0 in C++: -D_LIBCPP_HARDENING_MODE=_LIBCPP_HARDENING_MODE_DEBUG straight after
 * -Wno-semicolon-before-method-body, where settings-optimization-types' Lib0 and App0 put it, with no standard set.
 * No golden holds it beside another argument of that place (WARNING_CFLAGS' words, a -std= Xcode passes), so one there
 * refuses it. Another level gives nothing here, and the level's own row refuses a value no golden pins. */
static int hardening(F *f, const Row *r) {
    Val o, v;
    size_t i;
    val(f->s, r->name, &o);
    if (o.refused || !o.v || strcmp(o.v, "0") != 0) return 0;
    for (i = f->n; i > 0 && strcmp(f->a[i - 1].setting, "CLANG_WARN_SEMICOLON_BEFORE_METHOD_BODY") != 0; i--) {
        const XArg *a = &f->a[i - 1];
        val(f->s, a->setting, &v);
        if (strstr(a->setting, "_LANGUAGE_STANDARD") && !v.v) continue;
        return fail(f, "%s = %s (%s): no golden shows where its -D_LIBCPP_HARDENING_MODE goes beside %s's %s", r->name,
                    o.v, o.origin, a->setting, a->arg);
    }
    if (i == 0) return f->met ? -1 : fail(f, "%s = %s (%s): no -Wno-semicolon-before-method-body to put it after",
                                         r->name, o.v, o.origin);
    return push2(f, "", "-D_LIBCPP_HARDENING_MODE=_LIBCPP_HARDENING_MODE_DEBUG", r->name);
}

/* -g, as GCC_GENERATE_DEBUGGING_SYMBOLS and DEBUG_INFORMATION_FORMAT give it together: the goldens show five pairs,
 * and which of the two makes the -g none tells, so any other pair is refused. */
static int debug(F *f, const Row *r) {
    static const struct { const char *gen, *format; int g; } kPairs[] = {
        {NULL, "dwarf", 1}, {"YES", "dwarf-with-dsym", 1}, {"NO", "dwarf", 0}, {NULL, "dwarf-with-dsym", 1},
        {"YES", "dwarf", 1}};
    Val g, d;
    size_t i;
    val(f->s, r->name, &g);
    val(f->s, "DEBUG_INFORMATION_FORMAT", &d);
    if (g.refused) return refused(f, r->name, &g);
    if (d.refused) return refused(f, "DEBUG_INFORMATION_FORMAT", &d);
    for (i = 0; i < COUNT(kPairs); i++)
        if ((kPairs[i].gen ? g.v && strcmp(g.v, kPairs[i].gen) == 0 : !g.v) && d.v &&
            strcmp(d.v, kPairs[i].format) == 0)
            return kPairs[i].g ? push2(f, "", "-g", r->name) : 0;
    if (!g.v)
        return fail_at(f, "DEBUG_INFORMATION_FORMAT",
                       "DEBUG_INFORMATION_FORMAT = %s (%s) with %s unset: no golden pins its clang arguments so in %s",
                       d.v ? d.v : "", d.origin, r->name, f->lang);
    return fail(f, "%s = %s (%s) with DEBUG_INFORMATION_FORMAT = %s (%s): no golden pins its clang arguments so in %s",
                r->name, g.v, g.origin, d.v ? d.v : "", d.origin, f->lang);
}

/* SYSTEM_FRAMEWORK_SEARCH_PATHS: none, or a unit test's C or Objective-C compile with Xcode's testing search paths
 * (ENABLE_TESTING_SEARCH_PATHS Xcode's YES), no level setting them, and no prefix header, which no golden shows
 * beside them: -iframework and each word, as settings-unit-test's Tests and settings-unit-test-more's, whose
 * OTHER_CFLAGS follow them. */
static int sysfpaths(F *f, const Row *r) {
    Val o, h;
    char **w;
    size_t n;
    val(f->s, r->name, &o);
    if (o.refused) return refused(f, r->name, &o);
    if (split(f, r->name, &o, &w, &n)) return -1;
    xf_free_words(w, n);
    if (!n) return 0;
    val(f->s, "GCC_PREFIX_HEADER", &h);
    if (!from_xcode(&o) || strcmp(xs_product_type(f->s), UNIT_TEST) != 0 ||
        (strcmp(f->lang, "c") != 0 && strcmp(f->lang, "objective-c") != 0))
        return fail(f, "%s = %s (%s): no golden shows where its arguments go but for a unit test's testing search paths, "
                    "in c or objective-c", r->name, o.v, o.origin);
    if (h.refused || (h.v && *h.v))
        return fail(f, "%s = %s (%s): no golden shows where its arguments go beside a prefix header", r->name, o.v,
                    o.origin);
    return words_as(f, r->name, "", "-iframework", 1);
}

/* CLANG_ENABLE_MODULES = YES: Xcode's module arguments after -target, as settings-compile's On, a static library,
 * shows them in all four languages, with Xcode's own CLANG_MODULES_BUILD_SESSION_FILE (a path in the host's module
 * cache, refused) and the prune intervals left to Xcode (checked); the module cache's and session file's arguments
 * the capture drops, and flags gives none. Any other value, and YES for another product type, the setting's later
 * row refuses, so no compile is printed with these (a refused value has none). */
static int modules(F *f, const Row *r) {
    static const char *const kArgs[] = {"-fmodules-prune-interval=86400", "-fmodules-prune-after=345600",
                                        "-fmodules-validate-once-per-build-session",
                                        "-Wnon-modular-include-in-framework-module",
                                        "-Werror=non-modular-include-in-framework-module"};
    Val o, sess;
    size_t i;
    val(f->s, r->name, &o);
    if (!o.v || strcmp(o.v, "YES") != 0) return 0;
    val(f->s, "CLANG_MODULES_BUILD_SESSION_FILE", &sess);
    if (!sess.refused)
        return fail_at(f, "CLANG_MODULES_BUILD_SESSION_FILE", "CLANG_MODULES_BUILD_SESSION_FILE = %s (%s) with %s = YES: "
                       "no golden pins the module arguments but with Xcode's own", sess.v ? sess.v : "", sess.origin,
                       r->name);
    for (i = 0; i < COUNT(kArgs); i++)
        if (push2(f, "", kArgs[i], r->name)) return -1;
    return 0;
}

static int checked(F *f, const char *name) {
    Val o;
    const char *d;
    val(f->s, name, &o);
    if (o.refused) return refused(f, name, &o);
    if (!o.v || from_xcode(&o)) return 0;
    if ((d = xd_default(xs_xcode(f->s), name)) && !strchr(d, '$') && strcmp(d, o.v) == 0) return 0;
    return fail_at(f, name, "%s = %s (%s): no golden shows a compile with it set, so flags cannot say what it gives",
                   name, o.v, o.origin);
}

static int lang_bit(const char *l) {
    if (strcmp(l, "c") == 0) return LC;
    if (strcmp(l, "objective-c") == 0) return LOBJC;
    if (strcmp(l, "c++") == 0) return LCXX;
    if (strcmp(l, "objective-c++") == 0) return LOBJCXX;
    return 0;
}

/* Is W one of the space-separated words of LIST? */
static int has_word(const char *list, const char *w) {
    size_t wn = strlen(w);
    while (*list) {
        size_t j;
        while (*list == ' ') list++;
        for (j = 0; list[j] && list[j] != ' '; j++) {}
        if (j == wn && j && memcmp(list, w, wn) == 0) return 1;
        list += j;
    }
    return 0;
}

/* A name a level sets that flags does not know, but that names itself a compile setting: CLANG_*, GCC_*, PER_ARCH_*,
 * *CFLAGS*, *_SEARCH_PATHS (PER_ARCH_CFLAGS_x86_64, GCC_ENABLE_OBJC_GC). Xcode may read it, so it is refused rather
 * than ignored. */
static int unknown_compile_name(const char *name) {
    size_t n = strlen(name);
    return strncmp(name, "CLANG_", 6) == 0 || strncmp(name, "GCC_", 4) == 0 || strncmp(name, "PER_ARCH_", 9) == 0 ||
           strstr(name, "CFLAGS") != NULL || (n >= 13 && strcmp(name + n - 13, "_SEARCH_PATHS") == 0);
}

/* After a refusal: 1 when the census goes on past it, else 0. */
static int go_on(F *f) {
    if (!f->census || f->fatal) return 0;
    f->failed = 0;
    return 1;
}

static void unknown_names(F *f) {
    size_t i;
    for (i = 0; !f->failed && i < xs_count(f->s); i++) {
        const char *name = xs_name(f->s, i), *origin = xs_origin(f->s, i);
        if ((strncmp(origin, "target", 6) == 0 || strncmp(origin, "project", 7) == 0) && unknown_compile_name(name) &&
            xf_classify(name) == XF_UNKNOWN)
            fail_at(f, name, "%s = %s (%s): Xcode 27.2 does not know it as flags does, and its name says it bears on a "
                    "compile", name, xs_value(f->s, i), origin);
        if (f->failed) go_on(f);
    }
}

/* F's arguments: 0 with *out and *n, or 1 when it met a refusal. */
static int translate(F *f, XArg **out, size_t *n) {
    Val arch, archs;
    int bit = lang_bit(f->lang);
    size_t i;
    *out = NULL;
    *n = 0;
    f->root = "CURRENT_ARCH";
    val(f->s, "CURRENT_ARCH", &arch);
    val(f->s, "ARCHS", &archs);
    if (!bit)
        fail_at(f, "(language)", "%s is not a language flags knows: c, objective-c, c++ or objective-c++", f->lang);
    else if (arch.refused) refused(f, "CURRENT_ARCH", &arch);
    else if (!arch.v || strcmp(arch.v, "x86_64") != 0)
        fail(f, "no golden pins a compile for arch %s; Xcode 27.2's goldens are x86_64 compiles",
             arch.v ? arch.v : "(none)");
    else if (archs.refused) refused(f, "ARCHS", &archs);
    else if (!archs.v || !has_word(archs.v, arch.v))
        fail(f, "CURRENT_ARCH %s is not in ARCHS (%s); Xcode would not compile for it", arch.v,
             archs.v ? archs.v : "unset");
    else if (push2(f, "", "-x", "builtin") || push2(f, "", f->lang, "builtin")) {}
    /* No arguments but for the arch flags is given: the rest would be another compile's. */
    if (f->failed) f->fatal = 1;
    if (!f->failed) unknown_names(f);
    for (i = 0; !f->failed && !f->fatal && i < COUNT(kRows); i++) {
        const Row *r = &kRows[i];
        if (!(r->langs & bit)) continue;
        f->root = r->name;
        switch (r->kind) {
        case K_CELLS:
        case K_STD: cells(f, r); break;
        case K_TARGET: target(f); break;
        case K_SYSROOT: sysroot(f); break;
        case K_DEFINES: defines(f, r); break;
        case K_HMAPS: hmaps(f); break;
        case K_UPATHS: upaths(f); break;
        case K_IPATHS: words(f, r->name, "-I", 1); break;
        case K_DERIVED: derived(f); break;
        case K_FPATHS: words(f, r->name, "-F", 1); break;
        case K_WORDS: words(f, r->name, "", 0); break;
        case K_CXXWORDS: cxxwords(f); break;
        case K_PREFIX: prefix(f); break;
        case K_EMPTY_ONLY: empty_only(f, r); break;
        case K_WARNING_CFLAGS: warning_cflags(f, r); break;
        case K_DEBUG: debug(f, r); break;
        case K_HARDENING: hardening(f, r); break;
        case K_SYSFPATHS: sysfpaths(f, r); break;
        case K_MODULES: modules(f, r); break;
        }
        if (f->failed) go_on(f);
    }
    for (i = 0; !f->failed && !f->fatal && i < COUNT(kChecked); i++) {
        f->root = kChecked[i];
        if (checked(f, kChecked[i])) go_on(f);
    }
    if (f->failed || f->met) {
        xf_free(f->a, f->n);
        return 1;
    }
    *out = f->a;
    *n = f->n;
    return 0;
}

int xf_flags(const XSettings *s, const char *language, XArg **out, size_t *n, char *why, size_t whysz) {
    F f;
    memset(&f, 0, sizeof f);
    f.s = s;
    f.lang = language;
    f.why = why;
    f.whysz = whysz;
    return translate(&f, out, n);
}

int xf_flags_census(const XSettings *s, const char *language, XRefusals *census, XArg **out, size_t *n) {
    F f;
    char why[XF_WHY], *where = malloc(strlen(xs_target(s)) + 8);
    int rc;
    memset(&f, 0, sizeof f);
    *out = NULL;
    *n = 0;
    if (!where) {
        (void)xr_add(census, xs_target(s), language, "(memory)", "out of memory");
        return 1;
    }
    sprintf(where, "target %s", xs_target(s));
    f.s = s;
    f.lang = language;
    f.why = why;
    f.whysz = sizeof why;
    f.census = census;
    f.where = where;
    rc = translate(&f, out, n);
    free(where);
    return rc;
}

void xf_free(XArg *a, size_t n) {
    size_t i;
    for (i = 0; i < n; i++) free((char *)a[i].arg);
    free(a);
}
