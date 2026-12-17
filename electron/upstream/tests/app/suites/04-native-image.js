'use strict';

const { assert, assertEqual } = require('../harness');

module.exports = {
  name: 'nativeImage',
  async run(t, ctx) {
    const { nativeImage } = ctx.electron;
    const png = () => Buffer.from(ctx.pngFixture, 'base64');

    t.check('createEmpty is empty', () => assert(nativeImage.createEmpty().isEmpty()));

    t.check('a PNG buffer keeps its size', () => {
      const size = nativeImage.createFromBuffer(png()).getSize();
      return assert(size.width === 4 && size.height === 4, `${size.width}x${size.height}`);
    });

    t.check('resize changes the size', () => assertEqual(
      nativeImage.createFromBuffer(png()).resize({ width: 8, height: 8 }).getSize().width, 8,
      'width'));

    t.check('resize keeps the aspect ratio when given one side', () => {
      const size = nativeImage.createFromBuffer(png()).resize({ width: 16 }).getSize();
      return assert(size.width === 16 && size.height === 16, `${size.width}x${size.height}`);
    });

    t.check('crop takes a region', () => {
      const cropped = nativeImage.createFromBuffer(png()).crop({ x: 0, y: 0, width: 2, height: 2 });
      return assertEqual(cropped.getSize().width, 2, 'cropped width');
    });

    t.check('toPNG returns PNG bytes', () => {
      const bytes = nativeImage.createFromBuffer(png()).toPNG();
      return assert(bytes.length > 8 && bytes[1] === 0x50 && bytes[2] === 0x4e,
        `${bytes.length} bytes, signature ok`);
    });

    t.check('toJPEG returns JPEG bytes', () => {
      const bytes = nativeImage.createFromBuffer(png()).toJPEG(80);
      return assert(bytes.length > 3 && bytes[0] === 0xff && bytes[1] === 0xd8,
        `${bytes.length} bytes, signature ok`);
    });

    t.check('a data URL round trips', () => {
      const image = nativeImage.createFromDataURL(`data:image/png;base64,${ctx.pngFixture}`);
      return assert(image.toDataURL().startsWith('data:image/png;base64,') &&
        image.getSize().width === 4, `${image.getSize().width}x${image.getSize().height}`);
    });

    t.check('aspect ratio is reported', () => assertEqual(
      nativeImage.createFromBuffer(png()).getAspectRatio(), 1, 'aspect'));

    t.check('createFromPath reads a file that is not an image as empty', () => assert(
      nativeImage.createFromPath('/etc/hosts').isEmpty()));
  },
};
