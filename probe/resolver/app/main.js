/* Electron 4-44 compatible resolver-and-load observer.
 * Inert local fixtures only: no network, no persistent writes, no app code.
 */
'use strict';

var fs = require('fs');
var path = require('path');
var url = require('url');

var outFile = process.env.DRYDOCK_RESOLVER_OUT;
var root = process.env.DRYDOCK_RESOLVER_ROOT;
if (!outFile || !root) {
  process.stderr.write('DRYDOCK_RESOLVER_OUT and DRYDOCK_RESOLVER_ROOT required\n');
  process.exit(2);
}

var report = {
  runtime: {
    platform: process.platform,
    arch: process.arch,
    node: process.versions.node,
    electron: process.versions.electron || null,
    chrome: process.versions.chrome || null,
    args: process.argv.slice(1),
  },
  cjs: {},
  electron: {},
};

function flush() {
  try { fs.writeFileSync(outFile, JSON.stringify(report, null, 2) + '\n'); } catch (e) {}
}
process.on('uncaughtException', function (e) {
  report.uncaughtException = String((e && e.stack) || e);
  flush();
  process.exit(1);
});
process.on('unhandledRejection', function (e) {
  report.unhandledRejection = String((e && e.stack) || e);
  flush();
  process.exit(1);
});

