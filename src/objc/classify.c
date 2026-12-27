/* classify.c -- one verdict per dispatch site, with the proof or the reason it is unproven.
 *
 * Receivers close first (binding.c: measured operands, then the reviewed receipt), then through
 * reviewed R2 type evidence (source-evidence.c), then by downcast refinement: a send whose
 * receiver operand is the very value an earlier `isKindOfClass:` was sent with a class operand,
 * on a path where that send answered YES (the reader's path conditions, report.h ObjcCond), is
 * sent to an instance of that class or a subclass. A different value, a NO path or a value
 * produced again since does not refine.
 *
 * Verdicts (the spec's five, and spi under an overlay; `provided` belongs to provider verification, not here):
 *   floor-supported  the floor runtime capture resolves KIND SELECTOR on the receiver's class
 *                    chain -- an implementation measured on 10.9.5 with its image -- or the
 *                    artifact itself implements it on that chain (its own class or category), or
 *                    a shipped image of its closure does (main.m "The shipped closure": the
 *                    finding then names that image), or
 *                    a cluster witness shows the concrete class +alloc returns implements it, or
 *                    the receiver is an id<P> and P's 10.9 declaration requires it (protocol_verdict), or
 *                    R1 below holds.
 *   guarded          the method is absent from the floor chain, the reader measured a
 *                    respondsToSelector: of exactly this selector, sent to exactly this receiver
 *                    value, answering YES on every path to the send, and the build evidence
 *                    holds a reviewed guard record for this function and selector. A measured
 *                    guard without a reviewed record, or a record without a measured guard, is not.
 *   unsupported      the receiver's class chain is fully measured on the floor and none of it,
 *                    nor the artifact, implements the method, no subclass on the floor does either,
 *                    and no guard was measured; or the receiver's class is a later one the newer
 *                    SDK declares. A later API need not be on any list: absence is measured.
 *   unresolved       anything this module cannot prove either way: an open receiver or selector,
 *                    a class from an image whose methods the capture did not record, a framework
 *                    outside the reference closure, a subclass that implements the method (class
 *                    cluster or private), a measured guard awaiting review, or R1 not applying;
 *                    and every verdict the map would give (all but an open selector or receiver) when
 *                    the artifact links an image the map does not cover (verdict_of, the coverage gate).
 *   spi              with an overlay in force: the method, or the receiver's class, is an overlay image's, and neither
 *                    the overlay's headers nor the floor SDK's declare it (spi_verdict).
 *
 * R1, root-method witness (design revision R1 in the plan, as amended): a reviewed root selector
 * (the capture's "check root-selector" rows, which must be the manifest's list) on a receiver
 * whose class the floor runtime alone does not give. The witness measures method existence, not
 * behaviour: an NSProxy-rooted class resolves the root selectors (that NSProxy forwards or
 * raises is behaviour) and counts as implementing them. (a) An application-defined class whose
 * superclass chain, through the artifact's own class records, reaches a floor class: R1 holds
 * when that class's witness row resolves the selector for the kind. A chain that ends at an
 * artifact root, or leaves the artifact for a class outside the reference, has no root proof.
 * (b) A receiver of unknown class -- an incoming argument, a collection element, an `id` result,
 * anything the receiver closure left open, but not a super send: R1 holds when the witness
 * resolves the selector, for both kinds, on every captured floor class except the measured
 * non-implementing ones, which reference.c has already held to the reviewed root_exceptions (any
 * other set is cannot-measure), and when the analyzed closure's own classes are measured too
 * (objc_measure_class_roots below): every class the artifact defines, provider code linked into
 * it included, reaches through its superclass chain -- the artifact's own class records, then the
 * floor capture's class rows -- an NSObject or NSProxy root, and every dependency is in the floor
 * capture, whose witness then covers each class it brings. A class with any other root, an
 * unreadable superclass or one outside the reference, or a dependency the capture did not load,
 * keeps R1 off every receiver of unknown class in that artifact, and the report names it. Run-time
 * class creation is refused by the reader (macho-reader.c). The measured non-implementing floor
 * classes are the accepted residual risk: such a receiver could be one of them. The proof names
 * them, and every report lists them with the witness identity (main.m). The plan's R1 selector set
 * adds retain, release, autorelease and +class, whose measured exception sets are strict subsets of
 * those classes, recorded per selector (reference.c holds each to its record): a send of one of them
 * names its own set as the residual risk. -class has no recorded set and is held to the six it
 * measures, so class closes on a receiver of unknown class, which could be sent either kind, with
 * both kinds' sets together -- the six -- as its risk. Classes loaded later
 * (bundles, plug-ins) are outside the measurement, a stated limit. With no witness rows R1 never
 * applies. */
#include "own-source.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const char *VERDICT[] = { "floor-supported", "provided", "guarded", "unsupported", "unresolved", "spi" };
const char *objc_verdict_name(ObjcVerdict v) { return VERDICT[v]; }

static const char *rt_get3(const ObjcMap *m, const char *x, const char *y, const char *z) {
    char key[1024];
    snprintf(key, sizeof key, "%s\t%s\t%s", x, y, z);
    return objc_map_get(m, key);
}

/* The floor capture recorded this class's method lists: its image is required (or a fixture). */
static int rt_measured(const ObjcAnalysis *a, const ObjcRtClass *c) {
    const char *role = objc_map_get(a->rt_image_role, c->image);
    return role && (!strcmp(role, "required") || !strcmp(role, "fixture"));
}

const ObjcEvidence *objc_app_class(const ObjcAnalysis *a, const char *name) {
    size_t i;
    for (i = 0; i < a->n_evidence; i++)
        if (a->evidence[i].kind == OBJC_EV_CLASS_DEF && a->evidence[i].name && !strcmp(a->evidence[i].name, name))
            return &a->evidence[i];
    return NULL;
}

const ObjcEvidence *objc_app_method(const ObjcAnalysis *a, const char *cls, const char *kind, const char *sel) {
    size_t i;
    for (i = 0; i < a->n_evidence; i++) {
        const ObjcEvidence *e = &a->evidence[i];
        if (e->kind == OBJC_EV_METHOD_DEF && e->owner && e->method_kind && e->selector && !strcmp(e->owner, cls) &&
            !strcmp(e->method_kind, kind) && !strcmp(e->selector, sel))
            return e;
    }
    return NULL;
}

/* A collision (objc_floor_class) on the chain gives no floor ancestor, *lacks naming it. Past the artifact's own
 * class, each superclass is the class its reference binds (objc_floor_class_bound). */
const char *objc_floor_ancestor(const ObjcAnalysis *a, const char *cls, const char **lacks) {
    const char *lib = NULL;
    int depth;
    for (depth = 0; depth < OBJC_CHAIN_MAX; depth++) {
        ObjcFloorClass q;
        const ObjcEvidence *c;
        ObjcFloorStatus st = objc_floor_class_bound(a, cls, lib, &q);
        if (st == OBJC_FLOOR_COLLIDES) break;
        if (st == OBJC_FLOOR_ONE) { if (rt_measured(a, q.one)) return q.one->name; break; }
        if (!(c = objc_app_class(a, cls)) || !c->owner) break;
        cls = c->owner; lib = c->bound;
    }
    *lacks = cls;
    return NULL;
}

static int is_root_selector(const ObjcAnalysis *a, const char *sel) {
    size_t i;
    for (i = 0; i < a->n_root_selectors; i++) if (!strcmp(a->root_selectors[i], sel)) return 1;
    return 0;
}

/* The one dispatch record at site, or NULL -- also for a call read once per incoming path
 * (macho-reader.c): which path's send a later test or receiver is about is not known, so a
 * condition or result naming that site proves nothing here (binding.c types such a result only
 * when every path agrees). */
static const ObjcEvidence *dispatch_at(const ObjcAnalysis *a, const char *slice, uint64_t site, size_t *idx) {
    size_t i;
    const ObjcEvidence *hit = NULL;
    for (i = 0; i < a->n_evidence; i++)
        if (a->evidence[i].kind == OBJC_EV_DISPATCH_CALL && a->evidence[i].address == site && !strcmp(a->evidence[i].slice, slice)) {
            if (hit || a->evidence[i].incoming) return NULL;
            if (idx) *idx = i;
            hit = &a->evidence[i];
        }
    return hit;
}

static ObjcSend *send_of(ObjcAnalysis *a, size_t ev) {
    size_t i;
    for (i = 0; i < a->n_sends; i++) if (a->sends[i].evidence == ev) return &a->sends[i];
    return NULL;
}

