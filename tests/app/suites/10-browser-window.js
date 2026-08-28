'use strict';

const { assert, assertEqual, waitForEvent } = require('../harness');

module.exports = {
  name: 'BrowserWindow',
  async run(t, ctx) {
    const { BrowserWindow } = ctx.electron;
    const window = ctx.window;

    t.check('the window is listed', () => assert(
      BrowserWindow.getAllWindows().includes(window), 'listed'));

    t.check('fromId finds it', () => assert(BrowserWindow.fromId(window.id) === window, 'found'));

    t.check('fromWebContents finds it', () => assert(
      BrowserWindow.fromWebContents(window.webContents) === window, 'found'));

    t.check('bounds round trip', () => {
      window.setBounds({ x: 60, y: 70, width: 500, height: 400 });
      const bounds = window.getBounds();
      return assert(bounds.width === 500 && bounds.height === 400 && bounds.x === 60,
        JSON.stringify(bounds));
    });

    t.check('size round trips', () => {
      window.setSize(520, 410);
      const [width, height] = window.getSize();
      return assert(width === 520 && height === 410, `${width}x${height}`);
    });

    t.check('position round trips', () => {
      window.setPosition(80, 90);
      const [x, y] = window.getPosition();
      return assert(x === 80 && y === 90, `${x},${y}`);
    });

    t.check('content bounds sit inside the window', () => {
      const content = window.getContentBounds();
      return assert(content.height > 0 && content.height <= window.getBounds().height,
        JSON.stringify(content));
    });

    t.check('content size round trips', () => {
      window.setContentSize(480, 360);
      const [width, height] = window.getContentSize();
      return assert(width === 480 && height === 360, `${width}x${height}`);
    });

    t.check('the title round trips', () => {
      window.setTitle('API Test Window');
      return assertEqual(window.getTitle(), 'API Test Window', 'title');
    });

    t.check('minimum size round trips', () => {
      window.setMinimumSize(300, 200);
      const [width, height] = window.getMinimumSize();
      return assert(width === 300 && height === 200, `${width}x${height}`);
    });

    t.check('maximum size round trips', () => {
      window.setMaximumSize(1200, 900);
      const [width, height] = window.getMaximumSize();
      window.setMaximumSize(0, 0);
      return assert(width === 1200 && height === 900, `${width}x${height}`);
    });

    t.check('always on top toggles', () => {
      window.setAlwaysOnTop(true);
      const on = window.isAlwaysOnTop();
      window.setAlwaysOnTop(false);
      return assert(on && !window.isAlwaysOnTop(), 'toggles');
    });

    t.check('the window shows', () => {
      window.showInactive();
      return assert(window.isVisible(), 'shown');
    });

    t.check('resizable toggles', () => {
      window.setResizable(false);
      const off = window.isResizable();
      window.setResizable(true);
      return assert(!off && window.isResizable(), 'toggles');
    });

    t.check('full screen capability toggles', () => {
      window.setFullScreenable(false);
      const off = window.isFullScreenable();
      window.setFullScreenable(true);
      return assert(!off && window.isFullScreenable(), 'toggles');
    });

    t.check('closable and minimizable are reported', () => assert(
      typeof window.isClosable() === 'boolean' && typeof window.isMinimizable() === 'boolean',
      `closable=${window.isClosable()} minimizable=${window.isMinimizable()}`));

    t.check('opacity round trips', () => {
      window.setOpacity(0.5);
      const value = window.getOpacity();
      window.setOpacity(1);
      return assert(Math.abs(value - 0.5) < 0.01, `${value}`);
    });

    t.check('the edited marker toggles', () => {
      window.setDocumentEdited(true);
      const edited = window.isDocumentEdited();
      window.setDocumentEdited(false);
      return assert(edited && !window.isDocumentEdited(), 'toggles');
    });

    t.check('content protection reports a change', () => {
      let seen = false;
      window.once('-content-protection-changed', () => { seen = true; });
      window.setContentProtection(true);
      const on = window.isContentProtected();
      window.setContentProtection(false);
      return assert(seen && on && !window.isContentProtected(), 'event fired and flag cleared');
    });

    t.check('vibrancy is applied and cleared', () => {
      window.setVibrancy('dark');
      window.setVibrancy(null);
      return 'applied and cleared';
    });

    t.check('a background colour is accepted', () => {
      window.setBackgroundColor('#202020');
      return 'set';
    });

    t.check('a touch bar is kept even with no hardware to show it', () => {
      const { TouchBar } = ctx.electron;
      const bar = new TouchBar({ items: [new TouchBar.TouchBarLabel({ label: 'Hello' })] });
      window.setTouchBar(bar);
      return assert(window.getTouchBar() === bar, 'kept');
    });

    await t.checkAsync('a hidden title bar gives the page the whole window', async () => {
      const { BrowserWindow } = ctx.electron;
      const hidden = new BrowserWindow({
        width: 400, height: 300, show: false, titleBarStyle: 'hiddenInset',
      });
      const bounds = hidden.getBounds();
      const content = hidden.getContentBounds();
      hidden.destroy();
      return assert(
        bounds.height === content.height && bounds.width === content.width,
        `window ${bounds.width}x${bounds.height}, content ${content.width}x${content.height}`);
    });

    await t.checkAsync('an ordinary window keeps a title bar above its content', async () => {
      const { BrowserWindow } = ctx.electron;
      const framed = new BrowserWindow({ width: 400, height: 300, show: false });
      const bounds = framed.getBounds();
      const content = framed.getContentBounds();
      framed.destroy();
      return assert(content.height < bounds.height,
        `content ${content.height} inside window ${bounds.height}`);
    });

    await t.checkAsync('app-region CSS becomes a region the engine reports', async () => {
      // The engine drops -webkit-app-region, so the runtime rewrites it to the
      // property this engine does implement. Without that a window with no
      // title bar of its own could not be moved at all.
      const { BrowserWindow } = ctx.electron;
      const hidden = new BrowserWindow({
        width: 400, height: 300, show: true, titleBarStyle: 'hidden',
      });
      await hidden.loadURL(`${ctx.serverURL}/drag-region-page`);
      await new Promise((resolve) => setTimeout(resolve, 1200));
      const regions = await hidden.webContents.executeJavaScript(`({
        bar: getComputedStyle(document.getElementById('bar'))
          .getPropertyValue('-webkit-dashboard-region'),
        button: getComputedStyle(document.getElementById('btn'))
          .getPropertyValue('-webkit-dashboard-region')
      })`);
      hidden.destroy();
      return assert(
        /dashboard-region\(drag/.test(regions.bar) &&
        /dashboard-region\(control/.test(regions.button),
        `bar=${regions.bar.trim()} button=${regions.button.trim()}`);
    }, 40000);

    await t.checkAsync('a region set from script becomes one the engine reports', async () => {
      const { BrowserWindow } = ctx.electron;
      const hidden = new BrowserWindow({
        width: 400, height: 300, show: true, titleBarStyle: 'hidden',
      });
      await hidden.loadURL(`${ctx.serverURL}/drag-region-page`);
      await new Promise((resolve) => setTimeout(resolve, 800));
      const result = await hidden.webContents.executeJavaScript(`(function () {
        var el = document.createElement('div');
        el.id = 'scripted';
        document.body.appendChild(el);
        el.style.webkitAppRegion = 'drag';
        var viaProperty = getComputedStyle(el).getPropertyValue('-webkit-dashboard-region');
        var other = document.createElement('div');
        document.body.appendChild(other);
        other.style.setProperty('-webkit-app-region', 'no-drag');
        return { viaProperty: viaProperty,
                 viaSetProperty: getComputedStyle(other)
                   .getPropertyValue('-webkit-dashboard-region') };
      })()`);
      hidden.destroy();
      return assert(
        /dashboard-region\(drag/.test(result.viaProperty) &&
        /dashboard-region\(control/.test(result.viaSetProperty),
        `property=${result.viaProperty.trim()} setProperty=${result.viaSetProperty.trim()}`);
    }, 40000);

    await t.checkAsync('minimise and restore report themselves', async () => {
      const minimized = waitForEvent(window, 'minimize', 4000);
      window.minimize();
      await minimized;
      const wasMinimized = window.isMinimized();
      const restored = waitForEvent(window, 'restore', 4000);
      window.restore();
      await restored;
      return assert(wasMinimized && !window.isMinimized(), 'minimised then restored');
    });

    await t.checkAsync('a moved window reports its new position', async () => {
      const moved = waitForEvent(window, 'move', 4000);
      window.setPosition(120, 130);
      await moved;
      const [x, y] = window.getPosition();
      return assert(x === 120 && y === 130, `${x},${y}`);
    });

    await t.checkAsync('a second window is independent and closes', async () => {
      const other = new BrowserWindow({ width: 320, height: 240, show: false });
      const listed = BrowserWindow.getAllWindows().includes(other);
      const differentId = other.id !== window.id;
      const closed = waitForEvent(other, 'closed', 4000);
      other.destroy();
      await closed;
      return assert(listed && differentId && other.isDestroyed() &&
        !BrowserWindow.getAllWindows().includes(other), 'created, listed, destroyed and delisted');
    });
  },
};
