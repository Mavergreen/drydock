/* macho-reader.c -- bounded observation of Objective-C producers in a shipped x86_64 slice.
 *
 * What this module observes, and nothing more:
 *   - conventional metadata: classes, metaclasses and categories with their methods (through
 *     the pinned Drydock mml_* walker), selector and class reference slots, and code that
 *     reads those slots;
 *   - objc2 0.6 caches: each CACHED_SEL/CACHED_CLASS static, the literal its fetch call site
 *     passes, and every other code reference to the static (its consumers);
 *   - runtime registration/lookup calls (sel_registerName, NSSelectorFromString,
 *     objc_getClass, ...) whose name argument is a literal in the image;
 *   - calls and jumps into dispatch/allocation entry points;
 *   - calls to class_addMethod, a run-time method registration, which provider.c must attest;
 *   - calls that make, reparent or change a class at run time (objc_allocateClassPair and its
 *     family, class_addProtocol, class_addIvar, class_addProperty), refused as
 *     runtime-class-creation wherever they are: such a class has no root or shape this reader
 *     can measure;
 *   - calls that replace a method's implementation at run time (method_setImplementation,
 *     method_exchangeImplementations, class_replaceMethod), refused as runtime-method-swizzle;
 *   - calls that answer a method's implementation (method_getImplementation,
 *     class_getMethodImplementation[_stret]), refused as runtime-imp-lookup: a call through
 *     the answer is a send this reader cannot see.
 * A class record says when its superclass slot is a measured null (symbol "root": a root class
 * of the artifact's own) or could not be read (symbol "unmeasured"); classify.c decides what that
 * means for R1.
 * It does not decide receivers, guards or availability; those are later stages.
 *
 * Every refusal is a cannot-measure error: no x86_64 slice, malformed/truncated or chained
 * images, an unclassified libobjc/Foundation runtime import, a producer whose argument is not a
 * recognisable literal, a cache whose fetch site is not the supported form, an objc entry point
 * whose address is taken, and undecodable code that a byte sweep cannot clear of references to
 * any of those. Machine code is decoded with Drydock's mx_decode_evex; nothing is executed.
 * An EVEX (AVX-512) instruction is opaque here: it may read and write every general-purpose
 * register, and a store through a one-byte displacement (disp8*N, N unknown) may reach any
 * frame slot.
 *
 * Literal recovery is per-function value propagation over the control-flow graph that direct
 * branches describe: `lea reg, [rip+X]`, register copies, small immediates, and the results of
 * recognised producers (Sel::register_unchecked, objc_getClass, NSString::from_str) and of GOT
 * loads of objc entry points. A value counts only when every direct path agrees -- except at a
 * dispatch call whose paths disagree on its selector or receiver, which is read once per incoming
 * path when every path names both ("Merged calls", path_states); a block
 * reached only indirectly (a switch case) starts unknown. Two indirect entries are modelled:
 * an inline jump table in __text of the one form jump_table_at takes apart whole (its cases
 * start from the state at its jmp, and its bytes are data), and an LSDA landing pad
 * (lsda_sites; its state is what the calls its call-site ranges cover leave, as the unwinder
 * restores callee-saved registers and the frame), unless the function also has an indirect jump
 * that may be some other jump table. Stated limits, not proofs: a switch case that is ALSO
 * reached directly is analysed from its direct predecessors only (jump-table targets in
 * __const are not modelled), and a landing pad in a function whose LSDA this reader cannot
 * take apart (a DWARF-only FDE's, another encoding) stays reached only indirectly. A
 * GOT-loaded entry point held in a register is followed only while every use of it is a call
 * through it (entry_escapes) or a 64-bit spill to a frame slot no escaped frame address reaches,
 * inside a fixed frame, whose only reads are 64-bit reloads into registers the same rule then
 * governs; a store anywhere else, a read of the slot of any other kind, a frame-address escape
 * reaching it, or another value in it at a reload that is called through is cannot-measure.
 * An instruction may_write cannot classify, or only guesses may write any register, leaves such a
 * register's value unknown but still tracked, so a later call through it is cannot-measure, not a
 * lost send. Values spilled to frame slots carry a further stated limit, given with the value
 * kinds below.
 *
 * Argument registers. An entry point live in an argument register at a call or tail jump is "passed as
 * an argument", cannot-measure, unless the call provably does not read that register (call_arg_regs).
 * At a send through an objc dispatch import -- through the entry point in a register, a GOT call or a
 * direct call to its stub -- whose selector the propagation names at the call (a selector reference, a
 * literal, NSSelectorFromString of literal bytes, or a cache whose literal is already read), only the
 * first objc_selector_gprs of rdi, rsi, rdx, rcx, r8 and r9 are arguments; the _stret forms count their
 * hidden result pointer. At a direct or GOT call to an import the floor function catalog knows, bound to
 * the system library its declaration lives in, only its objc_function_gprs are (objc_import_gprs): the
 * same name bound by flat lookup, to the main executable or to any other library may be another function.
 * Anything else keeps all six: a selector the paths disagree on or that is not named, an implied one
 * (objc_alloc, objc_opt_*), a local function, an unbounded answer. Stated limits,
 * spec: src/objc/reference.c header and its "argument registers" section --
 *   - the bound is closed-world: it assumes each call was compiled against a declaration the catalogs or
 *     the analyzed images' method lists hold, so a call compiled against another declaration of a colon
 *     selector (a private framework's, an image the analysis did not read) may read more registers;
 *   - a method type encoding cannot mark a method variadic, so a variadic method that only the analyzed
 *     images declare is taken as fixed-arity, and an entry point passed among its variadic arguments
 *     is not counted.
 * A shipped image's methods are noted after the artifact's code is read (main.m "The shipped closure").
 * A send whose bound left an entry point out says so (objc_rely_selector_gprs), and a declaration noted
 * later that raises the bound past that register is cannot-measure at the send.
 *
 * Each dispatch call also carries its receiver, selector and first-argument operands as the same
 * propagation measured them at the call (report.h ObjcValueForm): which cache, reference slot or
 * literal they came from, which earlier dispatch returned them, or which incoming argument they
 * are -- and "unknown" for anything else, never a guess. Cache uses, selref reads and fetch sites
 * stay separate records; the operand names the cache, so one shared cache read by several
 * callers yields one dispatch row per call site. Receivers are joined to classes later
 * (binding.c, objc_close_sends).
 *
 * Each dispatch call also carries its path conditions (report.h ObjcCond): which earlier
 * dispatches' BOOL results were tested -- `test r8, r8` of that result or a byte copy of it,
 * then jz/jnz -- with which outcome, on every direct path to the call. That is what a
 * respondsToSelector: guard or an isKindOfClass: downcast is made of; deciding that it is one is
 * classify.c's. The dylib load commands of the slice are recorded for the closure check. */
#include "report.h"
#include "attest.h"
#include "image.h"
#include "fat.h"
#include "x86len.h"
#include "x86.h"
#include "tail-taint.h"
#include <CommonCrypto/CommonDigest.h>
#include "ordinals.h"
#include "objc_meth.h"
#include "arch_names.h"
#include "mach_compat.h"
#include "uleb.h"
#include "exports.h"

#include <errno.h>
#include <limits.h>
#include <mach-o/fat.h>
#include <mach-o/loader.h>
#include <mach-o/nlist.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#ifndef LC_DYLD_CHAINED_FIXUPS
#define LC_DYLD_CHAINED_FIXUPS 0x80000034
#endif
#ifndef CPU_SUBTYPE_X86_64_H
#define CPU_SUBTYPE_X86_64_H 8
#endif

#define MAX_LITERAL 4096

enum { REG_RAX = 0, REG_RCX = 1, REG_RDX = 2, REG_RSP = 4, REG_RBP = 5, REG_RSI = 6, REG_RDI = 7 };

/* How a runtime import participates. Anything from libobjc or Foundation's NS*FromString
 * family that is absent from this table is refused rather than assumed harmless. */
typedef enum { IMP_OTHER, IMP_SEL_PRODUCER, IMP_SEL_PRODUCER_NSSTRING, IMP_CLASS_PRODUCER,
               IMP_CLASS_PRODUCER_NSSTRING, IMP_DISPATCH, IMP_MEMORY, IMP_PASSTHROUGH, IMP_INTROSPECT,
               IMP_REGISTRATION, IMP_CLASS_CREATION, IMP_SWIZZLE, IMP_IMP_LOOKUP, IMP_UNCLASSIFIED } ImportRole;

static const struct { const char *name; ImportRole role; } ROLES[] = {
    { "_sel_registerName", IMP_SEL_PRODUCER }, { "_sel_getUid", IMP_SEL_PRODUCER },
    { "_NSSelectorFromString", IMP_SEL_PRODUCER_NSSTRING },
    { "_objc_getClass", IMP_CLASS_PRODUCER }, { "_objc_lookUpClass", IMP_CLASS_PRODUCER },
    { "_objc_getRequiredClass", IMP_CLASS_PRODUCER }, { "_objc_getMetaClass", IMP_CLASS_PRODUCER },
    { "_NSClassFromString", IMP_CLASS_PRODUCER_NSSTRING },
    { "_objc_msgSend", IMP_DISPATCH }, { "_objc_msgSend_stret", IMP_DISPATCH },
    { "_objc_msgSend_fpret", IMP_DISPATCH }, { "_objc_msgSend_fp2ret", IMP_DISPATCH },
    { "_objc_msgSendSuper", IMP_DISPATCH }, { "_objc_msgSendSuper2", IMP_DISPATCH },
    { "_objc_msgSendSuper_stret", IMP_DISPATCH }, { "_objc_msgSendSuper2_stret", IMP_DISPATCH },
    { "_objc_alloc", IMP_DISPATCH }, { "_objc_alloc_init", IMP_DISPATCH },
    { "_objc_allocWithZone", IMP_DISPATCH }, { "_objc_opt_new", IMP_DISPATCH },
    { "_objc_opt_class", IMP_DISPATCH }, { "_objc_opt_self", IMP_DISPATCH },
    { "_objc_opt_isKindOfClass", IMP_DISPATCH }, { "_objc_opt_respondsToSelector", IMP_DISPATCH },
    { "_objc_retain", IMP_PASSTHROUGH }, { "_objc_release", IMP_MEMORY },
    { "_objc_autorelease", IMP_PASSTHROUGH }, { "_objc_retainAutorelease", IMP_PASSTHROUGH },
    { "_objc_retainAutoreleasedReturnValue", IMP_PASSTHROUGH },
    { "_objc_autoreleaseReturnValue", IMP_PASSTHROUGH },
    { "_objc_retainAutoreleaseReturnValue", IMP_PASSTHROUGH },
    { "_objc_unsafeClaimAutoreleasedReturnValue", IMP_PASSTHROUGH },
    { "_objc_claimAutoreleasedReturnValue", IMP_PASSTHROUGH },
    { "_objc_storeStrong", IMP_MEMORY }, { "_objc_retainBlock", IMP_MEMORY },
    { "_objc_autoreleasePoolPush", IMP_MEMORY }, { "_objc_autoreleasePoolPop", IMP_MEMORY },
    /* spec: objc4-551.1 NSObject.mm objc_loadWeak = objc_loadWeakRetained then objc_autorelease, no message; SDK runtime.h:1467 */
    { "_objc_loadWeak", IMP_MEMORY },
    { "_objc_loadWeakRetained", IMP_MEMORY }, { "_objc_initWeak", IMP_MEMORY },
    { "_objc_destroyWeak", IMP_MEMORY }, { "_objc_storeWeak", IMP_MEMORY },
    { "_objc_copyWeak", IMP_MEMORY }, { "_objc_moveWeak", IMP_MEMORY },
    { "_objc_enumerationMutation", IMP_MEMORY }, { "_objc_terminate", IMP_MEMORY },
    { "_objc_begin_catch", IMP_MEMORY }, { "_objc_end_catch", IMP_MEMORY },
    { "_objc_exception_throw", IMP_MEMORY }, { "_objc_exception_rethrow", IMP_MEMORY },
    { "_objc_sync_enter", IMP_MEMORY }, { "_objc_sync_exit", IMP_MEMORY },
    { "_sel_getName", IMP_INTROSPECT }, { "_class_getName", IMP_INTROSPECT },
    { "_class_isMetaClass", IMP_INTROSPECT }, { "_object_getClass", IMP_INTROSPECT },
    { "_object_getClassName", IMP_INTROSPECT }, { "_class_getSuperclass", IMP_INTROSPECT },
    { "_sel_isEqual", IMP_INTROSPECT }, { "_NSStringFromSelector", IMP_INTROSPECT },
    { "_NSStringFromClass", IMP_INTROSPECT },
    { "_class_copyMethodList", IMP_INTROSPECT }, { "_method_getName", IMP_INTROSPECT },
    /* spec: the 10.9 libobjc (/usr/lib/libobjc.A.dylib on 10.9.5) exports objc_getProperty, objc_setProperty and
     *       its four _atomic/_nonatomic[_copy] forms, and objc_initializeClassPair, though the 10.9 SDK's objc
     *       headers do not declare them (objc4-551.1 declares them in objc-abi.h and objc-internal.h). */
    /* spec: objc4-551.1 (the 10.9 libobjc), runtime/Accessors.subproj/objc-accessors.mm objc_getProperty_non_gc,
     *       reallySetProperty, objc_setProperty_non_gc and objc_setProperty_{atomic,nonatomic}[_copy]: the getter
     *       is objc_retain then objc_autoreleaseReturnValue (atomic) or a plain load; the setters send
     *       copyWithZone: or mutableCopyWithZone:, or call objc_retain, then objc_release the old value. Under GC
     *       (objc_*_gc) they send copyWithZone:/mutableCopyWithZone: and store with objc_assign_ivar; they send no
     *       other message. NSObject.mm defines only the class methods +copyWithZone: and +mutableCopyWithZone:,
     *       so an instance does not answer them: the copy variants send copyWithZone: or mutableCopyWithZone:
     *       to the value, whose class must adopt NSCopying (NSMutableCopying) -- the obligation an explicit
     *       -copy or -mutableCopy carries, which this reader does not measure here. */
    { "_objc_getProperty", IMP_MEMORY }, { "_objc_setProperty", IMP_MEMORY },
    { "_objc_setProperty_atomic", IMP_MEMORY }, { "_objc_setProperty_nonatomic", IMP_MEMORY },
    { "_objc_setProperty_atomic_copy", IMP_MEMORY }, { "_objc_setProperty_nonatomic_copy", IMP_MEMORY },
    /* spec: objc4-551.1 objc-runtime.mm objc_{get,set}AssociatedObject_non_gc and objc_removeAssociatedObjects;
     *       objc-references.mm _object_get_associative_reference, acquireValue, releaseValue and
     *       _object_remove_assocations: they send retain, autorelease, copy and release, each through
     *       objc_msgSend from the runtime, and no other message; the GC variants send copy only. NSObject answers
     *       all four on 10.9 (NSObject.mm; -copy is [self copyWithZone:nil]). */
    { "_objc_getAssociatedObject", IMP_MEMORY }, { "_objc_setAssociatedObject", IMP_MEMORY },
    { "_objc_removeAssociatedObjects", IMP_MEMORY },
    /* spec: objc4-551.1 objc-class.mm object_getIvar (objc_loadWeak -- NSObject.mm: objc_loadWeakRetained then
     *       objc_autorelease --, objc_read_weak under GC, or a load) and object_setIvar (objc_storeWeak,
     *       objc_storeStrong, objc_assign_weak and objc_assign_ivar under GC, or a store): the barriers this table
     *       already holds as IMP_MEMORY or IMP_PASSTHROUGH, and no message of their own. */
    { "_object_getIvar", IMP_MEMORY }, { "_object_setIvar", IMP_MEMORY },
    /* spec: objc4-551.1 objc-class.mm objc_constructInstance, _objc_constructInstance and
     *       object_cxxConstructFromClass: sets isa, then calls each class's .cxx_construct IMP directly, superclass
     *       first -- compiled code in its image, which the reader measures like any other -- and sends no
     *       message. */
    { "_objc_constructInstance", IMP_MEMORY },
    /* spec: objc4-551.1 objc-runtime-new.mm objc_disposeClassPair, detach_class and free_class: refuses (with
     *       _objc_inform) a class objc_allocateClassPair did not make, else unlinks and frees it; no message. The
     *       class it frees was made at run time, which is runtime-class-creation at its own call. */
    { "_objc_disposeClassPair", IMP_MEMORY },
    /* spec: objc4-551.1, each reading the runtime's tables and sending no message:
     *       objc-runtime-new.mm protocol_getMethodDescription (protocol_getMethod), class_getIvarLayout,
     *       property_copyAttributeList, ivar_getOffset, ivar_getName, objc_getProtocol, protocol_getName,
     *       class_conformsToProtocol; objc-class.mm class_getInstanceVariable (_class_getVariable),
     *       class_getInstanceSize.
     * spec: objc4-551.1 -- class_respondsToSelector (objc-class.mm), class_getInstanceMethod (objc-runtime-new.mm)
     *       and class_getClassMethod (objc-class.mm, class_getInstanceMethod of the metaclass) may send
     *       +resolveInstanceMethod: or +resolveClassMethod:, and no other message: they look up with initialize
     *       NO and resolver YES, and on a miss lookUpImpOrForward calls _class_resolveMethod (objc-class.mm),
     *       which sends the resolver when the class's metaclass implements it (and the +initialize any first send
     *       to a class carries, which NSObject answers on 10.9). NSObject answers both resolvers on 10.9
     *       (NSObject.mm). Their only other effect is realizing the class, which sends nothing. */
    { "_class_respondsToSelector", IMP_INTROSPECT }, { "_protocol_getMethodDescription", IMP_INTROSPECT },
    { "_class_getInstanceVariable", IMP_INTROSPECT }, { "_class_getIvarLayout", IMP_INTROSPECT },
    { "_property_copyAttributeList", IMP_INTROSPECT }, { "_class_getInstanceMethod", IMP_INTROSPECT },
    { "_class_getClassMethod", IMP_INTROSPECT },
    { "_ivar_getOffset", IMP_INTROSPECT }, { "_objc_getProtocol", IMP_INTROSPECT },
    { "_protocol_getName", IMP_INTROSPECT }, { "_class_conformsToProtocol", IMP_INTROSPECT },
    { "_ivar_getName", IMP_INTROSPECT }, { "_class_getInstanceSize", IMP_INTROSPECT },
    /* Adds a method at run time: recorded, and cannot-measure unless provider.c attests the code. */
    { "_class_addMethod", IMP_REGISTRATION },
    /* Makes or reparents a class at run time: its root is unmeasurable, so always cannot-measure. */
    { "_objc_allocateClassPair", IMP_CLASS_CREATION }, { "_objc_registerClassPair", IMP_CLASS_CREATION },
    { "_objc_duplicateClass", IMP_CLASS_CREATION }, { "_objc_readClassPair", IMP_CLASS_CREATION },
    { "_class_setSuperclass", IMP_CLASS_CREATION },
    /* spec: objc4-551.1 objc-runtime-new.mm objc_initializeClassPair (objc_initializeClassPair_internal: a class pair
     *       made in memory the caller supplies) and class_addProtocol, class_addIvar, class_addProperty (a class
     *       changed at run time): the shape the reader measured is not the one the class has. */
    { "_objc_initializeClassPair", IMP_CLASS_CREATION }, { "_class_addProtocol", IMP_CLASS_CREATION },
    { "_class_addIvar", IMP_CLASS_CREATION }, { "_class_addProperty", IMP_CLASS_CREATION },
    /* Replaces a method's implementation at run time: a send may run code no image declares for it, so always
     * cannot-measure, runtime-method-swizzle.
     * spec: objc4-551.1 objc-runtime-new.mm method_setImplementation (_method_setImplementation),
     *       method_exchangeImplementations, and class_replaceMethod (addMethod with replace YES). class_addMethod
     *       (addMethod, replace NO) only adds where no method is, and keeps IMP_REGISTRATION above. */
    { "_method_setImplementation", IMP_SWIZZLE }, { "_method_exchangeImplementations", IMP_SWIZZLE },
    { "_class_replaceMethod", IMP_SWIZZLE },
    /* Answers a method's implementation: a call through it is a send that bypasses the dispatch entry points,
     * which this reader cannot see, so always cannot-measure, runtime-imp-lookup. (A deviation from the design,
     * which had method_getImplementation IMP_INTROSPECT: soundness wins.)
     * spec: objc4-551.1 objc-runtime-new.mm method_getImplementation (m->imp); objc-class.mm
     *       class_getMethodImplementation (lookUpImpOrNil with initialize and resolver YES, else _objc_msgForward)
     *       and class_getMethodImplementation_stret (the same, _objc_msgForward_stret). */
    { "_method_getImplementation", IMP_IMP_LOOKUP }, { "_class_getMethodImplementation", IMP_IMP_LOOKUP },
    { "_class_getMethodImplementation_stret", IMP_IMP_LOOKUP },
    /* Plain C: each parses a C struct out of an NSString and produces no selector and no class.
     * spec: the 10.9 SDK's Foundation NSGeometry.h (NSPointFromString, NSSizeFromString, NSRectFromString) and
     *       NSRange.h (NSRangeFromString) declare them returning NSPoint, NSSize, NSRect and NSRange. */
    { "_NSPointFromString", IMP_OTHER }, { "_NSRectFromString", IMP_OTHER },
    { "_NSSizeFromString", IMP_OTHER }, { "_NSRangeFromString", IMP_OTHER },
};

static ImportRole role_of(const char *sym, const char *dylib) {
    size_t i;
    for (i = 0; i < sizeof ROLES / sizeof ROLES[0]; i++)
        if (!strcmp(ROLES[i].name, sym)) return ROLES[i].role;
    if (dylib && strstr(dylib, "/libobjc.")) return IMP_UNCLASSIFIED;
    if (!strncmp(sym, "_objc_", 6) || !strncmp(sym, "_sel_", 5) || !strncmp(sym, "_class_", 7) ||
        !strncmp(sym, "_method_", 8) || !strncmp(sym, "_imp_", 5) || !strncmp(sym, "_object_", 8) ||
        !strncmp(sym, "_protocol_", 10) || !strncmp(sym, "_ivar_", 6) ||
        (!strncmp(sym, "_NS", 3) && strstr(sym, "FromString")))
        return IMP_UNCLASSIFIED;
    return IMP_OTHER;
}

/* ---- slice model ------------------------------------------------------------------------ */

typedef struct { uint64_t addr; const char *name; } Sym;
typedef struct { uint64_t addr; const char *name; ImportRole role; const char *lib; size_t seq; } Ptr;  /* stub/GOT/bind; lib: lib_of; seq: read order */
typedef struct { uint64_t addr, size, off; uint32_t flags; char seg[17], sect[17]; } Sect;
typedef struct {
    uint64_t addr; const char *symbol; int kind;   /* 1 selector, 2 class */
    char *literal; uint64_t fetch_site; int conflict;
} Cache;

typedef struct {
    ObjcAnalysis *a;
    char slice[32];
    mi_image im;
    mml_resolver res;
    int res_open;
    Sect *sects; size_t nsects;
    struct nlist_64 *nl; uint32_t nsyms; const char *strtab; uint32_t strsize;
    Sym *syms; size_t nsym;             /* defined, sorted by address */
    Ptr *ptrs; size_t nptrs;            /* stub/GOT/lazy pointer -> import, sorted */
    Ptr *binds; size_t nbinds;          /* bound data slot -> symbol, sorted */
    Cache *caches; size_t ncaches;      /* sorted by addr */
    uint64_t fetch_sel[8], fetch_class[8]; size_t nfetch_sel, nfetch_class;
    uint64_t wrap_sel[8], wrap_nsstr[8]; size_t nwrap_sel, nwrap_nsstr;   /* register_unchecked, from_str */
    uint64_t *starts; size_t nstarts;   /* function starts, sorted */
    uint64_t *fstarts; size_t nfstarts;   /* LC_FUNCTION_STARTS alone, sorted, each once */
    struct { uint64_t lo, hi; } *dice; size_t ndice;
    uint64_t *fetch_arg_sites; size_t nfas, capfas;
    const char *cur_fn;                 /* symbol of the function being scanned, or NULL */
    struct { uint64_t jmp, target, table, first; uint32_t n; } *jt; size_t njt, capjt;   /* the scanned function's inline jump tables: one per entry */
    struct { uint64_t jmp, target; } *djt; size_t ndjt, capdjt;   /* its tables jt_settle left unfollowed: one per entry */
    struct { uint64_t imp; int ret; } *mret; size_t nmret, capmret;   /* each method's IMP and what its encoding returns (encoding_ret) */
    int status;
    int quiet;                          /* an image view: record no dylibs */
} Slice;

static int fail(Slice *s, const char *code, uint64_t addr, const char *fmt, const char *arg) {
    s->status = objc_fail(s->a, code, s->slice, addr, fmt, arg ? arg : "");
    return OBJC_CANNOT_MEASURE;
}

static const Sect *sect_of(const Slice *s, uint64_t va) {
    size_t i;
    for (i = 0; i < s->nsects; i++)
        if (va >= s->sects[i].addr && va - s->sects[i].addr < s->sects[i].size) return &s->sects[i];
    return NULL;
}

/* File bytes for [va, va+len) inside one section that has file backing, or NULL. */
static const uint8_t *bytes_at(const Slice *s, uint64_t va, uint64_t len) {
    const Sect *x = sect_of(s, va);
    uint8_t type;
    if (!x) return NULL;
    type = x->flags & SECTION_TYPE;
    if (type == S_ZEROFILL || type == S_GB_ZEROFILL || type == S_THREAD_LOCAL_ZEROFILL) return NULL;
    if (len > x->size - (va - x->addr)) return NULL;
    if (x->off + (va - x->addr) > s->im.size || len > s->im.size - (x->off + (va - x->addr))) return NULL;
    return s->im.buf + x->off + (va - x->addr);
}

static int read64(const Slice *s, uint64_t va, uint64_t *out) {
    const uint8_t *p = bytes_at(s, va, 8);
    if (!p) return -1;
    memcpy(out, p, 8);
    return 0;
}

/* A NUL-terminated printable literal at va, within its section. */
static int literal_at(const Slice *s, uint64_t va, char *out, size_t outsz) {
    const Sect *x = sect_of(s, va);
    const uint8_t *p;
    uint64_t room, i;
    if (!x || !(p = bytes_at(s, va, 1))) return -1;
    room = x->size - (va - x->addr);
    for (i = 0; i < room && i < outsz; i++) {
        if (!p[i]) { if (!i) return -1; out[i] = 0; return 0; }
        if (p[i] < 0x21 || p[i] > 0x7e) return -1;
        out[i] = (char)p[i];
    }
    return -1;
}

/* A constant CFString (__cfstring: isa, flags, ptr, length) holding 8-bit printable text. */
static int cfstring_at(const Slice *s, uint64_t va, char *out, size_t outsz) {
    const Sect *x = sect_of(s, va);
    const uint8_t *p = bytes_at(s, va, 32);
    uint64_t flags, ptr, len;
    if (!x || !p || strcmp(x->sect, "__cfstring")) return -1;
    memcpy(&flags, p + 8, 8); memcpy(&ptr, p + 16, 8); memcpy(&len, p + 24, 8);
    if ((flags & 0xff) != 0xc8 || len == 0 || len >= outsz) return -1;
    if (literal_at(s, ptr, out, outsz) || strlen(out) != len) return -1;
    return 0;
}

static int cmp_u64(const void *x, const void *y) {
    uint64_t a = *(const uint64_t *)x, b = *(const uint64_t *)y;
    return a < b ? -1 : a > b;
}
static int cmp_sym(const void *x, const void *y) {
    const Sym *a = x, *b = y;
    if (a->addr != b->addr) return a->addr < b->addr ? -1 : 1;
    return strcmp(a->name, b->name);
}
static int cmp_ptr(const void *x, const void *y) {
    const Ptr *a = x, *b = y;
    if (a->addr != b->addr) return a->addr < b->addr ? -1 : 1;
    return a->seq < b->seq ? -1 : a->seq > b->seq;
}
static int cmp_cache(const void *x, const void *y) {
    const Cache *a = x, *b = y;
    if (a->addr != b->addr) return a->addr < b->addr ? -1 : 1;
    return strcmp(a->symbol, b->symbol);
}

/* The first entry at addr in v's (addr, seq) order: the one read first. */
static const Ptr *find_ptr(const Ptr *v, size_t n, uint64_t addr) {
    size_t lo = 0, hi = n;
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        if (v[mid].addr < addr) lo = mid + 1; else hi = mid;
    }
    return lo < n && v[lo].addr == addr ? &v[lo] : NULL;
}
static Cache *find_cache(Slice *s, uint64_t addr) {
    size_t lo = 0, hi = s->ncaches;
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        if (s->caches[mid].addr == addr) return &s->caches[mid];
        if (s->caches[mid].addr < addr) lo = mid + 1; else hi = mid;
    }
    return NULL;
}
static int is_fetch(const Slice *s, uint64_t addr) {
    size_t i;
    for (i = 0; i < s->nfetch_sel; i++) if (s->fetch_sel[i] == addr) return OBJC_FETCH_SEL;
    for (i = 0; i < s->nfetch_class; i++) if (s->fetch_class[i] == addr) return OBJC_FETCH_CLASS;
    return 0;
}
/* Whether `site` lies inside a recognised fetch or producer-wrapper function body, whose name
 * argument is a parameter attributed at each call site instead. */
static int inside_fetch(const Slice *s, uint64_t site) {
    size_t i, lo = 0, hi = s->nstarts;
    uint64_t start;
    while (lo < hi) { size_t mid = lo + (hi - lo) / 2; if (s->starts[mid] <= site) lo = mid + 1; else hi = mid; }
    if (!lo) return 0;
    start = s->starts[lo - 1];
    for (i = 0; i < s->nfetch_sel; i++) if (s->fetch_sel[i] == start) return 1;
    for (i = 0; i < s->nfetch_class; i++) if (s->fetch_class[i] == start) return 1;
    for (i = 0; i < s->nwrap_sel; i++) if (s->wrap_sel[i] == start) return 1;
    return 0;
}

static int add_ev(Slice *s, ObjcEvidenceKind kind, uint64_t addr, uint64_t target,
                  const char *owner, const char *mkind, const char *sel, const char *name,
                  const char *symbol) {
    ObjcEvidence e;
    memset(&e, 0, sizeof e);
    e.kind = kind; e.slice = s->slice; e.address = addr; e.target = target;
    e.owner = (char *)owner; e.method_kind = (char *)mkind; e.selector = (char *)sel;
    e.name = (char *)name; e.symbol = (char *)symbol; e.function = (char *)s->cur_fn;
    e.receiver.form = e.sel.form = e.arg.form = OBJC_VAL_NONE;
    if (objc_add_evidence(s->a, &e)) { s->status = OBJC_CANNOT_MEASURE; return -1; }
    return 0;
}

/* What a method type encoding's return type leaves in rax and rdx: RET_NONE for void, RET_RAX for
 * one integer or pointer (spec: System V AMD64 ABI 3.2.3 -- an INTEGER class of eight bytes or fewer
 * returns in rax alone), RET_UNKNOWN for anything else or no encoding. Type qualifiers are skipped. */
enum { RET_UNKNOWN, RET_NONE, RET_RAX };
static int encoding_ret(const char *types) {
    if (!types) return RET_UNKNOWN;
    while (*types && strchr("rnNoORV", *types)) types++;
    if (*types == 'v') return RET_NONE;
    if (*types && strchr("cislqCISLQB@#:*^", *types)) return RET_RAX;
    return RET_UNKNOWN;
}

/* What every method whose IMP is fn returns (encoding_ret); RET_UNKNOWN when none is, or two disagree. */
static int method_ret(const Slice *s, uint64_t fn) {
    size_t i;
    int r = -1;
    for (i = 0; i < s->nmret; i++)
        if (s->mret[i].imp == fn) { if (r >= 0 && r != s->mret[i].ret) return RET_UNKNOWN; r = s->mret[i].ret; }
    return r < 0 ? RET_UNKNOWN : r;
}

/* A method definition, with its type encoding (NULL when unread). */
static int add_method(Slice *s, uint64_t def, uint64_t list, uint64_t imp, const char *owner, const char *mkind,
                      const char *sel, const char *category, const char *types) {
    ObjcEvidence e;
    if (s->nmret == s->capmret) {
        void *g = realloc(s->mret, (s->capmret = s->capmret ? s->capmret * 2 : 64) * sizeof *s->mret);
        if (!g) return fail(s, "out-of-memory", list, "%s", "methods");
        s->mret = g;
    }
    s->mret[s->nmret].imp = imp; s->mret[s->nmret].ret = encoding_ret(types); s->nmret++;
    memset(&e, 0, sizeof e);
    e.kind = OBJC_EV_METHOD_DEF; e.slice = s->slice; e.address = list; e.target = imp;
    e.owner = (char *)owner; e.method_kind = (char *)mkind; e.selector = (char *)sel;
    e.name = (char *)category; e.types = (char *)types; e.def = def; e.function = (char *)s->cur_fn;
    e.receiver.form = e.sel.form = e.arg.form = OBJC_VAL_NONE;
    if (objc_add_evidence(s->a, &e)) { s->status = OBJC_CANNOT_MEASURE; return -1; }
    return 0;
}

/* A dispatch call with its receiver, selector and first-argument operands; `incoming` is the
 * predecessor path's last instruction for one path of a split call, else 0. */
static int add_dispatch(Slice *s, uint64_t addr, uint64_t target, const char *callee, const char *tail,
                        const ObjcValue *recv, const ObjcValue *sel, const ObjcValue *arg,
                        const ObjcCond *conds, size_t nconds, uint64_t incoming) {
    ObjcEvidence e;
    memset(&e, 0, sizeof e);
    memcpy(e.conds, conds, nconds * sizeof *conds); e.nconds = nconds;
    e.incoming = incoming;
    e.kind = OBJC_EV_DISPATCH_CALL; e.slice = s->slice; e.address = addr; e.target = target;
    e.name = (char *)callee; e.symbol = (char *)tail; e.function = (char *)s->cur_fn;
    e.receiver = *recv; e.sel = *sel; e.arg = *arg;
    if (objc_add_evidence(s->a, &e)) { s->status = OBJC_CANNOT_MEASURE; return -1; }
    return 0;
}

static int is_bridge_root(const Slice *s, uint64_t target) {
    size_t i;
    for (i = 0; i < s->a->n_bridge_roots; i++) if (s->a->bridge_roots[i] == target) return 1;
    return 0;
}

/* Whether the function at `fn` is an implementation whose argument 0 may be typed: one a method list of this slice
 * names, or a schema-2 group member's (self_callers). Its direct calls passing that argument are OBJC_EV_SELF_CALL. */
