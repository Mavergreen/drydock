/* hfsname.h -- when two names are one on a Mac's disk: HFS+'s decomposition and case folding, as 10.9.5 has them. */
#ifndef DRYDOCK_ELECTRON_HFSNAME_H
#define DRYDOCK_ELECTRON_HFSNAME_H

#include "electron/content.h"

/* NAME as an HFS+ disk stores it, malloc'd; a byte that isn't part of valid UTF-8 becomes %XX. NULL out of memory. */
char *hn_stored(const ec_content *c, const char *name);
/* NAME's key, malloc'd, for a name in any normal form: equal keys are one name on HFS+. NULL out of memory. */
char *hn_fold(const ec_content *c, const char *nfc);

/* hfs-names.json's tables, for content.c. */
typedef struct hn_tables hn_tables;
struct json_t;
/* 0; 1 JSON isn't of hfs-names.json's form; -1 out of memory. */
int  hn_tables_new(const struct json_t *json, hn_tables **out);
void hn_tables_free(hn_tables *t);
const hn_tables *ec_names(const ec_content *c);

#endif
