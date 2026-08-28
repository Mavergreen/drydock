'use strict';
// Injected into every frame at didClearWindowObject, before page scripts run —
// the WebKit1 equivalent of an Electron preload script. Talks to the host
// through the WebScriptObject bridge, which dispatches in-process, so
// ipcRenderer.sendSync is genuinely synchronous.
(function () {
  // Feature detection in app and preload code reads these, so they are defined
  // before any early return below.
  if (!window.process) {
    window.process = {
      type: 'renderer', platform: 'darwin', arch: 'x64', pid: 0,
      versions: { electron: '28.0.0-webkit', chrome: '120.0.0.0', node: '24.6.0' },
      env: { NODE_ENV: 'production', USER: '', username: '', HOME: '', TMPDIR: '/tmp' },
      argv: [], argv0: 'electron', execPath: '',
      nextTick: function (fn) { setTimeout(fn, 0); },
      on: function () {}, once: function () {}, off: function () {},
      removeListener: function () {}, emit: function () {},
      cwd: function () { return '/'; }, uptime: function () { return 0; },
      hrtime: function () { return [0, 0]; },
      memoryUsage: function () { return { rss: 0, heapTotal: 0, heapUsed: 0 }; },
    };
  }
  if (window.__electronRuntime) return;
  var bridge = window.__electronHostBridge;
  if (!bridge) return;

  var listeners = Object.create(null);
  var invokeCallbacks = Object.create(null);
  var nextRequestId = 1;

  function emit(channel, args) {
    var handlers = listeners[channel];
    if (!handlers) return;
    var event = { senderId: 0, ports: [], preventDefault: function () {} };
    handlers.slice().forEach(function (entry) {
      try { entry.fn.apply(null, [event].concat(args)); }
      catch (e) { bridge.log('ipc listener for "' + channel + '" threw: ' + e); }
      if (entry.once) removeListener(channel, entry.fn);
    });
  }

  function addListener(channel, fn, once) {
    (listeners[channel] = listeners[channel] || []).push({ fn: fn, once: !!once });
  }

  function removeListener(channel, fn) {
    var handlers = listeners[channel];
    if (!handlers) return;
    listeners[channel] = handlers.filter(function (entry) { return entry.fn !== fn; });
  }

  // Electron's structured clone carries Errors across; JSON alone flattens them
  // to {}, which turns a real failure into an empty object at the far end.
  // The reverse of encodeValue, so an Error sent from the main process arrives
  // as an Error rather than a plain object.
  function decodeValue(value) {
    if (!value || typeof value !== 'object') return value;
    if (value.__error) {
      var error = new Error(value.message || '');
      if (value.name) error.name = value.name;
      if (value.stack) error.stack = value.stack;
      return error;
    }
    if (Array.isArray(value)) return value.map(decodeValue);
    var out = {};
    for (var key in value) if (Object.prototype.hasOwnProperty.call(value, key))
      out[key] = decodeValue(value[key]);
    return out;
  }

  function encodeArgs(args) {
    return args.map(function (value) { return encodeValue(value, 0); });
  }
  function encodeValue(value, depth) {
    if (value instanceof Error) {
      return { __error: true, name: value.name, message: value.message, stack: value.stack };
    }
    if (depth > 4 || value === null || typeof value !== 'object') return value;
    if (Array.isArray(value)) return value.map(function (v) { return encodeValue(v, depth + 1); });
    var out = {};
    for (var key in value) {
      if (!Object.prototype.hasOwnProperty.call(value, key)) continue;
      try { out[key] = encodeValue(value[key], depth + 1); } catch (e) { /* getters may throw */ }
    }
    return out;
  }

  var ipcRenderer = {
    send: function (channel) {
      var args = encodeArgs(Array.prototype.slice.call(arguments, 1));
      bridge.send(JSON.stringify({ channel: channel, args: args, mode: 'send' }));
    },
    sendSync: function (channel) {
      var args = encodeArgs(Array.prototype.slice.call(arguments, 1));
      var raw = bridge.sendSync(JSON.stringify({ channel: channel, args: args, mode: 'sendSync' }));
      // The host wraps the reply so that a bare value still travels as JSON.
      try { return decodeValue(JSON.parse(raw).value); } catch (e) { return undefined; }
    },
    invoke: function (channel) {
      var args = encodeArgs(Array.prototype.slice.call(arguments, 1));
      var requestId = nextRequestId++;
      return new Promise(function (resolve, reject) {
        invokeCallbacks[requestId] = { resolve: resolve, reject: reject };
        bridge.send(JSON.stringify({
          channel: channel, args: args, mode: 'invoke', requestId: requestId }));
      });
    },
    postMessage: function (channel, message) { ipcRenderer.send(channel, message); },
    on: function (channel, fn) { addListener(channel, fn, false); return ipcRenderer; },
    once: function (channel, fn) { addListener(channel, fn, true); return ipcRenderer; },
    addListener: function (channel, fn) { return ipcRenderer.on(channel, fn); },
    removeListener: function (channel, fn) { removeListener(channel, fn); return ipcRenderer; },
    removeAllListeners: function (channel) {
      if (channel) delete listeners[channel]; else listeners = Object.create(null);
      return ipcRenderer;
    },
    setMaxListeners: function () {},
    sendTo: function () { bridge.log('ipcRenderer.sendTo is not implemented'); },
  };

  var contextBridge = {
    exposeInMainWorld: function (key, api) {
      // Left writable and configurable: page code routinely reassigns or extends
      // what a preload exposed, and a locked property turns that into a
      // "readonly property" TypeError that aborts the app's startup.
      try {
        Object.defineProperty(window, key,
          { value: api, writable: true, configurable: true, enumerable: true });
      } catch (e) { window[key] = api; }
    },
    exposeInIsolatedWorld: function (world, key, api) { contextBridge.exposeInMainWorld(key, api); },
    // Preload and page share one world here, so the function runs directly and
    // its result is returned rather than marshalled across an isolation boundary.
    executeInMainWorld: function (spec) {
      if (!spec || typeof spec.func !== 'function') return undefined;
      try { return spec.func.apply(null, spec.args || []); }
      catch (e) { bridge.log('executeInMainWorld threw: ' + e); return undefined; }
    },
  };

  var webFrame = {
    setZoomFactor: function () {}, getZoomFactor: function () { return 1; },
    setZoomLevel: function () {}, getZoomLevel: function () { return 0; },
    setVisualZoomLevelLimits: function () {},
    executeJavaScript: function (code) {
      try { return Promise.resolve(window.eval(code)); }
      catch (e) { return Promise.reject(e); }
    },
    insertCSS: function (css) {
      var style = document.createElement('style');
      style.textContent = css;
      (document.head || document.documentElement).appendChild(style);
      return '';
    },
  };

  // A File carries no path of its own, so the host reports the paths of files
  // as they enter the page — dropped on it, or chosen in a file input — and
  // they are matched back to the File the app is holding.
  var notedFiles = [];
  window.__electronNoteFilePaths = function (entries) {
    notedFiles = (entries || []).concat(notedFiles).slice(0, 200);
  };

  var webUtils = {
    getPathForFile: function (file) {
      if (!file) return '';
      for (var i = 0; i < notedFiles.length; i++) {
        var noted = notedFiles[i];
        if (noted.name !== file.name) continue;
        // A name on its own can be ambiguous, so the size settles it when the
        // File reports one.
        if (typeof file.size === 'number' && noted.size !== file.size) continue;
        return noted.path;
      }
      return '';
    },
  };

  var electronModule = {
    ipcRenderer: ipcRenderer,
    contextBridge: contextBridge,
    webFrame: webFrame,
    webUtils: webUtils,
    shell: {
      openExternal: function (url) { ipcRenderer.send('__electron_shell_open', url); return Promise.resolve(); },
    },
    clipboard: {
      readText: function () { return ipcRenderer.sendSync('__electron_clipboard_read') || ''; },
      writeText: function (text) { ipcRenderer.send('__electron_clipboard_write', text); },
    },
    nativeImage: { createFromPath: function () { return null; }, createEmpty: function () { return null; } },
  };

  // Minimal CommonJS surface for app-supplied preload scripts.
  var moduleTable = {
    electron: electronModule,
    process: window.process,
    'electron/renderer': electronModule,
    events: makeEventsModule(),
    os: { platform: function () { return 'darwin'; }, homedir: function () { return ''; },
          release: function () { return ''; }, arch: function () { return 'x64'; },
          type: function () { return 'Darwin'; }, tmpdir: function () { return '/tmp'; },
          EOL: '\n' },
    path: makePathModule(),
  };

  function requireShim(name) {
    if (moduleTable[name]) return moduleTable[name];
    bridge.log('preload require("' + name + '") is not available in the renderer');
    return {};
  }

  function makeEventsModule() {
    function EE() { this._events = Object.create(null); }
    EE.prototype.on = function (name, fn) {
      (this._events[name] = this._events[name] || []).push(fn); return this; };
    EE.prototype.once = function (name, fn) {
      var self = this;
      function wrap() { self.removeListener(name, wrap); fn.apply(null, arguments); }
      return self.on(name, wrap); };
    EE.prototype.removeListener = function (name, fn) {
      var list = this._events[name];
      if (list) this._events[name] = list.filter(function (f) { return f !== fn; });
      return this; };
    EE.prototype.removeAllListeners = function (name) {
      if (name) delete this._events[name]; else this._events = Object.create(null); return this; };
    EE.prototype.emit = function (name) {
      var list = this._events[name];
      if (!list) return false;
      var args = Array.prototype.slice.call(arguments, 1);
      list.slice().forEach(function (fn) { fn.apply(null, args); });
      return true; };
    EE.prototype.setMaxListeners = function () { return this; };
    return { EventEmitter: EE, default: EE };
  }

  function makePathModule() {
    function normalizeParts(parts) {
      var out = [];
      parts.forEach(function (part) {
        if (part === '.' || part === '') return;
        if (part === '..') out.pop(); else out.push(part);
      });
      return out;
    }
    return {
      sep: '/',
      join: function () {
        var parts = Array.prototype.slice.call(arguments).join('/').split('/');
        var absolute = arguments[0] && arguments[0].charAt(0) === '/';
        return (absolute ? '/' : '') + normalizeParts(parts).join('/');
      },
      basename: function (p) { return String(p).split('/').pop(); },
      dirname: function (p) {
        var parts = String(p).split('/'); parts.pop();
        return parts.join('/') || '/'; },
      extname: function (p) {
        var base = String(p).split('/').pop(), dot = base.lastIndexOf('.');
        return dot > 0 ? base.slice(dot) : ''; },
      resolve: function () { return this.join.apply(this, arguments); },
    };
  }

  // WebKit1 has no BroadcastChannel. Messages are delivered to other channels of
  // the same name in this page, and to other windows via a localStorage ping,
  // which is the same transport the API is normally used for.
  if (typeof window.BroadcastChannel !== 'function') {
    var channels = Object.create(null);
    var STORAGE_PREFIX = '__eh_bc__';
    window.BroadcastChannel = function BroadcastChannel(name) {
      this.name = String(name);
      this.onmessage = null;
      this.onmessageerror = null;
      this._closed = false;
      this._listeners = [];
      (channels[this.name] = channels[this.name] || []).push(this);
    };
    window.BroadcastChannel.prototype.postMessage = function (message) {
      if (this._closed) throw new Error('BroadcastChannel is closed');
      var self = this;
      var peers = (channels[this.name] || []).filter(function (c) { return c !== self && !c._closed; });
      peers.forEach(function (peer) { peer._deliver(message); });
      // Other windows are reached through the main process. Same-origin
      // storage events are not delivered between WebViews here, so the host
      // relay is what makes this actually work across windows.
      try {
        ipcRenderer.send('__electron_broadcast', { name: self.name, message: message });
      } catch (e) { /* main process unavailable */ }
      try {
        window.localStorage.setItem(STORAGE_PREFIX + this.name,
          JSON.stringify({ v: message, t: Date.now(), r: Math.random() }));
      } catch (e) { /* storage may be unavailable */ }
    };

    // Delivered by the host relay.
    window.__electronDeliverBroadcast = function (name, message) {
      (channels[name] || []).forEach(function (c) { if (!c._closed) c._deliver(message); });
    };
    window.BroadcastChannel.prototype._deliver = function (data) {
      var event = { data: data, origin: location.origin, lastEventId: '', source: null, ports: [] };
      if (typeof this.onmessage === 'function') { try { this.onmessage(event); } catch (e) {} }
      this._listeners.forEach(function (fn) { try { fn(event); } catch (e) {} });
    };
    window.BroadcastChannel.prototype.addEventListener = function (type, fn) {
      if (type === 'message') this._listeners.push(fn);
    };
    window.BroadcastChannel.prototype.removeEventListener = function (type, fn) {
      if (type !== 'message') return;
      this._listeners = this._listeners.filter(function (f) { return f !== fn; });
    };
    window.BroadcastChannel.prototype.close = function () {
      this._closed = true;
      channels[this.name] = (channels[this.name] || []).filter(function (c) { return c !== this; }, this);
    };
    window.addEventListener('storage', function (event) {
      if (!event.key || event.key.indexOf(STORAGE_PREFIX) !== 0) return;
      var name = event.key.slice(STORAGE_PREFIX.length);
      var payload;
      try { payload = JSON.parse(event.newValue); } catch (e) { return; }
      (channels[name] || []).forEach(function (c) { if (!c._closed) c._deliver(payload && payload.v); });
    });
  }

  // Reports the result of a promise that executeJavaScript is waiting on.
  window.__electronSettleEval = function (id, result) {
    try {
      bridge.send(JSON.stringify({
        channel: '__electron_eval_settled', args: [{ id: id, result: result }], mode: 'send',
      }));
    } catch (e) { /* the bridge is gone */ }
  };

  // Apps mark the parts of a page that drag the window with -webkit-app-region,
  // which this engine drops at parse time. It does implement the older dashboard
  // regions, which carry the same meaning and which WebKit reports to the host,
  // so the declarations are translated. The rules are read from the stylesheet
  // text rather than the CSSOM, because by the time a rule is parsed the
  // property is already gone.
  function extractAppRegions(cssText) {
    var found = { drag: [], control: [] };
    if (!cssText || cssText.indexOf('-webkit-app-region') < 0) return found;
    var pattern = /-webkit-app-region\s*:\s*(no-drag|drag)/g;
    var match;
    while ((match = pattern.exec(cssText))) {
      var open = cssText.lastIndexOf('{', match.index);
      if (open < 0) continue;
      var previous = Math.max(cssText.lastIndexOf('}', open), cssText.lastIndexOf('{', open - 1));
      var selector = cssText.slice(previous + 1, open)
        .replace(/\/\*[\s\S]*?\*\//g, '').trim();
      if (!selector || selector.charAt(0) === '@') continue;
      (match[1] === 'drag' ? found.drag : found.control).push(selector);
    }
    return found;
  }

  function dashboardRuleText(found) {
    var rules = [];
    if (found.drag.length)
      rules.push(found.drag.join(',') +
        '{-webkit-dashboard-region:dashboard-region(drag rectangle)}');
    // A no-drag area is one the window must not move by, which is what a
    // control region means.
    if (found.control.length)
      rules.push(found.control.join(',') +
        '{-webkit-dashboard-region:dashboard-region(control rectangle)}');
    return rules.join('\n');
  }

  var translatedSheets = Object.create(null);
  var translationStyle = null;
  var translatedRules = [];

  function applyTranslatedRules() {
    if (!translatedRules.length) return;
    if (!translationStyle) {
      translationStyle = document.createElement('style');
      translationStyle.setAttribute('data-electron-drag-regions', '');
    }
    translationStyle.textContent = translatedRules.join('\n');
    if (window.__electronDragRegionsDebug)
      console.log('[drag-regions] ' + translatedRules.length + ' rule set(s): ' +
        translationStyle.textContent.replace(/\s+/g, ' ').slice(0, 400));
    var root = document.head || document.documentElement;
    if (root && translationStyle.parentNode !== root) root.appendChild(translationStyle);
    nudgeRegions();
  }

  // The engine keeps its region set until something marks it out of date, and a
  // rule arriving after the first layout does not do that on its own — which
  // leaves the window unable to be moved until the page happens to be laid out
  // again. Briefly adding an element that declares a region marks it.
  function nudgeRegions() {
    var root = document.documentElement;
    if (!root) return;
    var marker = document.createElement('div');
    marker.style.cssText = 'position:fixed;top:-2px;left:-2px;width:1px;height:1px;' +
      'pointer-events:none;-webkit-dashboard-region:dashboard-region(control rectangle)';
    root.appendChild(marker);
    void root.offsetHeight;
    setTimeout(function () {
      if (marker.parentNode) marker.parentNode.removeChild(marker);
      void root.offsetHeight;
    }, 50);
  }

  function translateCSSText(key, cssText) {
    if (translatedSheets[key]) return;
    translatedSheets[key] = true;
    var rules = dashboardRuleText(extractAppRegions(cssText));
    if (!rules) return;
    translatedRules.push(rules);
    applyTranslatedRules();
  }

  // A stylesheet the page fetched over the network is read again here. The
  // host fetches any the page itself is not allowed to read.
  function translateLinkedSheet(href) {
    if (translatedSheets[href]) return;
    var request = new XMLHttpRequest();
    request.open('GET', href, true);
    request.onload = function () { translateCSSText(href, request.responseText || ''); };
    request.onerror = function () {
      ipcRenderer.invoke('__electron_fetch_css', href).then(function (text) {
        translateCSSText(href, text || '');
      }, function () { translatedSheets[href] = true; });
    };
    try { request.send(); } catch (e) { request.onerror(); }
  }

  function scanForDragRegions() {
    var i;
    if (window.__electronDragRegionsDebug) {
      var sheets = document.querySelectorAll('style,link[rel~=stylesheet][href]');
      console.log('[drag-regions] scanning ' + sheets.length + ' sheet(s), ' +
        document.querySelectorAll('[style*="app-region"]').length + ' inline');
    }
    var styles = document.querySelectorAll('style');
    for (i = 0; i < styles.length; i++) {
      if (styles[i] === translationStyle) continue;
      translateCSSText('style:' + i + ':' + styles[i].textContent.length,
                       styles[i].textContent || '');
    }
    var links = document.querySelectorAll('link[rel~=stylesheet][href]');
    for (i = 0; i < links.length; i++) translateLinkedSheet(links[i].href);

    // An element can also carry the declaration on itself.
    var inline = document.querySelectorAll('[style*="app-region"]');
    for (i = 0; i < inline.length; i++) {
      var raw = inline[i].getAttribute('style') || '';
      var value = /-webkit-app-region\s*:\s*(no-drag|drag)/.exec(raw);
      if (!value) continue;
      inline[i].style.setProperty('-webkit-dashboard-region',
        value[1] === 'drag' ? 'dashboard-region(drag rectangle)'
                            : 'dashboard-region(control rectangle)');
    }
  }

  // An app can also set the region from script rather than a stylesheet. The
  // engine drops the property there too, so assignments are mirrored onto the
  // one it does understand.
  function mirrorScriptedRegions() {
    var declaration = window.CSSStyleDeclaration && window.CSSStyleDeclaration.prototype;
    if (!declaration || declaration.__electronAppRegion) return;
    declaration.__electronAppRegion = true;

    var regionValue = function (value) {
      var text = String(value == null ? '' : value).trim();
      if (text === 'drag') return 'dashboard-region(drag rectangle)';
      if (text === 'no-drag') return 'dashboard-region(control rectangle)';
      return '';
    };

    var setProperty = declaration.setProperty;
    declaration.setProperty = function (name, value, priority) {
      if (String(name).toLowerCase() === '-webkit-app-region') {
        var mapped = regionValue(value);
        if (mapped) {
          return setProperty.call(this, '-webkit-dashboard-region', mapped, priority);
        }
      }
      return setProperty.call(this, name, value, priority);
    };

    // The camel-cased form, which is how scripts usually reach for it.
    try {
      Object.defineProperty(declaration, 'webkitAppRegion', {
        configurable: true,
        get: function () { return this.getPropertyValue('-webkit-dashboard-region'); },
        set: function (value) {
          var mapped = regionValue(value);
          if (mapped) this.setProperty('-webkit-dashboard-region', mapped);
          else this.removeProperty('-webkit-dashboard-region');
        },
      });
    } catch (e) { /* the engine would not allow it */ }
  }

  if (window.__electronDragRegions) {
    var scanQueued = false;
    var observing = false;
    var queueScan = function () {
      // Watch for stylesheets and inline styles that arrive later. The document
      // does not exist yet when this runs, so the watch is set up on the first
      // scan the host asks for rather than now.
      if (!observing && window.MutationObserver && document.documentElement) {
        observing = true;
        new MutationObserver(queueScan).observe(document.documentElement,
          { childList: true, subtree: true, attributes: true, attributeFilter: ['style'] });
      }
      if (scanQueued) return;
      scanQueued = true;
      setTimeout(function () { scanQueued = false; scanForDragRegions(); }, 250);
    };
    // This runtime is installed while the previous document is still current,
    // so it cannot wait on this document's own events; the host calls in once
    // the page it belongs to has loaded.
    window.__electronScanDragRegions = queueScan;
    mirrorScriptedRegions();
  }

  // Whether the page is making sound. Media elements report it directly; a
  // WebAudio context counts while it is running and connected to the speakers.
  var audibleMedia = [];
  var runningContexts = 0;
  var lastAudible = false;
  function reportAudible() {
    var audible = audibleMedia.length > 0 || runningContexts > 0;
    if (audible === lastAudible) return;
    lastAudible = audible;
    try {
      bridge.send(JSON.stringify({
        channel: '__electron_audio_state', args: [{ audible: audible }], mode: 'send',
      }));
    } catch (e) { /* the bridge is gone */ }
  }
  function mediaAudible(element) {
    return !element.paused && !element.ended && !element.muted && element.volume > 0;
  }
  function trackMedia(event) {
    var element = event.target;
    if (!(element instanceof window.HTMLMediaElement)) return;
    var index = audibleMedia.indexOf(element);
    if (mediaAudible(element)) { if (index < 0) audibleMedia.push(element); }
    else if (index >= 0) audibleMedia.splice(index, 1);
    reportAudible();
  }
  ['play', 'playing', 'pause', 'ended', 'emptied', 'volumechange'].forEach(function (name) {
    document.addEventListener(name, trackMedia, true);
  });

  var AudioContextClass = window.AudioContext || window.webkitAudioContext;
  if (AudioContextClass) {
    var startMethods = ['resume', 'close', 'suspend'];
    var patched = function () {
      var context = new (Function.prototype.bind.apply(
        AudioContextClass, [null].concat(Array.prototype.slice.call(arguments))))();
      var counted = false;
      var sync = function () {
        var running = context.state === 'running';
        if (running === counted) return;
        counted = running;
        runningContexts += running ? 1 : -1;
        reportAudible();
      };
      context.addEventListener('statechange', sync);
      startMethods.forEach(function (name) {
        var original = context[name];
        if (typeof original !== 'function') return;
        context[name] = function () {
          var result = original.apply(context, arguments);
          if (result && typeof result.then === 'function') result.then(sync, sync);
          else sync();
          return result;
        };
      });
      sync();
      return context;
    };
    patched.prototype = AudioContextClass.prototype;
    window.AudioContext = patched;
    if (window.webkitAudioContext) window.webkitAudioContext = patched;
  }

  // A heartbeat the main process watches: if the page stops sending it, the
  // renderer is busy, which is what Electron reports as "unresponsive".
  setInterval(function () {
    try { bridge.send(JSON.stringify({ channel: '__electron_heartbeat', args: [], mode: 'send' })); }
    catch (e) { /* the bridge is gone */ }
  }, 2000);

  window.__electronRuntime = {
    require: requireShim,
    electron: electronModule,
    // Called by the host to deliver main-process messages.
    dispatch: function (message) {
      if (!message || !message.channel) return;
      if (message.channel === '__electron_broadcast_in') {
        var payload = message.args && message.args[0];
        if (payload) window.__electronDeliverBroadcast(payload.name, payload.message);
        return;
      }
      if (message.channel === '__electron_invoke_reply') {
        var requestId = message.args[0], ok = message.args[1], value = message.args[2];
        var entry = invokeCallbacks[requestId];
        if (!entry) return;
        delete invokeCallbacks[requestId];
        if (ok) entry.resolve(value); else entry.reject(new Error(String(value)));
        return;
      }
      emit(message.channel, message.args || []);
    },
  };

  window.require = window.require || requireShim;
})();