/* Two operands are the same value only when the reader named its producer: a dispatch result,
 * an incoming argument, or a class operand. */
static int same_value(const ObjcValue *x, const ObjcValue *y) {
    if (x->form != y->form || x->ref != y->ref) return 0;
    return x->form == OBJC_VAL_RESULT || x->form == OBJC_VAL_ARGUMENT || x->form == OBJC_VAL_CLASS_CACHE ||
           x->form == OBJC_VAL_CLASSREF || x->form == OBJC_VAL_CLASS_LITERAL;
}

static int sel_operand_is(const ObjcValue *v, const char *sel) {
    return v->text && !strcmp(v->text, sel) &&
           (v->form == OBJC_VAL_SEL_CACHE || v->form == OBJC_VAL_SELREF || v->form == OBJC_VAL_SEL_LITERAL ||
            v->form == OBJC_VAL_SEL_NSSTRING);
}

/* ---- downcast refinement ---------------------------------------------------------------- */

static int refine_downcasts(ObjcAnalysis *a) {
    size_t i, c;
    for (i = 0; i < a->n_sends; i++) {
        ObjcSend *s = &a->sends[i];
        const ObjcEvidence *e = &a->evidence[s->evidence];
        if (s->origin != OBJC_ORIGIN_OPEN || !s->selector) continue;
        for (c = 0; c < e->nconds; c++) {
            size_t kidx;
            const ObjcEvidence *k;
            const ObjcSend *ks;
            char basis[1024];
            if (!e->conds[c].value || !(k = dispatch_at(a, e->slice, e->conds[c].site, &kidx))) continue;
            if (!(ks = send_of(a, kidx)) || !ks->selector || strcmp(ks->selector, "isKindOfClass:")) continue;
            if (!same_value(&k->receiver, &e->receiver)) continue;
            if (!(k->arg.form == OBJC_VAL_CLASS_CACHE || k->arg.form == OBJC_VAL_CLASSREF ||
                  k->arg.form == OBJC_VAL_CLASS_LITERAL) || !k->arg.text) continue;
            snprintf(basis, sizeof basis, "downcast: isKindOfClass: %s at 0x%llx answered YES for this value; measured: %s",
                     k->arg.text, (unsigned long long)k->address, s->reason ? s->reason : "-");
            if (objc_set_string(&s->receiver, k->arg.text) || objc_set_string(&s->method_kind, "-") ||
                objc_set_string(&s->bound, objc_classref_bound(a, k->slice, &k->arg)) ||
                objc_set_string(&s->basis, basis) || objc_set_string(&s->reason, NULL))
                return objc_fail(a, "out-of-memory", NULL, 0, "downcast");
            s->origin = OBJC_ORIGIN_DOWNCAST; s->exact = 0; s->allocated = 0;
            break;
        }
    }
    return OBJC_OK;
}

/* ---- verdicts ------------------------------------------------------------------------------ */

/* ObjcFinding's spi fields. */
typedef struct { const char *overlay, *kind, *selector; char owner[256]; } Spi;

typedef struct {
    ObjcVerdict v;
    char framework[256], proof[2048], alternatives[1024];
    int r1, open;   /* open: the reader left the selector or receiver open, which rests on nothing in the map */
    size_t image;   /* ObjcFinding.image: 0 none, 1 the artifact, k + 1 shipped image k */
    Spi spi;
} Verdict;

static void set(Verdict *o, ObjcVerdict v, const char *fw, const char *fmt, const char *x, const char *y, const char *z) {
    o->v = v;
    snprintf(o->framework, sizeof o->framework, "%s", fw ? fw : "");
    snprintf(o->proof, sizeof o->proof, fmt, x ? x : "", y ? y : "", z ? z : "");
}

/* Whether kind/sel resolves on floor class cls's runtime chain: 1 yes (owner/image set), 0 no
 * with every class on the chain measured, -1 an unmeasured class on the way (owner = it), -2 a
 * superclass with no single definition in the artifact's floor closure (owner = it), -3 a class
 * on the chain that the artifact defines as well (owner = it), whose own methods are not the floor
 * class's, -4 a class on the chain whose method several images define in no known order (owner = it and the method, image =
 * them). A category of the closure's own answers with *artifact 1 + its image (0 the artifact). */
static int floor_resolves(const ObjcAnalysis *a, const char *cls, const char *kind, const char *sel,
                          char *owner, size_t ownersz, const char **image, int *artifact) {
    ObjcFloorClass q;
    ObjcFloorStatus st = objc_floor_class(a, cls, &q);
    const ObjcRtClass *c = q.one;
    int depth;
    *artifact = 0;
    if (st == OBJC_FLOOR_COLLIDES) { snprintf(owner, ownersz, "%s", cls); *image = NULL; return -3; }
    for (depth = 0; c && depth < OBJC_CHAIN_MAX; depth++) {
        const char *img, *k;
        const ObjcEvidence *m;
        if ((m = objc_app_method(a, c->name, kind, sel))) { snprintf(owner, ownersz, "%s", c->name); *image = NULL; *artifact = 1 + (int)m->image; return 1; }
        if (!rt_measured(a, c)) { snprintf(owner, ownersz, "%s", c->name); *image = c->image; return -1; }
        for (k = kind; k; k = !c->super && !strcmp(k, "+") ? "-" : NULL)
            if ((img = objc_rt_collision(a, c, k, sel))) { snprintf(owner, ownersz, "%s%s %s", k, c->name, sel); *image = img; return -4; }
        if ((img = objc_rt_method(a, c, kind, sel))) { snprintf(owner, ownersz, "%s%s", kind, c->name); *image = img; return 1; }
        if (!c->super && !strcmp(kind, "+") && (img = objc_rt_method(a, c, "-", sel))) {
            snprintf(owner, ownersz, "-%s", c->name); *image = img; return 1;   /* a root's instance methods answer class messages */
        }
        if (!c->super) break;
        if ((st = objc_floor_class(a, c->super, &q)) != OBJC_FLOOR_ONE) {
            snprintf(owner, ownersz, "%s", c->super); *image = NULL;
            return st == OBJC_FLOOR_COLLIDES ? -3 : -2;
        }
        c = q.one;
    }
    return 0;
}

/* The verdict of a send that OWNER ("-CLASS"), a floor class, answers with its SEL in IMAGE; SUB is the application class
 * that inherits it, or NULL. */
static void floor_proof(const ObjcAnalysis *a, Verdict *o, const char *owner, const char *sel, const char *image, const char *sub) {
    const char *ov = objc_overlay_of_image(a, image);
    char buf[2048];
    if (!ov) {
        if (sub) set(o, OBJC_FLOOR_SUPPORTED, image, "inherited from floor %s by application class %s", owner, sub, NULL);
        else set(o, OBJC_FLOOR_SUPPORTED, image, "floor runtime: %s %s in %s", owner, sel, image);
        return;
    }
    snprintf(buf, sizeof buf, "overlay %s: %s %s in %s%s%s", ov, owner, sel, image, sub ? ", inherited by application class " : "", sub ? sub : "");
    set(o, OBJC_FLOOR_SUPPORTED, image, "%s", buf, NULL, NULL);
}

static int set_spi(Verdict *o, const char *overlay, const char *owner, const char *kind, const char *sel) {
    o->spi.overlay = overlay; o->spi.kind = kind; o->spi.selector = sel;
    snprintf(o->spi.owner, sizeof o->spi.owner, "%s", owner);
    return 1;
}

/* Whether a send of KIND SEL to floor class RECV, which floor_resolves answers with OWNER in IMAGE, is SPI: the method is
 * an overlay's and no header declares it for RECV, or RECV is an overlay's class none declares. 1 with *o set, or 0. */
static int spi_verdict(const ObjcAnalysis *a, const char *recv, const char *kind, const char *sel, const char *owner, const char *image, Verdict *o) {
    const char *ov = objc_overlay_of_image(a, image), *gone;
    char buf[2048];
    ObjcFloorClass q;
    if (ov && !objc_overlay_public(a, recv, kind, sel, &gone)) {
        snprintf(buf, sizeof buf, "overlay %s: %s%s %s resolves to %s in %s, which %s%s", ov, kind, recv, sel, owner, image,
                 gone ? gone : "neither its Headers, the 10.9 SDK nor a protocol they adopt declares", gone ? " declares unavailable" : "");
        set(o, OBJC_SPI, image, "%s", buf, NULL, NULL);
        return set_spi(o, ov, owner + 1, kind, sel);
    }
    if (objc_floor_class(a, recv, &q) != OBJC_FLOOR_ONE || !(ov = objc_overlay_of_image(a, q.one->image)) || objc_overlay_public_class(a, recv)) return 0;
    set(o, OBJC_SPI, image, "overlay %s: none of its Headers declares class %s available", ov, recv, NULL);
    return set_spi(o, ov, recv, kind, sel);
}

