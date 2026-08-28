'use strict';
// Electron's net module. Electron routes these through Chromium's network
// stack, which means two behaviours callers depend on that plain Node does not
// provide: redirects are followed, and the session's cookies are attached.
// Downloads break in confusing ways without either — an unauthenticated request
// returns a login page, and an unfollowed 302 writes an empty file.
const http = require('http');
const https = require('https');
const { URL } = require('url');
const { EventEmitter } = require('events');
const compat = require('../compat');

const MAX_REDIRECTS = 20;

function createNet(channel, recordEntry) {
  class ClientRequest extends EventEmitter {
    constructor(options) {
      super();
      if (typeof options === 'string') options = { url: options };
      this.options = { ...options };
      this.headers = { ...(options.headers || {}) };
      this.body = [];
      this.redirectMode = options.redirect || 'follow';
      this.aborted = false;
      this.finished = false;
    }

    setHeader(name, value) { this.headers[name] = value; return this; }
    getHeader(name) { return this.headers[name]; }
    removeHeader(name) { delete this.headers[name]; return this; }

    write(chunk, encoding, callback) {
      if (chunk) this.body.push(Buffer.isBuffer(chunk) ? chunk : Buffer.from(chunk, encoding || 'utf8'));
      if (typeof callback === 'function') callback();
      return true;
    }

    end(chunk, encoding, callback) {
      if (typeof chunk === 'function') { callback = chunk; chunk = null; }
      if (chunk) this.write(chunk, encoding);
      if (typeof callback === 'function') callback();
      this.finished = true;
      const target = this.options.url
        || `${this.options.protocol || 'https:'}//${this.options.hostname || this.options.host}${this.options.path || '/'}`;
      this.send(target, this.options.method || 'GET', 0);
      return this;
    }

    async send(url, method, redirectCount) {
      if (this.aborted) return;
      let parsed;
      try { parsed = new URL(url); }
      catch (err) { this.emit('error', new Error(`invalid URL: ${url}`)); return; }

      const headers = { ...this.headers };
      // Cookies come from the same store the pages use, so an authenticated
      // page and an authenticated download see the same session.
      if (this.options.useSessionCookies !== false) {
        try {
          const cookies = await channel.call('cookies.get', { url: parsed.origin + parsed.pathname });
          if (Array.isArray(cookies) && cookies.length) {
            const jar = cookies.map((c) => `${c.name}=${c.value}`).join('; ');
            const existing = headers.Cookie || headers.cookie;
            headers.Cookie = existing ? `${existing}; ${jar}` : jar;
            delete headers.cookie;
          }
        } catch (err) { /* proceed without cookies */ }
      }
      if (this.aborted) return;

      const transport = parsed.protocol === 'http:' ? http : https;
      const request = transport.request({
        method, hostname: parsed.hostname, port: parsed.port || undefined,
        path: parsed.pathname + parsed.search, headers,
      });
      this.inner = request;

      request.on('response', (response) => {
        if (typeof recordEntry === 'function') {
          recordEntry({ startedDateTime: new Date().toISOString(),
                        request: { method, url }, response: { status: response.statusCode } });
        }
        const status = response.statusCode;
        const location = response.headers.location;
        if (location && status >= 300 && status < 400 && this.redirectMode !== 'manual') {
          if (this.redirectMode === 'error') {
            this.emit('error', new Error(`redirect not allowed: ${location}`));
            response.resume();
            return;
          }
          if (redirectCount >= MAX_REDIRECTS) {
            this.emit('error', new Error('too many redirects'));
            response.resume();
            return;
          }
          const next = new URL(location, parsed).toString();
          this.emit('redirect', status, method, next, response.headers);
          response.resume();   // drain so the socket can be reused
          // A 303, or a 301/302 on POST, continues as GET, as browsers do.
          const nextMethod = (status === 303 || (method === 'POST' && status !== 307 && status !== 308))
            ? 'GET' : method;
          this.send(next, nextMethod, redirectCount + 1);
          return;
        }
        this.emit('response', response);
      });
      request.on('error', (err) => this.emit('error', err));
      request.on('close', () => this.emit('close'));

      for (const chunk of this.body) request.write(chunk);
      request.end();
    }

    abort() { this.aborted = true; if (this.inner) this.inner.destroy(); }
    followRedirect() { /* redirects are followed automatically */ }
  }

  return {
    request: (options) => new ClientRequest(options),
    isOnline: () => true,
    fetch: (input, init) => (typeof fetch === 'function'
      ? fetch(input, init)
      : Promise.reject(new Error('fetch unavailable'))),
    // A real DNS lookup, reported the way Electron shapes the answer.
    resolveHost: (host, options) => new Promise((resolve, reject) => {
      require('dns').lookup(String(host), { all: true }, (err, addresses) => {
        if (err) { reject(err); return; }
        resolve({
          endpoints: addresses.map((entry) => ({
            address: entry.address,
            family: entry.family === 6 ? 'ipv6' : 'ipv4',
          })),
        });
      });
    }),
    ClientRequest,
  };
}

module.exports = { createNet };
