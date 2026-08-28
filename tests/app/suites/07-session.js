'use strict';

const { assert, assertEqual } = require('../harness');

module.exports = {
  name: 'session and cookies',
  async run(t, ctx) {
    const { session } = ctx.electron;
    const store = session.defaultSession;

    t.check('the default session is what an empty partition returns', () => assert(
      store === session.fromPartition(''), 'shared with fromPartition("")'));

    t.check('each partition is its own session', () => assert(
      session.fromPartition('persist:a') !== session.fromPartition('persist:b'),
      'distinct per partition'));

    t.check('the same partition returns the same session', () => assert(
      session.fromPartition('persist:a') === session.fromPartition('persist:a'), 'stable'));

    // Servers branch on this. Announcing the engine's own agent, which names
    // Safari, gets an app treated as something other than the Electron build it
    // is: Bitwarden's edge answers a Safari agent from a shared cache and hands
    // back another account's KDF parameters, so signing in fails with the
    // password reported as wrong.
    t.check('the user agent is the one an Electron build would send', () => {
      const agent = store.getUserAgent();
      return assert(
        /^Mozilla\/5\.0 /.test(agent) && /AppleWebKit\/537\.36/.test(agent) &&
        / Chrome\/[\d.]+ /.test(agent) && / Electron\/[\d.]+ /.test(agent) &&
        !/Version\/[\d.]+ Safari/.test(agent), agent);
    });

    t.check('the app names itself in its user agent', () => assert(
      store.getUserAgent().indexOf('APITest/1.0.0') > 0, store.getUserAgent()));

    // Reporting the right agent through the API is not the same as sending it,
    // so this reads the one the server actually received.
    await t.checkAsync('the page sends that user agent to a server', async () => {
      await ctx.window.loadURL(`${ctx.serverURL}/echo-headers`);
      const body = await ctx.window.webContents.executeJavaScript('document.body.textContent');
      const sent = JSON.parse(body)['user-agent'];
      return assertEqual(sent, store.getUserAgent(), 'the agent the server saw');
    });

    t.check('a user agent override round trips', () => {
      const before = store.getUserAgent();
      store.setUserAgent('APITest/1.0');
      const after = store.getUserAgent();
      store.setUserAgent(before);
      return assertEqual(after, 'APITest/1.0', 'overridden agent');
    });

    await t.checkAsync('cache size is reported', async () => {
      const size = await store.getCacheSize();
      return assert(typeof size === 'number' && size >= 0, `${size} bytes`);
    });

    await t.checkAsync('the cache clears', async () => {
      await store.clearCache();
      return 'cleared';
    });

    await t.checkAsync('storage data clears for one origin only', async () => {
      const mine = 'https://api-test-clear.invalid/';
      const other = 'https://api-test-keep.invalid/';
      await store.cookies.set({ url: mine, name: 'clearme', value: '1' });
      await store.cookies.set({ url: other, name: 'keepme', value: '1' });
      await store.clearStorageData({ origin: mine, storages: ['cookies'] });
      const cleared = await store.cookies.get({ url: mine, name: 'clearme' });
      const kept = await store.cookies.get({ url: other, name: 'keepme' });
      await store.cookies.remove(other, 'keepme');
      return assert(cleared.length === 0 && kept.length === 1,
        `the named origin was cleared and the other kept (${cleared.length}, ${kept.length})`);
    });

    await t.checkAsync('a cookie is set, read back and removed', async () => {
      const url = 'https://api-test.invalid/';
      await store.cookies.set({ url, name: 'apitest', value: 'yes' });
      const found = await store.cookies.get({ url, name: 'apitest' });
      assert(found.length === 1 && found[0].value === 'yes', `read back ${JSON.stringify(found)}`);
      await store.cookies.remove(url, 'apitest');
      const after = await store.cookies.get({ url, name: 'apitest' });
      return assertEqual(after.length, 0, 'cookies left');
    });

    await t.checkAsync('setting a cookie fires the changed event', async () => {
      const url = 'https://api-test-events.invalid/';
      const seen = new Promise((resolve) => {
        const onChange = (event, cookie) => {
          if (cookie && cookie.name === 'apitest-event') {
            store.cookies.removeListener('changed', onChange);
            resolve(cookie);
          }
        };
        store.cookies.on('changed', onChange);
        setTimeout(() => { store.cookies.removeListener('changed', onChange); resolve(null); }, 8000);
      });
      await store.cookies.set({ url, name: 'apitest-event', value: 'fired' });
      const cookie = await seen;
      await store.cookies.remove(url, 'apitest-event');
      return assert(cookie && cookie.value === 'fired', cookie ? cookie.value : 'no event');
    });

    await t.checkAsync('cookies flush to storage', async () => {
      await store.cookies.flushStore();
      return 'flushed';
    });

    t.check('spell checking toggles', () => {
      store.setSpellCheckerEnabled(false);
      const off = store.isSpellCheckerEnabled();
      store.setSpellCheckerEnabled(true);
      return assert(!off && store.isSpellCheckerEnabled(), 'toggles');
    });

    await t.checkAsync('a proxy resolves for a URL', async () => {
      const proxy = await store.resolveProxy('https://example.com/');
      return assert(typeof proxy === 'string' && proxy.length > 0, proxy);
    });
  },
};