static int is_self_caller(const Slice *s, uint64_t fn) {
    size_t i;
    for (i = 0; i < s->nmret; i++) if (s->mret[i].imp == fn) return 1;
    for (i = 0; i < s->a->n_self_callers; i++) if (s->a->self_callers[i] == fn) return 1;
    return 0;
}

static int is_start(const Slice *s, uint64_t va) {
    size_t lo = 0, hi = s->nstarts;
    while (lo < hi) { size_t mid = lo + (hi - lo) / 2; if (s->starts[mid] < va) lo = mid + 1; else hi = mid; }
    return lo < s->nstarts && s->starts[lo] == va;
}

static int add_bridge_call(Slice *s, uint64_t addr, uint64_t target, const ObjcValue *recv) {
    ObjcEvidence e;
    memset(&e, 0, sizeof e);
    e.kind = OBJC_EV_BRIDGE_CALL; e.slice = s->slice; e.address = addr; e.target = target;
    e.function = (char *)s->cur_fn;
    e.receiver = *recv; e.sel.form = e.arg.form = OBJC_VAL_NONE;
    if (objc_add_evidence(s->a, &e)) { s->status = OBJC_CANNOT_MEASURE; return -1; }
    return 0;
}

/* ---- load commands, symbols, pointers --------------------------------------------------- */

typedef struct {
    Slice *s;
    const struct symtab_command *st;
    const struct dysymtab_command *dst;
    const struct dyld_info_command *di;
    const struct linkedit_data_command *dice;
    const char *id;                     /* LC_ID_DYLIB's name */
    const char *dylibs[256]; int ndylibs;
    int chained, bad;
} LcCtx;

static int lc_cb(const struct load_command *lc, void *ctx_) {
    LcCtx *c = ctx_;
    Slice *s = c->s;
    switch (lc->cmd) {
    case LC_SEGMENT_64: {
        const struct segment_command_64 *sg = (const void *)lc;
        const struct section_64 *x = (const void *)(sg + 1);
        uint32_t i;
        Sect *g = realloc(s->sects, (s->nsects + sg->nsects + 1) * sizeof *g);
        if (!g) { c->bad = 1; return 1; }
        s->sects = g;
        for (i = 0; i < sg->nsects; i++) {
            Sect *d = &s->sects[s->nsects++];
            d->addr = x[i].addr; d->size = x[i].size; d->off = x[i].offset; d->flags = x[i].flags;
            memcpy(d->seg, x[i].segname, 16); d->seg[16] = 0;
            memcpy(d->sect, x[i].sectname, 16); d->sect[16] = 0;
        }
        break;
    }
    case LC_SYMTAB: c->st = (const void *)lc; break;
    case LC_DYSYMTAB: c->dst = (const void *)lc; break;
    case LC_DYLD_INFO: case LC_DYLD_INFO_ONLY: c->di = (const void *)lc; break;
    case LC_DATA_IN_CODE: c->dice = (const void *)lc; break;
    case LC_DYLD_CHAINED_FIXUPS: c->chained = 1; break;
    case LC_ID_DYLIB: c->id = mo_lc_str_at(lc, ((const struct dylib_command *)(const void *)lc)->dylib.name.offset); break;
    case LC_LOAD_DYLIB: case LC_LOAD_WEAK_DYLIB: case LC_REEXPORT_DYLIB: case LC_LAZY_LOAD_DYLIB:
    case LC_LOAD_UPWARD_DYLIB: {
        const struct dylib_command *d = (const void *)lc;
        const char *name = mo_lc_str_at(lc, d->dylib.name.offset);
        const char *how = lc->cmd == LC_LOAD_DYLIB ? "load" : lc->cmd == LC_LOAD_WEAK_DYLIB ? "weak" :
                          lc->cmd == LC_REEXPORT_DYLIB ? "reexport" : lc->cmd == LC_LAZY_LOAD_DYLIB ? "lazy" : "upward";
        if (c->ndylibs < 256) c->dylibs[c->ndylibs++] = name;
        if (!s->quiet && objc_add_dylib(s->a, s->slice, name ? name : "", how)) { c->bad = 1; return 1; }
        break;
    }
    case LC_RPATH: {
        const struct rpath_command *r = (const void *)lc;
        const char *p = mo_lc_str_at(lc, r->path.offset);
        if (!s->quiet && objc_strv_push(&s->a->rpaths, &s->a->n_rpaths, p ? p : "")) { c->bad = 1; return 1; }
        break;
    }
    }
    return 0;
}

static const char *ordinal_dylib(const LcCtx *c, int ordinal) {
    return ordinal >= 1 && ordinal <= c->ndylibs ? c->dylibs[ordinal - 1] : NULL;
}
/* What an import binds to: its library's install name, or, for a special ordinal, a parenthesized
 * account of the lookup (never a path, so it never matches a load command). */
static const char *lib_of(const LcCtx *c, int ordinal) {
    const char *d = ordinal_dylib(c, ordinal);
    if (d) return d;
    if (ordinal == 0) return "(this image)";
    if (ordinal == -1 || ordinal == EXECUTABLE_ORDINAL) return "(the main executable)";
    if (ordinal == -2 || ordinal == DYNAMIC_LOOKUP_ORDINAL) return "(flat lookup)";
    return "(no library)";
}

typedef struct { Slice *s; LcCtx *c; size_t cap; int oom; } BindCtx;

/* A bind stream's ordinal (mo_bind_walk's MO_ORD_* for a special one) as lib_of reads it: the raw special values. */
static int raw_ordinal(int ordinal) {
    return ordinal == MO_ORD_SELF ? 0 : ordinal == MO_ORD_EXE ? -1 : ordinal == MO_ORD_FLAT ? -2 : ordinal;
}

static void bind_cb(const mo_bind_state *st, void *ctx_) {
    BindCtx *b = ctx_;
    Slice *s = b->s;
    uint64_t seg_va, k;
    if (b->oom || !st->symbol || st->seg < 0 || st->seg >= s->res.nsegs || st->count > MRB_MAX_SLOTS) return;
    seg_va = s->res.segs[st->seg].vmaddr;
    for (k = 0; k < (st->count ? st->count : 1); k++) {
        Ptr *p;
        if (s->nbinds == b->cap) {
            Ptr *g = realloc(s->binds, (b->cap = b->cap ? b->cap * 2 : 1024) * sizeof *g);
            if (!g) { b->oom = 1; return; }
            s->binds = g;
        }
        p = &s->binds[s->nbinds];
        p->seq = s->nbinds++;
        p->addr = seg_va + st->offset + k * (8 + st->skip);
        p->name = st->symbol;
        p->role = role_of(st->symbol, ordinal_dylib(b->c, st->ordinal));
        p->lib = lib_of(b->c, raw_ordinal(st->ordinal));
    }
}

static int load_tables(Slice *s, LcCtx *c) {
    size_t i, cap = 0;
    char why[200] = "";
    mi_each_lc(&s->im, lc_cb, c);
    if (c->bad) return fail(s, "out-of-memory", 0, "%s", "sections");
    if (c->chained) return fail(s, "unsupported-chained-fixups", 0, "%s", "LC_DYLD_CHAINED_FIXUPS");
    if (mml_resolver_open(&s->im, &s->res, why, sizeof why) != MML_OK)
        return fail(s, "malformed-macho", 0, "%s", why);
    s->res_open = 1;
    if (!c->st) return fail(s, "no-symbol-table", 0, "%s", "LC_SYMTAB absent");
    if (!mo_fits(c->st->symoff, (uint64_t)c->st->nsyms * sizeof(struct nlist_64), s->im.size) ||
        !mo_fits(c->st->stroff, c->st->strsize, s->im.size))
        return fail(s, "malformed-macho", 0, "%s", "symbol table outside the file");
    s->nl = (struct nlist_64 *)(s->im.buf + c->st->symoff);
    s->nsyms = c->st->nsyms;
    s->strtab = (const char *)s->im.buf + c->st->stroff;
    s->strsize = c->st->strsize;
    if (s->strsize == 0 || s->strtab[s->strsize - 1] != 0)
        return fail(s, "malformed-macho", 0, "%s", "string table is not NUL-terminated");
    if (!(s->syms = malloc((s->nsyms + 1) * sizeof *s->syms))) return fail(s, "out-of-memory", 0, "%s", "symbols");
    for (i = 0; i < s->nsyms; i++) {
        const struct nlist_64 *n = &s->nl[i];
        if (n->n_type & N_STAB || (n->n_type & N_TYPE) != N_SECT) continue;
        if (n->n_un.n_strx >= s->strsize) return fail(s, "malformed-macho", 0, "%s", "symbol name outside string table");
        s->syms[s->nsym].addr = n->n_value;
        s->syms[s->nsym].name = s->strtab + n->n_un.n_strx;
        s->nsym++;
    }
    qsort(s->syms, s->nsym, sizeof *s->syms, cmp_sym);

    /* Stubs, GOT and lazy pointers through the indirect symbol table. */
    if (c->dst) {
        const uint32_t *ind;
        if (!mo_fits(c->dst->indirectsymoff, (uint64_t)c->dst->nindirectsyms * 4, s->im.size))
            return fail(s, "malformed-macho", 0, "%s", "indirect symbol table outside the file");
        ind = (const uint32_t *)(s->im.buf + c->dst->indirectsymoff);
        for (i = 0; i < s->nsects; i++) {
            const Sect *x = &s->sects[i];
            uint8_t type = x->flags & SECTION_TYPE;
            uint64_t stride, n, k;
            uint32_t first;
            if (type == S_SYMBOL_STUBS) {
                const struct section_64 *raw = mi_find_section(&s->im, x->seg, x->sect);
                stride = raw ? raw->reserved2 : 0;
                first = raw ? raw->reserved1 : 0;
                if (!stride) return fail(s, "malformed-macho", x->addr, "%s", "stub section without stub size");
            } else if (type == S_NON_LAZY_SYMBOL_POINTERS || type == S_LAZY_SYMBOL_POINTERS) {
                const struct section_64 *raw = mi_find_section(&s->im, x->seg, x->sect);
                stride = 8; first = raw ? raw->reserved1 : 0;
            } else continue;
            n = x->size / stride;
            for (k = 0; k < n; k++) {
                uint32_t idx;
                const char *name; int ord;
                Ptr *p;
                if (first + k >= c->dst->nindirectsyms)
                    return fail(s, "malformed-macho", x->addr, "%s", "indirect index past table");
                idx = ind[first + k];
                if (idx & (INDIRECT_SYMBOL_LOCAL | INDIRECT_SYMBOL_ABS)) continue;
                if (idx >= s->nsyms || s->nl[idx].n_un.n_strx >= s->strsize)
                    return fail(s, "malformed-macho", x->addr, "%s", "indirect symbol out of range");
                name = s->strtab + s->nl[idx].n_un.n_strx;
                ord = GET_LIBRARY_ORDINAL(s->nl[idx].n_desc);
                if (s->nptrs == cap) {
                    Ptr *g = realloc(s->ptrs, (cap = cap ? cap * 2 : 256) * sizeof *g);
                    if (!g) return fail(s, "out-of-memory", 0, "%s", "stubs");
                    s->ptrs = g;
                }
                p = &s->ptrs[s->nptrs];
                p->seq = s->nptrs++;
                p->addr = x->addr + k * stride; p->name = name;
                p->role = role_of(name, ordinal_dylib(c, ord));
                p->lib = lib_of(c, ord);
            }
        }
        qsort(s->ptrs, s->nptrs, sizeof *s->ptrs, cmp_ptr);
    }

    /* Data slots bound to symbols: external class references, among others. */
    if (c->di) {
        BindCtx b;
        size_t nbound, out;
        b.s = s; b.c = c; b.cap = 0; b.oom = 0;
        if (c->di->bind_size && (!mo_fits(c->di->bind_off, c->di->bind_size, s->im.size) ||
             mo_bind_observe(s->im.buf + c->di->bind_off, c->di->bind_size, "bind", bind_cb, &b)))
            return fail(s, "malformed-macho", 0, "%s", "bind stream does not decode");
        nbound = s->nbinds;
        if (c->di->weak_bind_size && (!mo_fits(c->di->weak_bind_off, c->di->weak_bind_size, s->im.size) ||
             mo_bind_observe(s->im.buf + c->di->weak_bind_off, c->di->weak_bind_size, "weak bind", bind_cb, &b)))
            return fail(s, "malformed-macho", 0, "%s", "bind stream does not decode");
        if (b.oom) return fail(s, "out-of-memory", 0, "%s", "binds");
        qsort(s->binds, s->nbinds, sizeof *s->binds, cmp_ptr);
        /* A weak bind names no library; on a slot something already binds, it only adds coalescing. */
        for (i = out = 0; i < s->nbinds; i++)
            if (s->binds[i].seq < nbound || !out || s->binds[out - 1].addr != s->binds[i].addr)
                s->binds[out++] = s->binds[i];
        s->nbinds = out;
    }

    if (c->dice && c->dice->datasize) {
        const struct data_in_code_entry *d;
        uint64_t text_va = 0, text_off = 0;
        const struct segment_command_64 *t = mi_find_segment(&s->im, "__TEXT");
        if (!t || !mo_fits(c->dice->dataoff, c->dice->datasize, s->im.size))
            return fail(s, "malformed-macho", 0, "%s", "LC_DATA_IN_CODE outside the file");
        text_va = t->vmaddr; text_off = t->fileoff;
        d = (const void *)(s->im.buf + c->dice->dataoff);
        s->ndice = c->dice->datasize / sizeof *d;
        if (!(s->dice = malloc((s->ndice + 1) * sizeof *s->dice))) return fail(s, "out-of-memory", 0, "%s", "dice");
        for (i = 0; i < s->ndice; i++) {
            s->dice[i].lo = text_va + (d[i].offset - text_off);
            s->dice[i].hi = s->dice[i].lo + d[i].length;
        }
        qsort(s->dice, s->ndice, sizeof *s->dice, cmp_u64);
    }

    /* Function starts: decoded by the resolver; else every instruction section starts one. */
    {
        size_t n = s->res.nstarts > 0 ? (size_t)s->res.nstarts : 0;
        if (!(s->starts = malloc((n + s->nsects + 1) * sizeof *s->starts))) return fail(s, "out-of-memory", 0, "%s", "starts");
        if (n) memcpy(s->starts, s->res.starts, n * sizeof *s->starts);
        for (i = 0; i < s->nsects; i++)
            if (s->sects[i].flags & (S_ATTR_PURE_INSTRUCTIONS | S_ATTR_SOME_INSTRUCTIONS))
                s->starts[n++] = s->sects[i].addr;
        qsort(s->starts, n, sizeof *s->starts, cmp_u64);
        s->nstarts = 0;
        for (i = 0; i < n; i++)
            if (!s->nstarts || s->starts[s->nstarts - 1] != s->starts[i]) s->starts[s->nstarts++] = s->starts[i];
    }

    if (s->res.nstarts > 0) {
        size_t n = (size_t)s->res.nstarts;
        if (!(s->fstarts = malloc(n * sizeof *s->fstarts))) return fail(s, "out-of-memory", 0, "%s", "function starts");
        memcpy(s->fstarts, s->res.starts, n * sizeof *s->fstarts);
        qsort(s->fstarts, n, sizeof *s->fstarts, cmp_u64);
        for (i = 0; i < n; i++)
            if (!s->nfstarts || s->fstarts[s->nfstarts - 1] != s->fstarts[i]) s->fstarts[s->nfstarts++] = s->fstarts[i];
    }

    /* objc2 caches and fetch functions, by symbol. */
    {
        size_t capc = 0;
        for (i = 0; i < s->nsym; i++) {
            const char *nm = s->syms[i].name;
            int k;
            if (nm[0] != '_' || nm[1] != '_' || nm[2] != 'R') continue;
            if ((k = objc_binding_cache_kind(nm))) {
                if (s->ncaches == capc) {
                    Cache *g = realloc(s->caches, (capc = capc ? capc * 2 : 64) * sizeof *g);
                    if (!g) return fail(s, "out-of-memory", 0, "%s", "caches");
                    s->caches = g;
                }
                memset(&s->caches[s->ncaches], 0, sizeof *s->caches);
                s->caches[s->ncaches].addr = s->syms[i].addr;
                s->caches[s->ncaches].symbol = nm;
                s->caches[s->ncaches].kind = k;
                s->ncaches++;
            } else if (strstr(nm, "5fetch") || strstr(nm, "18register_unchecked") || strstr(nm, "8from_str")) {
                ObjcFetchForm f = objc_binding_fetch_form(nm);
                uint64_t ad = s->syms[i].addr;
                if (f == OBJC_FETCH_SEL && s->nfetch_sel < 8) s->fetch_sel[s->nfetch_sel++] = ad;
                if (f == OBJC_FETCH_CLASS && s->nfetch_class < 8) s->fetch_class[s->nfetch_class++] = ad;
                if (f == OBJC_WRAP_SEL_CSTR && s->nwrap_sel < 8) s->wrap_sel[s->nwrap_sel++] = ad;
                if (f == OBJC_WRAP_NSSTRING && s->nwrap_nsstr < 8) s->wrap_nsstr[s->nwrap_nsstr++] = ad;
            }
        }
        qsort(s->caches, s->ncaches, sizeof *s->caches, cmp_cache);
        for (i = 1; i < s->ncaches; i++)
            if (s->caches[i].addr == s->caches[i - 1].addr)
                return fail(s, "cache-alias", s->caches[i].addr, "%s", s->caches[i].symbol);
    }
    return s->status;
}

/* ---- conventional Objective-C metadata -------------------------------------------------- */

static const char *bound_name(const Slice *s, uint64_t slot) {
    const Ptr *p = find_ptr(s->binds, s->nbinds, slot);
    return p ? p->name : NULL;
}
static const char *bound_lib(const Slice *s, uint64_t slot) {
    const Ptr *p = find_ptr(s->binds, s->nbinds, slot);
    return p ? p->lib : NULL;
}
/* The library the last evidence record's reference at slot binds, as ObjcEvidence.bound. */
static int note_bound(Slice *s, uint64_t slot) {
    const char *lib = bound_lib(s, slot);
    if (lib && objc_set_string(&s->a->evidence[s->a->n_evidence - 1].bound, lib)) return fail(s, "out-of-memory", slot, "%s", "bound");
    return 0;
}

/* The class name a class_t at va carries (through class_ro_t), or NULL. */
static int class_name(const Slice *s, uint64_t cls, char *out, size_t outsz) {
    uint64_t data, name;
    if (read64(s, cls + 32, &data)) return -1;
    data &= 0x00007ffffffffff8ULL;
    if (read64(s, data + 24, &name)) return -1;
    return literal_at(s, name, out, outsz);
}

/* A class of the image itself is a metaclass when its read-only data's flags carry RO_META; -1 when unreadable. */
static int is_metaclass(const Slice *s, uint64_t cls) {
    uint64_t data;
    const uint8_t *p;
    uint32_t flags;
    if (read64(s, cls + 32, &data) || !(p = bytes_at(s, data & 0x00007ffffffffff8ULL, 4))) return -1;
    memcpy(&flags, p, 4);
    return (int)(flags & 1);
}

/* A class reference: a bound "_OBJC_CLASS_$_Name" / "_OBJC_METACLASS_$_Name", or a local class. */
static int class_ref_name(const Slice *s, uint64_t slot, char *out, size_t outsz, int *meta) {
    const char *b = bound_name(s, slot);
    uint64_t v;
    *meta = 0;
    if (b) {
        if (!strncmp(b, "_OBJC_CLASS_$_", 14)) { snprintf(out, outsz, "%s", b + 14); return 0; }
        if (!strncmp(b, "_OBJC_METACLASS_$_", 18)) { *meta = 1; snprintf(out, outsz, "%s", b + 18); return 0; }
        return -1;
    }
    if (read64(s, slot, &v) || !v) return -1;
    if ((*meta = is_metaclass(s, v)) < 0) { *meta = 0; return -1; }
    return class_name(s, v, out, outsz);
}

typedef struct { uint64_t slot, def; char owner[MAX_LITERAL]; const char *kind; char category[MAX_LITERAL]; } ListOwner;

static int metadata(Slice *s) {
    size_t i, j;
    char name[MAX_LITERAL], other[MAX_LITERAL], sel[MAX_LITERAL], types[MAX_LITERAL];
    mml_walk w;
    ListOwner *own = NULL; size_t nown = 0, capown = 0;
    int rc, meta;

    for (i = 0; i < s->nsects; i++) {
        const Sect *x = &s->sects[i];
        int classlist = !strcmp(x->sect, "__objc_classlist") || !strcmp(x->sect, "__objc_nlclslist");
        int catlist = !strcmp(x->sect, "__objc_catlist") || !strcmp(x->sect, "__objc_nlcatlist");
        int selrefs = !strcmp(x->sect, "__objc_selrefs");
        int classrefs = !strcmp(x->sect, "__objc_classrefs") || !strcmp(x->sect, "__objc_superrefs");
        uint64_t k;
        if (!strncmp(x->sect, "__objc_", 7) && strcmp(x->seg, "__DATA") && strcmp(x->seg, "__DATA_CONST") &&
            strcmp(x->seg, "__TEXT"))
            return fail(s, "unsupported-objc-metadata", x->addr, "objc section in segment %s", x->seg);
        if (!strcmp(x->sect, "__objc_imageinfo") && x->size >= 8) {
            const uint8_t *p = bytes_at(s, x->addr, 8);
            uint32_t flags;
            if (!p) return fail(s, "malformed-macho", x->addr, "%s", "__objc_imageinfo");
            memcpy(&flags, p + 4, 4);
            if (flags & 1) return fail(s, "unsupported-objc-metadata", x->addr, "%s", "fix-and-continue image");
        }
        if (!(classlist || catlist || selrefs || classrefs)) continue;
        if (x->size % 8) return fail(s, "malformed-objc-metadata", x->addr, "%s", x->sect);
        for (k = 0; k < x->size; k += 8) {
            uint64_t slot = x->addr + k, v;
            if (read64(s, slot, &v)) return fail(s, "malformed-objc-metadata", slot, "%s", x->sect);
            if (selrefs) {
                if (literal_at(s, v, sel, sizeof sel))
                    return fail(s, "malformed-objc-metadata", slot, "%s", "selector reference without a name");
                if (add_ev(s, OBJC_EV_SELREF, slot, 0, NULL, NULL, sel, NULL, NULL)) return s->status;
            } else if (classrefs) {
                if (class_ref_name(s, slot, name, sizeof name, &meta))
                    return fail(s, "malformed-objc-metadata", slot, "%s", "class reference without a class");
                if (add_ev(s, OBJC_EV_CLASSREF, slot, 0, NULL, meta ? "+" : "-", NULL, name, NULL) || note_bound(s, slot)) return s->status;
            } else if (classlist) {
                uint64_t data, ro, isa, super;
                const char *sup = NULL, *rootness = NULL;
                if (class_name(s, v, name, sizeof name))
                    return fail(s, "malformed-objc-metadata", slot, "%s", "class without a name");
                if (bound_name(s, v + 8)) {
                    const char *b = bound_name(s, v + 8);
                    sup = !strncmp(b, "_OBJC_CLASS_$_", 14) ? b + 14 : NULL;
                    if (!sup) rootness = "unmeasured";
                } else if (read64(s, v + 8, &super)) rootness = "unmeasured";
                else if (!super) rootness = "root";
                else if (!class_name(s, super, other, sizeof other)) sup = other;
                else rootness = "unmeasured";
                if (add_ev(s, OBJC_EV_CLASS_DEF, v, 0, sup, NULL, NULL, name, rootness) || note_bound(s, v + 8)) return s->status;
                if (read64(s, v + 32, &data)) return fail(s, "malformed-objc-metadata", v, "%s", "class data");
                ro = data & 0x00007ffffffffff8ULL;
                if (nown + 2 > capown) {
                    ListOwner *g = realloc(own, (capown = capown ? capown * 2 : 64) * sizeof *g);
                    if (!g) { free(own); return fail(s, "out-of-memory", 0, "%s", "owners"); }
                    own = g;
                }
                own[nown].slot = ro + 32; own[nown].def = v; snprintf(own[nown].owner, MAX_LITERAL, "%s", name);
                own[nown].kind = "-"; own[nown].category[0] = 0; nown++;
                if (!read64(s, v, &isa) && isa && !read64(s, isa + 32, &data)) {
                    own[nown].slot = (data & 0x00007ffffffffff8ULL) + 32; own[nown].def = v;
                    snprintf(own[nown].owner, MAX_LITERAL, "%s", name);
                    own[nown].kind = "+"; own[nown].category[0] = 0; nown++;
                }
            } else {
                uint64_t nm;
                if (read64(s, v, &nm) || literal_at(s, nm, other, sizeof other))
                    return fail(s, "malformed-objc-metadata", v, "%s", "category without a name");
                if (class_ref_name(s, v + 8, name, sizeof name, &meta))
                    return fail(s, "malformed-objc-metadata", v, "%s", "category without a target class");
                if (add_ev(s, OBJC_EV_CATEGORY_DEF, v, 0, name, NULL, NULL, other, NULL) || note_bound(s, v + 8)) return s->status;
                if (nown + 2 > capown) {
                    ListOwner *g = realloc(own, (capown = capown ? capown * 2 : 64) * sizeof *g);
                    if (!g) { free(own); return fail(s, "out-of-memory", 0, "%s", "owners"); }
                    own = g;
                }
                for (j = 0; j < 2; j++) {
                    own[nown].slot = v + (j ? 24 : 16); own[nown].def = v;
                    snprintf(own[nown].owner, MAX_LITERAL, "%s", name);
                    own[nown].kind = j ? "+" : "-";
                    snprintf(own[nown].category, MAX_LITERAL, "%s", other);
                    nown++;
                }
            }
        }
    }

    /* Methods through Drydock's walker; each list is attributed by the slot that names it. */
    memset(&w, 0, sizeof w);
    if ((rc = mml_walk_image(&s->im, &w)) != MML_OK) {
        free(own);
        return fail(s, rc == MML_CHAINED ? "unsupported-chained-fixups" : "malformed-objc-metadata", 0,
                    "%s", w.why);
    }
    for (i = 0; i < w.n; i++) {
        const mml_ref *r = &w.refs[i];
        const ListOwner *o = NULL;
        uint32_t e;
        char why[160];
        if (r->owner == MML_PROTOCOL) continue;   /* declarations, not implementations */
        for (j = 0; j < nown; j++) {
            const uint8_t *p = bytes_at(s, own[j].slot, 8);
            if (p && (uint64_t)(p - s->im.buf) == r->slot_off) { o = &own[j]; break; }
        }
        if (!o) { free(own); mml_walk_free(&w); return fail(s, "malformed-objc-metadata", r->list_va, "%s", "method list without an owner"); }
        for (e = 0; e < r->count; e++) {
            mml_entry me;
            if (mml_entry_at(&s->res, r, e, &me, why, sizeof why) != MML_OK ||
                literal_at(s, me.name, sel, sizeof sel)) {
                free(own); mml_walk_free(&w);
                return fail(s, "malformed-objc-metadata", r->list_va, "%s", "method entry");
            }
            /* The method's type encoding, when it reads as a literal; NULL leaves its selector unbounded. */
            if (add_method(s, o->def, r->list_va, me.imp, o->owner, o->kind, sel, o->category[0] ? o->category : NULL,
                           literal_at(s, me.types, types, sizeof types) ? NULL : types)) {
                free(own); mml_walk_free(&w); return s->status;
            }
        }
    }
    free(own);
    mml_walk_free(&w);
    return s->status;
}

/* ---- machine code ----------------------------------------------------------------------- */

typedef ObjcIns Ins;

static int may_write(const Ins *x, int r) { int known = 1; return objc_x86_may_write(x, r, &known); }

/* 0 when may_write's answer for x is a guess (its "writes" is not a classification). */
static int may_write_known(const Ins *x) { int known = 1; objc_x86_may_write(x, 0, &known); return known; }


/* Per-function value propagation over the CFG that direct branches describe. A block nothing
 * branches to directly and nothing falls into (a switch case, say) starts with every register
 * and frame slot unknown; calls clobber the caller-saved registers; any instruction this module
 * cannot prove leaves a register alone makes it unknown; a direct branch into the middle of an
 * instruction abandons the function.
 *
 * Values: an address loaded by `lea reg, [rip+X]` (CONST, def = the lea), a small immediate
 * (IMM), the result of a recognised literal producer (SELLIT/CLASSLIT: va = the name's address),
 * NSString::from_str(literal, len) (NSSTR: va = bytes, def = len) and NSSelectorFromString of
 * that (SELNS), an objc entry point loaded from its GOT slot (ENTRY: va = the slot, def = the
 * load), the content of an objc2 cache static -- loaded, or returned by its fetch (CACHEVAL:
 * va = the static) -- or of a selector/class reference slot (SELREFV/CLASSREFV: va = the slot),
 * the return value of a dispatch call (SEND: va = the call site; the retain/autorelease entry
 * points return their argument unchanged), and the function's incoming argument registers (ARG:
 * va = 0 for rdi .. 5 for r9) in its entry block.
 *
 * Frame slots: in a function with a conventional frame (`push rbp; mov rbp, rsp`, rbp written
 * nowhere else but its restore; a bit test writes no register), the 8-byte slots `mov [rbp+d], r64` stores to also carry values,
 * as do those `mov [r+e], r64` stores to through a register a `lea r, [rbp+d]` set (slot d+e: clang at -Os builds an
 * objc_super so). A write through a register holding a known frame address is a write to [rbp+d+e], and nowhere else.
 * Any other write whose memory operand is [rbp+d] kills the slots its store width reaches (64
 * bytes when the form is not known); a write
 * through rsp, or a string store, kills every slot. A frame address that escapes -- `lea r,
 * [rbp+d]` -- makes every slot at or above the lowest such d "exposed": every call and every
 * write through any other register kills the exposed slots. Stated limit, not a proof:
 * code holding a frame address is assumed never to write below it, as compiled Rust and C index
 * from an object's base upward; an address formed from rsp or copied from rbp/rsp exposes all.
 * A write through rbp with an index register kills every slot.
 *
 * Bounded frames (frame_scan): Apple clang 21 at -Os spills a for-in loop body's selector
 * references to slots before the loop and reloads each for its send, while the loop passes an
 * NSFastEnumerationState and an object buffer on the frame to countByEnumeratingWithState:
 * objects:count:. When some path spills a selector reference, a first solution finds every place
 * a frame address (a lea of [rbp+d], tracked as RS_FRAME and by `mf` on some path) is used. Bounded
 * uses: a base at a constant offset, a register copy, or the state (rdx, 64 bytes) and buffer (rcx,
 * 8 x the immediate count in r8) of an objc_msgSend of exactly that selector -- the NSFastEnumeration
 * contract says the callee writes those extents and nothing else of the caller's frame. The
 * selector is a selector reference, or an objc2 CACHED_SEL this function fetches with that literal;
 * a function with such a call is bounded even when it spills no selector reference. So is one passing a frame address
 * only as the objc_super of objc_msgSendSuper or objc_msgSendSuper2, which reads that structure and writes nothing of
 * the caller's frame (the Objective-C runtime's contract). A struct-returning send (objc_msgSend_stret and its super
 * forms) bounds its result address, in rdi, to the largest result every declaration and implementation of its
 * selector returns in memory (objc_selector_result_bound): a method writes its own result and nothing else of the
 * caller's frame. Any other
 * use (frame_scan's list) is unbounded. A frame address given to another callee is bounded below:
 * by the stated limit above, the callee writes at or above the lowest address it was given, never
 * below. Every other unbounded use (stored, combined, derived, returned, made from rsp) reaches
 * anywhere. A second solution then keeps a slot holding a selector reference across calls and
 * other writes when no escaped extent covers it and it lies wholly below every frame address an
 * unbounded escape behind it on any path may reach. A write through a
 * frame address at a known offset, and a stack-argument write through rsp when the prologue fixes
 * rsp's offset from rbp and only epilogues move it, kill only the slots they reach. So a reload
 * gives the selector exactly when the one store reaching it on every path is still intact; another
 * value on some path, a write that reaches the slot, the slot's own address or one below it
 * escaping, or an unbounded escape that may reach anywhere leaves it unknown. A slot holding any
 * other value is kept the same way. */
enum { RS_UNDEF, RS_CONST, RS_IMM, RS_SELLIT, RS_CLASSLIT, RS_NSSTR, RS_ENTRY, RS_CACHEVAL, RS_SELREFV,
       RS_CLASSREFV, RS_SELNS, RS_SEND, RS_ARG, RS_BOOL, RS_FRAME, RS_UNKNOWN };
#define NSLOT 48
#define NEXT 32
#define NVAL (16 + NSLOT)
#define LO_NONE INT32_MAX
#define LO_ALL INT32_MIN
/* Path conditions (report.h ObjcCond): `p` holds what is known about earlier BOOL dispatch results
 * on every path here, each with the receiver value (kind sk, va sva) that dispatch was sent to;
 * lsite/lk/lva remember the last dispatch call and its receiver, so the `test al, al` that ends a
 * block can be tied to it. A dispatch at a site retires every condition about that site and
 * every condition whose receiver was that site's result: the value it named is gone. */
typedef struct { uint64_t site, sva; uint8_t val, sk; } Pred;
#define NPRED OBJC_MAX_CONDS
typedef struct {
    uint64_t va[NVAL], def[NVAL]; uint8_t k[NVAL]; int32_t lo; uint8_t reached;
    uint16_t me;                     /* registers that may hold a GOT-loaded objc entry point */
    uint16_t mf;                     /* registers that may hold a frame address (RS_FRAME on some path) */
    int32_t wlo;                     /* the lowest frame offset an unbounded escape on some path here may
                                      * reach: LO_NONE none, LO_ALL any (frame_scan) */
    uint64_t ms;                     /* slots that may hold a GOT-loaded objc entry point (bit i: slot[i]) */
    Pred p[NPRED]; uint8_t np;
    struct { uint64_t site, va; uint8_t k; } ls[4];   /* recent dispatches and their receivers */
} RS;
typedef struct {
    int built, ok;
    size_t n, nb;
    size_t *blk, *bstart;
    RS *in;
    int frame;                       /* conventional rbp frame: slots are tracked */
    int32_t slot[NSLOT]; size_t nslot;
    int bounded;                     /* selector slots outside the escaped extents survive (frame_scan) */
    int rsp_fixed; int64_t rsp_off;  /* rsp == rbp + rsp_off everywhere but in the epilogues */
    int64_t ext[NEXT][2]; size_t next;   /* frame extents escaped under the enumeration contract */
    struct Wild { uint64_t ip; int32_t lo; } *wild; size_t nwild, capwild;   /* instructions that escape a frame
                                      * address otherwise, and the lowest offset each may reach (LO_ALL: any) */
    struct CallSite { uint64_t lo, hi, pad; } *cs; size_t ncs;   /* LSDA ranges that land (lsda_sites) */
    uint8_t *lpad;                   /* per block: an LSDA landing pad */
    uint8_t *plain;                  /* per block: entered only by the direct edges block_edges gives */
    uint8_t *seed;                   /* per block: nothing reaches it directly; it starts unknown (flow_build) */
    int ijump;                       /* the function has an indirect jump that may be a jump table */
} Flow;

