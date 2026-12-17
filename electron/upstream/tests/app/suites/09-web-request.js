'use strict';

const { assert, assertEqual } = require('../harness');

// Every check here loads a real page over HTTP from the suite's own server, so
// a listener that says "cancel" has to actually stop the load for the check to
// pass.
module.exports = {
  name: 'session.webRequest',
  async run(t, ctx) {
    const { session } = ctx.electron;
    const webRequest = session.defaultSession.webRequest;
    const base = ctx.serverURL;

    // Each check installs the listeners it needs and takes them off again, so
    // one check cannot change what another one sees.
    const clearAll = () => {
      for (const name of ['onBeforeRequest', 'onBeforeSendHeaders', 'onHeadersReceived',
        'onSendHeaders', 'onResponseStarted', 'onCompleted', 'onErrorOccurred'])
        webRequest[name](null);
    };

    await t.checkAsync('onBeforeRequest sees a page load', async () => {
      const seen = [];
      webRequest.onBeforeRequest({ urls: ['*://*/*'] }, (details, callback) => {
        seen.push(details.url);
        callback({});
      });
      await ctx.window.loadURL(`${base}/page`);
      clearAll();
      return assert(seen.some((url) => url.indexOf('/page') !== -1),
        `${seen.length} request(s), including the page`);
    });

    await t.checkAsync('details carry a method and a resource type', async () => {
      let pageDetails = null;
      webRequest.onBeforeRequest({ urls: ['*://*/*'] }, (details, callback) => {
        if (details.url.indexOf('/page') !== -1) pageDetails = details;
        callback({});
      });
      await ctx.window.loadURL(`${base}/page`);
      clearAll();
      return assert(pageDetails && pageDetails.method === 'GET' &&
        typeof pageDetails.resourceType === 'string',
        pageDetails ? `${pageDetails.method} ${pageDetails.resourceType}` : 'no details');
    });

    await t.checkAsync('cancelling a subresource really stops it loading', async () => {
      webRequest.onBeforeRequest({ urls: ['*://*/*'] }, (details, callback) => {
        callback({ cancel: details.url.indexOf('/asset.png') !== -1 });
      });
      await ctx.window.loadURL(`${base}/page`);
      const width = await ctx.window.webContents.executeJavaScript(
        'new Promise(function(r){var i=document.getElementById("asset");' +
        'if(i.complete)return r(i.naturalWidth);' +
        'i.onload=function(){r(i.naturalWidth)};i.onerror=function(){r(0)};' +
        'setTimeout(function(){r(i.naturalWidth)},3000)})');
      clearAll();
      return assertEqual(width, 0, 'the cancelled image width');
    });

    await t.checkAsync('the same page loads the image when nothing cancels it', async () => {
      await ctx.window.loadURL(`${base}/page`);
      const width = await ctx.window.webContents.executeJavaScript(
        'new Promise(function(r){var i=document.getElementById("asset");' +
        'if(i.complete)return r(i.naturalWidth);' +
        'i.onload=function(){r(i.naturalWidth)};i.onerror=function(){r(0)};' +
        'setTimeout(function(){r(i.naturalWidth)},3000)})');
      return assertEqual(width, 4, 'the image width');
    });

    await t.checkAsync('a redirect sends the request somewhere else', async () => {
      webRequest.onBeforeRequest({ urls: ['*://*/*'] }, (details, callback) => {
        if (details.url.indexOf('/missing.png') !== -1) {
          callback({ redirectURL: `${base}/asset.png` });
          return;
        }
        callback({});
      });
      await ctx.window.loadURL(`${base}/redirect-page`);
      const width = await ctx.window.webContents.executeJavaScript(
        'new Promise(function(r){var i=document.getElementById("asset");' +
        'if(i.complete)return r(i.naturalWidth);' +
        'i.onload=function(){r(i.naturalWidth)};i.onerror=function(){r(0)};' +
        'setTimeout(function(){r(i.naturalWidth)},3000)})');
      clearAll();
      return assertEqual(width, 4, 'the redirected image width');
    });

    await t.checkAsync('a rewritten request header reaches the server', async () => {
      webRequest.onBeforeSendHeaders({ urls: ['*://*/*'] }, (details, callback) => {
        callback({ requestHeaders: { ...details.requestHeaders, 'X-Api-Test': 'rewritten' } });
      });
      await ctx.window.loadURL(`${base}/echo-headers`);
      const body = await ctx.window.webContents.executeJavaScript('document.body.textContent');
      clearAll();
      const headers = JSON.parse(body);
      return assertEqual(headers['x-api-test'], 'rewritten', 'the header the server saw');
    });

    await t.checkAsync('onHeadersReceived sees the status and headers', async () => {
      let received = null;
      webRequest.onHeadersReceived({ urls: ['*://*/*'] }, (details, callback) => {
        if (details.url.indexOf('/page') !== -1) received = details;
        callback({});
      });
      await ctx.window.loadURL(`${base}/page`);
      clearAll();
      return assert(received && received.statusCode === 200 && received.responseHeaders,
        received ? `status ${received.statusCode}` : 'no headers seen');
    });

    await t.checkAsync('onCompleted reports the finished load', async () => {
      let completed = 0;
      webRequest.onCompleted({ urls: ['*://*/*'] }, () => { completed += 1; });
      await ctx.window.loadURL(`${base}/page`);
      clearAll();
      return assert(completed > 0, `${completed} completion(s)`);
    });

    await t.checkAsync('a filter keeps unrelated URLs out of the listener', async () => {
      let calls = 0;
      webRequest.onBeforeRequest({ urls: ['*://nothing-matches-this.invalid/*'] }, (details, callback) => {
        calls += 1;
        callback({});
      });
      await ctx.window.loadURL(`${base}/page`);
      clearAll();
      return assertEqual(calls, 0, 'calls for a non-matching filter');
    });

    await t.checkAsync('removing a listener stops the calls', async () => {
      let calls = 0;
      webRequest.onBeforeRequest({ urls: ['*://*/*'] }, (details, callback) => {
        calls += 1;
        callback({});
      });
      webRequest.onBeforeRequest(null);
      await ctx.window.loadURL(`${base}/page`);
      return assertEqual(calls, 0, 'calls after removal');
    });
  },
};
