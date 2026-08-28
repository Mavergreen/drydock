'use strict';
const { EventEmitter } = require('events');
const path = require('path');
const fs = require('fs');
const compat = require('../compat');

function ensureDir(dir) {
  try { fs.mkdirSync(dir, { recursive: true }); } catch (err) { /* best effort */ }
  return dir;
}

function createApp(ctx) {
  const app = new EventEmitter();
  app.setMaxListeners(0);

  const overrides = Object.create(null);
  let aboutPanelOptions = {};
  let dockBadge = '';
  let dockMenu = null;
  const switches = new Map();
  // The system locale changes rarely, so it is fetched once and kept.
  let cachedLocale = null;
  const localeInfo = () => {
    if (!cachedLocale) {
      const info = ctx.channel.callSync('app.getLocale', {}) || {};
      cachedLocale = {
        locale: info.locale || 'en-US',
        countryCode: info.countryCode || 'US',
      };
    }
    return cachedLocale;
  };
  const commandLineArguments = [];
  let appPath = ctx.appPath;
  let name = ctx.appName;
  let readyResolved = false;
  let readyResolve;
  const readyPromise = new Promise((resolve) => { readyResolve = resolve; });

  ctx.channel.on('event:app.ready', () => {
    if (readyResolved) return;
    readyResolved = true;
    readyResolve();
    app.emit('ready', {}, {});
  });
  ctx.channel.on('event:app.beforeQuit', () => app.emit('before-quit', {}));
  // Electron delivers custom-scheme launches through open-url; apps use it to
  // complete a browser-based sign-in handoff.
  ctx.channel.on('event:app.openUrl', ({ url }) => {
    const event = { preventDefault: () => {} };
    app.emit('open-url', event, url);
  });

  Object.assign(app, {
    whenReady: () => readyPromise,
    isReady: () => readyResolved,
    quit: () => ctx.channel.post('app.quit', {}),
    exit: (code = 0) => { ctx.channel.post('app.quit', {}); process.exit(code); },
    // Starts the bundle again once this process has gone; the app still has
    // to quit itself, as it does anywhere else.
    relaunch: () => ctx.channel.post('app.relaunch', {}),
    focus: () => ctx.channel.post('app.focus', {}),
    hide: () => ctx.channel.post('app.hide', {}),
    getName: () => name,
    setName: (value) => { name = value; },
    getVersion: () => ctx.appVersion,
    getAppPath: () => appPath,
    setAppPath: (value) => { appPath = value; },
    // Electron creates these on demand; apps assume the directory exists.
    getPath: (which) => {
      if (overrides[which]) return ensureDir(overrides[which]);
      const managed = {
        userData: path.join(ctx.userDataRoot, name),
        sessionData: path.join(ctx.userDataRoot, name),
        logs: path.join(ctx.userDataRoot, name, 'logs'),
        crashDumps: path.join(ctx.userDataRoot, name, 'crashes'),
      };
      if (managed[which]) return ensureDir(managed[which]);
      const known = ctx.paths[which];
      if (known) return known;
      compat.record('app.getPath', which);
      return ensureDir(path.join(ctx.userDataRoot, name));
    },
    setPath: (which, value) => {
      if (typeof which !== 'string' || typeof value !== 'string') {
        throw new TypeError('setPath requires a name and a path');
      }
      overrides[which] = value;
    },
    // Apps call this before configuring their logger; throwing here leaves the
    // logger with no transports and the app silently undiagnosable.
    setAppLogsPath: (value) => {
      overrides.logs = value || path.join(ctx.userDataRoot, name, 'logs');
      ensureDir(overrides.logs);
    },
    userAgentFallback: process.env.EH_DEFAULT_UA || '',
    getLocale: () => localeInfo().locale,
    getSystemLocale: () => localeInfo().locale,
    getLocaleCountryCode: () => localeInfo().countryCode,
    getPreferredSystemLanguages: () => [localeInfo().locale],
    getSystemVersion: () => process.getSystemVersion(),
    isAccessibilitySupportEnabled: () =>
      !!(ctx.channel.callSync('app.getAccessibility', {}) || {}).enabled,
    // The setting belongs to the system, so an app asking for it has nothing
    // of its own to turn on.
    setAccessibilitySupportEnabled: () => {},
    isPackaged: true,
    // A converted app is a single process, so the lock is always available.
    requestSingleInstanceLock: () => true,
    hasSingleInstanceLock: () => true,
    releaseSingleInstanceLock: () => {},
    setAsDefaultProtocolClient: (scheme) => {
      ctx.channel.post('app.setAsDefaultProtocolClient', { scheme: String(scheme) });
      return true;
    },
    isDefaultProtocolClient: (scheme) =>
      !!ctx.channel.callSync('app.isDefaultProtocolClient', { scheme: String(scheme) }),
    removeAsDefaultProtocolClient: () => true,
    getApplicationNameForProtocol: (url) =>
      ctx.channel.callSync('app.getApplicationNameForProtocol', { url: String(url) }) || '',
    getApplicationInfoForProtocol: (url) => Promise.resolve({
      name: ctx.channel.callSync('app.getApplicationNameForProtocol', { url: String(url) }) || '',
      icon: null, path: '',
    }),
    getLoginItemSettings: () =>
      ctx.channel.callSync('app.getLoginItemSettings', {}) ||
      { openAtLogin: false, openAsHidden: false, wasOpenedAtLogin: false,
        wasOpenedAsHidden: false, restoreState: false, executableWillLaunchAtLogin: false, launchItems: [] },
    setLoginItemSettings: (settings = {}) =>
      ctx.channel.callSync('app.setLoginItemSettings', { openAtLogin: !!settings.openAtLogin }),
    addRecentDocument: (path) =>
      ctx.channel.post('app.recentDocuments', { what: 'add', path: String(path) }),
    clearRecentDocuments: () => ctx.channel.post('app.recentDocuments', { what: 'clear' }),
    setUserTasks: () => true,          // Windows-only in Electron
    setJumpList: () => 'ok',           // Windows-only in Electron
    setAboutPanelOptions: (options) => { aboutPanelOptions = options || {}; },
    showAboutPanel: () => ctx.channel.post('app.showAboutPanel', {}),
    getFileIcon: (path) => {
      const result = ctx.channel.callSync('app.getFileIcon', { path: String(path) }) || {};
      return Promise.resolve(ctx.nativeImage.createFromBuffer(
        result.png ? Buffer.from(result.png, 'base64') : Buffer.alloc(0)));
    },
    // These describe a Chromium process model this runtime does not have, so
    // they report on the processes that do exist.
    getGPUFeatureStatus: () => ({
      '2d_canvas': 'enabled', gpu_compositing: 'enabled', webgl: 'enabled',
    }),
    getGPUInfo: () => Promise.resolve({ auxAttributes: {}, gpuDevice: [] }),
    getAppMetrics: () => [{
      pid: process.pid, type: 'Browser',
      cpu: { percentCPUUsage: 0, idleWakeupsPerSecond: 0 },
      memory: { workingSetSize: Math.round(process.memoryUsage().rss / 1024) },
    }],
    enableSandbox: () => {},
    disableHardwareAcceleration: () => {},   // no Chromium compositor to disable
    disableDomainBlockingFor3DAPIs: () => {},
    setActivationPolicy: (policy) =>
      ctx.channel.post('app.setActivationPolicy', { policy: String(policy) }),
    show: () => ctx.channel.post('app.show', {}),
    isHidden: () => !!ctx.channel.callSync('app.isHidden', {}),
    // Chromium switches have no engine to configure here, but the accessor
    // contract is real: what is appended can be read back and removed.
    commandLine: {
      appendSwitch: (name, value) => { switches.set(String(name), value === undefined ? '' : String(value)); },
      removeSwitch: (name) => { switches.delete(String(name)); },
      hasSwitch: (name) => switches.has(String(name)),
      getSwitchValue: (name) => switches.get(String(name)) || '',
      appendArgument: (value) => { commandLineArguments.push(String(value)); },
      getArguments: () => [...commandLineArguments],
    },
    dock: {
      setBadge: (text) => { dockBadge = String(text || '');
        ctx.channel.post('app.setBadge', { text: dockBadge }); },
      getBadge: () => dockBadge,
      bounce: (type) =>
        ctx.channel.callSync('app.dock', { what: 'bounce', critical: type === 'critical' }) || 0,
      cancelBounce: (requestId) => ctx.channel.post('app.dock', { what: 'cancelBounce', requestId }),
      downloadFinished: (path) => ctx.channel.post('shell.bounceDownload', { path: String(path) }),
      setIcon: (image) => ctx.channel.post('app.dock',
        { what: 'setIcon', path: typeof image === 'string' ? image : (image && image.getPath ? image.getPath() : '') }),
      setMenu: (menu) => { dockMenu = menu;
        ctx.channel.post('app.dock', { what: 'setMenu', template: ctx.serializeMenu(menu) }); },
      getMenu: () => dockMenu,
      show: () => { ctx.channel.post('app.dock', { what: 'show' }); return Promise.resolve(); },
      hide: () => ctx.channel.post('app.dock', { what: 'hide' }),
      isVisible: () => !!ctx.channel.callSync('app.dock', { what: 'isVisible' }),
    },
  });

  return app;
}

module.exports = { createApp };