static void rs_all(RS *r, int k, int32_t lo) {
    int i;
    for (i = 0; i < NVAL; i++) { r->k[i] = (uint8_t)k; r->va[i] = r->def[i] = 0; }
    r->lo = lo; r->reached = k != RS_UNDEF;
    r->np = 0; memset(r->ls, 0, sizeof r->ls); r->me = 0; r->mf = 0; r->wlo = LO_NONE; r->ms = 0;
}

static int pred_eq(const Pred *x, const Pred *y) {
    return x->site == y->site && x->val == y->val && x->sk == y->sk && x->sva == y->sva;
}

/* Adds a condition, dropping the oldest when full: fewer conditions only means fewer claims. */
static void pred_add(RS *r, uint64_t site, int val, uint8_t sk, uint64_t sva) {
    Pred q;
    int i;
    q.site = site; q.val = (uint8_t)val; q.sk = sk; q.sva = sva;
    for (i = 0; i < r->np; i++) if (pred_eq(&r->p[i], &q)) return;
    if (r->np == NPRED) { memmove(r->p, r->p + 1, (NPRED - 1) * sizeof *r->p); r->np--; }
    r->p[r->np++] = q;
}

/* A dispatch at `site` ran: conditions about it, or about a receiver it produced, are stale. */
static void pred_retire(RS *r, uint64_t site) {
    int i, j = 0;
    for (i = 0; i < r->np; i++)
        if (!(r->p[i].site == site || (r->p[i].sk == RS_SEND && r->p[i].sva == site))) r->p[j++] = r->p[i];
    r->np = (uint8_t)j;
}

/* Kinds whose identity is va alone; def only remembers one producing instruction. */
static int def_free(int k) {
    return k == RS_CONST || k == RS_ENTRY || k == RS_CACHEVAL || k == RS_SELREFV || k == RS_CLASSREFV ||
           k == RS_SEND || k == RS_ARG || k == RS_BOOL || k == RS_FRAME;
}

static int rs_meet(RS *into, const RS *from) {
    int i, changed = 0;
    if (!from->reached) return 0;
    if (!into->reached) { *into = *from; return 1; }
    for (i = 0; i < NVAL; i++) {
        if (from->k[i] == RS_UNDEF || into->k[i] == RS_UNKNOWN) continue;
        if (into->k[i] == RS_UNDEF) { into->k[i] = from->k[i]; into->va[i] = from->va[i]; into->def[i] = from->def[i]; changed = 1; }
        else if (from->k[i] != into->k[i] || from->va[i] != into->va[i] ||
                 (!def_free(into->k[i]) && from->def[i] != into->def[i])) { into->k[i] = RS_UNKNOWN; changed = 1; }
        else if (from->def[i] != into->def[i] && into->def[i]) { into->def[i] = 0; changed = 1; }
    }
    if (from->lo < into->lo) { into->lo = from->lo; changed = 1; }
    if ((into->me | from->me) != into->me) { into->me |= from->me; changed = 1; }
    if ((into->mf | from->mf) != into->mf) { into->mf |= from->mf; changed = 1; }
    if (from->wlo < into->wlo) { into->wlo = from->wlo; changed = 1; }
    if ((into->ms | from->ms) != into->ms) { into->ms |= from->ms; changed = 1; }
    {   /* keep only the conditions both carry */
        int a, b, j = 0;
        for (a = 0; a < into->np; a++) {
            for (b = 0; b < from->np && !pred_eq(&into->p[a], &from->p[b]); b++) ;
            if (b < from->np) into->p[j++] = into->p[a];
        }
        if (j != into->np) { into->np = (uint8_t)j; changed = 1; }
    }
    {   /* keep only the recent dispatches both agree on */
        int a;
        for (a = 0; a < 4; a++)
            if (into->ls[a].site != from->ls[a].site || into->ls[a].k != from->ls[a].k || into->ls[a].va != from->ls[a].va)
                into->ls[a].site = 0;
    }
    return changed;
}

static void dispatch_regs(const char *callee, int *recv, int *sel, int *arg);

/* What a direct call's target is, for value tracking: 1 selector-from-C-string producer,
 * 2 class-from-C-string producer, 3 NSString::from_str, 0 anything else. */
static int call_kind(const Slice *s, uint64_t target) {
    const Ptr *p;
    size_t i;
    for (i = 0; i < s->nwrap_sel; i++) if (s->wrap_sel[i] == target) return 1;
    for (i = 0; i < s->nwrap_nsstr; i++) if (s->wrap_nsstr[i] == target) return 3;
    p = find_ptr(s->ptrs, s->nptrs, target);
    if (p && p->role == IMP_SEL_PRODUCER) return 1;
    if (p && p->role == IMP_CLASS_PRODUCER) return 2;
    return 0;
}

static const Cache *cache_at(const Slice *s, uint64_t addr) {
    size_t lo = 0, hi = s->ncaches;
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        if (s->caches[mid].addr == addr) return &s->caches[mid];
        if (s->caches[mid].addr < addr) lo = mid + 1; else hi = mid;
    }
    return NULL;
}

/* A memory operand [rbp + disp] with no index, in a conventional frame. */
static int frame_operand(const Flow *f, const Ins *x) {
    if (!f->frame || !x->modrm || x->mod == 3 || x->riprel) return 0;
    if (!x->sib) return x->rm == 5;
    return x->sibbase == 5 && x->sibindex == -1;
}

/* The base register of a memory operand addressing base + disp with no index -- with no SIB byte, or a
 * SIB byte naming no index, which an r12 or rsp base always takes -- or -1. */
static int base_disp_reg(const Ins *x) {
    if (!x->modrm || x->mod == 3 || x->riprel) return -1;
    return !x->sib ? x->rm : x->sibindex < 0 ? x->sibbase : -1;
}

static int slot_of(const Flow *f, int64_t d) {
    size_t i;
    for (i = 0; i < f->nslot; i++) if (f->slot[i] == d) return (int)i;
    return -1;
}

static void kill_range(const Flow *f, RS *r, int64_t lo, int64_t hi, int keep) {
    size_t i;
    for (i = 0; i < f->nslot; i++)
        if ((int)i != keep && f->slot[i] + 8 > lo && f->slot[i] < hi) r->k[16 + i] = RS_UNKNOWN;
}
/* A bounded frame's kept slot: one no escaped extent reaches, wholly below every frame address an
 * unbounded escape behind it on any path may have passed on. What reaches only the extents leaves it alone. */
static int sel_kept(const Flow *f, const RS *r, size_t i) {
    size_t e;
    if (!f->bounded || (int64_t)f->slot[i] + 8 > (int64_t)r->wlo) return 0;
    for (e = 0; e < f->next; e++) if (f->slot[i] + 8 > f->ext[e][0] && f->slot[i] < f->ext[e][1]) return 0;
    return 1;
}
static void kill_exposed(const Flow *f, RS *r) {
    size_t i;
    for (i = 0; i < f->nslot; i++) if (f->slot[i] >= r->lo && !sel_kept(f, r, i)) r->k[16 + i] = RS_UNKNOWN;
}
/* A write known to reach only [lo, hi) of the frame: kept selector slots die only where it
 * overlaps them; every other slot as before, all of them (every) or the exposed ones. */
static void kill_write(const Flow *f, RS *r, int64_t lo, int64_t hi, int every) {
    size_t i;
    for (i = 0; i < f->nslot; i++) {
        int hit = f->slot[i] + 8 > lo && f->slot[i] < hi;
        if (sel_kept(f, r, i) ? hit : (every || hit || f->slot[i] >= r->lo)) r->k[16 + i] = RS_UNKNOWN;
    }
}
/* The lowest frame offset the unbounded escape at ip may reach, or LO_NONE when ip is none. */
static int32_t wild_at(const Flow *f, uint64_t ip) {
    size_t lo = 0, hi = f->nwild;
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        if (f->wild[mid].ip == ip) return f->wild[mid].lo;
        if (f->wild[mid].ip < ip) lo = mid + 1; else hi = mid;
    }
    return LO_NONE;
}

/* Whether an instruction with a memory operand only reads it (or does not access it at all). */
static int mem_read_only(const Ins *x) {
    int op = x->op, reg = x->reg & 7;
    if (x->map == 0) {
        if (op <= 0x3F && (op & 7) <= 5 && ((op & 7) == 2 || (op & 7) == 3)) return 1;   /* op r, r/m */
        if (op >= 0x38 && op <= 0x3B) return 1;                                         /* cmp */
        switch (op) {
        case 0x8A: case 0x8B: case 0x8D: case 0x63: case 0x69: case 0x6B: case 0x84: case 0x85: return 1;
        case 0x80: case 0x81: case 0x83: return reg == 7;
        case 0xF6: case 0xF7: return reg == 0 || reg >= 4;
        case 0xFF: return reg == 2 || reg == 3 || reg == 4 || reg == 5 || reg == 6;
        }
        return 0;
    }
    if (x->map == 1) {
        if ((op >= 0x40 && op <= 0x4F) || op == 0xAF || op == 0xB6 || op == 0xB7 || op == 0xBE || op == 0xBF ||
            op == 0xBC || op == 0xBD || op == 0xB8 || op == 0xA3 || op == 0x18 || op == 0x1F || op == 0x0D ||
            op == 0x10 || op == 0x12 || op == 0x16 || op == 0x28 || op == 0x2E || op == 0x2F || op == 0x6E ||
            op == 0x6F || (op >= 0x51 && op <= 0x5F) || (op >= 0x60 && op <= 0x6D) || (op >= 0x74 && op <= 0x76) ||
            (op >= 0xD8 && op <= 0xEF && op != 0xE7) || op == 0xC2)
            return 1;
        if (op == 0x7E) return x->f3;   /* F3 0F 7E loads; 66 0F 7E stores */
        return 0;
    }
    if (x->map == 4 && x->vexmap == 1)
        return op == 0x10 || op == 0x12 || op == 0x16 || op == 0x28 || op == 0x2E || op == 0x2F || op == 0x6F ||
               (op >= 0x51 && op <= 0x5F) || (op >= 0x60 && op <= 0x6D) || (op >= 0x74 && op <= 0x76) ||
               (op >= 0xD8 && op <= 0xEF && op != 0xE7);
    return 0;
}

/* Bytes a memory-writing instruction may store at its operand; 64 when this module does not
 * know the form (wider than any store the x86-64 targets here emit). */
static int64_t store_width(const Ins *x) {
    int op = x->op;
    if (x->map == 0) {
        if ((op <= 0x3F && (op & 7) == 0) || op == 0x88 || op == 0xC6 || op == 0x80 || op == 0xC0 ||
            op == 0xD0 || op == 0xD2 || op == 0xF6 || op == 0xFE || op == 0x86)
            return 1;
        if ((op <= 0x3F && (op & 7) == 1) || op == 0x89 || op == 0xC7 || op == 0x81 || op == 0x83 || op == 0xC1 ||
            op == 0xD1 || op == 0xD3 || op == 0xF7 || op == 0xFF || op == 0x87 || op == 0x8F)
            return x->rex & 8 ? 8 : x->p66 ? 2 : 4;
        return 64;
    }
    if (x->map == 1) {
        if (op >= 0x90 && op <= 0x9F) return 1;
        if (op == 0x11 || op == 0x29 || op == 0x2B || op == 0x7F || op == 0xE7) return 16;
        if (op == 0x13 || op == 0x17 || op == 0xD6 || op == 0x7E) return 8;
        return 64;
    }
    if (x->map == 4 && x->vexmap == 1 && (op == 0x11 || op == 0x29 || op == 0x2B || op == 0x7F || op == 0xE7))
        return 32;
    return 64;
}

static void transfer_values(const Slice *s, const Flow *f, RS *r, const Ins *x, uint64_t ip, const uint8_t *at) {
    int i;
    uint64_t tail;
    if (f->bounded && f->nwild) {   /* an escape frame_scan could not bound */
        int32_t w = wild_at(f, ip);
        if (w < r->wlo) r->wlo = w;
    }
    /* Frame bookkeeping: escaping frame addresses and writes that may reach a slot. */
    if (x->map == 0 && x->op == 0x8D && x->modrm && x->mod != 3) {
        if (frame_operand(f, x)) { if (x->mdisp < r->lo) r->lo = (int32_t)x->mdisp; }
        else if (!x->riprel && ((!x->sib && (x->rm == 4 || x->rm == 5)) ||
                                (x->sib && (x->sibbase == 4 || x->sibbase == 5 || x->sibindex == 5))))
            r->lo = LO_ALL;
    } else if (x->map == 0 && (x->op == 0x89 || x->op == 0x8B) && x->modrm && x->mod == 3) {
        int src = x->op == 0x89 ? x->reg : x->rm, dst = x->op == 0x89 ? x->rm : x->reg;
        if ((src == 4 || src == 5) && !(src == 4 && dst == 5)) r->lo = LO_ALL;
    } else if (x->modrm && x->mod != 3 && !mem_read_only(x)) {
        if (x->dispscaled) {
            int base = x->sib ? x->sibbase : x->rm, idx = x->sib ? x->sibindex : -1;
            if (base == 4 || base == 5 || idx == 4 || idx == 5 || (base >= 0 && r->k[base] == RS_FRAME))
                kill_range(f, r, INT64_MIN / 2, INT64_MAX / 2, -1);   /* the frame, somewhere */
            else kill_exposed(f, r);
        } else if (frame_operand(f, x)) {
            if (!(x->map == 0 && x->op == 0x89 && (x->rex & 8))) kill_range(f, r, x->mdisp, x->mdisp + store_width(x), -1);
        } else if (!x->riprel) {
            int base = x->sib ? x->sibbase : x->rm, idx = x->sib ? x->sibindex : -1;
            if (base == 4 && idx < 0 && f->bounded && f->rsp_fixed)   /* a stack argument: [rsp+d] is [rbp+rsp_off+d] */
                kill_write(f, r, f->rsp_off + x->mdisp, f->rsp_off + x->mdisp + store_width(x), 1);
            else if (base == 4 || base == 5) kill_range(f, r, INT64_MIN / 2, INT64_MAX / 2, -1);   /* rsp, or rbp indexed */
            else if (base >= 0 && idx < 0 && f->bounded && r->k[base] == RS_FRAME)   /* through a frame address, at a known offset */
                kill_write(f, r, (int64_t)r->va[base] + x->mdisp, (int64_t)r->va[base] + x->mdisp + store_width(x), 0);
            else if (base >= 0 && idx < 0 && r->k[base] == RS_FRAME)
                kill_range(f, r, (int64_t)r->va[base] + x->mdisp, (int64_t)r->va[base] + x->mdisp + store_width(x), -1);
            else kill_exposed(f, r);
        }
    } else if (x->map == 0 && (x->op == 0xA4 || x->op == 0xA5 || x->op == 0xAA || x->op == 0xAB)) {
        kill_range(f, r, INT64_MIN / 2, INT64_MAX / 2, -1);
    }

    if (x->map == 0 && x->op == 0x8D && x->modrm && (x->rex & 8) && x->riprel) {
        r->k[x->reg] = RS_CONST; r->va[x->reg] = x->riptarget; r->def[x->reg] = ip;
        return;
    }
    if (x->map == 0 && x->op == 0x8D && x->modrm && (x->rex & 8) && x->mod != 3 && frame_operand(f, x)) {
        r->k[x->reg] = RS_FRAME; r->va[x->reg] = (uint64_t)x->mdisp; r->def[x->reg] = 0;   /* rbp + mdisp */
        return;
    }
    /* A byte copy (mov r8, r8 / movzx r32, r8) of a dispatch's BOOL keeps only that BOOL. */
    if (x->modrm && x->mod == 3 && ((x->map == 0 && (x->op == 0x88 || x->op == 0x8A)) || (x->map == 1 && x->op == 0xB6))) {
        int st = x->map == 0 && x->op == 0x88, dst = st ? x->rm : x->reg, src = st ? x->reg : x->rm;
        /* ah..bh (no REX, 4..7) are neither a low-byte source nor a destination to give the BOOL */
        if ((x->rex || src < 4) && (x->rex || x->map == 1 || dst < 4) && (r->k[src] == RS_SEND || r->k[src] == RS_BOOL)) {
            r->k[dst] = RS_BOOL; r->va[dst] = r->va[src]; r->def[dst] = 0;
            return;
        }
    }
    if (x->map == 0 && (x->op == 0x89 || x->op == 0x8B) && x->modrm && x->mod == 3 && (x->rex & 8)) {
        int dst = x->op == 0x89 ? x->rm : x->reg, src = x->op == 0x89 ? x->reg : x->rm;
        r->k[dst] = r->k[src]; r->va[dst] = r->va[src]; r->def[dst] = r->def[src];
        return;
    }
    if (x->map == 0 && x->op == 0x8B && x->modrm && (x->rex & 8) && x->mod != 3) {   /* 64-bit load */
        uint64_t addr = 0;
        int known = 0, d = x->reg, b = base_disp_reg(x);
        if (x->riprel) { addr = x->riptarget; known = 1; }
        else if (b >= 0 && r->k[b] == RS_CONST) { addr = r->va[b] + (uint64_t)x->mdisp; known = 1; }
        if (known) {
            const Ptr *p = find_ptr(s->ptrs, s->nptrs, addr);
            const Sect *t = sect_of(s, addr);
            if (x->riprel && p && p->role != IMP_OTHER) {
                r->k[d] = RS_ENTRY; r->va[d] = addr; r->def[d] = ip;
                return;
            }
            r->va[d] = addr; r->def[d] = ip;
            if (cache_at(s, addr)) r->k[d] = RS_CACHEVAL;
            else if (t && !strcmp(t->sect, "__objc_selrefs")) r->k[d] = RS_SELREFV;
            else if (t && (!strcmp(t->sect, "__objc_classrefs") || !strcmp(t->sect, "__objc_superrefs"))) r->k[d] = RS_CLASSREFV;
            else r->k[d] = RS_UNKNOWN;
            return;
        }
        if (frame_operand(f, x)) {
            int si = slot_of(f, x->mdisp);
            if (si >= 0) { r->k[d] = r->k[16 + si]; r->va[d] = r->va[16 + si]; r->def[d] = r->def[16 + si]; return; }
        }
        r->k[d] = RS_UNKNOWN;
        return;
    }
    if (x->map == 0 && x->op == 0x89 && (x->rex & 8) && x->modrm && x->mod != 3 &&
        (r->k[x->reg] == RS_SELLIT || r->k[x->reg] == RS_CLASSLIT)) {
        /* An inlined fetch storing its producer's result: the register now holds what the
         * cache holds (cache_store checks the literal against the cache's other fetches). */
        uint64_t addr = 0;
        int known = 0, b = base_disp_reg(x);
        if (x->riprel) { addr = x->riptarget; known = 1; }
        else if (b >= 0 && r->k[b] == RS_CONST) { addr = r->va[b] + (uint64_t)x->mdisp; known = 1; }
        if (known && cache_at(s, addr)) {
            /* Every copy of the same producer result now equals the cache's content too. */
            int k0 = r->k[x->reg];
            uint64_t v0 = r->va[x->reg];
            for (i = 0; i < NVAL; i++)
                if (r->k[i] == k0 && r->va[i] == v0) { r->k[i] = RS_CACHEVAL; r->va[i] = addr; r->def[i] = ip; }
            return;
        }
    }
    if (x->map == 0 && x->op == 0x89 && (x->rex & 8) && frame_operand(f, x)) {      /* spill */
        int si = slot_of(f, x->mdisp);
        kill_range(f, r, x->mdisp, x->mdisp + 8, si);
        if (si >= 0) { r->k[16 + si] = r->k[x->reg]; r->va[16 + si] = r->va[x->reg]; r->def[16 + si] = r->def[x->reg]; }
        return;
    }
    if (x->map == 0 && x->op == 0x89 && (x->rex & 8) && base_disp_reg(x) >= 0 && base_disp_reg(x) != 4 && base_disp_reg(x) != 5 &&
        r->k[base_disp_reg(x)] == RS_FRAME) {   /* a spill through a frame address, the write killed above */
        int si = slot_of(f, (int64_t)r->va[base_disp_reg(x)] + x->mdisp);
        if (si >= 0) { r->k[16 + si] = r->k[x->reg]; r->va[16 + si] = r->va[x->reg]; r->def[16 + si] = r->def[x->reg]; }
        return;
    }
    if (x->map == 0 && x->op >= 0xB8 && x->op <= 0xBF && x->imm >= 0) {
        int d = (x->op & 7) | (x->rex & 1 ? 8 : 0);
        r->k[d] = RS_IMM; r->va[d] = (uint64_t)x->imm; r->def[d] = 0;
        return;
    }
    if (objc_x86_is_call_rel(x) || objc_x86_is_ff(x, 2) || objc_x86_is_ff(x, 3)) {
        static const int clobber[] = { 0, 1, 2, 6, 7, 8, 9, 10, 11 };
        int kind = 0, rk = RS_UNKNOWN, have = 0;
        uint64_t va = 0, def = 0, target = 0;
        const Ptr *p = NULL;
        if (objc_x86_is_call_rel(x)) { target = (uint64_t)objc_x86_rel_target(at, x, ip); have = 1; }
        else if (objc_x86_is_ff(x, 2) && x->riprel) { target = x->riptarget; have = 1; }
        else if (objc_x86_is_ff(x, 2) && x->mod == 3 && r->k[x->rm] == RS_ENTRY) { target = r->va[x->rm]; have = 1; }
        if (have) { kind = call_kind(s, target); p = find_ptr(s->ptrs, s->nptrs, target); }
        if ((kind == 1 || kind == 2) && r->k[REG_RDI] == RS_CONST) {
            rk = kind == 1 ? RS_SELLIT : RS_CLASSLIT; va = r->va[REG_RDI];
        } else if (kind == 3 && r->k[REG_RDI] == RS_CONST && r->k[REG_RSI] == RS_IMM) {
            rk = RS_NSSTR; va = r->va[REG_RDI]; def = r->va[REG_RSI];
        } else if (have && is_fetch(s, target) && r->k[REG_RDI] == RS_CONST && cache_at(s, r->va[REG_RDI])) {
            rk = RS_CACHEVAL; va = r->va[REG_RDI]; def = ip;
        } else if (p && p->role == IMP_DISPATCH) {
            int rr, rs_, ra;
            dispatch_regs(p->name, &rr, &rs_, &ra);
            rk = RS_SEND; va = ip;
            pred_retire(r, ip);
            /* What this site returned before is no longer its result. */
            for (i = 0; i < NVAL; i++) if ((r->k[i] == RS_SEND || r->k[i] == RS_BOOL) && r->va[i] == ip) r->k[i] = RS_UNKNOWN;
            memmove(r->ls + 1, r->ls, 3 * sizeof *r->ls);
            r->ls[0].site = ip; r->ls[0].k = r->k[rr]; r->ls[0].va = r->va[rr];
        } else if (p && p->role == IMP_PASSTHROUGH) {
            rk = r->k[REG_RDI]; va = r->va[REG_RDI]; def = r->def[REG_RDI];
        } else if (p && p->role == IMP_SEL_PRODUCER_NSSTRING && r->k[REG_RDI] == RS_NSSTR) {
            rk = RS_SELNS; va = r->va[REG_RDI]; def = r->def[REG_RDI];
        }
        kill_exposed(f, r);
        for (i = 0; i < 9; i++) r->k[clobber[i]] = RS_UNKNOWN;
        r->k[REG_RAX] = (uint8_t)rk; r->va[REG_RAX] = va; r->def[REG_RAX] = def;
        return;
    }
    if (objc_x86_rel_transfer(x, &tail) == OBJC_REL_JMP || objc_x86_is_ff(x, 4) || objc_x86_is_ff(x, 5)) kill_exposed(f, r);   /* a tail call */
    for (i = 0; i < 16; i++) if (may_write(x, i)) r->k[i] = RS_UNKNOWN;
}

static int is_call_any(const Ins *x) { return objc_x86_is_call_rel(x) || objc_x86_is_ff(x, 2) || objc_x86_is_ff(x, 3); }

/* The values above, plus `me`: the registers that may hold a GOT-loaded objc entry point on SOME
 * path (rs_meet unions it), where k[] says what they hold on every path. A call keeps the
 * callee-saved registers; any other write may_write classifies clears the bit, and an instruction
 * it does not classify keeps it, so a call through that register is refused, not lost. */
/* rax, rcx, rdx, rsi, rdi, r8-r11: what a call clobbers (transfer's `clobber`). */
#define CALLER_SAVED ((uint16_t)0x0FC7)
static void transfer(const Slice *s, const Flow *f, RS *r, const Ins *x, uint64_t ip, const uint8_t *at) {
    static const int clobber[] = { 0, 1, 2, 6, 7, 8, 9, 10, 11 };
    uint16_t me = r->me, mf = r->mf;
    uint64_t ms = r->ms;
    int i, reload = -1;
    /* `ms`, the slots that may hold an entry point on some path, as `me` is for registers: a
     * 64-bit spill to a slot replaces its bit with the stored register's, a 64-bit reload of a
     * slot whose bit is set may load one. Any other write leaves the bit: it may not overwrite
     * all eight bytes, and entry_escapes refuses the reload's call when the value is not known. */
    if (f->frame && x->map == 0 && (x->rex & 8) && x->modrm && x->mod != 3 && frame_operand(f, x)) {
        int si = slot_of(f, x->mdisp);
        if (si >= 0 && x->op == 0x89) {
            ms &= ~(1ull << si);
            if (me & (1u << x->reg)) ms |= 1ull << si;
        } else if (si >= 0 && x->op == 0x8B && (ms & (1ull << si))) reload = x->reg;
    }
    transfer_values(s, f, r, x, ip, at);
    if (is_call_any(x)) for (i = 0; i < 9; i++) { me &= (uint16_t)~(1u << clobber[i]); mf &= (uint16_t)~(1u << clobber[i]); }
    else if (may_write_known(x)) for (i = 0; i < 16; i++) if (may_write(x, i)) { me &= (uint16_t)~(1u << i); mf &= (uint16_t)~(1u << i); }
    if (reload >= 0) me |= (uint16_t)(1u << reload);
    for (i = 0; i < 16; i++) if (r->k[i] == RS_ENTRY) me |= (uint16_t)(1u << i);
    for (i = 0; i < 16; i++) if (r->k[i] == RS_FRAME) mf |= (uint16_t)(1u << i);
    for (i = 0; (size_t)i < f->nslot; i++) if (r->k[16 + i] == RS_ENTRY) ms |= 1ull << i;
    r->me = me; r->mf = mf; r->ms = ms;
}

static uint16_t gpr_reads(const Ins *x) { return objc_x86_gpr_reads(x, 1); }

static int ends_flow(const Ins *x) {   /* no fallthrough successor */
    return objc_x86_is_jmp_rel(x) || objc_x86_is_ff(x, 4) || objc_x86_is_ff(x, 5) ||
           (x->map == 0 && (x->op == 0xC3 || x->op == 0xC2 || x->op == 0xCB || x->op == 0xCA || x->op == 0xF4)) ||
           (x->map == 1 && x->op == 0x0B);
}

static void flow_free(Flow *f) { free(f->blk); free(f->bstart); free(f->in); free(f->wild); free(f->cs); free(f->lpad); free(f->plain); free(f->seed); memset(f, 0, sizeof *f); }

static long index_of(const uint64_t *ips, size_t n, uint64_t va) {
    size_t lo = 0, hi = n;
    while (lo < hi) { size_t mid = lo + (hi - lo) / 2; if (ips[mid] == va) return (long)mid; if (ips[mid] < va) lo = mid + 1; else hi = mid; }
    return -1;
}

/* A conventional frame: `push rbp; mov rbp, rsp` first, and rbp otherwise written only by the
 * epilogue's pop/leave. The slots are the distinct displacements 64-bit stores spill to. */
static void frame_setup(Flow *f, const Ins *ins, size_t n) {
    size_t i;
    uint16_t lea = 0;
    int64_t lea_off[16] = { 0 };
    f->frame = 0; f->nslot = 0;
    if (n < 2 || !(ins[0].map == 0 && ins[0].op == 0x55 && !(ins[0].rex & 1))) return;
    if (!(ins[1].map == 0 && ins[1].modrm && ins[1].mod == 3 && (ins[1].rex & 8) &&
          ((ins[1].op == 0x89 && ins[1].reg == 4 && ins[1].rm == 5) || (ins[1].op == 0x8B && ins[1].reg == 5 && ins[1].rm == 4))))
        return;
    for (i = 2; i < n; i++) {
        const Ins *x = &ins[i];
        if (x->map == 0 && ((x->op == 0x5D && !(x->rex & 1)) || x->op == 0xC9 || x->op == 0xCC)) continue;
        if (objc_x86_is_call_rel(x) || objc_x86_is_ff(x, 2) || objc_x86_is_ff(x, 3) || ends_flow(x)) continue;
        if (may_write(x, 5)) return;
    }
    f->frame = 1;
    for (i = 2; i < n && f->nslot < NSLOT; i++) {   /* through rbp, or through a register a lea of [rbp+d] set */
        const Ins *x = &ins[i];
        int b = base_disp_reg(x), r, spill = x->map == 0 && x->op == 0x89 && (x->rex & 8);
        int via = spill && !frame_operand(f, x) && b >= 0 && b != 4 && b != 5 && (lea & (1u << b));
        int64_t d = via ? lea_off[b] + x->mdisp : x->mdisp;
        if (spill && (via || frame_operand(f, x)) && slot_of(f, d) < 0) f->slot[f->nslot++] = (int32_t)d;
        for (r = 0; r < 16; r++) if ((lea & (1u << r)) && (may_write(x, r) || is_call_any(x))) lea &= (uint16_t)~(1u << r);
        if (x->map == 0 && x->op == 0x8D && (x->rex & 8) && frame_operand(f, x)) { lea |= (uint16_t)(1u << x->reg); lea_off[x->reg] = x->mdisp; }
    }
}

/* Whether x may change rsp: a push or pop of any kind, enter/leave, or any other write to it. */
static int writes_rsp(const Ins *x) {
    if (x->map == 0 && ((x->op >= 0x50 && x->op <= 0x5F) || x->op == 0x68 || x->op == 0x6A || x->op == 0x8F ||
                        x->op == 0x9C || x->op == 0x9D || x->op == 0xC8 || x->op == 0xC9))
        return 1;
    if (objc_x86_is_ff(x, 6)) return 1;
    if (is_call_any(x) || ends_flow(x)) return 0;   /* a call returns with rsp as it was */
    return may_write(x, REG_RSP);
}

/* Whether ins[i..] is an epilogue: only pops, `add rsp, imm`, `lea rsp, [rbp+d]`, `mov rsp, rbp`
 * and leave, up to the return or tail jump that ends it. */
static int epilogue_at(const Ins *ins, size_t i, size_t n) {
    for (; i < n; i++) {
        const Ins *x = &ins[i];
        if (ends_flow(x)) return x->map == 0 && (x->op == 0xC3 || x->op == 0xC2 || x->op == 0xE9 || x->op == 0xEB || x->op == 0xFF);
        if (x->map == 0 && ((x->op >= 0x58 && x->op <= 0x5F) || x->op == 0xC9)) continue;
        if (x->map == 0 && (x->op == 0x81 || x->op == 0x83) && x->modrm && x->mod == 3 && x->rm == REG_RSP && (x->reg & 7) == 0) continue;
        if (x->map == 0 && x->op == 0x8D && x->modrm && x->mod != 3 && x->reg == REG_RSP) continue;
        if (x->map == 0 && x->modrm && x->mod == 3 && (x->rex & 8) &&
            ((x->op == 0x89 && x->reg == REG_RBP && x->rm == REG_RSP) || (x->op == 0x8B && x->reg == REG_RSP && x->rm == REG_RBP)))
            continue;
        return 0;
    }
    return 0;
}

/* rsp's place in a conventional frame: the prologue's pushes and `sub rsp, imm` after
 * `push rbp; mov rbp, rsp` put it at rbp + rsp_off, and nothing but an epilogue moves it. */
static void rsp_setup(Flow *f, const Ins *ins, size_t n) {
    size_t i = 2, j;
    int64_t off = 0;
    f->rsp_fixed = 0; f->rsp_off = 0;
    while (i < n && ins[i].map == 0 && ins[i].op >= 0x50 && ins[i].op <= 0x57) { off -= 8; i++; }
    if (i < n && ins[i].map == 0 && (ins[i].op == 0x81 || ins[i].op == 0x83) && ins[i].modrm && ins[i].mod == 3 &&
        ins[i].rm == REG_RSP && (ins[i].reg & 7) == 5 && (ins[i].rex & 8) && ins[i].imm > 0 && ins[i].imm < (1 << 24)) {
        off -= ins[i].imm; i++;
    }
    for (j = i; j < n; j++) if (writes_rsp(&ins[j]) && !epilogue_at(ins, j, n)) return;
    f->rsp_fixed = 1; f->rsp_off = off;
}

/* Imports that never return: their call has no fallthrough, so a stale register state after a
 * failed stack check (say) does not reach the code laid out next. */
static int no_fallthrough(const Slice *s, const uint8_t *base, uint64_t sect_addr, const uint64_t *ips, const Ins *ins, size_t i) {
    static const char *NORETURN[] = { "___stack_chk_fail", "_abort", "_exit", "__exit", "___assert_rtn", "_objc_exception_throw",
                                      "__Unwind_Resume", "___cxa_throw", "___cxa_rethrow", "_pthread_exit", "_longjmp", "_siglongjmp" };
    const Ins *x = &ins[i];
    const Ptr *p = NULL;
    size_t k;
    if (ends_flow(x)) return 1;
    if (objc_x86_is_call_rel(x)) p = find_ptr(s->ptrs, s->nptrs, (uint64_t)objc_x86_rel_target(base + (ips[i] - sect_addr), x, ips[i]));
    else if (objc_x86_is_ff(x, 2) && x->riprel) p = find_ptr(s->ptrs, s->nptrs, x->riptarget);
    if (!p || !p->name) return 0;
    for (k = 0; k < sizeof NORETURN / sizeof *NORETURN; k++) if (!strcmp(p->name, NORETURN[k])) return 1;
    return 0;
}

static int tail_jump(const uint8_t *base, uint64_t sect_addr, const uint64_t *ips, const Ins *ins, size_t n, size_t i);
#define ARG_REGS ((1u << REG_RDI) | (1u << REG_RSI) | (1u << REG_RDX) | (1u << REG_RCX) | (1u << 8) | (1u << 9))

/* A call that passes frame addresses only under the NSFastEnumeration contract:
 * objc_msgSend(..., countByEnumeratingWithState:objects:count:, state, buffer, count) with the
 * state (rdx, an NSFastEnumerationState: 64 bytes) and the buffer (rcx, count objects; count an
 * immediate in r8) on the frame. The callee writes those and nothing else of the caller's frame;
 * their extents are recorded. Any other frame address in an argument register: 0. */
