'use strict';
// Builds a WebKit-backed .app from a packaged Electron app.
const fs = require('fs');
const path = require('path');
const asar = require('./asar');
const { analyze, readInfoPlist, unpackedAppDir } = require('./analyze');
const { healTree } = require('./nativefix');
const { execFileSync } = require('child_process');

const REPO_ROOT = path.join(__dirname, '..');
const PLIST_BUDDY = '/usr/libexec/PlistBuddy';

// The bundle keeps the original Info.plist so the app keeps its name, icon and
// identifier — but LaunchServices aborts the process at
// [NSApplication sharedApplication] if LSMinimumSystemVersion is newer than the
// running OS, so that key has to come down.
function retargetInfoPlist(plistPath, minimumSystemVersion) {
  const changes = [];
  const run = (command) => {
    try {
      execFileSync(PLIST_BUDDY, ['-c', command, plistPath], { stdio: 'pipe' });
      return true;
    } catch (err) { return false; }
  };
  let previous = null;
  try {
    previous = execFileSync(PLIST_BUDDY, ['-c', 'Print :LSMinimumSystemVersion', plistPath],
                            { encoding: 'utf8', stdio: 'pipe' }).trim();
  } catch (err) { /* key absent */ }
  if (previous && previous !== minimumSystemVersion) {
    if (run(`Set :LSMinimumSystemVersion ${minimumSystemVersion}`))
      changes.push(`LSMinimumSystemVersion ${previous} -> ${minimumSystemVersion}`);
  } else if (!previous) {
    if (run(`Add :LSMinimumSystemVersion string ${minimumSystemVersion}`))
      changes.push(`LSMinimumSystemVersion set to ${minimumSystemVersion}`);
  }
  // Archive hashes no longer describe anything once the archives are directories.
  if (run('Delete :ElectronAsarIntegrity')) changes.push('removed ElectronAsarIntegrity');

  // The converted app declares the same URL schemes as the original, so it needs
  // its own bundle identifier for LaunchServices to tell the two apart.
  try {
    const identifier = execFileSync(PLIST_BUDDY, ['-c', 'Print :CFBundleIdentifier', plistPath],
                                    { encoding: 'utf8', stdio: 'pipe' }).trim();
    if (identifier && !identifier.endsWith('.webkit')) {
      if (run(`Set :CFBundleIdentifier ${identifier}.webkit`))
        changes.push(`CFBundleIdentifier ${identifier} -> ${identifier}.webkit`);
    }
  } catch (err) { /* no identifier to change */ }
  return changes;
}

// The converted app is pinned to the WebKit on this machine: the host refuses
// to launch on anything older, since that is the engine the app was checked
// against and an older one silently lacks the web platform it expects.
const WEBKIT_INFO_PLIST =
  '/System/Library/Frameworks/WebKit.framework/Versions/Current/Resources/Info.plist';

function installedWebKitVersion() {
  try {
    return execFileSync(PLIST_BUDDY, ['-c', 'Print :CFBundleVersion', WEBKIT_INFO_PLIST],
                        { encoding: 'utf8', stdio: 'pipe' }).trim() || null;
  } catch (err) { return null; }
}

function requireWebKitAtLaunch(plistPath, version) {
  const run = (command) => {
    try {
      execFileSync(PLIST_BUDDY, ['-c', command, plistPath], { stdio: 'pipe' });
      return true;
    } catch (err) { return false; }
  };
  if (!run(`Set :EHRequiredWebKitVersion ${version}`)
      && !run(`Add :EHRequiredWebKitVersion string ${version}`)) return null;
  return version;
}

function log(message) { console.log(message); }

// Each archive becomes a directory of the same name, so paths the app computes
// from its own layout — require.resolve('../app-x64.asar'), basename checks
// against 'app.asar' — keep resolving.
// Apps that ship one archive per architecture only need this machine's.
function isForeignArchArchive(name) {
  const match = name.match(/^app-(x64|arm64|ia32)\.asar$/);
  if (!match) return false;
  const current = process.arch === 'arm64' ? 'arm64' : 'x64';
  return match[1] !== current;
}

function extractArchives(sourceResources, destResources) {
  const extracted = [];
  for (const name of fs.readdirSync(sourceResources)) {
    if (!name.endsWith('.asar')) continue;
    if (isForeignArchArchive(name)) { log(`  skipped ${name} (other architecture)`); continue; }
    const archive = asar.readArchive(path.join(sourceResources, name));
    const destination = path.join(destResources, name);
    fs.mkdirSync(destination, { recursive: true });
    asar.extractAll(archive, destination);
    const count = asar.walk(archive.header).length;
    asar.close(archive);
    extracted.push({ name, count });
    log(`  extracted ${name} -> ${name}/ (${count} files)`);
  }
  return extracted;
}

function copyResources(sourceResources, destResources) {
  for (const name of fs.readdirSync(sourceResources)) {
    if (name.endsWith('.asar') || name.endsWith('.asar.unpacked')) continue;
    if (name === 'LICENSES.chromium.html') continue;   // 20MB of Chromium notices
    const from = path.join(sourceResources, name);
    const to = path.join(destResources, name);
    fs.cpSync(from, to, { recursive: true });
  }
}

// Native addons are linked with dynamic lookup, so a symbol this OS's
// Objective-C runtime lacks is searched for across every image loaded in the
// process at the moment it is first called — and the process dies there if
// nothing has it. The shim is installed so the host can load it into the Node
// process ahead of any addon, which is where addons are loaded.
function installObjCShim(destResources) {
  const source = path.join(REPO_ROOT, 'runtime', 'prebuilt', 'stubs', 'libobjcShim.dylib');
  if (!fs.existsSync(source)) return;
  fs.copyFileSync(source, path.join(destResources, 'libobjcShim.dylib'));
}

