'use strict';

const { assert, assertEqual } = require('../harness');

module.exports = {
  name: 'clipboard',
  async run(t, ctx) {
    const { clipboard, nativeImage } = ctx.electron;

    t.check('text round trips through the real pasteboard', () => {
      const mark = `api-test-${process.pid}`;
      clipboard.writeText(mark);
      return assertEqual(clipboard.readText(), mark, 'text');
    });

    t.check('html round trips', () => {
      clipboard.writeHTML('<b>hi</b>');
      return assert(/hi/.test(clipboard.readHTML()), clipboard.readHTML().slice(0, 40));
    });

    t.check('rtf round trips', () => {
      clipboard.writeRTF('{\\rtf1\\ansi hello}');
      return assert(/hello/.test(clipboard.readRTF()), clipboard.readRTF().slice(0, 40));
    });

    t.check('bookmark round trips', () => {
      clipboard.writeBookmark('Example', 'https://example.com/');
      const bookmark = clipboard.readBookmark();
      return assert(bookmark && typeof bookmark.url === 'string', JSON.stringify(bookmark));
    });

    t.check('write() puts several formats on at once', () => {
      clipboard.write({ text: 'bundle-text', html: '<i>bundle</i>' });
      return assert(clipboard.readText() === 'bundle-text' && /bundle/.test(clipboard.readHTML()),
        clipboard.readText());
    });

    t.check('availableFormats lists what was written', () => assert(
      clipboard.availableFormats().length > 0, clipboard.availableFormats().join(',')));

    t.check('has() answers for a format that is present', () => {
      clipboard.writeText('present');
      return assert(clipboard.availableFormats().some((format) => clipboard.has(format)),
        'a written format is reported present');
    });

    t.check('clear empties the pasteboard', () => {
      clipboard.writeText('to be cleared');
      clipboard.clear();
      return assertEqual(clipboard.readText(), '', 'text after clear');
    });

    t.check('an image round trips', () => {
      const png = Buffer.from(ctx.pngFixture, 'base64');
      clipboard.writeImage(nativeImage.createFromBuffer(png));
      const read = clipboard.readImage();
      return assert(!read.isEmpty() && read.getSize().width === 4,
        `${read.getSize().width}x${read.getSize().height}`);
    });
  },
};
