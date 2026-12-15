/* settings.h -- an Xcode target's build settings, resolved as Xcode 27.2's -showBuildSettings resolves them. */

#ifndef DRYDOCK_XCODE_SETTINGS_H
#define DRYDOCK_XCODE_SETTINGS_H

#include <stddef.h>

#include "pbxproj.h"
#include "refusals.h"

/* NULL = the default: configuration, the project's defaultConfigurationName; sdk, macosx; arch, none, so no
 * [arch=...] condition applies and CURRENT_ARCH is undefined_arch, as -showBuildSettings has it; xcode, the era the
 * project's LastUpgradeCheck names. build_dir is SYMROOT and OBJROOT, sdk_path SDKROOT, developer_dir DEVELOPER_DIR:
 * without one, the built-ins that need it are left out, and a setting that refers to one is refused. census, the
 * refusal census: each refusal is added to it, at "target T", and the resolve goes on (see xs_resolve). */
typedef struct {
    const char *configuration, *sdk, *arch, *xcode, *build_dir, *sdk_path, *developer_dir;
    XRefusals *census;
} XSettingsOpts;
typedef struct XSettings XSettings;

/* Resolves target xp_target(p, target)'s settings. Levels, highest first: Xcode's rules, each reading the levels
 * below as $(inherited) (the default search paths before the levels' own, an empty GCC_VERSION the default compiler,
 * ARCHS filtered by VALID_ARCHS); the options' directories; the target's configuration; its .xcconfig; the project's
 * configuration; its .xcconfig; the era's defaults table (defaults.h) and ARCHS_STANDARD by the deployment target;
 * the built-ins. Each level's assignment of a NAME is the one whose [sdk=][arch=][config=] conditions apply with the
 * most conditions; $(inherited) is the next level's value. References expand with a visited set, at most 256 deep, and all the
 * values together are at most xp_output_cap() bytes. 0 with *out, or 1 with why naming the setting and where it
 * was set: a cycle, an unknown operator or condition, an .xcconfig refused, a construct no golden pins. */
/* With a census, each refusal is added, rooted at the setting it is about, and the resolve goes on: that setting is
 * refused (as xs_refused reports), and a setting whose value refers to it is too, named as its dependant. 1 when one
 * was added, why holding the first, which is the refusal it gives without the census; *out is set, unless a refusal
 * stops the target (the target, its configuration or era, an .xcconfig, memory, the cap): *out is then NULL, though
 * the census may hold the lines added before it as well as its own. */
int xs_resolve(const XProject *, size_t target, const XSettingsOpts *, XSettings **out, char *why, size_t whysz);
size_t xs_count(const XSettings *);                   /* sorted bytewise by name */
const char *xs_name(const XSettings *, size_t i);
const char *xs_value(const XSettings *, size_t i);    /* fully expanded */
/* "target:CONFIG", "target-xcconfig:FILE:LINE", "project:CONFIG", "project-xcconfig:FILE:LINE", "default:N" (Xcode N's
 * table or rules), "builtin": where the value's assignment is; for a rule's value, the level below that sets it. */
const char *xs_origin(const XSettings *, size_t i);
const char *xs_get(const XSettings *, const char *name);   /* NULL if unset, or refused as xs_refused says */
/* 1 when NAME has no value because resolving it was refused, but not the whole target: it needs an option not given
 * (--build-dir and the like), or drydock does not model Xcode's value for the target's product type; *reason (if
 * REASON) is why, naming the setting, the product type or the option. 0 when xs_get's NULL means unset. */
int xs_refused(const XSettings *, const char *name, const char **reason);
/* The setting whose value, put in NAME's by a reference ($(inherited) aside, which passes on its own), brought a
 * space, tab, quote or backslash into it; NULL when every one in NAME's value is written in it or the levels it
 * inherits, or a kept reference (xs_kept) put it there. */
const char *xs_spliced(const XSettings *, const char *name);
/* Of those, the first that was a word's part, through an operator or holding a kept
 * reference's space (or its own value's first such, through $(inherited)); NULL when each put in whole words alone,
 * as settings-quotes-paths' Multi shows Xcode splitting. A tab, quote or backslash in them the consumer refuses. */
const char *xs_split_in(const XSettings *, const char *name);
/* The bytes of NAME's value a kept reference put there: one of $(BUILT_PRODUCTS_DIR), $(PROJECT_DIR) and $(SRCROOT)
 * as Xcode derives them, with no operator ($(inherited) passes on its own). 1 for each such byte, 0 for another, as
 * many as the value has; NULL when there is none. *FROM is the first such reference that put a space or tab there,
 * or NULL. */
const unsigned char *xs_kept(const XSettings *, const char *name, const char **from);
/* The I-th name, bytewise, that drydock leaves unvalued though no refusal is about it, with *reason, why (naming the
 * option, the setting or the product type): a built-in needing --build-dir, --sdk-path or --developer-dir when it is
 * not given, and a name the target's own levels set or refer to; not a name only Xcode's defaults or rules give. 1, or
 * 0 past the last. */
int xs_unresolved(const XSettings *, size_t i, const char **name, const char **reason);
/* 1 when a golden shows Xcode 27.2's settings for MACOSX_DEPLOYMENT_TARGET = TARGET (see the man page). */
int xs_deployment_pinned(const char *target);
const char *xs_target(const XSettings *);                  /* the target's name */
const char *xs_xcode(const XSettings *);                   /* the defaults table used */
const char *xs_product_type(const XSettings *);            /* the target's productType */
const XSettingsOpts *xs_opts(const XSettings *);           /* the options it was resolved with */
void xs_free(XSettings *);

#endif
