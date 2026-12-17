'use strict';

// session.webRequest. Each stage takes at most one listener, optionally with a
// URL filter. The filters are handed to the host so that a page whose loads no
// listener cares about never pays for a round trip; the host then calls back
// here for the stages that can change a request, and posts an event for the
// stages that only observe.

// The stages that can alter or cancel a request, and so are asked
// synchronously, versus the ones that are told after the fact.
const BLOCKING_STAGES = ['beforeRequest', 'beforeSendHeaders', 'headersReceived'];
const OBSERVING_STAGES = ['sendHeaders', 'responseStarted', 'completed', 'errorOccurred'];

// Header maps in Electron carry each value as an array.
function toHeaderArrays(headers) {
  const out = {};
  for (const name of Object.keys(headers || {})) {
    const value = headers[name];
    out[name] = Array.isArray(value) ? value.map(String) : [String(value)];
  }
  return out;
}

function fromHeaderArrays(headers) {
  const out = {};
  for (const name of Object.keys(headers || {})) {
    const value = headers[name];
    out[name] = Array.isArray(value) ? value.join(', ') : String(value);
  }
  return out;
}

function createWebRequest(channel) {
  const listeners = new Map();

  const setListener = (stage, filter, listener) => {
    // Both (filter, listener) and (listener) are allowed, and a null listener
    // removes the one in place.
    if (typeof filter === 'function') { listener = filter; filter = null; }
    if (typeof listener !== 'function') {
      listeners.delete(stage);
      channel.post('webRequest.setFilters', { stage, patterns: null });
      return;
    }
    const urls = (filter && filter.urls) || [];
    listeners.set(stage, { listener, urls });
    channel.post('webRequest.setFilters', { stage, patterns: urls });
  };

  // Details are shaped the way the app expects to receive them.
  const detailsFor = (payload) => {
    const details = {
      id: Number(payload.requestId) || 0,
      url: payload.url || '',
      method: payload.method || 'GET',
      webContentsId: payload.windowId,
      frame: null,
      resourceType: payload.resourceType || 'other',
      referrer: (payload.requestHeaders && payload.requestHeaders.Referer) || '',
      timestamp: Date.now(),
      uploadData: [],
    };
    if (payload.requestHeaders) details.requestHeaders = { ...payload.requestHeaders };
    if (payload.responseHeaders) {
      details.responseHeaders = toHeaderArrays(payload.responseHeaders);
      details.statusCode = payload.statusCode || 200;
      details.statusLine = `HTTP/1.1 ${payload.statusCode || 200}`;
      details.fromCache = false;
    }
    if (payload.error) details.error = payload.error;
    return details;
  };

  // A blocking stage: run the listener, wait for its callback, and hand the
  // response back to the host.
  channel.handle('webRequest.dispatch', (payload) => {
    const entry = listeners.get(payload.stage);
    if (!entry) return {};
    let response = {};
    let answered = false;
    try {
      entry.listener(detailsFor(payload), (result) => {
        answered = true;
        response = result || {};
      });
    } catch (err) {
      console.error(`[main] webRequest ${payload.stage} listener threw:`, err && err.stack);
      return {};
    }
    if (!answered) return {};
    const reply = {};
    if (response.cancel) reply.cancel = true;
    if (response.redirectURL) reply.redirectURL = String(response.redirectURL);
    if (response.requestHeaders) reply.requestHeaders = response.requestHeaders;
    if (response.responseHeaders)
      reply.responseHeaders = fromHeaderArrays(response.responseHeaders);
    return reply;
  });

  // An observing stage: nothing to send back.
  channel.on('event:webRequest.event', (payload) => {
    const entry = listeners.get(payload.stage);
    if (!entry) return;
    try { entry.listener(detailsFor(payload)); }
    catch (err) {
      console.error(`[main] webRequest ${payload.stage} listener threw:`, err && err.stack);
    }
  });

  const webRequest = {};
  const define = (stage) => {
    const name = `on${stage[0].toUpperCase()}${stage.slice(1)}`;
    webRequest[name] = (filter, listener) => setListener(stage, filter, listener);
  };
  BLOCKING_STAGES.forEach(define);
  OBSERVING_STAGES.forEach(define);
  return webRequest;
}

module.exports = { createWebRequest };