#define ENUM_SEL "countByEnumeratingWithState:objects:count:"
/* Whether some CachedSel::fetch in this function passes `cache` and the literal ENUM_SEL: the selector
 * an objc2 cache holds, as this function itself fetches it (rustc inlines each fetch's slow path into
 * the function that sends), so the answer does not depend on which functions were read before. */
static int local_enum_fetch(const Slice *s, const Flow *f, const uint8_t *base, uint64_t sect_addr,
                            const uint64_t *ips, const Ins *ins, uint64_t cache) {
    size_t b, i;
    char lit[64];
    for (b = 0; b < f->nb; b++) {
        RS st = f->in[b];
        if (!st.reached) continue;
        for (i = f->bstart[b]; i < f->bstart[b + 1]; i++) {
            const Ins *x = &ins[i];
            const uint8_t *at = base + (ips[i] - sect_addr);
            if (objc_x86_is_call_rel(x) && is_fetch(s, (uint64_t)objc_x86_rel_target(at, x, ips[i])) == OBJC_FETCH_SEL &&
                st.k[REG_RDI] == RS_CONST && st.va[REG_RDI] == cache && st.k[REG_RSI] == RS_CONST &&
                !literal_at(s, st.va[REG_RSI], lit, sizeof lit) && !strcmp(lit, ENUM_SEL))
                return 1;
            transfer(s, f, &st, x, ips[i], at);
        }
    }
    return 0;
}

static int enumeration_call(const Slice *s, Flow *f, const RS *st, const Ins *x, uint64_t ip, const uint8_t *at,
                            const uint8_t *base, uint64_t sect_addr, const uint64_t *ips, const Ins *ins) {
    uint16_t live = st->mf & ARG_REGS;
    uint64_t target = 0, v;
    const Ptr *p;
    const Cache *c;
    char name[64];
    if (objc_x86_is_call_rel(x)) target = (uint64_t)objc_x86_rel_target(at, x, ip);
    else if (objc_x86_is_ff(x, 2) && x->riprel) target = x->riptarget;
    else if (objc_x86_is_ff(x, 2) && x->mod == 3 && st->k[x->rm] == RS_ENTRY) target = st->va[x->rm];
    else return 0;
    if (!(p = find_ptr(s->ptrs, s->nptrs, target)) || p->role != IMP_DISPATCH || !p->name || strcmp(p->name, "_objc_msgSend")) return 0;
    if (live & ~((1u << REG_RDX) | (1u << REG_RCX))) return 0;
    if (st->k[REG_RSI] == RS_SELREFV) {
        if (read64(s, st->va[REG_RSI], &v) || literal_at(s, v, name, sizeof name) || strcmp(name, ENUM_SEL)) return 0;
    } else if (st->k[REG_RSI] != RS_CACHEVAL || !(c = cache_at(s, st->va[REG_RSI])) || c->kind != 1 ||
               !local_enum_fetch(s, f, base, sect_addr, ips, ins, c->addr))
        return 0;
    if (f->next + 2 > NEXT) return 0;
    if (live & (1u << REG_RDX)) {
        if (st->k[REG_RDX] != RS_FRAME) return 0;
        f->ext[f->next][0] = (int64_t)st->va[REG_RDX]; f->ext[f->next][1] = (int64_t)st->va[REG_RDX] + 64; f->next++;
    }
    if (live & (1u << REG_RCX)) {
        if (st->k[REG_RCX] != RS_FRAME || st->k[8] != RS_IMM || !st->va[8] || st->va[8] > 1024) return 0;
        f->ext[f->next][0] = (int64_t)st->va[REG_RCX]; f->ext[f->next][1] = (int64_t)st->va[REG_RCX] + 8 * (int64_t)st->va[8]; f->next++;
    }
    return 1;
}

/* The dispatch function a call reaches: its name, or NULL when it is no IMP_DISPATCH. */
static const char *dispatch_called(const Slice *s, const RS *st, const Ins *x, uint64_t ip, const uint8_t *at) {
    uint64_t target;
    const Ptr *p;
    if (objc_x86_is_call_rel(x)) target = (uint64_t)objc_x86_rel_target(at, x, ip);
    else if (objc_x86_is_ff(x, 2) && x->riprel) target = x->riptarget;
    else if (objc_x86_is_ff(x, 2) && x->mod == 3 && st->k[x->rm] == RS_ENTRY) target = st->va[x->rm];
    else return NULL;
    if (!(p = find_ptr(s->ptrs, s->nptrs, target)) || p->role != IMP_DISPATCH) return NULL;
    return p->name;
}

/* A call of objc_msgSendSuper or objc_msgSendSuper2 whose one frame address is its objc_super, in rdi: the runtime reads
 * that structure and writes nothing of the caller's frame, and the method it reaches is given the receiver the
 * structure holds, never the address. */
static int super_call(const Slice *s, const RS *st, const Ins *x, uint64_t ip, const uint8_t *at) {
    const char *name = dispatch_called(s, st, x, ip, at);
    if (!name || (strcmp(name, "_objc_msgSendSuper") && strcmp(name, "_objc_msgSendSuper2"))) return 0;
    return (st->mf & ARG_REGS) == (1u << REG_RDI) && st->k[REG_RDI] == RS_FRAME;
}

/* A struct-returning send whose frame addresses are its result, in rdi, and for a super form its objc_super, in rsi:
 * the method writes its result there and nothing else of the caller's frame, at most what objc_selector_result_bound
 * gives for the selector reference in rdx. That extent is recorded, and the bound relied on (objc_rely_selector_result). */
static int stret_call(const Slice *s, Flow *f, const RS *st, const Ins *x, uint64_t ip, const uint8_t *at) {
    const char *name = dispatch_called(s, st, x, ip, at);
    uint16_t live = st->mf & ARG_REGS, super;
    uint64_t v;
    char sel[1024];
    long size;
    int64_t lo, hi;
    if (!name || (strcmp(name, "_objc_msgSend_stret") && strcmp(name, "_objc_msgSendSuper_stret") && strcmp(name, "_objc_msgSendSuper2_stret")))
        return 0;
    super = strcmp(name, "_objc_msgSend_stret") != 0;
    if (!(live & (1u << REG_RDI)) || st->k[REG_RDI] != RS_FRAME || (live & ~((1u << REG_RDI) | (super ? 1u << REG_RSI : 0)))) return 0;
    if ((live & (1u << REG_RSI)) && st->k[REG_RSI] != RS_FRAME) return 0;
    if (st->k[REG_RDX] != RS_SELREFV || read64(s, st->va[REG_RDX], &v) || literal_at(s, v, sel, sizeof sel)) return 0;
    if ((size = objc_selector_result_bound(s->a, sel)) <= 0) return 0;
    if (objc_rely_selector_result(s->a, sel, size, s->slice, ip)) return 0;
    lo = (int64_t)st->va[REG_RDI]; hi = lo + size;
    if (f->next < NEXT) { f->ext[f->next][0] = lo; f->ext[f->next][1] = hi; f->next++; return 1; }
    /* the table is full: the last extent grows to cover this one too, and so covers more of the frame, never less */
    if (lo < f->ext[NEXT - 1][0]) f->ext[NEXT - 1][0] = lo;
    if (hi > f->ext[NEXT - 1][1]) f->ext[NEXT - 1][1] = hi;
    return 1;
}

static int by_va(const void *x, const void *y) {
    uint64_t a = *(const uint64_t *)x, b = *(const uint64_t *)y;
    return a < b ? -1 : a > b;
}

/* Frame addresses, once the first solution of a conventional frame is in: every instruction that
 * forms or passes one is either bounded -- a lea of [rbp+d] used as a base at a constant offset,
 * copied register to register, given to an enumeration_call, a super_call's objc_super, or a stret_call -- or it is recorded in f->wild with
 * the lowest frame offset it may reach, after which, on that path, only slots wholly below
 * that offset are kept (wlo in RS). A frame address given to any other callee (in an argument
 * register at a call or tail jump) reaches the lowest such address, when every argument register
 * that may hold one holds a known one; everything else reaches any offset (LO_ALL). Recorded: a frame address read
 * as data (stored, combined, compared), used as an index, or as a base where some path left
 * another value; one in an argument register at any other call or tail jump, or returned; an
 * address formed from rsp, or from rbp other than as [rbp+d]; rsp or rbp copied or read as data.
 * *spills is set when some path spills a selector reference to a slot, *supers when some path makes a super_call;
 * with neither and no enumeration_call there is nothing to keep. */
static int frame_scan(const Slice *s, Flow *f, const uint8_t *base, uint64_t sect_addr, const uint64_t *ips, const Ins *ins, size_t n, int *spills,
                      int *supers) {
    size_t b, i;
    (void)n;
    *spills = 0; *supers = 0; f->next = 0; f->nwild = 0;
    for (b = 0; b < f->nb; b++) {
        RS st = f->in[b];
        if (!st.reached) continue;
        for (i = f->bstart[b]; i < f->bstart[b + 1]; i++) {
            const Ins *x = &ins[i];
            const uint8_t *at = base + (ips[i] - sect_addr);
            uint16_t live = st.mf, data;
            int wild = 0, mem = x->modrm && x->mod != 3 && !x->riprel;
            int32_t call_lo = LO_NONE;   /* the lowest offset this instruction's escape may reach */
            int mbase = mem ? (x->sib ? x->sibbase : x->rm) : -1, midx = mem && x->sib ? x->sibindex : -1;
            if (i >= 2 && (objc_x86_gpr_reads(x, 0) & ((1u << REG_RSP) | (1u << REG_RBP))) &&
                !(x->map == 0 && (x->op == 0x81 || x->op == 0x83) && x->modrm && x->mod == 3 && x->rm == REG_RSP))
                wild = 1;   /* rsp or rbp as data (a frame address made some other way) */
            if (x->map == 0 && x->op == 0x8D && mem && !frame_operand(f, x) &&
                (mbase == REG_RSP || mbase == REG_RBP || midx == REG_RSP || midx == REG_RBP))
                wild = 1;   /* lea from rsp, or from rbp with an index */
            if (mem && midx >= 0 && (live & (1u << midx))) wild = 1;
            if (mem && mbase >= 0 && (live & (1u << mbase)) && (st.k[mbase] != RS_FRAME || (x->map == 0 && x->op == 0x8D)))
                wild = 1;   /* a base some path left otherwise, or an address derived from a frame address */
            data = (uint16_t)(objc_x86_gpr_reads(x, 0) & live);
            if (x->map == 0 && (x->op == 0x89 || x->op == 0x8B) && x->modrm && x->mod == 3 && (x->rex & 8)) {
                int src = x->op == 0x89 ? x->reg : x->rm;
                if (st.k[src] == RS_FRAME) data &= (uint16_t)~(1u << src);   /* a copy: its uses are checked in turn */
            }
            if (data) wild = 1;
            if ((objc_x86_is_ff(x, 2) || objc_x86_is_ff(x, 4)) && x->mod == 3 && (live & (1u << x->rm))) wild = 1;
            if ((is_call_any(x) || objc_x86_is_ff(x, 4) || objc_x86_is_ff(x, 5) || tail_jump(base, sect_addr, ips, ins, n, i)) &&
                (live & ARG_REGS) && !(is_call_any(x) && enumeration_call(s, f, &st, x, ips[i], at, base, sect_addr, ips, ins)) &&
                !(is_call_any(x) && super_call(s, &st, x, ips[i], at) && ++*supers) && !(is_call_any(x) && stret_call(s, f, &st, x, ips[i], at))) {
                /* Given to a callee: it may write at and above each address it is given, never below
                 * (the stated limit every slot rests on), so the lowest of them bounds it -- when each
                 * argument register that may hold a frame address holds a known one on every path. */
                int r;
                for (r = 0; r < 16; r++) {
                    if (!(live & ARG_REGS & (1u << r))) continue;
                    if (st.k[r] != RS_FRAME) { call_lo = LO_ALL; break; }
                    if ((int64_t)st.va[r] < (int64_t)call_lo) call_lo = (int32_t)(int64_t)st.va[r];
                }
            }
            if (x->map == 0 && (x->op == 0xC3 || x->op == 0xC2) && (live & ((1u << REG_RAX) | (1u << REG_RDX)))) wild = 1;
            if (wild) call_lo = LO_ALL;
            if (x->map == 0 && x->op == 0x89 && (x->rex & 8) && frame_operand(f, x) && st.k[x->reg] == RS_SELREFV) *spills = 1;
            if (call_lo != LO_NONE) {
                if (f->nwild == f->capwild) {
                    struct Wild *g = realloc(f->wild, (f->capwild = f->capwild ? f->capwild * 2 : 64) * sizeof *g);
                    if (!g) return -1;
                    f->wild = g;
                }
                f->wild[f->nwild].ip = ips[i]; f->wild[f->nwild].lo = call_lo; f->nwild++;
            }
            transfer(s, f, &st, x, ips[i], at);
        }
    }
    if (f->nwild) {
        size_t j = 0;
        qsort(f->wild, f->nwild, sizeof *f->wild, by_va);   /* ip first: a struct Wild sorts by it */
        for (i = 0; i < f->nwild; i++) {
            if (j && f->wild[j - 1].ip == f->wild[i].ip) { if (f->wild[i].lo < f->wild[j - 1].lo) f->wild[j - 1].lo = f->wild[i].lo; }
            else f->wild[j++] = f->wild[i];
        }
        f->nwild = j;
    }
    return 0;
}

static uint32_t rd32(const uint8_t *p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }

/* Whether the indirect jump at ip is an inline jump table's (jump_table_at). */
static int jt_has(const Slice *s, uint64_t ip) {
    size_t i;
    for (i = 0; i < s->njt; i++) if (s->jt[i].jmp == ip) return 1;
    return 0;
}

/* spec: Intel SDM vol. 2 -- an SSE instruction of the 0F map that writes no flags. Left out: comiss and
 * ucomiss (0F 2E/2F), emms and vmread/vmwrite (0F 77-79), maskmovq (0F F7, an implicit rdi), and the
 * 0F38/0F3A, VEX and EVEX maps, which hold flag writers such as ptest and pcmpestri. */
static int sse_flagless(const Ins *x) {
    int op = x->op;
    return x->map == 1 && ((op >= 0x10 && op <= 0x17) || (op >= 0x28 && op <= 0x2D) ||
                           (op >= 0x50 && op <= 0x7F && op != 0x77 && op != 0x78 && op != 0x79) ||
                           (op >= 0xC4 && op <= 0xC6) || op == 0xC2 || (op >= 0xD0 && op <= 0xFE && op != 0xF7));
}

/* A register-to-register mov of 32 or 64 bits: its destination then holds its source's value, or
 * (32 bits, no REX.W) its source's lower half, zero-extended. */
static int rr_move(const Ins *x, int *dst, int *src) {
    if (!(x->map == 0 && (x->op == 0x89 || x->op == 0x8B) && x->modrm && x->mod == 3 && !x->p66)) return 0;
    *dst = x->op == 0x89 ? x->rm : x->reg; *src = x->op == 0x89 ? x->reg : x->rm;
    return 1;
}

/* spec: Intel SDM vol. 1 3.4.1.1 -- a 32-bit operand's write to a general-purpose register zeroes
 * bits 32..63. Whether x is such a write to r, among the forms listed: mov (89, 8B, B8+r, C7 /0),
 * lea (8D), movzx and movsx (0F B6/B7/BE/BF) and imul (0F AF, 69, 6B); the add, or, adc, sbb, and,
 * sub and xor forms 01/03/05..33/35; 81/83 but /7 (cmp); shifts C1/D1/D3; F7 /2 and /3 (not, neg);
 * FF /0 and /1 (inc, dec). No REX.W, no 66 prefix; anything else is not taken as one. */
static int zx_write(const Ins *x, int r) {
    int op = x->op;
    if ((x->rex & 8) || x->p66) return 0;
    if (x->map == 1) return (op == 0xB6 || op == 0xB7 || op == 0xBE || op == 0xBF || op == 0xAF) && x->modrm && x->reg == r;
    if (x->map != 0) return 0;
    if (op <= 0x35 && (op & 7) == 5) return r == REG_RAX && op != 0x3D;
    if (op <= 0x33 && ((op & 7) == 1 || (op & 7) == 3)) return x->modrm && ((op & 7) == 1 ? x->mod == 3 && x->rm == r : x->reg == r);
    switch (op) {
    case 0x89: return x->modrm && x->mod == 3 && x->rm == r;
    case 0x8B: case 0x8D: case 0x69: case 0x6B: return x->modrm && x->reg == r;
    case 0xC7: return x->modrm && (x->reg & 7) == 0 && x->mod == 3 && x->rm == r;
    case 0x81: case 0x83: return x->modrm && (x->reg & 7) != 7 && x->mod == 3 && x->rm == r;
    case 0xC1: case 0xD1: case 0xD3: return x->modrm && x->mod == 3 && x->rm == r;
    case 0xF7: return x->modrm && ((x->reg & 7) == 2 || (x->reg & 7) == 3) && x->mod == 3 && x->rm == r;
    case 0xFF: return x->modrm && (x->reg & 7) <= 1 && x->mod == 3 && x->rm == r;
    }
    return op >= 0xB8 && op <= 0xBF && ((op & 7) | (x->rex & 1 ? 8 : 0)) == r;
}

/* Whether ins[j+1..b) -- from the bound's cmp at j through its ja, the lea at a, to the movsxd at b
 * -- keeps the bound on the table's index I. `bound` holds each register whose whole 64 bits the
 * bound holds; `low` (a superset) each whose lower 32 bits it holds. A 64-bit register copy carries
 * both from its source; a 32-bit one makes its destination whole-bound when its source is low-bound
 * (the upper half zeroed: zx_write). Before the lea each instruction must leave the flags:
 *   - a move (as -O0 writes them, or an immediate's, as -O3 sets a flag register there); one that
 *     writes a register makes that register bound only if it copies a bound one, so a move may
 *     overwrite R or D (the lea and movsxd write them again) but I only from the compared register
 *     or a copy of it;
 *   - or one that writes no flags (an sse_flagless instruction: -O3's arithmetic between the ja and
 *     the lea) and neither reads nor writes R, D, I or a bound register.
 * Between the lea and the movsxd, whatever jump_table_at let through (nothing writing R); any
 * write there to a bound register unbinds it. I must be whole-bound at the movsxd. */
static int bound_kept(const Ins *ins, size_t j, size_t ja, size_t a, size_t b, int R, int D, int B, uint16_t bound, uint16_t low) {
    int I = ins[b].sibindex;
    size_t k;
    for (k = j + 1; k < b; k++) {
        const Ins *x = &ins[k];
        int dst, src, r;
        if (k == ja) continue;
        if (k < a && !(x->map == 0 && (x->op == 0x88 || x->op == 0x89 || x->op == 0x8A || x->op == 0x8B || x->op == 0x8D ||
                                       x->op == 0xC6 || x->op == 0xC7 || x->op == 0x63 || (x->op >= 0xB0 && x->op <= 0xBF))) &&
            !(x->map == 1 && (x->op == 0xB6 || x->op == 0xB7 || x->op == 0xBE || x->op == 0xBF))) {
            uint16_t keep = (uint16_t)(low | (1u << R) | (1u << D) | (1u << B) | (1u << I));
            if (!sse_flagless(x) || (gpr_reads(x) & keep)) return 0;
            for (r = 0; r < 16; r++) if ((keep & (1u << r)) && may_write(x, r)) return 0;
            continue;
        }
        if (rr_move(x, &dst, &src)) {
            int whole = (x->rex & 8) ? (bound >> src) & 1 : (low >> src) & 1, half = (low >> src) & 1;
            if (whole) bound |= (uint16_t)(1u << dst); else bound &= (uint16_t)~(1u << dst);
            if (half) low |= (uint16_t)(1u << dst); else low &= (uint16_t)~(1u << dst);
            continue;
        }
        for (r = 0; r < 16; r++) if (may_write(x, r)) { bound &= (uint16_t)~(1u << r); low &= (uint16_t)~(1u << r); }
    }
    return (bound >> I) & 1;
}

/* An inline jump table at T, the form clang writes into __text for a switch when no data-in-code
 * entry marks it (Apple clang 6 at -O0: shipyard's own updater, updater/main.m.in):
 *     cmp|sub idx, N-1 ; (moves) ; ja default
 *     lea R, [rip + T] ; movsxd D, dword [R + I*4] ; add D, R ; jmp D
 * with N int32 entries at T, each T plus itself an instruction start already decoded in this
 * function before T. The index I is the compared register (after a cmp; a sub leaves the
 * difference there instead), or a copy of it made by a mov just before the cmp or sub or between
 * it and the movsxd; clang at -O3 also puts SSE arithmetic between
 * the ja and the lea (iTerm2 3.0.15's +[PseudoTerminal drawArrangementPreview:screenFrames:]):
 * bound_kept says what may stand there. The load and the add may go through a 64-bit copy B of R
 * made after the lea instead of R itself (iTerm2 3.0.15's _CoreSearch), when nothing between the
 * copy and the add writes B and D is not B. Recognised only whole: the bound, the four
 * instructions and every entry; then each target is recorded as the jmp's successor and
 * the 4N bytes are data, so the reader does not decode them as code. Returns 4N, or 0 when the
 * bytes at T are not such a table (they are then decoded as before). -1 out of memory. */
static int64_t jump_table_at(Slice *s, uint64_t lo, uint64_t hi, uint64_t t, const uint8_t *at,
                             const uint64_t *ips, const Ins *ins, size_t n) {
    size_t a, b, c, d, e, j;
    for (a = 0; a < n; a++) {
        const Ins *l = &ins[a];
        int R, D, B, ja = -1, C = -1, md, ms, sub = 0, w64 = 0, whole = 0;
        int64_t N = -1;
        uint16_t bound, low, tb;
        size_t first;
        if (!(l->map == 0 && l->op == 0x8D && (l->rex & 8) && l->riprel && l->riptarget == t)) continue;
        R = l->reg;
        /* The registers holding T after the lea: R, and any 64-bit copy of one (iTerm2 3.0.15's
         * _CoreSearch: lea rax, [rip+T] ; mov rdx, rax ; movsxd rax, [rdx+rcx*4] ; add rax, rdx).
         * Any other write to one drops it. */
        tb = (uint16_t)(1u << R);
        for (b = a + 1; b < n && b < a + 12; b++) {
            const Ins *m = &ins[b];
            int r;
            if (m->map == 0 && m->op == 0x63 && (m->rex & 8) && m->modrm && m->mod != 3 && m->sib &&
                m->sibbase >= 0 && (tb & (1u << m->sibbase)) && m->sibindex >= 0 && m->sibscale == 2 && m->mdisp == 0)
                break;
            if (rr_move(m, &md, &ms) && (m->rex & 8)) {
                if (tb & (1u << ms)) tb |= (uint16_t)(1u << md); else tb &= (uint16_t)~(1u << md);
                continue;
            }
            for (r = 0; r < 16; r++) if (may_write(m, r)) tb &= (uint16_t)~(1u << r);
            if (!tb) { b = n; break; }
        }
        if (b >= n || b >= a + 12) continue;
        D = ins[b].reg;
        B = ins[b].sibbase;
        c = b + 1;
        /* The add needs T still in B: a load into B itself has replaced it. */
        if (D == B) continue;
        if (!(c < n && ins[c].map == 0 && ins[c].modrm && ins[c].mod == 3 && (ins[c].rex & 8) &&
              ((ins[c].op == 0x01 && ins[c].reg == B && ins[c].rm == D) || (ins[c].op == 0x03 && ins[c].reg == D && ins[c].rm == B))))
            continue;
        d = c + 1;
        if (!(d < n && objc_x86_is_ff(&ins[d], 4) && ins[d].mod == 3 && ins[d].rm == D)) continue;
        /* The bound: the nearest ja/jae before the lea, after a cmp/sub of an immediate (bound_kept). */
        for (j = a; j-- > 0 && j + 12 > a; ) {
            const Ins *x = &ins[j];
            if ((x->map == 0 && (x->op == 0x77 || x->op == 0x73)) || (x->map == 1 && (x->op == 0x87 || x->op == 0x83))) { ja = (int)j; break; }
            if (ends_flow(x) || is_call_any(x)) break;
        }
        if (ja < 0) continue;
        for (j = (size_t)ja; j-- > 0 && j + 6 > (size_t)ja; ) {
            const Ins *x = &ins[j];
            if (x->map == 0 && (x->op == 0x81 || x->op == 0x83) && x->modrm && x->mod == 3 &&
                ((x->reg & 7) == 7 || (x->reg & 7) == 5) && x->imm >= 0) { C = x->rm; sub = (x->reg & 7) == 5; break; }
            if (x->map == 0 && x->op == 0x3D && x->imm >= 0) { C = REG_RAX; break; }
        }
        /* spec: Intel SDM vol. 2 -- with 66 the cmp is 16-bit and bounds only C's lowest 16 bits */
        if (C < 0 || ins[j].p66) continue;
        first = j;
        /* spec: Intel SDM vol. 1 3.4.1.1 -- a 64-bit cmp bounds all of C; a 32-bit one bounds C's lower
         * half, and all of it only when C's last write before the cmp was a 32-bit one (zx_write),
         * found within six instructions with nothing that ends the flow or calls between. That
         * write starts the sequence, so jt_settle refuses a path that enters after it. */
        w64 = (ins[j].rex & 8) != 0;
        whole = w64;
        if (!w64) {
            size_t k;
            for (k = j; k-- > 0 && k + 7 > j; ) {
                if (ends_flow(&ins[k]) || is_call_any(&ins[k])) break;
                if (!may_write(&ins[k], C)) continue;
                if (zx_write(&ins[k], C)) { whole = 1; first = k; }
                break;
            }
        }
        /* After `sub C, imm` C holds the difference, not the bounded value: only a copy made before
         * the sub is bound. A cmp leaves C bound. */
        bound = sub || !whole ? 0 : (uint16_t)(1u << C);
        low = sub ? 0 : (uint16_t)(1u << C);
        if (j > 0 && rr_move(&ins[j - 1], &md, &ms) && (md == C || ms == C) && md != ms) {   /* mov I, C ; cmp C */
            int I = md == C ? ms : md;
            /* mov C, I: I's lower half is C's, and all of it only through a 64-bit copy of a whole-bound C.
             * mov I, C: I is whole-bound through a 64-bit copy of a whole-bound C, or a 32-bit copy of its
             * bounded lower half. */
            if (md == C ? (ins[j - 1].rex & 8) && whole : !(ins[j - 1].rex & 8) || whole) bound |= (uint16_t)(1u << I);
            low |= (uint16_t)(1u << I);
            if (j - 1 < first) first = j - 1;
        }
        if (!low) continue;
        if (!bound_kept(ins, j, (size_t)ja, a, b, R, D, B, bound, low)) continue;
        N = ins[j].imm + ((ins[ja].op == 0x77 || ins[ja].op == 0x87) ? 1 : 0);
        if (N < 1 || N > 4096 || (uint64_t)N * 4 > hi - t) continue;
        for (e = 0; e < (size_t)N; e++) {
            int32_t off;
            uint64_t tg;
            memcpy(&off, at + 4 * e, 4);
            tg = t + (uint64_t)(int64_t)off;
            if (tg < lo || tg >= t || index_of(ips, n, tg) < 0) break;
        }
        if (e < (size_t)N) continue;
        for (e = 0; e < (size_t)N; e++) {
            int32_t off;
            memcpy(&off, at + 4 * e, 4);
            if (s->njt == s->capjt) {
                void *g = realloc(s->jt, (s->capjt = s->capjt ? s->capjt * 2 : 64) * sizeof *s->jt);
                if (!g) return -1;
                s->jt = g;
            }
            s->jt[s->njt].jmp = ips[d]; s->jt[s->njt].target = t + (uint64_t)(int64_t)off;
            s->jt[s->njt].table = t; s->jt[s->njt].first = ips[first]; s->jt[s->njt].n = (uint32_t)N; s->njt++;
        }
        return N * 4;
    }
    return 0;
}

/* The landing pads of the function [fn, end), from its LSDA: __TEXT,__unwind_info's LSDA index
 * names it, and its call-site table (lpStart omitted, the udata4 or uleb128 encoding) lists the
 * ranges whose calls unwind to each pad. Each range that lands is appended to f->cs. 0 with
 * f->ncs = 0 when the function has no LSDA there, or one this reader does not take apart (a
 * DWARF-only FDE's, another encoding, a pad outside the function): its pads then stay blocks
 * reached only indirectly. -1 out of memory. */
static int lsda_sites(const Slice *s, Flow *f, uint64_t fn, uint64_t end) {
    const Sect *ui = NULL, *lx;
    const uint8_t *u, *p, *q, *cse;
    uint64_t text = UINT64_MAX, lva, len, v[3];
    uint32_t idxoff, idxn, lo_off, hi_off, k;
    size_t i;
    int enc, j, c;
    f->ncs = 0;
    for (i = 0; i < s->nsects; i++)
        if (!strcmp(s->sects[i].seg, "__TEXT") && !strcmp(s->sects[i].sect, "__unwind_info")) ui = &s->sects[i];
    for (j = 0; j < s->res.nsegs; j++)
        if (s->res.segs[j].fileoff == 0 && s->res.segs[j].filesize) { text = s->res.segs[j].vmaddr; break; }
    if (!ui || text == UINT64_MAX || fn < text || fn - text > UINT32_MAX || !(u = bytes_at(s, ui->addr, ui->size)) || ui->size < 28)
        return 0;
    if (rd32(u) != 1) return 0;
    idxoff = rd32(u + 20); idxn = rd32(u + 24);
    if (idxn < 2 || idxoff > ui->size || (uint64_t)idxn * 12 > ui->size - idxoff) return 0;
    lo_off = rd32(u + idxoff + 8); hi_off = rd32(u + idxoff + (uint64_t)(idxn - 1) * 12 + 8);
    if (lo_off > hi_off || hi_off > ui->size || (hi_off - lo_off) % 8) return 0;
    for (k = lo_off; k < hi_off && rd32(u + k) != (uint32_t)(fn - text); k += 8) ;
    if (k >= hi_off) return 0;
    lva = text + rd32(u + k + 4);
    if (!(lx = sect_of(s, lva)) || !(p = bytes_at(s, lva, lx->size - (lva - lx->addr)))) return 0;
    q = p + (lx->size - (lva - lx->addr));
    if (q - p < 3 || *p++ != 0xff) return 0;                   /* lpStart: the function's start */
    if (*p++ != 0xff) { if (!(c = mu_decode(p, q, &len))) return 0; p += c; }   /* the type table */
    if (p >= q) return 0;
    enc = *p++;
    if (enc != 0x01 && enc != 0x03) return 0;
    if (!(c = mu_decode(p, q, &len)) || len > (uint64_t)(q - p - c)) return 0;
    p += c; cse = p + len;
    while (p < cse) {
        for (j = 0; j < 3; j++) {
            if (enc == 0x03) { if (cse - p < 4) goto bad; v[j] = rd32(p); p += 4; }
            else { if (!(c = mu_decode(p, cse, &v[j]))) goto bad; p += c; }
        }
        if (!(c = mu_decode(p, cse, &len))) goto bad;          /* the action */
        p += c;
        if (!v[2]) continue;                                    /* no landing pad: unwinding passes on */
        if (v[0] > end - fn || v[1] > end - fn - v[0] || v[2] >= end - fn) goto bad;
        if (f->ncs % 16 == 0) {
            struct CallSite *g = realloc(f->cs, (f->ncs + 16) * sizeof *g);
            if (!g) return -1;
            f->cs = g;
        }
        f->cs[f->ncs].lo = fn + v[0]; f->cs[f->ncs].hi = fn + v[0] + v[1]; f->cs[f->ncs].pad = fn + v[2]; f->ncs++;
    }
    if (p == cse) return 0;
bad:
    f->ncs = 0;
    return 0;
}

/* The state a call leaves for the landing pad it may unwind to: what transfer() leaves after the
 * call (the callee may have written exposed slots before it threw), with rax and rdx (the
 * exception object and selector) unknown and no path conditions. */
static void unwind_state(RS *e) {
    e->k[REG_RAX] = e->k[REG_RDX] = RS_UNKNOWN;
    e->me &= (uint16_t)~((1u << REG_RAX) | (1u << REG_RDX));
    e->mf &= (uint16_t)~((1u << REG_RAX) | (1u << REG_RDX));
    e->np = 0; memset(e->ls, 0, sizeof e->ls);
}

/* A relative jump or conditional transfer (objc_x86_rel_transfer) and its target. */
static int rel_edge(const Ins *x, uint64_t *t) { int k = objc_x86_rel_transfer(x, t); return k == OBJC_REL_JMP || k == OBJC_REL_COND; }
static int rel_cond(const Ins *x) { uint64_t t; return objc_x86_rel_transfer(x, &t) == OBJC_REL_COND; }

/* The direct edges out of block b, given st, the state after its last instruction: up to two
 * successors (fallthrough first, then the branch target) and the state each edge carries. A BOOL
 * test -- `test r8, r8` of a register holding a recent dispatch's result (or a byte copy of it),
 * then jz/jnz -- adds its outcome: the taken edge of jz is NO, of jnz YES, the fallthrough the
 * other. ah..bh (no REX, register 4..7) are not low bytes. Jump-table and landing-pad entries are
 * not direct edges (flow_build adds them). */
static int block_edges(const Slice *s, const Flow *f, const uint8_t *base, uint64_t sect_addr, const uint64_t *ips,
                       const Ins *ins, size_t n, size_t b, const RS *st, size_t succ[2], RS edge[2]) {
    size_t last = f->bstart[b + 1] - 1;
    int ns = 0, taken_val = -1, li = -1;
    uint64_t gsite = 0, tg;
    const Ins *x = &ins[last];
    if (last > f->bstart[b]) {
        const Ins *t = &ins[last - 1];
        int jz = (x->map == 0 && x->op == 0x74) || (x->map == 1 && x->op == 0x84);
        int jnz = (x->map == 0 && x->op == 0x75) || (x->map == 1 && x->op == 0x85);
        if ((jz || jnz) && t->map == 0 && t->op == 0x84 && t->modrm && t->mod == 3 && t->reg == t->rm &&
            !(t->rex & 8) && (t->rex || t->rm < 4) && (st->k[t->rm] == RS_SEND || st->k[t->rm] == RS_BOOL)) {
            int q;
            gsite = st->va[t->rm];
            for (q = 0; q < 4; q++) if (st->ls[q].site && st->ls[q].site == gsite) { li = q; break; }
            if (li >= 0) taken_val = jnz;
        }
    }
    if (!no_fallthrough(s, base, sect_addr, ips, ins, last) && b + 1 < f->nb) {
        edge[ns] = *st;
        if (taken_val >= 0) pred_add(&edge[ns], gsite, !taken_val, st->ls[li].k, st->ls[li].va);
        succ[ns++] = b + 1;
    }
    if (rel_edge(x, &tg)) {
        long j = tg >= ips[0] && tg < ins[n - 1].next ? index_of(ips, n, tg) : -1;
        if (j >= 0) {
            edge[ns] = *st;
            if (taken_val >= 0) pred_add(&edge[ns], gsite, taken_val, st->ls[li].k, st->ls[li].va);
            succ[ns++] = f->blk[j];
        }
    }
    return ns;
}

