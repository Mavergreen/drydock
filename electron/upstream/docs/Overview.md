# electron-converter

Repackages a shipped Electron app to run on the system WebKit, for machines
where Chromium will not run. Converted apps bundle their own Node runtime and a
small native host; they need neither Electron nor this converter to run.

```sh
bin/electron-convert analyze /Applications/Some.app
bin/electron-convert convert /Applications/Some.app
```

## How a converted app is put together

Electron is three things at once: Chromium, Node, and a large native API surface.
Only the third is reimplemented here.

```
Some.app/Contents/
  MacOS/Some            native host (Objective-C, AppKit + WebKit1)
  Resources/node        Node 24, the main process
  Resources/app.asar/   the app's own code, extracted (a directory, see below)
  Resources/runtime/    the electron shim + renderer runtime
```

The host is the application: it owns `NSApplication`, the windows, and a
`WebView` per window. The app's own main-process JavaScript runs unmodified
under Node as a child process. They speak newline-delimited JSON over a
`socketpair` inherited on fd 3.

The app's code is never rewritten. `require('electron')` is resolved to the shim
by patching the module loader, which is the whole injection point.

### Why WebKit1 rather than WKWebView

`WKWebView` is 10.10+, and more importantly its JS-to-native bridge is
asynchronous. WebKit1's `WebView` runs in-process and dispatches
`WebScriptObject` calls synchronously on the calling thread, which is what makes
`ipcRenderer.sendSync` behave the way apps expect. `WebPreferences` SPI also maps
`webSecurity: false` directly onto `setWebSecurityEnabled:`.

The renderer runtime is injected at `didClearWindowObject`, before page scripts —
the same position an Electron preload occupies.

### Synchronous IPC without deadlock

A renderer's synchronous call blocks the host's main thread while the Node side
answers. If that answer needs the host (a window call from an ipcMain handler),
a naive implementation deadlocks. `EHChannel` keeps draining queued inbound
commands while it waits, so re-entrant calls complete.

### Archives become directories

Each `.asar` is extracted to a **directory of the same name**, so paths the app
computes from its own layout keep resolving — `require.resolve('../app-x64.asar')`
and `basename(appPath) === 'app.asar'` both still work. Archives for other
architectures are skipped.

### Native integration

Some Electron APIs have no direct equivalent on this OS but are still
implementable against what it does have, and those are implemented rather than
stubbed:

- **Downloads** — `session.on('will-download')` with a real `DownloadItem`.
  `will-download` runs *synchronously* while the host waits, so a handler can
  still redirect or cancel before the destination is chosen, as Electron
  guarantees. Content the engine cannot display becomes a download.
- **Spotlight** — CoreSpotlight is 10.13+, but Spotlight is not. Each
  `CSSearchableItem` becomes a `.webloc` in `~/Library/Caches/Metadata/<app>/`:
  the file name carries the title, the Finder comment carries the description
  (indexed as `kMDItemFinderComment`), and the URL means activating a Spotlight
  result opens the app. Verified with `mdfind`.
- **Cookies** — backed by the shared cookie storage the WebViews already use,
  including `changed` events, which is how apps detect sign-in.
- **Custom URL schemes** — the `GetURL` Apple Event becomes `app`'s `open-url`.
- **Windows with no title bar** — `titleBarStyle: hidden`/`hiddenInset` and
  `frame: false` are honoured without the full-size content view this OS lacks.
  The window stays a real titled one, so the corners, the shadow, the resize
  edges and the window buttons are the system's own; the page is placed in the
  window's frame view, which spans the whole window, and the buttons are lifted
  back above it. The frame view is masked to round the top corners, which the
  title bar would otherwise have drawn. The window stays opaque: made
  see-through instead, it loses its shadow.
- **Draggable regions** — apps mark the part of a page that moves the window
  with `-webkit-app-region`, which this engine drops at parse time. It does
  implement Dashboard regions, which mean the same thing and which WebKit
  measures and reports on its own, so the declarations are rewritten to those:
  read from the stylesheet text, since the property is gone by the time a rule
  is parsed, and from assignments made in script, which are mirrored as they
  happen. A stylesheet the page may not read is fetched by the host instead. A
  press inside a drag region moves the window and never reaches the page, and a
  press on a control region, or on one of the window's own buttons, is left
  alone.
