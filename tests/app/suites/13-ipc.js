'use strict';

const { assert, assertEqual } = require('../harness');

module.exports = {
  name: 'IPC and the preload',
  async run(t, ctx) {
    const { ipcMain } = ctx.electron;
    // The page has been loaded many times by the suites before this one, and
    // the preload reports on each of them; the most recent report is the one
    // to assert against.
    const findings = ctx.findings || await ctx.preloadFindings(20000);

    t.check('the preload ran and reported back', () => assert(
      findings !== null, 'the preload reported back'));

    t.check('the host bridge is on the page', () => assert(
      findings && /sendSync=function/.test(findings.bridgeShape || ''),
      findings && findings.bridgeShape));

    t.check('ipcRenderer has the shape apps expect', () => assert(
      findings && findings.ipcRendererShape === true));

    t.check('invoke reaches a handle and comes back', () => assertEqual(
      findings && findings.invoke, 'echo:value', 'invoke reply'));

    t.check('sendSync returns the value the main process set', () => assertEqual(
      findings && findings.sendSync, 'sync:ping', 'sendSync reply'));

    t.check('an invoke that throws rejects in the page', () => assert(
      findings && /handler failed on purpose/.test(String(findings.invokeError)),
      findings && String(findings.invokeError)));

    t.check('contextBridge exposed the api', () => assert(
      findings && findings.contextBridge === true, findings && String(findings.contextBridge)));

    t.check('webFrame is present', () => assert(findings && findings.webFrameShape === true));

    t.check('webUtils is present', () => assert(findings && findings.webUtilsShape === true));

    await t.checkAsync('the exposed api is reachable from the page', async () => {
      const value = await ctx.window.webContents.executeJavaScript('window.apiTestBridge.answer()');
      return assertEqual(value, 42, 'answer');
    });

    await t.checkAsync('main sends to the renderer and gets a reply', async () => {
      const reply = await new Promise((resolve) => {
        ipcMain.once('api-test-pong', (event, value) => resolve(value));
        ctx.window.webContents.send('api-test-ping', 'hello');
        setTimeout(() => resolve(null), 6000);
      });
      return assertEqual(reply, 'hello:seen', 'reply');
    });

    await t.checkAsync('the sender identifies its window and frame', async () => {
      const sender = await new Promise((resolve) => {
        ipcMain.once('api-test-pong', (event) => resolve({
          hasSender: !!event.sender,
          hasFrame: !!event.senderFrame,
          frameId: event.frameId,
          sameContents: event.sender === ctx.window.webContents,
        }));
        ctx.window.webContents.send('api-test-ping', 'identify');
        setTimeout(() => resolve(null), 6000);
      });
      return assert(sender && sender.hasSender && sender.hasFrame && sender.sameContents,
        JSON.stringify(sender));
    });

    t.check('listeners are added and removed', () => {
      const handler = () => {};
      ipcMain.on('api-test-channel', handler);
      const count = ipcMain.listenerCount('api-test-channel');
      ipcMain.removeListener('api-test-channel', handler);
      return assert(count === 1 && ipcMain.listenerCount('api-test-channel') === 0,
        `${count} listener while registered`);
    });

    t.check('a handler can be removed', () => {
      ipcMain.handle('api-test-removable', () => 'value');
      ipcMain.removeHandler('api-test-removable');
      return 'registered and removed';
    });

    t.check('handleOnce is accepted', () => {
      ipcMain.handleOnce('api-test-once', () => 'once');
      ipcMain.removeHandler('api-test-once');
      return 'registered';
    });
  },
};
