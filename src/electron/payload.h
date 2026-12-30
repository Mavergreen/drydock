/* payload.h -- which code Electron loads from an app, and the script it starts. */
#ifndef DRYDOCK_ELECTRON_PAYLOAD_H
#define DRYDOCK_ELECTRON_PAYLOAD_H

#include "electron/tree.h"

typedef enum { EP_FUSE_UNKNOWN = -1, EP_FUSE_OFF, EP_FUSE_ON } ep_fuse;
typedef enum { EP_OK, EP_MISSING, EP_OUTSIDE, EP_UNSURE } ep_main;

typedef struct {
    size_t resources;       /* Contents/Resources, or ET_NONE */
    size_t root;            /* the app or app.asar Electron opens, or ET_NONE */
    size_t chosen;          /* where the code is: ROOT, or beside it in a universal app; ET_NONE if there is none */
    size_t code;            /* CHOSEN, or what it links to */
    int universal;
    int unsure;             /* which one can't be told: WHY */
    char why[512];
    ep_main main_state;     /* and WHY too when it isn't EP_OK */
    size_t main;
    const char *main_path;  /* below CODE */
    char *main_request;     /* full main specifier before resolution */
    char *main_attempt;     /* full attempted path, even when MAIN is ET_NONE */
    int module;             /* an ES module */
} ep_payload;

/* VERSION is "" when Electron's isn't known. ONLY_ASAR is the fuse only_load_app_from_asar. -1 out of memory. */
int ep_choose(const et_tree *t, const char *version, ep_fuse only_asar, ep_payload *p);
void ep_free(ep_payload *p);

#endif
