'use strict';
// Node end of the host channel. Frames are newline-delimited JSON over the
// inherited socket on EH_IPC_FD.
const net = require('net');
const fs = require('fs');
const { EventEmitter } = require('events');

class Channel extends EventEmitter {
  constructor(fd) {
    super();
    this.setMaxListeners(0);
    this.fd = fd;
    this.deferred = [];
    this.socket = new net.Socket({ fd, readable: true, writable: true });
    this.socket.setNoDelay(true);
    this.buffer = '';
    this.nextId = 1;
    this.pending = new Map();
    this.handlers = new Map();
    this.socket.on('data', (chunk) => this.onData(chunk));
    this.socket.on('close', () => this.emit('disconnect'));
    this.socket.on('error', (err) => this.emit('disconnect', err));
  }

  onData(chunk) {
    this.buffer += chunk.toString('utf8');
    let index;
    while ((index = this.buffer.indexOf('\n')) >= 0) {
      const line = this.buffer.slice(0, index);
      this.buffer = this.buffer.slice(index + 1);
      if (!line) continue;
      let frame;
      try { frame = JSON.parse(line); } catch (err) { continue; }
      this.route(frame);
    }
  }

  route(frame) {
    if (frame.t === 'res') {
      const entry = this.pending.get(frame.id);
      if (!entry) return;
      this.pending.delete(frame.id);
      if (frame.ok) entry.resolve(frame.r);
      else entry.reject(new Error(frame.e || 'host call failed'));
      return;
    }
    if (frame.t === 'evt') {
      this.emit('event', frame.n, frame.p || {});
      this.emit(`event:${frame.n}`, frame.p || {});
      return;
    }
    if (frame.t === 'call') {
      const handler = this.handlers.get(frame.m);
      const reply = (ok, value) => this.write(
        ok ? { t: 'res', id: frame.id, ok: true, r: value === undefined ? null : value }
           : { t: 'res', id: frame.id, ok: false, e: String(value) });
      if (!handler) return reply(false, `no node handler for ${frame.m}`);
      try {
        const result = handler(frame.p || {});
        if (result && typeof result.then === 'function') {
          result.then((v) => reply(true, v), (e) => reply(false, e && e.message));
        } else {
          reply(true, result);
        }
      } catch (err) {
        reply(false, err && err.message);
      }
    }
  }

  write(frame) {
    if (process.env.EH_DEBUG && (frame.t === 'cmd')) console.error(`[main] -> host ${frame.m}`);
    let encoded;
    try {
      encoded = JSON.stringify(frame);
    } catch (err) {
      console.error(`[main] cannot encode frame for ${frame.m || frame.n || frame.t}: ${err && err.message}`);
      return;
    }
    try { this.socket.write(encoded + '\n'); }
    catch (err) { /* socket closed during shutdown */ }
  }

  // Call into the host and await its reply.
  call(method, payload) {
    const id = this.nextId++;
    const startedAt = Date.now();
    return new Promise((resolve, reject) => {
      this.pending.set(id, { resolve, reject });
      this.write({ t: 'cmd', id, m: method, p: payload || {} });
    }).then((result) => {
      this.trace(method, startedAt);
      return result;
    }, (err) => {
      this.trace(method, startedAt);
      throw err;
    });
  }

  // Call into the host without awaiting a reply.
  post(method, payload) {
    this.write({ t: 'cmd', m: method, p: payload || {} });
    this.trace(method, Date.now());
  }

  // Reports a completed call for anything recording a trace.
  trace(name, startedAt) {
    if (this.listenerCount('trace') === 0) return;
    this.emit('trace', {
      name, category: 'ipc', phase: 'X',
      timestamp: startedAt, duration: Date.now() - startedAt,
    });
  }

  // Register a handler the host can call synchronously.
  handle(method, fn) { this.handlers.set(method, fn); }

  // A blocking request to the host. Several Electron APIs — clipboard, screen,
  // systemPreferences, safeStorage — return values synchronously, and cannot be
  // implemented faithfully on top of an async channel. The socket is paused and
  // read directly; frames that arrive meanwhile are replayed afterwards so
  // nothing is lost.
  callSync(method, payload, timeoutMs = 20000) {
    const id = this.nextId++;
    this.write({ t: 'cmd', id, m: method, p: payload || {} });
    this.socket.pause();
    const chunk = Buffer.alloc(65536);
    const deadline = Date.now() + timeoutMs;
    let result = null;
    let settled = false;
    try {
      while (!settled && Date.now() < deadline) {
        let read = 0;
        try {
          read = fs.readSync(this.fd, chunk, 0, chunk.length, null);
        } catch (err) {
          if (err.code === 'EAGAIN') continue;      // nothing ready yet
          if (err.code === 'EOF') break;
          throw err;
        }
        if (read === 0) break;
        this.buffer += chunk.slice(0, read).toString('utf8');
        let index;
        while ((index = this.buffer.indexOf('\n')) >= 0) {
          const line = this.buffer.slice(0, index);
          this.buffer = this.buffer.slice(index + 1);
          if (!line) continue;
          let frame;
          try { frame = JSON.parse(line); } catch (err) { continue; }
          if (frame.t === 'res' && frame.id === id) {
            if (frame.ok) result = frame.r;
            else console.error(`[main] sync call ${method} failed: ${frame.e}`);
            settled = true;
          } else if (frame.t === 'call') {
            // A request the host is itself blocked on. Deferring it would
            // leave both sides waiting for each other, so it is answered
            // right here.
            this.route(frame);
          } else {
            this.deferred.push(frame);   // handled once the socket resumes
          }
        }
      }
    } finally {
      this.socket.resume();
      const pending = this.deferred;
      this.deferred = [];
      for (const frame of pending) setImmediate(() => this.route(frame));
    }
    if (!settled) console.error(`[main] sync call ${method} timed out`);
    this.trace(method, deadline - timeoutMs);
    return result;
  }
}

module.exports = { Channel };