/* A class reference's floor definition objc_floor_class_bound set aside, appended to a proof. */
static void bound_note(Verdict *o, const char *cls, const ObjcFloorClass *q) {
    size_t at = strlen(o->proof);
    if (q->bound_flat)
        snprintf(o->proof + at, sizeof o->proof - at, "; the reference is a flat lookup, which finds only an exported symbol, and "
                 "whether the floor's %s (%s's) is exported is not measured", cls, q->bound_away);
    else snprintf(o->proof + at, sizeof o->proof - at, "; the floor's %s is %s's, which that reference does not reach", cls, q->bound_away);
}

/* Why a bound class reference's class is not known (objc_floor_class_bound's bound_maybe). */
static const char *bound_unknown(const ObjcFloorClass *q, const char *cls, const char *lib, char *buf, size_t bufsz) {
    snprintf(buf, bufsz, "the reference to %s binds %s, which loads %s, the floor's %s, but does not re-export it as a library: "
             "whether it re-exports the class alone is not measured", cls, lib, q->bound_away, cls);
    return buf;
}

/* Why floor_resolves gave R < 0, for a proof. */
static const char *unmeasured_why(const ObjcAnalysis *a, int r, const char *owner, const char *image, char *buf, size_t bufsz) {
    ObjcFloorClass q;
    ObjcFloorStatus st;
    if (r == -1) { snprintf(buf, bufsz, "the floor capture did not record the methods of %s (image %s)", owner, image ? image : "-"); return buf; }
    if (r == -4) { snprintf(buf, bufsz, "which definition of %s the runtime uses, between %s, is not measured", owner, image); return buf; }
    if ((st = objc_floor_class(a, owner, &q)) == OBJC_FLOOR_COLLIDES) objc_floor_collision(&q, owner, buf, bufsz);
    else if (st == OBJC_FLOOR_SEVERAL)
        snprintf(buf, bufsz, "superclass %s is defined by %s, both in the artifact's floor closure: which one the runtime uses is not measured", owner, q.images);
    else if (st == OBJC_FLOOR_OUTSIDE)
        snprintf(buf, bufsz, "superclass %s is in the floor capture (image %s), outside the artifact's floor closure", owner, q.first->image);
    else snprintf(buf, bufsz, "superclass %s has no definition in the artifact's floor closure", owner);
    return buf;
}

/* A floor class below cls (not cls itself) that implements kind/sel, or NULL. A collision, the class itself or one on
 * the way, may be one. */
static const char *floor_subclass_with(const ObjcAnalysis *a, const char *cls, const char *kind, const char *sel) {
    const ObjcRtClass *c, *p;
    size_t i;
    for (i = 0; (c = objc_floor_class_at(a, i)); i++) {
        ObjcFloorClass cq;
        int depth;
        if (!strcmp(c->name, cls) || !objc_in_floor_closure(a, c->image)) continue;
        if (objc_floor_class(a, c->name, &cq) != OBJC_FLOOR_COLLIDES && !objc_rt_method(a, c, kind, sel) && !objc_rt_collision(a, c, kind, sel)) continue;
        for (p = c, depth = 0; p && p->super && depth < OBJC_CHAIN_MAX; depth++) {
            ObjcFloorClass q;
            if (!strcmp(p->super, cls)) return c->name;
            if (objc_floor_class(a, p->super, &q) == OBJC_FLOOR_COLLIDES) return c->name;
            p = q.one;
        }
    }
    return NULL;
}

/* The newer SDK's declaration of kind/sel on cls's declared chain: "introduced\tframework..." */
static const char *later_declaration(const ObjcAnalysis *a, const char *cls, const char *kind, const char *sel, char *owner, size_t ownersz) {
    int depth;
    for (depth = 0; cls && depth < OBJC_CHAIN_MAX; depth++) {
        const char *d = rt_get3(a->nw_method, cls, kind, sel), *c;
        static char sup[256];
        if (d) { snprintf(owner, ownersz, "%s", cls); return d; }
        if (!(c = objc_map_get(a->nw_class, cls))) return NULL;
        snprintf(sup, sizeof sup, "%.*s", (int)strcspn(c, "\t"), c);
        cls = strcmp(sup, "-") ? sup : NULL;
    }
    return NULL;
}

static void field(const char *tsv, int n, char *out, size_t outsz) {
    while (n-- > 0 && tsv) { tsv = strchr(tsv, '\t'); if (tsv) tsv++; }
    if (!tsv) { snprintf(out, outsz, "-"); return; }
    snprintf(out, outsz, "%.*s", (int)strcspn(tsv, "\t"), tsv);
}

static int r1_exception(const ObjcAnalysis *a, const char *cls) {
    size_t i;
    for (i = 0; i < a->n_r1_exceptions; i++) if (!strcmp(a->r1_exceptions[i], cls)) return 1;
    return 0;
}

/* R1 (b): every captured class resolves kind/sel but the reviewed exceptions; 0 says why one does not. A class in the
 * artifact's floor closure resolves it only through an implementer in that closure (schema 2), as R1 (a) does. */
static int witness_universal(const ObjcAnalysis *a, const char *kind, const char *sel, char *why, size_t whysz) {
    const ObjcRtClass *c;
    size_t i;
    snprintf(why, whysz, "the witness says floor class -, not an accepted exception, does not resolve %s", sel);
    if (!a->n_r1_exceptions) return 0;   /* the witness was not held to a reviewed exception set */
    for (i = 0; (c = objc_floor_class_at(a, i)); i++) {
        const char *w = objc_rt_witness(a, c, kind, sel);
        char impl[256], image[256];
        if (r1_exception(a, c->name)) continue;
        if (!w || (w[0] == '-' && w[1] == '\t')) {
            snprintf(why, whysz, "the witness says floor class %s, not an accepted exception, does not resolve %s", c->name, sel);
            return 0;
        }
        field(w, 0, impl, sizeof impl); field(w, 1, image, sizeof image);
        if (a->rt_schema == 2 && objc_in_floor_closure(a, c->image) && !objc_in_floor_closure(a, image)) {
            snprintf(why, whysz, "the witness resolves %s%s %s through %s in %s, outside the artifact's floor closure", kind, c->name, sel, impl, image);
            return 0;
        }
    }
    return 1;
}

/* R1 (a): the floor ancestor's witness row resolves kind/sel -- existence, whatever its root. */
static int witness_holds(const ObjcAnalysis *a, const char *floor_cls, const char *kind, const char *sel, char *why, size_t whysz) {
    ObjcFloorClass q;
    ObjcFloorStatus st = objc_floor_class(a, floor_cls, &q);
    const ObjcRtClass *c = q.one;   /* its one definition in the closure, whose witness rows are its own */
    const char *w = c ? objc_rt_witness(a, c, kind, sel) : NULL;
    char impl[256], image[256], root[256];
    const char *ov;
    if (!a->n_witness) { snprintf(why, whysz, "the reference set has no R1 witness"); return 0; }
    if (st == OBJC_FLOOR_COLLIDES) { objc_floor_collision(&q, floor_cls, why, whysz); return 0; }
    if (!c) { snprintf(why, whysz, "%s has no single definition in the artifact's floor closure", floor_cls); return 0; }
    if (!w) { snprintf(why, whysz, "no witness row for %s%s %s", kind, floor_cls, sel); return 0; }
    field(w, 0, impl, sizeof impl); field(w, 1, image, sizeof image);
    if (a->rt_schema == 2) snprintf(root, sizeof root, "%s", c->root);   /* schema 2's column 7 is the definition's image */
    else field(w, 2, root, sizeof root);
    if (!strcmp(impl, "-")) {
        snprintf(why, whysz, "the witness says %s%s does not resolve %s (root %s, an accepted witness exception)", kind, floor_cls, sel, root);
        return 0;
    }
    if (a->rt_schema == 2 && !objc_in_floor_closure(a, image)) {   /* the closure is known: an implementer outside it does not answer */
        snprintf(why, whysz, "the witness resolves %s%s %s through %s in %s, outside the artifact's floor closure", kind, floor_cls, sel, impl, image);
        return 0;
    }
    if ((ov = objc_overlay_of_image(a, c->image)))
        snprintf(why, whysz, "witness %s%s %s -> %s in %s, root %s (method existence, derived from overlay %s's metadata, not measured)", kind, floor_cls,
                 sel, impl, image, root, ov);
    else snprintf(why, whysz, "witness %s%s %s -> %s in %s, root %s (method existence, measured on the floor)", kind, floor_cls, sel, impl, image, root);
    return 1;
}

