'use strict';
// Inspects a packaged Electron app: entry point, archives, native addons, and
// an approximate read of which Electron APIs the bundles reference.
const fs = require('fs');
const path = require('path');
const asar = require('./asar');

// Surface this runtime cannot provide at all, versus what it implements.
const UNSUPPORTED = [
  'desktopCapturer', 'setWindowOpenHandler', 'webRequest', 'registerSchemesAsPrivileged',
  'BrowserView', 'webContents.debugger', 'inAppPurchase', 'contentTracing', 'Tray',
];
const IMPLEMENTED = [
  'BrowserWindow', 'ipcMain', 'ipcRenderer', 'contextBridge', 'dialog', 'Menu',
  'shell', 'clipboard', 'screen', 'app.getPath', 'nativeTheme', 'webFrame',
];

function findArchives(appPath) {
  const resources = path.join(appPath, 'Contents', 'Resources');
  if (!fs.existsSync(resources)) return [];
  return fs.readdirSync(resources)
    .filter((name) => name.endsWith('.asar'))
    .map((name) => path.join(resources, name));
}

// Some apps ship the app directory unpacked instead of as an archive.
function unpackedAppDir(appPath) {
  const dir = path.join(appPath, 'Contents', 'Resources', 'app');
  return fs.existsSync(path.join(dir, 'package.json')) ? dir : null;
}

function isElectronApp(appPath) {
  const frameworks = path.join(appPath, 'Contents', 'Frameworks', 'Electron Framework.framework');
  return fs.existsSync(frameworks) || findArchives(appPath).length > 0 || !!unpackedAppDir(appPath);
}

function readInfoPlist(appPath) {
  const plistPath = path.join(appPath, 'Contents', 'Info.plist');
  const text = fs.readFileSync(plistPath, 'utf8');
  const read = (key) => {
    const match = text.match(
      new RegExp(`<key>${key}</key>\\s*<string>([^<]*)</string>`));
    return match ? match[1] : null;
  };
  return {
    identifier: read('CFBundleIdentifier'),
    name: read('CFBundleName'),
    executable: read('CFBundleExecutable'),
    version: read('CFBundleShortVersionString'),
    iconFile: read('CFBundleIconFile'),
  };
}

function analyze(appPath) {
  if (!isElectronApp(appPath)) throw new Error(`not a packaged Electron app: ${appPath}`);
  const info = readInfoPlist(appPath);
  const archives = findArchives(appPath);

  const report = { appPath, info, archives: [], nativeModules: [], apiHits: {}, entry: null };
  const apiCounts = new Map();

  for (const archivePath of archives) {
    const archive = asar.readArchive(archivePath);
    const entries = asar.walk(archive.header);
    const record = {
      name: path.basename(archivePath),
      entryCount: entries.length,
      bytes: entries.reduce((sum, e) => sum + e.size, 0),
      main: null,
    };
    try {
      record.main = JSON.parse(asar.readFile(archive, 'package.json')).main;
    } catch (err) { /* some archives carry no package.json */ }

    for (const entry of entries) {
      if (entry.path.endsWith('.node')) report.nativeModules.push(`${record.name}/${entry.path}`);
      if (!/\.(js|cjs|mjs)$/.test(entry.path)) continue;
      if (entry.size > 8 * 1024 * 1024) continue;   // skip very large vendor bundles
      let text;
      try { text = asar.readFile(archive, entry.path).toString('utf8'); } catch (err) { continue; }
      for (const api of [...UNSUPPORTED, ...IMPLEMENTED]) {
        const count = text.split(api).length - 1;
        if (count > 0) apiCounts.set(api, (apiCounts.get(api) || 0) + count);
      }
    }
    asar.close(archive);
    report.archives.push(record);
  }

  // Native addons also ship unpacked next to the archive.
  for (const archivePath of archives) {
    const unpacked = archivePath + '.unpacked';
    if (!fs.existsSync(unpacked)) continue;
    const stack = [unpacked];
    while (stack.length) {
      const dir = stack.pop();
      for (const name of fs.readdirSync(dir)) {
        const full = path.join(dir, name);
        const stat = fs.statSync(full);
        if (stat.isDirectory()) stack.push(full);
        else if (name.endsWith('.node')) report.nativeModules.push(path.relative(appPath, full));
      }
    }
  }
  report.nativeModules = [...new Set(report.nativeModules)];

  report.apiHits = Object.fromEntries(
    [...apiCounts.entries()].sort((a, b) => b[1] - a[1]));
  report.unsupportedUsed = UNSUPPORTED.filter((api) => apiCounts.has(api));

  const unpacked = unpackedAppDir(appPath);
  if (unpacked && !report.archives.length) {
    const pkg = JSON.parse(fs.readFileSync(path.join(unpacked, 'package.json'), 'utf8'));
    report.unpacked = { name: 'app', main: pkg.main || 'index.js' };
  }
  const primary = report.archives.find((a) => a.name === 'app.asar') || report.archives[0];
  report.entry = primary ? `${primary.name}/${primary.main}`
    : (report.unpacked ? `app/${report.unpacked.main}` : null);
  return report;
}

module.exports = {
  analyze, isElectronApp, findArchives, readInfoPlist, unpackedAppDir, UNSUPPORTED, IMPLEMENTED,
};
