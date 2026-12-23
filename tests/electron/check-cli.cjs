'use strict';

const assert = require('node:assert/strict');
const crypto = require('node:crypto');
const fs = require('node:fs');
const path = require('node:path');
const { spawnSync } = require('node:child_process');
const { makeFixtures } = require('./make-fixtures.cjs');

const cases = [
  'missing-vendor-node', 'help', 'unknown-command', 'missing-input', 'analyze-unpacked',
  'analyze-asar', 'explicit-output', 'default-output', 'same-name-default', 'source-collision',
  'existing-output', 'force-output', 'empty-asar',
];

function readJson(file) {
  return JSON.parse(fs.readFileSync(file, 'utf8'));
}

function save(file, value) {
  fs.writeFileSync(file, JSON.stringify(value, null, 2) + '\n', { flag: 'wx', mode: 0o600 });
}

// Resolve the actual parent (including symlink/.. walks) before inspecting its
// ancestors. Keep it as the current directory for the exclusive leaf creation.
function outsideCheckout(dir) {
  assert(path.isAbsolute(dir), 'expected an absolute path');
  process.chdir(dir);
  const physical = fs.realpathSync.native('.');
  for (let p = physical; ; p = path.dirname(p)) {
    assert(!fs.existsSync(path.join(p, '.git')) && path.basename(p).toLowerCase() !== '.git',
      'choose a directory outside Git checkouts');
    if (p === path.dirname(p)) break;
  }
  return physical;
}

function candidate(file) {
  assert(path.isAbsolute(file) && !file.endsWith('/'), 'capture needs an absolute filename');
  outsideCheckout(path.dirname(file));
  const name = path.basename(file);
  assert(!fs.lstatSync(name, { throwIfNoEntry: false }), 'capture destination already exists');
  return name;
}

function digest(bytes) {
  return crypto.createHash('sha256').update(bytes).digest('hex');
}

// Hash all bytes including the actual linked host and Node. Do not follow
// output symlinks. Raw snapshots use the paths relative to the directory.
function snapshot(dir, skip) {
  const tree = {};
  function visit(file) {
    if (file === skip) return;
    const rel = path.relative(dir, file) || '.';
    const st = fs.lstatSync(file);
    const mode = (st.mode & 0o7777).toString(8).padStart(4, '0');
    if (st.isDirectory()) {
      tree[rel] = 'dir ' + mode;
      for (const name of fs.readdirSync(file).sort()) visit(path.join(file, name));
    } else if (st.isSymbolicLink()) {
      tree[rel] = 'link ' + mode + ' ' + fs.readlinkSync(file);
    } else {
      assert(st.isFile(), 'unexpected fixture type at ' + file);
      tree[rel] = 'file ' + mode + ' ' + digest(fs.readFileSync(file));
    }
  }
  visit(dir);
  return tree;
}

function immutable(f) {
  return {
    sources: snapshot(f.inputs),
    collisionSource: snapshot(f.source),
    sentinel: snapshot(f.sentinel),
  };
}

function normalize(text, run) {
  const escaped = JSON.stringify(run).slice(1, -1);
  return text.replaceAll(escaped, '<RUN>').replaceAll(run, '<RUN>');
}

function outputEvidence(tree, cwd, run, tools) {
  const evidence = { ...tree };
  delete evidence['.'];
  for (const [rel, entry] of Object.entries(evidence)) {
    const [type, mode, hash] = entry.split(' ');
    if (type !== 'file') continue;
    // Compare build products to this run's exact inputs, whose digests are
    // retained with each raw observation. Compiler output can vary by build.
    if (rel.endsWith('/Contents/MacOS/Small Fixture') || rel.endsWith('/Contents/Resources/node')) {
      const role = rel.endsWith('/node') ? 'node' : 'host';
      assert.equal(hash, tools[role], 'installed bytes differ from fixture ' + role);
      if (role === 'host') evidence[rel] = `file ${mode} identical to fixture host`;
    } else if (rel.endsWith('/Contents/Resources/conversion-manifest.json')) {
      const content = fs.readFileSync(path.join(cwd, rel), 'utf8');
      const { convertedAt } = JSON.parse(content);
      assert.equal(new Date(convertedAt).toISOString(), convertedAt);
      const timestamp = '"convertedAt": "' + convertedAt + '"';
      assert(content.includes(timestamp), 'missing manifest timestamp');
      const normalized = normalize(content, run).replace(timestamp, '"convertedAt": "<TIMESTAMP>"');
      evidence[rel] = `file ${mode} normalized ${digest(normalized)}`;
    }
  }
  return evidence;
}