/* ---- the analyzed closure's own classes (R1 b) -------------------------------------------- */

/* The floor role of a system dependency: its captured image row, or an override of its name. */
const char *objc_floor_role(const ObjcAnalysis *a, const char *path) {
    char key[4096 + 2];
    const char *r, *base = strrchr(path, '/');
    snprintf(key, sizeof key, "@%s", path);
    if ((r = objc_map_get(a->rt_image_role, key))) return r;
    if (!base || !objc_map_get(a->rt_override, base + 1) || strncmp(path, "/System/Library/", 16)) return NULL;   /* never an @rpath copy */
    snprintf(key, sizeof key, "/%s.framework/", base + 1);
    return strstr(path, key) ? "override" : NULL;
}

static int note(ObjcAnalysis *a, char ***v, size_t *n, const char *fmt, const char *x, const char *y, const char *z) {
    char buf[1024];
    snprintf(buf, sizeof buf, fmt, x ? x : "", y ? y : "", z ? z : "");
    return objc_strv_push(v, n, buf) ? objc_fail(a, "out-of-memory", NULL, 0, "class roots") : OBJC_OK;
}

/* For every class the artifact defines: follow its superclass through the artifact's own class
 * records, then through the floor capture's class rows, to a root. NSObject and NSProxy roots are
 * measured facts ("CLASS\tROOT"); any other root, an unreadable superclass, a superclass outside the
 * reference or a chain too long names the class in roots_blocking. Every dependency must be one
 * the floor capture loaded. R1 (b) applies only when nothing blocks and a witness is loaded. */
static int measure_class_roots(ObjcAnalysis *a) {
    size_t i, j;
    for (i = 0; i < a->n_evidence; i++) {
        const ObjcEvidence *e = &a->evidence[i], *c = e;
        const char *root = NULL;
        int depth;
        char row[1024];
        if (e->kind != OBJC_EV_CLASS_DEF || !e->name) continue;
        for (depth = 0; depth < OBJC_CHAIN_MAX; depth++) {
            const ObjcRtClass *f;
            const ObjcEvidence *next;
            ObjcFloorClass q;
            ObjcFloorStatus st;
            if (c->symbol && !strcmp(c->symbol, "root")) {
                if (note(a, &a->roots_blocking, &a->n_roots_blocking, "%s: %s is a root class of the artifact's own", e->name, c->name, NULL)) return OBJC_CANNOT_MEASURE;
                break;
            }
            if (!c->owner) {
                if (note(a, &a->roots_blocking, &a->n_roots_blocking, "%s: the superclass of %s cannot be read", e->name, c->name, NULL)) return OBJC_CANNOT_MEASURE;
                break;
            }
            if ((next = objc_app_class(a, c->owner)) && next != c) { c = next; continue; }
            if ((st = objc_floor_class_bound(a, c->owner, c->bound, &q)) == OBJC_FLOOR_COLLIDES) {
                char why[1024];
                if (note(a, &a->roots_blocking, &a->n_roots_blocking, "%s: %s", e->name, objc_floor_collision(&q, c->owner, why, sizeof why), NULL)) return OBJC_CANNOT_MEASURE;
                break;
            }
            if (!(f = q.one) && q.bound_away) {
                char why[1024];
                if (q.bound_maybe) bound_unknown(&q, c->owner, c->bound, why, sizeof why);
                else snprintf(why, sizeof why, "the reference to superclass %s binds %s, which does not reach the floor's (%s's)", c->owner, c->bound, q.bound_away);
                if (note(a, &a->roots_blocking, &a->n_roots_blocking, "%s: %s", e->name, why, NULL)) return OBJC_CANNOT_MEASURE;
                break;
            }
            if (!f) {
                if (note(a, &a->roots_blocking, &a->n_roots_blocking, "%s: superclass %s is outside the reference (no floor runtime class)", e->name, c->owner, NULL)) return OBJC_CANNOT_MEASURE;
                break;
            }
            if (strcmp(f->root, "NSObject") && strcmp(f->root, "NSProxy")) {
                if (note(a, &a->roots_blocking, &a->n_roots_blocking, "%s: floor superclass %s has root %s, not NSObject or NSProxy", e->name, c->owner, f->root)) return OBJC_CANNOT_MEASURE;
                break;
            }
            root = f->root;
            break;
        }
        if (depth == OBJC_CHAIN_MAX && note(a, &a->roots_blocking, &a->n_roots_blocking, "%s: the superclass chain does not end", e->name, NULL, NULL))
            return OBJC_CANNOT_MEASURE;
        if (root) {
            snprintf(row, sizeof row, "%s\t%s", e->name, root);
            if (objc_strv_push(&a->class_roots, &a->n_class_roots, row)) return objc_fail(a, "out-of-memory", NULL, 0, "class roots");
        }
    }
    for (i = 0; i < a->n_dylibs + a->n_shipped; i++) {
        size_t d;
        /* Every image's system loads; a non-system one is shipped, read above (main.m). */
        for (d = 0; d < (i < a->n_dylibs ? 1 : a->shipped[i - a->n_dylibs].n_dylibs); d++) {
        const char *p = i < a->n_dylibs ? a->dylibs[i].path : a->shipped[i - a->n_dylibs].dylibs[d].path;
        if (a->n_shipped && strncmp(p, "/usr/lib/", 9) && strncmp(p, "/System/Library/", 16)) continue;
        if (objc_floor_role(a, p)) continue;
        for (j = 0; j < a->n_uncaptured_deps && strcmp(a->uncaptured_deps[j], p); j++) ;
        if (j < a->n_uncaptured_deps) continue;
        if (objc_strv_push(&a->uncaptured_deps, &a->n_uncaptured_deps, p) ||
            note(a, &a->roots_blocking, &a->n_roots_blocking, "dependency %s is not in the floor capture", p, NULL, NULL))
            return objc_fail(a, "out-of-memory", NULL, 0, "class roots");
        }
    }
    a->r1_unknown = a->n_witness && !a->n_roots_blocking;
    return OBJC_OK;
}

static int by_bytes(const void *x, const void *y) { return strcmp(*(char *const *)x, *(char *const *)y); }

/* The coverage gate's images: every system image the analyzed closure links that is neither a covered unit's nor
 * one the floor capture recorded (objc_image_covered), the shipped images aside, as measure_class_roots walks them. */
static int measure_uncovered(ObjcAnalysis *a) {
    size_t i, d, j;
    for (i = 0; i < a->n_dylibs + a->n_shipped; i++)
        for (d = 0; d < (i < a->n_dylibs ? 1 : a->shipped[i - a->n_dylibs].n_dylibs); d++) {
            const char *p = i < a->n_dylibs ? a->dylibs[i].path : a->shipped[i - a->n_dylibs].dylibs[d].path;
            if (a->n_shipped && strncmp(p, "/usr/lib/", 9) && strncmp(p, "/System/Library/", 16)) continue;
            if (objc_image_covered(a, p)) continue;
            for (j = 0; j < a->n_uncovered_units && strcmp(a->uncovered_units[j], p); j++) ;
            if (j == a->n_uncovered_units && objc_strv_push(&a->uncovered_units, &a->n_uncovered_units, p))
                return objc_fail(a, "out-of-memory", NULL, 0, "uncovered units");
        }
    if (a->n_uncovered_units) qsort(a->uncovered_units, a->n_uncovered_units, sizeof *a->uncovered_units, by_bytes);
    a->uncovered_measured = 1;
    return OBJC_OK;
}

/* The measured respondsToSelector: guard of send `ev`, or NULL. */
static const ObjcEvidence *measured_guard(ObjcAnalysis *a, size_t ev, const char *sel) {
    const ObjcEvidence *e = &a->evidence[ev];
    size_t c;
    for (c = 0; c < e->nconds; c++) {
        size_t gidx;
        const ObjcEvidence *g;
        const ObjcSend *gs;
        if (!e->conds[c].value || !(g = dispatch_at(a, e->slice, e->conds[c].site, &gidx))) continue;
        if (!(gs = send_of(a, gidx)) || !gs->selector || strcmp(gs->selector, "respondsToSelector:")) continue;
        if (same_value(&g->receiver, &e->receiver) && sel_operand_is(&g->arg, sel)) return g;
    }
    return NULL;
}

