'use strict';
// nativeImage, backed by real PNG/JPEG data. Size is read from the encoded
// bytes; resizing, cropping and re-encoding are done by the host with AppKit.
const fs = require('fs');

function pngSize(buffer) {
  // IHDR is always the first chunk: width and height at bytes 16..24.
  if (buffer.length >= 24 && buffer.readUInt32BE(0) === 0x89504e47) {
    return { width: buffer.readUInt32BE(16), height: buffer.readUInt32BE(20) };
  }
  return null;
}

function jpegSize(buffer) {
  if (buffer.length < 4 || buffer[0] !== 0xff || buffer[1] !== 0xd8) return null;
  let offset = 2;
  while (offset + 9 < buffer.length) {
    if (buffer[offset] !== 0xff) { offset++; continue; }
    const marker = buffer[offset + 1];
    const length = buffer.readUInt16BE(offset + 2);
    // SOF0..SOF15, excluding the non-frame markers.
    if (marker >= 0xc0 && marker <= 0xcf && marker !== 0xc4 && marker !== 0xc8 && marker !== 0xcc) {
      return { height: buffer.readUInt16BE(offset + 5), width: buffer.readUInt16BE(offset + 7) };
    }
    offset += 2 + length;
  }
  return null;
}

function createNativeImage(channel) {
  class NativeImage {
    constructor(buffer, options = {}) {
      this.buffer = Buffer.isBuffer(buffer) ? buffer : Buffer.alloc(0);
      this.path = options.path || '';
      this.templateImage = !!options.templateImage;
      this.scaleFactor = options.scaleFactor || 1;
      const measured = pngSize(this.buffer) || jpegSize(this.buffer);
      this.size = measured || { width: 0, height: 0 };
    }

    // An image with no pixels is empty, whether that is because there were no
    // bytes at all or because the bytes are not an image.
    isEmpty() {
      return this.buffer.length === 0 || !this.size.width || !this.size.height;
    }
    getSize() { return { ...this.size }; }
    getAspectRatio() { return this.size.height ? this.size.width / this.size.height : 0; }
    getScaleFactors() { return [this.scaleFactor]; }
    getPath() { return this.path; }
    toPNG() { return this.buffer; }
    toBitmap() { return this.buffer; }
    toDataURL() {
      return this.isEmpty() ? '' : `data:image/png;base64,${this.buffer.toString('base64')}`;
    }
    toJPEG(quality = 90) {
      const result = channel.callSync('image.transform', {
        png: this.buffer.toString('base64'), operation: 'none',
        format: 'jpeg', quality: Math.max(0, Math.min(100, quality)) / 100,
      });
      return result && result.png ? Buffer.from(result.png, 'base64') : Buffer.alloc(0);
    }
    setTemplateImage(flag) { this.templateImage = !!flag; }
    isTemplateImage() { return this.templateImage; }
    addRepresentation() { /* one representation is kept */ }
    crop(rect = {}) {
      const result = channel.callSync('image.transform', {
        png: this.buffer.toString('base64'), operation: 'crop',
        x: rect.x || 0, y: rect.y || 0, width: rect.width || 0, height: rect.height || 0,
      });
      return new NativeImage(result && result.png ? Buffer.from(result.png, 'base64') : Buffer.alloc(0));
    }
    resize(options = {}) {
      let { width, height } = options;
      if (width && !height) height = Math.round(width / (this.getAspectRatio() || 1));
      if (height && !width) width = Math.round(height * (this.getAspectRatio() || 1));
      const result = channel.callSync('image.transform', {
        png: this.buffer.toString('base64'), operation: 'resize',
        width: width || this.size.width, height: height || this.size.height,
      });
      return new NativeImage(result && result.png ? Buffer.from(result.png, 'base64') : Buffer.alloc(0));
    }
  }

  const nativeImage = {
    createEmpty: () => new NativeImage(Buffer.alloc(0)),
    createFromPath: (path) => {
      try { return new NativeImage(fs.readFileSync(path), { path }); }
      catch (err) { return new NativeImage(Buffer.alloc(0), { path }); }
    },
    createFromBuffer: (buffer, options) => new NativeImage(buffer, options),
    createFromBitmap: (buffer, options) => new NativeImage(buffer, options),
    createFromDataURL: (url) => {
      const match = /^data:[^;]*;base64,(.*)$/.exec(String(url || ''));
      return new NativeImage(match ? Buffer.from(match[1], 'base64') : Buffer.alloc(0));
    },
    createFromNamedImage: () => new NativeImage(Buffer.alloc(0)),
    NativeImage,
  };
  return nativeImage;
}

module.exports = { createNativeImage };