static int flow_build(const Slice *s, Flow *f, const uint8_t *base, uint64_t sect_addr, const uint64_t *ips, const Ins *ins, size_t n) {
    uint8_t *leader = calloc(n + 1, 1), *direct = NULL, *inq = NULL;
    size_t i, b, *queue = NULL, qh = 0, qt = 0, qn = 0;   /* ring of nb slots; inq keeps qn <= nb */
    int pass;
    f->built = 1; f->ok = 0; f->n = n; f->ijump = 0;
    if (!leader) return -1;
    frame_setup(f, ins, n);
    f->bounded = 0; f->next = 0; f->nwild = 0;
    if (f->frame) rsp_setup(f, ins, n);
    leader[0] = 1;
    for (i = 0; i < n; i++) {
        const Ins *x = &ins[i];
        uint64_t t;
        if (rel_edge(x, &t)) {
            if (t >= ips[0] && t < ins[n - 1].next) {
                long j = index_of(ips, n, t);
                if (j < 0) { free(leader); return 0; }
                leader[j] = 1;
            }
        }
        if (i + 1 < n && (rel_cond(x) || no_fallthrough(s, base, sect_addr, ips, ins, i))) leader[i + 1] = 1;
        if ((objc_x86_is_ff(x, 4) || objc_x86_is_ff(x, 5)) && !x->riprel && !jt_has(s, ips[i])) f->ijump = 1;
    }
    for (i = 0; i < s->njt; i++) {
        long j = index_of(ips, n, s->jt[i].target);
        if (j >= 0) leader[j] = 1;
    }
    for (i = 0; i < s->ndjt; i++) {
        long j = index_of(ips, n, s->djt[i].target);
        if (j >= 0) leader[j] = 1;
    }
    if (lsda_sites(s, f, ips[0], ins[n - 1].next) < 0) { free(leader); return -1; }
    for (i = 0; i < f->ncs; i++) {   /* a pad that is not an instruction here: the LSDA is not this code's */
        long j = index_of(ips, n, f->cs[i].pad);
        if (j < 0) { f->ncs = 0; break; }
        leader[j] = 1;
    }
    f->blk = malloc(n * sizeof *f->blk); f->bstart = malloc((n + 1) * sizeof *f->bstart);
    if (!f->blk || !f->bstart) { free(leader); return -1; }
    for (i = 0, b = 0; i < n; i++) { if (leader[i]) f->bstart[b++] = i; f->blk[i] = b - 1; }
    f->nb = b; f->bstart[b] = n;
    if (!(f->lpad = calloc(f->nb, 1)) || !(f->plain = calloc(f->nb, 1)) || !(f->seed = calloc(f->nb, 1))) { free(leader); return -1; }
    for (i = 0; i < f->ncs; i++) f->lpad[f->blk[index_of(ips, n, f->cs[i].pad)]] = 1;
    f->in = malloc(f->nb * sizeof *f->in);
    direct = calloc(f->nb, 1); inq = calloc(f->nb, 1); queue = malloc(f->nb * sizeof *queue);
    if (!f->in || !direct || !inq || !queue) { free(leader); free(direct); free(inq); free(queue); return -1; }
    for (pass = 0; ; pass++) {
    for (b = 0; b < f->nb; b++) rs_all(&f->in[b], RS_UNDEF, LO_NONE);
    for (i = 0; i < n; i++) {   /* blocks something reaches by a direct edge or fallthrough */
        const Ins *x = &ins[i];
        uint64_t t;
        if (rel_edge(x, &t)) {
            long j = t >= ips[0] && t < ins[n - 1].next ? index_of(ips, n, t) : -1;
            if (j >= 0) direct[f->blk[j]] = 1;
        }
        if (i + 1 < n && leader[i + 1] && !no_fallthrough(s, base, sect_addr, ips, ins, i)) direct[f->blk[i + 1]] = 1;
    }
    for (i = 0; i < s->njt; i++) {   /* an inline jump table's targets: reached from its jmp */
        long j = index_of(ips, n, s->jt[i].target);
        if (j >= 0) direct[f->blk[j]] = 1;
    }
    /* Seed the entry -- its argument registers named, no frame address escaped yet -- and every
     * block nothing reaches directly, which starts fully unknown with the whole frame exposed;
     * except alignment padding (only NOPs) after an unconditional transfer, which is unreachable
     * rather than unknown, and an LSDA landing pad in a function with no indirect jump that could
     * be a jump table: only the unwinder enters it, from the calls its call-site ranges cover,
     * so it starts from what those calls leave (below) and nothing else. */
    for (b = 0; b < f->nb; b++) {
        int pad = b != 0;
        for (i = f->bstart[b]; pad && i < f->bstart[b + 1]; i++)
            pad = (ins[i].map == 0 && ins[i].op == 0x90 && !(ins[i].rex & 1)) || (ins[i].map == 1 && ins[i].op == 0x1F);
        if (b == 0 || (!direct[b] && !pad && !(f->lpad[b] && !f->ijump))) {
            rs_all(&f->in[b], RS_UNKNOWN, b == 0 ? LO_NONE : LO_ALL);
            f->in[b].wlo = b != 0 ? LO_ALL : LO_NONE;   /* a frame address may arrive unseen */
            if (b) leader[f->bstart[b]] = 2;   /* seeded: reached only indirectly */
            if (b == 0) {
                static const int args[] = { REG_RDI, REG_RSI, REG_RDX, REG_RCX, 8, 9 };
                for (i = 0; i < 6; i++) { f->in[0].k[args[i]] = RS_ARG; f->in[0].va[args[i]] = i; }
            }
            queue[qt] = b; qt = (qt + 1) % f->nb; qn++; inq[b] = 1;
        }
    }
    for (b = 0; b < f->nb; b++) {
        f->plain[b] = b != 0 && leader[f->bstart[b]] != 2 && !f->lpad[b];
        f->seed[b] = b != 0 && leader[f->bstart[b]] == 2;
    }
    for (i = 0; i < s->njt; i++) {
        long j = index_of(ips, n, s->jt[i].target);
        if (j >= 0) f->plain[f->blk[j]] = 0;
    }
    for (i = 0; i < s->ndjt; i++) {   /* entered from an unfollowed table's jmp too: not by direct edges only */
        long j = index_of(ips, n, s->djt[i].target);
        if (j >= 0) f->plain[f->blk[j]] = 0;
    }
    for (;;) {
    uint16_t u = 0;
    uint64_t ums = 0;
    while (qn) {
        RS st, pre;
        size_t last;
        b = queue[qh]; qh = (qh + 1) % f->nb; qn--; inq[b] = 0;
        st = f->in[b];
        pre = st;
        for (i = f->bstart[b]; i < f->bstart[b + 1]; i++) {
            if (i + 1 == f->bstart[b + 1]) pre = st;   /* before the block's last instruction */
            transfer(s, f, &st, &ins[i], ips[i], base + (ips[i] - sect_addr));
        }
        last = f->bstart[b + 1] - 1;
        {
            size_t succ[2]; int ns, k;
            RS edge[2];
            const Ins *x = &ins[last];
            ns = block_edges(s, f, base, sect_addr, ips, ins, n, b, &st, succ, edge);
            for (k = 0; k < ns; k++)
                if (rs_meet(&f->in[succ[k]], &edge[k]) && !inq[succ[k]]) {
                    queue[qt] = succ[k]; qt = (qt + 1) % f->nb; qn++; inq[succ[k]] = 1;
                }
            if (objc_x86_is_ff(x, 4) && x->mod == 3) {   /* an inline jump table: every target gets the state at its jmp */
                size_t c;
                for (c = 0; c < s->njt; c++) {
                    long j;
                    size_t tb;
                    if (s->jt[c].jmp != ips[last] || (j = index_of(ips, n, s->jt[c].target)) < 0) continue;
                    tb = f->blk[j];
                    if (rs_meet(&f->in[tb], &pre) && !inq[tb]) { queue[qt] = tb; qt = (qt + 1) % f->nb; qn++; inq[tb] = 1; }
                }
                /* An unfollowed table (jt_settle): its jmp may go anywhere, which the seeded blocks
                 * below stand for; its own entries, reached directly too, get the state at the jmp. */
                for (c = 0; c < s->ndjt; c++) {
                    long j;
                    size_t tb;
                    if (s->djt[c].jmp != ips[last] || (j = index_of(ips, n, s->djt[c].target)) < 0) continue;
                    tb = f->blk[j];
                    if (rs_meet(&f->in[tb], &pre) && !inq[tb]) { queue[qt] = tb; qt = (qt + 1) % f->nb; qn++; inq[tb] = 1; }
                }
            }
        }
    }
    /* An in-function indirect jump (a jump table) may carry an entry point in a register to the
     * blocks seeded unknown: they start with every register some such jump may carry it in, so
     * entry_escapes sees the uses there. A jump through a register holding an entry point on every
     * path, or through a GOT slot, is a tail call, not a jump table. */
    for (b = 0; b < f->nb; b++) {
        RS st = f->in[b];
        const Ins *x = &ins[f->bstart[b + 1] - 1];
        if (!st.reached || !objc_x86_is_ff(x, 4) || x->riprel || jt_has(s, ips[f->bstart[b + 1] - 1])) continue;
        /* the state at the jump: an entry point the block itself loads is carried too */
        for (i = f->bstart[b]; i + 1 < f->bstart[b + 1]; i++) transfer(s, f, &st, &ins[i], ips[i], base + (ips[i] - sect_addr));
        if (!(st.me || st.ms) || (x->mod == 3 && st.k[x->rm] == RS_ENTRY)) continue;
        u |= st.me; ums |= st.ms;
    }
    for (b = 1; b < f->nb; b++)
        if (leader[f->bstart[b]] == 2 && ((f->in[b].me | u) != f->in[b].me || (f->in[b].ms | ums) != f->in[b].ms)) {
            f->in[b].me |= u; f->in[b].ms |= ums;
            if (!inq[b]) { queue[qt] = b; qt = (qt + 1) % f->nb; qn++; inq[b] = 1; }
        }
    /* Landing pads: the unwinder enters one from a call inside a call-site range that names it
     * (the return address less one lies in the range), with the callee-saved registers and the
     * frame as that call left them (System V ABI; the LSDA is the function's own table). Each
     * such call's state after it, less rax/rdx and path conditions, meets into the pad. */
    for (b = 0; f->ncs && b < f->nb; b++) {
        RS st = f->in[b];
        if (!st.reached) continue;
        for (i = f->bstart[b]; i < f->bstart[b + 1]; i++) {
            const Ins *x = &ins[i];
            transfer(s, f, &st, x, ips[i], base + (ips[i] - sect_addr));
            if (is_call_any(x)) {
                size_t c;
                for (c = 0; c < f->ncs; c++)
                    if (x->next - 1 >= f->cs[c].lo && x->next - 1 < f->cs[c].hi) {
                        size_t pb = f->blk[index_of(ips, n, f->cs[c].pad)];
                        RS e = st;
                        unwind_state(&e);
                        if (rs_meet(&f->in[pb], &e) && !inq[pb]) { queue[qt] = pb; qt = (qt + 1) % f->nb; qn++; inq[pb] = 1; }
                    }
            }
        }
    }
    if (!qn) break;
    }
    if (pass || !f->frame) break;
    {   /* the frame's escapes, from this solution; only spilled selectors are worth a second one */
        int spills = 0, supers = 0;
        if (frame_scan(s, f, base, sect_addr, ips, ins, n, &spills, &supers) < 0) { free(leader); free(direct); free(inq); free(queue); return -1; }
        if (!spills && !f->next && !supers) break;
        f->bounded = 1;
    }
    }
    free(leader); free(direct); free(inq); free(queue);
    f->ok = 1;
    return 0;
}

/* The value register r holds on entry to instruction `at`: its RS_* kind (RS_UNKNOWN when
 * nothing is known), with *va and *def set; -1 when out of memory. */
static int reg_value(const Slice *s, Flow *f, const uint8_t *base, uint64_t sect_addr,
                     const uint64_t *ips, const Ins *ins, size_t n, size_t at, int r,
                     uint64_t *va, uint64_t *def) {
    RS st;
    size_t i, b;
    if (!f->built && flow_build(s, f, base, sect_addr, ips, ins, n) < 0) return -1;
    if (!f->ok) return RS_UNKNOWN;
    b = f->blk[at];
    st = f->in[b];
    if (!st.reached) return RS_UNKNOWN;
    for (i = f->bstart[b]; i < at; i++) transfer(s, f, &st, &ins[i], ips[i], base + (ips[i] - sect_addr));
    *va = st.va[r]; *def = st.def[r];
    return st.k[r] == RS_UNDEF ? RS_UNKNOWN : st.k[r];
}

/* The path conditions on entry to instruction `at` (report.h ObjcCond); 0, or -1 out of memory. */
static int conds_at(const Slice *s, Flow *f, const uint8_t *base, uint64_t sect_addr,
                    const uint64_t *ips, const Ins *ins, size_t n, size_t at, ObjcCond *out, size_t *nout) {
    RS st;
    size_t i, b;
    *nout = 0;
    if (!f->built && flow_build(s, f, base, sect_addr, ips, ins, n) < 0) return -1;
    if (!f->ok) return 0;
    b = f->blk[at];
    st = f->in[b];
    if (!st.reached) return 0;
    for (i = f->bstart[b]; i < at; i++) transfer(s, f, &st, &ins[i], ips[i], base + (ips[i] - sect_addr));
    for (i = 0; i < st.np; i++) { out[i].site = st.p[i].site; out[i].value = st.p[i].val; }
    *nout = st.np;
    return 0;
}

/* Merged calls. A compiler may merge sends from several paths into one call (Apple clang 21 -Os
 * tail-merges `c ? [[x mutableCopy] autorelease] : [NSMutableDictionary dictionary]`: each path
 * loads its own selector reference's address and receiver, and the join loads the selector
 * through that address and calls). At the join the paths disagree, so the meet has no selector or
 * no receiver. The call is then read once per incoming path instead: the state on entry to it
 * along each direct edge into its block -- the predecessor's state on that edge, conditions
 * included, carried through the block -- when that block is entered by direct edges only
 * (not the entry, a block reached only indirectly, a landing pad or a jump-table case), by 2 to
 * NPATH of them from distinct instructions. The edges are exactly those the meet took, so each
 * path's operands are what that path brings, and together they are every way the call is reached.
 * Sorted by the predecessor's last instruction, which names the path. */
#define NPATH 8
typedef struct { uint64_t from; RS st; } PathIn;
static int path_states(const Slice *s, Flow *f, const uint8_t *base, uint64_t sect_addr,
                       const uint64_t *ips, const Ins *ins, size_t n, size_t at, PathIn *out, size_t *nout) {
    size_t b, p, i, np = 0;
    *nout = 0;
    if (!f->built && flow_build(s, f, base, sect_addr, ips, ins, n) < 0) return -1;
    if (!f->ok) return 0;
    b = f->blk[at];
    if (!f->plain[b] || !f->in[b].reached) return 0;
    for (p = 0; p < f->nb; p++) {
        RS st, edge[2];
        size_t succ[2], q;
        int ns, e;
        uint64_t from;
        if (!f->in[p].reached) continue;
        st = f->in[p];
        for (i = f->bstart[p]; i < f->bstart[p + 1]; i++) transfer(s, f, &st, &ins[i], ips[i], base + (ips[i] - sect_addr));
        ns = block_edges(s, f, base, sect_addr, ips, ins, n, p, &st, succ, edge);
        from = ips[f->bstart[p + 1] - 1];
        for (e = 0; e < ns; e++) {
            if (succ[e] != b) continue;
            if (np == NPATH) return 0;
            for (q = 0; q < np; q++) if (out[q].from == from) return 0;   /* a branch to the next instruction */
            out[np].from = from; out[np].st = edge[e]; np++;
        }
    }
    if (np < 2) return 0;
    for (p = 0; p < np; p++)
        for (i = f->bstart[b]; i < at; i++) transfer(s, f, &out[p].st, &ins[i], ips[i], base + (ips[i] - sect_addr));
    for (p = 1; p < np; p++) {
        PathIn t = out[p];
        for (i = p; i > 0 && out[i - 1].from > t.from; i--) out[i] = out[i - 1];
        out[i] = t;
    }
    *nout = np;
    return 0;
}

/* A selector operand the report can name. */
static int sel_named(const ObjcValue *v) {
    return v->form == OBJC_VAL_SEL_CACHE || ((v->form == OBJC_VAL_SELREF || v->form == OBJC_VAL_SEL_LITERAL ||
                                              v->form == OBJC_VAL_SEL_NSSTRING) && v->text);
}

static const char *REGNAME[16] = { "rax", "rcx", "rdx", "rbx", "rsp", "rbp", "rsi", "rdi",
                                   "r8", "r9", "r10", "r11", "r12", "r13", "r14", "r15" };

/* Whether the relative jump or conditional transfer at i may leave the function. */
static int tail_jump(const uint8_t *base, uint64_t sect_addr, const uint64_t *ips, const Ins *ins, size_t n, size_t i) {
    uint64_t t;
    int k = objc_x86_rel_transfer(&ins[i], &t);
    (void)base; (void)sect_addr;
    return (k == OBJC_REL_JMP || k == OBJC_REL_COND) && (t < ips[0] || t >= ins[n - 1].next);
}

/* A function that loads an objc entry point from its GOT slot into a register (modern -Os code
 * hoists the load and calls through the register again and again) is followed only when every
 * use of that register, on every path, is a call or jump through it while it holds that entry
 * point on every path, or a 64-bit copy of it to another register (Apple clang 6 tail-calls
 * `mov rax, rbx; pop rbx; jmp rax`), whose uses the same rule then governs. Refused, at the
 * instruction: any other read -- a spill, an address formed from it, an operand of anything else,
 * a copy where some path left another value --, a call through it where some path left another
 * value, the value in an argument register at another call or jump, or in
 * rax/rdx at a return. Without the function's direct control flow nothing is followed. A refusal's
 * detail names what this reader knows of it: why a send's bound is unknown (call_arg_regs), the
 * address a store to a global writes, a register the method's own type encoding returns nothing in
 * (method_ret), or that the register is as an indirect jump this reader does not follow brought it
 * (a block flow_build seeded). Each stays cannot-measure. */
/* Bytes an instruction may read at its memory operand; 64 when this module does not know the
 * form (more than any read here). */
static int64_t read_width(const Ins *x) {
    int op = x->op;
    if (x->map == 0) {
        if ((op <= 0x3F && !(op & 1) && (op & 7) <= 3) || op == 0x84 || op == 0x86 || op == 0x8A || op == 0x80 ||
            op == 0xC0 || op == 0xD0 || op == 0xD2 || op == 0xF6 || op == 0xFE)
            return 1;
        if ((op <= 0x3F && (op & 1) && (op & 7) <= 3) || op == 0x85 || op == 0x87 || op == 0x8B || op == 0x81 ||
            op == 0x83 || op == 0xC1 || op == 0xD1 || op == 0xD3 || op == 0xF7 || op == 0xFF || op == 0x69 || op == 0x6B)
            return x->rex & 8 ? 8 : x->p66 ? 2 : 4;
        if (op == 0x63) return 4;
        return 64;
    }
    if (x->map == 1) {
        if (op == 0xB6 || op == 0xBE) return 1;
        if (op == 0xB7 || op == 0xBF) return 2;
        if ((op >= 0x40 && op <= 0x4F) || op == 0xAF) return x->rex & 8 ? 8 : x->p66 ? 2 : 4;
        if (op == 0x10 || (op >= 0x51 && op <= 0x5F)) return x->f2 ? 8 : x->f3 ? 4 : 16;
        if (op == 0x2E || op == 0x2F) return x->p66 ? 8 : 4;
        if (op == 0x12 || op == 0x16 || (op == 0x7E && x->f3)) return 8;
        if (op == 0x6E) return x->rex & 8 ? 8 : 4;
        if (op == 0x28 || op == 0x6F) return 16;
    }
    return 64;
}

/* Whether an instruction with a memory operand writes it and never reads it. */
static int mem_write_only(const Ins *x) {
    if (x->map == 0) return x->op == 0x88 || x->op == 0x89 || x->op == 0xC6 || x->op == 0xC7 || x->op == 0x8D;
    if (x->map == 1) return x->op == 0x11 || x->op == 0x29 || x->op == 0x2B || x->op == 0x7F || x->op == 0xE7 ||
                            x->op == 0x13 || x->op == 0x17 || x->op == 0xD6 || (x->op >= 0x90 && x->op <= 0x9F);
    return 0;
}

/* The lowest slot index with an `ms` bit at or above the escaped extent `lo`, or -1. */
static int exposed_entry_slot(const Flow *f, const RS *r) {
    size_t i;
    for (i = 0; i < f->nslot; i++) if ((r->ms & (1ull << i)) && f->slot[i] >= r->lo) return (int)i;
    return -1;
}

static void operand_of(const Slice *s, int kd, uint64_t va, uint64_t def, ObjcValue *v, char *buf, size_t bufsz);

/* "Argument registers" (header): how many of rdi, rsi, rdx, rcx, r8, r9 call or tail jump X, in state ST,
 * may read as arguments. A send through an objc dispatch import -- a call or jump through the entry point
 * in a register, a GOT call, or a direct call to its stub -- whose selector ST names takes
 * objc_selector_gprs (the _stret forms shift by a hidden result pointer); *sel then names the selector
 * and *stret is set, so the caller can record what it relied on. Any other import takes
 * objc_function_gprs when the floor catalog knows it and the import binds to the system library its
 * declaration lives in (objc_import_gprs). Everything else, or an unbounded answer, is six. */
static int call_arg_regs(const Slice *s, const RS *st, const Ins *x, uint64_t ip, const uint8_t *at,
                         char *sel, size_t selsz, int *stret, char *why, size_t whysz) {
    uint64_t target;
    const Ptr *p;
    int recv, sr, arg, n;
    *sel = 0; *stret = 0; *why = 0;
    (void)at;
    if (objc_x86_rel_transfer(x, &target)) ;
    else if ((objc_x86_is_ff(x, 2) || objc_x86_is_ff(x, 4)) && x->riprel) target = x->riptarget;
    else if ((objc_x86_is_ff(x, 2) || objc_x86_is_ff(x, 4)) && x->mod == 3 && st->k[x->rm] == RS_ENTRY) target = st->va[x->rm];
    else return 6;
    if (!(p = find_ptr(s->ptrs, s->nptrs, target)) || !p->name) return 6;
    if (p->role == IMP_DISPATCH) {
        ObjcValue v;
        const Cache *c;
        const char *name = NULL;
        dispatch_regs(p->name, &recv, &sr, &arg);
        if (sr < 0) return 6;
        operand_of(s, st->k[sr], st->va[sr], st->def[sr], &v, sel, selsz);
        if (v.form == OBJC_VAL_SELREF || v.form == OBJC_VAL_SEL_LITERAL || v.form == OBJC_VAL_SEL_NSSTRING) name = v.text;
        else if (v.form == OBJC_VAL_SEL_CACHE && (c = cache_at(s, v.ref)) && c->kind == 1 && c->literal &&
                 strlen(c->literal) < selsz)
            name = strcpy(sel, c->literal);
        if (!name) { *sel = 0; snprintf(why, whysz, "%s", "this send's selector is not known"); return 6; }
        *stret = strstr(p->name, "_stret") != NULL;
        n = objc_selector_gprs(s->a, sel, *stret);
        if (n < 0) {
            const char *w = objc_selector_unbounded_why(s->a, sel);
            if (w && !strcmp(w, "variadic")) snprintf(why, whysz, "a declaration of %s is variadic", sel);
            else if (w && !strcmp(w, "undeclared")) snprintf(why, whysz, "no declaration of %s was known when this send was read", sel);
            else if (w && !strcmp(w, "oversix")) snprintf(why, whysz, "a declaration of %s takes more than six argument registers", sel);
            else if (w && !strcmp(w, "uncounted")) snprintf(why, whysz, "a declaration of %s takes argument registers this reader does not count", sel);
        }
    } else
        n = objc_import_gprs(s->a, p->name, p->lib);
    if (n < 0) { *sel = 0; return 6; }
    return n;
}

/* At call or tail jump X in state ST, where LIVE may hold the entry point and THROUGH is the register
 * called through: the index in rdi, rsi, rdx, rcx, r8, r9 of the first register that may carry it as an
 * argument (call_arg_regs), with *why naming why a send's bound is unknown ("" when it is known or the
 * callee is not a send); -1 when none may; -2 when a reliance it records fails the analysis. */
static int arg_escape(Slice *s, const RS *st, uint16_t live, uint16_t through, const Ins *x, uint64_t ip,
                      const uint8_t *at, char *why, size_t whysz) {
    static const int args[] = { REG_RDI, REG_RSI, REG_RDX, REG_RCX, 8, 9 };
    char sel[MAX_LITERAL];
    int j, stret, nargs = call_arg_regs(s, st, x, ip, at, sel, sizeof sel, &stret, why, whysz);
    for (j = 0; j < 6; j++)
        if ((live & (1u << args[j])) && !(through & (1u << args[j]))) {
            if (j < nargs) return j;
            /* Left out by a selector's bound: a declaration noted later must not raise it. */
            if (*sel && objc_rely_selector_gprs(s->a, sel, stret, j, REGNAME[args[j]], s->slice, ip)) return -2;
        }
    return -1;
}

static void entry_escapes(Slice *s, Flow *f, const uint8_t *base, uint64_t sect_addr, uint64_t fn_start,
                          const uint64_t *ips, const Ins *ins, size_t n) {
    static const int args[] = { REG_RDI, REG_RSI, REG_RDX, REG_RCX, 8, 9 };
    size_t b, i;
    if (!f->built && flow_build(s, f, base, sect_addr, ips, ins, n) < 0) { fail(s, "out-of-memory", fn_start, "%s", "flow"); return; }
    if (!f->ok) { fail(s, "indirect-objc-entry", fn_start, "%s", "objc entry point loaded in a function whose control flow is not followed"); return; }
    for (b = 0; b < f->nb; b++) {
        RS st = f->in[b];
        /* Registers still as the seed of a block nothing reaches directly left them: what an
         * indirect jump this reader does not follow brings (flow_build), for the error's detail. */
        uint16_t fresh = f->seed[b] ? 0xFFFF : 0;
        if (!st.reached) continue;
        if (exposed_entry_slot(f, &st) >= 0)
            fail(s, "indirect-objc-entry", ips[f->bstart[b]], "%s",
                 "objc entry point spilled to a frame slot that a frame address escaped on some path may reach");
        for (i = f->bstart[b]; i < f->bstart[b + 1]; i++) {
            const Ins *x = &ins[i];
            uint16_t live = st.me, through = 0, hit;
            int j, r = -1, was_exposed = exposed_entry_slot(f, &st) >= 0;
            const char *how = NULL;
            char why[MAX_LITERAL + 96];
            *why = 0;
            if (st.ms && x->modrm && x->mod != 3 && !x->riprel && !mem_write_only(x)) {
                /* A spilled entry point leaves its slot only through a 64-bit reload into a register. */
                int mb = x->sib ? x->sibbase : x->rm, mi = x->sib ? x->sibindex : -1, si = -1;
                int64_t lo = 0, hi = 0;
                int known = 1;
                size_t q;
                if (x->dispscaled && (mb == REG_RSP || mb == REG_RBP || mi == REG_RSP || mi == REG_RBP)) { lo = INT64_MIN / 2; hi = INT64_MAX / 2; }
                else if (x->dispscaled) known = 0;
                else if (frame_operand(f, x)) { lo = x->mdisp; hi = lo + read_width(x); si = slot_of(f, x->mdisp); }
                else if (mb == REG_RSP && mi < 0 && f->rsp_fixed) { lo = f->rsp_off + x->mdisp; hi = lo + read_width(x); }
                else if (mb == REG_RSP || mb == REG_RBP || mi == REG_RSP || mi == REG_RBP) { lo = INT64_MIN / 2; hi = INT64_MAX / 2; }
                else known = 0;   /* through another register: the escaped-extent check below governs */
                if (known && !(x->map == 0 && x->op == 0x8B && (x->rex & 8) && si >= 0 && (st.ms & (1ull << si))))
                    for (q = 0; q < f->nslot; q++)
                        if ((st.ms & (1ull << q)) && f->slot[q] + 8 > lo && f->slot[q] < hi) {
                            char msg[160];
                            snprintf(msg, sizeof msg, "objc entry point spilled to [rbp%+d] is read other than by a reload into a register", (int)f->slot[q]);
                            fail(s, "indirect-objc-entry", ips[i], "%s", msg);
                            break;
                        }
            }
            if (live) {
                if (x->map == 0 && x->op == 0x89 && (x->rex & 8) && x->modrm && x->mod != 3 && frame_operand(f, x) &&
                    (live & (1u << x->reg))) {
                    /* A spill: the slot then carries the entry point (transfer, `ms`) to its reloads. */
                    int si = slot_of(f, x->mdisp);
                    r = x->reg;
                    if (si < 0) how = "is spilled to a frame slot this reader does not follow";
                    else if (st.k[x->reg] != RS_ENTRY) how = "is spilled where another path left a different value";
                    else if (!f->rsp_fixed || f->slot[si] < f->rsp_off) how = "is spilled outside the function's fixed frame";
                    else if (f->slot[si] >= st.lo) how = "is spilled to a frame slot an escaped frame address may reach";
                    else live &= (uint16_t)~(1u << x->reg);
                }
            }
            if (live) {
                if (!how && (objc_x86_is_ff(x, 2) || objc_x86_is_ff(x, 4)) && x->mod == 3) {
                    through = (uint16_t)(1u << x->rm);
                    if ((live & through) && st.k[x->rm] != RS_ENTRY) { r = x->rm; how = "is called through where another path left a different value"; }
                }
                if (!how && x->map == 0 && (x->op == 0x89 || x->op == 0x8B) && x->modrm && x->mod == 3 && (x->rex & 8)) {
                    int src = x->op == 0x89 ? x->reg : x->rm;   /* a register copy (an epilogue's tail call) */
                    if (st.k[src] == RS_ENTRY) live &= (uint16_t)~(1u << src);
                }
                if (!how && (hit = gpr_reads(x) & live)) {
                    for (r = 0; !(hit & (1u << r)); r++) ;
                    how = "is read other than to call through it (a spill, a copy or an escape)";
                    if (x->map == 0 && x->op == 0x89 && x->modrm && x->mod != 3 && x->riprel && x->reg == r)
                        snprintf(why, sizeof why, "stored to memory at 0x%llx", (unsigned long long)x->riptarget);
                }
                if (!how && (is_call_any(x) || (objc_x86_is_ff(x, 4) && !jt_has(s, ips[i])) || objc_x86_is_ff(x, 5) ||
                             tail_jump(base, sect_addr, ips, ins, n, i))) {
                    const uint8_t *at = base + (ips[i] - sect_addr);
                    j = arg_escape(s, &st, live, through, x, ips[i], at, why, sizeof why);
                    if (j >= 0) {
                        /* Merged calls: a send whose paths disagree on its selector is read once per
                         * path, each path's entry-point registers against that path's own bound. */
                        PathIn pin[NPATH];
                        size_t np, q;
                        if (path_states(s, f, base, sect_addr, ips, ins, n, i, pin, &np) < 0)
                            { fail(s, "out-of-memory", ips[i], "%s", "flow"); return; }
                        for (q = 0, j = np >= 2 ? -1 : j; q < np && np >= 2 && j < 0; q++)
                            j = arg_escape(s, &pin[q].st, pin[q].st.me, through, x, ips[i], at, why, sizeof why);
                        /* A split call: the paths, not the call, are what lack a selector. */
                        if (np >= 2 && j >= 0 && !strcmp(why, "this send's selector is not known"))
                            snprintf(why, sizeof why, "%s", "this send's selector is not known on every path");
                    }
                    if (j == -2) { s->status = OBJC_CANNOT_MEASURE; return; }
                    if (j >= 0) { r = args[j]; how = "is passed as an argument"; } else *why = 0;
                }
                if (!how && x->map == 0 && (x->op == 0xC3 || x->op == 0xC2) && (live & ((1u << REG_RAX) | (1u << REG_RDX)))) {
                    int ret = method_ret(s, fn_start);
                    r = live & (1u << REG_RAX) ? REG_RAX : REG_RDX; how = "is returned";
                    /* Named, not modeled: the IMP may be reached other than as this method. */
                    if (ret == RET_NONE || (ret == RET_RAX && r == REG_RDX))
                        snprintf(why, sizeof why, "the method's type encoding returns nothing in %s", REGNAME[r]);
                }
            }
            if (how && !*why && r >= 0 && f->ijump && (fresh & (1u << r)))
                snprintf(why, sizeof why, "%s", "in code reached only through an indirect jump this reader does not follow");
            if (how) {
                char msg[MAX_LITERAL + 256];
                snprintf(msg, sizeof msg, "objc entry point in %s %s%s%s", REGNAME[r], how, *why ? ": " : "", why);
                fail(s, "indirect-objc-entry", ips[i], "%s", msg);
            }
            transfer(s, f, &st, x, ips[i], base + (ips[i] - sect_addr));
            if (is_call_any(x)) fresh &= (uint16_t)~CALLER_SAVED;
            else for (j = 0; j < 16; j++) if (may_write(x, j)) fresh &= (uint16_t)~(1u << j);
            /* A frame address escaping (a lea at or below the slot) while the slot may hold an entry
             * point: code holding the address may read it (macho-reader.c header, frame slots). */
            if (!was_exposed && exposed_entry_slot(f, &st) >= 0)
                fail(s, "indirect-objc-entry", ips[i], "%s",
                     "objc entry point spilled to a frame slot that this frame address escape may reach");
        }
    }
}

static int note_fetch_arg(Slice *s, uint64_t ip) {
    if (s->nfas == s->capfas) {
        uint64_t *g = realloc(s->fetch_arg_sites, (s->capfas = s->capfas ? s->capfas * 2 : 128) * sizeof *g);
        if (!g) return fail(s, "out-of-memory", ip, "%s", "fetch sites");
        s->fetch_arg_sites = g;
    }
    s->fetch_arg_sites[s->nfas++] = ip;
    return 0;
}

static int is_code_sect(const Sect *x) {
    uint8_t type = x->flags & SECTION_TYPE;
    return (x->flags & (S_ATTR_PURE_INSTRUCTIONS | S_ATTR_SOME_INSTRUCTIONS)) && type != S_SYMBOL_STUBS;
}