int objc_send_guarded(ObjcAnalysis *a, size_t si) {
    const ObjcSend *s = &a->sends[si];
    return s->selector && measured_guard(a, s->evidence, s->selector) != NULL;
}

static void absent_verdict(ObjcAnalysis *a, size_t ev, const ObjcSend *s, const char *chain, Verdict *o) {
    const ObjcEvidence *g = measured_guard(a, ev, s->selector);
    const char *sub = s->exact ? NULL : floor_subclass_with(a, s->receiver, s->method_kind, s->selector);
    char owner[256], intro[64], fw[256], buf[512];
    const char *later = later_declaration(a, s->receiver, s->method_kind, s->selector, owner, sizeof owner);
    if (later) { field(later, 0, intro, sizeof intro); field(later, 1, fw, sizeof fw); }
    if (g) {
        uint64_t copy;
        const ObjcGuardRecord *r = objc_guard_record(a, ev, &copy);
        snprintf(buf, sizeof buf, "0x%llx", (unsigned long long)g->address);
        if (r && !strcmp(r->review_status, "reviewed") && r->reviewer && *r->reviewer && r->review_reason && *r->review_reason) {
            char cite2[2048], cite1[1024], *cite = a->be_schema == 2 ? cite2 : cite1;
            if (a->be_schema == 2) {
                char srcs[1024], cov[256];
                size_t k, at = 0;
                objc_cites_text(r->sources, r->nsources, srcs, sizeof srcs);
                cov[0] = 0;
                for (k = 0; k < r->ncovers && at < sizeof cov; k++)
                    at += (size_t)snprintf(cov + at, sizeof cov - at, "%s%s x%llu", k ? ", " : "", r->covers[k].selector,
                                           (unsigned long long)r->covers[k].count);
                snprintf(cite2, sizeof cite2, "%s; covers %s; fallback: %s; reviewed by %s: %s; reviewed at revision %s, patches %s, "
                         "features %s (provenance, not compared)", srcs, cov, r->fallback, r->reviewer, r->review_reason,
                         r->source_revision, r->patches_sha256, r->features);
            } else
                snprintf(cite1, sizeof cite1, "%s:%llu sha256:%s; fallback: %s; reviewed by %s: %s", r->source_file,
                         (unsigned long long)r->source_line, r->source_sha256, r->fallback, r->reviewer, r->review_reason);
            if (copy) {
                size_t at = strlen(cite);
                char proof[1024];
                objc_inline_proof(&a->evidence[ev], copy, proof, sizeof proof);
                snprintf(cite + at, (a->be_schema == 2 ? sizeof cite2 : sizeof cite1) - at, "; %s", proof);
            }
            set(o, OBJC_GUARDED, later ? fw : NULL, "absent from the floor; respondsToSelector: at %s answers YES on every path here, for this receiver and selector; guard record %s: %s",
                buf, r->id, cite);
            return;
        }
        set(o, OBJC_UNRESOLVED, later ? fw : NULL,
            "absent from the floor; a respondsToSelector: guard is measured at %s but %s", buf,
            r ? "its guard record is not reviewed" : "no build evidence holds a reviewed guard record for it", NULL);
        return;
    }
    if (sub) {
        set(o, OBJC_UNRESOLVED, NULL, "absent from %s on the floor, but its floor subclass %s implements it: a class cluster or private subclass may answer", chain, sub, NULL);
        return;
    }
    if (later) {
        snprintf(buf, sizeof buf, "%s%s %s introduced %s", s->method_kind, owner, s->selector, intro);
        set(o, OBJC_UNSUPPORTED, fw, "unguarded; absent from the floor runtime for %s; the newer SDK declares %s", chain, buf, NULL);
    } else {
        set(o, OBJC_UNSUPPORTED, NULL, "unguarded; absent from the floor runtime for %s and declared by neither SDK", chain, NULL, NULL);
    }
}

/* Adds ONE, spi_verdict's for one bridged class, to *ALL, theirs together: with two owners, it has none, and says so. */
static void add_spi(Verdict *all, const Verdict *one) {
    if (!all->proof[0]) *all = *one;
    else if (all->spi.overlay && (strcmp(all->spi.owner, one->spi.owner) || strcmp(all->spi.overlay, one->spi.overlay))) {
        size_t at = strlen(all->proof);
        snprintf(all->proof + at, sizeof all->proof - at, "; several undeclared methods or classes answer, so no spi-method record can name this send");
        memset(&all->spi, 0, sizeof all->spi);
    }
}

/* A send inside a member IMP of an own-absent group (provider.c header, own-absent (5)): in a dormant group's, any send;
 * in an active group's, one to argument 0 not through super, which is an instance of a bridged class or a subclass. 1
 * with *o set, or 0 when neither. */
static int bridge_verdict(ObjcAnalysis *a, const ObjcSend *s, Verdict *o) {
    const ObjcEvidence *e = &a->evidence[s->evidence];
    size_t k, i, at, lat = 0;
    const ObjcProvider *p = objc_bridge_imp_at(a, e->address, &k);
    const ObjcEvidence *g;
    char buf[2048], lacks[1024], owner[256], where[512];
    Verdict spi, t;
    if (!p) return 0;
    memset(&spi, 0, sizeof spi);
    snprintf(where, sizeof where, "%s bridge IMP %s of %s", p->dormant ? "dormant" : "verified", p->methods[k].impl_symbol, p->provider_id);
    if (p->dormant) { set(o, OBJC_FLOOR_SUPPORTED, NULL, "inside %s: nothing reaches it", where, NULL, NULL); return 1; }
    if (!s->selector || e->receiver.form != OBJC_VAL_ARGUMENT || e->receiver.ref || (e->name && strstr(e->name, "Super"))) return 0;
    at = (size_t)snprintf(buf, sizeof buf, "inside %s: every bridged class answers -%s (", where, s->selector);
    lacks[0] = 0;
    for (i = 0; i < p->n_bridged; i++) {
        const char *x = p->bridged[i], *f = p->bridged_floor[i], *image = NULL;
        const ObjcEvidence *c;
        int depth, r = 0, artifact;
        for (depth = 0; x && strcmp(x, f) && depth < OBJC_CHAIN_MAX && !objc_app_method(a, x, "-", s->selector); depth++)
            x = (c = objc_app_class(a, x)) ? c->owner : NULL;
        if (x && strcmp(x, f) && depth < OBJC_CHAIN_MAX)
            snprintf(owner, sizeof owner, "the artifact's own -%s", x);
        else if ((r = floor_resolves(a, f, "-", s->selector, owner + 6, sizeof owner - 6, &image, &artifact)) > 0) {
            memset(&t, 0, sizeof t);
            if (!artifact && spi_verdict(a, f, "-", s->selector, owner + 6, image, &t)) add_spi(&spi, &t);
            memcpy(owner, "floor ", 6);
        } else if (r < 0) {
            char why[1024];
            set(o, OBJC_UNRESOLVED, NULL, "inside %s: %s", where, unmeasured_why(a, r, owner + 6, image, why, sizeof why), NULL);
            return 1;
        } else {
            lat += (size_t)snprintf(lacks + lat, lat < sizeof lacks ? sizeof lacks - lat : 0, "%s%s", lat ? ", " : "", p->bridged[i]);
            if (lat >= sizeof lacks) lat = sizeof lacks - 1;
            continue;
        }
        if (at < sizeof buf) at += (size_t)snprintf(buf + at, sizeof buf - at, "%s%s: %s", i ? ", " : "", p->bridged[i], owner);
    }
    g = lacks[0] ? measured_guard(a, s->evidence, s->selector) : NULL;
    if (spi.proof[0] && (!lacks[0] || g)) {
        set(o, OBJC_SPI, spi.framework, "inside %s: %s", where, spi.proof, NULL);
        o->spi = spi.spi;
    } else if (!lacks[0]) {
        if (at < sizeof buf) snprintf(buf + at, sizeof buf - at, ")");
        set(o, OBJC_FLOOR_SUPPORTED, NULL, "%s", buf, NULL, NULL);
    } else if (g) {
        snprintf(owner, sizeof owner, "0x%llx", (unsigned long long)g->address);
        set(o, OBJC_GUARDED, NULL, "inside %s: respondsToSelector: at %s guards it; %s lacks it", where, owner, lacks);
    } else {
        snprintf(buf, sizeof buf, "inside %s: bridged class %s lacks -%s and nothing guards it", where, lacks, s->selector);
        set(o, OBJC_UNSUPPORTED, NULL, "%s", buf, NULL, NULL);
    }
    return 1;
}

