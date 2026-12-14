/* pbxproj.h -- an Xcode project's targets, their Sources, Headers and Resources phases resolved to paths, as
 * shipyard's xcode-project-inputs.m (mavericks-xcode-inputs) resolves them. Nothing in the project is executed. */

#ifndef DRYDOCK_XCODE_PBXPROJ_H
#define DRYDOCK_XCODE_PBXPROJ_H

#include <stddef.h>

#include "bplist.h"

typedef enum { XK_SOURCE, XK_MODEL, XK_NOT_COMPILED, XK_HEADER, XK_FILE, XK_VARIANT, XK_PRODUCT } XKind;
typedef enum { XP_SOURCES, XP_HEADERS, XP_RESOURCES } XPhase;
/* path: relative to the project's directory, or a product's name; type: the file type of a not-compiled entry, else
 * NULL; visibility: "public", "private" or "project" for a header (its build file's ATTRIBUTES), else NULL; variant:
 * for a variant's file in a directory NAME.lproj, NAME, else NULL; ref_id: the object the entry came from; spelled:
 * the path as mulle-xcode-to-cmake spells it (pbxproj.c's spelling() says how), or NULL where no golden pins its
 * spelling (spelled_why then says why, for the export to refuse with); file_type: the reference's explicitFileType,
 * else its lastKnownFileType, else NULL (NULL too where the one read is not a string); compiler_flags: its build
 * file's settings' COMPILER_FLAGS, else NULL, and compiler_flags_why, when COMPILER_FLAGS is there but is not a
 * string (or holds a NUL), says so, compiler_flags then NULL; file_type_why, when explicitFileType is there but is
 * not a string (or holds a NUL), says so, file_type then NULL. */
typedef struct { XPhase phase; XKind kind; const char *path; const char *type; const char *visibility;
                 const char *variant; const char *ref_id; const char *spelled; const char *spelled_why;
                 size_t phase_no; const char *file_type, *file_type_why, *compiler_flags,
                 *compiler_flags_why; } XEntry;
/* entries: every phase's entries in phase order, duplicates kept, each with phase_no, its phase's index in phases;
 * phases: the kind of each Sources, Headers and Resources phase the target lists, in its order, empty ones too. */
typedef struct { const char *name; XEntry *entries; size_t n; XPhase *phases; size_t nphases; } XTarget;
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
/* As xp_open; with XP_FIRST_TARGET, of two targets with a name the first is read, as mulle-xcode-to-cmake reads it
 * (mulle-two-targets-same-name), where xcode-project-inputs.m reads the last. */
#define XP_FIRST_TARGET 1
int xp_open_flags(const char *xcodeproj, const char *const *targets, size_t ntargets, int flags, XProject **out,
                  char *why, size_t whysz);
size_t xp_count(const XProject *);
const XTarget *xp_target(const XProject *, size_t i);   /* in the order given */
void xp_close(XProject *);
/* What the project holds, for the settings resolver: an object by id (NULL if absent); the root object's id; the
 * id of the target xp_target(i) is; the project's directory, a real path. */
const BpNode *xp_object(const XProject *, const char *id);
const char *xp_root_id(const XProject *);
/* Every object, for a caller that must see them all: the id at slot i, for i below xp_nslots, NULL at an empty slot;
 * in no particular order. */
size_t xp_nslots(const XProject *);
const char *xp_slot_id(const XProject *, size_t i);
const char *xp_target_id(const XProject *, size_t i);
const char *xp_dir(const XProject *);
const char *xp_path(const XProject *);   /* the .xcodeproj, as xp_open was given it */
/* The path, relative to xp_dir, of file reference ID, resolved through its groups as an entry's is and checked to
 * exist inside the project: 0 with *rel, or 1 with why. */
int xp_ref_path(const XProject *, const char *id, const char **rel, char *why, size_t whysz);
/* As xp_ref_path, but the file need not exist (*gone 1 when it does not); what of its path does must be inside the
 * project. */
int xp_ref_path_gone(const XProject *, const char *id, const char **rel, int *gone, char *why, size_t whysz);
/* The most bytes of output drydock-xcode makes, 256 MB, as the most project it reads: xp_open refuses a target whose
 * entries would hold more, and the writers refuse output that would pass it, each naming the target. */
size_t xp_output_cap(void);

#endif
