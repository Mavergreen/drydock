'use strict';

const { assert, assertEqual } = require('../harness');

module.exports = {
  name: 'Menu, globalShortcut, Tray',
  async run(t, ctx) {
    const { Menu, MenuItem, globalShortcut, Tray, Notification, nativeImage } = ctx.electron;

    // Runs before this suite sets a menu of its own, so what it sees is the
    // menu installed at ready. Without it a command key reaches nothing: AppKit
    // delivers those to a menu item's key equivalent, so an app that never sets
    // a menu would have no Cmd+C, Cmd+V or Cmd+A.
    t.check('a default menu is installed when the app never sets one', () => {
      const menu = Menu.getApplicationMenu();
      const titles = menu ? menu.items.map((item) => item.label) : [];
      return assert(titles.join(',') === 'APITest,Edit,View,Window', titles.join(','));
    });

    t.check('the default Edit menu carries the editing roles', () => {
      const edit = Menu.getApplicationMenu().items.find((item) => item.label === 'Edit');
      const roles = edit.submenu.items.map((item) => String(item.role || '').toLowerCase());
      return assert(['undo', 'redo', 'cut', 'copy', 'paste', 'selectall']
        .every((role) => roles.includes(role)), roles.join(','));
    });

    t.check('a role that names a whole menu brings its own items', () => {
      const menu = Menu.buildFromTemplate([{ label: 'Edit', role: 'editMenu' }]);
      return assert(menu.items[0].submenu && menu.items[0].submenu.items.length > 0,
        `${menu.items[0].submenu ? menu.items[0].submenu.items.length : 0} items`);
    });

    t.check('a template builds a menu tree', () => {
      const menu = Menu.buildFromTemplate([
        { label: 'File', submenu: [{ label: 'Close', accelerator: 'CmdOrCtrl+W', role: 'close' }] },
      ]);
      return assert(menu.items.length === 1 && menu.items[0].submenu.items.length === 1,
        `${menu.items.length} top level, ${menu.items[0].submenu.items.length} in the submenu`);
    });

    t.check('the application menu is set and read back', () => {
      const menu = Menu.buildFromTemplate([{ label: 'APITest', submenu: [{ role: 'quit' }] }]);
      Menu.setApplicationMenu(menu);
      return assert(Menu.getApplicationMenu() === menu, 'set and read back');
    });

    t.check('a menu item keeps the properties it was given', () => {
      const item = new MenuItem({ label: 'Item', type: 'checkbox', checked: true, enabled: false });
      return assert(item.label === 'Item' && item.checked === true && item.enabled === false,
        `${item.label} checked=${item.checked} enabled=${item.enabled}`);
    });

    t.check('append and insert order items', () => {
      const menu = new Menu();
      menu.append(new MenuItem({ label: 'B' }));
      menu.insert(0, new MenuItem({ label: 'A' }));
      menu.append(new MenuItem({ label: 'C' }));
      return assertEqual(menu.items.map((item) => item.label).join(','), 'A,B,C', 'order');
    });

    t.check('a separator is a menu item too', () => {
      const menu = Menu.buildFromTemplate([{ type: 'separator' }, { label: 'After' }]);
      return assertEqual(menu.items[0].type, 'separator', 'first item type');
    });

    t.check('a click handler is kept on the item', () => {
      let clicked = false;
      const item = new MenuItem({ label: 'Click', click: () => { clicked = true; } });
      item.click();
      return assert(clicked, 'handler ran');
    });

    t.check('popup and closePopup are accepted', () => {
      const menu = Menu.buildFromTemplate([{ label: 'Popup item' }]);
      menu.popup({ window: ctx.window, x: 5, y: 5 });
      menu.closePopup();
      return 'shown and closed';
    });

    t.check('a letter shortcut registers and unregisters', () => {
      const accelerator = 'Control+Alt+Shift+K';
      const ok = globalShortcut.register(accelerator, () => {});
      const registered = globalShortcut.isRegistered(accelerator);
      globalShortcut.unregister(accelerator);
      return assert(ok && registered && !globalShortcut.isRegistered(accelerator),
        `register=${ok} isRegistered=${registered}`);
    });

    t.check('a function key registers', () => {
      const accelerator = 'Control+Alt+Shift+F19';
      const ok = globalShortcut.register(accelerator, () => {});
      globalShortcut.unregister(accelerator);
      return assert(ok, 'F19 bound');
    });

    t.check('a key the system cannot bind is refused', () => assert(
      globalShortcut.register('Control+Alt+NotAKey', () => {}) === false,
      'refused rather than claimed'));

    t.check('unregisterAll clears everything', () => {
      globalShortcut.register('Control+Alt+Shift+F18', () => {});
      globalShortcut.unregisterAll();
      return assert(!globalShortcut.isRegistered('Control+Alt+Shift+F18'), 'cleared');
    });

    t.check('a tray item is created and destroyed', () => {
      const tray = new Tray(nativeImage.createEmpty());
      tray.setToolTip('api test');
      tray.setContextMenu(Menu.buildFromTemplate([{ label: 'Item' }]));
      tray.destroy();
      return assert(tray.isDestroyed(), 'destroyed');
    });

    t.check('notifications are supported', () => assertEqual(
      Notification.isSupported(), true, 'isSupported'));

    t.check('a notification carries its own text', () => {
      const note = new Notification({ title: 'Title', body: 'Body' });
      return assert(note.title === 'Title' && note.body === 'Body', `${note.title}/${note.body}`);
    });
  },
};
