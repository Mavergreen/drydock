'use strict';

const { assert, assertEqual } = require('../harness');

module.exports = {
  name: 'safeStorage, power, systemPreferences',
  async run(t, ctx) {
    const { safeStorage, powerMonitor, powerSaveBlocker, systemPreferences, nativeTheme } = ctx.electron;

    t.check('encryption is available', () => assert(
      safeStorage.isEncryptionAvailable() === true));

    t.check('a string survives encrypt and decrypt', () => {
      const secret = 'hunter2';
      const blob = safeStorage.encryptString(secret);
      assert(Buffer.isBuffer(blob) && blob.length > 0, 'ciphertext produced');
      return assertEqual(safeStorage.decryptString(blob), secret, 'decrypted');
    });

    t.check('the ciphertext is not the plaintext', () => {
      const secret = 'not-in-the-clear';
      const blob = safeStorage.encryptString(secret);
      return assert(blob.toString('binary').indexOf(secret) === -1, 'plaintext is not present');
    });

    t.check('two encryptions of the same text both decrypt', () => {
      const first = safeStorage.decryptString(safeStorage.encryptString('same'));
      const second = safeStorage.decryptString(safeStorage.encryptString('same'));
      return assert(first === 'same' && second === 'same');
    });

    t.check('idle state is one of the documented values', () => assert(
      ['active', 'idle', 'locked', 'unknown'].includes(powerMonitor.getSystemIdleState(60)),
      powerMonitor.getSystemIdleState(60)));

    t.check('idle time is a count of seconds', () => assert(
      powerMonitor.getSystemIdleTime() >= 0, `${powerMonitor.getSystemIdleTime()}s`));

    t.check('thermal state is one of the documented values', () => assert(
      ['unknown', 'nominal', 'fair', 'serious', 'critical']
        .includes(powerMonitor.getCurrentThermalState()), powerMonitor.getCurrentThermalState()));

    t.check('battery power is answered', () => assert(
      typeof powerMonitor.isOnBatteryPower() === 'boolean', `${powerMonitor.isOnBatteryPower()}`));

    t.check('a power save blocker starts and stops', () => {
      const id = powerSaveBlocker.start('prevent-app-suspension');
      const started = powerSaveBlocker.isStarted(id);
      powerSaveBlocker.stop(id);
      return assert(started && !powerSaveBlocker.isStarted(id), 'toggles');
    });

    t.check('two blockers get distinct ids', () => {
      const first = powerSaveBlocker.start('prevent-display-sleep');
      const second = powerSaveBlocker.start('prevent-app-suspension');
      powerSaveBlocker.stop(first);
      powerSaveBlocker.stop(second);
      return assert(first !== second, `${first} and ${second}`);
    });

    t.check('accent colour is a hex colour', () => assert(
      /^[0-9a-fA-F]{6,8}$/.test(systemPreferences.getAccentColor()),
      systemPreferences.getAccentColor()));

    t.check('a system colour is a hex colour', () => assert(
      /^#?[0-9a-fA-F]{6,8}$/.test(systemPreferences.getColor('window-background')),
      systemPreferences.getColor('window-background')));

    t.check('a user default round trips', () => {
      systemPreferences.setUserDefault('ApiTestKey', 'string', 'stored');
      const value = systemPreferences.getUserDefault('ApiTestKey', 'string');
      systemPreferences.removeUserDefault('ApiTestKey');
      const after = systemPreferences.getUserDefault('ApiTestKey', 'string');
      return assert(value === 'stored' && !after, `stored=${value} after removal=${after}`);
    });

    t.check('AppleLanguages reads back as an array', () => assert(
      Array.isArray(systemPreferences.getUserDefault('AppleLanguages', 'array')),
      JSON.stringify(systemPreferences.getUserDefault('AppleLanguages', 'array'))));

    t.check('dark mode is reported', () => assert(
      typeof nativeTheme.shouldUseDarkColors === 'boolean',
      `${nativeTheme.shouldUseDarkColors}`));
  },
};
