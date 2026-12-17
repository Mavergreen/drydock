'use strict';
// Assembles the object returned by require('electron') in the main process.
const { EventEmitter } = require('events');
const path = require('path');
const os = require('os');
const compat = require('../compat');
const { createApp } = require('./app');
const { createBrowserWindow } = require('./browser-window');
const { createNet } = require('./net');
const { createNativeImage } = require('./native-image');
const { createWebRequest } = require('./web-request');
const { MessageChannelMain, MessagePortMain } = require('./message-channel');
const { utilityProcess } = require('./utility-process');
const { TouchBar } = require('./touch-bar');

function build(channel, env) {
  // The user agent an Electron build of this app would have presented, which
  // the host also sets on every web view it creates.
  let defaultUserAgent = process.env.EH_DEFAULT_UA || '';
  const ctx = {
    channel,
    appPath: env.appPath,
    appName: env.appName,
    appVersion: env.appVersion,
    userDataRoot: path.join(os.homedir(), 'Library', 'Application Support'),
    paths: {
      home: os.homedir(),
      appData: path.join(os.homedir(), 'Library', 'Application Support'),
      temp: os.tmpdir(),
      desktop: path.join(os.homedir(), 'Desktop'),
      documents: path.join(os.homedir(), 'Documents'),
      downloads: path.join(os.homedir(), 'Downloads'),
      music: path.join(os.homedir(), 'Music'),
      pictures: path.join(os.homedir(), 'Pictures'),
      videos: path.join(os.homedir(), 'Movies'),
      exe: env.bundlePath,
      module: env.bundlePath,
    },
  };

  // --- session ---
  // WebKit keeps this per web view, so the session-wide setting is remembered
  // here and applied to every window.
  let spellCheckingEnabled = true;
  const defaultSession = Object.assign(new EventEmitter(), {
    // Real cookies, shared with the WebViews.
    cookies: Object.assign(new EventEmitter(), {
      get: (filter) => channel.call('cookies.get', filter || {}),
      set: (details) => channel.call('cookies.set', details || {}),
      remove: (url, name) => channel.call('cookies.remove', { url, name }),
      flushStore: () => channel.call('cookies.flushStore', {}),
    }),
    webRequest: createWebRequest(channel),
    // Records network activity to a file, which is what netLog is for.
    netLog: {
      get currentlyLogging() { return !!netLogState.path; },
      get currentlyLoggingPath() { return netLogState.path || ''; },
      startLogging(path) {
        netLogState.path = String(path);
        netLogState.entries = [];
        return Promise.resolve();
      },
      stopLogging() {
        const path = netLogState.path;
        if (!path) return Promise.resolve('');
        try {
          require('fs').writeFileSync(path, JSON.stringify(
            { log: { version: '1.2', entries: netLogState.entries } }, null, 2));
        } catch (err) { /* the caller still gets the path */ }
        netLogState.path = null;
        netLogState.entries = [];
        return Promise.resolve(path);
      },
    },
    serviceWorkers: Object.assign(new EventEmitter(), {
      getAllRunning: () => ({}),
      getFromVersionID: () => null,
      startWorkerForScope: () => Promise.reject(new Error('service workers are unavailable')),
    }),
    // This engine has no permission prompts: media and geolocation are governed
    // by the OS, so a request here is granted and the app is told so.
    setPermissionRequestHandler(handler) {
      defaultSession.permissionRequestHandler = handler || null;
    },
    setPermissionCheckHandler(handler) {
      defaultSession.permissionCheckHandler = handler || null;
    },
    setDevicePermissionHandler() {},
    setBluetoothPairingHandler() {},
    setCertificateVerifyProc(proc) { defaultSession.certificateVerifyProc = proc || null; },
    clearCache: () => Promise.resolve(channel.call('session.clearCache', {})).then(() => {}),
    getCacheSize: () => channel.call('session.getCacheSize', {}).then((size) => size || 0),
    clearAuthCache: () => Promise.resolve(channel.call('session.clearAuthCache', {})).then(() => {}),
    clearHostResolverCache: () => Promise.resolve(),
    clearCodeCaches: () => Promise.resolve(),
    clearData: (options) => Promise.resolve(
      channel.call('session.clearStorageData', options || {})).then(() => {}),
    clearStorageData: (options) => Promise.resolve(
      channel.call('session.clearStorageData', options || {})).then(() => {}),
    flushStorageData: () => {},
    getStoragePath: () => `${process.env.HOME}/Library/Caches/${env.appName}`,
    getBlobData: () => Promise.resolve(Buffer.alloc(0)),
    allowNTLMCredentialsForDomains: () => {},
    setSSLConfig: () => {},
    isPersistent: () => true,
    getPreloads: () => [],
    setPreloads: () => {},
    getSpellCheckerLanguages: () => ['en-US'],
    setSpellCheckerLanguages: () => {},
    getSpellCheckerDictionaryDownloadURL: () => '',
    setSpellCheckerDictionaryDownloadURL: () => {},
    listWordsInSpellCheckerDictionary: () => Promise.resolve([]),
    addWordToSpellCheckerDictionary: () => true,
    removeWordFromSpellCheckerDictionary: () => true,
    isSpellCheckerEnabled: () => true,
    createInterruptedDownload: () => {},
    forceReloadProxyConfig: () => Promise.resolve(),
    closeAllConnections: () => Promise.resolve(),
    fetch: (input, init) => (typeof fetch === 'function'
      ? fetch(input, init) : Promise.reject(new Error('fetch unavailable'))),
    getUserAgent: () => defaultUserAgent,
    setUserAgent: (value) => { defaultUserAgent = String(value || defaultUserAgent); },
    setSpellCheckerEnabled: (enabled) => {
      spellCheckingEnabled = !!enabled;
      for (const window of BrowserWindow.getAllWindows())
        channel.post('window.setSpellChecking', { windowId: window.id, enabled: !!enabled });
    },
    isSpellCheckerEnabled: () => spellCheckingEnabled,
    // The system proxy configuration is what URL loading actually consults.
    setProxy: () => Promise.resolve(),
    resolveProxy: (url) => channel.call('session.resolveProxy', { url: String(url) })
      .then((result) => result || 'DIRECT'),
    setDownloadPath: (path) => { downloadPath = path; },
    downloadURL: (url) => channel.post('download.start', { url: String(url) }),
  });
  defaultSession.setMaxListeners(0);
  let downloadPath = null;
  const guardedSession = compat.guard('session', defaultSession);
  const partitionSessions = new Map();
  const netLogState = { path: null, entries: [] };
  // Every session object handed to a window, kept even after the window closes.
  const knownSessions = new Set();
  ctx.session = guardedSession;
  ctx.knownSessions = knownSessions;

  // Apps listen for cookie changes to detect sign-in.
  channel.on('event:cookies.changed', ({ cookie, cause, removed }) => {
    defaultSession.cookies.emit('changed', {}, cookie, cause, !!removed);
  });

  const app = createApp(ctx);
  ctx.app = app;
  const { BrowserWindow, BrowserView, WebContentsView, windows } = createBrowserWindow(ctx);

  // --- downloads ---
  const downloads = new Map();

  class DownloadItem extends EventEmitter {
    constructor(info) {
      super();
      this.id = info.downloadId;
      this.state = info.state || 'progressing';
      this.savePath = info.savePath || '';
      this.paused = false;
      this.startTime = Date.now() / 1000;
      Object.assign(this, {
        url: info.url || '', filename: info.filename || '',
        mimeType: info.mimeType || '', totalBytes: info.totalBytes || 0,
        receivedBytes: info.receivedBytes || 0,
      });
    }
    getURL() { return this.url; }
    getMimeType() { return this.mimeType; }
    getFilename() { return this.filename; }
    getTotalBytes() { return this.totalBytes; }
    getReceivedBytes() { return this.receivedBytes; }
    getCurrentBytesPerSecond() { return 0; }
    getPercentComplete() {
      return this.totalBytes ? Math.round((this.receivedBytes / this.totalBytes) * 100) : 0;
    }
    getState() { return this.state; }
    isDone() { return ['completed', 'cancelled', 'interrupted'].includes(this.state); }
    getSavePath() { return this.savePath; }
    // Honoured because the host asks before it picks a destination.
    setSavePath(path) { this.savePath = String(path || ''); }
    getSaveDialogOptions() { return this.saveDialogOptions || {}; }
    setSaveDialogOptions(options) { this.saveDialogOptions = options; }
    getStartTime() { return this.startTime; }
    getLastModifiedTime() { return ''; }
    getETag() { return ''; }
    getContentDisposition() { return ''; }
    getChain() { return [this.url]; }
    hasUserGesture() { return true; }
    isPaused() { return this.paused; }
    canResume() { return !!channel.callSync('download.canResume', { downloadId: this.id }); }
    pause() {
      const result = channel.callSync('download.pause', { downloadId: this.id }) || {};
      this.paused = !!result.paused;
    }
    resume() {
      const result = channel.callSync('download.resume', { downloadId: this.id }) || {};
      if (result.resumed) this.paused = false;
    }
    cancel() {
      this.cancelled = true;
      channel.post('download.cancel', { downloadId: this.id });
    }
  }

  // Runs synchronously while the host waits, so a will-download handler can
  // still redirect or cancel the download the way Electron allows.
  channel.handle('download.willDownload', (info) => {
    let item = downloads.get(info.downloadId);
    if (!item) {
      item = new DownloadItem(info);
      downloads.set(info.downloadId, item);
    } else {
      Object.assign(item, { filename: info.filename || item.filename });
    }
    const event = { preventDefault: () => { event.defaultPrevented = true; }, defaultPrevented: false };
    const webContents = BrowserWindow.getFocusedWindow()?.webContents || null;
    // The download is not tied to a known session here, and an app may well be
    // listening on a partition rather than the default one, so every session
    // this process handed out hears about it.
    // Apps listen on whichever session object their window was created with, so
    // the event goes to every session this process has actually handed out.
    const listeners = new Set([defaultSession, ...partitionSessions.values(), ...knownSessions]);
    for (const window of BrowserWindow.getAllWindows()) {
      if (window.webContents && window.webContents.session) listeners.add(window.webContents.session);
    }
    if (process.env.EH_DEBUG) {
      const counts = [...listeners].map((target) =>
        (typeof target.listenerCount === 'function' ? target.listenerCount('will-download') : '?'));
      const names = (target) => {
        try { return Object.keys(target._events || {}).join('|') || 'none'; }
        catch (err) { return 'unreadable'; }
      };
      console.error(`[main] will-download: ${info.filename} -> sessions=${
        listeners.size} listeners=${counts.join(',')} events=[${
        [...listeners].map(names).join('] [')}]`);
    }
    for (const target of listeners) {
      try { target.emit('will-download', event, item, webContents); }
      catch (err) { console.error('[main] will-download handler threw:', err && err.message); }
    }
    if (event.defaultPrevented || item.cancelled) return { cancelled: true };
    return { savePath: item.savePath || (downloadPath
      ? `${downloadPath}/${info.filename || 'download'}` : null) };
  });

  channel.on('event:download.updated', (info) => {
    const item = downloads.get(info.downloadId);
    if (!item) return;
    Object.assign(item, {
      receivedBytes: info.receivedBytes || item.receivedBytes,
      totalBytes: info.totalBytes || item.totalBytes,
      mimeType: info.mimeType || item.mimeType,
      filename: info.filename || item.filename,
      savePath: info.savePath || item.savePath,
      state: info.state || item.state,
    });
    item.emit('updated', {}, item.state);
  });

  channel.on('event:download.done', (info) => {
    const item = downloads.get(info.downloadId);
    if (!item) return;
    item.state = info.state || 'completed';
    Object.assign(item, { savePath: info.savePath || item.savePath });
    item.emit('done', {}, item.state);
    downloads.delete(info.downloadId);
  });

  // --- custom URL schemes ---
  // Registered schemes are served by an NSURLProtocol in the host, which asks
  // the handler registered here for each request.
  const schemeHandlers = new Map();
  const privilegedSchemes = new Set();

  function registerScheme(scheme, handler) {
    const name = String(scheme).toLowerCase();
    schemeHandlers.set(name, handler);
    channel.post('protocol.register',
      { scheme: name, privileged: privilegedSchemes.has(name) });
    return true;
  }

  const protocolModule = {
    registerSchemesAsPrivileged(schemes) {
      for (const entry of schemes || []) {
        if (entry && entry.scheme) privilegedSchemes.add(String(entry.scheme).toLowerCase());
      }
    },
    // Each variant differs only in what the handler is allowed to hand back.
    registerFileProtocol: (scheme, handler) => registerScheme(scheme, handler),
    registerStringProtocol: (scheme, handler) => registerScheme(scheme, handler),
    registerBufferProtocol: (scheme, handler) => registerScheme(scheme, handler),
    registerHttpProtocol: (scheme, handler) => registerScheme(scheme, handler),
    registerStreamProtocol: (scheme, handler) => registerScheme(scheme, handler),
    handle: (scheme, handler) => registerScheme(scheme, handler),
    unhandle: (scheme) => protocolModule.unregisterProtocol(scheme),
    interceptFileProtocol: (scheme, handler) => registerScheme(scheme, handler),
    interceptStringProtocol: (scheme, handler) => registerScheme(scheme, handler),
    interceptBufferProtocol: (scheme, handler) => registerScheme(scheme, handler),
    interceptHttpProtocol: (scheme, handler) => registerScheme(scheme, handler),
    interceptStreamProtocol: (scheme, handler) => registerScheme(scheme, handler),
    uninterceptProtocol: (scheme) => protocolModule.unregisterProtocol(scheme),
    unregisterProtocol(scheme) {
      const name = String(scheme).toLowerCase();
      schemeHandlers.delete(name);
      channel.post('protocol.unregister', { scheme: name });
      return true;
    },
    isProtocolRegistered: (scheme) => schemeHandlers.has(String(scheme).toLowerCase()),
    isProtocolHandled: (url) => {
      try { return Promise.resolve(schemeHandlers.has(new URL(url).protocol.replace(':', ''))); }
      catch (err) { return Promise.resolve(false); }
    },
    isProtocolIntercepted: (scheme) => schemeHandlers.has(String(scheme).toLowerCase()),
  };
  // Sessions expose the same protocol registry.
  defaultSession.protocol = protocolModule;

  // Turns whatever a handler produced — Electron accepts several shapes — into
  // the response the host needs.
  async function resolveProtocolResult(handler, request) {
    const produced = await new Promise((resolve) => {
      let settled = false;
      const callback = (value) => { if (!settled) { settled = true; resolve(value); } };
      const returned = handler(request, callback);
      if (returned && typeof returned.then === 'function') returned.then(callback, () => callback(null));
    });
    if (!produced) return { error: 'the handler produced no response' };
    if (typeof produced === 'string') return { path: produced };
    if (Buffer.isBuffer(produced)) return { data: produced.toString('base64') };
    if (produced.error) return { error: String(produced.error.message || produced.error) };
    // A web Response, as protocol.handle takes.
    if (typeof produced.arrayBuffer === 'function') {
      const body = Buffer.from(await produced.arrayBuffer());
      const headers = {};
      if (produced.headers && typeof produced.headers.forEach === 'function')
        produced.headers.forEach((value, key) => { headers[key] = value; });
      return { data: body.toString('base64'), statusCode: produced.status || 200, headers };
    }
    const response = {
      statusCode: produced.statusCode || 200,
      headers: produced.headers || {},
      mimeType: produced.mimeType || produced.mineType || '',
    };
    if (produced.path) response.path = produced.path;
    else if (Buffer.isBuffer(produced.data)) response.data = produced.data.toString('base64');
    else if (typeof produced.data === 'string')
      response.data = Buffer.from(produced.data, 'utf8').toString('base64');
    else if (typeof produced.url === 'string') response.redirect = produced.url;
    return response;
  }

  channel.on('event:protocol.request', async (request) => {
    const handler = schemeHandlers.get(String(request.scheme || '').toLowerCase());
    let response = { error: `no handler registered for ${request.scheme}:` };
    if (handler) {
      try { response = await resolveProtocolResult(handler, request); }
      catch (err) { response = { error: String(err && err.message) }; }
    }
    channel.post('protocol.respond', { requestId: request.requestId, ...response });
  });

  // The host asks before it opens a URL the page requested, so an app's
  // window-open handler gets its say.
  channel.handle('window.openRequest', ({ windowId, url }) => {
    const window = windows.get(windowId);
    const handler = window && window.webContents.windowOpenHandler;
    if (!handler) return { action: 'allow' };
    try {
      const decision = handler({ url, frameName: '', features: '', disposition: 'new-window' });
      return decision && decision.action === 'deny' ? { action: 'deny' } : { action: 'allow' };
    } catch (err) {
      console.error('[main] window open handler threw:', err && err.message);
      return { action: 'allow' };
    }
  });

  // --- ipcMain ---
  const ipcMain = new EventEmitter();
  ipcMain.setMaxListeners(0);
  const invokeHandlers = new Map();
  ipcMain.handle = (channelName, fn) => {
    if (process.env.EH_DEBUG) console.error(`[main] ipcMain.handle registered: ${channelName}`);
    return invokeHandlers.set(channelName, fn);
  };
  ipcMain.handleOnce = (channelName, fn) => invokeHandlers.set(channelName, fn);
  ipcMain.removeHandler = (channelName) => invokeHandlers.delete(channelName);

  function senderFor(windowId) {
    const window = windows.get(windowId);
    return window ? window.webContents : { send: () => {}, id: windowId };
  }

  function makeEvent(payload) {
    const sender = senderFor(payload.windowId);
    return {
      sender,
      // Apps validate the originating frame before trusting a message; without
      // this they reject their own IPC as coming from nowhere.
      senderFrame: sender.mainFrame,
      // Apps cross-check these against the frame to detect a navigation between
      // send and receive, so they must agree with senderFrame.
      frameId: sender.mainFrame.routingId,
      processId: sender.mainFrame.processId,
      returnValue: undefined,
      ports: [],
      reply: (channelName, ...args) => sender.send(channelName, ...args),
      preventDefault: () => {},
    };
  }

  // Synchronous renderer messages block the host's main thread until this returns.
  channel.handle('ipc.rendererSync', (payload) => {
    const event = makeEvent(payload);
    ipcMain.emit(payload.channel, event, ...(payload.args || []));
    return event.returnValue === undefined ? null : event.returnValue;
  });

  // A stylesheet the page could not read itself, fetched for it so that the
  // drag regions it declares can be translated.
  invokeHandlers.set('__electron_fetch_css', async (event, url) => {
    const result = await channel.call('css.fetch', { url: String(url) });
    return (result && result.text) || '';
  });

  // The heartbeat feeds the responsiveness watchdog rather than the app.
  channel.on('event:ipc.rendererAsync', (payload) => {
    if (payload.channel !== '__electron_heartbeat') return;
    const window = windows.get(payload.windowId);
    if (window) window.noteHeartbeat();
  });

  // A promise that executeJavaScript handed back has settled in the page.
  channel.on('event:ipc.rendererAsync', (payload) => {
    if (payload.channel !== '__electron_eval_settled') return;
    const window = windows.get(payload.windowId);
    if (window) window.noteEvalSettled(payload.args && payload.args[0]);
  });

  // The page reports when it starts and stops making sound.
  channel.on('event:ipc.rendererAsync', (payload) => {
    if (payload.channel !== '__electron_audio_state') return;
    const window = windows.get(payload.windowId);
    const args = payload.args && payload.args[0];
    if (window) window.noteAudioState(!!(args && args.audible));
  });

  channel.on('event:ipc.rendererAsync', async (payload) => {
    if (payload.channel === '__electron_heartbeat') return;
    if (payload.channel === '__electron_audio_state') return;
    if (payload.channel === '__electron_eval_settled') return;
    if (process.env.EH_DEBUG)
      console.error(`[main] ipc from renderer: ${payload.channel} (${payload.mode || 'send'}) ${
        /ERROR|error/.test(payload.channel) ? JSON.stringify(payload.args).slice(0, 1200) : ''}`);
    const event = makeEvent(payload);
    if (payload.mode === 'invoke') {
      const handler = invokeHandlers.get(payload.channel);
      let ok = true, value = null;
      if (!handler) {
        ok = false;
        value = `no handler registered for '${payload.channel}'`;
        compat.record('ipcMain.handle missing', payload.channel);
      } else {
        try { value = await handler(event, ...(payload.args || [])); }
        catch (err) { ok = false; value = err && err.message; }
      }
      senderFor(payload.windowId).send('__electron_invoke_reply', payload.requestId, ok, value);
      return;
    }
    if (process.env.EH_DEBUG) {
      console.error(`[main] delivering ${payload.channel} to ${
        ipcMain.listenerCount(payload.channel)} listener(s); args=${
        JSON.stringify(payload.args).slice(0, 120)}`);
    }
    ipcMain.emit(payload.channel, event, ...(payload.args || []));
  });

  // --- Tray ---
  // A real NSStatusItem in the menu bar.
  let nextTrayId = 1;
  const trays = new Map();

  class Tray extends EventEmitter {
    constructor(image) {
      super();
      this.id = nextTrayId++;
      this.destroyed = false;
      trays.set(this.id, this);
      channel.post('tray.create', { trayId: this.id, image: imagePath(image) });
    }
    setImage(image) { channel.post('tray.setImage', { trayId: this.id, image: imagePath(image) }); }
    setPressedImage(image) { this.setImage(image); }
    setToolTip(tooltip) {
      channel.post('tray.setToolTip', { trayId: this.id, tooltip: String(tooltip || '') });
    }
    setTitle(title) {
      channel.post('tray.setTitle', { trayId: this.id, title: String(title || '') });
    }
    getTitle() { return this.title || ''; }
    setContextMenu(menu) {
      this.contextMenu = menu;
      channel.post('tray.setContextMenu', { trayId: this.id, template: serializeMenu(menu) });
    }
    popUpContextMenu() { /* the status item shows its menu on click */ }
    closeContextMenu() {}
    setIgnoreDoubleClickEvents() {}
    getIgnoreDoubleClickEvents() { return false; }
    displayBalloon() { /* Windows-only in Electron */ }
    removeBalloon() {}
    focus() {}
    getBounds() { return { x: 0, y: 0, width: 22, height: 22 }; }
    isDestroyed() { return this.destroyed; }
    destroy() {
      this.destroyed = true;
      trays.delete(this.id);
      channel.post('tray.destroy', { trayId: this.id });
    }
  }

  // Accepts a path or a nativeImage, which is what apps pass interchangeably.
  function imagePath(image) {
    if (typeof image === 'string') return image;
    if (image && typeof image.getPath === 'function') return image.getPath();
    if (image && image.path) return image.path;
    return '';
  }

  channel.on('event:tray.click', ({ trayId }) => {
    const tray = trays.get(trayId);
    if (tray) tray.emit('click', {}, { x: 0, y: 0, width: 22, height: 22 });
  });

  // --- Menu ---
  // Menus are built two ways: from a template, and by constructing a Menu and
  // inserting items into it. Both have to work, and the item objects have to
  // stay live so click handlers and later mutation still apply.
  const clickHandlers = new Map();
  let nextMenuItemId = 1;

  class MenuItem {
    constructor(options = {}) {
      Object.assign(this, options);
      this.type = options.type || (options.submenu ? 'submenu' : 'normal');
      this.enabled = options.enabled !== false;
      this.visible = options.visible !== false;
      this.checked = !!options.checked;
      if (options.submenu && !(options.submenu instanceof Menu)) {
        this.submenu = Menu.buildFromTemplate(options.submenu);
      } else if (!options.submenu && options.role) {
        // A role that names a whole menu brings its own items.
        const standard = standardSubmenu(options.role);
        if (standard) {
          this.submenu = Menu.buildFromTemplate(standard);
          this.type = 'submenu';
        }
      }
    }
  }

  class Menu {
    constructor() { this.items = []; }
    append(item) { this.items.push(item instanceof MenuItem ? item : new MenuItem(item)); }
    insert(index, item) {
      this.items.splice(index, 0, item instanceof MenuItem ? item : new MenuItem(item));
    }
    getMenuItemById(id) {
      for (const item of this.items) {
        if (item.id === id) return item;
        if (item.submenu) {
          const found = item.submenu.getMenuItemById(id);
          if (found) return found;
        }
      }
      return null;
    }
    popup(options = {}) {
      channel.post('menu.popup', {
        windowId: options.window ? options.window.id : undefined,
        x: options.x, y: options.y,
        template: serializeMenu(this),
      });
      if (typeof options.callback === 'function') setImmediate(options.callback);
    }
    closePopup() { channel.post('menu.closePopup', {}); }
    static buildFromTemplate(template) {
      const menu = new Menu();
      for (const entry of template || []) {
        if (entry) menu.append(entry instanceof MenuItem ? entry : new MenuItem(entry));
      }
      return menu;
    }
    static setApplicationMenu(menu) {
      applicationMenuSetByApp = true;
      applyApplicationMenu(menu);
    }
    static getApplicationMenu() { return currentApplicationMenu; }
  }
  let currentApplicationMenu = null;
  let applicationMenuSetByApp = false;

  function applyApplicationMenu(menu) {
    clickHandlers.clear();
    nextMenuItemId = 1;
    currentApplicationMenu = menu || null;
    if (process.env.EH_DEBUG)
      console.error('[main] setApplicationMenu -> ' + JSON.stringify(serializeMenu(menu).map(i => i.label)));
    channel.post('menu.setApplicationMenu', { template: serializeMenu(menu) });
  }

  // The submenus Electron fills in for the roles that name a whole menu, so
  // that {role: 'editMenu'} carries its items rather than opening onto nothing.
  function standardSubmenu(role) {
    switch (String(role).toLowerCase()) {
      case 'appmenu': return [
        { role: 'about' }, { type: 'separator' },
        { role: 'services', submenu: [] }, { type: 'separator' },
        { role: 'hide' }, { role: 'hideOthers' }, { role: 'unhide' },
        { type: 'separator' }, { role: 'quit' },
      ];
      case 'filemenu': return [{ role: 'close' }];
      case 'editmenu': return [
        { role: 'undo' }, { role: 'redo' }, { type: 'separator' },
        { role: 'cut' }, { role: 'copy' }, { role: 'paste' },
        { role: 'pasteAndMatchStyle' }, { role: 'delete' }, { role: 'selectAll' },
        { type: 'separator' },
        { label: 'Speech', submenu: [{ role: 'startSpeaking' }, { role: 'stopSpeaking' }] },
      ];
      case 'viewmenu': return [
        { role: 'reload' }, { role: 'forceReload' }, { type: 'separator' },
        { role: 'resetZoom' }, { role: 'zoomIn' }, { role: 'zoomOut' },
        { type: 'separator' }, { role: 'togglefullscreen' },
      ];
      case 'windowmenu': return [
        { role: 'minimize' }, { role: 'zoom' }, { type: 'separator' }, { role: 'front' },
      ];
      default: return null;
    }
  }

  // AppKit delivers a command key to a menu item's key equivalent, so an app
  // that never sets a menu has no Cmd+C, Cmd+V or Cmd+A at all. Electron
  // installs this one on ready for exactly that reason, and so does this.
  function defaultMenuTemplate() {
    return [
      { label: ctx.appName || 'App', role: 'appMenu' },
      { label: 'Edit', role: 'editMenu' },
      { label: 'View', role: 'viewMenu' },
      { label: 'Window', role: 'windowMenu' },
    ];
  }

  app.whenReady().then(() => {
    if (applicationMenuSetByApp) return;
    applyApplicationMenu(Menu.buildFromTemplate(defaultMenuTemplate()));
  });

  // An item given only a role carries no label of its own, and an item with an
  // empty title is an empty row in the menu, so the standard wording is filled
  // in. An app that supplies its own label keeps it.
  const ROLE_LABELS = {
    about: 'About $APP', services: 'Services', hide: 'Hide $APP',
    hideothers: 'Hide Others', unhide: 'Show All', quit: 'Quit $APP',
    undo: 'Undo', redo: 'Redo', cut: 'Cut', copy: 'Copy', paste: 'Paste',
    pasteandmatchstyle: 'Paste and Match Style', delete: 'Delete',
    selectall: 'Select All', startspeaking: 'Start Speaking',
    stopspeaking: 'Stop Speaking', reload: 'Reload', forcereload: 'Force Reload',
    toggledevtools: 'Toggle Developer Tools', resetzoom: 'Actual Size',
    zoomin: 'Zoom In', zoomout: 'Zoom Out', togglefullscreen: 'Enter Full Screen',
    minimize: 'Minimize', zoom: 'Zoom', close: 'Close Window',
    front: 'Bring All to Front',
  };

  function roleLabel(role) {
    const label = ROLE_LABELS[String(role || '').toLowerCase()];
    return label ? label.replace('$APP', ctx.appName || 'App') : '';
  }

  // Each item gets a wire id so the host can report which one was chosen.
  function serializeMenu(menu) {
    if (!menu || !Array.isArray(menu.items)) return [];
    return menu.items.map((item) => {
      const wireId = nextMenuItemId++;
      if (typeof item.click === 'function') clickHandlers.set(wireId, item);
      const ownLabel = (typeof item.label === 'string' && item.label) ? item.label : '';
      return {
        wireId,
        label: ownLabel || roleLabel(item.role),
        // The host renames an item it worded itself as the state it names
        // changes, which is how "Enter Full Screen" becomes "Exit Full Screen".
        roleLabel: !ownLabel || undefined,
        type: item.type || 'normal',
        role: typeof item.role === 'string' ? item.role : undefined,
        accelerator: typeof item.accelerator === 'string' ? item.accelerator : undefined,
        enabled: item.enabled !== false,
        visible: item.visible !== false,
        checked: !!item.checked,
        submenu: item.submenu ? serializeMenu(item.submenu) : undefined,
      };
    }).filter((item) => item.visible);
  }

  // BroadcastChannel does not exist in this engine, and its whole point is
  // cross-window delivery, so the main process relays between renderers.
  ipcMain.on('__electron_broadcast', (event, payload) => {
    if (!payload || !payload.name) return;
    for (const window of BrowserWindow.getAllWindows()) {
      if (window.webContents === event.sender) continue;
      window.webContents.send('__electron_broadcast_in', payload);
    }
  });

  channel.on('event:menu.click', (payload) => {
    const item = clickHandlers.get(payload.wireId);
    if (!item || typeof item.click !== 'function') return;
    const focused = BrowserWindow.getFocusedWindow();
    try { item.click(item, focused, {}); }
    catch (err) { console.error('[main] menu click handler threw:', err && err.stack || err); }
  });

  // --- crash reporting ---
  // Crashes are written to the app's crash directory, and uploaded if the app
  // configured a submit URL. Both the Node side and the host report here.
  const crashParameters = new Map();
  let crashOptions = null;

  function crashDirectory() {
    const directory = app.getPath('crashDumps');
    try { require('fs').mkdirSync(directory, { recursive: true }); } catch (err) { /* best effort */ }
    return directory;
  }

  function writeCrashReport(kind, detail) {
    const fs = require('fs');
    const report = {
      id: `${Date.now()}-${Math.round(Math.random() * 1e6)}`,
      date: new Date().toISOString(),
      process: kind,
      detail: String(detail || ''),
      version: env.appVersion,
      parameters: Object.fromEntries(crashParameters),
    };
    const file = `${crashDirectory()}/${report.id}.json`;
    try { fs.writeFileSync(file, JSON.stringify(report, null, 2)); } catch (err) { return null; }
    if (crashOptions && crashOptions.submitURL && crashOptions.uploadToServer !== false) {
      try {
        const request = electron.net.request({ method: 'POST', url: crashOptions.submitURL });
        request.setHeader('Content-Type', 'application/json');
        request.on('error', () => {});
        request.end(JSON.stringify(report));
        report.uploaded = true;
      } catch (err) { /* keep the local copy regardless */ }
    }
    return report;
  }

  const crashReporter = {
    start(options = {}) {
      crashOptions = options;
      for (const [key, value] of Object.entries(options.extra || {}))
        crashParameters.set(key, String(value));
      process.on('uncaughtException', (err) => writeCrashReport('browser', err && err.stack));
      process.on('unhandledRejection', (reason) =>
        writeCrashReport('browser', reason && (reason.stack || reason)));
      channel.on('event:app.nativeCrash', ({ detail }) => writeCrashReport('native', detail));
    },
    getLastCrashReport() {
      const reports = crashReporter.getUploadedReports();
      return reports.length ? reports[0] : null;
    },
    getUploadedReports() {
      const fs = require('fs');
      try {
        return fs.readdirSync(crashDirectory())
          .filter((name) => name.endsWith('.json'))
          .map((name) => {
            const parsed = JSON.parse(fs.readFileSync(`${crashDirectory()}/${name}`, 'utf8'));
            return { id: parsed.id, date: new Date(parsed.date) };
          })
          .sort((a, b) => b.date - a.date);
      } catch (err) { return []; }
    },
    getCrashesDirectory: () => crashDirectory(),
    addExtraParameter: (key, value) => crashParameters.set(String(key), String(value)),
    removeExtraParameter: (key) => crashParameters.delete(String(key)),
    getParameters: () => Object.fromEntries(crashParameters),
    setUploadToServer: (upload) => { if (crashOptions) crashOptions.uploadToServer = !!upload; },
    getUploadToServer: () => !!(crashOptions && crashOptions.uploadToServer !== false),
  };

  // --- power ---
  // Sleep, wake and screen lock come from NSWorkspace and the distributed
  // notification centre; idle time and battery state from IOKit.
  const powerMonitor = Object.assign(new EventEmitter(), {
    getSystemIdleTime: () => channel.callSync('power.getSystemIdleTime', {}) || 0,
    getSystemIdleState(threshold) {
      const idle = powerMonitor.getSystemIdleTime();
      if (powerMonitor.screenLocked) return 'locked';
      return idle >= (threshold || 0) ? 'idle' : 'active';
    },
    isOnBatteryPower: () => !!channel.callSync('power.isOnBatteryPower', {}),
    getCurrentThermalState: () => channel.callSync('power.getThermalState', {}) || 'unknown',
    screenLocked: false,
  });
  powerMonitor.setMaxListeners(0);
  // Defined after construction: Object.assign reads getters, which would
  // evaluate this before powerMonitor exists.
  Object.defineProperty(powerMonitor, 'onBatteryPower', {
    get: () => powerMonitor.isOnBatteryPower(),
    enumerable: true,
  });

  channel.on('event:power.event', ({ event }) => {
    if (event === 'lock-screen') powerMonitor.screenLocked = true;
    if (event === 'unlock-screen') powerMonitor.screenLocked = false;
    powerMonitor.emit(event);
  });

  const powerSaveBlocker = {
    started: new Set(),
    start(type) {
      const id = channel.callSync('power.startBlocker', { type: String(type) });
      if (typeof id === 'number' && id >= 0) powerSaveBlocker.started.add(id);
      return typeof id === 'number' ? id : -1;
    },
    stop(id) {
      channel.callSync('power.stopBlocker', { blockerId: id });
      return powerSaveBlocker.started.delete(id);
    },
    isStarted: (id) => powerSaveBlocker.started.has(id),
  };

  // --- system preferences ---
  let nextSubscriptionId = 1;
  const notificationSubscriptions = new Map();

  const systemPreferences = Object.assign(new EventEmitter(), {
    getUserDefault: (key, type) =>
      channel.callSync('systemPreferences.getUserDefault', { key: String(key), type }),
    setUserDefault: (key, type, value) =>
      channel.callSync('systemPreferences.setUserDefault', { key: String(key), value }),
    removeUserDefault: (key) =>
      channel.callSync('systemPreferences.removeUserDefault', { key: String(key) }),
    getAccentColor: () => channel.callSync('systemPreferences.getAccentColor', {}) || '007affff',
    getColor: (name) => channel.callSync('systemPreferences.getColor', { name: String(name) }) || '#000000',
    getSystemColor: (name) => systemPreferences.getColor(name),
    // This OS predates the system-wide dark appearance.
    isDarkMode: () => false,
    isInvertedColorScheme: () => false,
    isHighContrastColorScheme: () => false,
    getEffectiveAppearance: () => 'light',
    getAppLevelAppearance: () => 'light',
    setAppLevelAppearance: () => {},
    canPromptTouchID: () => false,
    promptTouchID: () => Promise.reject(new Error('Touch ID is not available')),
    isTrustedAccessibilityClient: () => true,
    // Camera and microphone access is unrestricted on this OS.
    getMediaAccessStatus: () => 'granted',
    askForMediaAccess: () => Promise.resolve(true),
    isSwipeTrackingFromScrollEventsEnabled: () => true,
    getAnimationSettings: () => ({
      shouldRenderRichAnimation: true,
      scrollAnimationsEnabledBySystem: true,
      prefersReducedMotion: false,
    }),
    subscribeNotification(name, callback) {
      const id = nextSubscriptionId++;
      notificationSubscriptions.set(id, { name, callback });
      channel.callSync('systemPreferences.subscribeNotification',
        { name: String(name || ''), subscriptionId: id });
      return id;
    },
    subscribeLocalNotification(name, callback) {
      return systemPreferences.subscribeNotification(name, callback);
    },
    subscribeWorkspaceNotification(name, callback) {
      return systemPreferences.subscribeNotification(name, callback);
    },
    unsubscribeNotification: (id) => notificationSubscriptions.delete(id),
    unsubscribeLocalNotification: (id) => notificationSubscriptions.delete(id),
    unsubscribeWorkspaceNotification: (id) => notificationSubscriptions.delete(id),
    postNotification: () => {},
    postLocalNotification: () => {},
    postWorkspaceNotification: () => {},
    registerDefaults: () => {},
  });
  systemPreferences.setMaxListeners(0);

  channel.on('event:systemPreferences.notification', ({ name, object }) => {
    for (const { name: subscribed, callback } of notificationSubscriptions.values()) {
      if (subscribed !== name || typeof callback !== 'function') continue;
      try { callback(name, {}, object); }
      catch (err) { console.error('[main] notification handler threw:', err && err.message); }
    }
  });

  // --- global shortcuts ---
  // Registered as Carbon hot keys, so they fire while other apps are frontmost.
  const shortcuts = new Map();       // id -> {accelerator, callback}
  let nextShortcutId = 1;

  const globalShortcut = {
    // The host knows which keys it can actually bind and whether the system
    // already has the combination, so its answer is the one reported back.
    register(accelerator, callback) {
      const id = nextShortcutId++;
      shortcuts.set(id, { accelerator, callback });
      const ok = !!channel.callSync('globalShortcut.register', { shortcutId: id, accelerator });
      if (!ok) shortcuts.delete(id);
      return ok;
    },
    registerAll(accelerators, callback) {
      for (const accelerator of accelerators || []) globalShortcut.register(accelerator, callback);
    },
    isRegistered(accelerator) {
      for (const entry of shortcuts.values()) if (entry.accelerator === accelerator) return true;
      return false;
    },
    unregister(accelerator) {
      for (const [id, entry] of shortcuts) {
        if (entry.accelerator !== accelerator) continue;
        shortcuts.delete(id);
        channel.post('globalShortcut.unregister', { shortcutId: id });
      }
    },
    unregisterAll() {
      shortcuts.clear();
      channel.post('globalShortcut.unregisterAll', {});
    },
  };

  channel.on('event:globalShortcut.pressed', ({ shortcutId }) => {
    const entry = shortcuts.get(shortcutId);
    if (!entry || typeof entry.callback !== 'function') return;
    try { entry.callback(); }
    catch (err) { console.error('[main] global shortcut handler threw:', err && err.stack); }
  });

  // --- dialog ---

  // A dialog stays up until the user answers it, so the synchronous variants
  // are given a deadline long enough to mean "however long that takes".
  const DIALOG_TIMEOUT = 24 * 60 * 60 * 1000;

  // Electron's dialogs take an optional parent window as the first argument;
  // with one the dialog is a sheet on that window, without one it is free
  // floating.
  const dialogArgs = (window, options) => {
    const parent = options === undefined ? null : window;
    const opts = (options === undefined ? window : options) || {};
    return {
      ...(parent && typeof parent.id === 'number' ? { windowId: parent.id } : {}),
      ...opts,
    };
  };

  // An icon arrives either as a nativeImage or as a path to one.
  const dialogIcon = (icon) => {
    if (!icon) return undefined;
    if (typeof icon === 'string') return { path: icon };
    if (typeof icon.toPNG === 'function') return { png: icon.toPNG().toString('base64') };
    return undefined;
  };

  const messageBoxPayload = (window, options) => {
    const args = dialogArgs(window, options);
    return {
      windowId: args.windowId,
      message: String(args.message || ''),
      detail: args.detail === undefined ? undefined : String(args.detail),
      type: args.type || 'none',
      buttons: args.buttons && args.buttons.length ? args.buttons.map(String) : ['OK'],
      defaultId: typeof args.defaultId === 'number' ? args.defaultId : 0,
      cancelId: typeof args.cancelId === 'number' ? args.cancelId
        : (args.buttons || []).findIndex((label) => /^(cancel|no)$/i.test(String(label))),
      checkboxLabel: args.checkboxLabel,
      checkboxChecked: !!args.checkboxChecked,
      icon: dialogIcon(args.icon),
    };
  };

  const filePayload = (window, options) => {
    const args = dialogArgs(window, options);
    return {
      windowId: args.windowId,
      title: args.title,
      message: args.message,
      buttonLabel: args.buttonLabel,
      defaultPath: args.defaultPath,
      nameFieldLabel: args.nameFieldLabel,
      showsTagField: args.showsTagField,
      filters: args.filters || [],
      properties: args.properties || [],
    };
  };

  const dialog = {
    showMessageBox: (window, options) =>
      channel.call('dialog.showMessageBox', messageBoxPayload(window, options))
        .then((result) => result || { response: 0, checkboxChecked: false }),
    showMessageBoxSync: (window, options) => {
      const result = channel.callSync(
        'dialog.showMessageBox', messageBoxPayload(window, options), DIALOG_TIMEOUT);
      return result ? result.response : 0;
    },
    showOpenDialog: (window, options) =>
      channel.call('dialog.showOpenDialog', filePayload(window, options))
        .then((result) => result || { canceled: true, filePaths: [] }),
    showOpenDialogSync: (window, options) => {
      const result = channel.callSync(
        'dialog.showOpenDialog', filePayload(window, options), DIALOG_TIMEOUT);
      return !result || result.canceled ? undefined : result.filePaths;
    },
    showSaveDialog: (window, options) =>
      channel.call('dialog.showSaveDialog', filePayload(window, options))
        .then((result) => result || { canceled: true, filePath: '' }),
    showSaveDialogSync: (window, options) => {
      const result = channel.callSync(
        'dialog.showSaveDialog', filePayload(window, options), DIALOG_TIMEOUT);
      return !result || result.canceled ? undefined : result.filePath;
    },
    showErrorBox: (title, content) => {
      channel.callSync('dialog.showMessageBox', {
        type: 'error', message: String(title), detail: String(content), buttons: ['OK'],
        defaultId: 0, cancelId: -1,
      }, DIALOG_TIMEOUT);
    },
    showCertificateTrustDialog: (window, options) => {
      const args = dialogArgs(window, options);
      return channel.call('dialog.showCertificateTrustDialog', {
        windowId: args.windowId,
        certificate: (args.certificate && args.certificate.data) || '',
        message: args.message ? String(args.message) : '',
      }).then(() => undefined);
    },
  };

  // The one net module, shared by the app and by anything here that makes a
  // request of its own.
  const net = createNet(channel, (entry) => {
    if (netLogState.path) netLogState.entries.push(entry);
  });

  // What contentTracing collects while it is recording.
  const traceState = { recording: false, events: [], startedAt: 0 };
  channel.on('trace', (entry) => {
    if (!traceState.recording) return;
    traceState.events.push({
      name: entry.name, cat: entry.category, ph: entry.phase || 'X',
      ts: (entry.timestamp - traceState.startedAt) * 1000,
      dur: (entry.duration || 0) * 1000,
      pid: process.pid, tid: 1,
      args: entry.args || {},
    });
  });

  // --- ShareMenu ---

  // The system share sheet, shown from the window the app names.
  class ShareMenu {
    constructor(sharingItem = {}) { this.sharingItem = sharingItem; }
    popup(options = {}) {
      const item = this.sharingItem || {};
      channel.post('share.showPicker', {
        windowId: options.window ? options.window.id : undefined,
        x: options.x, y: options.y,
        texts: item.texts || [],
        urls: item.urls || [],
        filePaths: item.filePaths || [],
      });
    }
    closePopup() {}
  }

  // --- webFrameMain ---

  const webFrameMain = {
    // A converted app runs its pages one frame deep, so the frame being asked
    // for is the main frame of whichever page has that id.
    fromId: (processId, routingId) => {
      for (const window of BrowserWindow.getAllWindows()) {
        const frame = window.webContents.mainFrame;
        if (frame.processId === processId && frame.routingId === routingId) return frame;
      }
      return null;
    },
  };

  // --- autoUpdater ---

  // The feed really is checked, but an update published for the app's own
  // Electron build cannot run on this system: installing one would replace the
  // converted bundle with a binary that will not start. So a newer version is
  // reported as no update, with the version that was skipped logged.
  const autoUpdater = Object.assign(new EventEmitter(), {
    setFeedURL(options) {
      autoUpdater.feedURL = typeof options === 'string' ? options : (options && options.url) || '';
      autoUpdater.feedHeaders = (options && options.headers) || {};
    },
    getFeedURL: () => autoUpdater.feedURL || '',
    checkForUpdates() {
      if (!autoUpdater.feedURL) {
        setImmediate(() => autoUpdater.emit('error', new Error('no feed URL has been set')));
        return;
      }
      autoUpdater.emit('checking-for-update');
      const request = net.request({ method: 'GET', url: autoUpdater.feedURL });
      for (const name of Object.keys(autoUpdater.feedHeaders || {}))
        request.setHeader(name, autoUpdater.feedHeaders[name]);
      let body = '';
      request.on('response', (response) => {
        response.on('data', (chunk) => { body += chunk.toString(); });
        response.on('end', () => {
          if (response.statusCode === 204) {
            autoUpdater.emit('update-not-available');
            return;
          }
          let feed = null;
          try { feed = JSON.parse(body); } catch (err) { /* not a Squirrel feed */ }
          const version = feed && (feed.name || feed.version);
          if (version && version !== ctx.appVersion) {
            console.error(`[main] update ${version} is available but cannot be installed over ` +
              'a converted app, so it is being skipped');
          }
          autoUpdater.emit('update-not-available');
        });
      });
      request.on('error', (err) => autoUpdater.emit('error', err));
      request.end();
    },
    quitAndInstall() {
      // Nothing was staged, so this is the quit half on its own.
      app.quit();
    },
  });

  // --- contentTracing ---

  // Records what the app actually does across the bridge, written in the trace
  // format the Chrome tracing viewer reads.
  const contentTracing = {
    getCategories: () => Promise.resolve(['ipc', 'navigation', 'devtools.timeline']),
    startRecording(options) {
      traceState.events = [];
      traceState.recording = true;
      traceState.startedAt = Date.now();
      return Promise.resolve();
    },
    stopRecording(resultPath) {
      traceState.recording = false;
      const target = resultPath ||
        path.join(os.tmpdir(), `trace-${Date.now()}.json`);
      try {
        require('fs').writeFileSync(target, JSON.stringify({
          traceEvents: traceState.events,
          displayTimeUnit: 'ms',
        }));
      } catch (err) { return Promise.reject(err); }
      traceState.events = [];
      return Promise.resolve(target);
    },
    getTraceBufferUsage: () => Promise.resolve({ value: traceState.events.length, percentage: 0 }),
  };

  // --- inAppPurchase ---

  // Purchases run through the Mac App Store, which a converted bundle is not
  // distributed by, so the store reports it cannot take payments.
  const inAppPurchase = Object.assign(new EventEmitter(), {
    canMakePayments: () => !!channel.callSync('storeKit.canMakePayments', {}),
    getReceiptURL: () => channel.callSync('storeKit.getReceiptURL', {}) || '',
    purchaseProduct: () => Promise.resolve(false),
    getProducts: () => Promise.resolve([]),
    finishAllTransactions: () => {},
    finishTransactionByDate: () => {},
  });

  // --- shell / clipboard / screen ---
  const shell = {
    openExternal: (url) => channel.call('shell.openExternal', { url: String(url) }).then(() => {}),
    openPath: (path) => channel.call('shell.openPath', { path: String(path) })
      .then((error) => error || ''),
    showItemInFolder: (path) => channel.post('shell.showItemInFolder', { path: String(path) }),
    beep: () => channel.post('shell.beep', {}),
    trashItem: (path) => channel.call('shell.trashItem', { path: String(path) })
      .then((ok) => { if (!ok) throw new Error(`could not move ${path} to the trash`); }),
    // Shortcut links are a Windows concept; Electron throws on macOS too.
    writeShortcutLink() { throw new Error('shortcut links are only available on Windows'); },
    readShortcutLink() { throw new Error('shortcut links are only available on Windows'); },
  };

  const nativeImage = createNativeImage(channel);
  ctx.nativeImage = nativeImage;
  ctx.serializeMenu = (menu) => serializeMenu(menu);

  // The whole clipboard, on NSPasteboard. Every read is synchronous because
  // Electron's is.
  const clipboard = {
    readText: (type) => channel.callSync('clipboard.read', { what: 'text', pasteboard: type }) || '',
    writeText: (text, type) =>
      channel.callSync('clipboard.write', { data: { text: String(text) }, pasteboard: type }),
    readHTML: (type) => channel.callSync('clipboard.read', { what: 'html', pasteboard: type }) || '',
    writeHTML: (markup, type) =>
      channel.callSync('clipboard.write', { data: { html: String(markup) }, pasteboard: type }),
    readRTF: (type) => {
      const encoded = channel.callSync('clipboard.read', { what: 'rtf', pasteboard: type });
      return encoded ? Buffer.from(encoded, 'base64').toString('utf8') : '';
    },
    writeRTF: (text, type) => channel.callSync('clipboard.write', {
      data: { rtf: Buffer.from(String(text), 'utf8').toString('base64') }, pasteboard: type }),
    readImage: (type) => {
      const encoded = channel.callSync('clipboard.read', { what: 'image', pasteboard: type });
      return nativeImage.createFromBuffer(encoded ? Buffer.from(encoded, 'base64') : Buffer.alloc(0));
    },
    writeImage: (image, type) => channel.callSync('clipboard.write', {
      data: { image: image && image.toPNG ? image.toPNG().toString('base64') : '' },
      pasteboard: type }),
    readBookmark: (type) =>
      channel.callSync('clipboard.read', { what: 'bookmark', pasteboard: type }) || { title: '', url: '' },
    writeBookmark: (title, url, type) =>
      channel.callSync('clipboard.write', { data: { bookmark: String(url) }, pasteboard: type }),
    readFindText: () => channel.callSync('clipboard.read', { what: 'text', pasteboard: 'find' }) || '',
    writeFindText: (text) =>
      channel.callSync('clipboard.write', { data: { text: String(text) }, pasteboard: 'find' }),
    read: (format) =>
      channel.callSync('clipboard.read', { what: 'custom', format: String(format) }) || '',
    readBuffer: (format) => Buffer.from(
      channel.callSync('clipboard.read', { what: 'custom', format: String(format) }) || '', 'utf8'),
    writeBuffer: (format, buffer, type) => channel.callSync('clipboard.write', {
      data: { custom: { [String(format)]: Buffer.from(buffer).toString('utf8') } }, pasteboard: type }),
    write: (data, type) => channel.callSync('clipboard.write', {
      data: {
        text: data.text, html: data.html,
        bookmark: data.bookmark,
        image: data.image && data.image.toPNG ? data.image.toPNG().toString('base64') : undefined,
        rtf: data.rtf ? Buffer.from(String(data.rtf), 'utf8').toString('base64') : undefined,
      }, pasteboard: type }),
    clear: (type) => channel.callSync('clipboard.clear', { pasteboard: type }),
    availableFormats: (type) =>
      channel.callSync('clipboard.read', { what: 'formats', pasteboard: type }) || [],
    has: (format, type) =>
      !!channel.callSync('clipboard.has', { format: String(format), pasteboard: type }),
  };

  // Live display information from NSScreen, with the geometry converted to the
  // top-left origin Electron reports.
  const screen = Object.assign(new EventEmitter(), {
    getAllDisplays() { return readDisplays().displays; },
    getPrimaryDisplay() {
      const { displays, primaryId } = readDisplays();
      return displays.find((d) => d.id === primaryId) || displays[0] || emptyDisplay();
    },
    getCursorScreenPoint() {
      return channel.callSync('screen.getCursorScreenPoint', {}) || { x: 0, y: 0 };
    },
    getDisplayNearestPoint(point) {
      const displays = readDisplays().displays;
      let best = displays[0] || emptyDisplay();
      let bestDistance = Infinity;
      for (const display of displays) {
        const { x, y, width, height } = display.bounds;
        const dx = Math.max(x - point.x, 0, point.x - (x + width));
        const dy = Math.max(y - point.y, 0, point.y - (y + height));
        const distance = dx * dx + dy * dy;
        if (distance < bestDistance) { bestDistance = distance; best = display; }
      }
      return best;
    },
    getDisplayMatching(rect) {
      // The display covering the largest part of the rectangle, as Electron does.
      const displays = readDisplays().displays;
      let best = displays[0] || emptyDisplay();
      let bestArea = -1;
      for (const display of displays) {
        const b = display.bounds;
        const overlapWidth = Math.max(0, Math.min(b.x + b.width, rect.x + rect.width) - Math.max(b.x, rect.x));
        const overlapHeight = Math.max(0, Math.min(b.y + b.height, rect.y + rect.height) - Math.max(b.y, rect.y));
        const area = overlapWidth * overlapHeight;
        if (area > bestArea) { bestArea = area; best = display; }
      }
      return best;
    },
    // macOS works in points throughout, so these are identities.
    screenToDipPoint: (point) => ({ ...point }),
    dipToScreenPoint: (point) => ({ ...point }),
    screenToDipRect: (window, rect) => ({ ...rect }),
    dipToScreenRect: (window, rect) => ({ ...rect }),
  });
  screen.setMaxListeners(0);

  function emptyDisplay() {
    return { id: 0, label: '', bounds: { x: 0, y: 0, width: 0, height: 0 },
             workArea: { x: 0, y: 0, width: 0, height: 0 },
             size: { width: 0, height: 0 }, workAreaSize: { width: 0, height: 0 },
             scaleFactor: 1, rotation: 0, internal: false, touchSupport: 'unavailable',
             accelerometerSupport: 'unknown', colorSpace: 'srgb', colorDepth: 24,
             depthPerComponent: 8, monochrome: false, detected: true, displayFrequency: 60 };
  }

  let displayCache = null;
  function readDisplays() {
    if (!displayCache) displayCache = channel.callSync('screen.getDisplays', {}) || { displays: [] };
    return displayCache;
  }

  channel.on('event:screen.changed', ({ displays }) => {
    const previous = displayCache ? displayCache.displays : [];
    displayCache = { displays, primaryId: displays[0] && displays[0].id };
    const byId = (list) => new Map(list.map((d) => [d.id, d]));
    const before = byId(previous), after = byId(displays);
    for (const [id, display] of after) {
      if (!before.has(id)) screen.emit('display-added', {}, display);
      else if (JSON.stringify(before.get(id)) !== JSON.stringify(display))
        screen.emit('display-metrics-changed', {}, display, ['bounds', 'workArea', 'scaleFactor']);
    }
    for (const [id, display] of before) {
      if (!after.has(id)) screen.emit('display-removed', {}, display);
    }
  });

  // --- remaining surface, stubbed but recorded ---
  const nativeTheme = Object.assign(new EventEmitter(), {
    shouldUseDarkColors: false, themeSource: 'system',
    shouldUseHighContrastColors: false, shouldUseInvertedColorScheme: false,
  });

  // Delivered through NSUserNotificationCenter.
  let nextNotificationId = 1;
  const liveNotifications = new Map();

  class Notification extends EventEmitter {
    constructor(options = {}) {
      super();
      this.id = nextNotificationId++;
      this.title = options.title || '';
      this.subtitle = options.subtitle || '';
      this.body = options.body || '';
      this.silent = !!options.silent;
      this.hasReply = !!options.hasReply;
      this.replyPlaceholder = options.replyPlaceholder || '';
      this.actions = options.actions || [];
      this.closeButtonText = options.closeButtonText || '';
      this.urgency = options.urgency || 'normal';
      this.timeoutType = options.timeoutType || 'default';
    }
    show() {
      liveNotifications.set(this.id, this);
      channel.post('notification.show', {
        notificationId: this.id, title: this.title, subtitle: this.subtitle,
        body: this.body, silent: this.silent, hasReply: this.hasReply,
        replyPlaceholder: this.replyPlaceholder,
        actions: this.actions.map((a) => ({ type: a.type || 'button', text: a.text || '' })),
      });
      this.emit('show', {});
    }
    close() {
      channel.post('notification.close', { notificationId: this.id });
      liveNotifications.delete(this.id);
      this.emit('close', {});
    }
    static isSupported() { return true; }
  }

  channel.on('event:notification.click', ({ notificationId }) => {
    const notification = liveNotifications.get(notificationId);
    if (notification) notification.emit('click', {});
  });
  channel.on('event:notification.reply', ({ notificationId, reply }) => {
    const notification = liveNotifications.get(notificationId);
    if (notification) notification.emit('reply', {}, reply);
  });
  channel.on('event:notification.action', ({ notificationId }) => {
    const notification = liveNotifications.get(notificationId);
    if (notification) notification.emit('action', {}, 0);
  });

  const electron = {
    app,
    net,
    BrowserWindow,
    BrowserView,
    WebContentsView,
    // The window base class the view APIs are built on; a BrowserWindow is one
    // with a page of its own already inside it.
    BaseWindow: BrowserWindow,
    View: WebContentsView,
    ipcMain,
    Menu,
    MenuItem,
    dialog,
    shell,
    clipboard,
    screen,
    nativeTheme,
    nativeImage,
    Notification,
    session: {
      defaultSession: guardedSession,
      // Electron returns a distinct Session per partition, and apps compare
      // identity against defaultSession to decide how much to trust a message.
      // Handing back one shared object collapses that distinction.
      fromPartition: (partition) => {
        if (!partition) return guardedSession;
        if (!partitionSessions.has(partition)) {
          partitionSessions.set(partition, compat.guard(`session(${partition})`,
            Object.create(defaultSession)));
        }
        return partitionSessions.get(partition);
      },
      fromPath: (path) => electron.session.fromPartition(`path:${path}`),
    },
    protocol: protocolModule,
    powerMonitor,
    powerSaveBlocker,
    globalShortcut,
    systemPreferences,
    // AES-256 with a key held in the login keychain.
    safeStorage: {
      isEncryptionAvailable: () => !!channel.callSync('safeStorage.isAvailable', {}),
      getSelectedStorageBackend: () => 'keychain_access',
      setUsePlainTextEncryption: () => {},
      encryptString(text) {
        const encoded = channel.callSync('safeStorage.encrypt', { text: String(text) });
        if (!encoded) throw new Error('encryption is not available');
        return Buffer.from(encoded, 'base64');
      },
      decryptString(buffer) {
        const text = channel.callSync('safeStorage.decrypt',
          { data: Buffer.from(buffer).toString('base64') });
        if (text === null || text === undefined) throw new Error('the value could not be decrypted');
        return text;
      },
    },
    autoUpdater,
    crashReporter,
    Tray,
    TouchBar,
    ShareMenu,
    webFrameMain,
    utilityProcess,
    MessageChannelMain,
    MessagePortMain,
    contentTracing,
    desktopCapturer: {
      getSources: (options) => {
        const opts = options || {};
        const thumbnail = opts.thumbnailSize || { width: 150, height: 150 };
        return channel.call('desktop.getSources', {
          types: opts.types || ['screen'],
          thumbnailWidth: thumbnail.width,
          thumbnailHeight: thumbnail.height,
        }).then((result) => (result && result.sources ? result.sources : []).map((source) => ({
          id: source.id,
          name: source.name,
          display_id: source.display_id,
          thumbnail: nativeImage.createFromBuffer(Buffer.from(source.thumbnail || '', 'base64')),
          appIcon: source.appIcon
            ? nativeImage.createFromBuffer(Buffer.from(source.appIcon, 'base64'))
            : null,
        })));
      },
      // Capturing a source at full size, which is what a page would otherwise
      // get from a media stream.
      capture: (sourceId) => channel.call('desktop.capture', { sourceId })
        .then((result) => nativeImage.createFromBuffer(
          Buffer.from((result && result.png) || '', 'base64'))),
    },
    inAppPurchase,
    webContents: {
      getAllWebContents: () => BrowserWindow.getAllWindows().map((w) => w.webContents),
      fromId: (id) => { const w = BrowserWindow.fromId(id); return w ? w.webContents : null; },
      getFocusedWebContents: () => {
        const w = BrowserWindow.getFocusedWindow();
        return w ? w.webContents : null;
      },
    },
  };

  if (process.env.EH_TRACE) traceModules(electron);
  return electron;
}

// Logs calls into the shim's module-level functions, which is how a silent
// startup stall is narrowed down to its last successful API call.
function traceModules(electron) {
  for (const moduleName of ['app', 'screen', 'dialog', 'shell', 'clipboard', 'Menu', 'net']) {
    const target = electron[moduleName];
    if (!target) continue;
    for (const key of Object.keys(target)) {
      const original = target[key];
      if (typeof original !== 'function') continue;
      try {
        target[key] = function (...args) {
          console.error(`[trace] ${moduleName}.${key}()`);
          return original.apply(this, args);
        };
      } catch (err) { /* frozen members stay as they are */ }
    }
  }
}

module.exports = { build };