/* A super send of member k's own selector, as a literal or as its implementation's incoming _cmd, inside k's
 * implementation in an active own-absent group, excused by the group's super_fallbacks record for that
 * implementation (provider.c header, own-absent (6)). 1 with *o set and the record used, or 0. */
static int super_fallback(ObjcAnalysis *a, const ObjcSend *s, Verdict *o) {
    const ObjcEvidence *e = &a->evidence[s->evidence];
    size_t k, i, at;
    const ObjcProvider *p = objc_bridge_imp_at(a, e->address, &k);
    ObjcSuperFallback *f = NULL;
    const char *sel, *imp, *image;
    char buf[2048], owner[256];
    Verdict spi, t;
    int artifact;
    if (!p || p->dormant || !p->active || !e->name || !strstr(e->name, "Super")) return 0;
    sel = p->methods[k].selector; imp = p->methods[k].impl_symbol;
    if (!(s->selector ? !strcmp(s->selector, sel) :
          e->sel.form == OBJC_VAL_ARGUMENT && e->sel.ref == 1 && !strstr(e->name, "stret")))
        return 0;
    for (i = 0; i < p->n_fallbacks; i++) if (!strcmp(p->fallbacks[i].impl_symbol, imp)) f = &a->providers[p - a->providers].fallbacks[i];
    if (!f) return 0;
    f->used = 1;
    at = (size_t)snprintf(buf, sizeof buf, "super fallback record %s/%s: -%s is on every bridged class's floor ancestor's 10.9 chain (",
                          p->provider_id, imp, sel);
    for (i = 0; i < p->n_bridged; i++) {
        size_t j;
        for (j = 0; j < i && strcmp(p->bridged_floor[j], p->bridged_floor[i]); j++) {}
        if (j == i && at < sizeof buf) at += (size_t)snprintf(buf + at, sizeof buf - at, "%s%s", i ? ", " : "", p->bridged_floor[i]);
    }
    if (at < sizeof buf) snprintf(buf + at, sizeof buf - at, ")");
    memset(&spi, 0, sizeof spi);
    for (i = 0; i < p->n_bridged; i++) {
        memset(&t, 0, sizeof t);
        if (floor_resolves(a, p->bridged_floor[i], "-", sel, owner, sizeof owner, &image, &artifact) > 0 && !artifact &&
            spi_verdict(a, p->bridged_floor[i], "-", sel, owner, image, &t))
            add_spi(&spi, &t);
    }
    if (spi.proof[0]) {
        set(o, OBJC_SPI, spi.framework, "super fallback record %s/%s: %s", p->provider_id, imp, spi.proof);
        o->spi = spi.spi;
        return 1;
    }
    set(o, OBJC_FLOOR_SUPPORTED, NULL, "%s", buf, NULL, NULL);
    return 1;
}

/* A "+alloc" cluster probe of the receiver's class whose concrete class implements the selector, as the artifact sees
 * the floor: the concrete class one definition in its closure, the implementing class (the probe's owner) too, and that
 * definition's method in a closure image. The probe ran with every captured image loaded, so its owner alone is no
 * proof. 1 with *o set, or 0. */
static int cluster_witness(const ObjcAnalysis *a, const ObjcSend *s, Verdict *o) {
    size_t p, b;
    for (p = 0; p < a->n_probes; p++) {
        const ObjcClusterProbe *q = &a->probes[p];
        ObjcFloorClass cq, oq;
        if (strcmp(q->cls, s->receiver) || strcmp(q->construction, "+alloc")) continue;
        if (objc_floor_class(a, q->concrete, &cq) != OBJC_FLOOR_ONE) continue;
        for (b = 0; b < q->nbelow; b++) {
            char owner[256];
            if (strcmp(q->below[b], s->selector) || objc_floor_class(a, q->below_owner[b], &oq) != OBJC_FLOOR_ONE ||
                !objc_rt_method(a, oq.one, "-", s->selector))
                continue;
            snprintf(owner, sizeof owner, "-%s", q->below_owner[b]);
            if (spi_verdict(a, s->receiver, "-", s->selector, owner, objc_rt_method(a, oq.one, "-", s->selector), o)) return 1;
            set(o, OBJC_FLOOR_SUPPORTED, NULL, "cluster witness \"%s\": +alloc returns %s, which implements %s", q->id, q->concrete, s->selector);
            return 1;
        }
    }
    return 0;
}

/* Whether some class of the artifact's floor closure, then named in CLS, adopts PROTOCOL by the newer SDK alone and doesn't
 * implement KIND SEL on the floor: a program compiled with that SDK can pass one as an id<PROTOCOL>. */
static int adopts_only_later(const ObjcAnalysis *a, const char *protocol, const char *kind, const char *sel, char *cls, size_t clssz) {
    size_t i;
    for (i = 0; i < a->n_nw_conforms; i++) {
        const char *row = a->nw_conforms[i], *image;
        char owner[256];
        ObjcFloorClass q;
        ObjcFloorStatus st;
        int artifact;
        if (snprintf(cls, clssz, "%.*s", (int)strcspn(row, "\t"), row) >= (int)clssz) continue;
        if ((st = objc_floor_class(a, cls, &q)) == OBJC_FLOOR_NONE || st == OBJC_FLOOR_OUTSIDE) continue;
        if (floor_resolves(a, cls, kind, sel, owner, sizeof owner, &image, &artifact) <= 0 &&
            objc_newer_protocol_inherits(a, strchr(row, '\t') + 1, protocol) && !objc_floor_sdk_conforms(a, cls, protocol)) return 1;
    }
    return 0;
}

/* adopts_only_later's class for S, or "": asked once for each method, as it reads every adoption in the newer SDK. */
static void later_adopter(ObjcAnalysis *a, const ObjcSend *s, char *cls, size_t clssz) {
    char key[1024];
    const char *known;
    int whole = snprintf(key, sizeof key, "%s\t%s\t%s", s->protocol, s->method_kind, s->selector) < (int)sizeof key;
    if (!a->later_adopters) a->later_adopters = objc_map_create();
    whole = whole && a->later_adopters;
    if (whole && (known = objc_map_get(a->later_adopters, key))) { snprintf(cls, clssz, "%s", known); return; }
    if (!adopts_only_later(a, s->protocol, s->method_kind, s->selector, cls, clssz)) *cls = 0;
    if (whole) objc_map_put(a->later_adopters, key, cls);   /* out of memory, it's only asked again */
}
/* A send to an id<P> of a method that P's own 10.9 declaration requires. */
static void protocol_verdict(ObjcAnalysis *a, const ObjcSend *s, Verdict *o) {
    char cls[256], buf[1024];
    later_adopter(a, s, cls, sizeof cls);
    if (*cls) {
        snprintf(buf, sizeof buf, "%s, which the newer SDK says adopts protocol %s, doesn't on the floor, and lacks %s%s", cls, s->protocol, s->method_kind, s->selector);
        set(o, OBJC_UNRESOLVED, NULL, "%s: one may be what this %s is", buf, s->receiver, NULL);
        return;
    }
    snprintf(buf, sizeof buf, "%s%s", s->method_kind, s->selector);
    set(o, OBJC_FLOOR_SUPPORTED, NULL, "required by protocol %s in the 10.9 SDK: %s, sent to an %s", s->protocol, buf, s->receiver);
}

/* No floor class answers the receiver's name (NONE or OUTSIDE): unresolved or unsupported, by why. */
static void missing_class(const ObjcAnalysis *a, const ObjcSend *s, const ObjcFloorClass *rq, Verdict *o) {
    const char *nw = objc_map_get(a->nw_class, s->receiver);
    const ObjcRtClass *elsewhere = rq->first;
    char intro[64], fw[256];
    if (elsewhere && !rt_measured(a, elsewhere)) {
        set(o, OBJC_UNRESOLVED, NULL, "the floor capture did not record the methods of %s (image %s)", s->receiver, elsewhere->image, NULL);
        return;
    }
    if (elsewhere) {
        set(o, OBJC_UNRESOLVED, NULL, "class %s is in the floor capture (image %s), outside the artifact's floor closure", s->receiver, elsewhere->image, NULL);
        return;
    }
    if (nw) { field(nw, 1, intro, sizeof intro); field(nw, 2, fw, sizeof fw); }
    if (nw && strcmp(intro, "-") && !objc_map_get(a->fl_class, s->receiver)) {
        set(o, OBJC_UNSUPPORTED, fw, "class %s is not on the floor: the newer SDK declares it introduced %s", s->receiver, intro, NULL);
        return;
    }
    if (objc_map_get(a->fl_class, s->receiver)) {
        set(o, OBJC_UNRESOLVED, NULL, "class %s is declared by the floor SDK but its image is outside the captured floor runtime", s->receiver, NULL, NULL);
        return;
    }
    set(o, OBJC_UNRESOLVED, NULL, "class %s is outside the reference closure (no floor runtime or SDK declaration)", s->receiver, NULL, NULL);
}

