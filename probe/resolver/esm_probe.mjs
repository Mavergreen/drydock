import fs from 'node:fs';
import path from 'node:path';
import { pathToFileURL } from 'node:url';

const root = process.env.DRYDOCK_RESOLVER_ROOT;
const out = {};
const targets = [
  ['exact', './exact.mjs'],
  ['noext', './noext'],
  ['noext_js', './noext.js'],
  ['missing', './missing.js'],
];
for (const [label, spec] of targets) {
  const entry = { spec, resolved: null, resolve_error: null, loaded: null, load_error: null };
  const abs = path.join(root, 'modules', spec);
  const href = pathToFileURL(abs).href;
  try {
    entry.resolved = typeof import.meta.resolve === 'function'
      ? import.meta.resolve(href)
      : 'no_import_meta_resolve';
  } catch (e) {
    entry.resolve_error = (e && (e.code || e.message)) || String(e);
  }
  try {
    const mod = await import(href);
    entry.loaded = mod && mod.default !== undefined ? String(mod.default) : 'loaded';
  } catch (e) {
    entry.load_error = (e && (e.code || e.message)) || String(e);
  }
  out[label] = entry;
}
fs.writeFileSync(process.env.DRYDOCK_ESM_OUT, JSON.stringify(out, null, 2) + '\n');
