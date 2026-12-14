/* hmap.h -- the header maps Xcode 27.2 writes for a target, written in clang's header-map format, and read back. */

#ifndef DRYDOCK_XCODE_HMAP_H
#define DRYDOCK_XCODE_HMAP_H

#include <stdio.h>

#include "pbxproj.h"
#include "refusals.h"
#include "settings.h"

/* The maps, by the role Xcode's file names give them, in the order of its compile line where it passes them. */
enum { XH_GENERATED_FILES, XH_OWN_TARGET_HEADERS, XH_ALL_TARGET_HEADERS, XH_PROJECT_HEADERS,
       XH_ALL_NON_FRAMEWORK_TARGET_HEADERS, XH_TRADITIONAL, XH_NMAPS };
const char *xh_role(int map);   /* "generated-files" ... "traditional" */

/* 1 when NAME is a setting the header maps and Xcode's implicit search paths read (USE_HEADERMAP, HEADERMAP_*,
 * CPP_HEADERMAP_FILE*, DERIVED_FILE_DIR, TARGET_TEMP_DIR and the rest), each checked by xh_path; else 0. */
int xh_setting(const char *name);

/* Checks the header-map settings of S (USE_HEADERMAP, HEADERMAP_*, CPP_HEADERMAP_FILE* and the rest) against the
 * values the goldens pin, and gives map's path, $(TARGET_TEMP_DIR)/$(PRODUCT_NAME)-ROLE.hmap (PRODUCT_NAME.hmap for
 * the traditional map), malloc'd: 0 with *path, or 1 with why naming the setting, its value and where it is set. */
int xh_path(const XSettings *, int map, char **path, char *why, size_t whysz);

/* Writes every header map Xcode 27.2 writes for target xp_target(p, target), whose settings S are, at xh_path's paths,
 * which must be under S's --build-dir (an existing directory), each file whole or as it was: 0, or 1 with why naming
 * what is refused (a setting, a header, a target) and nothing written. */
int xh_write(const XProject *, size_t target, const XSettings *, char *why, size_t whysz);

/* 0 when USE_HEADERMAP = NO: xh_write writes no map and flags passes none, as settings-no-headermap's build; else 1. */
int xh_used(const XSettings *);

/* What xh_write refuses, without writing: 0 when it would write the maps, else 1 with why, the same reason. flags
 * passes the maps, so it is refused where they cannot be written. */
int xh_check(const XProject *, size_t target, const XSettings *, char *why, size_t whysz);

/* What xh_check refuses, each refusal added to CENSUS at "target T", rooted at the setting for a header-map setting's
 * (CENSUS then drops one the resolver's census holds), else at the refusal itself; past one, the check goes on to the
 * rest: every header-map setting, then, where PRODUCT_NAME names the maps, the directory (where TARGET_TEMP_DIR is
 * Xcode's), the headers and the maps. 1 when it met any refusal (in xh_check's order, so the first is xh_check's),
 * else 0. */
int xh_check_census(const XProject *, size_t target, const XSettings *, XRefusals *);

/* The header-map setting xh_path refuses (the one its why names), or NULL when it refuses none. */
const char *xh_refused_setting(const XSettings *);

/* Prints header map HMAP_PATH as key<TAB>prefix<TAB>suffix lines, sorted bytewise: 0, or 1 with why, printing
 * nothing, for a file that is not one clang reads (truncated, a bad magic, version or reserved field, a bucket count
 * not a power of two, a string offset out of range or unterminated, a key clang's lookup would not reach) or one with
 * a string that is not UTF-8 or holds a tab or line break. */
int xh_dump(const char *hmap_path, FILE *out, char *why, size_t whysz);

#endif