static void measured_verdict(ObjcAnalysis *a, size_t si, Verdict *o);

/* A send to argument 0 of a method the artifact compiles (method-self.c), judged as a send to that class, not
 * exactly; kept only when that closes it or finds it SPI, so the type otherwise never makes a send worse than it was
 * untyped. 1 with *o set. */
static int self_verdict(ObjcAnalysis *a, size_t si, Verdict *o) {
    ObjcSend *s = &a->sends[si];
    const ObjcEvidence *e = &a->evidence[s->evidence];
    const ObjcSelfImp *m;
    char basis[768];
    Verdict t;
    const ObjcProvider *g;
    const char *owner, *kind;
    size_t k;
    if (s->receiver || !s->selector || e->receiver.form != OBJC_VAL_ARGUMENT || e->receiver.ref || !e->name || strstr(e->name, "Super"))
        return 0;
    if ((m = objc_self_imp_at(a, e->slice, e->address)) && m->helper) {
        owner = m->owner; kind = m->kind;
        snprintf(basis, sizeof basis, "self of %s[%s ...], which every call to the function at 0x%llx passes", kind, owner,
                 (unsigned long long)m->lo);
    } else if (m) {
        owner = m->owner; kind = m->kind;
        snprintf(basis, sizeof basis, "self of %s[%s ...] (0x%llx), the artifact's method", kind, owner, (unsigned long long)m->lo);
    } else if ((g = objc_group_imp_at(a, e->address, &k))) {
        owner = g->cls; kind = g->methods[k].kind;
        snprintf(basis, sizeof basis, "self of verified %s[%s %s] of %s", kind, owner, g->methods[k].selector, g->provider_id);
    } else return 0;
    if (objc_set_string(&s->receiver, owner) || objc_set_string(&s->method_kind, kind)) return 0;
    s->exact = 0;
    measured_verdict(a, si, &t);
    if (t.v == OBJC_FLOOR_SUPPORTED || t.v == OBJC_GUARDED || t.v == OBJC_PROVIDED || t.v == OBJC_SPI) {
        char *old = s->basis;
        s->basis = NULL;
        if (objc_set_string(&s->basis, basis)) { s->basis = old; }
        else free(old);
        *o = t;
        return 1;
    }
    free(s->receiver); s->receiver = NULL;
    free(s->method_kind); s->method_kind = NULL;
    return 0;
}

static void measured_verdict(ObjcAnalysis *a, size_t si, Verdict *o) {
    ObjcSend *s = &a->sends[si];
    const ObjcEvidence *e = &a->evidence[s->evidence];
    char owner[256], why[1024], chain[512];
    const char *image = NULL;
    int r, r1, artifact;
    ObjcFloorClass rq;
    ObjcFloorStatus rst;
    memset(o, 0, sizeof *o);
    if (bridge_verdict(a, s, o)) return;
    if (super_fallback(a, s, o)) return;
    if (self_verdict(a, si, o)) return;
    if (!s->selector) { set(o, OBJC_UNRESOLVED, NULL, "selector not recovered: %s", s->reason, NULL, NULL); o->open = 1; return; }
    if (!s->receiver) {
        /* R1 (b): a receiver of unknown class, not a super send. */
        if (is_root_selector(a, s->selector) && e->name && !strstr(e->name, "Super")) {
            size_t pidx;
            const ObjcEvidence *pe = e->receiver.form == OBJC_VAL_RESULT ? dispatch_at(a, e->slice, e->receiver.ref, &pidx) : NULL;
            const ObjcSend *ps = pe ? send_of(a, pidx) : NULL;
            char risk[1024], who[512], buf[2048], blocking[1024], odd[1024];
            size_t i, at = 0;
            if (ps && ps->receiver)
                snprintf(who, sizeof who, "receiver vended by %s[%s %s]", ps->method_kind ? ps->method_kind : "?", ps->receiver,
                         ps->selector ? ps->selector : "?");
            else snprintf(who, sizeof who, "receiver of unknown class (%s)", s->reason ? s->reason : "-");
            if (!a->n_witness) {
                set(o, OBJC_UNRESOLVED, NULL, "%s; R1 cannot apply: the reference set has no root-method witness", s->reason, NULL, NULL);
            } else if (!a->r1_unknown) {
                blocking[0] = 0;
                for (i = 0; i < a->n_roots_blocking && at + 4 < sizeof blocking; i++)
                    at += (size_t)snprintf(blocking + at, sizeof blocking - at, "%s%s", i ? "; " : "", a->roots_blocking[i]);
                set(o, OBJC_UNRESOLVED, NULL, "%s; R1 does not apply to receivers of unknown class in this artifact: %s", s->reason, blocking, NULL);
            } else if (witness_universal(a, "-", s->selector, odd, sizeof odd) && witness_universal(a, "+", s->selector, odd, sizeof odd)) {
                /* either kind could be sent: both kinds' measured sets are the risk */
                objc_r1_selector_exceptions(a, NULL, s->selector, risk, sizeof risk);
                snprintf(buf, sizeof buf, "R1: %s; every class the artifact defines has a measured NSObject or NSProxy root (%zu), and every "
                         "dependency is in the floor capture; the witness resolves -%s and +%s on every captured floor class, NSProxy-rooted "
                         "ones included (it measures existence), but the accepted residual risk: %s",
                         who, a->n_class_roots, s->selector, s->selector, risk);
                for (i = 0, at = strlen(buf); i < a->n_overlays && at + 1 < sizeof buf; i++)
                    at += (size_t)snprintf(buf + at, sizeof buf - at, "%s%s", i ? ", " : "; derived from metadata, not measured: the classes of overlay ",
                                           a->overlays[i].name);
                set(o, OBJC_FLOOR_SUPPORTED, NULL, "%s", buf, NULL, NULL);
                o->r1 = 1;
            } else {
                set(o, OBJC_UNRESOLVED, NULL, "%s; R1 does not close it: %s", s->reason, odd, NULL);
            }
            return;
        }
        set(o, OBJC_UNRESOLVED, NULL, "receiver not closed: %s", s->reason, NULL, NULL);
        o->open = 1;
        return;
    }
    if (s->protocol) { protocol_verdict(a, s, o); return; }
    /* The receiver's floor class: two definitions in the closure, or the artifact's and a floor one: which one
     * answers is not measured. */
    if ((rst = objc_floor_class_bound(a, s->receiver, s->bound, &rq)) == OBJC_FLOOR_COLLIDES) {
        set(o, OBJC_UNRESOLVED, NULL, "%s", objc_floor_collision(&rq, s->receiver, why, sizeof why), NULL, NULL);
        return;
    }
    if (rst == OBJC_FLOOR_SEVERAL) {
        set(o, OBJC_UNRESOLVED, NULL, "class %s is defined by %s, both in the artifact's floor closure: which one the runtime uses is not measured",
            s->receiver, rq.images, NULL);
        return;
    }
    if (rq.bound_maybe) {
        set(o, OBJC_UNRESOLVED, NULL, "%s", bound_unknown(&rq, s->receiver, s->bound, why, sizeof why), NULL, NULL);
        return;
    }
    /* An application-defined class: its own methods, then its chain into the floor (R1 a). */
    if (rst != OBJC_FLOOR_ONE && objc_app_class(a, s->receiver)) {
        const char *cls = s->receiver, *lib = s->bound;
        const ObjcEvidence *m;
        int depth;
        for (depth = 0; cls && depth < OBJC_CHAIN_MAX; depth++) {
            const ObjcEvidence *c = objc_app_class(a, cls);
            ObjcFloorClass q;
            ObjcFloorStatus st = objc_floor_class_bound(a, cls, lib, &q);
            if (st == OBJC_FLOOR_COLLIDES) { set(o, OBJC_UNRESOLVED, NULL, "%s", objc_floor_collision(&q, cls, why, sizeof why), NULL, NULL); return; }
            if (st == OBJC_FLOOR_ONE) break;
            if (q.bound_maybe) {
                set(o, OBJC_UNRESOLVED, NULL, "%s's superclass chain: %s", s->receiver, bound_unknown(&q, cls, lib, why, sizeof why), NULL);
                return;
            }
            if (!c && q.bound_away) {
                set(o, OBJC_UNRESOLVED, NULL, "%s's superclass chain leaves the artifact at %s, whose reference binds %s", s->receiver, cls, lib);
                bound_note(o, cls, &q);
                return;
            }
            if (!c) { set(o, OBJC_UNRESOLVED, NULL, "%s's superclass chain leaves the artifact at %s, which the floor reference does not know", s->receiver, cls, NULL); return; }
            if ((m = objc_app_method(a, cls, s->method_kind, s->selector))) {
                if (m->image) set(o, OBJC_FLOOR_SUPPORTED, a->image_paths[m->image], "implemented by shipped image %s's own %s%s",
                                  a->image_paths[m->image], s->method_kind, cls);
                else set(o, OBJC_FLOOR_SUPPORTED, NULL, "implemented by the artifact's own %s%s", s->method_kind, cls, NULL);
                o->image = 1 + m->image;
                return;
            }
            if (!c->owner) {
                set(o, is_root_selector(a, s->selector) ? OBJC_UNRESOLVED : OBJC_UNSUPPORTED, NULL,
                    "%s is an application root class without %s and without an NSObject root proof", cls, s->selector, NULL);
                return;
            }
            cls = c->owner; lib = c->bound;
        }
        r = cls ? floor_resolves(a, cls, s->method_kind, s->selector, owner, sizeof owner, &image, &artifact) : 0;
        r1 = r > 0 && objc_r1_reviewed(a, s->method_kind, s->selector);
        if (r1 && !witness_holds(a, cls, s->method_kind, s->selector, why, sizeof why)) {
            set(o, OBJC_UNRESOLVED, NULL, "application class %s reaches floor class %s, but R1 does not hold: %s", s->receiver, cls, why);
            return;
        }
        if (r > 0 && !artifact && spi_verdict(a, cls, s->method_kind, s->selector, owner, image, o)) return;
        if (r1) {
            set(o, OBJC_FLOOR_SUPPORTED, image, "R1: application class %s has floor ancestor %s; %s", s->receiver, cls, why);
            o->r1 = 1;
            return;
        }
        if (r > 0) { floor_proof(a, o, owner, s->selector, image, s->receiver); o->image = (size_t)artifact; return; }
        if (r == -1) { set(o, OBJC_UNRESOLVED, NULL, "the floor capture did not record %s's methods (image %s)", owner, image, NULL); return; }
        if (r < 0) { set(o, OBJC_UNRESOLVED, NULL, "%s", unmeasured_why(a, r, owner, image, why, sizeof why), NULL, NULL); return; }
        snprintf(chain, sizeof chain, "%s%s (application) via %s", s->method_kind, s->receiver, cls ? cls : "-");
        absent_verdict(a, s->evidence, s, chain, o);
        return;
    }
    if (rst != OBJC_FLOOR_ONE) {
        missing_class(a, s, &rq, o);
        if (rq.bound_away) bound_note(o, s->receiver, &rq);
        return;
    }
    r = floor_resolves(a, s->receiver, s->method_kind, s->selector, owner, sizeof owner, &image, &artifact);
    if (r > 0) {
        if (artifact > 1)
            set(o, OBJC_FLOOR_SUPPORTED, a->image_paths[artifact - 1], "implemented by shipped image %s on floor class %s (a category)",
                a->image_paths[artifact - 1], owner, NULL);
        else if (artifact) set(o, OBJC_FLOOR_SUPPORTED, NULL, "implemented by the artifact on floor class %s (a category)", owner, NULL, NULL);
        else if (!spi_verdict(a, s->receiver, s->method_kind, s->selector, owner, image, o)) floor_proof(a, o, owner, s->selector, image, NULL);
        o->image = (size_t)artifact;
        return;
    }
    if (r < 0) {
        set(o, OBJC_UNRESOLVED, NULL, "%s", unmeasured_why(a, r, owner, image, why, sizeof why), NULL, NULL);
        return;
    }
    if (s->allocated && cluster_witness(a, s, o)) return;
    snprintf(chain, sizeof chain, "%s%s", s->method_kind, s->receiver);
    absent_verdict(a, s->evidence, s, chain, o);
}

