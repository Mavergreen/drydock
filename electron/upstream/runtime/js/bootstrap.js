'use strict';
// Runs as the Node main process. Installs the electron shim ahead of the app's
// own modules, then loads the app's real entry point unmodified.
const Module = require('module');
const path = require('path');
const fs = require('fs');
const { Channel } = require('./channel');
const compat = require('./compat');

const env = {
  appPath: process.env.EH_APP_PATH,
  resourcePath: process.env.EH_RESOURCE_PATH,
  bundlePath: process.env.EH_BUNDLE_PATH,
  appName: process.env.EH_APP_NAME || 'App',
  appVersion: process.env.EH_APP_VERSION || '0.0.0',
  ipcFd: parseInt(process.env.EH_IPC_FD || '3', 10),
};

compat.setReportPath(path.join(
  process.env.HOME, 'Library', 'Application Support', env.appName, 'conversion-report.json'));

const channel = new Channel(env.ipcFd);
// An Electron main process never exits because it ran out of work, so hold the
// loop open and let the host's disconnect be the only thing that ends it.
const keepAlive = setInterval(() => {}, 1 << 30);
// The socket closing is the normal shutdown signal, but if the host dies
// abruptly this process must not be left running headless forever.
const parentPid = process.ppid;
const parentWatch = setInterval(() => {
  if (process.ppid === parentPid) return;
  console.error('[main] host process is gone; exiting');
  compat.flush();
  process.exit(0);
}, 2000);
parentWatch.unref();
channel.on('disconnect', (err) => {
  if (process.env.EH_DEBUG) console.error('[main] host disconnected', err || '');
  clearInterval(keepAlive);
  clearInterval(parentWatch);
  compat.flush();
  process.exit(0);
});
if (process.env.EH_DEBUG) {
  channel.on('event', (name) => console.error(`[main] host event: ${name}`));
  process.on('beforeExit', (code) => console.error(`[main] beforeExit ${code}`));
}

const electron = require('./electron').build(channel, env);

// Present as Electron so the app's own feature detection behaves.
process.type = 'browser';
process.resourcesPath = env.resourcePath;
process.versions.electron = '28.0.0-webkit';
process.versions.chrome = '120.0.0.0';
process.defaultApp = false;

// Electron augments `process` beyond Node's; apps feature-detect against these.
const systemVersion = (() => {
  try {
    const plist = fs.readFileSync('/System/Library/CoreServices/SystemVersion.plist', 'utf8');
    const match = plist.match(/<key>ProductVersion<\/key>\s*<string>([^<]*)<\/string>/);
    return match ? match[1] : '10.9.5';
  } catch (err) { return '10.9.5'; }
})();
Object.assign(process, {
  getSystemVersion: () => systemVersion,
  getCreationTime: () => Date.now(),
  getCPUUsage: () => ({ percentCPUUsage: 0, idleWakeupsPerSecond: 0 }),
  getProcessMemoryInfo: () => Promise.resolve({ residentSet: 0, private: 0, shared: 0 }),
  getSystemMemoryInfo: () => ({ total: 0, free: 0, swapTotal: 0, swapFree: 0 }),
  getHeapStatistics: () => ({ totalHeapSize: 0, usedHeapSize: 0, heapSizeLimit: 0 }),
  getBlinkMemoryInfo: () => ({ allocated: 0, total: 0 }),
  takeHeapSnapshot: () => false,
  crash: () => { throw new Error('process.crash()'); },
  hang: () => {},
  setFdLimit: () => {},
});
if (!process.env.ELECTRON_RUN_AS_NODE) process.env.ELECTRON_IS_PACKAGED = '1';

// require('electron') and its aliases resolve to the shim.
const ELECTRON_IDS = new Set(['electron', 'electron/main', 'electron/common', 'electron/renderer']);
const originalLoad = Module._load;
Module._load = function (request, parent, isMain) {
  if (ELECTRON_IDS.has(request)) return electron;
  if (request === '@electron/remote' || request === '@electron/remote/main') {
    compat.record('@electron/remote');
    return { enable: () => {}, initialize: () => {}, require: () => ({}), getGlobal: () => undefined };
  }
  return originalLoad.apply(this, arguments);
};

// Addons linked with -undefined dynamic_lookup expect to live inside a GUI
// process. This one is headless, so AppKit is loaded up front to give those
// flat-namespace symbols (NSApp and friends) something to bind to.
try {
  process.dlopen({ exports: {} }, '/System/Library/Frameworks/Cocoa.framework/Versions/A/Cocoa');
} catch (err) {
  // Always throws "did not self-register" — the image is loaded regardless.
}

// Native addons built against Electron's ABI usually will not load here. Record
// the failure and hand back a recording stub so the app keeps running.
const loadNativeModule = Module._extensions['.node'];
Module._extensions['.node'] = function (module, filename) {
  try {
    return loadNativeModule(module, filename);
  } catch (err) {
    compat.record('native module', `${path.basename(filename)}: ${err.message.split('\n')[0]}`);
    module.exports = compat.deepStub(path.basename(filename));
  }
};

process.on('uncaughtException', (err) => {
  console.error('[main] uncaught exception:', err && err.stack || err);
});
process.on('unhandledRejection', (reason) => {
  console.error('[main] unhandled rejection:', reason && reason.stack || reason);
});
process.on('exit', () => compat.flush());

function resolveEntry() {
  const pkgPath = path.join(env.appPath, 'package.json');
  if (fs.existsSync(pkgPath)) {
    const pkg = JSON.parse(fs.readFileSync(pkgPath, 'utf8'));
    return path.join(env.appPath, pkg.main || 'index.js');
  }
  return path.join(env.appPath, 'index.js');
}

const entry = resolveEntry();
console.log(`[main] ${env.appName} ${env.appVersion} -> ${entry}`);
try {
  Module._load(entry, null, true);
} catch (err) {
  console.error('[main] failed to load app entry:', err && err.stack || err);
  compat.record('app entry load failure', err && err.message);
  compat.flush();
}
