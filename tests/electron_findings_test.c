/* Compare with Recaulk contentlib.Inventory.findings, I1-C0. */
#include "electron/content_digests.h"
#include "electron/findings.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int failures;
static void check(const efi_index *index, const char *owner, const char *name, int event,
                  const char **contexts, size_t count, const char *expected) {
    json_t *want = json_loads(expected, 0, NULL);
    json_t *got = efi_findings(index, owner, name, event, contexts, count);
    if (!want || !got || !json_equal(got, want)) {
        fprintf(stderr, "expected %s, got ", expected);
        if (got) json_dumpf(got, stderr, JSON_COMPACT);
        fputc('\n', stderr);
        failures++;
    }
    json_decref(got);
    json_decref(want);
}

static void check_owner(const efi_index *index, const char *owner, const char **contexts,
                        size_t count, const char *expected) {
    json_t *want = json_loads(expected, 0, NULL);
    json_t *got = efi_owner_findings(index, owner, contexts, count);
    if (!want || !got || !json_equal(got, want)) {
        fprintf(stderr, "owner %s expected %s, got ", owner, expected);
        if (got) json_dumpf(got, stderr, JSON_COMPACT);
        fputc('\n', stderr);
        failures++;
    }
    json_decref(got);
    json_decref(want);
}

static void follow(const efi_index *index, const char *ctx, const char *owner, const char *member,
                   const char *const *via, size_t n, const char *id, const char *target, char sep) {
    efi_step step = efi_follow(index, ctx, owner, member, via, n);
    if (!!step.id != !!id || (id && strcmp(step.id, id)) ||
        !!step.target != !!target || (target && strcmp(step.target, target)) || step.sep != sep) {
        fprintf(stderr, "wrong alias for %s%s in %s (%zu steps)\n", owner, member, ctx, n);
        failures++;
    }
}

static void aliases(const efi_index *index) {
    const char *property[] = {"property", "each"}, *call[] = {"call", "await", "each"};
    const char *klass[] = {"class"}, *wrong[] = {"call", "each", "await"};
    follow(index, "main", "app", ".commandLine", property, 1,
           "api:app.commandLine", "CommandLine", '#');
    follow(index, "main", "app", ".commandLine", call, 1, "api:app.commandLine", NULL, 0);
    follow(index, "renderer", "app", ".commandLine", property, 1, NULL, NULL, 0);
    follow(index, "main", "CommandLine", "#appendSwitch", call, 1,
           "api:CommandLine#appendSwitch", NULL, 0);
    follow(index, "main", "CommandLine", "#appendArgument", call, 1,
           "api:CommandLine#appendArgument", NULL, 0);
    follow(index, "main", "CommandLine", ".appendSwitch", call, 1, NULL, NULL, 0);
    follow(index, "main", "BrowserWindow", "#webContents", property, 1,
           "api:BrowserWindow#webContents", "WebContents", '#');
    follow(index, "main", "WebContents", "#session", property, 1, "api:WebContents#session", "Session", '#');
    follow(index, "main", "Session", "#clearCache", call, 1, "api:Session#clearCache", NULL, 0);
    follow(index, "main", "WebContents", "#ipc", property, 1, "api:WebContents#ipc", "ipcMain", '.');
    follow(index, "main", "WebContentsView", "#children", property, 2, "api:View#children", "View", '#');
    follow(index, "main", "TouchBar", ".TouchBarButton", klass, 1,
           "api:TouchBar.TouchBarButton", "TouchBarButton", '.');
    follow(index, "main", "Notification", ".getHistory", call, 3,
           "api:Notification.getHistory", "Notification", '#');
    follow(index, "main", "Notification", ".getHistory", call, 2, "api:Notification.getHistory", NULL, 0);
    follow(index, "main", "Notification", ".getHistory", wrong, 3, "api:Notification.getHistory", NULL, 0);
    follow(index, "main", "BrowserWindow", "#webContents", call, 1, "api:BrowserWindow#webContents", NULL, 0);
    follow(index, "renderer", "BrowserWindow", "#webContents", property, 1, NULL, NULL, 0);
    follow(index, "main", "WebContentsView", ".children", property, 2, NULL, NULL, 0);
}

