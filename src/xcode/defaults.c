#include "defaults.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    const char *name, *value;
} XdEntry;

typedef struct {
    const char *type;
    const XdEntry *refused;
    size_t n;
    const XdEntry *typed;
    size_t ntyped;
} XdType;

#include "defaults_27.h"

static const struct {
    const char *era;
    const XdEntry *entries;
    size_t n;
    const XdType *types;
    size_t ntypes;
    const char *const *chain;
    size_t nchain;
} kTables[] = {{XD_ERA_27, kDefaults27, sizeof kDefaults27 / sizeof *kDefaults27, kTypes27,
                sizeof kTypes27 / sizeof *kTypes27, kChain27, sizeof kChain27 / sizeof *kChain27}};
static const char *const kEras[] = {XD_ERA_27};

static size_t table(const char *xcode) {
    size_t i;
    for (i = 0; xcode && i < sizeof kTables / sizeof *kTables; i++)
        if (strcmp(kTables[i].era, xcode) == 0) return i;
    return (size_t)-1;
}

const char *xd_default(const char *xcode, const char *name) {
    size_t t = table(xcode), lo = 0, hi;
    if (t == (size_t)-1 || !name) return NULL;
    hi = kTables[t].n;
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        int c = strcmp(name, kTables[t].entries[mid].name);
        if (c == 0) return kTables[t].entries[mid].value;
        if (c < 0) hi = mid;
        else lo = mid + 1;
    }
    return NULL;
}

const char *xd_name(const char *xcode, size_t i) {
    size_t t = table(xcode);
    return t == (size_t)-1 || i >= kTables[t].n ? NULL : kTables[t].entries[i].name;
}

const char *xd_product_type(const char *xcode, size_t i) {
    size_t t = table(xcode);
    return t == (size_t)-1 || i >= kTables[t].ntypes ? NULL : kTables[t].types[i].type;
}

const char *xd_refused(const char *xcode, const char *type, size_t i, int *unseen) {
    size_t t = table(xcode), k;
    if (t == (size_t)-1 || !type) return NULL;
    for (k = 0; k < kTables[t].ntypes; k++)
        if (strcmp(kTables[t].types[k].type, type) == 0) {
            if (i >= kTables[t].types[k].n) return NULL;
            if (unseen) *unseen = strcmp(kTables[t].types[k].refused[i].value, "unseen") == 0;
            return kTables[t].types[k].refused[i].name;
        }
    return NULL;
}

const char *xd_typed(const char *xcode, const char *type, size_t i, const char **value) {
    size_t t = table(xcode), k;
    if (t == (size_t)-1 || !type) return NULL;
    for (k = 0; k < kTables[t].ntypes; k++)
        if (strcmp(kTables[t].types[k].type, type) == 0) {
            if (i >= kTables[t].types[k].ntyped) return NULL;
            *value = kTables[t].types[k].typed[i].value;
            return kTables[t].types[k].typed[i].name;
        }
    return NULL;
}

const char *xd_chain(const char *xcode, size_t i) {
    size_t t = table(xcode);
    return t == (size_t)-1 || i >= kTables[t].nchain ? NULL : kTables[t].chain[i];
}

const char *xd_era(const char *luc) {
    char e[24];
    size_t t;
    if (!luc || !*luc || strlen(luc) > 6 || strspn(luc, "0123456789") != strlen(luc)) return NULL;
    snprintf(e, sizeof e, "%ld", strtol(luc, NULL, 10) / 100);
    t = table(e);
    return t == (size_t)-1 ? NULL : kTables[t].era;
}

size_t xd_tables(const char *const **names) {
    *names = kEras;
    return sizeof kEras / sizeof *kEras;
}
