/* defaults.h -- Xcode's build-setting defaults, one table per Xcode major version (its era). */

#ifndef DRYDOCK_XCODE_DEFAULTS_H
#define DRYDOCK_XCODE_DEFAULTS_H

#include <stddef.h>

/* NAME's default in Xcode XCODE's table, unexpanded (it may refer to other settings); NULL when the table has none,
 * or there is no table for XCODE. */
const char *xd_default(const char *xcode, const char *name);
/* The I'th name of XCODE's table, sorted bytewise; NULL past the end, or when there is no table. */
const char *xd_name(const char *xcode, size_t i);
/* The I'th product type, sorted, that Xcode XCODE's goldens hold a target of, so that its defaults were checked for
 * it; NULL past the end. */
const char *xd_product_type(const char *xcode, size_t i);
/* The I'th name, sorted, that Xcode XCODE knows, with no table row, built-in or rule, that drydock refuses a
 * reference to for a target of product TYPE: a golden of that type shows Xcode gives it a value (*UNSEEN 0), or none
 * shows its default (*UNSEEN 1). Any other name with no value is empty. NULL past the end, or for a type with no
 * golden. */
const char *xd_refused(const char *xcode, const char *type, size_t i, int *unseen);
/* The I'th name, sorted, whose default Xcode XCODE gives a target of product TYPE otherwise than its table (or that
 * the table lacks), as every golden of that type showing it does; its value, unexpanded, in *VALUE. NULL past the end,
 * or for a type with no golden. */
const char *xd_typed(const char *xcode, const char *type, size_t i, const char **value);
/* The I'th name, sorted, of Xcode XCODE's directory chain as the table flattens it: names whose value other computed
 * settings hold without referring to them, so a level setting one would not move them. NULL past the end. */
const char *xd_chain(const char *xcode, size_t i);
/* The era of a LastUpgradeCheck, its digits over 100 ("2700" and "2720" are "27"), when drydock has its table;
 * NULL otherwise, or for anything but 1 to 6 digits. */
const char *xd_era(const char *last_upgrade_check);
/* The eras drydock has tables for, in *names; their number. */
size_t xd_tables(const char *const **names);

#endif
