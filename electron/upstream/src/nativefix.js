'use strict';
// Makes native addons loadable on this OS where that is mechanically possible:
// converts chained-fixups binaries to the traditional format, lowers the
// declared minimum OS, and repoints frameworks that do not exist here at
// generated stubs placed beside the addon.
const fs = require('fs');
const path = require('path');
const { execFileSync } = require('child_process');
const macho = require('./macho');

const REPO_ROOT = path.join(__dirname, '..');
const STUB_DIR = path.join(REPO_ROOT, 'runtime', 'prebuilt', 'stubs');
const TOOL_DIR = path.join(REPO_ROOT, 'runtime', 'prebuilt', 'tools');

let indexCache = null;
function stubIndex() {
  if (indexCache) return indexCache;
  const file = path.join(STUB_DIR, 'index.json');
  indexCache = fs.existsSync(file) ? JSON.parse(fs.readFileSync(file, 'utf8')) : {};
  return indexCache;
}

// A stub replaces a framework this OS lacks entirely; a wrapper replaces one it
// has but which is missing symbols, and re-exports the original.
function replacementFor(dependency) {
  const name = path.basename(dependency);
  const entry = stubIndex()[name];
  if (!entry) return null;
  const file = path.join(STUB_DIR, entry.library);
  if (!fs.existsSync(file)) return null;
  return { name, file, libName: entry.library, kind: entry.kind, symbols: entry.symbols || [] };
}

function runTool(tool, args) {
  const binary = path.join(TOOL_DIR, tool);
  if (!fs.existsSync(binary)) throw new Error(`missing vendored tool: ${tool}`);
  execFileSync(binary, args, { stdio: 'pipe' });
}

// Chained fixups (the default for macOS 12+ SDKs) cannot be read by this OS's
// dyld at all, so the binary is rewritten to LC_DYLD_INFO_ONLY first.
function convertChainedFixups(file) {
  const temporary = `${file}.converted`;
  runTool('patch_macho', [file, temporary]);
  fs.renameSync(temporary, file);
  try { runTool('add_version_min', [file]); } catch (err) { /* best effort */ }
}

function findAddons(root) {
  const found = [];
  const stack = [root];
  while (stack.length) {
    const current = stack.pop();
    let entries;
    try { entries = fs.readdirSync(current, { withFileTypes: true }); } catch (err) { continue; }
    for (const entry of entries) {
      const full = path.join(current, entry.name);
      if (entry.isDirectory()) stack.push(full);
      else if (entry.name.endsWith('.node')) found.push(full);
    }
  }
  return found;
}

// A stub that defines a symbol nothing declares a dependency on. It cannot be
// reached by repointing a load command, so it is named for the host to load
// into the Node process ahead of the addon.
function stubDefining(symbol) {
  for (const entry of Object.values(stubIndex())) {
    if (!(entry.symbols || []).includes(symbol)) continue;
    const file = path.join(STUB_DIR, entry.library);
    if (fs.existsSync(file)) return { file, libName: entry.library };
  }
  return null;
}

function healAddon(file) {
  const result = { addon: file, actions: [], missing: [], preload: [], loadable: null };

  let info = macho.inspect(file);
  let slice = macho.nativeSlice(info);
  if (!slice) { result.loadable = false; result.missing.push('no usable architecture slice'); return result; }

  if (slice.chainedFixups) {
    try {
      convertChainedFixups(file);
      result.actions.push('converted chained fixups to LC_DYLD_INFO_ONLY');
      info = macho.inspect(file);
      slice = macho.nativeSlice(info);
    } catch (err) {
      result.missing.push(`chained fixups conversion failed: ${err.message}`);
      result.loadable = false;
      return result;
    }
  }

  const buf = fs.readFileSync(file);
  let modified = false;

  const absent = macho.missingDependencies(slice);
  const bound = macho.undefinedSymbolsByLibrary(buf, slice);

  // Frameworks that are absent, plus present ones whose 10.9 copy lacks a
  // symbol this binary binds.
  const needsReplacing = new Set(absent);
  for (const [dependency, symbols] of bound) {
    const candidate = replacementFor(dependency);
    if (!candidate || candidate.kind !== 'wrapper') continue;
    if (symbols.some((symbol) => candidate.symbols.includes(symbol))) needsReplacing.add(dependency);
  }

  for (const dependency of needsReplacing) {
    const replacementLib = replacementFor(dependency);
    if (!replacementLib) { result.missing.push(dependency); continue; }
    const target = `@loader_path/${replacementLib.libName}`;
    try {
      if (macho.rewriteDylibPath(buf, slice, dependency, target)) {
        fs.copyFileSync(replacementLib.file, path.join(path.dirname(file), replacementLib.libName));
        result.actions.push(`${replacementLib.kind === 'wrapper' ? 'wrapped' : 'stubbed'} ${replacementLib.name} -> ${target}`);
        modified = true;
      }
    } catch (err) {
      result.missing.push(`${dependency} (${err.message})`);
    }
  }

  // Flat-bound symbols name no library, so dyld resolves them against whatever
  // is already in the process. Most are answered by Node itself — that is how
  // an addon reaches napi — so an unrecognised one is not a problem. The ones
  // that are come from frameworks this OS lacks, and a stub that defines them
  // has to be loaded before the addon is.
  for (const symbol of macho.flatUndefinedSymbols(buf, slice)) {
    const stub = stubDefining(symbol);
    if (!stub || result.preload.some((entry) => entry.libName === stub.libName)) continue;
    result.preload.push(stub);
    result.actions.push(`preloading ${stub.libName} for ${symbol}`);
  }

  // This OS's Objective-C runtime only scans __DATA for ObjC metadata. Modern
  // binaries put it in __DATA_CONST, so the image is never registered: selector
  // references are never uniqued and the first message send crashes with
  // "selector ... does not match selector known to Objective C runtime".
  // Renaming the segment puts the metadata back where the runtime looks.
  const constSegment = macho.segments(buf, slice)
    .find((segment) => segment.name === '__DATA_CONST'
      && segment.sections.some((section) => section.startsWith('__objc')));
  if (constSegment) {
    if (macho.renameSegment(buf, slice, '__DATA_CONST', '__DATA')) {
      result.actions.push(
        `renamed __DATA_CONST -> __DATA (ObjC metadata: ${
          constSegment.sections.filter((x) => x.startsWith('__objc')).join(', ')})`);
      modified = true;
    }
  }

  if (slice.minos && parseFloat(slice.minos) > 10.9) {
    if (macho.setMinimumOS(buf, slice, 10, 9, 0)) {
      result.actions.push(`lowered minimum OS ${slice.minos} -> 10.9.0`);
      modified = true;
    }
  }

  if (modified) fs.writeFileSync(file, buf);
  result.loadable = result.missing.length === 0;
  return result;
}

function healTree(root) {
  const results = [];
  for (const addon of findAddons(root)) {
    try { results.push(healAddon(addon)); }
    catch (err) { results.push({ addon, actions: [], missing: [err.message], loadable: false }); }
  }
  return results;
}

module.exports = { healTree, healAddon, findAddons };