function toFileUrl(p) {
  if (typeof url.pathToFileURL === 'function') {
    return url.pathToFileURL(p).href;
  }
  var resolved = path.resolve(p).replace(/\\/g, '/');
  if (resolved[0] !== '/') resolved = '/' + resolved;
  return 'file://' + resolved.replace(/%/g, '%25').replace(/#/g, '%23').replace(/\?/g, '%3F');
}

function probeCjs(label, spec) {
  var modDir = path.join(root, 'modules');
  var entry = {
    spec: spec,
    resolved: null,
    resolve_error: null,
    resolved_via_paths_opt: null,
    resolve_paths_error: null,
    loaded: null,
    load_error: null,
  };
  try {
    entry.resolved = require.resolve(path.join(modDir, spec));
  } catch (e) {
    entry.resolve_error = (e && (e.code || e.message)) || String(e);
  }
  try {
    entry.resolved_via_paths_opt = require.resolve(spec, { paths: [modDir] });
  } catch (e) {
    entry.resolve_paths_error = (e && (e.code || e.message)) || String(e);
  }
  try {
    entry.loaded = String(require(path.join(modDir, spec)));
  } catch (e) {
    entry.load_error = (e && (e.code || e.message)) || String(e);
  }
  report.cjs[label] = entry;
}

function loadPage(win, target) {
  return new Promise(function (resolve) {
    var done = false;
    var result = { url: null, load_error: null, fail_event: null };
    var timer = setTimeout(function () {
      if (done) return;
      done = true;
      result.load_error = 'timeout';
      resolve(result);
    }, 5000);
    function finish() {
      if (done) return;
      done = true;
      clearTimeout(timer);
      try { result.url = win.webContents.getURL(); } catch (e) {}
      resolve(result);
    }
    win.webContents.once('did-finish-load', finish);
    win.webContents.once('did-fail-load', function (_ev, code, desc, validatedUrl) {
      result.fail_event = { code: code, desc: desc, url: validatedUrl };
      finish();
    });
    try {
      var ret = win.loadFile(target);
      if (ret && typeof ret.then === 'function') {
        ret.then(function () {}, function (e) {
          result.load_error = (e && (e.code || e.message)) || String(e);
          finish();
        });
      }
    } catch (e) {
      result.load_error = (e && (e.code || e.message)) || String(e);
      finish();
    }
  });
}

function runElectron() {
  var electron = require('electron');
  var app = electron.app;
  var BrowserWindow = electron.BrowserWindow;
  var relHere = path.relative(process.cwd(), path.join(root, 'pages', 'here.html'));
  var cases = [
    ['abs_here', path.join(root, 'pages', 'here.html'), path.join(root, 'preloads', 'ok.js'), false],
    ['rel_here', relHere, null, false],
    ['abs_missing_page', path.join(root, 'pages', 'missing.html'), null, false],
    ['abs_symlink', path.join(root, 'pages', 'alias.html'), null, false],
    ['abs_case_exact', path.join(root, 'pages', 'Case.html'), null, false],
    ['abs_case_lower', path.join(root, 'pages', 'case.html'), null, false],
    ['abs_dir_index', path.join(root, 'pages', 'dir', 'index.html'), null, false],
    ['abs_missing_preload', path.join(root, 'pages', 'here.html'), path.join(root, 'preloads', 'missing.js'), false],
    ['abs_here_with_dynamic', path.join(root, 'pages', 'here.html'), null, true],
  ];

  // Prevent destroying a per-case BrowserWindow from triggering app.quit().
  app.on('window-all-closed', function (ev) {
    if (ev && typeof ev.preventDefault === 'function') ev.preventDefault();
  });

  function next(idx) {
    if (idx >= cases.length) {
      report.complete = true;
      process.stderr.write('[probe] complete, writing ' + outFile + '\n');
      flush();
      app.exit(0);
      return;
    }
    var item = cases[idx];
    var label = item[0], pagePath = item[1], preloadPath = item[2], doDyn = item[3];
    process.stderr.write('[probe] case ' + label + '\n');
    var entry = {
      page: pagePath,
      preload: preloadPath,
      url: null,
      load_error: null,
      fail_event: null,
      preload_error: null,
      markers: null,
      dyn_error: null,
    };
    var webPrefs = { contextIsolation: false, nodeIntegration: false };
    if (preloadPath) webPrefs.preload = preloadPath;
    var win = new BrowserWindow({ show: false, webPreferences: webPrefs });
    win.webContents.on('preload-error', function (_ev, p, err) {
      entry.preload_error = { path: p, message: String((err && err.message) || err) };
    });
    loadPage(win, pagePath).then(function (r) {
      entry.url = r.url;
      entry.load_error = r.load_error;
      entry.fail_event = r.fail_event;
      if (r.load_error || r.fail_event) {
        entry.dyn_error = 'skipped_load_error';
        return;
      }
      if (win.isDestroyed() || win.webContents.isDestroyed()) {
        entry.dyn_error = 'window_destroyed';
        return;
      }
      var js = '({global_this_type:typeof globalThis,preload:(typeof globalThis!=="undefined"&&globalThis.__piece3Preload)||null,static_helper:window.__piece3Static||null,dynamic:window.__piece3Dynamic||null})';
      if (doDyn) {
        var dynUrl = toFileUrl(path.join(root, 'pages', 'dynamic.js'));
        js = 'new Promise(function(res){var s=document.createElement("script");s.src=' +
             JSON.stringify(dynUrl) +
             ';s.onload=function(){res({static_helper:window.__piece3Static||null,dynamic:window.__piece3Dynamic||null,dyn_event:"load"})};' +
             's.onerror=function(){res({static_helper:window.__piece3Static||null,dynamic:window.__piece3Dynamic||null,dyn_event:"error"})};' +
             'document.head.appendChild(s);})';
      }
      var execTimer;
      var execP = new Promise(function (resolve) {
        execTimer = setTimeout(function () { resolve({ timeout: true }); }, 4000);
        Promise.resolve(win.webContents.executeJavaScript(js)).then(function (m) {
          clearTimeout(execTimer); resolve({ markers: m });
        }, function (e) {
          clearTimeout(execTimer); resolve({ err: String((e && e.message) || e) });
        });
      });
      return execP.then(function (x) {
        if (x.markers) entry.markers = x.markers;
        else if (x.err) entry.dyn_error = x.err;
        else entry.dyn_error = 'executeJavaScript_timeout';
      });
    }).then(function () {
      try {
        if (!win.isDestroyed()) win.destroy();
      } catch (e) {}
      report.electron[label] = entry;
      flush();
      setTimeout(function () { next(idx + 1); }, 0);
    });
  }

  if (typeof app.whenReady === 'function') {
    app.whenReady().then(function () { next(0); });
  } else {
    app.on('ready', function () { next(0); });
  }
}

probeCjs('exact', './exact.cjs');
probeCjs('noext', './noext');
probeCjs('noext_js', './noext.js');
probeCjs('missing', './missing.js');
flush();

if (process.versions.electron) {
  runElectron();
} else {
  report.electron = { skipped: 'not_electron' };
  flush();
}
