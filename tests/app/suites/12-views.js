'use strict';

const { assert, assertEqual } = require('../harness');

module.exports = {
  name: 'BrowserView and WebContentsView',
  async run(t, ctx) {
    const { BrowserView, WebContentsView } = ctx.electron;
    const window = ctx.window;

    await t.checkAsync('a view loads its own page inside the window', async () => {
      const view = new BrowserView({ webPreferences: {} });
      window.addBrowserView(view);
      view.setBounds({ x: 10, y: 20, width: 200, height: 100 });
      await view.webContents.loadURL('apitest://local/page');
      const bounds = view.getBounds();
      const body = await view.webContents.executeJavaScript('document.body.id');
      window.removeBrowserView(view);
      view.destroy();
      return assert(
        bounds.width === 200 && bounds.height === 100 && bounds.x === 10 && bounds.y === 20 &&
        body === 'served', `${JSON.stringify(bounds)} body=${body}`);
    });

    await t.checkAsync('a view has its own web contents, separate from the window', async () => {
      const view = new BrowserView();
      window.addBrowserView(view);
      await view.webContents.loadURL('apitest://local/plain');
      await window.loadURL('apitest://local/page');
      const viewText = await view.webContents.executeJavaScript('document.body.textContent');
      const windowBody = await window.webContents.executeJavaScript('document.body.id');
      window.removeBrowserView(view);
      view.destroy();
      return assert(/plain text body/.test(viewText) && windowBody === 'served',
        'the two pages stayed separate');
    });

    t.check('the window tracks the views it holds', () => {
      const view = new BrowserView();
      window.addBrowserView(view);
      const listed = window.getBrowserViews().includes(view);
      window.removeBrowserView(view);
      const cleared = window.getBrowserViews().length === 0;
      view.destroy();
      return assert(listed && cleared, `listed=${listed} cleared=${cleared}`);
    });

    t.check('adding the same view twice does not duplicate it', () => {
      const view = new BrowserView();
      window.addBrowserView(view);
      window.addBrowserView(view);
      const count = window.getBrowserViews().length;
      window.removeBrowserView(view);
      view.destroy();
      return assertEqual(count, 1, 'views held');
    });

    t.check('setBrowserView replaces what was there', () => {
      const first = new BrowserView();
      const second = new BrowserView();
      window.setBrowserView(first);
      window.setBrowserView(second);
      const views = window.getBrowserViews();
      const onlySecond = views.length === 1 && views[0] === second;
      window.setBrowserView(null);
      first.destroy();
      second.destroy();
      return assert(onlySecond, 'only the second view remained');
    });

    t.check('auto resize is accepted', () => {
      const view = new BrowserView();
      window.addBrowserView(view);
      view.setAutoResize({ width: true, height: true });
      window.removeBrowserView(view);
      view.destroy();
      return 'set';
    });

    await t.checkAsync('a WebContentsView attaches through the content view', async () => {
      const view = new WebContentsView({ webPreferences: {} });
      window.contentView.addChildView(view);
      view.setBounds({ x: 0, y: 0, width: 100, height: 100 });
      await view.webContents.loadURL('apitest://local/page');
      const attached = window.getBrowserViews().includes(view);
      const body = await view.webContents.executeJavaScript('document.body.id');
      window.contentView.removeChildView(view);
      view.destroy();
      return assert(attached && body === 'served', `attached=${attached} body=${body}`);
    });

    t.check('a destroyed view says so', () => {
      const view = new BrowserView();
      view.destroy();
      return assert(view.isDestroyed(), 'destroyed');
    });
  },
};
