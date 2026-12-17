'use strict';

const fs = require('node:fs');
const path = require('node:path');

const appName = 'Small Fixture.app';
const files = {
  'package.json': '{"name":"small-fixture","version":"1.0.0","main":"main.js"}\n',
  'main.js': '// Harmless fixture. BrowserWindow is mentioned only in a comment.\n',
};
const plist = `<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0"><dict>
<key>CFBundleIdentifier</key><string>org.example.small-fixture</string>
<key>CFBundleName</key><string>Small Fixture</string>
<key>CFBundleExecutable</key><string>Small Fixture</string>
<key>CFBundleShortVersionString</key><string>1.0.0</string>
<key>LSMinimumSystemVersion</key><string>12.0</string>
</dict></plist>
`;

function tinyAsar() {
  const entries = {};
  const payloads = [];
  let offset = 0;
  for (const [name, text] of Object.entries(files)) {
    const bytes = Buffer.from(text);
    entries[name] = { size: bytes.length, offset: String(offset) };
    payloads.push(bytes);
    offset += bytes.length;
  }
  const json = Buffer.from(JSON.stringify({ files: entries }));
  const aligned = Math.ceil(json.length / 4) * 4;
  const header = Buffer.alloc(16 + aligned);
  header.writeUInt32LE(4, 0);
  header.writeUInt32LE(8 + aligned, 4);
  header.writeUInt32LE(4 + aligned, 8);
  header.writeUInt32LE(json.length, 12);
  json.copy(header, 16);
  return Buffer.concat([header, ...payloads]);
}

function bundle(parent, layout) {
  const app = path.join(parent, appName);
  const resources = path.join(app, 'Contents', 'Resources');
  fs.mkdirSync(resources, { recursive: true });
  fs.writeFileSync(path.join(app, 'Contents', 'Info.plist'), plist);
  if (layout === 'unpacked') {
    const dir = path.join(resources, 'app');
    fs.mkdirSync(dir);
    for (const [name, text] of Object.entries(files)) fs.writeFileSync(path.join(dir, name), text);
  } else {
    fs.writeFileSync(path.join(resources, 'app.asar'), layout === 'asar' ? tinyAsar() : Buffer.alloc(0));
  }
  return app;
}

// Only called inside the harness's freshly created private run directory.
function makeFixtures(root) {
  const inputs = path.join(root, 'inputs');
  const cases = path.join(root, 'cases');
  fs.mkdirSync(inputs);
  fs.mkdirSync(cases);
  const unpacked = bundle(path.join(inputs, 'unpacked'), 'unpacked');
  const asar = bundle(path.join(inputs, 'asar'), 'asar');
  const empty = bundle(path.join(inputs, 'empty'), 'empty');
  const sentinel = path.join(root, 'outside-case-sentinel');
  fs.writeFileSync(sentinel, 'outside all cases\n', { flag: 'wx' });

  function cwd(name) {
    const dir = path.join(cases, name);
    fs.mkdirSync(dir);
    return dir;
  }
  const def = cwd('default');
  const collision = cwd('source-collision');
  const source = bundle(collision, 'unpacked');
  fs.writeFileSync(path.join(collision, 'Small Fixture 1.app'), 'occupied number\n');
  function occupied(name) {
    const dir = cwd(name);
    const dest = path.join(dir, 'Expendable.app');
    fs.mkdirSync(dest);
    fs.writeFileSync(path.join(dest, 'original.txt'), 'pre-existing output\n');
    return { dir, dest };
  }
  const keep = occupied('existing');
  const replace = occupied('force');
  const explicit = cwd('explicit');
  const jobs = [
    ['help', cwd('help'), ['--help']],
    ['unknown-command', cwd('bad-command'), ['unknown', unpacked]],
    ['missing-input', cwd('missing'), ['analyze', path.join(inputs, 'absent.app')]],
    ['analyze-unpacked', cwd('analyze-unpacked'), ['analyze', unpacked]],
    ['analyze-asar', cwd('analyze-asar'), ['analyze', asar]],
    ['explicit-output', explicit, ['convert', asar, '-o', path.join(explicit, 'Chosen Name.app')]],
    ['default-output', def, ['convert', unpacked]],
    ['same-name-default', def, ['convert', asar]],
    ['source-collision', collision, ['convert', source]],
    ['existing-output', keep.dir, ['convert', unpacked, '-o', keep.dest]],
    ['force-output', replace.dir, ['convert', unpacked, '-o', replace.dest, '--force']],
    ['empty-asar', cwd('empty-asar'), ['convert', empty]],
  ];
  return { jobs, cases, inputs, source, sentinel, force: replace.dest };
}

module.exports = { makeFixtures };
