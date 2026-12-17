'use strict';
// Records every Electron API the app touches that this runtime does not
// implement, so a conversion can be graded instead of silently half-working.
const fs = require('fs');
const path = require('path');

const misses = new Map();
let reportPath = null;

function setReportPath(p) { reportPath = p; }

function record(api, detail) {
  const key = detail ? `${api} (${detail})` : api;
  misses.set(key, (misses.get(key) || 0) + 1);
  if (misses.get(key) === 1) console.warn(`[compat] unimplemented: ${key}`);
}

// Returns a no-op stub that records use and keeps the app running.
function stub(api, returnValue) {
  return function (...args) {
    record(api);
    return typeof returnValue === 'function' ? returnValue(...args) : returnValue;
  };
}

// Names libraries probe for to decide what an object *is*. Answering these with
// a stub function makes the object impersonate an interface it does not
// implement — RxJS, for one, then treats an EventEmitter as a DOM EventTarget
// and registers listeners through a method that does nothing.
const DUCK_TYPING_PROBES = new Set([
  'addEventListener', 'removeEventListener', 'dispatchEvent',
  'then', 'catch', 'finally', 'next', 'return', 'throw',
  'nodeType', 'length', 'size', 'jquery', 'default', '__esModule',
]);

// Wraps an object so any property the app reads that we did not define is
// recorded rather than throwing TypeError.
function guard(name, target) {
  return new Proxy(target, {
    get(obj, prop) {
      if (prop in obj) return obj[prop];
      if (typeof prop === 'symbol') return undefined;
      // Report absence honestly, so feature detection reaches the right answer.
      if (DUCK_TYPING_PROBES.has(prop)) return undefined;
      record(`${name}.${String(prop)}`);
      return function () { return undefined; };
    },
  });
}

// Native addons are consumed in many shapes: called, constructed, subclassed,
// or reached through nested namespaces. A plain object breaks all but the
// first, so the stub is a callable proxy that yields more of itself.
function deepStub(label) {
  const children = new Map();
  const target = function () {};
  return new Proxy(target, {
    get(obj, prop) {
      if (prop === 'then') return undefined;          // must not look thenable
      if (typeof prop === 'symbol') return obj[prop];
      if (prop === 'prototype') return obj.prototype;  // real, writable object
      if (!children.has(prop)) {
        record('native module member', `${label}.${String(prop)}`);
        children.set(prop, deepStub(`${label}.${String(prop)}`));
      }
      return children.get(prop);
    },
    set(obj, prop, value) { children.set(prop, value); return true; },
    apply() { return undefined; },
    construct() { return {}; },
  });
}

function flush() {
  const entries = [...misses.entries()].sort((a, b) => b[1] - a[1]);
  if (reportPath) {
    try {
      fs.mkdirSync(path.dirname(reportPath), { recursive: true });
      fs.writeFileSync(reportPath, JSON.stringify(
        { generatedAt: new Date().toISOString(), misses: entries.map(([api, count]) => ({ api, count })) },
        null, 2));
    } catch (err) { /* report is best-effort */ }
  }
  return entries;
}

module.exports = { record, stub, guard, deepStub, flush, setReportPath, misses };