/* The objc-relevant thing an address names: stub/GOT entry with a non-OTHER role, a cache, a
 * fetch function, or a selref/classref slot. */
static int interesting_target(Slice *s, uint64_t t) {
    const Ptr *p = find_ptr(s->ptrs, s->nptrs, t);
    const Sect *x;
    if (p && p->role != IMP_OTHER) return 1;
    if (find_cache(s, t) || is_fetch(s, t)) return 1;
    x = sect_of(s, t);
    return x && (!strcmp(x->sect, "__objc_selrefs") || !strcmp(x->sect, "__objc_classrefs") ||
                 !strcmp(x->sect, "__objc_superrefs"));
}

/* Undecodable bytes: refuse if any rel32 or rip-relative disp32 alignment could name an
 * objc-relevant address. The over-approximation is sound for direct references. */
static int sweep_undecodable(Slice *s, uint64_t lo, const uint8_t *code, uint64_t len) {
    uint64_t i;
    static const int tails[] = { 0, 1, 2, 4 };
    int attested = 0;
    for (i = 0; i + 4 <= len; i++) {
        int32_t d; int t;
        memcpy(&d, code + i, 4);
        for (t = 0; t < 4; t++) {
            uint64_t target = lo + i + 4 + (uint64_t)tails[t] + (uint64_t)(int64_t)d;
            if (interesting_target(s, target)) {
                char msg[1024];
                const char *why = NULL;
                if (s->a->map) {
                    int ok = objc_attest_window(s->a, lo + i, code + i, target, &why);
                    if (ok < 0) return s->status = OBJC_CANNOT_MEASURE;
                    if (ok) { attested = 1; continue; }
                    snprintf(msg, sizeof msg, "0x%llx (not attested: %s)", (unsigned long long)target, why);
                } else snprintf(msg, sizeof msg, "0x%llx", (unsigned long long)target);
                return fail(s, "undecodable-objc-reference", lo + i, "possible reference to %s", msg);
            }
        }
    }
    s->a->limit_undecoded_bytes += len;
    if (attested) s->a->limit_undecoded_attested += len;
    return 0;
}

static uint64_t dice_end(const Slice *s, uint64_t ip) {
    size_t lo = 0, hi = s->ndice;
    while (lo < hi) { size_t mid = lo + (hi - lo) / 2; if (s->dice[mid].lo <= ip) lo = mid + 1; else hi = mid; }
    if (lo && ip < s->dice[lo - 1].hi) return s->dice[lo - 1].hi;
    return 0;
}

/* A cache's literal, from a fetch call or an inlined fetch's store. Conflicting literals for
 * one static are refused. */
static int record_fetch(Slice *s, Cache *c, uint64_t site, const char *lit) {
    if (!c->literal) {
        if (!(c->literal = strdup(lit))) return fail(s, "out-of-memory", site, "%s", "literal");
        c->fetch_site = site;
    } else if (strcmp(c->literal, lit)) {
        c->conflict = 1;
        fail(s, "cache-literal-conflict", site, "%s", c->symbol);
        return 0;
    }
    return add_ev(s, OBJC_EV_CACHE_FETCH, site, c->addr, NULL, NULL, c->kind == 1 ? lit : NULL,
                  c->kind == 2 ? lit : NULL, c->symbol) ? -1 : 0;
}

/* A selector/class producer call: its name argument must be a C-string literal, a constant
 * CFString, or (for NS*FromString) NSString::from_str over literal bytes. */
static int producer_site(Slice *s, Flow *flow, const uint8_t *base, const Sect *x, const uint64_t *ips,
                         const Ins *ins, size_t n, size_t k, ImportRole role, const char *callee, uint64_t target) {
    char lit[MAX_LITERAL];
    uint64_t va = 0, def = 0, site = ips[k];
    int ns = role == IMP_SEL_PRODUCER_NSSTRING || role == IMP_CLASS_PRODUCER_NSSTRING;
    int sel = role == IMP_SEL_PRODUCER || role == IMP_SEL_PRODUCER_NSSTRING, ok = 0;
    int kd = reg_value(s, flow, base, x->addr, ips, ins, n, k, REG_RDI, &va, &def);
    if (kd < 0) return fail(s, "out-of-memory", site, "%s", "flow"), -1;
    if (!ns && kd == RS_CONST) ok = !literal_at(s, va, lit, sizeof lit);
    else if (ns && kd == RS_CONST) ok = !cfstring_at(s, va, lit, sizeof lit);
    else if (ns && kd == RS_NSSTR && def > 0 && def < sizeof lit) {
        const uint8_t *p = bytes_at(s, va, def);
        uint64_t i;
        ok = p != NULL;
        for (i = 0; ok && i < def; i++) ok = p[i] >= 0x21 && p[i] <= 0x7e;
        if (ok) { memcpy(lit, p, def); lit[def] = 0; }
    }
    if (!ok && role == IMP_SEL_PRODUCER && s->a->defer_computed_selectors)
        return add_ev(s, OBJC_EV_SEL_COMPUTED, site, 0, NULL, NULL, NULL, callee, NULL) ? -1 : 0;
    if (!ok) {
        fail(s, sel ? "computed-selector-producer" : "computed-class-producer", site,
             "%s argument is not a recognised literal", callee);
        return 0;
    }
    (void)target;
    return add_ev(s, sel ? OBJC_EV_SEL_REGISTER : OBJC_EV_CLASS_LOOKUP, site, va, sel ? NULL : lit, NULL,
                  sel ? lit : NULL, callee, NULL) ? -1 : 0;
}

/* A store into a cache static: only the result of a recognised literal producer of the
 * matching kind (an inlined fetch) is supported. */
static int cache_store(Slice *s, Flow *flow, const uint8_t *base, const Sect *x, const uint64_t *ips,
                       const Ins *ins, size_t n, size_t k, Cache *c) {
    uint64_t va, def, site = ips[k];
    char lit[MAX_LITERAL];
    int kd = reg_value(s, flow, base, x->addr, ips, ins, n, k, ins[k].reg, &va, &def);
    if (kd < 0) return fail(s, "out-of-memory", site, "%s", "flow"), -1;
    if ((kd != RS_SELLIT && kd != RS_CLASSLIT) || (kd == RS_SELLIT) != (c->kind == 1) ||
        literal_at(s, va, lit, sizeof lit)) {
        fail(s, "unrecognized-cache-store", site, "%s", c->symbol);
        return 0;
    }
    return record_fetch(s, c, site, lit) || note_fetch_arg(s, site) ? -1 : 0;
}

/* GOT loads of objc entry points into a register: a function with any is checked by entry_escapes. */
typedef struct { uint64_t ip; } Entry;

static int pending_entry(Slice *s, Entry **v, size_t *n, uint64_t ip) {
    Entry *g;
    size_t i;
    for (i = 0; i < *n; i++) if ((*v)[i].ip == ip) return 0;
    g = realloc(*v, (*n + 1) * sizeof **v);
    if (!g) return fail(s, "out-of-memory", ip, "%s", "entries");
    *v = g; g[*n].ip = ip; (*n)++;
    return 0;
}

/* A propagated register value as a report operand. Cache names are filled in after every fetch
 * site has been read (code()); reference slots and literals are named here. */
static void operand_of(const Slice *s, int kd, uint64_t va, uint64_t def, ObjcValue *v, char *buf, size_t bufsz) {
    const Cache *c;
    uint64_t p;
    int meta;
    v->ref = va; v->text = NULL;
    switch (kd) {
    case RS_CACHEVAL:
        c = cache_at(s, va);
        v->form = c && c->kind == 2 ? OBJC_VAL_CLASS_CACHE : OBJC_VAL_SEL_CACHE;
        break;
    case RS_SELREFV:
        v->form = OBJC_VAL_SELREF;
        if (!read64(s, va, &p) && !literal_at(s, p, buf, bufsz)) v->text = buf;
        break;
    case RS_CLASSREFV:
        v->form = OBJC_VAL_CLASSREF;
        if (!class_ref_name(s, va, buf, bufsz, &meta)) v->text = buf;
        break;
    case RS_SELLIT: case RS_CLASSLIT:
        v->form = kd == RS_SELLIT ? OBJC_VAL_SEL_LITERAL : OBJC_VAL_CLASS_LITERAL;
        if (!literal_at(s, va, buf, bufsz)) v->text = buf;
        break;
    case RS_SELNS: {
        const uint8_t *b = def > 0 && def < bufsz ? bytes_at(s, va, def) : NULL;
        uint64_t i;
        v->form = OBJC_VAL_SEL_NSSTRING;
        for (i = 0; b && i < def; i++) if (b[i] < 0x21 || b[i] > 0x7e) b = NULL;
        if (b) { memcpy(buf, b, def); buf[def] = 0; v->text = buf; }
        break;
    }
    case RS_SEND: v->form = OBJC_VAL_RESULT; break;
    case RS_ARG: v->form = OBJC_VAL_ARGUMENT; break;
    default: v->form = OBJC_VAL_UNKNOWN; v->ref = 0; break;
    }
}

/* Which registers a dispatch entry point takes its receiver, selector and first argument in:
 * the _stret forms shift by one; allocation/opt entry points have an implied selector. */
static void dispatch_regs(const char *callee, int *recv, int *sel, int *arg) {
    *recv = REG_RDI; *sel = REG_RSI; *arg = REG_RDX;
    if (strstr(callee, "_stret")) { *recv = REG_RSI; *sel = REG_RDX; *arg = REG_RCX; }
    else if (!strncmp(callee, "_objc_alloc", 11) || !strcmp(callee, "_objc_opt_new") ||
             !strcmp(callee, "_objc_opt_class") || !strcmp(callee, "_objc_opt_self")) { *sel = -1; *arg = -1; }
    else if (!strcmp(callee, "_objc_opt_isKindOfClass") || !strcmp(callee, "_objc_opt_respondsToSelector")) {
        *sel = -1; *arg = REG_RSI;
    }
}

/* The symbol naming the function that starts at `start`, or NULL. */
static const char *function_name(const Slice *s, uint64_t start) {
    size_t lo = 0, hi = s->nsym;
    while (lo < hi) { size_t mid = lo + (hi - lo) / 2; if (s->syms[mid].addr < start) lo = mid + 1; else hi = mid; }
    return lo < s->nsym && s->syms[lo].addr == start ? s->syms[lo].name : NULL;
}

/* Once the function [lo, hi) is decoded: a table's bound holds only if its sequence -- the mov or
 * cmp jump_table_at began it at, through the jmp -- is entered at its start. A direct branch, or a
 * table entry, or an LSDA landing pad at any later instruction of it leaves that table's cases
 * reached only indirectly; its bytes stay data. Its entries move to s->djt: the jmp may still go
 * to each of them, so flow_build gives each the state at the jmp. -1 out of memory. With DRYDOCK_OBJC_JUMP_TABLES set, each table is listed on stderr (compare.sh):
 *     drydock-objc-jump-table TAB jmp TAB table TAB entries TAB function-start TAB function-end
 *         TAB followed|data TAB function-name */
static int jt_settle(Slice *s, const Sect *x, const uint8_t *base, uint64_t lo, uint64_t hi,
                     const uint64_t *ips, const Ins *ins, size_t n) {
    const char *trace = getenv("DRYDOCK_OBJC_JUMP_TABLES");
    size_t g, e, k, i, keep = 0;
    Flow pads;
    memset(&pads, 0, sizeof pads);
    /* spec: lsda_sites -- the unwinder enters a landing pad directly: one inside a sequence bypasses its bound */
    if (s->njt && lsda_sites(s, &pads, ips[0], ins[n - 1].next) < 0) return -1;
    for (g = 0; g < s->njt; g = e) {
        int dead = 0;
        for (e = g; e < s->njt && s->jt[e].jmp == s->jt[g].jmp; e++)
            if (s->jt[e].target > s->jt[g].first && s->jt[e].target <= s->jt[g].jmp) dead = 1;
        for (i = 0; i < s->njt && !dead; i++)
            if (s->jt[i].target > s->jt[g].first && s->jt[i].target <= s->jt[g].jmp) dead = 1;
        for (i = 0; i < pads.ncs && !dead; i++)
            if (pads.cs[i].pad > s->jt[g].first && pads.cs[i].pad <= s->jt[g].jmp) dead = 1;
        for (k = 0; k < n && !dead; k++) {
            uint64_t tg;
            if (!rel_edge(&ins[k], &tg)) continue;
            if (tg > s->jt[g].first && tg <= s->jt[g].jmp) dead = 1;
        }
        if (trace && *trace)
            fprintf(stderr, "drydock-objc-jump-table\t0x%llx\t0x%llx\t%u\t0x%llx\t0x%llx\t%s\t%s\n",
                    (unsigned long long)s->jt[g].jmp, (unsigned long long)s->jt[g].table, s->jt[g].n,
                    (unsigned long long)lo, (unsigned long long)hi, dead ? "data" : "followed",
                    s->cur_fn ? s->cur_fn : "-");
        if (!dead) for (i = g; i < e; i++) s->jt[keep++] = s->jt[i];
        else for (i = g; i < e; i++) {   /* still targets of their jmp, among the others it may reach (flow_build) */
            if (s->ndjt == s->capdjt) {
                void *q = realloc(s->djt, (s->capdjt = s->capdjt ? s->capdjt * 2 : 64) * sizeof *s->djt);
                if (!q) { flow_free(&pads); return -1; }
                s->djt = q;
            }
            s->djt[s->ndjt].jmp = s->jt[i].jmp; s->djt[s->ndjt].target = s->jt[i].target; s->ndjt++;
        }
    }
    s->njt = keep;
    flow_free(&pads);
    return 0;
}

/* One function [lo, hi) of code section x. Site-level refusals are recorded and the scan
 * continues, so one report lists every unsupported form; any of them still fails the stage. */
static int scan_function(Slice *s, const Sect *x, uint64_t lo, uint64_t hi,
                         uint64_t **ipbuf, Ins **insbuf, size_t *cap) {
    uint64_t ip = lo;
    size_t n = 0, k;
    int touches_cache = 0;   /* only a function that names a cache can store into one via a register */
    int self_caller;
    Entry *entries = NULL; size_t nentries = 0;
    uint64_t *cand = NULL; size_t ncand = 0;   /* forward rip-relative lea targets in this function */
    Flow flow;
    const uint8_t *base = bytes_at(s, x->addr, x->size);
    if (!base) return fail(s, "malformed-macho", x->addr, "%s", "code section outside the file");
    s->cur_fn = function_name(s, lo);
    s->njt = 0; s->ndjt = 0;
    while (ip < hi) {
        uint64_t skip = dice_end(s, ip);
        Ins in;
        if (skip) { ip = skip < hi ? skip : hi; continue; }
        for (k = 0; k < ncand && cand[k] != ip; k++) ;
        if (k < ncand) {   /* a forward lea's target: an inline jump table's data, or code after all */
            int64_t t = jump_table_at(s, lo, hi, ip, base + (ip - x->addr), *ipbuf, *insbuf, n);
            if (t < 0) { free(cand); return fail(s, "out-of-memory", ip, "%s", "jump tables"); }
            if (t > 0) { ip += (uint64_t)t; continue; }
        }
        if (objc_x86_decode(base + (ip - x->addr), (size_t)(hi - ip), ip, &in) != 0) {
            sweep_undecodable(s, ip, base + (ip - x->addr), hi - ip);
            break;
        }
        if (n == *cap) {
            size_t c2 = *cap ? *cap * 2 : 4096;
            uint64_t *g1 = realloc(*ipbuf, c2 * sizeof **ipbuf);
            Ins *g2;
            if (g1) *ipbuf = g1;
            g2 = g1 ? realloc(*insbuf, c2 * sizeof **insbuf) : NULL;
            if (!g1 || !g2) { free(cand); return fail(s, "out-of-memory", ip, "%s", "instructions"); }
            *insbuf = g2; *cap = c2;
        }
        (*ipbuf)[n] = ip; (*insbuf)[n] = in; n++;
        if (in.riprel && find_cache(s, in.riptarget)) touches_cache = 1;
        if (in.map == 0 && in.op == 0x8D && in.riprel && in.riptarget > ip && in.riptarget < hi) {
            if (ncand % 16 == 0) {
                uint64_t *g = realloc(cand, (ncand + 16) * sizeof *g);
                if (!g) { free(cand); return fail(s, "out-of-memory", ip, "%s", "jump tables"); }
                cand = g;
            }
            cand[ncand++] = in.riptarget;
        }
        ip = in.next;
    }
    free(cand);
    if (!n) return s->status;
    if (jt_settle(s, x, base, lo, hi, *ipbuf, *insbuf, n) < 0) return fail(s, "out-of-memory", lo, "%s", "landing pads");
    memset(&flow, 0, sizeof flow);

#define REG_VAL(reg, va, def) reg_value(s, &flow, base, x->addr, *ipbuf, *insbuf, n, k, reg, va, def)
    self_caller = is_self_caller(s, lo);
    for (k = 0; k < n; k++) {
        const Ins *in = &(*insbuf)[k];
        uint64_t site = (*ipbuf)[k], target = 0;
        int call = 0, jump = 0, through_ptr = 0, rk;
        const Ptr *p = NULL;
        if ((rk = objc_x86_rel_transfer(in, &target))) {
            call = rk == OBJC_REL_CALL;
            /* not a branch inside a function LC_FUNCTION_STARTS bounds, to nothing known by symbol or configuration */
            jump = !call && !(rk == OBJC_REL_COND && s->nfstarts && target >= (*ipbuf)[0] && target < (*insbuf)[n - 1].next &&
                              !is_fetch(s, target) && !is_bridge_root(s, target) && !call_kind(s, target) && !is_start(s, target));
        } else if ((objc_x86_is_ff(in, 2) || objc_x86_is_ff(in, 4)) && in->riprel) {
            target = in->riptarget; call = objc_x86_is_ff(in, 2); jump = !call; through_ptr = 1;
        } else if ((objc_x86_is_ff(in, 2) || objc_x86_is_ff(in, 4)) && in->mod == 3) {
            uint64_t eva, edef;             /* call reg, reg loaded from an objc GOT slot */
            int ke = REG_VAL(in->rm, &eva, &edef);
            if (ke < 0) { flow_free(&flow); return fail(s, "out-of-memory", site, "%s", "flow"); }
            if (ke == RS_ENTRY) {
                target = eva; call = objc_x86_is_ff(in, 2); jump = !call; through_ptr = 1;
            }
        }
        if (call || jump) {
            int f = is_fetch(s, target);
            p = find_ptr(s->ptrs, s->nptrs, target);
            if (f) {
                uint64_t cva, lva, cdef, ldef;
                Cache *c = NULL;
                char lit[MAX_LITERAL];
                int r1 = REG_VAL(REG_RDI, &cva, &cdef), r2 = r1 == RS_CONST ? REG_VAL(REG_RSI, &lva, &ldef) : 0;
                if (r1 < 0 || r2 < 0) { flow_free(&flow); return fail(s, "out-of-memory", site, "%s", "flow"); }
                if (jump || r1 != RS_CONST || !(c = find_cache(s, cva)) || c->kind != f || r2 != RS_CONST ||
                    literal_at(s, lva, lit, sizeof lit)) {
                    fail(s, "unrecognized-fetch-site", site, "%s",
                         f == OBJC_FETCH_SEL ? "CachedSel::fetch arguments are not a cache static and a literal"
                                             : "CachedClass::fetch arguments are not a cache static and a literal");
                    continue;
                }
                if ((cdef && note_fetch_arg(s, cdef)) || record_fetch(s, c, site, lit)) { flow_free(&flow); return s->status; }
                continue;
            }
            if (is_bridge_root(s, target)) {
                uint64_t va, def;
                char text[MAX_LITERAL];
                ObjcValue recv;
                int kd = REG_VAL(REG_RDI, &va, &def);
                if (kd < 0) { flow_free(&flow); return fail(s, "out-of-memory", site, "%s", "flow"); }
                operand_of(s, kd, va, def, &recv, text, sizeof text);
                if (add_bridge_call(s, site, target, &recv)) { flow_free(&flow); return s->status; }
                continue;
            }
            if (!through_ptr && !p && self_caller && target != lo && is_start(s, target)) {   /* a call or tail jump */
                uint64_t va, def;
                char text[MAX_LITERAL];
                ObjcValue arg0;
                int kd = REG_VAL(REG_RDI, &va, &def);
                if (kd < 0) { flow_free(&flow); return fail(s, "out-of-memory", site, "%s", "flow"); }
                operand_of(s, kd, va, def, &arg0, text, sizeof text);
                if (arg0.form == OBJC_VAL_ARGUMENT && arg0.ref == 0 &&
                    add_ev(s, OBJC_EV_SELF_CALL, site, target, NULL, NULL, NULL, NULL, NULL))
                    { flow_free(&flow); return s->status; }
            }
            if (!f && call_kind(s, target) == 1 && !p) {   /* Sel::register_unchecked(name) */
                if (producer_site(s, &flow, base, x, *ipbuf, *insbuf, n, k, IMP_SEL_PRODUCER,
                                  "objc2::runtime::Sel::register_unchecked", target) < 0)
                    { flow_free(&flow); return s->status; }
                continue;
            }
            if (p && p->role != IMP_OTHER) {
                switch (p->role) {
                case IMP_UNCLASSIFIED:
                    fail(s, "unclassified-objc-runtime-import", site, "%s", p->name);
                    break;
                case IMP_CLASS_CREATION:
                    if (!strncmp(p->name, "_class_add", 10))
                        fail(s, "runtime-class-creation", site, "%s: a class changed at run time is not the class measured", p->name);
                    else
                        fail(s, "runtime-class-creation", site, "%s: a class made or reparented at run time has no measured root", p->name);
                    break;
                case IMP_SWIZZLE:
                    fail(s, "runtime-method-swizzle", site, "%s: a method implementation replaced at run time is not measured", p->name);
                    break;
                case IMP_IMP_LOOKUP:
                    fail(s, "runtime-imp-lookup", site, "%s: the implementation it returns may be called directly, a send this reader does not see", p->name);
                    break;
                case IMP_REGISTRATION:
                    if (add_ev(s, OBJC_EV_METHOD_REGISTRATION, site, target, NULL, NULL, NULL, p->name + 1, NULL))
                        { flow_free(&flow); return s->status; }
                    break;
                case IMP_DISPATCH: {
                    ObjcValue ov[3];
                    char text[3][MAX_LITERAL];
                    int regs[3], j;
                    dispatch_regs(p->name, &regs[0], &regs[1], &regs[2]);
                    for (j = 0; j < 3; j++) {
                        uint64_t va = 0, def = 0;
                        int kd = regs[j] < 0 ? RS_UNDEF : REG_VAL(regs[j], &va, &def);
                        if (kd < 0) { flow_free(&flow); return fail(s, "out-of-memory", site, "%s", "flow"); }
                        if (regs[j] < 0) { ov[j].form = OBJC_VAL_NONE; ov[j].ref = 0; ov[j].text = NULL; }
                        else operand_of(s, kd, va, def, &ov[j], text[j], sizeof text[j]);
                        if (j == 0 && strstr(p->name, "Super")) {   /* the objc_super's class field, 8 above it */
                            int si = kd == RS_FRAME && flow.frame ? slot_of(&flow, (int64_t)va + 8) : -1, ck = RS_UNKNOWN;
                            uint64_t cva = 0, cdef = 0;
                            const Sect *cs;
                            if (si >= 0 && (ck = REG_VAL(16 + si, &cva, &cdef)) < 0)
                                { flow_free(&flow); return fail(s, "out-of-memory", site, "%s", "flow"); }
                            cs = ck == RS_CLASSREFV ? sect_of(s, cva) : NULL;
                            ov[0].form = OBJC_VAL_UNKNOWN; ov[0].ref = 0; ov[0].text = NULL;
                            if (cs && !strcmp(cs->sect, strstr(p->name, "Super2") ? "__objc_superrefs" : "__objc_classrefs")) {
                                operand_of(s, ck, cva, cdef, &ov[0], text[0], sizeof text[0]);
                                ov[0].form = OBJC_VAL_SUPERREF;
                            }
                        }
                    }
                    /* A merged call: one record per incoming path, when every path names its
                     * selector and its receiver; otherwise the one record below says what the
                     * meet lost. */
                    if ((regs[1] >= 0 && !sel_named(&ov[1])) || ov[0].form == OBJC_VAL_UNKNOWN) {
                        PathIn pv[NPATH];
                        ObjcValue pov[NPATH][3];
                        char ptext[3][MAX_LITERAL];
                        size_t np = 0, q;
                        int all = 1;
                        if (path_states(s, &flow, base, x->addr, *ipbuf, *insbuf, n, k, pv, &np) < 0)
                            { flow_free(&flow); return fail(s, "out-of-memory", site, "%s", "flow"); }
                        /* operand_of names reference slots and literals into ptext: check them now,
                         * record them (one path at a time, while ptext holds them) below. */
                        for (q = 0; q < np && all; q++)
                            for (j = 0; j < 2; j++) {
                                const RS *st = &pv[q].st;
                                int kd = regs[j] < 0 ? RS_UNDEF : st->k[regs[j]];
                                if (regs[j] < 0) continue;
                                operand_of(s, kd == RS_UNDEF ? RS_UNKNOWN : kd, st->va[regs[j]], st->def[regs[j]], &pov[q][j],
                                           ptext[j], sizeof ptext[j]);
                                if (j == 0 ? pov[q][j].form == OBJC_VAL_UNKNOWN : !sel_named(&pov[q][j])) all = 0;
                            }
                        if (np && all) {
                            for (q = 0; q < np; q++) {
                                ObjcCond cv[OBJC_MAX_CONDS];
                                size_t c, nc = pv[q].st.np;
                                for (j = 0; j < 3; j++) {
                                    const RS *st = &pv[q].st;
                                    int kd = regs[j] < 0 ? RS_UNDEF : st->k[regs[j]];
                                    if (regs[j] < 0) { pov[q][j].form = OBJC_VAL_NONE; pov[q][j].ref = 0; pov[q][j].text = NULL; }
                                    else operand_of(s, kd == RS_UNDEF ? RS_UNKNOWN : kd, st->va[regs[j]], st->def[regs[j]],
                                                    &pov[q][j], ptext[j], sizeof ptext[j]);
                                }
                                for (c = 0; c < nc; c++) { cv[c].site = pv[q].st.p[c].site; cv[c].value = pv[q].st.p[c].val; }
                                if (add_dispatch(s, site, target, p->name + 1, jump ? "tail" : NULL, &pov[q][0], &pov[q][1], &pov[q][2],
                                                 cv, nc, pv[q].from))
                                    { flow_free(&flow); return s->status; }
                            }
                            break;
                        }
                    }
                    {
                        ObjcCond cv[OBJC_MAX_CONDS];
                        size_t nc = 0;
                        if (conds_at(s, &flow, base, x->addr, *ipbuf, *insbuf, n, k, cv, &nc) < 0)
                            { flow_free(&flow); return fail(s, "out-of-memory", site, "%s", "flow"); }
                        if (add_dispatch(s, site, target, p->name + 1, jump ? "tail" : NULL, &ov[0], &ov[1], &ov[2], cv, nc, 0))
                        { flow_free(&flow); return s->status; }
                    }
                    break;
                }
                case IMP_SEL_PRODUCER: case IMP_SEL_PRODUCER_NSSTRING:
                case IMP_CLASS_PRODUCER: case IMP_CLASS_PRODUCER_NSSTRING:
                    if (inside_fetch(s, site)) break;   /* attributed to each fetch/wrapper call site */
                    if (producer_site(s, &flow, base, x, *ipbuf, *insbuf, n, k, p->role, p->name + 1, target) < 0)
                        { flow_free(&flow); return s->status; }
                    break;
                default: break;
                }
                continue;
            }
            if (!through_ptr) continue;
        }
        if (touches_cache && in->map == 0 && in->op == 0x89 && (in->rex & 8) && base_disp_reg(in) >= 0) {
            uint64_t bva, bdef;          /* mov [reg+disp], src where reg holds a cache's address */
            int kb = REG_VAL(base_disp_reg(in), &bva, &bdef);
            Cache *c;
            if (kb < 0) { flow_free(&flow); return fail(s, "out-of-memory", site, "%s", "flow"); }
            if (kb == RS_CONST && (c = find_cache(s, bva + (uint64_t)in->mdisp))) {
                if (cache_store(s, &flow, base, x, *ipbuf, *insbuf, n, k, c) < 0) { flow_free(&flow); return s->status; }
                continue;
            }
        }
        if (in->riprel) {
            uint64_t t = in->riptarget;
            Cache *c = find_cache(s, t);
            const Sect *tx;
            const Ptr *q;
            if (c && in->map == 0 && in->op == 0x89 && (in->rex & 8)) {   /* mov [rip+cache], reg */
                if (cache_store(s, &flow, base, x, *ipbuf, *insbuf, n, k, c) < 0) { flow_free(&flow); return s->status; }
                continue;
            }
            if (c) {
                int lea = in->map == 0 && in->op == 0x8D;
                if (add_ev(s, OBJC_EV_CACHE_USE, site, t, NULL, NULL, NULL, lea ? "address" : "load", c->symbol))
                    { flow_free(&flow); return s->status; }
                continue;
            }
            if (is_fetch(s, t)) { fail(s, "indirect-objc-entry", site, "%s", "fetch function address taken"); continue; }
            q = find_ptr(s->ptrs, s->nptrs, t);
            if (q && q->role != IMP_OTHER && q->role != IMP_MEMORY && q->role != IMP_PASSTHROUGH && q->role != IMP_INTROSPECT) {
                if (in->map == 0 && in->op == 0x8B && (in->rex & 8)) {   /* settled by a call reg below */
                    if (pending_entry(s, &entries, &nentries, site)) { flow_free(&flow); return s->status; }
                } else if (!(in->map == 0 && (in->op == 0x80 || in->op == 0x81 || in->op == 0x83) && (in->reg & 7) == 7))
                    fail(s, "indirect-objc-entry", site, "%s address taken", q->name);
                /* else `cmp [rip+slot], imm`: a weak import's check (libarclite's
                 * `cmpq $0, GOT(_objc_readClassPair)`) writes only the flags; no copy of the
                 * entry point leaves the slot. */
                continue;
            }
            tx = sect_of(s, t);
            if (tx && (!strcmp(tx->sect, "__objc_selrefs") || !strcmp(tx->sect, "__objc_classrefs") ||
                       !strcmp(tx->sect, "__objc_superrefs")))
                if (add_ev(s, OBJC_EV_METADATA_USE, site, t, NULL, NULL, NULL, tx->sect, NULL))
                    { flow_free(&flow); return s->status; }
        }
    }
#undef REG_VAL
    if (nentries) entry_escapes(s, &flow, base, x->addr, lo, *ipbuf, *insbuf, n);
    free(entries);
    flow_free(&flow);
    return s->status;
}

static int code(Slice *s) {
    size_t i, f, cap = 0;
    uint64_t *ips = NULL;
    Ins *ins = NULL;
    for (i = 0; i < s->nsects; i++) {
        const Sect *x = &s->sects[i];
        uint64_t end = x->addr + x->size;
        if (!is_code_sect(x)) continue;
        for (f = 0; f < s->nstarts; f++) {
            uint64_t lo = s->starts[f], hi = f + 1 < s->nstarts ? s->starts[f + 1] : end;
            if (lo < x->addr || lo >= end) continue;
            if (hi > end) hi = end;
            if (scan_function(s, x, lo, hi, &ips, &ins, &cap) && s->a->n_errors &&
                !strcmp(s->a->errors[s->a->n_errors - 1].code, "out-of-memory")) break;
        }
    }
    free(ips); free(ins);

    s->cur_fn = NULL;
    /* Cache records, and uses that are not fetch arguments. */
    qsort(s->fetch_arg_sites, s->nfas, sizeof *s->fetch_arg_sites, cmp_u64);
    for (i = 0; i < s->ncaches; i++) {
        Cache *c = &s->caches[i];
        if (add_ev(s, c->kind == 1 ? OBJC_EV_SEL_CACHE : OBJC_EV_CLASS_CACHE, c->addr, c->fetch_site, NULL,
                   NULL, c->kind == 1 ? c->literal : NULL, c->kind == 2 ? c->literal : NULL, c->symbol))
            return s->status;
    }
    {
        /* Drop the CACHE_USE rows that are a fetch call's own `lea rdi`. */
        size_t w = 0, n = s->a->n_evidence;
        ObjcEvidence *v = s->a->evidence;
        for (i = 0; i < n; i++) {
            if (v[i].kind == OBJC_EV_CACHE_USE && !strcmp(v[i].slice, s->slice) &&
                bsearch(&v[i].address, s->fetch_arg_sites, s->nfas, sizeof *s->fetch_arg_sites, cmp_u64)) {
                free(v[i].slice); free(v[i].owner); free(v[i].method_kind); free(v[i].selector);
                free(v[i].name); free(v[i].symbol); free(v[i].function);
                free(v[i].receiver.text); free(v[i].sel.text); free(v[i].arg.text);
                continue;
            }
            v[w++] = v[i];
        }
        s->a->n_evidence = w;
        /* A cache consumed but never fetched has no recoverable name. */
        for (i = 0; i < w; i++)
            if (v[i].kind == OBJC_EV_CACHE_USE && !strcmp(v[i].slice, s->slice)) {
                Cache *c = find_cache(s, v[i].target);
                if (c && !c->literal) return fail(s, "cache-without-fetch", v[i].address, "%s", c->symbol);
            }
        /* Name the cache operands of each dispatch now that every fetch site has been read. */
        for (i = 0; i < w; i++) {
            ObjcValue *ops[3];
            int j;
            if (v[i].kind != OBJC_EV_DISPATCH_CALL || strcmp(v[i].slice, s->slice)) continue;
            ops[0] = &v[i].receiver; ops[1] = &v[i].sel; ops[2] = &v[i].arg;
            for (j = 0; j < 3; j++) {
                Cache *c;
                if (ops[j]->form != OBJC_VAL_SEL_CACHE && ops[j]->form != OBJC_VAL_CLASS_CACHE) continue;
                if (!(c = find_cache(s, ops[j]->ref)) || !c->literal)
                    return fail(s, "cache-without-fetch", v[i].address, "%s", c ? c->symbol : "cache operand");
                if (objc_set_string(&ops[j]->text, c->literal))
                    return fail(s, "out-of-memory", v[i].address, "%s", "operand");
            }
        }
    }
    return 0;
}

/* ---- slices ----------------------------------------------------------------------------- */

static void slice_close(Slice *s) {
    size_t i;
    if (s->res_open) mml_resolver_close(&s->res);
    for (i = 0; i < s->ncaches; i++) free(s->caches[i].literal);
    free(s->jt); free(s->djt); free(s->caches); free(s->sects); free(s->syms); free(s->ptrs); free(s->binds); free(s->starts); free(s->fstarts);
    free(s->dice); free(s->fetch_arg_sites); free(s->mret);
}

