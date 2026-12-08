/* pbxproj.h -- an Xcode project's targets, their Sources, Headers and Resources phases resolved to paths, as
 * shipyard's xcode-project-inputs.m (mavericks-xcode-inputs) resolves them. Nothing in the project is executed. */

#ifndef DRYDOCK_XCODE_PBXPROJ_H
#define DRYDOCK_XCODE_PBXPROJ_H

#include <stddef.h>

typedef enum { XK_SOURCE, XK_MODEL, XK_NOT_COMPILED, XK_HEADER, XK_FILE, XK_VARIANT, XK_PRODUCT } XKind;
typedef enum { XP_SOURCES, XP_HEADERS, XP_RESOURCES } XPhase;
/* path: relative to the project's directory, or a product's name; type: the file type of a not-compiled entry, else
 * NULL; visibility: "public", "private" or "project" for a header (its build file's ATTRIBUTES), else NULL; variant:
 * for a variant's file in a directory NAME.lproj, NAME, else NULL; ref_id: the object the entry came from. */
typedef struct { XPhase phase; XKind kind; const char *path; const char *type; const char *visibility;
                 const char *variant; const char *ref_id; } XEntry;
/* entries: every phase's entries in phase order, duplicates kept. */
typedef struct { const char *name; XEntry *entries; size_t n; } XTarget;
typedef struct XProject XProject;

/* Reads XCODEPROJ/project.pbxproj (an ASCII plist) and resolves the named targets: 0 with *out, or 1 with *out NULL
 * and why. Refused, each naming the object at fault: what xcode-project-inputs.m refuses (a path absolute or leaving
 * the project directory, physically included; a reference to nothing on disk; a sourceTree other than <group> and
 * SOURCE_ROOT, or BUILT_PRODUCTS_DIR for a target's product a Resources phase copies; a record in a phase it does
 * not read; a target missing, named twice or not a PBXNativeTarget; a file in two groups), and also what
 * mulle-xcode-to-cmake fails on: an object whose isa is not one drydock knows, a group child or any other reference
 * the project does not define, a build file whose settings or ATTRIBUTES are not a dictionary and a list; and a group
 * cycle, and a value of a type the rules do not read. */
int xp_open(const char *xcodeproj, const char *const *targets, size_t ntargets, XProject **out, char *why,
            size_t whysz);
size_t xp_count(const XProject *);
const XTarget *xp_target(const XProject *, size_t i);   /* in the order given */
void xp_close(XProject *);

#endif
