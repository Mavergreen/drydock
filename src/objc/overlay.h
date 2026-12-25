#ifndef DRYDOCK_OBJC_OVERLAY_H
#define DRYDOCK_OBJC_OVERLAY_H
/* overlay.h -- drydock-objc overlay-facts: the floor-runtime rows of a set of images that replace or join the floor's,
 * derived from their load commands and Objective-C metadata alone. main.c overlay_facts_main reads the arguments and
 * writes the rows.
 *
 * runtime rows have floor-runtime.tsv's seven columns (tools/objc-runtime-inventory.m header): image, image-dep, class,
 * method and witness, where
 *   image ID      is the floor's ID for the image it replaces, else its install name's last component, or the whole
 *                 install name when a floor image, or another image here, has that component; column 7 is "unsigned", or
 *                 "anchor-apple" for a floor-added image, whose bytes the caller has pinned;
 *   image-dep KIND is load, weak, reexport, upward, or weak-absent for a library the caller says 10.9 lacks;
 *   class SUPER   is the superclass's runtime name, whatever symbol the reference binds, found as dyld would find it:
 *                 in the bound image's own exports, then in what it re-exports;
 *   method        column 7 is active; shadowed, for a class's own method that one category of its image replaces; or
 *                 collides, for several definitions with no order between them: two categories of one image, two images,
 *                 or an image here and a floor image it does not replace. An encoding the reader does not read (none, an
 *                 empty one, or one with a space, as a C++ template's name has) is "-", which bounds nothing;
 *   witness       is derived: the class's own methods, then its superclasses', then the first floor class's own row.
 * images rows: ID, INSTALL, UUID, SHA-256 of the x86_64 slice, the floor ID it replaces or "-", payload or floor-added.
 * omitted rows: "class NAME SUPER IMAGE" and "category NAME CLASS IMAGE" for what cannot exist on 10.9, a superclass or
 * a target of it being in a weak-absent library.
 * Rows are sorted by bytes, each once. */
#include "report.h"

typedef struct { char **v; size_t n; } ObjcRows;
typedef struct { ObjcRows images, floor_added, weak_absent, root_exceptions; } ObjcOverlayInputs;
typedef struct { ObjcRows runtime, images, omitted; } ObjcOverlayFacts;

/* The facts of IN's images against A's loaded reference set (objc_load_reference_set), which it leaves with the images'
 * floor closure computed. 0, or 4 after one error for everything the stage that refused could name; OUT is then not
 * whole. Either way the caller frees OUT. */
int objc_overlay_facts(ObjcAnalysis *a, const ObjcOverlayInputs *in, ObjcOverlayFacts *out);
int objc_rows_has(const ObjcRows *r, const char *s);
void objc_rows_free(ObjcRows *r);
#endif
