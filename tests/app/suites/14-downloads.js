'use strict';

const fs = require('fs');
const { assert, assertEqual } = require('../harness');

// Downloads are driven end to end against the suite's own HTTP server, so the
// bytes really travel and the file really lands on disk.
module.exports = {
  name: 'downloads',
  async run(t, ctx) {
    const { session } = ctx.electron;
    const store = session.defaultSession;

    // Takes the next download the session starts, and hands back the item.
    const nextDownload = (timeoutMs = 20000) => new Promise((resolve) => {
      const onWillDownload = (event, item) => {
        store.removeListener('will-download', onWillDownload);
        resolve(item);
      };
      store.on('will-download', onWillDownload);
      setTimeout(() => {
        store.removeListener('will-download', onWillDownload);
        resolve(null);
      }, timeoutMs);
    });

    const finished = (item, timeoutMs = 30000) => new Promise((resolve) => {
      const timer = setTimeout(() => resolve('timeout'), timeoutMs);
      item.once('done', (event, state) => { clearTimeout(timer); resolve(state); });
    });

    await t.checkAsync('a download starts and reports what it is', async () => {
      const pending = nextDownload();
      ctx.window.webContents.downloadURL(`${ctx.serverURL}/download`);
      const item = await pending;
      assert(item, 'the session reported will-download');
      const filename = item.getFilename();
      const url = item.getURL();
      const state = await finished(item);
      if (item.getSavePath()) { try { fs.unlinkSync(item.getSavePath()); } catch (err) { /* gone */ } }
      return assert(/api-test-download/.test(filename) && /\/download/.test(url) &&
        state === 'completed', `${filename} from ${url}, ${state}`);
    });

    await t.checkAsync('the bytes land on disk at the reported path', async () => {
      const pending = nextDownload();
      ctx.window.webContents.downloadURL(`${ctx.serverURL}/download`);
      const item = await pending;
      assert(item, 'the session reported will-download');
      const state = await finished(item);
      const savePath = item.getSavePath();
      const size = savePath && fs.existsSync(savePath) ? fs.statSync(savePath).size : -1;
      const received = item.getReceivedBytes();
      if (savePath) { try { fs.unlinkSync(savePath); } catch (err) { /* gone */ } }
      return assert(state === 'completed' && size === ctx.downloadSize && received === size,
        `${size} bytes on disk, ${received} reported, expected ${ctx.downloadSize}`);
    });

    await t.checkAsync('a will-download handler can choose the path', async () => {
      const chosen = `${ctx.tmpDir}/chosen-name.bin`;
      const pending = new Promise((resolve) => {
        const onWillDownload = (event, item) => {
          store.removeListener('will-download', onWillDownload);
          item.setSavePath(chosen);
          resolve(item);
        };
        store.on('will-download', onWillDownload);
        setTimeout(() => { store.removeListener('will-download', onWillDownload); resolve(null); }, 20000);
      });
      ctx.window.webContents.downloadURL(`${ctx.serverURL}/download`);
      const item = await pending;
      assert(item, 'the session reported will-download');
      const state = await finished(item);
      const landed = fs.existsSync(chosen);
      if (landed) fs.unlinkSync(chosen);
      return assert(state === 'completed' && landed, `${state}, at the chosen path: ${landed}`);
    });

    await t.checkAsync('a download can be cancelled', async () => {
      const pending = nextDownload();
      ctx.window.webContents.downloadURL(`${ctx.serverURL}/slow-download`);
      const item = await pending;
      assert(item, 'the session reported will-download');
      item.cancel();
      const state = await finished(item, 15000);
      return assertEqual(state, 'cancelled', 'final state');
    });

    await t.checkAsync('a paused download reports itself paused and then resumes to completion',
      async () => {
        const pending = nextDownload();
        ctx.window.webContents.downloadURL(`${ctx.serverURL}/slow-download`);
        const item = await pending;
        assert(item, 'the session reported will-download');

        // Give the transfer a moment to be underway before interrupting it.
        await new Promise((resolve) => setTimeout(resolve, 700));
        item.pause();
        const paused = item.isPaused();
        const resumable = item.canResume();
        item.resume();
        const state = await finished(item, 40000);
        const savePath = item.getSavePath();
        const size = savePath && fs.existsSync(savePath) ? fs.statSync(savePath).size : -1;
        if (savePath) { try { fs.unlinkSync(savePath); } catch (err) { /* gone */ } }
        return assert(paused && state === 'completed' && size === ctx.slowDownloadSize,
          `paused=${paused} resumable=${resumable} ${state} with ${size} bytes`);
      });

    await t.checkAsync('a download reports progress as it runs', async () => {
      const pending = nextDownload();
      ctx.window.webContents.downloadURL(`${ctx.serverURL}/slow-download`);
      const item = await pending;
      assert(item, 'the session reported will-download');
      let updates = 0;
      item.on('updated', () => { updates += 1; });
      const state = await finished(item, 40000);
      const total = item.getTotalBytes();
      const savePath = item.getSavePath();
      if (savePath) { try { fs.unlinkSync(savePath); } catch (err) { /* gone */ } }
      return assert(state === 'completed' && updates > 0 && total === ctx.slowDownloadSize,
        `${updates} update(s), total ${total}`);
    });
  },
};
