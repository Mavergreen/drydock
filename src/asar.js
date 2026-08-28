'use strict';
// Reader for the asar archive format: 4-byte pickle size, 4-byte header-string
// size, 4-byte header length, then the JSON directory tree, then file contents.
const fs = require('fs');
const path = require('path');

function readArchive(archivePath) {
  const fd = fs.openSync(archivePath, 'r');
  try {
    const sizeBuf = Buffer.alloc(8);
    fs.readSync(fd, sizeBuf, 0, 8, 0);
    const headerSize = sizeBuf.readUInt32LE(4);
    const headerBuf = Buffer.alloc(headerSize);
    fs.readSync(fd, headerBuf, 0, headerSize, 8);
    // headerBuf is a pickle: 4-byte payload size, then a string as
    // 4-byte length followed by the JSON bytes.
    const jsonLength = headerBuf.readUInt32LE(4);
    const json = headerBuf.slice(8, 8 + jsonLength).toString('utf8');
    const header = JSON.parse(json);
    const baseOffset = 8 + headerSize;
    return { fd, header, baseOffset, archivePath };
  } catch (err) {
    fs.closeSync(fd);
    throw err;
  }
}

function lookup(header, entryPath) {
  const parts = entryPath.split('/').filter(Boolean);
  let node = header;
  for (const part of parts) {
    if (!node.files || !node.files[part]) return null;
    node = node.files[part];
  }
  return node;
}

function readFile(archive, entryPath) {
  const node = lookup(archive.header, entryPath);
  if (!node || node.files) throw new Error(`not a file in asar: ${entryPath}`);
  if (node.unpacked) {
    return fs.readFileSync(path.join(archive.archivePath + '.unpacked', entryPath));
  }
  const size = Number(node.size);
  const buf = Buffer.alloc(size);
  if (size > 0) fs.readSync(archive.fd, buf, 0, size, archive.baseOffset + Number(node.offset));
  return buf;
}

function walk(header, prefix = '') {
  const out = [];
  for (const [name, node] of Object.entries(header.files || {})) {
    const full = prefix ? `${prefix}/${name}` : name;
    if (node.files) out.push(...walk(node, full));
    else out.push({ path: full, size: Number(node.size || 0), unpacked: !!node.unpacked });
  }
  return out;
}

function extractAll(archive, destDir) {
  for (const entry of walk(archive.header)) {
    const dest = path.join(destDir, entry.path);
    fs.mkdirSync(path.dirname(dest), { recursive: true });
    fs.writeFileSync(dest, readFile(archive, entry.path));
  }
}

function close(archive) { fs.closeSync(archive.fd); }

module.exports = { readArchive, lookup, readFile, walk, extractAll, close };
