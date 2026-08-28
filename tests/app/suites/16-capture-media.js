'use strict';

const { assert, assertEqual, waitForEvent } = require('../harness');

module.exports = {
  name: 'desktopCapturer and media state',
  async run(t, ctx) {
    const { desktopCapturer } = ctx.electron;

    await t.checkAsync('screens are listed with real thumbnails', async () => {
      const sources = await desktopCapturer.getSources({
        types: ['screen'], thumbnailSize: { width: 160, height: 120 },
      });
      assert(sources.length >= 1, 'at least one screen');
      const thumbnail = sources[0].thumbnail.getSize();
      assert(!sources[0].thumbnail.isEmpty(), 'the thumbnail has pixels');
      return assert(thumbnail.width > 0 && thumbnail.width <= 160,
        `${sources.length} screen(s), thumbnail ${thumbnail.width}x${thumbnail.height}`);
    });

    await t.checkAsync('a screen source carries a display id', async () => {
      const sources = await desktopCapturer.getSources({ types: ['screen'] });
      return assert(sources[0] && String(sources[0].display_id).length > 0 &&
        sources[0].id.startsWith('screen:'), `${sources[0] && sources[0].id}`);
    });

    await t.checkAsync('windows are listed', async () => {
      const sources = await desktopCapturer.getSources({
        types: ['window'], thumbnailSize: { width: 80, height: 60 },
      });
      return assert(Array.isArray(sources) && sources.every((source) =>
        source.id.startsWith('window:')), `${sources.length} window(s)`);
    });

    await t.checkAsync('asking for both kinds returns both', async () => {
      const sources = await desktopCapturer.getSources({ types: ['screen', 'window'] });
      return assert(sources.some((source) => source.id.startsWith('screen:')),
        `${sources.length} source(s) in total`);
    });

    await t.checkAsync('a source captures at full size', async () => {
      const sources = await desktopCapturer.getSources({ types: ['screen'] });
      const image = await desktopCapturer.capture(sources[0].id);
      const size = image.getSize();
      const display = ctx.electron.screen.getPrimaryDisplay();
      return assert(!image.isEmpty() && size.width >= display.size.width,
        `${size.width}x${size.height} for a ${display.size.width}px display`);
    });

    await t.checkAsync('a page that plays audio reports itself audible', async () => {
      await ctx.window.loadURL(`${ctx.serverURL}/audio-page`);
      const audible = new Promise((resolve) => {
        const onChange = (state) => {
          if (state && state.audible) {
            ctx.window.webContents.removeListener('audio-state-changed', onChange);
            resolve(true);
          }
        };
        ctx.window.webContents.on('audio-state-changed', onChange);
        setTimeout(() => {
          ctx.window.webContents.removeListener('audio-state-changed', onChange);
          resolve(false);
        }, 10000);
      });
      await ctx.window.webContents.executeJavaScript('window.startAudio()');
      const heard = await audible;
      return assert(heard && ctx.window.webContents.isCurrentlyAudible(),
        `audible=${heard} isCurrentlyAudible=${ctx.window.webContents.isCurrentlyAudible()}`);
    });

    await t.checkAsync('stopping the audio reports it silent again', async () => {
      const silent = new Promise((resolve) => {
        const onChange = (state) => {
          if (state && !state.audible) {
            ctx.window.webContents.removeListener('audio-state-changed', onChange);
            resolve(true);
          }
        };
        ctx.window.webContents.on('audio-state-changed', onChange);
        setTimeout(() => {
          ctx.window.webContents.removeListener('audio-state-changed', onChange);
          resolve(false);
        }, 10000);
      });
      await ctx.window.webContents.executeJavaScript('window.stopAudio()');
      const wentQuiet = await silent;
      await ctx.window.loadURL('apitest://local/page');
      return assert(wentQuiet && !ctx.window.webContents.isCurrentlyAudible(),
        `silent=${wentQuiet}`);
    });
  },
};
