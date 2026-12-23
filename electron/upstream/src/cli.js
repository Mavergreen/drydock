'use strict';
const path = require('path');
const fs = require('fs');
const { analyze } = require('./analyze');
const { convert } = require('./convert');

function usage() {
  console.log(`electron-convert — repackage a Electron app to run on the system WebKit

usage:
  electron-convert analyze <App.app>
  electron-convert convert <App.app> [-o <Out.app>] [--force]

The converted app bundles its own Node runtime and native host; it does not
need Electron, a toolchain, or this converter to run.`);
}

// Naming the output after the source app can point it at the source app itself.
// Numbering the filename — "App 1.app", "App 2.app" — keeps the two apart
// without touching anything inside the bundle.
function uniqueOutput(output, appPath) {
  if (output !== appPath) return output;
  const dir = path.dirname(output);
  const ext = path.extname(output);
  const base = path.basename(output, ext);
  for (let n = 1; ; n++) {
    const candidate = path.join(dir, `${base} ${n}${ext}`);
    if (candidate !== appPath && !fs.existsSync(candidate)) return candidate;
  }
}

function main(argv) {
  const [command, target, ...rest] = argv;
  if (!command || command === '-h' || command === '--help') { usage(); return 0; }
  if (!target) { usage(); return 1; }
  const appPath = path.resolve(target);
  if (!fs.existsSync(appPath)) { console.error(`no such app: ${appPath}`); return 1; }

  if (command === 'analyze') {
    const report = analyze(appPath);
    console.log(JSON.stringify(report, null, 2));
    return 0;
  }

  if (command === 'convert') {
    const outIndex = rest.indexOf('-o');
    // The converted app keeps the original app's name, so the default output
    // lands in the working directory rather than beside the app it came from.
    const output = outIndex >= 0 ? path.resolve(rest[outIndex + 1])
      : path.resolve(path.basename(appPath));
    convert(appPath, uniqueOutput(output, appPath), { force: rest.includes('--force') });
    return 0;
  }

  console.error(`unknown command: ${command}`);
  usage();
  return 1;
}

module.exports = { main };
