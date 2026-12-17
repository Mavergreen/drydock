# Slack 4.51.191

Converted Slack works: it launches, signs in through the browser handoff, and
loads the workspace.

```sh
bin/electron-convert convert /Applications/Slack.app
open Slack.app
```

## Verified end to end, from a clean state

With no cookies and no application-support directory:

1. Launches to Slack's sign-in screen, its own window, own size, own menu bar.
2. "Sign In to Slack" opens the browser; the browser hands back through
   `slack://` and the app is focused.
3. The magic-login exchange completes, auth cookies are written and persisted.
4. The window navigates to the workspace on its own — channels, DMs, message
   history, composer.

Six of six relevant native addons load and run. The two that fail (`registry-js`,
`windows-focus-assist`) are Windows-only and fail under real Electron on macOS.

## The chain that had to be fixed

Every one of these was a hard stop that produced no useful error by itself. The
pattern generalises: an Electron app stalls silently when a shim method is
missing, because it awaits something that then never arrives.

| symptom | cause |
|---|---|
| host aborted instantly | `LSMinimumSystemVersion 12.0` — LaunchServices kills the process inside `[NSApplication sharedApplication]`, before any app code runs |
| `process.getSystemVersion is not a function` | Electron augments `process`; the shim now does too |
| Sentry: `'request' in undefined` | `electron.net` absent; now backed by Node http/https |
| main process exited silently | nothing held the Node event loop open |
| preload died on `process.env` | the preload wrapper now supplies `process` itself |
| `contextBridge.executeInMainWorld` missing | recent Electron API; trivial here since preload and page share one world |
| `Can't find variable: BroadcastChannel` | absent in WebKit1; polyfilled, and relayed between windows through the main process |
| "Attempted to assign to readonly property" | `exposeInMainWorld` defined non-writable properties |
| window never registered | `eh()` calls `isAlwaysOnTop()` and `isContentProtected()`; both missing, so registration threw and the store never learned the window existed |
| `keymapping.node` crashed on first message send | ObjC metadata in `__DATA_CONST`, which this OS's runtime does not scan, so selector references were never uniqued |
| window never shown | `monitorNewWebContentsEpic` hangs off `app.on('web-contents-created')`, which the shim never emitted — so lifecycle events were never registered, `dom-ready` had no subscriber, and the `await` before `show()` never resolved |
| logger silently dead | `app.setAppLogsPath` missing, so Slack's logger initialised with no transports and its own diagnostics were invisible — fixing this is what made the rest tractable |
| menu bar empty | `Menu.prototype.insert` missing, so the menu manager threw; the menu is built by insertion, not from a template |
| sign-in handoff went nowhere | no `GetURL` Apple Event handler, so `slack://` never reached the app |
| magic-login response rejected | IPC events lacked `senderFrame`, and `frameId` had to equal `senderFrame.routingId` |
| magic-login response dropped silently | Slack trusts a message only if `sender.session !== defaultSession`; the shim handed every window the same session object |
| workspace never loaded | Slack waits on `session.cookies.on('changed')` to detect sign-in; the shim never emitted it |
| crash right after the workspace booted | the CoreSpotlight stub declared classes but not their methods, so `+[CSSearchableIndex isIndexingAvailable]` aborted the process |
| windows had square corners | a `WebView` was built before `NSApplication` existed; every window afterwards rendered without its rounded corners |
| downloads never finished | the download was owned by the window that started it and died with it; it is now owned by the application |
| `ipcRenderer.sendSync` always returned nothing | the host replied with a bare JSON value, and this OS's Foundation only writes JSON whose top level is an object or an array |
| the window had a title bar Slack did not ask for | Slack asks for `frame: false` with `titleBarStyle: 'hidden'`; both are honoured now, and its own header runs to the top of the window |
| the window had a title bar Slack never asked for | Slack asks for `frame: false` with `titleBarStyle: 'hidden'`; both are honoured now, so its own header runs to the top of the window |
| only a sliver of Slack's header dragged the window | the window's original content view was left above the page, so it took every press below the title bar strip |
| Slack reported itself unresponsive | the internal `-unresponsive` event carries details the app reads; it now reports whether the window is visible, whether the page had finished loading, and whether the renderer had ever checked in |

## What its window looks like

Slack asks for a window with no title bar of its own (`frame: false` together
with `titleBarStyle: 'hidden'`) and draws its own header. It gets one: the page
runs to the top of the window, the window keeps its corners, its shadow and its
real close, minimise and zoom buttons, and its header drags the window.

Slack marks a 40-point strip across the top as draggable, plus a small area
inside it, and that is exactly what can be dragged. The channel header below is
not draggable, because Slack does not say it is.

## What its window looks like

Slack asks for a window with no title bar of its own — `frame: false` together
with `titleBarStyle: 'hidden'` — and draws its own header. It gets one: the page
runs to the top of the window, and the window keeps its rounded corners, its
shadow, its resize edges and its real close, minimise and zoom buttons.

Its header drags the window, because Slack declares that strip with
`-webkit-app-region: drag` and the runtime rewrites those declarations into the
regions this engine measures. What is draggable is exactly what Slack asks for
and nothing more: the channel header below the top bar does not move the window,
because Slack never says it should.

## Known gaps

- Service Workers do not exist in WebKit1 (`setServiceWorkersEnabled:` is absent
  from this WebKit's `WebPreferences`), so anything depending on them is out.
- Screen sharing captures real screens and windows through `desktopCapturer`,
  but a page cannot turn one into a live `MediaStream`, so calls still do not
  work.
- Slack's own updates are built for an Electron that cannot start on this OS,
  so `autoUpdater` checks its feed and then declines to install what it finds.
  Updating means converting a newer Slack.