typedef struct { Slice *s; uint64_t text; } ClassExports;

/* An exported _OBJC_CLASS_$_ symbol, into class_exports. */
static int class_export(const mexp_terminal *t, void *ctx) {
    static const char PRE[] = "_OBJC_CLASS_$_";
    ClassExports *x = ctx;
    ObjcAnalysis *a = x->s->a;
    ObjcClassExport e;
    char name[MAX_LITERAL];
    uint64_t v;
    if (t->name_len < sizeof PRE - 1 || memcmp(t->name, PRE, sizeof PRE - 1)) return 0;
    memset(&e, 0, sizeof e);
    if (a->n_class_exports == a->cap_class_exports) {
        ObjcClassExport *g = realloc(a->class_exports, (a->cap_class_exports = a->cap_class_exports ? a->cap_class_exports * 2 : 256) * sizeof *g);
        if (!g) { fail(x->s, "out-of-memory", 0, "%s", "class exports"); return 1; }
        a->class_exports = g;
    }
    if (!(e.symbol = malloc(t->name_len - (sizeof PRE - 1) + 1))) { fail(x->s, "out-of-memory", 0, "%s", "class exports"); return 1; }
    memcpy(e.symbol, t->name + sizeof PRE - 1, t->name_len - (sizeof PRE - 1));
    e.symbol[t->name_len - (sizeof PRE - 1)] = 0;
    if (!(t->flags & EXPORT_SYMBOL_FLAGS_REEXPORT) && (t->flags & EXPORT_SYMBOL_FLAGS_KIND_MASK) == EXPORT_SYMBOL_FLAGS_KIND_REGULAR &&
        mu_decode(t->info, t->info_end, &v)) {
        e.addr = x->text + v;
        if (!class_name(x->s, e.addr, name, sizeof name) && objc_set_string(&e.name, name)) {
            free(e.symbol);
            fail(x->s, "out-of-memory", 0, "%s", "class exports");
            return 1;
        }
    }
    a->class_exports[a->n_class_exports++] = e;
    return 0;
}

static int class_exports_lc(const struct load_command *lc, void *ctx) {
    ClassExports *x = ctx;
    const Slice *s = x->s;
    const char *why = "outside the file";
    uint32_t off, size;
    if (lc->cmd == LC_DYLD_EXPORTS_TRIE) { off = ((const struct linkedit_data_command *)lc)->dataoff; size = ((const struct linkedit_data_command *)lc)->datasize; }
    else if (lc->cmd == LC_DYLD_INFO || lc->cmd == LC_DYLD_INFO_ONLY) { off = ((const struct dyld_info_command *)lc)->export_off; size = ((const struct dyld_info_command *)lc)->export_size; }
    else return 0;
    if (size && (!mo_fits(off, size, s->im.size) || mexp_trie_walk(s->im.buf + off, size, class_export, x, &why) != MEXP_WALK_DONE)) {
        if (!s->status) fail(x->s, "malformed-macho", 0, "export trie: %s", why);
        return 1;
    }
    return 0;
}

/* What overlay.c asks of an image besides its metadata (report.h overlay_image). */
static int overlay_image(Slice *s, const LcCtx *c, const uint8_t *buf, size_t size) {
    ObjcAnalysis *a = s->a;
    const struct segment_command_64 *text = mi_find_segment(&s->im, "__TEXT");
    unsigned char d[CC_SHA256_DIGEST_LENGTH];
    CC_SHA256_CTX h;
    ClassExports x;
    size_t i, at, n;
    CC_SHA256_Init(&h);
    for (at = 0; at < size; at += n) {
        n = size - at < ((size_t)1 << 30) ? size - at : (size_t)1 << 30;
        CC_SHA256_Update(&h, buf + at, (CC_LONG)n);
    }
    CC_SHA256_Final(d, &h);
    for (i = 0; i < sizeof d; i++) snprintf(a->x86_64_sha256 + 2 * i, 3, "%02x", d[i]);
    if (objc_set_string(&a->install_name, c->id)) return fail(s, "out-of-memory", 0, "%s", "install name");
    for (i = 0; i < s->nsects && strncmp(s->sects[i].sect, "__objc", 6); i++) ;
    if (i < s->nsects && objc_set_string(&a->objc_section, s->sects[i].sect)) return fail(s, "out-of-memory", 0, "%s", "section");
    x.s = s; x.text = text ? text->vmaddr : 0;
    mi_each_lc(&s->im, class_exports_lc, &x);
    return s->status;
}

static int analyze_slice(ObjcAnalysis *a, uint8_t *buf, size_t size, uint32_t cputype, uint32_t cpusub) {
    Slice s;
    LcCtx c;
    memset(&s, 0, sizeof s);
    memset(&c, 0, sizeof c);
    s.a = a; c.s = &s;
    ma_describe(cputype, cpusub, s.slice);
    if (mi_wrap(buf, size, &s.im) != 0)
        return objc_fail(a, "malformed-macho", s.slice, 0, "slice does not validate as a 64-bit Mach-O");
    if (s.im.hdr->filetype == MH_OBJECT)
        return objc_fail(a, "unsupported-macho-type", s.slice, 0, "relocatable object, not a linked image");
    /* metadata_only: a shipped image read for its interface (main.m "The shipped closure"). */
    if (!load_tables(&s, &c) && !metadata(&s) && (!a->overlay_image || !overlay_image(&s, &c, buf, size)) && !a->metadata_only) code(&s);
    slice_close(&s);
    return s.status;
}

/* Every 64-bit slice of the file in buf, with its LC_UUID when it has one, into a->slice_uuids. */
typedef struct { const uint8_t *uuid; } SliceUuidCtx;
static int slice_uuid_cb(const struct load_command *lc, void *ctx) {
    if (lc->cmd == LC_UUID && lc->cmdsize >= sizeof(struct uuid_command)) ((SliceUuidCtx *)ctx)->uuid = ((const struct uuid_command *)lc)->uuid;
    return 0;
}
static int note_slice(ObjcAnalysis *a, uint8_t *buf, size_t size, uint32_t cpu, uint32_t sub) {
    ObjcSliceUuid *v, *u;
    mi_image im;
    SliceUuidCtx c = { NULL };
    uint32_t magic;
    char arch[32];
    if (size < 4) return 0;
    memcpy(&magic, buf, 4);
    if (magic != MH_MAGIC_64) return 0;
    if (!(v = realloc(a->slice_uuids, (a->n_slice_uuids + 1) * sizeof *v))) return objc_fail(a, "out-of-memory", NULL, 0, "slices");
    a->slice_uuids = v;
    u = &v[a->n_slice_uuids++];
    memset(u, 0, sizeof *u);
    ma_describe(cpu, sub, arch);
    snprintf(u->arch, sizeof u->arch, "%s", arch);
    if (mi_wrap(buf, size, &im) == 0) mi_each_lc(&im, slice_uuid_cb, &c);
    if (c.uuid) { memcpy(u->uuid, c.uuid, 16); u->has_uuid = 1; }
    return 0;
}
static int note_slices(ObjcAnalysis *a, uint8_t *buf, size_t size) {
    uint32_t magic;
    free(a->slice_uuids); a->slice_uuids = NULL; a->n_slice_uuids = 0;
    if (size < 12) return 0;
    memcpy(&magic, buf, 4);
    if (magic == FAT_MAGIC || magic == FAT_CIGAM) {
        uint32_t narch, i;
        int swapped;
        if (mfat_parse(buf, size, &narch, &swapped) != 0) return 0;
        for (i = 0; i < narch; i++) {
            mfat_arch ar;
            mfat_get(buf, swapped, i, &ar);
            if (note_slice(a, buf + ar.offset, ar.size, ar.cputype, ar.cpusubtype)) return OBJC_CANNOT_MEASURE;
        }
        return 0;
    }
    {
        uint32_t cpu, sub;
        memcpy(&cpu, buf + 4, 4); memcpy(&sub, buf + 8, 4);
        return note_slice(a, buf, size, cpu, sub) ? OBJC_CANNOT_MEASURE : 0;
    }
}

static int collect_image(ObjcAnalysis *a, uint8_t *buf, size_t size) {
    uint32_t magic;
    int status = OBJC_OK, measured = 0;
    if (note_slices(a, buf, size)) return OBJC_CANNOT_MEASURE;
    memcpy(&magic, buf, 4);
    if (magic == FAT_MAGIC || magic == FAT_CIGAM) {
        uint32_t narch, i;
        int swapped;
        if (mfat_parse(buf, size, &narch, &swapped) != 0)
            return objc_fail(a, "malformed-macho", NULL, 0, "fat header does not validate");
        for (i = 0; i < narch; i++) {
            mfat_arch ar;
            char name[32];
            mfat_get(buf, swapped, i, &ar);
            ma_describe(ar.cputype, ar.cpusubtype, name);
            if (ar.cputype == CPU_TYPE_X86_64) {
                int r = analyze_slice(a, buf + ar.offset, ar.size, ar.cputype, ar.cpusubtype);
                if (r) status = r;
                measured++;
            } else if (ar.cputype == CPU_TYPE_I386 && !a->metadata_only) {
                status = objc_fail(a, "unsupported-slice", name, 0, "i386 code runs on 10.9 and is not read");
            }
        }
    } else if (magic == MH_MAGIC_64 || magic == MH_CIGAM_64 || magic == MH_MAGIC || magic == MH_CIGAM) {
        uint32_t cpu = 0, sub = 0;
        if (size >= 12) { memcpy(&cpu, buf + 4, 4); memcpy(&sub, buf + 8, 4); }
        if (magic == MH_MAGIC_64 && cpu == CPU_TYPE_X86_64) {
            status = analyze_slice(a, buf, size, cpu, sub);
            measured++;
        } else if (magic == MH_MAGIC_64 || magic == MH_MAGIC) {
            char name[32];
            ma_describe(cpu, sub, name);
            return objc_fail(a, "no-x86_64-slice", name, 0, "thin %s image", name);
        } else {
            return objc_fail(a, "malformed-macho", NULL, 0, "byte-swapped thin Mach-O");
        }
    } else {
        return objc_fail(a, "malformed-macho", NULL, 0, "%s: not a Mach-O file", OBJC_ARTIFACT_NAME(a));
    }
    if (!measured && !status) status = objc_fail(a, "no-x86_64-slice", NULL, 0, "fat file without an x86_64 slice");
    if (status) return OBJC_CANNOT_MEASURE;
    return objc_bind_caches(a);
}

int objc_collect_artifacts(ObjcAnalysis *a) {
    FILE *f;
    struct stat st;
    uint8_t *buf;
    size_t size;
    int status;
    if (!a->artifact_path) return objc_fail(a, "no-artifact", NULL, 0, "no artifact path");
    if (!(f = fopen(a->artifact_path, "rb")) || fstat(fileno(f), &st) != 0 || !S_ISREG(st.st_mode)) {
        int e = errno;
        if (f) fclose(f);
        return objc_fail(a, "unreadable-artifact", NULL, 0, "%s: %s", OBJC_ARTIFACT_NAME(a), strerror(e ? e : EINVAL));
    }
    if (st.st_size < 4 || (uint64_t)st.st_size > (uint64_t)SIZE_MAX / 2) {
        fclose(f);
        return objc_fail(a, "malformed-macho", NULL, 0, "%s: implausible size", OBJC_ARTIFACT_NAME(a));
    }
    size = (size_t)st.st_size;
    if (!(buf = malloc(size))) { fclose(f); return objc_fail(a, "out-of-memory", NULL, 0, "artifact"); }
    if (fread(buf, 1, size, f) != size) {
        free(buf); fclose(f);
        return objc_fail(a, "unreadable-artifact", NULL, 0, "%s: short read", OBJC_ARTIFACT_NAME(a));
    }
    fclose(f);
    status = collect_image(a, buf, size);
    free(buf);
    return status;
}

/* ---- image view (report.h ObjcImage) ---------------------------------------------------------- */

/* Function fn's candidate tail [start, end) (tails_compute), with the ways in found (why, TR_ bits; site, the first's). */
typedef struct { uint64_t start, end, fn, site; uint32_t why, why0; int proven, taint; size_t excuse; } Tail;   /* excuse: 1 + its index; why0: why before the fixpoint */

struct ObjcImage {
    Slice s; LcCtx c; uint8_t *buf; size_t size; Tail *tails; size_t ntails; int tails_done, artifact;
    size_t (*via)[2]; size_t nvia;   /* (tail, excuse) pairs, sorted: the tail is proven only because that excuse's is */
};

static void tails_compute(ObjcImage *im);
/* The image's candidate tails, computed at the first query (out of memory: none, so none proven). */
static const Tail *tails_of(const ObjcImage *im, size_t *n) {
    if (!im->tails_done) tails_compute((ObjcImage *)im);
    *n = im->ntails;
    return im->tails;
}

int objc_image_open(ObjcAnalysis *a, const char *path, ObjcImage **out) {
    FILE *f;
    struct stat st;
    ObjcImage *im;
    uint8_t *buf, *slice = NULL;
    size_t size, len = 0;
    uint32_t magic, cpu = 0, sub = 0;
    const char *name = a->artifact_path && !strcmp(path, a->artifact_path) ? OBJC_ARTIFACT_NAME(a) : path;
    *out = NULL;
    if (!(f = fopen(path, "rb")) || fstat(fileno(f), &st) != 0 || !S_ISREG(st.st_mode)) {
        int e = errno;
        if (f) fclose(f);
        return objc_fail(a, "unreadable-artifact", NULL, 0, "%s: %s", name, strerror(e ? e : EINVAL));
    }
    if (st.st_size < 4 || (uint64_t)st.st_size > (uint64_t)SIZE_MAX / 2) { fclose(f); return objc_fail(a, "malformed-macho", NULL, 0, "%s: implausible size", name); }
    size = (size_t)st.st_size;
    if (!(buf = malloc(size))) { fclose(f); return objc_fail(a, "out-of-memory", NULL, 0, "image"); }
    if (fread(buf, 1, size, f) != size) { free(buf); fclose(f); return objc_fail(a, "unreadable-artifact", NULL, 0, "%s: short read", name); }
    fclose(f);
    memcpy(&magic, buf, 4);
    if (magic == FAT_MAGIC || magic == FAT_CIGAM) {
        uint32_t narch, i;
        int swapped;
        if (mfat_parse(buf, size, &narch, &swapped) != 0) { free(buf); return objc_fail(a, "malformed-macho", NULL, 0, "%s: fat header does not validate", name); }
        for (i = 0; i < narch; i++) {
            mfat_arch ar;
            mfat_get(buf, swapped, i, &ar);
            if (ar.cputype == CPU_TYPE_X86_64) { slice = buf + ar.offset; len = ar.size; cpu = ar.cputype; sub = ar.cpusubtype; }
        }
    } else if (magic == MH_MAGIC_64 && size >= 12) {
        memcpy(&cpu, buf + 4, 4); memcpy(&sub, buf + 8, 4);
        if (cpu == CPU_TYPE_X86_64) { slice = buf; len = size; }
    }
    if (!slice) { free(buf); return objc_fail(a, "no-x86_64-slice", NULL, 0, "%s has no x86_64 slice", name); }
    if (!(im = calloc(1, sizeof *im))) { free(buf); return objc_fail(a, "out-of-memory", NULL, 0, "image"); }
    im->buf = buf; im->size = size; im->s.a = a; im->s.quiet = 1; im->c.s = &im->s;
    im->artifact = a->artifact_path && !strcmp(path, a->artifact_path);
    ma_describe(cpu, sub, im->s.slice);
    if (mi_wrap(slice, len, &im->s.im) != 0 || im->s.im.hdr->filetype == MH_OBJECT) {
        free(buf); free(im);
        return objc_fail(a, "malformed-macho", "x86_64", 0, "%s: not a linked 64-bit Mach-O image", name);
    }
    if (load_tables(&im->s, &im->c)) { objc_image_close(im); return OBJC_CANNOT_MEASURE; }
    *out = im;
    return OBJC_OK;
}

int objc_image_collect(ObjcAnalysis *a, const ObjcImage *im) { return collect_image(a, im->buf, im->size); }

void objc_image_close(ObjcImage *im) {
    if (!im) return;
    slice_close(&im->s);
    free(im->tails);
    free(im->via);
    free(im->buf);
    free(im);
}

const uint8_t *objc_image_bytes(const ObjcImage *im, uint64_t va, uint64_t len) { return bytes_at(&im->s, va, len); }

size_t objc_image_nsections(const ObjcImage *im) { return im->s.nsects; }

static const char *sect_name(const Sect *x, uint64_t *addr, uint64_t *size, uint32_t *flags) {
    static char name[40];
    if (addr) *addr = x->addr;
    if (size) *size = x->size;
    if (flags) *flags = x->flags;
    snprintf(name, sizeof name, "%s,%s", x->seg, x->sect);
    return name;
}

const char *objc_image_section(const ObjcImage *im, size_t i, uint64_t *addr, uint64_t *size, uint32_t *flags) {
    return i < im->s.nsects ? sect_name(&im->s.sects[i], addr, size, flags) : NULL;
}

const char *objc_image_section_of(const ObjcImage *im, uint64_t va, uint64_t *addr, uint64_t *size, uint32_t *flags) {
    const Sect *x = sect_of(&im->s, va);
    return x ? sect_name(x, addr, size, flags) : NULL;
}

const char *objc_image_import_at(const ObjcImage *im, uint64_t va) {
    const Ptr *p = find_ptr(im->s.ptrs, im->s.nptrs, va);
    return p ? p->name : NULL;
}

const char *objc_image_bound_at(const ObjcImage *im, uint64_t va) { return bound_name(&im->s, va); }

const char *objc_image_bound_lib_at(const ObjcImage *im, uint64_t va) {
    const Ptr *p = find_ptr(im->s.binds, im->s.nbinds, va);
    return p ? p->lib : NULL;
}

const char *objc_image_import_lib_at(const ObjcImage *im, uint64_t va) {
    const Ptr *p = find_ptr(im->s.ptrs, im->s.nptrs, va);
    return p ? p->lib : NULL;
}

const char *objc_image_nlist(const ObjcImage *im, size_t i, uint8_t *type, uint64_t *value) {
    const struct nlist_64 *n;
    if (i >= im->s.nsyms) return NULL;
    n = &im->s.nl[i];
    *type = n->n_type; *value = n->n_value;
    return n->n_un.n_strx < im->s.strsize ? im->s.strtab + n->n_un.n_strx : "";
}

int objc_image_has_symbol(const ObjcImage *im, const char *name, uint64_t va) {
    size_t i;
    for (i = 0; i < im->s.nsym; i++)
        if (im->s.syms[i].addr == va && !strcmp(im->s.syms[i].name, name)) return 1;
    return 0;
}

/* The segment's file offset for the 8-byte slot at va, then the resolver's classic rebase set
 * (LC_DYLD_INFO[_ONLY] opcodes, decoded bounded when the image opened), for a REBASE_TYPE_POINTER, which slides all 8. An image with chained fixups
 * never opens here, so none is asked; one that did would answer 0 for every va. */
int objc_image_rebased(const ObjcImage *im, uint64_t va) {
    const mml_resolver *r = &im->s.res;
    int si = mml_seg_of(r, va, 8);
    return si >= 0 && mml_off_pointer_rebased(r, r->segs[si].fileoff + (va - r->segs[si].vmaddr));
}

size_t objc_image_nfunctions(const ObjcImage *im) { return im->s.nfstarts; }

uint64_t objc_image_function(const ObjcImage *im, size_t i) { return i < im->s.nfstarts ? im->s.fstarts[i] : 0; }

const char *objc_image_symbol_at(const ObjcImage *im, uint64_t va) {
    size_t lo = 0, hi = im->s.nsym;
    while (lo < hi) { size_t mid = lo + (hi - lo) / 2; if (im->s.syms[mid].addr < va) lo = mid + 1; else hi = mid; }
    return lo < im->s.nsym && im->s.syms[lo].addr == va ? im->s.syms[lo].name : NULL;
}

static int in_pairs(const uint64_t *r, size_t n, uint64_t a) {
    size_t i;
    for (i = 0; i < n; i++) if (a >= r[2 * i] && a < r[2 * i + 1]) return 1;
    return 0;
}

/* The code walk's events in function [fs, stop): an instruction, undecodable bytes to stop, a skipped data-in-code entry. */
typedef struct {
    int (*ins)(void *ctx, uint64_t fs, uint64_t stop, uint64_t ip, const ObjcIns *in, const uint8_t *at);
    int (*bad)(void *ctx, uint64_t fs, uint64_t stop, uint64_t ip, const uint8_t *at);
    int (*dice)(void *ctx, uint64_t fs, uint64_t ip);
    void *ctx;
} CodeWalk;

/* The reader's code walk (scan_function): each function of each code section decoded linearly, data in code skipped. */
static int code_walk(const Slice *s, const CodeWalk *w) {
    size_t i;
    int rc;
    for (i = 0; i < s->nsects; i++) {
        const Sect *x = &s->sects[i];
        const uint8_t *base;
        uint64_t ip, end;
        if (!is_code_sect(x) || !(base = bytes_at(s, x->addr, x->size))) continue;
        ip = x->addr; end = x->addr + x->size;
        while (ip < end) {
            size_t lo = 0, hi = s->nstarts;
            uint64_t stop = end, skip, fs = ip;
            ObjcIns in;
            while (lo < hi) { size_t mid = lo + (hi - lo) / 2; if (s->starts[mid] <= ip) lo = mid + 1; else hi = mid; }
            if (lo < s->nstarts && s->starts[lo] < end) stop = s->starts[lo];
            while (ip < stop) {
                if ((skip = dice_end(s, ip))) {
                    if (w->dice && (rc = w->dice(w->ctx, fs, ip))) return rc;
                    ip = skip < stop ? skip : stop;
                    continue;
                }
                if (objc_x86_decode(base + (ip - x->addr), (size_t)(stop - ip), ip, &in) != 0) {
                    if (w->bad && (rc = w->bad(w->ctx, fs, stop, ip, base + (ip - x->addr)))) return rc;
                    ip = stop;
                    break;
                }
                if (w->ins && (rc = w->ins(w->ctx, fs, stop, ip, &in, base + (ip - x->addr)))) return rc;
                ip = in.next;
            }
        }
    }
    return 0;
}

/* The candidate tail holding va, or NULL. */
static Tail *tail_at(const Tail *t, size_t n, uint64_t va) {
    size_t lo = 0, hi = n;
    if (!n || va < t[0].start || va >= t[n - 1].end) return NULL;
    while (lo < hi) { size_t mid = lo + (hi - lo) / 2; if (t[mid].start <= va) lo = mid + 1; else hi = mid; }
    return lo && va < t[lo - 1].end ? (Tail *)&t[lo - 1] : NULL;
}

/* The candidate whose function, prefix and tail, [fn, end), holds va, or NULL. */
static Tail *tail_function(const Tail *t, size_t n, uint64_t va) {
    size_t lo = 0, hi = n;
    while (lo < hi) { size_t mid = lo + (hi - lo) / 2; if (t[mid].fn <= va) lo = mid + 1; else hi = mid; }
    return lo && va < t[lo - 1].end ? (Tail *)&t[lo - 1] : NULL;
}

int objc_image_in_proven_tail(const ObjcImage *im, uint64_t va) {
    size_t n;
    const Tail *ts = tails_of(im, &n), *t = tail_at(ts, n, va);
    return t && t->proven;
}

typedef struct {
    const ObjcImage *im;
    const uint64_t *ranges; size_t n;
    ObjcRefFn fn; void *ctx;
    uint64_t fs, from;   /* the function being walked, and where its proven tail starts (UINT64_MAX: none) */
} RefWalk;

static uint64_t proven_from(RefWalk *r, uint64_t fs) {
    if (fs != r->fs) {
        size_t n;
        const Tail *ts = tails_of(r->im, &n), *t = tail_function(ts, n, fs);
        r->fs = fs; r->from = t && t->fn == fs && t->proven ? t->start : UINT64_MAX;
    }
    return r->from;
}

static int refs_ins(void *ctx, uint64_t fs, uint64_t stop, uint64_t ip, const ObjcIns *in, const uint8_t *at) {
    RefWalk *r = ctx;
    uint64_t t = 0;
    int kind = -1;
    (void)stop;
    if (ip >= proven_from(r, fs)) return 0;
    if (objc_x86_rel_transfer(in, &t)) {
        kind = OBJC_REF_BRANCH;
    } else if (in->riprel) {
        t = in->riptarget;
        kind = (objc_x86_is_ff(in, 2) || objc_x86_is_ff(in, 4)) ? OBJC_REF_BRANCH :
               in->map == 0 && in->op == 0x8D ? OBJC_REF_ADDR : objc_x86_reads_only(in) ? OBJC_REF_LOAD : OBJC_REF_OTHER;
    }
    return kind >= 0 && in_pairs(r->ranges, r->n, t) ? r->fn(r->ctx, ip, t, kind) : 0;
}

static const int WINDOW_TAILS[] = { 0, 1, 2, 4 };   /* the bytes a rel32 or disp32 may have after it */

static int refs_bad(void *ctx, uint64_t fs, uint64_t stop, uint64_t ip, const uint8_t *at) {
    RefWalk *r = ctx;
    uint64_t j;
    int q, rc;
    if (ip >= proven_from(r, fs)) return 0;
    for (j = 0; ip + j + 4 <= stop; j++) {
        int32_t d;
        memcpy(&d, at + j, 4);
        for (q = 0; q < 4; q++) {
            uint64_t tg = ip + j + 4 + (uint64_t)WINDOW_TAILS[q] + (uint64_t)(int64_t)d;
            if (in_pairs(r->ranges, r->n, tg) && (rc = r->fn(r->ctx, ip + j, tg, OBJC_REF_UNDECODED))) return rc;
        }
    }
    return 0;
}

/* Over the reader's code walk, undecodable bytes swept as sweep_undecodable does, and nothing from a proven tail. */
int objc_image_refs(const ObjcImage *im, const uint64_t *ranges, size_t n, ObjcRefFn fn, void *ctx) {
    const Slice *s = &im->s;
    RefWalk r;
    CodeWalk w;
    size_t k;
    int rc;
    if (s->im.hdr->filetype == MH_EXECUTE && !(s->im.hdr->flags & MH_PIE)) return -1;
    r.im = im; r.ranges = ranges; r.n = n; r.fn = fn; r.ctx = ctx; r.fs = UINT64_MAX; r.from = UINT64_MAX;
    w.ins = refs_ins; w.bad = refs_bad; w.dice = NULL; w.ctx = &r;
    if ((rc = code_walk(s, &w))) return rc;
    for (k = 0; k < s->res.rebases.n; k++) {
        const mrb_slot *rb = &s->res.rebases.v[k];
        uint64_t va, v;
        if (rb->type != REBASE_TYPE_POINTER || rb->seg >= s->res.nsegs) continue;
        va = s->res.segs[rb->seg].vmaddr + rb->off;
        if (read64(s, va, &v) == 0 && in_pairs(ranges, n, v) && (rc = fn(ctx, va, v, OBJC_REF_POINTER))) return rc;
    }
    return 0;
}

size_t objc_image_nbinds(const ObjcImage *im) { return im->s.nbinds; }
const char *objc_image_bind(const ObjcImage *im, size_t i, uint64_t *va) {
    if (i >= im->s.nbinds) return NULL;
    *va = im->s.binds[i].addr;
    return im->s.binds[i].name;
}

/* A DWARF EH pointer of encoding enc at p (bounded by end), its value at address va; 0, or -1 unsupported. */
static int eh_ptr(const uint8_t **p, const uint8_t *end, uint8_t enc, uint64_t va, uint64_t *out) {
    uint64_t v = 0;
    size_t w;
    if (enc == 0xff) { *out = 0; return 0; }   /* DW_EH_PE_omit */
    switch (enc & 0x0f) {
    case 0x00: case 0x04: case 0x0c: w = 8; break;   /* absptr, udata8, sdata8 */
    case 0x03: case 0x0b: w = 4; break;              /* udata4, sdata4 */
    case 0x02: case 0x0a: w = 2; break;              /* udata2, sdata2 */
    default: return -1;
    }
    if ((size_t)(end - *p) < w) return -1;
    memcpy(&v, *p, w);
    if ((enc & 0x0f) == 0x0b) v = (uint64_t)(int64_t)(int32_t)v;
    else if ((enc & 0x0f) == 0x0a) v = (uint64_t)(int64_t)(int16_t)v;
    if ((enc & 0x70) == 0x10) v += va;              /* pcrel */
    else if (enc & 0x70) return -1;
    *p += w; *out = v;
    return 0;
}
static int eh_uleb(const uint8_t **p, const uint8_t *end, uint64_t *out) {
    uint64_t v = 0; int sh = 0;
    while (*p < end && sh < 64) { uint8_t b = *(*p)++; v |= (uint64_t)(b & 0x7f) << sh; sh += 7; if (!(b & 0x80)) { *out = v; return 0; } }
    return -1;
}

/* spec: Apple's compact_unwind_encoding.h (unwind_info_section_header, its first-level index and LSDA index) and the
 * LSB's .eh_frame (CIE augmentation 'z', 'P', 'L', 'R'; FDE pc_begin, pc_range, LSDA pointer). */
int objc_image_lsda(const ObjcImage *im, const uint64_t *ranges, size_t n, uint64_t *fn) {
    const Slice *s = &im->s;
    const struct segment_command_64 *text = mi_find_segment(&s->im, "__TEXT");
    size_t i;
    for (i = 0; i < s->nsects; i++) {
        const Sect *x = &s->sects[i];
        const uint8_t *b;
        if (strcmp(x->seg, "__TEXT")) continue;
        if (!strcmp(x->sect, "__unwind_info")) {
            uint32_t h[7], e0[3], el[3], k;
            if (!text || x->size < 28 || !(b = bytes_at(s, x->addr, x->size))) return -1;
            memcpy(h, b, 28);
            if (!h[6]) continue;
            if (h[5] > x->size || (uint64_t)h[6] * 12 > x->size - h[5]) return -1;
            memcpy(e0, b + h[5], 12); memcpy(el, b + h[5] + (size_t)(h[6] - 1) * 12, 12);
            if (e0[2] > el[2] || el[2] > x->size) return -1;
            for (k = e0[2]; k + 8 <= el[2]; k += 8) {
                uint32_t off;
                memcpy(&off, b + k, 4);
                if (in_pairs(ranges, n, text->vmaddr + off)) { *fn = text->vmaddr + off; return 1; }
            }
        } else if (!strcmp(x->sect, "__eh_frame")) {
            const uint8_t *p, *end;
            uint64_t o = 0;
            if (!(b = bytes_at(s, x->addr, x->size))) return -1;
            while (o + 8 <= x->size) {
                uint32_t len, id;
                memcpy(&len, b + o, 4);
                if (!len) break;
                if (len == 0xffffffffu || len > x->size - o - 4) return -1;
                memcpy(&id, b + o + 4, 4);
                if (id) {   /* an FDE: its CIE at (o + 4) - id */
                    uint64_t cie = o + 4 - id, beg, range, augl, lsda = 0;
                    uint32_t clen;
                    uint8_t renc = 0, lenc = 0xff;
                    int hasz = 0;
                    const uint8_t *q, *qend;
                    if (id > o + 4 || cie + 8 > x->size) return -1;
                    memcpy(&clen, b + cie, 4);
                    if (clen > x->size - cie - 4 || clen < 5) return -1;
                    q = b + cie + 9; qend = b + cie + 4 + clen;   /* past length, id, version */
                    {
                        const char *aug = (const char *)q, *a;
                        uint64_t tmp;
                        while (q < qend && *q) q++;
                        if (q >= qend) return -1;
                        q++;
                        if (eh_uleb(&q, qend, &tmp) || eh_uleb(&q, qend, &tmp)) return -1;   /* code, data alignment */
                        if (eh_uleb(&q, qend, &tmp)) return -1;                              /* return register (v1: a byte; uleb reads it the same below 128) */
                        for (a = aug; *a; a++) {
                            if (*a == 'z') { if (eh_uleb(&q, qend, &tmp)) return -1; hasz = 1; }
                            else if (*a == 'R') { if (q >= qend) return -1; renc = *q++; }
                            else if (*a == 'L') { if (q >= qend) return -1; lenc = *q++; }
                            else if (*a == 'P') { uint64_t pv; uint8_t penc; if (q >= qend) return -1; penc = *q++;
                                                  if (eh_ptr(&q, qend, penc, x->addr + (uint64_t)(q - b), &pv)) return -1; }
                            else if (*a != 'S') return -1;
                        }
                    }
                    if (lenc == 0xff) { o += 4 + len; continue; }
                    if (!hasz) return -1;
                    p = b + o + 8; end = b + o + 4 + len;
                    if (eh_ptr(&p, end, renc, x->addr + (uint64_t)(p - b), &beg) || eh_ptr(&p, end, renc & 0x0f, 0, &range) ||
                        eh_uleb(&p, end, &augl) || eh_ptr(&p, end, lenc, x->addr + (uint64_t)(p - b), &lsda)) return -1;
                    if (lsda) {
                        uint64_t k;
                        for (k = 0; k < n; k++)
                            if (beg < ranges[2 * k + 1] && ranges[2 * k] < beg + range) { *fn = beg; return 1; }
                    }
                }
                o += 4 + len;
            }
        }
    }
    return 0;
}

/* ---- function tails --------------------------------------------------------------------------- */

/* Each way into a candidate tail that keeps it code; tail_lea_ok alone decides TR_LEA. */
enum {
    TR_DICE = 1u << 0, TR_INDIRECT = 1u << 1, TR_LSDA = 1u << 2, TR_SYMBOL = 1u << 3, TR_REBASE = 1u << 4,
    TR_UNWIND = 1u << 5, TR_REF = 1u << 6, TR_UNDECODED = 1u << 7, TR_LEA = 1u << 8, TR_DESYNC = 1u << 9,
    TR_ROOT = 1u << 10, TR_IMP = 1u << 11, TR_EXPORT = 1u << 12, TR_SWIFT = 1u << 13, TR_PAD = 1u << 14,
    TR_PERSONALITY = 1u << 15, TR_UNREAD = 1u << 16
};
static const char *const TR_NAME[] = {
    "data-in-code", "indirect-transfer", "lsda", "symbol", "rebased-pointer", "unwind-start", "reference", "undecoded",
    "lea", "desync", "root", "imp", "export", "swift-relative", "landing-pad", "personality", "unreadable",
};

/* A way into tail to from inside tail from, which counts once from is reachable. */
typedef struct { uint32_t from, to, why; uint64_t site; } TailEdge;

