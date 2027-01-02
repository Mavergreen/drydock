/* tree.h -- an app's files as one walk found them, each at its path in the converted bundle: Contents/..., NFC, with
 * what an ASAR holds below the ASAR's name. */
#ifndef DRYDOCK_ELECTRON_TREE_H
#define DRYDOCK_ELECTRON_TREE_H

#include "electron/content.h"
#include "walk.h"

#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>

#define ET_NONE ((size_t)-1)

typedef enum {
    ET_PKG_OBJECT, ET_PKG_NOT_OBJECT, ET_PKG_BAD,
    ET_PKG_UNKNOWN      /* Electron may read it and this program can't: it WHY */
} et_pkg_state;
/* NONE: absent, "", or another value that is false in JavaScript. OTHER: a value that is neither that nor text. */
typedef enum { ET_MAIN_NONE, ET_MAIN_TEXT, ET_MAIN_OTHER } et_main_kind;
typedef struct {
    et_pkg_state state;
    const char *why;
    et_main_kind main_kind;
    char *main;
    int module;         /* "type": "module" */
} et_package;

typedef struct {
    char *path;         /* "" for the app itself */
    char *raw;          /* the name as the disk or the ASAR spells it; NULL when it holds a NUL */
    char *link_text;    /* One hop, exactly as written. */
    char *target;       /* a link's, as a path, or NULL */
    const char *problem;/* the walker's, or for a zip, a jar or a .a "unreadable" */
    et_package *package;/* a package.json's */
    size_t parent;      /* ET_NONE for the app, and for a name that can't be in a directory */
    size_t archive;     /* the ASAR that holds it, or ET_NONE */
    size_t twin;        /* a file of X.asar.unpacked: X.asar's entry for it, or ET_NONE */
    size_t packed;      /* what is in a zip, a jar or a .a, however deep */
    size_t walk_index;  /* same visit's index in vd_inventory when et_visit is its also visitor */
    size_t source;      /* physical .asar.unpacked member loaned to this ASAR entry, else ET_NONE */
    uint64_t size;
    uint64_t asar_offset, asar_data_start; /* validated by the walker's ASAR index */
    uint64_t asar_declared_size; /* index value before unpacked physical bytes replace it */
    unsigned char sha256[32];
    mw_kind kind;
    unsigned unpacked : 1;
    unsigned js : 1;    /* by its extension, or by a first line that runs Node */
    unsigned node_shebang : 1; /* the first line runs Node, independent of extension */
    unsigned odd : 1;   /* its name is ".", "..", empty, or has a NUL or a slash */
    unsigned lent : 1;  /* its twin has its bytes, which the walk couldn't find for it */
    unsigned removed : 1;
    unsigned remote_hit : 1;       /* leaf bytes contain a pinned @electron/remote@2.1.4 IPC channel */
    unsigned remote_utf16 : 1;     /* 0 = utf8/ascii, 1 = utf16le */
    unsigned char remote_channel;  /* index into et_remote_channel_name() */
    uint64_t remote_offset;        /* first matched byte offset in this leaf */
} et_member;

typedef struct { size_t member; char arch[32]; unsigned char sha256[32]; } et_slice;
typedef struct { size_t parent; char *fold; size_t member; } et_kid;

typedef struct {
    const ec_content *content;
    char *host;         /* the app's directory, as opened */
    dev_t root_dev; ino_t root_ino; int root_known;
    et_member *m;       /* m[0] is the app */
    size_t n;
    et_slice *slice;
    size_t nslice;
    size_t *by_path;    /* m, by path */
    et_kid *kid;        /* by parent, then what hn_fold makes of the name as it is spelled */
    size_t nkid;
    et_kid *named;      /* the same, of the name's NFC, which the converted bundle has */
    size_t nnamed;
    int truncated;      /* the walk stopped at its limit */
    /* the walk's own */
    void *walk;
} et_tree;

/* Walks the directory HOST. 0, 1 when it can't be read, -1 out of memory. et_free takes T either way. */
int  et_read(const char *host, const ec_content *content, et_tree *t);
/* Build from a caller's walk. Pass et_visit as the walk's visitor, then call et_finish.
 * This lets the verdict inventory and Electron tree share the same input walk. */
int  et_begin(const char *host, const ec_content *content, et_tree *t);
int  et_visit(const mw_member *m, void *ctx);
int  et_finish(et_tree *t, int walk_result);
void et_free(et_tree *t);

const char *et_name(const et_member *m);
const char *et_remote_channel_name(unsigned index);
/* The first member at PATH, spelled exactly so, or ET_NONE. */
size_t et_find(const et_tree *t, const char *path);
/* The members strictly below PATH are by_path[*LO..*HI). -1 out of memory. */
int  et_below(const et_tree *t, const char *path, size_t *lo, size_t *hi);
/* The entry of directory or ASAR PARENT that opening NAME reaches: by hn_fold on disk, by its exact bytes in an ASAR.
 * FOLDED looks by hn_fold in an ASAR too. 0, *OUT ET_NONE when there is none; -1 out of memory. */
int  et_child(const et_tree *t, size_t parent, const char *name, int folded, size_t *out);

typedef enum { ET_FOUND, ET_MISSING, ET_OUTSIDE, ET_UNSURE } et_where;
/* PATH below DIR with its dots taken out, or NULL with *OUT_OF 1 when it climbs above. */
char *et_plain(const char *dir, const char *path, int *out_of);
/* What opening REL from directory or ASAR FROM reaches, through links. -1 out of memory. */
int  et_open(const et_tree *t, size_t from, const char *rel, size_t *out);

/* A member's bytes, read again from the disk, at most MAX: 0; 1 when they can't be, which includes one in an ASAR;
 * -1 out of memory. */
int  et_bytes(const et_tree *t, size_t member, size_t max, uint8_t **out, size_t *n);

#endif
