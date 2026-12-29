/* addon.h -- what a native Mach-O image needs of Node and of a C++ runtime. */
#ifndef DRYDOCK_ELECTRON_ADDON_H
#define DRYDOCK_ELECTRON_ADDON_H

#include "electron/content.h"
#include "loads.h"

#include <stddef.h>
#include <stdint.h>

typedef enum { EN_NOT_ADDON, EN_NAPI, EN_MODULES, EN_UNREADABLE, EN_REFUSED } en_kind;
typedef enum { EN_CXX_NONE, EN_CXX_SYSTEM, EN_CXX_LIBCXX22, EN_CXX_STATIC, EN_CXX_SEVERAL } en_cxx;

typedef struct {
    en_kind kind;
    int napi, modules;
    int registered;       /* an exported or old registration was found, including refused/unreadable cases */
    en_cxx cxx;
    int imports_dlopen, imports_keychain;
    char **refused;
    size_t nrefused;    /* the names that neither Node nor a linked library exports, or that mix kinds */
    char *why;
} en_addon;

typedef struct { const char *install; const uint8_t *thin; size_t n; } en_linked;   /* thin NULL: a library of 10.9's */

/* THIN an x86_64 image; LINKED each library it loads, from vd_run's deps; SYSTEM what 10.9's export.
 * 0, or -1 out of memory. en_free takes OUT either way. */
int  en_read(const ec_node *node, const ec_content *c, const uint8_t *thin, size_t n,
             const en_linked *linked, size_t nlinked, const mld_exports *system, en_addon *out);
void en_free(en_addon *a);

#endif
