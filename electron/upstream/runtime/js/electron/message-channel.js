'use strict';

// MessageChannelMain and MessagePortMain. A pair of ports that pass structured
// messages to each other, and can be handed to a renderer, where they arrive as
// the ports on an ipcRenderer event.

const { EventEmitter } = require('events');

let nextPortId = 1;

class MessagePortMain extends EventEmitter {
  constructor() {
    super();
    this.id = nextPortId++;
    this.peer = null;
    this.started = false;
    this.closed = false;
    // Messages that arrive before start() is called wait here, the way a
    // MessagePort queues until it is started.
    this.queue = [];
  }

  postMessage(message, transfer) {
    if (this.closed || !this.peer) return;
    this.peer.receive({ data: message, ports: transfer || [] });
  }

  receive(event) {
    if (this.closed) return;
    if (!this.started) { this.queue.push(event); return; }
    this.emit('message', event);
  }

  start() {
    if (this.started || this.closed) return;
    this.started = true;
    const queued = this.queue;
    this.queue = [];
    for (const event of queued) this.emit('message', event);
  }

  close() {
    if (this.closed) return;
    this.closed = true;
    this.queue = [];
    this.emit('close');
    const peer = this.peer;
    this.peer = null;
    if (peer && !peer.closed) peer.close();
  }

  // Listening for messages implies starting, as it does in the DOM.
  on(event, listener) {
    const result = super.on(event, listener);
    if (event === 'message') this.start();
    return result;
  }
}

class MessageChannelMain {
  constructor() {
    this.port1 = new MessagePortMain();
    this.port2 = new MessagePortMain();
    this.port1.peer = this.port2;
    this.port2.peer = this.port1;
  }
}

module.exports = { MessageChannelMain, MessagePortMain };