function copyRuntime(destResources) {
  const runtimeDest = path.join(destResources, 'runtime');
  fs.mkdirSync(runtimeDest, { recursive: true });
  fs.cpSync(path.join(REPO_ROOT, 'runtime', 'js'), runtimeDest, { recursive: true });
}

function installNode(destResources) {
  const vendored = path.join(REPO_ROOT, 'vendor', 'node');
  if (!fs.existsSync(vendored)) {
    throw new Error('vendor/node is missing — run build/vendor-node.sh');
  }
  const destination = path.join(destResources, 'node');
  fs.copyFileSync(vendored, destination);
  fs.chmodSync(destination, 0o755);
}

function installHost(destMacOS, executableName) {
  const prebuilt = path.join(REPO_ROOT, 'runtime', 'prebuilt', 'electron-webkit-host');
  if (!fs.existsSync(prebuilt)) {
    throw new Error('runtime/prebuilt/electron-webkit-host is missing — run build/build-host.sh');
  }
  const destination = path.join(destMacOS, executableName);
  fs.copyFileSync(prebuilt, destination);
  fs.chmodSync(destination, 0o755);
}

function convert(sourceApp, outputApp, options = {}) {
  const report = analyze(sourceApp);
  const info = report.info;
  const executableName = info.executable || info.name || 'App';

  if (fs.existsSync(outputApp)) {
    if (!options.force) throw new Error(`output already exists: ${outputApp} (pass --force)`);
    fs.rmSync(outputApp, { recursive: true, force: true });
  }

  log(`converting ${info.name} ${info.version} (${info.identifier})`);
  const destContents = path.join(outputApp, 'Contents');
  const destResources = path.join(destContents, 'Resources');
  const destMacOS = path.join(destContents, 'MacOS');
  fs.mkdirSync(destResources, { recursive: true });
  fs.mkdirSync(destMacOS, { recursive: true });

  const sourceResources = path.join(sourceApp, 'Contents', 'Resources');
  fs.copyFileSync(path.join(sourceApp, 'Contents', 'Info.plist'),
                  path.join(destContents, 'Info.plist'));
  const pkgInfo = path.join(sourceApp, 'Contents', 'PkgInfo');
  if (fs.existsSync(pkgInfo)) fs.copyFileSync(pkgInfo, path.join(destContents, 'PkgInfo'));

  const plistChanges = retargetInfoPlist(path.join(destContents, 'Info.plist'), '10.9');
  const webKitVersion = installedWebKitVersion();
  if (webKitVersion) {
    const pinned = requireWebKitAtLaunch(path.join(destContents, 'Info.plist'), webKitVersion);
    if (pinned) plistChanges.push(`EHRequiredWebKitVersion ${pinned}`);
  } else {
    log('  warning: WebKit version unreadable — the app will not check for it at launch');
  }
  for (const change of plistChanges) log(`  Info.plist: ${change}`);

  log('copying resources...');
  copyResources(sourceResources, destResources);
  log('extracting archives...');
  const archives = extractArchives(sourceResources, destResources);

  // The runtime loads Resources/app. For archive-based apps that is a symlink to
  // the extracted archive directory; an unpacked app already lives there.
  const primary = archives.find((a) => a.name === 'app.asar') || archives[0];
  if (primary) {
    fs.symlinkSync(primary.name, path.join(destResources, 'app'));
  } else if (!unpackedAppDir(sourceApp)) {
    throw new Error('no .asar archive or unpacked app directory found to convert');
  }

  log('healing native addons...');
  const healed = healTree(destResources);
  for (const entry of healed) {
    const name = path.relative(destResources, entry.addon);
    for (const action of entry.actions) log(`  ${name}: ${action}`);
    for (const problem of entry.missing) log(`  ${name}: UNRESOLVED ${problem}`);
    if (!entry.actions.length && !entry.missing.length) log(`  ${name}: loads as-is`);
  }

  // Stubs that answer symbols nothing declares a dependency on. They have to be
  // in the Node process before the addon that needs them is loaded, so they go
  // where the host looks for what it preloads rather than beside the addon.
  const preloadDir = path.join(destResources, 'preload');
  const preloaded = new Set();
  for (const entry of healed) {
    for (const stub of entry.preload || []) {
      if (preloaded.has(stub.libName)) continue;
      fs.mkdirSync(preloadDir, { recursive: true });
      fs.copyFileSync(stub.file, path.join(preloadDir, stub.libName));
      preloaded.add(stub.libName);
      log(`  preload: ${stub.libName}`);
    }
  }

  log('installing runtime...');
  copyRuntime(destResources);
  installObjCShim(destResources);
  installNode(destResources);
  installHost(destMacOS, executableName);

  const manifest = {
    convertedAt: new Date().toISOString(),
    source: sourceApp,
    app: { name: info.name, version: info.version, identifier: info.identifier },
    requiredWebKitVersion: webKitVersion,
    entry: report.entry,
    infoPlistChanges: plistChanges,
    archives,
    nativeModules: report.nativeModules,
    nativeAddonHealing: healed.map((e) => ({
      addon: path.relative(destResources, e.addon),
      actions: e.actions, unresolved: e.missing, loadable: e.loadable })),
    preloadedStubs: [...preloaded],
    unsupportedApisReferenced: report.unsupportedUsed,
    apiHits: report.apiHits,
  };
  fs.writeFileSync(path.join(destResources, 'conversion-manifest.json'),
                   JSON.stringify(manifest, null, 2));

  log(`\nwrote ${outputApp}`);
  return { outputApp, manifest, report };
}

module.exports = { convert };
