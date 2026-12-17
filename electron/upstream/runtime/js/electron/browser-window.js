'use strict';
const { EventEmitter } = require('events');
const compat = require('../compat');

// EH_TRACE logs every shim method an app calls, so a startup that stalls
// silently can be traced to its last successful call.
function traceMethods(prototype, label) {
  if (!process.env.EH_TRACE) return;
  for (const name of Object.getOwnPropertyNames(prototype)) {
    if (name === 'constructor') continue;
    const descriptor = Object.getOwnPropertyDescriptor(prototype, name);
    if (!descriptor || typeof descriptor.value !== 'function') continue;
    const original = descriptor.value;
    Object.defineProperty(prototype, name, {
      ...descriptor,
      value: function (...args) {
        console.error(`[trace] ${label}.${name}()`);
        return original.apply(this, args);
      },
    });
  }
}

function createBrowserWindow(ctx) {
  const windows = new Map();
  let nextWindowId = 1;
  let nextInsertedCSSKey = 1;
  // How long a loaded page may go without a heartbeat before it counts as
  // stopped. Long enough that ordinary heavy work never trips it.
  const UNRESPONSIVE_AFTER = 30000;

  class WebContents extends EventEmitter {
    constructor(window) {
      super();
      this.setMaxListeners(0);
      this.window = window;
      this.id = window.id;
      // A window created with its own session must report that session, not the
      // default one; apps use the difference as a trust signal.
      const requested = window.options && window.options.webPreferences
        && window.options.webPreferences.session;
      this.session = requested || ctx.session;
      // Remembered for the process's lifetime: an app may create a short-lived
      // window, close it, and still expect session events from work it started.
      if (this.session && ctx.knownSessions) ctx.knownSessions.add(this.session);
      if (process.env.EH_DEBUG) {
        console.error(`[main] webContents ${this.id} session: requested=${!!requested} ` +
          `isDefault=${this.session === ctx.session} type=${typeof this.session}`);
      }
    }
    send(channel, ...args) {
      if (process.env.EH_DEBUG && !/heartbeat|ping/i.test(channel))
        console.error(`[main] -> renderer ${this.window.id}: ${channel}`);
      ctx.channel.post('window.send', { windowId: this.window.id, channel, args });
    }
    postMessage(channel, message) { this.send(channel, message); }
    // WebKit hands back a string, so the result is serialised in the page and
    // parsed here. A promise is left pending until the page reports it settled.
    executeJavaScript(script, userGesture) {
      const wrapped =
        `(function(){var __r;try{__r=(0,eval)(${JSON.stringify(String(script))});}` +
        `catch(e){return JSON.stringify({e:String((e&&e.message)||e)});}` +
        `if(__r&&typeof __r.then==='function'){` +
        `if(typeof window.__electronSettleEval!=='function')return '{}';` +
        `var id=(window.__electronEvalId=(window.__electronEvalId||0)+1);` +
        `__r.then(function(v){window.__electronSettleEval(id,{v:v});},` +
        `function(e){window.__electronSettleEval(id,{e:String((e&&e.message)||e)});});` +
        `return JSON.stringify({pending:id});}` +
        `try{return JSON.stringify({v:__r})||'{}';}catch(e){return '{}';}})()`;
      return ctx.channel.call('window.executeJavaScript',
        { windowId: this.window.id, script: wrapped }).then((raw) => {
        let result;
        try { result = JSON.parse(raw || '{}'); } catch (err) { return raw; }
        if (result.e !== undefined) throw new Error(result.e);
        if (result.pending !== undefined) return this.window.awaitEval(result.pending);
        return result.v;
      });
    }
    loadURL(url) { return this.window.loadURL(url); }
    // Kept up to date by navigation events, including the ones a step through
    // the back and forward list produces, so this never has to ask the host.
    getURL() { return this.window.currentURL || ''; }
    getTitle() { return this.window.currentTitle || ''; }
    isLoading() { return !this.window.loadFinished; }
    isLoadingMainFrame() { return !this.window.loadFinished; }
    isDestroyed() { return this.window.destroyed; }
    openDevTools() { ctx.channel.post('window.openDevTools', { windowId: this.window.id }); }
    closeDevTools() {}
    isDevToolsOpened() { return false; }
    reload() { ctx.channel.post('window.reload', { windowId: this.window.id }); }
    // Apps force-reload to recover from a dropped connection; without this the
    // recovery path itself throws and the app never reconnects.
    reloadIgnoringCache() {
      ctx.channel.post('window.reloadIgnoringCache', { windowId: this.window.id });
    }
    // Zoom is WebKit's page size multiplier; Electron's "level" is its
    // base-1.2 logarithm.
    setZoomFactor(factor) {
      ctx.channel.post('window.setZoomFactor', { windowId: this.window.id, factor });
    }
    getZoomFactor() {
      return ctx.channel.callSync('window.getZoomFactor', { windowId: this.window.id }) || 1;
    }
    setZoomLevel(level) { this.setZoomFactor(Math.pow(1.2, level)); }
    getZoomLevel() { return Math.log(this.getZoomFactor()) / Math.log(1.2); }
    setVisualZoomLevelLimits() { return Promise.resolve(); }

    findInPage(text, options = {}) {
      this.findRequestId = (this.findRequestId || 0) + 1;
      const result = ctx.channel.callSync('window.findInPage', {
        windowId: this.window.id, text: String(text),
        backward: options.forward === false, matchCase: !!options.matchCase,
      }) || {};
      setImmediate(() => this.emit('found-in-page', {}, {
        requestId: this.findRequestId,
        activeMatchOrdinal: result.found ? 1 : 0,
        matches: result.found ? 1 : 0,
        selectionArea: {}, finalUpdate: true,
      }));
      return this.findRequestId;
    }
    stopFindInPage() { ctx.channel.post('window.stopFindInPage', { windowId: this.window.id }); }

    editingCommand(command) {
      ctx.channel.post('window.editingCommand', { windowId: this.window.id, command });
    }
    copy() { this.editingCommand('copy'); }
    cut() { this.editingCommand('cut'); }
    paste() { this.editingCommand('paste'); }
    pasteAndMatchStyle() { this.editingCommand('paste'); }
    delete() { this.editingCommand('delete'); }
    selectAll() { this.editingCommand('selectAll'); }
    undo() { this.editingCommand('undo'); }
    redo() { this.editingCommand('redo'); }
    unselect() { this.editingCommand('unselect'); }
    selectWord() { this.editingCommand('selectWord'); }
    replace(text) {
      return this.executeJavaScript(
        `document.execCommand('insertText', false, ${JSON.stringify(String(text))})`);
    }
    replaceMisspelling(text) { return this.replace(text); }

    capturePage(rect) {
      const result = ctx.channel.callSync('window.capturePage',
        { windowId: this.window.id, ...(rect || {}) }) || {};
      return Promise.resolve(ctx.nativeImage.createFromBuffer(
        result.png ? Buffer.from(result.png, 'base64') : Buffer.alloc(0)));
    }
    printToPDF() {
      const result = ctx.channel.callSync('window.printToPDF', { windowId: this.window.id }) || {};
      return result.pdf
        ? Promise.resolve(Buffer.from(result.pdf, 'base64'))
        : Promise.reject(new Error('the page could not be rendered to PDF'));
    }
    print(options = {}, callback) {
      ctx.channel.post('window.print', { windowId: this.window.id, silent: !!options.silent });
      if (typeof callback === 'function') setImmediate(() => callback(true));
    }
    focus() { this.window.focus(); }
    // Reflects what the window was created with; apps read this back when
    // registering a newly created webContents.
    getLastWebPreferences() { return this.window.options.webPreferences || {}; }
    getWebPreferences() { return this.window.options.webPreferences || {}; }
    getType() { return 'window'; }
    getProcessId() { return process.pid; }
    getOSProcessId() { return process.pid; }
    // Assigned as a property by apps (webContents.userAgent = ...), and the
    // value has to reach the WebView: servers branch on the desktop UA.
    get userAgent() { return this._userAgent || process.env.EH_DEFAULT_UA || ''; }
    set userAgent(value) { this.setUserAgent(value); }
    getUserAgent() { return this.userAgent; }
    setUserAgent(value) {
      this._userAgent = String(value || '');
      ctx.channel.post('window.setUserAgent', {
        windowId: this.window.id, userAgent: this._userAgent });
    }
    isCrashed() { return false; }
    isWaitingForResponse() { return false; }
    isPainting() { return true; }
    isOffscreen() { return false; }
    isAudioMuted() { return false; }
    setAudioMuted() {}
    isCurrentlyAudible() { return !!this.window.audible; }
    setBackgroundThrottling() {}
    navigation(what) {
      return ctx.channel.callSync('window.navigation', { windowId: this.window.id, what });
    }
    canGoBack() { return !!this.navigation('canGoBack'); }
    canGoForward() { return !!this.navigation('canGoForward'); }
    goBack() { this.stepHistory('goBack'); }
    goForward() { this.stepHistory('goForward'); }
    // A step through history can restore a page rather than load it, so the
    // URL it moved to is taken from the answer.
    stepHistory(what) {
      const answer = this.navigation(what);
      if (answer && answer.url) {
        this.window.currentURL = answer.url;
        this.emit('did-navigate', {}, answer.url, 200, '');
      }
      return !!(answer && answer.ok);
    }
    goToIndex(index) {
      const answer = ctx.channel.callSync('window.goToIndex',
        { windowId: this.window.id, index });
      if (answer && answer.url) this.window.currentURL = answer.url;
    }
    goToOffset(offset) { if (offset < 0) this.goBack(); else if (offset > 0) this.goForward(); }
    stop() { this.navigation('stop'); }
    clearHistory() { this.navigation('clearHistory'); }
    getFrameRate() { return 60; }
    setFrameRate() {}
    getMediaSourceId() { return String(this.id); }
    inspectElement() {}
    inspectSharedWorker() {}
    inspectServiceWorker() {}
    getAllSharedWorkers() { return []; }
    // Inserted sheets are tagged with the key returned to the caller so that
    // removeInsertedCSS can take that one back out again.
    insertCSS(css) {
      const key = `inserted-css-${nextInsertedCSSKey++}`;
      return this.executeJavaScript(
        `(function(){var s=document.createElement('style');` +
        `s.setAttribute('data-electron-css', ${JSON.stringify(key)});` +
        `s.textContent=${JSON.stringify(String(css))};` +
        `(document.head||document.documentElement).appendChild(s);})()`).then(() => key);
    }
    removeInsertedCSS(key) {
      return this.executeJavaScript(
        `(function(){var s=document.querySelector('style[data-electron-css=' + ` +
        `${JSON.stringify(JSON.stringify(String(key)))} + ']');` +
        `if(s&&s.parentNode)s.parentNode.removeChild(s);})()`).then(() => undefined);
    }
    executeJavaScriptInIsolatedWorld(worldId, scripts) {
      const source = (scripts || []).map((entry) => entry.code).join('\n');
      return this.executeJavaScript(source);
    }
    getPrinters() { return ctx.channel.callSync('window.getPrinters', {}) || []; }
    getPrintersAsync() { return Promise.resolve(this.getPrinters()); }
    startDrag(item) {
      ctx.channel.post('window.startDrag', {
        windowId: this.window.id,
        files: item && (item.files || (item.file ? [item.file] : [])),
      });
    }
    downloadURL(url) { ctx.channel.post('download.start', { url: String(url) }); }
    // The page runs in this process, so what the app gets is the page being
    // torn down and loaded again, which is the state it is asking to reach.
    forcefullyCrashRenderer() {
      this.window.rendererInitialized = false;
      this.emit('render-process-gone', { reason: 'killed', exitCode: 0 });
      ctx.channel.post('window.reloadRenderer', { windowId: this.window.id });
    }
    setIgnoreMenuShortcuts() {}
    setWindowOpenHandler(handler) { this.windowOpenHandler = handler || null; }
    // A stand-in for WebFrameMain. Apps read url/origin off this to decide
    // whether an IPC message can be trusted.
    get mainFrame() {
      const self = this;
      if (!this._mainFrame) {
        this._mainFrame = {
          frameTreeNodeId: 0, routingId: 1, processId: process.pid, osProcessId: process.pid,
          name: '', frames: [], framesInSubtree: [], parent: null, visibilityState: 'visible',
          get url() { return self.getURL(); },
          get origin() {
            try { return new URL(self.getURL()).origin; } catch (err) { return ''; }
          },
          get top() { return self._mainFrame; },
          executeJavaScript: (code) => self.executeJavaScript(code),
          send: (channel, ...args) => self.send(channel, ...args),
          postMessage: (channel, message) => self.send(channel, message),
          reload: () => self.reload(),
          isDestroyed: () => self.isDestroyed(),
        };
      }
      return this._mainFrame;
    }
    on(event, listener) {
      if (process.env.EH_DEBUG) console.error(`[main] webContents.on(${event})`);
      if (!KNOWN_WEBCONTENTS_EVENTS.has(event)) compat.record('webContents.on', event);
      const result = super.on(event, listener);
      // Load events fire once. Apps that subscribe through a lazily-subscribed
      // stream can attach after the load already finished, and would then wait
      // forever, so a late subscriber is replayed the completed load.
      if (this.window.loadFinished && REPLAYED_LOAD_EVENTS.has(event)) {
        setImmediate(() => { try { listener.call(this, {}); } catch (err) { /* app handler */ } });
      }
      return result;
    }
    // EventEmitter aliases addListener to the base on, so a subclass override of
    // on() alone never sees subscriptions made through addListener.
    addListener(event, listener) { return this.on(event, listener); }
  }

  const REPLAYED_LOAD_EVENTS = new Set([
    'dom-ready', 'did-finish-load', 'did-stop-loading', 'did-frame-finish-load',
  ]);

  const KNOWN_WEBCONTENTS_EVENTS = new Set([
    'did-finish-load', 'did-fail-load', 'did-fail-provisional-load', 'dom-ready',
    'page-title-updated', 'new-window', 'will-navigate', 'will-redirect',
    'did-navigate', 'did-navigate-in-page', 'did-frame-navigate', 'did-start-loading',
    'did-stop-loading', 'did-frame-finish-load', 'destroyed', 'crashed',
    'render-process-gone', 'ipc-message', 'console-message', 'before-input-event',
    'context-menu', 'preload-error', 'unresponsive', 'responsive', 'close',
    'enter-html-full-screen', 'leave-html-full-screen', 'found-in-page',
    'did-create-window', 'media-started-playing', 'media-paused', 'cursor-changed',
    'select-bluetooth-device', 'certificate-error', 'login', 'zoom-changed',
    'audio-state-changed', '-unresponsive', 'error',
  ]);

  const KNOWN_WINDOW_EVENTS = new Set([
    'ready-to-show', 'close', 'closed', 'focus', 'blur', 'show', 'hide',
    'resize', 'resized', 'move', 'moved', 'will-resize', 'will-move',
    'maximize', 'unmaximize', 'minimize', 'restore', 'restore-window',
    'enter-full-screen', 'leave-full-screen', 'enter-html-full-screen',
    'leave-html-full-screen', 'page-title-updated', 'unresponsive', 'responsive',
    'always-on-top-changed', 'app-command', 'session-end', 'swipe', 'rotate-gesture',
    'sheet-begin', 'sheet-end', 'new-window-for-tab', 'system-context-menu',
    '-content-protection-changed',
  ]);

  class BrowserWindow extends EventEmitter {
    constructor(options = {}) {
      super();
      this.setMaxListeners(0);
      this.id = nextWindowId++;
      this.options = options;
      this.destroyed = false;
      this.loadFinished = false;
      this.currentURL = '';
      this.currentTitle = options.title || '';
      this.alwaysOnTop = !!options.alwaysOnTop;
      this.contentProtected = false;
      this.audible = false;
      this.pendingEvals = new Map();
      this.settledEvals = new Map();
      this.loadSequence = 0;
      this.lastState = new Map();
      this.bounds = {
        x: typeof options.x === 'number' ? options.x : 0,
        y: typeof options.y === 'number' ? options.y : 0,
        width: options.width || 800,
        height: options.height || 600,
      };
      this.webContents = new WebContents(this);
      windows.set(this.id, this);
      const wireOptions = serializeOptions(options);
      if (process.env.EH_DEBUG)
        console.error('[main] window.create options: ' + JSON.stringify(wireOptions));
      ctx.channel.post('window.create', { windowId: this.id, options: wireOptions });
      // Apps hang lifecycle registration off these app-level events; without
      // them a window is never registered and everything gated on its load
      // state waits forever.
      setImmediate(() => {
        if (!ctx.app) return;
        ctx.app.emit('web-contents-created', {}, this.webContents);
        ctx.app.emit('browser-window-created', {}, this);
      });
      // Electron fires ready-to-show once the first paint is ready; the closest
      // faithful point here is the end of the first load.
      // Responsiveness watchdog: the renderer heartbeats every two seconds.
      // A page that is loading does not beat at all — its script has not run
      // yet — and neither does one that has just been navigated away from, so
      // the watchdog only judges a page that has finished loading and has
      // beaten at least once since. Calling a busy load "stopped responding"
      // is worse than saying nothing: an app that puts a modal dialog up in
      // response blocks this process, which stops the beats it is waiting for.
      this.lastHeartbeat = Date.now();
      this.unresponsive = false;
      this.rendererInitialized = false;
      this.heartbeatWatch = setInterval(() => {
        if (this.destroyed || !this.rendererInitialized || !this.loadFinished) return;
        if (this.unresponsive) return;
        const silentFor = Date.now() - this.lastHeartbeat;
        if (silentFor <= UNRESPONSIVE_AFTER) return;
        this.unresponsive = true;
        const details = {
          visible: this.isVisible(),
          rendererInitialized: this.rendererInitialized,
          shouldIgnore: !this.isVisible(),
        };
        this.emit('unresponsive', details);
        this.webContents.emit('unresponsive', details);
        this.webContents.emit('-unresponsive', details);
      }, 2000);
      this.heartbeatWatch.unref();

      this.once('did-finish-load-internal', () => {
        if (process.env.EH_DEBUG)
          console.error(`[main] emitting ready-to-show for window ${this.id}; listeners=${this.listenerCount('ready-to-show')}`);
        this.emit('ready-to-show');
      });
    }

    // Resolves when the load actually finishes. Apps sequence real work off this
    // — closing a hidden window once a file has been fetched, for instance — so
    // resolving straight away tears the page down before it has done anything.
    loadURL(url) {
      // A load still waiting when another one starts has been abandoned, and
      // saying so here is the only place that can attribute it to the right
      // load: the cancellation the engine reports afterwards carries nothing
      // that ties it back to one.
      if (this.pendingLoad) {
        const aborted = new Error('the load was replaced by another one');
        aborted.code = -3;
        aborted.errno = -3;
        this.pendingLoad.reject(aborted);
        this.pendingLoad = null;
      }
      this.currentURL = url;
      this.loadFinished = false;
      const loadId = ++this.loadSequence;
      ctx.channel.post('window.loadURL', { windowId: this.id, url, loadId });
      return new Promise((resolve, reject) => {
        this.pendingLoad = { resolve, reject, url, loadId };
      });
    }
    loadFile(file) { return this.loadURL('file://' + file); }
    show() { ctx.channel.post('window.show', { windowId: this.id }); this.emit('show'); }
    showInactive() { this.show(); }
    hide() { ctx.channel.post('window.hide', { windowId: this.id }); this.emit('hide'); }
    close() { ctx.channel.post('window.close', { windowId: this.id }); }
    destroy() {
      this.destroyed = true;
      ctx.channel.post('window.destroy', { windowId: this.id });
      windows.delete(this.id);
    }
    focus() { this.show(); }
    blur() { this.command('blur'); }
    // Window state is read from the real NSWindow rather than remembered here.
    // The main thread can be busy long enough for the query to give up, though,
    // and the last answer it gave is far closer to the truth than nothing.
    state(what) {
      if (this.destroyed) return false;
      const answer = ctx.channel.callSync('window.state', { windowId: this.id, what });
      if (answer === null || answer === undefined) return this.lastState.get(what);
      this.lastState.set(what, answer);
      return answer;
    }
    command(what, extra) {
      ctx.channel.post('window.command', { windowId: this.id, what, ...(extra || {}) });
    }
    // Called when the page starts or stops producing sound.
    noteAudioState(audible) {
      if (audible === this.audible) return;
      this.audible = audible;
      this.webContents.emit('audio-state-changed', { audible });
      this.webContents.emit(audible ? 'media-started-playing' : 'media-paused');
    }
    // A promise returned by executeJavaScript, waiting on the page. A promise
    // that is already settled reports back from inside the evaluation itself,
    // so the answer can arrive before there is anything here waiting for it.
    awaitEval(id) {
      if (this.settledEvals.has(id)) {
        const result = this.settledEvals.get(id);
        this.settledEvals.delete(id);
        return result.e !== undefined
          ? Promise.reject(new Error(result.e))
          : Promise.resolve(result.v);
      }
      return new Promise((resolve, reject) => {
        this.pendingEvals.set(id, { resolve, reject });
      });
    }
    noteEvalSettled(payload) {
      if (!payload) return;
      const entry = this.pendingEvals.get(payload.id);
      if (!entry) {
        this.settledEvals.set(payload.id, payload.result || {});
        return;
      }
      this.pendingEvals.delete(payload.id);
      if (payload.result && payload.result.e !== undefined)
        entry.reject(new Error(payload.result.e));
      else entry.resolve(payload.result ? payload.result.v : undefined);
    }
    noteHeartbeat() {
      this.lastHeartbeat = Date.now();
      this.rendererInitialized = true;
      if (!this.unresponsive) return;
      this.unresponsive = false;
      this.emit('responsive');
      this.webContents.emit('responsive');
    }
    isDestroyed() { return this.destroyed; }
    isVisible() { return !!this.state('isVisible'); }
    isFocused() { return !!this.state('isFocused'); }
    isMinimized() { return !!this.state('isMinimized'); }
    isMaximized() { return !!this.state('isMaximized'); }
    isFullScreen() { return !!this.state('isFullScreen'); }
    isDocumentEdited() { return !!this.state('isDocumentEdited'); }
    isAlwaysOnTop() { return !!this.state('isAlwaysOnTop'); }
    getOpacity() { return this.state('getOpacity') || 1; }
    setTitle(title) {
      this.currentTitle = title;
      ctx.channel.post('window.setTitle', { windowId: this.id, title });
    }
    getTitle() { return this.currentTitle; }
    // Geometry. The host reports the real frame as the window moves and resizes;
    // until then these reflect the requested options. Apps read these during
    // startup (display telemetry, restoring saved bounds), so a missing one
    // throws in the middle of their boot sequence rather than degrading.
    getBounds() {
      const bounds = this.state('getBounds');
      if (bounds && typeof bounds.width === 'number') {
        Object.assign(this.bounds, bounds);
        return { ...bounds };
      }
      return { ...this.bounds };
    }
    getContentBounds() {
      const bounds = this.state('getContentBounds');
      return bounds && typeof bounds.width === 'number' ? { ...bounds } : { ...this.bounds };
    }
    getNormalBounds() { return this.getBounds(); }
    getSize() {
      const bounds = this.getBounds();
      return [bounds.width, bounds.height];
    }
    getContentSize() {
      const bounds = this.getContentBounds();
      return [bounds.width, bounds.height];
    }
    getPosition() {
      const bounds = this.getBounds();
      return [bounds.x, bounds.y];
    }
    getContentPosition() {
      const bounds = this.getContentBounds();
      return [bounds.x, bounds.y];
    }
    getMinimumSize() {
      const size = this.state('getMinimumSize') || {};
      return [size.width || 0, size.height || 0];
    }
    getMaximumSize() {
      const size = this.state('getMaximumSize') || {};
      return [size.width || 0, size.height || 0];
    }
    // Bounds are the window's own rectangle; the content rectangle is the part
    // the page occupies, and the two differ by the title bar.
    setBounds(bounds) {
      Object.assign(this.bounds, bounds || {});
      ctx.channel.post('window.setBounds',
        { windowId: this.id, ...(bounds || {}), content: false });
    }
    setContentBounds(bounds) {
      ctx.channel.post('window.setBounds',
        { windowId: this.id, ...(bounds || {}), content: true });
    }
    setSize(width, height) { this.setBounds({ width, height }); }
    setContentSize(width, height) { this.setContentBounds({ width, height }); }
    setPosition(x, y) { this.setBounds({ x, y }); }
    setMinimumSize(width, height) {
      this.options.minWidth = width; this.options.minHeight = height;
      this.command('setMinimumSize', { width, height });
    }
    setMaximumSize(width, height) {
      this.options.maxWidth = width; this.options.maxHeight = height;
      this.command('setMaximumSize', { width, height });
    }
    setResizable(flag) { this.command('setResizable', { flag: !!flag }); }
    isResizable() { return !!this.state('isResizable'); }
    setMovable(flag) { this.command('setMovable', { flag: !!flag }); }
    isMovable() { return !!this.state('isMovable'); }
    isNormal() { return !this.isMaximized() && !this.isMinimized() && !this.isFullScreen(); }
    center() { this.command('center'); }
    setAspectRatio(ratio) { this.command('setAspectRatio', { value: ratio }); }
    setOpacity(value) { this.command('setOpacity', { value }); }
    setBackgroundColor(color) {
      ctx.channel.post('window.setBackgroundColor', { windowId: this.id, color: String(color) });
    }
    setSkipTaskbar(flag) { this.command('setSkipTaskbar', { flag: !!flag }); }
    // No Mac running this OS has the hardware, so the bar is kept and reported
    // back rather than displayed.
    setTouchBar(touchBar) { this.touchBar = touchBar || null; }
    getTouchBar() { return this.touchBar || null; }
    setRepresentedFilename(path) { this.command('setRepresentedFilename', { value: String(path) }); }
    getRepresentedFilename() { return this.representedFilename || ''; }
    setDocumentEdited(flag) { this.command('setDocumentEdited', { flag: !!flag }); }
    setTitleBarOverlay() {}
    setWindowButtonVisibility() {}
    setTrafficLightPosition() {}
    setIcon() {}
    setOverlayIcon() {}
    setProgressBar() {}
    setAutoHideMenuBar() {}
    isMenuBarAutoHide() { return false; }
    setMenu() {}
    removeMenu() {}
    setParentWindow() {}
    getParentWindow() { return null; }
    getChildWindows() { return []; }
    setEnabled() {}
    isEnabled() { return true; }
    getMediaSourceId() { return String(this.id); }
    getNativeWindowHandle() { return Buffer.alloc(8); }
    maximize() { ctx.channel.post('window.maximize', { windowId: this.id }); }
    unmaximize() { this.command('unmaximize'); }
    minimize() { ctx.channel.post('window.minimize', { windowId: this.id }); }
    restore() { this.command('restore'); }
    setFullScreen(flag) { this.command('setFullScreen', { flag: !!flag }); }
    setFullScreenable(flag) { this.command('setFullScreenable', { flag: !!flag }); }
    isFullScreenable() { return !!this.state('isFullScreenable'); }
    setSimpleFullScreen(flag) { this.setFullScreen(flag); }
    isSimpleFullScreen() { return this.isFullScreen(); }
    setMenuBarVisibility() { /* the menu bar is system-owned on this platform */ }
    isMenuBarVisible() { return true; }
    setVisibleOnAllWorkspaces(flag) { this.command('setVisibleOnAllWorkspaces', { flag: !!flag }); }
    flashFrame(flag) { if (flag) this.command('flashFrame'); }
    moveTop() { this.command('moveTop'); }
    moveAbove() { this.command('moveTop'); }
    setAlwaysOnTop(flag) {
      this.alwaysOnTop = !!flag;
      ctx.channel.post('window.setAlwaysOnTop', { windowId: this.id, flag: !!flag });
    }
    isAlwaysOnTop() { return !!this.alwaysOnTop; }
    setContentProtection(flag) {
      const next = !!flag;
      if (next === this.contentProtected) return;
      this.contentProtected = next;
      this.emit('-content-protection-changed', next);
      this.webContents.emit('-content-protection-changed', next);
    }
    isContentProtected() { return !!this.contentProtected; }
    isMovable() { return true; }
    isClosable() { return true; }
    isMinimizable() { return true; }
    isMaximizable() { return true; }
    isKiosk() { return false; }
    setKiosk() {}
    isModal() { return false; }
    isFocusable() { return true; }
    setFocusable() {}
    isTabbedWindow() { return false; }
    setVibrancy(type) {
      this.vibrancy = type || null;
      ctx.channel.post('window.setVibrancy', { windowId: this.id, type: type || '' });
    }
    setBackgroundMaterial(material) { this.setVibrancy(material === 'none' ? null : material); }
    on(event, listener) {
      if (process.env.EH_DEBUG) console.error(`[main] BrowserWindow.on(${event})`);
      if (!KNOWN_WINDOW_EVENTS.has(event) && !event.endsWith('-internal'))
        compat.record('BrowserWindow.on', event);
      return super.on(event, listener);
    }
    once(event, listener) {
      if (process.env.EH_DEBUG) console.error(`[main] BrowserWindow.once(${event})`);
      return super.once(event, listener);
    }
    static getAllWindows() { return [...windows.values()]; }
    static fromId(id) {
      // Apps look windows up by id from their own state and quietly do nothing
      // when the lookup misses, so a mismatch here is invisible without this.
      const found = windows.get(id) || windows.get(Number(id)) || null;
      if (process.env.EH_DEBUG)
        console.error(`[main] BrowserWindow.fromId(${JSON.stringify(id)}) -> ${
          found ? 'window ' + found.id : 'NULL'} (known: ${[...windows.keys()].join(',')})`);
      return found;
    }
    static fromWebContents(wc) {
      const found = wc && wc.window ? wc.window : null;
      if (process.env.EH_DEBUG)
        console.error(`[main] BrowserWindow.fromWebContents(${wc && wc.id}) -> ${found ? found.id : 'NULL'}`);
      return found;
    }
    static getFocusedWindow() { return windows.values().next().value || null; }
  }

  // Only JSON-safe option keys cross the wire; the host reads what it supports.
  function serializeOptions(options) {
    const out = {};
    for (const [key, value] of Object.entries(options)) {
      if (key === 'webPreferences') {
        out.webPreferences = {};
        for (const [k, v] of Object.entries(value || {})) {
          if (['string', 'number', 'boolean'].includes(typeof v)) out.webPreferences[k] = v;
        }
        continue;
      }
      if (['string', 'number', 'boolean'].includes(typeof value)) out[key] = value;
    }
    return out;
  }

  // Host events are routed to the matching window instance.
  const routes = {
    'window.didFinishLoad': (w, p) => {
      // Only the load the promise was made for settles it; a load that came
      // before can still be finishing while a newer one is under way.
      if (p && p.url) w.currentURL = p.url;
      const mine = !w.pendingLoad || !p || !p.loadId || p.loadId === w.pendingLoad.loadId;
      if (w.pendingLoad && mine) { w.pendingLoad.resolve(); w.pendingLoad = null; }
      if (process.env.EH_DEBUG) {
        console.error(`[main] didFinishLoad w=${w.id} listeners: dom-ready=${
          w.webContents.listenerCount('dom-ready')} did-finish-load=${
          w.webContents.listenerCount('did-finish-load')} did-frame-finish-load=${
          w.webContents.listenerCount('did-frame-finish-load')} did-navigate=${
          w.webContents.listenerCount('did-navigate')}`);
      }
      w.loadFinished = true;
      w.webContents.emit('dom-ready');
      w.webContents.emit('did-frame-finish-load', {}, true);
      w.webContents.emit('did-finish-load');
      w.webContents.emit('did-stop-loading');
      w.emit('did-finish-load-internal');
    },
    'window.didNavigate': (w, p) => {
      w.currentURL = p.url;
      w.webContents.emit('did-navigate', {}, p.url, 200, '');
      w.webContents.emit('did-frame-navigate', {}, p.url, 200, '', true, 0);
    },
    'window.didNavigateInPage': (w, p) => {
      w.currentURL = p.url;
      w.webContents.emit('did-navigate-in-page', {}, p.url, true, 0);
    },
    'window.willNavigate': (w, p) =>
      w.webContents.emit('will-navigate', { preventDefault: () => {} }, p.url),
    'window.willRedirect': (w, p) =>
      w.webContents.emit('will-redirect', { preventDefault: () => {} }, p.url),
    'window.didStartLoading': (w) => {
      // The page that was beating is on its way out and the next one has not
      // run yet, so there is nothing to judge until it has loaded and beaten.
      w.rendererInitialized = false;
      w.loadFinished = false;
      w.lastHeartbeat = Date.now();
      w.webContents.emit('did-start-loading');
    },
    'window.didFailLoad': (w, p) => {
      // A cancellation is what the engine reports for a load something else
      // replaced, and it arrives with nothing tying it to a particular load.
      // The load that was actually abandoned has already been told, so a
      // cancellation here belongs to a load nobody is waiting on any more.
      const cancelled = p.errorCode === -999;
      const superseded = w.pendingLoad && p.loadId && p.loadId !== w.pendingLoad.loadId;
      if (w.pendingLoad && !cancelled && !superseded) {
        const error = new Error(p.errorDescription || 'load failed');
        error.errno = p.errorCode;
        error.code = p.errorCode;
        error.url = w.currentURL;
        w.pendingLoad.reject(error);
        w.pendingLoad = null;
      }
      w.webContents.emit('did-fail-load', {}, p.errorCode, p.errorDescription, w.currentURL);
    },
    'window.pageTitleUpdated': (w, p) => {
      w.currentTitle = p.title;
      w.emit('page-title-updated', {}, p.title);
      w.webContents.emit('page-title-updated', {}, p.title);
    },
    'window.close': (w) => w.emit('close', {}),
    'window.closed': (w) => {
      w.destroyed = true;
      if (w.heartbeatWatch) clearInterval(w.heartbeatWatch);
      if (w.pendingLoad) { w.pendingLoad.resolve(); w.pendingLoad = null; }
      windows.delete(w.id);
      w.emit('closed');
    },
    'window.focus': (w) => w.emit('focus'),
    'window.enterFullScreen': (w) => {
      w.emit('enter-full-screen');
      w.webContents.emit('enter-html-full-screen');
    },
    'window.leaveFullScreen': (w) => {
      w.emit('leave-full-screen');
      w.webContents.emit('leave-html-full-screen');
    },
    'window.minimize': (w) => w.emit('minimize'),
    'window.restore': (w) => w.emit('restore'),
    'window.maximize': (w) => w.emit('maximize'),
    'window.unmaximize': (w) => w.emit('unmaximize'),
    'window.move': (w, p) => {
      if (typeof p.x === 'number') w.bounds.x = p.x;
      if (typeof p.y === 'number') w.bounds.y = p.y;
      w.emit('move');
      w.emit('moved');
    },
    'window.preloadError': (w, p) => w.webContents.emit('preload-error', {},
      p.preloadPath || '', new Error(p.error || 'preload failed')),
    'window.contextMenu': (w, p) => w.webContents.emit('context-menu', {}, {
      x: p.x || 0, y: p.y || 0,
      linkURL: p.linkURL || '', srcURL: p.srcURL || '',
      selectionText: p.selectionText || '', isEditable: !!p.isEditable,
      pageURL: w.currentURL, frameURL: w.currentURL,
      mediaType: p.srcURL ? 'image' : 'none',
      editFlags: { canCut: !!p.isEditable, canCopy: !!p.selectionText,
                   canPaste: !!p.isEditable, canSelectAll: true },
    }),
    'window.blur': (w) => w.emit('blur'),
    'window.resize': (w, p) => {
      if (typeof p.width === 'number') w.bounds.width = p.width;
      if (typeof p.height === 'number') w.bounds.height = p.height;
      if (typeof p.x === 'number') w.bounds.x = p.x;
      if (typeof p.y === 'number') w.bounds.y = p.y;
      w.emit('resize');
    },
    'window.move': (w, p) => {
      if (typeof p.x === 'number') w.bounds.x = p.x;
      if (typeof p.y === 'number') w.bounds.y = p.y;
      w.emit('move');
    },
  };

  ctx.channel.on('event', (name, payload) => {
    const route = routes[name];
    if (!route) return;
    const window = windows.get(payload.windowId);
    if (window) route(window, payload);
  });

  // A web view that lives inside another window rather than owning one. It is
  // backed by the same window object as any other page — the host keeps its
  // web view parented to the host window's content view instead of its own.
  class BrowserView extends EventEmitter {
    constructor(options = {}) {
      super();
      this.window = new BrowserWindow({ ...options, show: false });
      this.webContents = this.window.webContents;
      this.id = this.window.id;
      this.hostWindow = null;
    }
    setBounds(bounds) {
      this.viewBounds = { ...bounds };
      ctx.channel.post('view.setBounds', { windowId: this.id, ...bounds });
    }
    getBounds() {
      return ctx.channel.callSync('view.getBounds', { windowId: this.id }) ||
        this.viewBounds || { x: 0, y: 0, width: 0, height: 0 };
    }
    setAutoResize(options = {}) {
      ctx.channel.post('view.setAutoResize', {
        windowId: this.id,
        width: !!options.width, height: !!options.height,
        horizontal: !!options.horizontal, vertical: !!options.vertical,
      });
    }
    setBackgroundColor(color) { this.window.setBackgroundColor(color); }
    destroy() { this.window.destroy(); }
    isDestroyed() { return this.window.isDestroyed(); }
  }

  // The current name for the same thing, with the view kept separate from the
  // window that shows it.
  class WebContentsView extends BrowserView {
    constructor(options = {}) {
      super((options && options.webPreferences) ? { webPreferences: options.webPreferences } : {});
    }
  }

  Object.assign(BrowserWindow.prototype, {
    addBrowserView(view) {
      if (!view) return;
      if (!this.browserViews) this.browserViews = [];
      if (this.browserViews.includes(view)) return;
      this.browserViews.push(view);
      view.hostWindow = this;
      ctx.channel.post('view.addToWindow', { windowId: this.id, viewId: view.id });
      if (view.viewBounds) view.setBounds(view.viewBounds);
    },
    removeBrowserView(view) {
      if (!view || !this.browserViews) return;
      this.browserViews = this.browserViews.filter((entry) => entry !== view);
      view.hostWindow = null;
      ctx.channel.post('view.removeFromWindow', { windowId: view.id });
    },
    setBrowserView(view) {
      for (const existing of this.browserViews || []) this.removeBrowserView(existing);
      if (view) this.addBrowserView(view);
    },
    getBrowserView() { return (this.browserViews || [])[0] || null; },
    getBrowserViews() { return [...(this.browserViews || [])]; },
  });

  // The window's own view tree, which is how WebContentsView is attached.
  Object.defineProperty(BrowserWindow.prototype, 'contentView', {
    configurable: true,
    get() {
      if (!this._contentView) {
        const window = this;
        this._contentView = {
          children: [],
          addChildView(view) {
            window.addBrowserView(view);
            this.children.push(view);
          },
          removeChildView(view) {
            window.removeBrowserView(view);
            this.children = this.children.filter((entry) => entry !== view);
          },
          getBounds: () => window.getContentBounds(),
        };
      }
      return this._contentView;
    },
  });

  traceMethods(BrowserWindow.prototype, 'BrowserWindow');
  traceMethods(WebContents.prototype, 'webContents');

  return { BrowserWindow, BrowserView, WebContentsView, windows };
}

module.exports = { createBrowserWindow };