function observeJob(run, launcher, job, fixtures, tools) {
  const [name, cwd, argv] = job;
  const skip = fixtures?.source;
  const before = snapshot(cwd, skip);
  const outputBefore = outputEvidence(before, cwd, run, tools);
  assert.equal(argv.includes('--force'), name === 'force-output');
  if (name === 'force-output') {
    assert.deepEqual(argv, ['convert', path.join(fixtures.inputs, 'unpacked', 'Small Fixture.app'),
      '-o', fixtures.force, '--force']);
    assert.equal(fs.realpathSync.native(fixtures.force), path.join(cwd, 'Expendable.app'));
    assert.deepEqual(fs.readdirSync(fixtures.force), ['original.txt']);
  }
  const exec = spawnSync(launcher, argv, { cwd, encoding: 'utf8' });
  if (exec.error) throw exec.error;
  const after = snapshot(cwd, skip);
  const raw = { name, cwd, argv: [launcher, ...argv], status: exec.status, signal: exec.signal,
    stdout: exec.stdout, stderr: exec.stderr, before, after };
  save(path.join(run, name + '.raw.json'), raw);
  for (const [rel, original] of Object.entries(before)) {
    const file = path.join(cwd, rel);
    if (name === 'force-output' && (file === fixtures.force || file.startsWith(fixtures.force + '/'))) continue;
    assert.equal(after[rel], original, `existing path changed: ${file}`);
  }
  if (name === 'existing-output' || name === 'same-name-default') assert.deepEqual(after, before);
  return { name, cwd: normalize(cwd, run), argv: raw.argv.map(a => normalize(a, run)),
    status: raw.status, signal: raw.signal, stdout: normalize(raw.stdout, run),
    stderr: normalize(raw.stderr, run), outputBefore, outputAfter: outputEvidence(after, cwd, run, tools) };
}

function prerequisite(run) {
  const cwd = path.join(run, 'prerequisite-cwd');
  fs.mkdirSync(cwd);
  const row = observeJob(run, path.join(run, 'pristine/bin/electron-convert'),
    ['missing-vendor-node', cwd, ['--help']]);
  save(path.join(run, 'prerequisite.json'), row);
}

function observe(run) {
  const rows = [readJson(path.join(run, 'prerequisite.json'))];
  const reference = path.join(run, 'reference');
  // Use ordinary output modes within an enclosing 0700 run directory.
  process.umask(0o022);
  const f = makeFixtures(run);
  const baseline = immutable(f);
  save(path.join(run, 'immutable-before.json'), baseline);
  const tools = {
    host: digest(fs.readFileSync(path.join(reference, 'runtime/prebuilt/electron-webkit-host'))),
    node: digest(fs.readFileSync(path.join(reference, 'vendor/node'))),
  };
  let previousCases = snapshot(f.cases);
  for (const job of f.jobs) {
    rows.push(observeJob(run, path.join(reference, 'bin/electron-convert'), job, f, tools));
    const after = immutable(f);
    assert.deepEqual(after.sources, baseline.sources, 'source inputs changed in ' + job[0]);
    assert.deepEqual(after.collisionSource, baseline.collisionSource, 'collision source changed in ' + job[0]);
    assert.deepEqual(after.sentinel, baseline.sentinel, 'outside sentinel changed in ' + job[0]);

    // observeJob checked the active directory. All its siblings, including
    // previous results and upcoming output fixtures, must still match.
    const active = path.relative(f.cases, job[1]);
    const currentCases = snapshot(f.cases);
    const paths = new Set([...Object.keys(previousCases), ...Object.keys(currentCases)]);
    for (const rel of paths) {
      if (rel === active || rel.startsWith(active + '/')) continue;
      assert.equal(currentCases[rel], previousCases[rel], `sibling path changed in ${job[0]}: ${rel}`);
    }
    previousCases = currentCases;
  }
  save(path.join(run, 'immutable-after.json'), immutable(f));
  save(path.join(run, 'observations.json'), rows);
}

function validate(rows) {
  assert.deepEqual(rows.map(r => r.name), cases, 'case inventory differs');
  for (const r of rows) {
    assert.deepEqual(Object.keys(r).sort(),
      ['name', 'cwd', 'argv', 'status', 'signal', 'stdout', 'stderr', 'outputBefore', 'outputAfter'].sort());
    assert(Array.isArray(r.argv) && r.argv.length >= 2);
    assert((Number.isInteger(r.status) && r.signal === null) ||
      (r.status === null && typeof r.signal === 'string'));
    for (const field of ['cwd', 'stdout', 'stderr']) assert.equal(typeof r[field], 'string');
    for (const field of ['outputBefore', 'outputAfter']) {
      assert(r[field] && typeof r[field] === 'object' && !Array.isArray(r[field]));
    }
  }
}

function main([action, file, dest]) {
  switch (action) {
    case 'scratch': console.log(outsideCheckout(file)); break;
    case 'candidate': candidate(file); break;
    case 'prerequisite': prerequisite(file); break;
    case 'observe': observe(file); break;
    case 'capture':
    case 'compare': {
      const rows = readJson(file);
      validate(rows);
      if (action === 'capture') {
        save(candidate(dest), rows);
        console.log(`Captured ${rows.length} cases in ${dest}`);
      } else {
        const expected = readJson(dest);
        validate(expected);
        for (let i = 0; i < cases.length; i++) assert.deepEqual(rows[i], expected[i], cases[i]);
        console.log(`Matched ${rows.length} CLI cases`);
      }
      break;
    }
    default: throw new Error('unknown operation');
  }
}

try { main(process.argv.slice(2)); }
catch (err) { console.error(err); process.exitCode = 1; }
