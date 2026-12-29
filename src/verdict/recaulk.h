/* recaulk.h -- what an unpacked Recaulk installation exports: every Mach-O dylib under DIR/lib, its x86_64 exports
 * (re-exports included) as `exports` reads them. A remedy names one as "@recaulk@/lib/NAME.dylib", NAME its path
 * under lib/. */
#ifndef DRYDOCK_VERDICT_RECAULK_H
#define DRYDOCK_VERDICT_RECAULK_H

#include <stddef.h>

typedef struct vd_recaulk vd_recaulk;
int  vd_recaulk_open(const char *dir, vd_recaulk **out);  /* 0, or 4: DIR unreadable or holds no dylib under lib/ */
int  vd_recaulk_open_tool(const char *dir, const char *tool, vd_recaulk **out);
const char *vd_recaulk_provider(const vd_recaulk *r, const char *symbol); /* "@recaulk@/lib/NAME.dylib" or NULL */
const char *vd_recaulk_exports_sha256(const vd_recaulk *r);  /* over the sorted (dylib, symbol) rows */
size_t vd_recaulk_dylibs(const vd_recaulk *r);
/* The install name of the dylib PROVIDER names, or NULL. */
const char *vd_recaulk_install_name(const vd_recaulk *r, const char *provider);
void vd_recaulk_free(vd_recaulk *r);

#endif