- **webRequest** — WebKit asks its resource load delegate about every resource
  a page loads, which is where the app's listeners get their say: cancelling,
  redirecting and rewriting request headers all take effect. The filters are
  handed to the host, so a page whose loads no listener asked about never pays
  for a round trip.
- **Views inside a window** — a `BrowserView` or `WebContentsView` is a real
  second web view parented to the host window's content view, with its own
  page, preload and events.
- **desktopCapturer** — screens come from `CGDisplayCreateImage` and windows
  from the window list, with real thumbnails and owner icons.
- **executeJavaScript** — WebKit hands back a string, so the result is
  serialised in the page and parsed on this side; a promise the page returns is
  left pending until the page reports it settled.
- **webUtils.getPathForFile** — a `File` carries no path, so the paths are
  captured where files enter the page, from the drag pasteboard and from the
  panel behind a file input, and matched back by name and size.
- **Vibrancy** — no visual effect view exists on this OS, so the blur behind a
  window is set through the window server, the way it was done before one did.
- **Download pause and resume** — pausing keeps the bytes already fetched and
  resuming continues the transfer into the same file, when the server allows it.

Every command from the Node side is answered on the main thread, including the
cheap queries. See below for why nothing is answered off it.

### Native addons

Addons are healed in place at conversion time, with no compiler required:

- chained-fixups binaries (the macOS 12+ SDK default) are rewritten to
  `LC_DYLD_INFO_ONLY`
- the declared minimum OS is lowered
- frameworks this OS lacks are repointed at stub dylibs placed beside the addon
- frameworks it has but which are missing symbols are repointed at wrappers that
  add the symbol and re-export the real framework

Symbols bound by flat lookup name no library, so there is no load command to
repoint. Most are answered by Node itself — that is how an addon reaches N-API —
but the ones that come from frameworks this OS lacks are answered by a stub the
host loads into the Node process ahead of the addon.

Anything that cannot be resolved is reported rather than papered over. N-API
addons are ABI-stable, so many load under Node 24 unchanged.

Gap code is canonical in **Mavericks Porting Resources** — none of it is specific
to Electron — and only build products are vendored into `runtime/prebuilt/`.
Regenerate with `build/build-nativefix.sh`.

### Info.plist

`LSMinimumSystemVersion` is lowered. This is not cosmetic: LaunchServices aborts
the process inside `[NSApplication sharedApplication]` if the bundle declares a
newer OS than the one running, before any application code executes.

### The user agent

A converted app presents the user agent an Electron build of it would have
sent — `AppleWebKit/537.36`, the app's own name and version, and `Chrome` and
`Electron` tokens matching what the shim reports in `process.versions` — rather
than the engine's own, which names Safari. The host sets it on every web view it
creates, and `app.userAgentFallback`, `session.getUserAgent()` and
`webContents.getUserAgent()` all report the same string. An app that sets its own
replaces it.

This is not cosmetic. Servers read it, and one that does not recognise the app
can answer differently: Bitwarden's edge serves a Safari user agent a cached
prelogin response belonging to no particular account, so the client derives its
master key with the wrong KDF iteration count and sign-in fails with the master
password reported as incorrect.

### Every command is answered on the main thread

Commands from the Node side are answered on the main thread — the thread the
engine and AppKit run on, and the one Electron answers its own main-process
calls on. Answering the cheap queries on the channel's reader thread instead
would keep them responsive while a heavy page lays out, but most of them are not
safe to make from a second thread: they read user defaults, load a bundle, or
call AppKit. The cost of the rule is that a command waits behind layout.

It was worth stating because the engine is sensitive to it. While it builds a
document it reads its own preferences, which live in user defaults, and work on
another thread at that moment could leave the document's window object without
the bindings only a trustworthy origin is given: `SubtleCrypto` and `CryptoKey`
would be absent while `isSecureContext` still read true, since that is computed
from the URL rather than from what was installed. Nothing the page did could add
them back, and an app that needs crypto was broken for as long as the document
lived — Bitwarden could not derive a master key and reported a correct password
as wrong.

