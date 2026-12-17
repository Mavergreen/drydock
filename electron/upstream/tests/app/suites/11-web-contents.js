'use strict';

const fs = require('fs');
const path = require('path');

const { assert, assertEqual, waitForEvent } = require('../harness');

module.exports = {
  name: 'webContents',
  async run(t, ctx) {
    const { webContents } = ctx.electron;
    const window = ctx.window;
    const contents = window.webContents;

    await t.checkAsync('a page loads and reports its URL', async () => {
      await window.loadURL('apitest://local/page');
      return assert(contents.getURL().startsWith('apitest://'), contents.getURL());
    });

    // A file page is a trustworthy origin, so it gets SubtleCrypto, and a page
    // that comes up without it cannot get it back for as long as it lives. That
    // has happened here for reasons outside the page, and only on some loads,
    // so this checks several rather than one.
    await t.checkAsync('every file page load has SubtleCrypto', async () => {
      const page = path.join(ctx.tmpDir, 'crypto-page.html');
      fs.writeFileSync(page, '<!doctype html><title>c</title><body>c</body>');
      const missing = [];
      for (let attempt = 1; attempt <= 6; attempt++) {
        await window.loadURL(`file://${page}`);
        const state = await contents.executeJavaScript(
          "[typeof (window.crypto && window.crypto.subtle), typeof window.SubtleCrypto].join(',')");
        if (state !== 'object,function') missing.push(`load ${attempt}: ${state}`);
      }
      // The checks below carry on with the page the suite started from.
      await window.loadURL('apitest://local/page');
      return assert(missing.length === 0, missing.join('; ') || '6 loads, all complete');
    });

    await t.checkAsync('executeJavaScript returns a string', async () => assertEqual(
      await contents.executeJavaScript('document.body.id'), 'served', 'body id'));

    await t.checkAsync('executeJavaScript returns an object graph', async () => {
      const value = await contents.executeJavaScript('({a: 1, b: [2, 3], c: {d: true}})');
      return assert(value && value.a === 1 && value.b[1] === 3 && value.c.d === true,
        JSON.stringify(value));
    });

    await t.checkAsync('executeJavaScript returns numbers and booleans as themselves', async () => {
      const number = await contents.executeJavaScript('40 + 2');
      const bool = await contents.executeJavaScript('1 === 1');
      return assert(number === 42 && bool === true, `${number} ${bool}`);
    });

    await t.checkAsync('executeJavaScript resolves a promise the page returns', async () => {
      const value = await contents.executeJavaScript(
        'new Promise(function(r){setTimeout(function(){r("later")}, 50)})');
      return assertEqual(value, 'later', 'resolved value');
    });

    await t.checkAsync('executeJavaScript rejects when the page throws', async () => {
      let message = null;
      try {
        await contents.executeJavaScript('throw new Error("from the page")');
      } catch (err) {
        message = err && err.message;
      }
      return assert(/from the page/.test(message || ''), message || 'no error raised');
    });

    await t.checkAsync('executeJavaScript rejects when a returned promise rejects', async () => {
      let message = null;
      try {
        await contents.executeJavaScript('Promise.reject(new Error("rejected in the page"))');
      } catch (err) {
        message = err && err.message;
      }
      return assert(/rejected in the page/.test(message || ''), message || 'no error raised');
    });

    t.check('the title and loading state are reported', () => assert(
      typeof contents.getTitle() === 'string' && contents.isLoading() === false,
      `title "${contents.getTitle()}"`));

    t.check('zoom round trips', () => {
      contents.setZoomFactor(1.5);
      const factor = contents.getZoomFactor();
      contents.setZoomFactor(1);
      return assert(Math.abs(factor - 1.5) < 0.01, `${factor}`);
    });

    t.check('zoom level round trips', () => {
      contents.setZoomLevel(2);
      const level = contents.getZoomLevel();
      contents.setZoomLevel(0);
      return assert(Math.abs(level - 2) < 0.01, `${level}`);
    });

    t.check('the contents is not destroyed', () => assert(
      contents.isDestroyed() === false && typeof contents.id === 'number'));

    t.check('fromId finds this contents', () => assert(
      webContents.fromId(contents.id) === contents, 'found'));

    t.check('getAllWebContents lists it', () => assert(
      webContents.getAllWebContents().includes(contents), 'listed'));

    t.check('the main frame reports a URL and an origin', () => {
      const frame = contents.mainFrame;
      return assert(frame.url.startsWith('apitest://') && typeof frame.origin === 'string',
        `${frame.url} origin=${frame.origin}`);
    });

    await t.checkAsync('capturePage returns a real image', async () => {
      const image = await contents.capturePage();
      return assert(!image.isEmpty() && image.getSize().width > 0,
        `${image.getSize().width}x${image.getSize().height}`);
    });

    await t.checkAsync('printToPDF returns a PDF', async () => {
      const data = await contents.printToPDF({});
      return assert(Buffer.isBuffer(data) && data.slice(0, 4).toString() === '%PDF',
        `${data.length} bytes starting %PDF`);
    });

    await t.checkAsync('insertCSS changes the page', async () => {
      const key = await contents.insertCSS('body { color: rgb(1, 2, 3); }');
      const color = await contents.executeJavaScript('getComputedStyle(document.body).color');
      assertEqual(color, 'rgb(1, 2, 3)', 'colour after insert');
      await contents.removeInsertedCSS(key);
      const after = await contents.executeJavaScript('getComputedStyle(document.body).color');
      return assert(after !== 'rgb(1, 2, 3)', `back to ${after}`);
    });

    await t.checkAsync('findInPage reports a match', async () => {
      const found = await new Promise((resolve) => {
        contents.once('found-in-page', (event, result) => resolve(result));
        contents.findInPage('ok');
        setTimeout(() => resolve(null), 4000);
      });
      contents.stopFindInPage('clearSelection');
      return assert(found && found.matches >= 1, JSON.stringify(found));
    });

    await t.checkAsync('navigation history moves back and forward', async () => {
      await window.loadURL('apitest://local/page');
      await window.loadURL('apitest://local/plain');
      const wasSecond = contents.getURL().indexOf('/plain') !== -1;
      const canGoBack = contents.canGoBack();
      contents.goBack();
      await waitForEvent(contents, 'did-finish-load', 6000);
      const backAtFirst = contents.getURL().indexOf('/page') !== -1;
      contents.goForward();
      await waitForEvent(contents, 'did-finish-load', 6000);
      const forwardAtSecond = contents.getURL().indexOf('/plain') !== -1;
      return assert(wasSecond && canGoBack && backAtFirst && forwardAtSecond,
        `back=${backAtFirst} forward=${forwardAtSecond}`);
    });

    await t.checkAsync('reload fires a fresh load', async () => {
      await window.loadURL('apitest://local/page');
      const loaded = waitForEvent(contents, 'did-finish-load', 6000);
      contents.reload();
      await loaded;
      return assertEqual(await contents.executeJavaScript('document.body.id'), 'served',
        'body id after reload');
    });

    await t.checkAsync('a load event sequence arrives in order', async () => {
      // Anything still in flight from an earlier check would show up in the
      // order this records, so the page is brought to rest first.
      await window.loadURL('apitest://local/page');
      await new Promise((resolve) => setTimeout(resolve, 300));
      const order = [];
      const record = (name) => () => order.push(name);
      const started = record('did-start-loading');
      const domReady = record('dom-ready');
      const finished = record('did-finish-load');
      contents.on('did-start-loading', started);
      contents.on('dom-ready', domReady);
      contents.on('did-finish-load', finished);
      await window.loadURL('apitest://local/page');
      contents.removeListener('did-start-loading', started);
      contents.removeListener('dom-ready', domReady);
      contents.removeListener('did-finish-load', finished);
      // Subscribing after a load has finished replays that load's events, so
      // what matters is the order after the load this check started.
      const start = order.lastIndexOf('did-start-loading');
      const afterStart = order.slice(start);
      return assert(
        start >= 0 &&
        afterStart.indexOf('dom-ready') > 0 &&
        afterStart.indexOf('did-finish-load') > afterStart.indexOf('dom-ready'),
        order.join(' -> '));
    });

    await t.checkAsync('a failed load reports the failure', async () => {
      const failure = new Promise((resolve) => {
        contents.once('did-fail-load', (event, code, description, url) =>
          resolve({ code, description, url }));
        setTimeout(() => resolve(null), 8000);
      });
      window.loadURL('http://this-host-does-not-exist.api-test.invalid/').catch(() => {});
      const result = await failure;
      await window.loadURL('apitest://local/page');
      return assert(result && typeof result.code === 'number',
        result ? `code ${result.code}` : 'no failure reported');
    });

    await t.checkAsync('loadURL settles when the page navigates itself away', async () => {
      // The engine cancels the load that is being replaced. Whatever the
      // outcome, the promise has to settle: an app that awaits it would
      // otherwise stop dead here.
      let outcome = 'pending';
      await Promise.race([
        window.loadURL(`${ctx.serverURL}/self-navigates`)
          .then(() => { outcome = 'resolved'; }, (err) => { outcome = `rejected: ${err.message}`; }),
        new Promise((resolve) => setTimeout(resolve, 12000)),
      ]);
      await window.loadURL('apitest://local/page');
      return assert(outcome !== 'pending', outcome);
    });

    await t.checkAsync('loadURL settles for a page that redirects on the server', async () => {
      let outcome = 'pending';
      await Promise.race([
        window.loadURL(`${ctx.serverURL}/redirects-once`)
          .then(() => { outcome = 'resolved'; }, (err) => { outcome = `rejected: ${err.message}`; }),
        new Promise((resolve) => setTimeout(resolve, 12000)),
      ]);
      await window.loadURL('apitest://local/page');
      return assert(outcome !== 'pending', outcome);
    });

    await t.checkAsync('a page that is busy loading is not called unresponsive', async () => {
      // Reporting this wrongly is what makes an app put up a modal "stopped
      // responding" dialog, and that dialog blocks the very process the
      // heartbeats have to travel through.
      let reported = null;
      const onUnresponsive = (details) => { reported = details || true; };
      contents.on('unresponsive', onUnresponsive);
      await window.loadURL(`${ctx.serverURL}/busy-page`);
      await new Promise((resolve) => setTimeout(resolve, 4000));
      contents.removeListener('unresponsive', onUnresponsive);
      await window.loadURL('apitest://local/page');
      return assert(reported === null, 'nothing was reported for a page that was working');
    }, 40000);

    t.check('editing commands are accepted', () => {
      contents.selectAll();
      contents.copy();
      contents.unselect();
      return 'select, copy and unselect ran';
    });

    t.check('a media source id is reported', () => assert(
      typeof contents.getMediaSourceId() === 'string' && contents.getMediaSourceId().length > 0,
      contents.getMediaSourceId()));

    t.check('user agent override round trips', () => {
      const before = contents.getUserAgent();
      contents.setUserAgent('APITest-Contents/1.0');
      const after = contents.getUserAgent();
      contents.setUserAgent(before);
      return assertEqual(after, 'APITest-Contents/1.0', 'user agent');
    });
  },
};
