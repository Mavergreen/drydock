'use strict';

const { assert, assertEqual } = require('../harness');

module.exports = {
  name: 'protocol',
  async run(t, ctx) {
    const { protocol } = ctx.electron;

    t.check('the scheme the suites load from is registered', () => assert(
      protocol.isProtocolRegistered('apitest'), 'registered'));

    t.check('a string protocol registers', () => {
      protocol.registerStringProtocol('apiteststr', (request, callback) => {
        callback({ mimeType: 'text/html', data: '<body id="fromstring">s</body>' });
      });
      return assert(protocol.isProtocolRegistered('apiteststr'), 'registered');
    });

    t.check('a buffer protocol registers', () => {
      protocol.registerBufferProtocol('apitestbuf', (request, callback) => {
        callback({ mimeType: 'text/html', data: Buffer.from('<body id="frombuffer">b</body>') });
      });
      return assert(protocol.isProtocolRegistered('apitestbuf'), 'registered');
    });

    await t.checkAsync('a page really loads through a registered scheme', async () => {
      await ctx.window.loadURL('apiteststr://local/page');
      const fromString = await ctx.window.webContents.executeJavaScript('document.body.id');
      assertEqual(fromString, 'fromstring', 'body id');
      await ctx.window.loadURL('apitest://local/page');
      const body = await ctx.window.webContents.executeJavaScript('document.body.id');
      return assertEqual(body, 'served', 'body id');
    });

    await t.checkAsync('the handler sees the URL that was asked for', async () => {
      await ctx.window.loadURL('apitest://local/plain');
      const text = await ctx.window.webContents.executeJavaScript('document.body.textContent');
      return assert(/plain text body/.test(text), text.trim().slice(0, 40));
    });

    await t.checkAsync('a buffer response loads', async () => {
      await ctx.window.loadURL('apitestbuf://local/page');
      const body = await ctx.window.webContents.executeJavaScript('document.body.id');
      return assertEqual(body, 'frombuffer', 'body id');
    });

    t.check('unregistering takes the scheme away', () => {
      protocol.registerStringProtocol('apitesttemp', (request, callback) =>
        callback({ data: 'temporary' }));
      const before = protocol.isProtocolRegistered('apitesttemp');
      protocol.unregisterProtocol('apitesttemp');
      return assert(before && !protocol.isProtocolRegistered('apitesttemp'), 'registered then gone');
    });

    t.check('an unregistered scheme is not claimed', () => assert(
      protocol.isProtocolRegistered('apitest-never-registered') === false));

    t.check('schemes can be declared privileged', () => {
      protocol.registerSchemesAsPrivileged([
        { scheme: 'apitestpriv', privileges: { standard: true, secure: true } },
      ]);
      return 'accepted';
    });
  },
};