/* The coverage gate: an image the map does not cover could define or extend any class, so with one linked, a verdict
 * that rests on the map -- every one but a selector or receiver the reader left open -- is unresolved, naming them,
 * or counting them when the names do not fit a proof.
 * It replaces the measured verdict, so the evidence that verdict matched (a guard or fallback record) stays matched. */
static void verdict_of(ObjcAnalysis *a, size_t si, Verdict *o) {
    char imgs[1536];
    size_t i, at = 0;
    measured_verdict(a, si, o);
    if (!a->n_uncovered_units || o->open) return;
    for (i = 0; i < a->n_uncovered_units && at < sizeof imgs; i++)
        at += (size_t)snprintf(imgs + at, sizeof imgs - at, "%s%s", i ? " and " : "", a->uncovered_units[i]);
    memset(o, 0, sizeof *o);
    if (at < sizeof imgs) { set(o, OBJC_UNRESOLVED, NULL, "reaches %s, which the API map does not cover", imgs, NULL, NULL); return; }
    snprintf(imgs, sizeof imgs, "%zu", a->n_uncovered_units);
    set(o, OBJC_UNRESOLVED, NULL, "reaches %s images the API map does not cover, as uncovered_units lists", imgs, NULL, NULL);
}

int objc_classify_findings(ObjcAnalysis *a) {
    size_t i;
    int rc;
    a->findings_mode = 1;
    if ((rc = objc_close_sends(a))) return rc;
    if ((rc = objc_check_build_evidence(a))) return rc;
    if ((rc = objc_apply_type_evidence(a))) return rc;
    if ((rc = objc_apply_source_receipt(a))) return rc;
    if ((rc = refine_downcasts(a))) return rc;
    if ((rc = objc_apply_position_evidence(a))) return rc;
    if ((rc = objc_apply_own_source(a))) return rc;   /* last: the others are more exact, and act on open sends too */
    if ((rc = measure_class_roots(a))) return rc;
    if ((rc = measure_uncovered(a))) return rc;
    for (i = 0; i < a->n_sends; i++) {
        const ObjcSend *s = &a->sends[i];
        const ObjcEvidence *e = &a->evidence[s->evidence];
        Verdict v;
        ObjcFinding f;
        char id[1024];
        static const char *CLOSURE[OBJC_ORIGINS] = { NULL, "measured", "receipt", "R2", "downcast", "source", "R3", "own-source" };
        verdict_of(a, i, &v);
        /* One path of a merged call: the predecessor's last instruction keeps the id one finding's. */
        if (e->incoming) snprintf(id, sizeof id, "%s@0x%llx/0x%llx:%s[%s %s]", e->slice, (unsigned long long)e->address,
                                  (unsigned long long)e->incoming, s->method_kind ? s->method_kind : "?",
                                  s->receiver ? s->receiver : "?", s->selector ? s->selector : "?");
        else snprintf(id, sizeof id, "%s@0x%llx:%s[%s %s]", e->slice, (unsigned long long)e->address,
                      s->method_kind ? s->method_kind : "?", s->receiver ? s->receiver : "?", s->selector ? s->selector : "?");
        /* Closed in a shipped image: the id names it (main.m "The shipped closure"). */
        if (v.image > 1) {
            size_t at = strlen(id);
            snprintf(id + at, sizeof id - at, "@%s", a->image_paths[v.image - 1]);
        }
        memset(&f, 0, sizeof f);
        f.id = id; f.send = i; f.verdict = v.v; f.r1 = v.r1; f.image = v.image;
        f.framework = v.framework[0] ? v.framework : NULL;
        f.closure = (char *)CLOSURE[s->origin];
        f.proof = v.proof;
        f.alternatives = v.alternatives[0] ? v.alternatives : NULL;
        f.spi_owner = v.spi.owner[0] ? v.spi.owner : NULL;
        f.spi_overlay = (char *)v.spi.overlay; f.spi_kind = (char *)v.spi.kind; f.spi_selector = (char *)v.spi.selector;
        if (objc_add_finding(a, &f)) return OBJC_CANNOT_MEASURE;
    }
    if (objc_check_unbound_reviews(a) || a->n_errors) return OBJC_CANNOT_MEASURE;
    return OBJC_OK;
}