typedef struct {
    const Slice *s;
    Tail *t; size_t n, cap;
    TailEdge *e; size_t ne, ecap;
    uint8_t *bits; uint64_t blo, bhi;   /* one bit per byte of code: an instruction of some prefix starts there */
    uint64_t fs, maxt, site;            /* the function being walked, its prefix's farthest branch target */
    uint64_t andmax;                    /* an `and` with an immediate below it leaves no address (tail-taint.h) */
    uint32_t why;
    int state;                          /* 1 in a prefix, 2 past one, 0 no prefix (not a function start, or it failed) */
    int oom;
} TailScan;

static void tail_note(Tail *t, uint32_t why, uint64_t site) {
    if (!t->why) t->site = site;
    t->why |= why;
}
static void tail_hit(TailScan *c, uint64_t va, uint32_t why, uint64_t site) {
    Tail *t = tail_at(c->t, c->n, va);
    if (t) tail_note(t, why, site);
}
/* A way into t from code at src: at once from code outside every tail, else once src's tail is reachable. */
static void tail_from(TailScan *c, Tail *t, uint64_t src, uint32_t why, uint64_t site) {
    const Tail *g = tail_at(c->t, c->n, src);
    TailEdge *e;
    if (!g) { tail_note(t, why, site); return; }
    if (g == t) return;
    e = c->ne ? &c->e[c->ne - 1] : NULL;
    if (e && e->from == (uint32_t)(g - c->t) && e->to == (uint32_t)(t - c->t) && e->why == why) return;
    if (c->ne == c->ecap) {
        TailEdge *x = realloc(c->e, (c->ecap = c->ecap ? c->ecap * 2 : 256) * sizeof *x);
        if (!x) { c->oom = 1; return; }
        c->e = x;
    }
    e = &c->e[c->ne++];
    e->from = (uint32_t)(g - c->t); e->to = (uint32_t)(t - c->t); e->why = why; e->site = site;
}
static int prefix_start(const TailScan *c, uint64_t va) {
    return va >= c->blo && va < c->bhi && (c->bits[(va - c->blo) >> 3] >> ((va - c->blo) & 7) & 1);
}

static int got_tail_call(const ObjcIns *in) { return objc_x86_is_ff(in, 4) && in->riprel; }

static void scan_enter(TailScan *c, uint64_t fs) {
    size_t lo = 0, hi = c->s->nfstarts;
    if (fs == c->fs) return;
    while (lo < hi) { size_t mid = lo + (hi - lo) / 2; if (c->s->fstarts[mid] < fs) lo = mid + 1; else hi = mid; }
    c->fs = fs; c->state = lo < c->s->nfstarts && c->s->fstarts[lo] == fs; c->maxt = 0; c->why = 0; c->site = 0;
}
static void scan_why(TailScan *c, uint32_t why, uint64_t site) {
    if (!c->why) c->site = site;
    c->why |= why;
}

/* A real function start's prefix runs to the first ret, jmp rel, ud2, hlt or GOT tail call no earlier branch passes. */
static int scan_ins(void *ctx, uint64_t fs, uint64_t stop, uint64_t ip, const ObjcIns *in, const uint8_t *at) {
    TailScan *c = ctx;
    uint64_t tg;
    scan_enter(c, fs);
    if (c->state != 1) return 0;
    c->bits[(ip - c->blo) >> 3] |= (uint8_t)(1u << ((ip - c->blo) & 7));
    if (objc_x86_rel_transfer(in, &tg) && tg >= fs && tg < stop && tg > c->maxt) c->maxt = tg;
    if (((in->map == 0 && (in->op == 0xCA || in->op == 0xCB || in->op == 0xCF)) || objc_x86_is_ff(in, 2) ||
         objc_x86_is_ff(in, 3) || objc_x86_is_ff(in, 4) || objc_x86_is_ff(in, 5)) && !got_tail_call(in))
        scan_why(c, TR_INDIRECT, ip);
    if (!((in->map == 0 && (in->op == 0xC3 || in->op == 0xC2 || in->op == 0xEB || in->op == 0xE9 || in->op == 0xF4)) ||
          (in->map == 1 && in->op == 0x0B) || got_tail_call(in)) || c->maxt >= in->next)
        return 0;
    c->state = 2;
    if (in->next >= stop) return 0;
    if (c->n == c->cap) {
        Tail *g = realloc(c->t, (c->cap = c->cap ? c->cap * 2 : 256) * sizeof *g);
        if (!g) { c->oom = 1; return 1; }
        c->t = g;
    }
    c->t[c->n].start = in->next; c->t[c->n].end = stop; c->t[c->n].fn = fs;
    c->t[c->n].why = c->why; c->t[c->n].site = c->site; c->t[c->n].proven = c->t[c->n].taint = 0; c->t[c->n].excuse = 0; c->t[c->n].why0 = 0;
    c->n++;
    return 0;
}
static int scan_bad(void *ctx, uint64_t fs, uint64_t stop, uint64_t ip, const uint8_t *at) {
    TailScan *c = ctx;
    (void)stop; (void)ip; (void)at;
    scan_enter(c, fs);
    if (c->state == 1) c->state = 0;
    return 0;
}
static int scan_dice(void *ctx, uint64_t fs, uint64_t ip) {
    TailScan *c = ctx;
    scan_enter(c, fs);
    if (c->state == 1) scan_why(c, TR_DICE, ip);
    return 0;
}

/* Each reference into a tail from outside its function, lea from its prefix, and branch between its prefix's instructions. */
static int check_ins(void *ctx, uint64_t fs, uint64_t stop, uint64_t ip, const ObjcIns *in, const uint8_t *at) {
    TailScan *c = ctx;
    Tail *t;
    uint64_t tg;
    int rel = objc_x86_rel_transfer(in, &tg), lea = !rel && in->riprel && in->map == 0 && in->op == 0x8D;
    (void)fs; (void)stop;
    if (!rel && !in->riprel) return 0;
    if (!rel) tg = in->riptarget;
    if (!(t = tail_function(c->t, c->n, tg)) || (ip >= t->start && ip < t->end)) return 0;
    if (tg >= t->start && (ip < t->fn || ip >= t->end)) tail_from(c, t, ip, TR_REF, ip);
    if (lea && ip >= t->fn && ip < t->start) tail_note(t, TR_LEA, ip);
    if (rel && tg < t->start && !prefix_start(c, tg)) tail_from(c, t, ip, TR_DESYNC, ip);
    return 0;
}
/* Undecodable bytes outside a tail's own function that may encode a rel32 or disp32 into it. */
static int check_bad(void *ctx, uint64_t fs, uint64_t stop, uint64_t ip, const uint8_t *at) {
    TailScan *c = ctx;
    uint64_t j;
    int q;
    (void)fs;
    for (j = 0; ip + j + 4 <= stop; j++) {
        int32_t d;
        memcpy(&d, at + j, 4);
        for (q = 0; q < 4; q++) {
            Tail *t = tail_at(c->t, c->n, ip + j + 4 + (uint64_t)WINDOW_TAILS[q] + (uint64_t)(int64_t)d);
            if (t && (ip + j < t->fn || ip + j >= t->end)) tail_from(c, t, ip + j, TR_UNDECODED, ip + j);
        }
    }
    return 0;
}

/* The landing pads an LSDA at lva names for the function at fn; -1 when it does not read. */
static int tail_pads(TailScan *c, uint64_t fn, uint64_t lva) {
    const Sect *lx = sect_of(c->s, lva);
    const uint8_t *p, *q, *cse;
    uint64_t len, v[3];
    int enc, j, k;
    if (!lx || !(p = bytes_at(c->s, lva, lx->size - (lva - lx->addr)))) return -1;
    q = p + (lx->size - (lva - lx->addr));
    if (q - p < 3 || *p++ != 0xff) return -1;                   /* lpStart: the function's start */
    if (*p++ != 0xff) { if (!(k = mu_decode(p, q, &len))) return -1; p += k; }
    if (p >= q) return -1;
    enc = *p++;
    if (enc != 0x01 && enc != 0x03) return -1;
    if (!(k = mu_decode(p, q, &len)) || len > (uint64_t)(q - p - k)) return -1;
    p += k; cse = p + len;
    while (p < cse) {
        for (j = 0; j < 3; j++) {
            if (enc == 0x03) { if (cse - p < 4) return -1; v[j] = rd32(p); p += 4; }
            else { if (!(k = mu_decode(p, cse, &v[j]))) return -1; p += k; }
        }
        if (!(k = mu_decode(p, cse, &len))) return -1;
        p += k;
        if (v[2]) tail_hit(c, fn + v[2], TR_PAD, fn + v[2]);
    }
    return p == cse ? 0 : -1;
}
static void tail_lsda(TailScan *c, uint64_t lo, uint64_t hi) {
    Tail *t = tail_function(c->t, c->n, lo);
    size_t i = t ? (size_t)(t - c->t) : 0;
    if (!t) while (i < c->n && c->t[i].fn < lo) i++;
    for (; i < c->n && c->t[i].fn < hi; i++) tail_note(&c->t[i], TR_LSDA, lo);
}
static uint32_t rd16(const uint8_t *p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8; }

/* The CIE at b + cie: its pointer and LSDA encodings and 'z', its personality a tail hit; -1 when it does not read. */
static int tail_cie(TailScan *c, const uint8_t *b, uint64_t size, uint64_t addr, uint64_t cie, uint8_t *renc,
                    uint8_t *lenc, int *hasz) {
    const uint8_t *q, *qend;
    const char *aug, *a;
    uint64_t tmp;
    uint32_t clen;
    if (cie + 8 > size) return -1;
    memcpy(&clen, b + cie, 4);
    if (clen > size - cie - 4 || clen < 5) return -1;
    q = b + cie + 9; qend = b + cie + 4 + clen;   /* past length, id, version */
    aug = (const char *)q;
    while (q < qend && *q) q++;
    if (q >= qend) return -1;
    q++;
    if (eh_uleb(&q, qend, &tmp) || eh_uleb(&q, qend, &tmp) || eh_uleb(&q, qend, &tmp)) return -1;
    *renc = 0; *lenc = 0xff; *hasz = 0;
    for (a = aug; *a; a++) {
        if (*a == 'z') { if (eh_uleb(&q, qend, &tmp)) return -1; *hasz = 1; }
        else if (*a == 'R') { if (q >= qend) return -1; *renc = *q++; }
        else if (*a == 'L') { if (q >= qend) return -1; *lenc = *q++; }
        else if (*a == 'P') {
            uint64_t pv;
            uint8_t penc;
            if (q >= qend) return -1;
            penc = *q++;
            if (eh_ptr(&q, qend, penc, addr + (uint64_t)(q - b), &pv)) return -1;
            tail_hit(c, pv, TR_PERSONALITY, addr + cie);
        } else if (*a != 'S') return -1;
    }
    return 0;
}

/* Each function start __unwind_info and __eh_frame name, each LSDA's function and landing pads, each personality. */
static int tail_unwind(TailScan *c) {
    const Slice *s = c->s;
    const struct segment_command_64 *text = mi_find_segment(&s->im, "__TEXT");
    size_t i;
    for (i = 0; i < s->nsects; i++) {
        const Sect *x = &s->sects[i];
        const uint8_t *b;
        if (strcmp(x->seg, "__TEXT")) continue;
        if (!strcmp(x->sect, "__unwind_info")) {
            uint32_t idxoff, idxn, k, e, lo, hi;
            if (!text || x->size < 28 || !(b = bytes_at(s, x->addr, x->size)) || rd32(b) != 1) return -1;
            idxoff = rd32(b + 20); idxn = rd32(b + 24);
            if (idxoff > x->size || (uint64_t)idxn * 12 > x->size - idxoff) return -1;
            for (k = 0; k < idxn; k++) {
                const uint8_t *f = b + idxoff + (size_t)k * 12;
                uint32_t fo = rd32(f), so = rd32(f + 4);
                tail_hit(c, text->vmaddr + fo, TR_UNWIND, text->vmaddr + fo);
                if (!so || k + 1 == idxn) continue;
                if (so > x->size - 8) return -1;
                if (rd32(b + so) == 2) {
                    uint32_t epo = rd16(b + so + 4), ec = rd16(b + so + 6);
                    if ((uint64_t)so + epo + (uint64_t)ec * 8 > x->size) return -1;
                    for (e = 0; e < ec; e++) {
                        uint64_t va = text->vmaddr + rd32(b + so + epo + (size_t)e * 8);
                        tail_hit(c, va, TR_UNWIND, va);
                    }
                } else if (rd32(b + so) == 3) {
                    uint32_t epo = rd16(b + so + 4), ec = rd16(b + so + 6);
                    if ((uint64_t)so + epo + (uint64_t)ec * 4 > x->size) return -1;
                    for (e = 0; e < ec; e++) {
                        uint64_t va = text->vmaddr + fo + (rd32(b + so + epo + (size_t)e * 4) & 0xFFFFFF);
                        tail_hit(c, va, TR_UNWIND, va);
                    }
                } else return -1;
            }
            if (!idxn) continue;
            lo = rd32(b + idxoff + 8); hi = rd32(b + idxoff + (size_t)(idxn - 1) * 12 + 8);
            if (lo > hi || hi > x->size || (hi - lo) % 8) return -1;
            for (k = lo; k < hi; k += 8) {
                uint64_t fn = text->vmaddr + rd32(b + k);
                tail_lsda(c, fn, fn + 1);
                if (tail_pads(c, fn, text->vmaddr + rd32(b + k + 4))) return -1;
            }
        } else if (!strcmp(x->sect, "__eh_frame")) {
            uint64_t o = 0;
            if (!(b = bytes_at(s, x->addr, x->size))) return -1;
            while (o + 8 <= x->size) {
                uint32_t len, id;
                uint8_t renc, lenc;
                int hasz;
                memcpy(&len, b + o, 4);
                if (!len) break;
                if (len == 0xffffffffu || len > x->size - o - 4) return -1;
                memcpy(&id, b + o + 4, 4);
                if (!id) { if (tail_cie(c, b, x->size, x->addr, o, &renc, &lenc, &hasz)) return -1; }
                else {
                    const uint8_t *p = b + o + 8, *end = b + o + 4 + len;
                    uint64_t beg, range, augl, lsda = 0;
                    if (id > o + 4 || tail_cie(c, b, x->size, x->addr, o + 4 - id, &renc, &lenc, &hasz)) return -1;
                    if (eh_ptr(&p, end, renc, x->addr + (uint64_t)(p - b), &beg) || eh_ptr(&p, end, renc & 0x0f, 0, &range))
                        return -1;
                    tail_hit(c, beg, TR_UNWIND, x->addr + o);
                    if (lenc != 0xff) {
                        if (!hasz || eh_uleb(&p, end, &augl) || eh_ptr(&p, end, lenc, x->addr + (uint64_t)(p - b), &lsda)) return -1;
                        if (lsda) { tail_lsda(c, beg, beg + range); if (tail_pads(c, beg, lsda)) return -1; }
                    }
                }
                o += 4 + len;
            }
        }
    }
    return 0;
}

typedef struct { TailScan *c; uint64_t base; } TailTrie;

static int tail_export(const mexp_terminal *t, void *ctx) {
    TailTrie *x = ctx;
    const uint8_t *p = t->info;
    uint64_t v;
    int k;
    if (t->flags & EXPORT_SYMBOL_FLAGS_REEXPORT) return 0;
    if (!(k = mu_decode(p, t->info_end, &v))) return 1;
    p += k;
    tail_hit(x->c, x->base + v, TR_EXPORT, x->base + v);
    if ((t->flags & EXPORT_SYMBOL_FLAGS_KIND_MASK) == 0x02) tail_hit(x->c, v, TR_EXPORT, v);   /* absolute: lld writes it less the base */
    if (t->flags & EXPORT_SYMBOL_FLAGS_STUB_AND_RESOLVER) {
        if (!mu_decode(p, t->info_end, &v)) return 1;
        tail_hit(x->c, x->base + v, TR_EXPORT, x->base + v);
    }
    return 0;
}

typedef struct { TailScan *c; uint64_t text; } TailLc;

/* The entry point (LC_MAIN, a thread command's rip) and the export trie; 1, which stops the walk, when one does not read. */
static int tail_lc(const struct load_command *lc, void *ctx) {
    TailLc *l = ctx;
    const Slice *s = l->c->s;
    if (lc->cmd == LC_MAIN) {
        const struct entry_point_command *e = (const void *)lc;
        tail_hit(l->c, l->text + e->entryoff, TR_ROOT, l->text + e->entryoff);
    } else if (lc->cmd == LC_UNIXTHREAD || lc->cmd == LC_THREAD) {
        const uint8_t *p = (const uint8_t *)lc + 8, *end = (const uint8_t *)lc + lc->cmdsize;
        while (end - p >= 8) {
            uint32_t flavor = rd32(p), count = rd32(p + 4);
            p += 8;
            if ((uint64_t)count * 4 > (uint64_t)(end - p)) return 1;
            if (flavor == 4) {   /* x86_THREAD_STATE64: rip after rax..r15 */
                uint64_t rip;
                if (count < 34) return 1;
                memcpy(&rip, p + 16 * 8, 8);
                tail_hit(l->c, rip, TR_ROOT, rip);
            }
            p += (size_t)count * 4;
        }
    } else if (lc->cmd == LC_DYLD_INFO || lc->cmd == LC_DYLD_INFO_ONLY || lc->cmd == LC_DYLD_EXPORTS_TRIE) {
        uint32_t off, size;
        TailTrie x;
        const char *why = NULL;
        if (lc->cmd == LC_DYLD_EXPORTS_TRIE) { off = ((const struct linkedit_data_command *)lc)->dataoff; size = ((const struct linkedit_data_command *)lc)->datasize; }
        else { off = ((const struct dyld_info_command *)lc)->export_off; size = ((const struct dyld_info_command *)lc)->export_size; }
        x.c = l->c; x.base = l->text;
        if (size && (!mo_fits(off, size, s->im.size) || mexp_trie_walk(s->im.buf + off, size, tail_export, &x, &why) != MEXP_WALK_DONE))
            return 1;
    }
    return 0;
}

/* Each implementation a method list names, a relative list's included. */
static int tail_imps(TailScan *c) {
    const Slice *s = c->s;
    mml_walk w;
    uint32_t i, e;
    memset(&w, 0, sizeof w);
    if (mml_walk_image(&s->im, &w) != MML_OK) return -1;
    for (i = 0; i < w.n; i++) {
        const mml_ref *r = &w.refs[i];
        uint32_t es = r->header & ~MML_FLAG_MASK;
        int rel = (r->header & MML_RELATIVE) != 0;
        if (es < (rel ? MML_REL_ENTSIZE : MML_ABS_ENTSIZE)) { mml_walk_free(&w); return -1; }
        for (e = 0; e < r->count; e++) {
            uint64_t ev = r->list_va + 8 + (uint64_t)e * es, imp;
            const uint8_t *p = bytes_at(s, ev + (rel ? 8 : 16), rel ? 4 : 8);
            if (!p) { mml_walk_free(&w); return -1; }
            if (rel) imp = ev + 8 + (uint64_t)(int64_t)(int32_t)rd32(p);
            else memcpy(&imp, p, 8);
            tail_hit(c, imp, TR_IMP, ev);
        }
    }
    mml_walk_free(&w);
    return 0;
}

/* Whether a tail its own prefix takes the address of is only read as data; if not, the rule and its site are kept. */
static int tail_lea_ok(const TailScan *c, Tail *t) {
    uint64_t sink;
    if (!(t->why & TR_LEA) || t->excuse) return 1;
    t->taint = objc_tail_taint(bytes_at(c->s, t->fn, t->start - t->fn), t->fn, t->start, t->end, c->andmax, &sink);
    if (t->taint) t->site = sink;
    return !t->taint;
}

static int cmp_tail(const void *x, const void *y) {
    const Tail *a = x, *b = y;
    return a->start < b->start ? -1 : a->start > b->start;
}
static int cmp_edge(const void *x, const void *y) {
    const TailEdge *a = x, *b = y;
    return a->from < b->from ? -1 : a->from > b->from;
}

/* Reachable tails, the least fixpoint from those with a way in: each way in from a reachable tail makes its target one. */
static int tails_reach(TailScan *c) {
    size_t *first, *work, nw = 0, i, k;
    uint8_t *reach;
    if (c->ne) qsort(c->e, c->ne, sizeof *c->e, cmp_edge);
    first = malloc((c->n + 1) * sizeof *first); work = malloc((c->n + 1) * sizeof *work); reach = calloc(c->n + 1, 1);
    if (!first || !work || !reach) { free(first); free(work); free(reach); return -1; }
    for (i = 0, k = 0; i <= c->n; i++) { while (k < c->ne && c->e[k].from < i) k++; first[i] = k; }
    for (i = 0; i < c->n; i++)
        if ((c->t[i].why & ~TR_LEA) || !tail_lea_ok(c, &c->t[i])) { reach[i] = 1; work[nw++] = i; }
    while (nw) {
        size_t g = work[--nw];
        for (k = first[g]; k < first[g + 1]; k++) {
            Tail *t = &c->t[c->e[k].to];
            tail_note(t, c->e[k].why, c->e[k].site);
            if (!reach[c->e[k].to]) { reach[c->e[k].to] = 1; work[nw++] = c->e[k].to; }
        }
    }
    for (i = 0; i < c->n; i++) c->t[i].proven = !reach[i];
    free(first); free(work); free(reach);
    return 0;
}

static void tail_why_names(uint32_t why, char *out, size_t n) {
    size_t k, used = 0;
    out[0] = 0;
    for (k = 0; k < sizeof TR_NAME / sizeof *TR_NAME; k++)
        if (why & (1u << k) && used < n) used += (size_t)snprintf(out + used, n - used, "%s%s", used ? "," : "", TR_NAME[k]);
}

/* E as no read of the artifact's tails has judged it, not applied for WHY. */
static void tail_excuse_reset(ObjcTailExcuse *e, const char *why) {
    e->applied = 0; e->why_not = why; e->disprovers[0] = 0; e->rule = NULL;
    e->fn = e->start = e->first_other = e->sink = 0; e->padding = e->other = 0;
    free(e->also); e->also = NULL; e->n_also = 0;
}

/* Each declared excuse's function and tail, when its symbol, bytes and ways in let it waive that tail's lea walk. */
static void tail_excuses(TailScan *c) {
    const Slice *s = c->s;
    size_t k, i;
    for (k = 0; k < s->a->n_tail_excuses; k++) {
        ObjcTailExcuse *e = &s->a->tail_excuses[k];
        unsigned char d[CC_SHA256_DIGEST_LENGTH];
        char hex[65];
        const uint8_t *b;
        uint64_t f = 0, sink;
        size_t n = 0;
        Tail *t = NULL;
        int rule;
        tail_excuse_reset(e, "out-of-memory");
        for (i = 0; i < s->nsyms; i++) {
            const struct nlist_64 *nl = &s->nl[i];
            if ((nl->n_type & N_STAB) || (nl->n_type & N_TYPE) != N_SECT || nl->n_un.n_strx >= s->strsize ||
                strcmp(s->strtab + nl->n_un.n_strx, e->symbol))
                continue;
            n++; f = nl->n_value;
        }
        if (!n) { e->why_not = "symbol-absent"; continue; }
        if (n > 1) { e->why_not = "symbol-not-unique"; continue; }
        for (i = 0; i < c->n && !t; i++) if (c->t[i].fn == f) t = &c->t[i];
        if (!t) { e->why_not = is_start(s, f) ? "no-tail" : "not-a-function-start"; continue; }
        if (!(b = bytes_at(s, f, t->end - f))) { e->why_not = "unreadable"; continue; }
        CC_SHA256(b, (CC_LONG)(t->end - f), d);
        for (i = 0; i < sizeof d; i++) snprintf(hex + 2 * i, 3, "%02x", d[i]);
        if (strcmp(hex, e->sha256)) { e->why_not = "hash-mismatch"; continue; }
        if (!(t->why & TR_LEA)) { e->why_not = "no-lea"; continue; }
        if (!(rule = objc_tail_taint(b, f, t->start, t->end, c->andmax, &sink))) { e->why_not = "walk-passes"; continue; }
        if (objc_tail_unreached(b, f, t->start, t->end, &e->padding, &e->other, &e->first_other)) e->padding = e->other = -1;
        e->rule = objc_tail_taint_rule(rule); e->sink = sink;
        if (e->other != e->declared_other) { e->why_not = "unreached-other"; continue; }
        e->fn = f; e->start = t->start; e->why_not = "out-of-memory";
        t->excuse = k + 1; t->why0 = t->why;
    }
}

/* An excuse applies only where TR_LEA was its tail's one way in after the fixpoint: proven, else other-disprover. */
static void tail_excuses_settle(TailScan *c) {
    size_t i;
    for (i = 0; i < c->n; i++) {
        Tail *t = &c->t[i];
        ObjcTailExcuse *e;
        if (!t->excuse) continue;
        e = &c->s->a->tail_excuses[t->excuse - 1];
        if (t->proven) { e->applied = 1; e->why_not = NULL; continue; }
        e->why_not = "other-disprover";
        tail_why_names(t->why & ~TR_LEA, e->disprovers, sizeof e->disprovers);
        t->excuse = 0;
        if (!(t->why0 & ~TR_LEA)) (void)tail_lea_ok(c, t);
    }
}

static int cmp_also(const void *x, const void *y) {
    const uint64_t *a = x, *b = y;
    return a[0] != b[0] ? (a[0] < b[0] ? -1 : 1) : a[1] < b[1] ? -1 : a[1] > b[1];
}

static int cmp_via(const void *x, const void *y) {
    const size_t *a = x, *b = y;
    return a[0] != b[0] ? (a[0] < b[0] ? -1 : 1) : a[1] < b[1] ? -1 : a[1] > b[1];
}

/* Each tail proven only because an applied excuse's is: what retiring that excuse alone would make reachable, from
 * the excused tail through tails the fixpoint left proven (reachability is a union, so one excuse always suffices). */
static int tail_excuses_attribute(ObjcImage *im, TailScan *c) {
    ObjcAnalysis *a = c->s->a;
    size_t *first = malloc((c->n + 1) * sizeof *first), *work = malloc((c->n + 1) * sizeof *work), i, k, nw, cap = 0;
    uint8_t *seen = malloc(c->n + 1);
    int rc = -1;
    if (!first || !work || !seen) goto out;
    for (i = 0, k = 0; i <= c->n; i++) { while (k < c->ne && c->e[k].from < i) k++; first[i] = k; }
    for (i = 0; i < c->n; i++) {
        ObjcTailExcuse *e;
        if (!c->t[i].excuse || !c->t[i].proven) continue;
        e = &a->tail_excuses[c->t[i].excuse - 1];
        memset(seen, 0, c->n); seen[i] = 1; nw = 0; work[nw++] = i;
        while (nw) {
            size_t g = work[--nw];
            for (k = first[g]; k < first[g + 1]; k++) {
                size_t to = c->e[k].to;
                void *p;
                if (seen[to] || !c->t[to].proven) continue;
                seen[to] = 1; work[nw++] = to;
                if (im->nvia == cap) {
                    if (!(p = realloc(im->via, (cap = cap ? cap * 2 : 16) * sizeof *im->via))) goto out;
                    im->via = p;
                }
                im->via[im->nvia][0] = to; im->via[im->nvia++][1] = c->t[i].excuse - 1;
                if (!(p = realloc(e->also, (e->n_also + 1) * sizeof *e->also))) goto out;
                e->also = p; e->also[e->n_also][0] = c->t[to].fn; e->also[e->n_also++][1] = c->t[to].start;
            }
        }
    }
    if (im->nvia) qsort(im->via, im->nvia, sizeof *im->via, cmp_via);
    for (i = 0; i < a->n_tail_excuses; i++)
        if (a->tail_excuses[i].n_also) qsort(a->tail_excuses[i].also, a->tail_excuses[i].n_also, sizeof *a->tail_excuses[i].also, cmp_also);
    rc = 0;
out:
    free(first); free(work); free(seen);
    return rc;
}

/* Out of memory: no tail is proven, and each declared excuse says so. */
static void tail_excuses_oom(ObjcImage *im) {
    size_t k;
    if (!im->artifact) return;
    for (k = 0; k < im->s.a->n_tail_excuses; k++) tail_excuse_reset(&im->s.a->tail_excuses[k], "out-of-memory");
}

/* Every function's candidate tail, proven when no way in (TR_) reaches it; out of memory, none. */
static void tails_compute(ObjcImage *im) {
    const Slice *s = &im->s;
    const struct segment_command_64 *text = mi_find_segment(&s->im, "__TEXT"), *zero = mi_find_segment(&s->im, "__PAGEZERO");
    TailScan c;
    CodeWalk w;
    TailLc l;
    size_t i, k;
    int unread = 0;
    im->tails_done = 1;
    for (k = 0; im->artifact && k < s->a->n_tail_excuses; k++) tail_excuse_reset(&s->a->tail_excuses[k], "not-evaluated");
    if (!text || (s->im.hdr->filetype == MH_EXECUTE && !(s->im.hdr->flags & MH_PIE))) return;
    memset(&c, 0, sizeof c);
    c.s = s; c.fs = UINT64_MAX; c.blo = UINT64_MAX;
    c.andmax = zero && !zero->vmaddr && zero->vmsize >= ((uint64_t)1 << 32) ? text->vmaddr : 0;
    for (i = 0; i < s->nsects; i++)
        if (is_code_sect(&s->sects[i])) {
            if (s->sects[i].addr < c.blo) c.blo = s->sects[i].addr;
            if (s->sects[i].addr + s->sects[i].size > c.bhi) c.bhi = s->sects[i].addr + s->sects[i].size;
        }
    if (c.blo >= c.bhi || c.bhi - c.blo > ((uint64_t)1 << 34)) return;
    if (!(c.bits = calloc((size_t)((c.bhi - c.blo + 7) / 8), 1))) { tail_excuses_oom(im); return; }
    w.ins = scan_ins; w.bad = scan_bad; w.dice = scan_dice; w.ctx = &c;
    code_walk(s, &w);
    if (c.n) qsort(c.t, c.n, sizeof *c.t, cmp_tail);
    w.ins = check_ins; w.bad = check_bad; w.dice = NULL;
    if (!c.oom) code_walk(s, &w);
    free(c.bits); c.bits = NULL;
    for (i = 0; i < s->nsyms; i++) {
        const struct nlist_64 *n = &s->nl[i];
        if ((n->n_type & N_STAB) || (n->n_type & N_TYPE) != N_UNDF) tail_hit(&c, n->n_value, TR_SYMBOL, n->n_value);
    }
    for (k = 0; k < s->res.rebases.n; k++) {
        const mrb_slot *r = &s->res.rebases.v[k];
        const uint8_t *p;
        uint64_t va, v = 0;
        if (r->seg >= s->res.nsegs) { unread = 1; continue; }
        va = s->res.segs[r->seg].vmaddr + r->off;
        if (r->type == REBASE_TYPE_POINTER) { if (read64(s, va, &v)) { unread = 1; continue; } }
        else if ((p = bytes_at(s, va, 4))) v = rd32(p);
        else { unread = 1; continue; }
        tail_hit(&c, v, TR_REBASE, va);
    }
    for (i = 0; i < s->a->n_bridge_roots; i++) tail_hit(&c, s->a->bridge_roots[i], TR_ROOT, s->a->bridge_roots[i]);
    for (i = 0; i < s->nsects; i++) {
        const Sect *x = &s->sects[i];
        const uint8_t *b;
        uint64_t o;
        if ((x->flags & SECTION_TYPE) == S_INIT_FUNC_OFFSETS) {
            if (!(b = bytes_at(s, x->addr, x->size))) { unread = 1; continue; }
            for (o = 0; o + 4 <= x->size; o += 4) tail_hit(&c, text->vmaddr + rd32(b + o), TR_ROOT, x->addr + o);
        }
        if (!strncmp(x->sect, "__swift5_", 9)) {
            if (!(b = bytes_at(s, x->addr, x->size))) { unread = 1; continue; }
            for (o = 0; o + 4 <= x->size; o += 4) {
                uint64_t tg = x->addr + o + (uint64_t)(int64_t)(int32_t)rd32(b + o);
                tail_hit(&c, tg, TR_SWIFT, x->addr + o); tail_hit(&c, tg & ~(uint64_t)1, TR_SWIFT, x->addr + o);
                tail_hit(&c, tg & ~(uint64_t)3, TR_SWIFT, x->addr + o);
            }
        }
    }
    l.c = &c; l.text = text->vmaddr;
    if (!mi_each_lc(&s->im, tail_lc, &l) || tail_unwind(&c) || tail_imps(&c)) unread = 1;
    if (unread) for (i = 0; i < c.n; i++) tail_note(&c.t[i], TR_UNREAD, c.t[i].start);
    if (im->artifact) tail_excuses(&c);
    if (c.oom || tails_reach(&c)) { free(c.t); free(c.e); tail_excuses_oom(im); return; }
    if (im->artifact) {
        tail_excuses_settle(&c);
        if (tail_excuses_attribute(im, &c)) { free(c.t); free(c.e); free(im->via); im->via = NULL; im->nvia = 0; tail_excuses_oom(im); return; }
    }
    free(c.e);
    im->tails = c.t; im->ntails = c.n;
}

size_t objc_image_ntails(const ObjcImage *im) { size_t n; tails_of(im, &n); return n; }

const char *objc_image_tail_excuse(const ObjcImage *im, size_t i) {
    size_t n;
    const Tail *t = tails_of(im, &n);
    return i < n && t[i].excuse && t[i].proven ? im->s.a->tail_excuses[t[i].excuse - 1].id : NULL;
}

const char *objc_image_tail_via(const ObjcImage *im, size_t i, size_t k) {
    size_t n, lo = 0, hi;
    tails_of(im, &n);
    hi = im->nvia;
    while (lo < hi) { size_t m = lo + (hi - lo) / 2; if (im->via[m][0] < i) lo = m + 1; else hi = m; }
    return lo + k < im->nvia && im->via[lo + k][0] == i ? im->s.a->tail_excuses[im->via[lo + k][1]].id : NULL;
}

const char *objc_image_tail_taint(const ObjcImage *im, size_t i) {
    size_t n;
    const Tail *t = tails_of(im, &n);
    return i < n ? objc_tail_taint_rule(t[i].taint) : NULL;
}

const char *objc_image_tail(const ObjcImage *im, size_t i, uint64_t *fn, uint64_t *start, uint64_t *end, uint64_t *site,
                            char *why, size_t n) {
    const Tail *t;
    size_t k, used = 0, nt;
    const Tail *ts = tails_of(im, &nt);
    if (i >= nt || !n) return NULL;
    t = &ts[i];
    *fn = t->fn; *start = t->start; *end = t->end; *site = t->proven ? 0 : t->site;
    why[0] = 0;
    if (t->proven) { snprintf(why, n, "proven"); return why; }
    for (k = 0; k < sizeof TR_NAME / sizeof *TR_NAME; k++)
        if (t->why & (1u << k) && used < n) used += (size_t)snprintf(why + used, n - used, "%s%s", used ? "," : "", TR_NAME[k]);
    return why;
}
