/* findings.h -- grammar.md F3 and R2. A resolved id describes a use, not runtime support. */
#ifndef DRYDOCK_ELECTRON_FINDINGS_H
#define DRYDOCK_ELECTRON_FINDINGS_H
#include "electron/content.h"
#include <jansson.h>

typedef struct efi_index efi_index;
/* Keep CONTENT alive until efi_free. 0 success, 1 invalid inventory or uncovered version, -1 allocation failure. */
int efi_open(const ec_content *content, const char *version, efi_index **out);
void efi_free(efi_index *index);

/* F12/F13. Is this decoded byte string a listed event of this known
 * canonical owner in any context at this version? A negative answer alone
 * says nothing about the listener method. IPC channels stay method uses.
 * A positive answer does not establish who emitted the event. */
int efi_event_listed(const efi_index *index, const char *owner, const char *bytes, size_t length);

/* Use a canonical owner. For a known owner, prefix a member with '.' or '#'.
 * Events and names without a known owner are bare. NULL means unknown. Supply
 * contexts in discovery order, count zero for no known context. Returns a new
 * JSON array like contentlib.Inventory.findings or NULL on error. */
json_t *efi_findings(const efi_index *index, const char *owner, const char *name,
                     int event, const char *const *contexts, size_t count);

/* Direct use of a module or class itself, including construction. This
 * identifies the inventory surface only. Use efi_findings with a NULL
 * member instead for an unknown property on a known receiver. */
json_t *efi_owner_findings(const efi_index *index, const char *owner,
                           const char *const *contexts, size_t count);

/* Follow one F1 alias from a known receiver and context. NAME starts with
 * '.' or '#'. VIA gives observed operations in order (property, call, await,
 * each, class). Record ID as a use even if VIA cannot establish a target.
 * Only when TARGET is set may the next lookup use that owner and SEP.
 * A module reached through remote yields the remote id alone.
 * Returned strings belong to the pinned content. */
typedef struct { const char *id, *target; char sep; } efi_step;
efi_step efi_follow(const efi_index *index, const char *context, const char *owner,
                    const char *name, const char *const *via, size_t count);
#endif
