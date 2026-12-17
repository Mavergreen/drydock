'use strict';

const fs = require('fs');
const path = require('path');
const { assert, assertEqual } = require('../harness');

module.exports = {
  name: 'net, dialog, shell, tracing and updates',
  async run(t, ctx) {
    const { net, dialog, shell, contentTracing, autoUpdater, inAppPurchase, session,
      app } = ctx.electron;

    await t.checkAsync('a request really fetches from the server', async () => {
      const body = await new Promise((resolve, reject) => {
        const request = net.request({ method: 'GET', url: `${ctx.serverURL}/plain` });
        let text = '';
        request.on('response', (response) => {
          response.on('data', (chunk) => { text += chunk.toString(); });
          response.on('end', () => resolve({ text, status: response.statusCode }));
        });
        request.on('error', reject);
        request.end();
      });
      return assert(body.status === 200 && /plain text body/.test(body.text),
        `status ${body.status}, ${body.text.length} bytes`);
    });

    await t.checkAsync('a request header reaches the server', async () => {
      const echoed = await new Promise((resolve, reject) => {
        const request = net.request({ method: 'GET', url: `${ctx.serverURL}/echo-headers` });
        request.setHeader('X-Api-Test', 'from-net');
        let text = '';
        request.on('response', (response) => {
          response.on('data', (chunk) => { text += chunk.toString(); });
          response.on('end', () => resolve(text));
        });
        request.on('error', reject);
        request.end();
      });
      return assertEqual(JSON.parse(echoed)['x-api-test'], 'from-net', 'header the server saw');
    });

    await t.checkAsync('a POST body reaches the server', async () => {
      const echoed = await new Promise((resolve, reject) => {
        const request = net.request({ method: 'POST', url: `${ctx.serverURL}/echo-body` });
        let text = '';
        request.on('response', (response) => {
          response.on('data', (chunk) => { text += chunk.toString(); });
          response.on('end', () => resolve(text));
        });
        request.on('error', reject);
        request.write('the body');
        request.end();
      });
      return assertEqual(echoed, 'the body', 'body the server saw');
    });

    await t.checkAsync('a request to a closed port reports an error', async () => {
      const outcome = await new Promise((resolve) => {
        const request = net.request({ method: 'GET', url: 'http://127.0.0.1:1/nothing' });
        request.on('response', () => resolve('response'));
        request.on('error', (err) => resolve(`error: ${err && err.message}`));
        setTimeout(() => resolve('timeout'), 8000);
        request.end();
      });
      return assert(outcome.startsWith('error'), outcome);
    });

    t.check('online status is reported', () => assert(
      typeof net.isOnline() === 'boolean', `${net.isOnline()}`));

    await t.checkAsync('a host resolves through real DNS', async () => {
      const result = await net.resolveHost('localhost');
      return assert(result.endpoints.length > 0 && result.endpoints.every(
        (endpoint) => typeof endpoint.address === 'string'),
        JSON.stringify(result.endpoints));
    });

    await t.checkAsync('resolving a name that does not exist fails', async () => {
      let failed = false;
      try {
        await net.resolveHost('this-host-does-not-exist.api-test.invalid');
      } catch (err) {
        failed = true;
      }
      return assert(failed, 'rejected rather than inventing an address');
    });

    t.check('every dialog entry point is present', () => {
      const names = ['showMessageBox', 'showMessageBoxSync', 'showOpenDialog', 'showOpenDialogSync',
        'showSaveDialog', 'showSaveDialogSync', 'showErrorBox', 'showCertificateTrustDialog'];
      const missing = names.filter((name) => typeof dialog[name] !== 'function');
      return assert(missing.length === 0, `${names.length} present`);
    });

    t.check('shell entry points are present', () => {
      const names = ['openExternal', 'openPath', 'showItemInFolder', 'beep', 'trashItem'];
      const missing = names.filter((name) => typeof shell[name] !== 'function');
      return assert(missing.length === 0, `${names.length} present`);
    });

    await t.checkAsync('opening a path that does not exist reports why', async () => {
      const result = await shell.openPath('/nonexistent-path-for-api-test');
      return assert(typeof result === 'string' && result.length > 0, `"${result}"`);
    });

    await t.checkAsync('a file really goes to the trash', async () => {
      const victim = path.join(ctx.tmpDir, 'to-be-trashed.txt');
      fs.writeFileSync(victim, 'delete me');
      await shell.trashItem(victim);
      return assert(!fs.existsSync(victim), 'the file is gone from where it was');
    });

    await t.checkAsync('tracing records the calls the app makes', async () => {
      await contentTracing.startRecording({ included_categories: ['*'] });
      ctx.window.getBounds();
      await ctx.window.webContents.executeJavaScript('1 + 1');
      const tracePath = await contentTracing.stopRecording();
      const trace = JSON.parse(fs.readFileSync(tracePath, 'utf8'));
      fs.unlinkSync(tracePath);
      return assert(trace.traceEvents.length > 0 &&
        trace.traceEvents.every((event) => typeof event.name === 'string'),
        `${trace.traceEvents.length} events`);
    });

    await t.checkAsync('tracing writes where it is told to', async () => {
      const target = path.join(ctx.tmpDir, 'trace-out.json');
      await contentTracing.startRecording({});
      ctx.window.getTitle();
      const written = await contentTracing.stopRecording(target);
      const exists = fs.existsSync(target);
      if (exists) fs.unlinkSync(target);
      return assert(written === target && exists, `wrote ${written}`);
    });

    await t.checkAsync('the network log records a request', async () => {
      const logPath = path.join(ctx.tmpDir, 'netlog.json');
      await session.defaultSession.netLog.startLogging(logPath);
      const logging = session.defaultSession.netLog.currentlyLogging;
      await new Promise((resolve) => {
        const request = net.request({ method: 'GET', url: `${ctx.serverURL}/plain` });
        request.on('response', (response) => { response.on('end', resolve); response.resume(); });
        request.on('error', resolve);
        request.end();
      });
      const written = await session.defaultSession.netLog.stopLogging();
      const log = JSON.parse(fs.readFileSync(written, 'utf8'));
      fs.unlinkSync(written);
      return assert(logging && log.log && log.log.entries.length > 0,
        `${log.log.entries.length} entr(ies)`);
    });

    t.check('the update feed round trips', () => {
      autoUpdater.setFeedURL({ url: `${ctx.serverURL}/feed` });
      return assertEqual(autoUpdater.getFeedURL(), `${ctx.serverURL}/feed`, 'feed URL');
    });

    await t.checkAsync('checking for updates really asks the feed', async () => {
      autoUpdater.setFeedURL({ url: `${ctx.serverURL}/feed` });
      const outcome = await new Promise((resolve) => {
        autoUpdater.once('update-not-available', () => resolve('update-not-available'));
        autoUpdater.once('error', (err) => resolve(`error: ${err && err.message}`));
        autoUpdater.checkForUpdates();
        setTimeout(() => resolve('timeout'), 15000);
      });
      return assert(outcome === 'update-not-available' && ctx.feedWasFetched(),
        `${outcome}, feed fetched: ${ctx.feedWasFetched()}`);
    });

    await t.checkAsync('a feed that cannot be reached reports an error', async () => {
      autoUpdater.setFeedURL({ url: 'http://127.0.0.1:1/feed' });
      const outcome = await new Promise((resolve) => {
        autoUpdater.once('error', () => resolve('error'));
        autoUpdater.once('update-not-available', () => resolve('update-not-available'));
        autoUpdater.checkForUpdates();
        setTimeout(() => resolve('timeout'), 15000);
      });
      return assertEqual(outcome, 'error', 'outcome');
    });

    t.check('purchases are refused outside the store', () => assert(
      inAppPurchase.canMakePayments() === false, 'not distributed by the store'));

    t.check('the crash reporter accepts parameters', () => {
      const { crashReporter } = ctx.electron;
      crashReporter.start({ submitURL: 'https://example.invalid/', uploadToServer: false });
      crashReporter.addExtraParameter('api-test', 'value');
      return assert(typeof crashReporter.getParameters === 'function',
        JSON.stringify(crashReporter.getParameters()).slice(0, 60));
    });

    t.check('app.getGPUFeatureStatus answers', () => assert(
      typeof app.getGPUFeatureStatus() === 'object', 'an object'));
  },
};
