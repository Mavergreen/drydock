'use strict';

// Runs every suite in tests/app/suites against this runtime and prints one line
// per check. Exits non-zero if any check fails, so it can gate a change.

const fs = require('fs');
const os = require('os');
const path = require('path');
const electron = require('electron');

const { Harness, wait } = require('./harness');
const { start: startServer, PNG_FIXTURE } = require('./server');

const { app, BrowserWindow, ipcMain } = electron;

const SUITES = [
  '01-app', '02-clipboard', '03-screen', '04-native-image', '05-storage-power',
  '06-menu-shortcuts', '07-session', '08-protocol', '09-web-request', '10-browser-window',
  '11-web-contents', '12-views', '13-ipc', '14-downloads', '15-modules',
  '16-capture-media', '17-net-dialog-misc',
];

function report(harness) {
  const bySuite = new Map();
  for (const entry of harness.results) {
    if (!bySuite.has(entry.suite)) bySuite.set(entry.suite, []);
    bySuite.get(entry.suite).push(entry);
  }
  console.log('');
  console.log('===================== API TEST SUITE =====================');
  for (const [suite, entries] of bySuite) {
    const failed = entries.filter((entry) => !entry.ok).length;
    console.log('');
    console.log(`-- ${suite}  (${entries.length - failed}/${entries.length})`);
    for (const entry of entries)
      console.log(`   ${entry.ok ? 'PASS' : 'FAIL'}  ${entry.name}` +
        `${entry.detail ? `  [${entry.detail}]` : ''}`);
  }
  const failures = harness.failures;
  console.log('');
  console.log('==========================================================');
  if (failures.length) {
    console.log(`${failures.length} FAILED:`);
    for (const entry of failures) console.log(`   ${entry.suite} / ${entry.name}: ${entry.detail}`);
  }
  console.log(`${harness.results.length - failures.length}/${harness.results.length} checks passed`);
  console.log('==========================================================');
}

app.whenReady().then(async () => {
  const harness = new Harness();
  const tmpDir = fs.mkdtempSync(path.join(os.tmpdir(), 'api-test-'));
  const server = await startServer();

  // The handlers the preload talks to have to exist before the window loads.
  ipcMain.handle('api-test-invoke', (event, value) => `echo:${value}`);
  ipcMain.handle('api-test-invoke-throws', () => {
    throw new Error('handler failed on purpose');
  });
  ipcMain.on('api-test-sync', (event, value) => { event.returnValue = `sync:${value}`; });

  const preload = { latest: null, waiters: [] };
  ipcMain.on('api-test-findings', (event, findings) => {
    preload.latest = findings;
    const waiting = preload.waiters;
    preload.waiters = [];
    for (const resolve of waiting) resolve(findings);
  });
  // Resolves with whatever the preload has reported, waiting for a report if
  // none has arrived yet.
  const preloadFindings = (timeoutMs = 30000) => {
    if (preload.latest) return Promise.resolve(preload.latest);
    return new Promise((resolve) => {
      preload.waiters.push(resolve);
      setTimeout(() => resolve(preload.latest), timeoutMs);
    });
  };

  // Every suite is able to load a page, so the scheme they use is registered
  // here rather than by whichever suite happens to run first.
  electron.protocol.registerStringProtocol('apitest', (request, callback) => {
    const url = String(request.url);
    if (url.indexOf('/plain') !== -1) {
      callback({ mimeType: 'text/plain', data: 'plain text body' });
      return;
    }
    callback({
      mimeType: 'text/html',
      data: '<html><head><title>API Test Page</title></head>' +
            '<body id="served">ok</body></html>',
    });
  });

  const window = new BrowserWindow({
    width: 640, height: 480, show: false,
    webPreferences: {
      nodeIntegration: false, contextIsolation: true,
      preload: path.join(__dirname, 'preload.js'),
    },
  });

  // The window is shown for the run: a window nobody can see has its timers
  // throttled, which makes anything that waits on one behave differently from
  // the way it would in an app somebody is using.
  window.showInactive();

  // The suites need a page in the window before they start.
  await window.loadURL('about:blank');
  const findings = await preloadFindings();

  const ctx = {
    electron,
    window,
    findings,
    preloadFindings,
    tmpDir,
    serverURL: server.url,
    pngFixture: PNG_FIXTURE,
    downloadSize: server.downloadSize,
    slowDownloadSize: server.slowDownloadSize,
    feedWasFetched: () => server.state.feedRequests > 0,
    wait,
  };

  // API_TEST_SUITES picks a subset by name fragment, for narrowing down a
  // failure without waiting for everything else.
  const filter = process.env.API_TEST_SUITES;
  const selected = filter
    ? SUITES.filter((name) => filter.split(',').some((part) => name.indexOf(part.trim()) !== -1))
    : SUITES;

  for (const name of selected) {
    const suite = require(`./suites/${name}`);
    harness.beginSuite(suite.name);
    try {
      await suite.run(harness, ctx);
    } catch (err) {
      harness.results.push({
        suite: suite.name, name: 'the suite ran to the end', ok: false,
        detail: `threw: ${(err && err.stack) || err}`,
      });
    }
  }

  harness.beginSuite('teardown');
  harness.check('the window closes', () => {
    window.destroy();
    if (!window.isDestroyed()) throw new Error('the window is still alive');
    return 'destroyed';
  });

  report(harness);
  server.server.close();
  try { fs.rmSync(tmpDir, { recursive: true, force: true }); } catch (err) { /* already gone */ }
  app.exit(harness.failures.length === 0 ? 0 : 1);
});
