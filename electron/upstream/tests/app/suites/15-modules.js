'use strict';

const fs = require('fs');
const os = require('os');
const path = require('path');
const { assert, assertEqual, wait } = require('../harness');

module.exports = {
  name: 'MessageChannel, utilityProcess, TouchBar, webFrameMain',
  async run(t, ctx) {
    const { MessageChannelMain, MessagePortMain, utilityProcess, TouchBar, ShareMenu,
      webFrameMain } = ctx.electron;

    await t.checkAsync('a channel delivers in both directions', async () => {
      const { port1, port2 } = new MessageChannelMain();
      const received = [];
      port1.on('message', (event) => received.push(`1:${event.data}`));
      port2.on('message', (event) => received.push(`2:${event.data}`));
      port1.postMessage('ping');
      port2.postMessage('pong');
      await wait(30);
      port1.close();
      return assert(received.includes('2:ping') && received.includes('1:pong'), received.join(','));
    });

    await t.checkAsync('messages wait until the port is started', async () => {
      const { port1, port2 } = new MessageChannelMain();
      port2.postMessage('early');
      await wait(20);
      let seen = null;
      port1.on('message', (event) => { seen = event.data; });
      await wait(20);
      return assertEqual(seen, 'early', 'queued message');
    });

    await t.checkAsync('start delivers what was queued', async () => {
      const { port1, port2 } = new MessageChannelMain();
      const received = [];
      port1.addListener('message', (event) => received.push(event.data));
      port2.postMessage('first');
      port2.postMessage('second');
      port1.start();
      await wait(30);
      return assertEqual(received.join(','), 'first,second', 'delivered in order');
    });

    await t.checkAsync('closing one end closes the other', async () => {
      const { port1, port2 } = new MessageChannelMain();
      let closed = false;
      port2.on('close', () => { closed = true; });
      port1.close();
      await wait(20);
      return assert(closed, 'the peer was closed too');
    });

    await t.checkAsync('a closed port delivers nothing more', async () => {
      const { port1, port2 } = new MessageChannelMain();
      const received = [];
      port1.on('message', (event) => received.push(event.data));
      port2.postMessage('before');
      await wait(20);
      port2.close();
      port2.postMessage('after');
      await wait(20);
      return assertEqual(received.join(','), 'before', 'only what was sent while open');
    });

    t.check('a port is a MessagePortMain', () => {
      const { port1 } = new MessageChannelMain();
      const ok = port1 instanceof MessagePortMain;
      port1.close();
      return assert(ok, 'instance of the exported class');
    });

    await t.checkAsync('a utility process answers a message', async () => {
      const scriptPath = path.join(ctx.tmpDir, 'child-echo.js');
      fs.writeFileSync(scriptPath,
        "process.on('message', (m) => { process.send('child:' + m); });\n");
      const child = utilityProcess.fork(scriptPath);
      const reply = await new Promise((resolve) => {
        child.on('message', resolve);
        setTimeout(() => resolve(null), 8000);
        child.postMessage('hello');
      });
      child.kill();
      return assertEqual(reply, 'child:hello', 'reply');
    });

    await t.checkAsync('a utility process reports its exit', async () => {
      const scriptPath = path.join(ctx.tmpDir, 'child-exit.js');
      fs.writeFileSync(scriptPath, 'process.exit(7);\n');
      const child = utilityProcess.fork(scriptPath);
      const code = await new Promise((resolve) => {
        child.on('exit', resolve);
        setTimeout(() => resolve(null), 8000);
      });
      return assertEqual(code, 7, 'exit code');
    });

    await t.checkAsync('a utility process has a real pid that goes away when killed', async () => {
      const scriptPath = path.join(ctx.tmpDir, 'child-idle.js');
      fs.writeFileSync(scriptPath, 'setInterval(() => {}, 1000);\n');
      const child = utilityProcess.fork(scriptPath);
      await wait(300);
      const pid = child.pid;
      const aliveBefore = (() => { try { process.kill(pid, 0); return true; } catch (e) { return false; } })();
      child.kill();
      await wait(500);
      const aliveAfter = (() => { try { process.kill(pid, 0); return true; } catch (e) { return false; } })();
      return assert(typeof pid === 'number' && aliveBefore && !aliveAfter,
        `pid ${pid} ran and then stopped`);
    });

    t.check('a touch bar keeps its items', () => {
      const button = new TouchBar.TouchBarButton({ label: 'Go', click: () => {} });
      const bar = new TouchBar({ items: [button, new TouchBar.TouchBarSpacer({ size: 'small' })] });
      return assert(bar.items.length === 2 && button.label === 'Go', `${bar.items.length} items`);
    });

    t.check('changing an item reports a change to its bar', () => {
      const button = new TouchBar.TouchBarButton({ label: 'Go' });
      const bar = new TouchBar({ items: [button] });
      let changed = false;
      bar.on('change', () => { changed = true; });
      button.label = 'Stop';
      return assert(changed && button.label === 'Stop', `label is now ${button.label}`);
    });

    t.check('every touch bar item type constructs', () => {
      const types = ['TouchBarButton', 'TouchBarLabel', 'TouchBarColorPicker', 'TouchBarSlider',
        'TouchBarSpacer', 'TouchBarSegmentedControl', 'TouchBarPopover', 'TouchBarGroup',
        'TouchBarScrubber', 'TouchBarOtherItemsProxy'];
      const missing = types.filter((name) => {
        try { return !new TouchBar[name]({}); } catch (err) { return true; }
      });
      return assert(missing.length === 0, `${types.length} types construct`);
    });

    t.check('a share menu is built from its items', () => {
      const menu = new ShareMenu({ texts: ['hello'], urls: ['https://example.com/'] });
      return assert(typeof menu.popup === 'function' && menu.sharingItem.texts[0] === 'hello',
        'built');
    });

    t.check('webFrameMain finds the frame by its ids', () => {
      const frame = ctx.window.webContents.mainFrame;
      return assert(webFrameMain.fromId(frame.processId, frame.routingId) === frame, 'found');
    });

    t.check('webFrameMain answers nothing for ids that do not exist', () => assert(
      webFrameMain.fromId(999999, 999999) === null, 'null for an unknown frame'));
  },
};
