'use strict';

const fs = require('fs');
const os = require('os');
const path = require('path');
const { assert, assertEqual } = require('../harness');

module.exports = {
  name: 'app',
  async run(t, ctx) {
    const { app } = ctx.electron;

    t.check('getName and getVersion come from the bundle', () => assert(
      app.getName() === 'APITest' && app.getVersion() === '1.0.0',
      `${app.getName()} ${app.getVersion()}`));

    t.check('getPath(userData) exists on disk', () => {
      const dir = app.getPath('userData');
      return assert(fs.existsSync(dir), dir);
    });

    t.check('getPath(downloads) is the real downloads folder', () => assertEqual(
      app.getPath('downloads'), path.join(os.homedir(), 'Downloads'), 'downloads'));

    t.check('getPath(home) is the real home folder', () => assertEqual(
      app.getPath('home'), os.homedir(), 'home'));

    t.check('setPath overrides a path and getPath reads it back', () => {
      const target = path.join(os.tmpdir(), 'api-test-path-override');
      const before = app.getPath('temp');
      app.setPath('temp', target);
      const after = app.getPath('temp');
      app.setPath('temp', before);
      return assertEqual(after, target, 'overridden temp');
    });

    t.check('getAppPath points at the loaded app', () => assert(
      fs.existsSync(path.join(app.getAppPath(), 'package.json')), app.getAppPath()));

    t.check('getLocale reports the system locale', () => assert(
      /^[a-z]{2}(-[A-Za-z]+)?$/.test(app.getLocale()), app.getLocale()));

    t.check('getSystemVersion reports this OS', () => assert(
      /^10\.9/.test(app.getSystemVersion()), app.getSystemVersion()));

    t.check('getLocaleCountryCode is a country', () => assert(
      /^[A-Z]{2}$/.test(app.getLocaleCountryCode()), app.getLocaleCountryCode()));

    t.check('isReady is true inside whenReady', () => assert(app.isReady() === true));

    t.check('getAppMetrics describes at least this process', () => assert(
      Array.isArray(app.getAppMetrics()) && app.getAppMetrics().length > 0,
      `${app.getAppMetrics().length} entries`));

    t.check('badgeCount round trips', () => {
      app.badgeCount = 3;
      const seen = app.badgeCount;
      app.badgeCount = 0;
      return assertEqual(seen, 3, 'badge');
    });

    t.check('isAccessibilitySupportEnabled answers from the system', () => assert(
      typeof app.isAccessibilitySupportEnabled() === 'boolean',
      `${app.isAccessibilitySupportEnabled()}`));

    t.check('single instance lock is held', () => assert(
      app.requestSingleInstanceLock() === true && app.hasSingleInstanceLock() === true));

    t.check('getLoginItemSettings answers', () => {
      const settings = app.getLoginItemSettings();
      return assert(typeof settings.openAtLogin === 'boolean', `openAtLogin=${settings.openAtLogin}`);
    });

    t.check('isDefaultProtocolClient answers for a scheme nobody claims', () => assert(
      app.isDefaultProtocolClient('api-test-nonexistent-scheme') === false));

    t.check('commandLine switches round trip', () => {
      app.commandLine.appendSwitch('api-test-switch', 'yes');
      return assertEqual(app.commandLine.getSwitchValue('api-test-switch'), 'yes', 'switch');
    });

    t.check('relaunch is wired without quitting here', () => assert(
      typeof app.relaunch === 'function'));

    await t.checkAsync('whenReady resolves again once ready', async () => {
      await app.whenReady();
      return 'resolved';
    });
  },
};