### Menus

An app that never calls `setApplicationMenu` gets the same default menu Electron
installs on ready. This is not cosmetic either: AppKit delivers a command key to
a menu item's key equivalent, so an app with no menu has no Cmd+C, Cmd+V or
Cmd+A at all. Roles that name a whole menu, like `editMenu`, bring their own
items, and an item given only a role is labelled the way Electron labels it.

### The WebKit it was converted against

The engine is the system's, so the app is only as capable as the WebKit
installed. Conversion records the `CFBundleVersion` of the WebKit.framework on
the converting machine as `EHRequiredWebKitVersion`, and the host compares it
against the WebKit it loaded before it opens a window or starts Node. On an
older one the app says so, in the user's language, and quits:

> **This application requires WebKit 615.1.1 or later.**
> You have WebKit 9537.78.2. To use this application, you must install
> WebKit 615.1.1 or later.

WebKit's build numbers restarted at 600 after the 8536/9537 series, so the
comparison sorts 600–999 above everything else: the WebKit this OS shipped with
is older than every build that has succeeded it, and reads as older. A trunk
build's trailing `+` is dropped, so a release build of the same number passes.

## What the app is not told

Nothing is silently faked. Every Electron API the app touches that this runtime
does not implement is recorded and written to
`~/Library/Application Support/<App>/conversion-report.json`, and the conversion
itself writes `Resources/conversion-manifest.json`.

## Tests

`tests/` is an app that runs against this runtime and checks the Electron API
behaves, grouped into suites, one line of output per check.

```sh
tests/run.sh                      # build a test bundle and run every suite
API_TEST_SUITES=09,14 tests/run.sh   # just the ones whose names contain these
```

It exits non-zero if any check fails, so it can gate a change. A check that
hangs fails on its own deadline rather than stalling the run, and each check
prints as it starts, so a stall says where it got to.

Checks observe real state wherever they can rather than asserting that a method
exists. The suite runs its own HTTP server, so the network behaviour is real and
works offline: a webRequest listener that cancels a request has to actually stop
the image loading for that check to pass, a rewritten header has to arrive at the
server, and a download really transfers, pauses, resumes over a range request and
lands on disk with the right number of bytes. Pages are served through a really
registered protocol and then scripted, captured and printed to PDF; a real child
process answers over utilityProcess; a real DNS lookup resolves.

Writing them found real defects, among them a use-after-free that crashed the
host when a page outlived its window, `clearStorageData` ignoring the origin it
was given and clearing every cookie on the machine, window bounds drifting by
the height of the title bar on every set-and-read, `dom-ready` arriving after
`did-finish-load`, a page promise that settled inside its own evaluation being
dropped, a cancelled download never reporting that it had finished, and a status
item asking for a button that does not exist on this OS.

## Building

```sh
build/build-host.sh        # native host  -> runtime/prebuilt/
build/build-nativefix.sh   # stubs + mach-o tools -> runtime/prebuilt/
build/vendor-node.sh       # node -> vendor/
```
Building needs the clang-22 toolchain. Converting does not.

## Debugging a conversion

| variable | effect |
|---|---|
| `EH_DEBUG=1` | host events, IPC channels, outgoing host commands |
| `EH_TRACE=1` | every shim API call the app makes |
| `EH_FORCE_SHOW=1` | show windows the app created hidden and never showed |

`EH_TRACE` exists because a stalled Electron startup is usually silent: the app
awaits something that never arrives, with no exception. The last traced call is
the diagnosis.

## Status

Slack converts and works, including browser-handoff sign-in, the workspace
client, downloads, notifications and Spotlight indexing. See `docs/slack.md`
for what was involved.

The API test app passes every check it makes, and a Slack session records no
unimplemented API at all. What remains unimplemented is what this OS has no
equivalent for, and each such case behaves the way the platform really behaves
rather than pretending: a Touch Bar is built and kept but has no hardware to
appear on, in-app purchase reports that a bundle distributed outside the Mac
App Store cannot take payments, and autoUpdater really checks its feed but
declines to install an update built for an Electron that cannot start here.