int main(int argc, char **argv) {
    ec_content *content = NULL;
    char why[512] = "";
    const char *contexts[] = {"main", "renderer", "renderer"};
    const char *bad[] = {"unknown"};
    efi_index *index = NULL;
    if (argc != 2 || ec_open(argv[1], ec_digests, sizeof ec_digests / sizeof *ec_digests,
                             &content, why, sizeof why)) {
        fprintf(stderr, "content: %s\n", why);
        return 1;
    }
    if (efi_open(content, "45.8.3", &index) != 1 || index ||
        efi_open(content, "4.0", &index) != 1 || index ||
        efi_open(content, "20.0.0", &index)) return 1;
    follow(index, "main", "WebContents", "#ipc", (const char *[]){"property"}, 1, NULL, NULL, 0);
    if (efi_event_listed(index, "WebContentsView", "bounds-changed", 14)) {
        fprintf(stderr, "inherited event before its inventory range\n");
        failures++;
    }
    check(index, "utilityProcess", ".fork", 0, contexts, 1,
          "[{\"id\":\"cap:opaque-electron-use\",\"member\":\"fork\",\"resolved\":false}]");
    efi_free(index);
    if (efi_open(content, "14.0.0-beta.1", &index)) return 1;
    follow(index, "renderer", "remote", ".process", (const char *[]){"property"}, 1,
           "api:remote@renderer", NULL, 0);
    follow(index, "preload", "remote", ".process", (const char *[]){"property"}, 1,
           "api:remote@preload", NULL, 0);
    follow(index, "renderer", "remote", ".getCurrentWindow", (const char *[]){"call"}, 1,
           "api:remote.getCurrentWindow@renderer", "BrowserWindow", '#');
    efi_free(index);
    if (efi_open(content, "14.0.0", &index)) return 1;
    follow(index, "renderer", "remote", ".process", (const char *[]){"property"}, 1, NULL, NULL, 0);
    efi_free(index);
    if (efi_open(content, "44.12.2", &index)) return 1;
    aliases(index);
    /* A direct owner use has no missing member to resolve. */
    check_owner(index, "BrowserWindow", contexts, 1,
                "[{\"id\":\"api:BrowserWindow\",\"resolved\":true}]");
    check_owner(index, "BrowserWindow", contexts, 3,
                "[{\"id\":\"api:BrowserWindow\",\"resolved\":true},"
                "{\"id\":\"api:BrowserWindow\",\"resolved\":false}]");
    check_owner(index, "ClipboardItem", contexts, 1,
                "[{\"id\":\"api:ClipboardItem\",\"resolved\":true}]");
    check_owner(index, "app", contexts, 1,
                "[{\"id\":\"api:app\",\"resolved\":true}]");
    check(index, "app", NULL, 0, contexts, 1,
          "[{\"id\":\"api:app\",\"resolved\":false}]");
    check_owner(index, "ipcRenderer", NULL, 0,
                "[{\"candidates\":[\"api:ipcRenderer@preload\",\"api:ipcRenderer@renderer\","
                "\"api:ipcRenderer@service-worker\"],\"member\":null}]");
    check_owner(index, "NoSuchOwner", contexts, 1,
                "[{\"id\":\"cap:opaque-electron-use\",\"member\":null,\"resolved\":false}]");
    if (efi_owner_findings(index, "app", bad, 1)) failures++;
    /* F12/F13: the same spelling on another owner is insufficient. */
    if (!efi_event_listed(index, "app", "ready", 5) ||
        !efi_event_listed(index, "WebContentsView", "bounds-changed", 14) ||
        efi_event_listed(index, "ipcMain", "ready", 5) ||
        efi_event_listed(index, "ipcRenderer", "paseo:window:resized", 20) ||
        efi_event_listed(index, "app", "ready\0suffix", 12) ||
        efi_event_listed(index, "app", "quitNow", 7) ||
        efi_event_listed(index, "app", "getVersion", 10) ||
        efi_event_listed(index, "process", "uncaughtException", 17) ||
        efi_event_listed(index, NULL, "ready", 5) ||
        efi_event_listed(index, "app", NULL, 0)) {
        fprintf(stderr, "incorrect inventory event classification\n");
        failures++;
    }
    check(index, "ipcRenderer", ".on", 0, (const char *[]){"preload"}, 1,
          "[{\"id\":\"api:ipcRenderer.on@preload\",\"resolved\":true}]");
    check(index, "BrowserWindow", "#getBounds", 0, contexts, 1,
          "[{\"id\":\"api:BrowserWindow#getBounds\",\"resolved\":true}]");
    check(index, "WebContentsView", "#setBounds", 0, contexts, 1,
          "[{\"id\":\"api:View#setBounds\",\"resolved\":true}]");
    check(index, "app", ".quit", 0, contexts, 3,
          "[{\"id\":\"api:app.quit\",\"resolved\":true},{\"id\":\"api:app\",\"resolved\":false}]");
    check(index, "ipcRenderer", ".send", 0, NULL, 0,
          "[{\"candidates\":[\"api:ipcRenderer.send@preload\",\"api:ipcRenderer.send@renderer\","
          "\"api:ipcRenderer.send@service-worker\"],\"member\":\"send\"}]");
    check(index, "ipcRenderer", ".noSuch", 0, contexts, 1,
          "[{\"id\":\"api:ipcRenderer@preload\",\"resolved\":false}]");
    check(index, "WebContentsView", NULL, 0, NULL, 0,
          "[{\"candidates\":[\"api:WebContentsView\"],\"member\":null}]");
    check(index, "app", "ready", 1, contexts, 1,
          "[{\"id\":\"event:app.ready\",\"resolved\":true}]");
    check(index, "WebContentsView", "bounds-changed", 1, contexts, 1,
          "[{\"id\":\"event:View#bounds-changed\",\"resolved\":true}]");
    check(index, NULL, "loadURL", 0, NULL, 0,
          "[{\"candidates\":[\"api:BrowserWindow#loadURL\",\"api:WebContents#loadURL\","
          "\"api:WebviewTag#loadURL@preload\",\"api:WebviewTag#loadURL@renderer\"],\"member\":\"loadURL\"}]");
    check(index, NULL, "did-fail-load", 1, contexts, 1,
          "[{\"candidates\":[\"event:WebContents#did-fail-load\"],\"event\":\"did-fail-load\"}]");
    check(index, NULL, NULL, 0, NULL, 0, "[{\"id\":\"cap:opaque-electron-use\",\"resolved\":false}]");
    check(index, NULL, "noSuchName", 0, NULL, 0, "[]");
    if (efi_findings(index, "app", ".quit", 0, bad, 1)) failures++;
    efi_free(index);
    ec_free(content);
    return failures != 0;
}
