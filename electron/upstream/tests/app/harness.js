'use strict';

// Collects the results of one run. Each suite is given this object, records
// checks against it, and the runner prints what came back.

class Harness {
  constructor() {
    this.results = [];
    this.suite = '';
  }

  beginSuite(name) {
    this.suite = name;
    if (!process.env.API_TEST_QUIET) console.error(`\n== ${name}`);
  }

  // A check that runs to completion synchronously.
  check(name, fn) {
    this.note(name);
    let entry;
    try {
      const detail = fn();
      entry = { suite: this.suite, name, ok: true, detail: detail === undefined ? '' : String(detail) };
    } catch (err) {
      entry = { suite: this.suite, name, ok: false, detail: (err && err.message) || String(err) };
    }
    this.results.push(entry);
    return entry.ok;
  }

  // A check that has to wait for something. A check that never finishes fails
  // on its own deadline rather than stalling the whole run.
  async checkAsync(name, fn, timeoutMs = 60000) {
    this.note(name);
    let entry;
    let timer = null;
    try {
      const detail = await Promise.race([
        fn(),
        new Promise((resolve, reject) => {
          timer = setTimeout(() => reject(new Error(`did not finish within ${timeoutMs}ms`)), timeoutMs);
        }),
      ]);
      entry = { suite: this.suite, name, ok: true, detail: detail === undefined ? '' : String(detail) };
    } catch (err) {
      entry = { suite: this.suite, name, ok: false, detail: (err && err.message) || String(err) };
    }
    if (timer) clearTimeout(timer);
    this.results.push(entry);
    return entry.ok;
  }

  // Progress, so that a run which stalls says where it got to.
  note(name) {
    if (process.env.API_TEST_QUIET) return;
    console.error(`   ... ${this.suite}: ${name}`);
  }

  get failures() { return this.results.filter((entry) => !entry.ok); }
}

// Throws when the condition does not hold. The message is reported either way,
// so it should read as a statement about what was checked rather than as a
// complaint.
function assert(condition, message) {
  if (!condition) throw new Error(message || 'did not hold');
  return message;
}

function assertEqual(actual, expected, what) {
  if (actual !== expected)
    throw new Error(`${what || 'value'}: expected ${JSON.stringify(expected)}, got ${JSON.stringify(actual)}`);
  return `${what || 'value'} = ${JSON.stringify(actual)}`;
}

const wait = (ms) => new Promise((resolve) => setTimeout(resolve, ms));

// Resolves with the first argument the event carries, or null if it never fires.
function waitForEvent(emitter, event, timeoutMs = 5000) {
  return new Promise((resolve) => {
    const timer = setTimeout(() => { emitter.removeListener(event, onEvent); resolve(null); }, timeoutMs);
    function onEvent(...args) {
      clearTimeout(timer);
      resolve(args.length > 1 ? args : args[0] === undefined ? true : args[0]);
    }
    emitter.once(event, onEvent);
  });
}

module.exports = { Harness, assert, assertEqual, wait, waitForEvent };
