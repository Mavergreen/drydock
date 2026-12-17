'use strict';

// utilityProcess. Electron runs these as a child process with a message
// channel to the main process, which is what child_process.fork provides.

const { EventEmitter } = require('events');
const childProcess = require('child_process');

class UtilityProcess extends EventEmitter {
  constructor(modulePath, args = [], options = {}) {
    super();
    this.child = childProcess.fork(modulePath, args || [], {
      env: { ...process.env, ...(options.env || {}) },
      cwd: options.cwd,
      execArgv: options.execArgv || [],
      stdio: options.stdio === 'pipe' ? ['pipe', 'pipe', 'pipe', 'ipc'] : undefined,
      serialization: 'json',
    });
    this.pid = this.child.pid;
    this.stdout = this.child.stdout;
    this.stderr = this.child.stderr;
    this.child.on('message', (message) => this.emit('message', message));
    this.child.on('spawn', () => this.emit('spawn'));
    this.child.on('error', (err) => this.emit('error', err));
    this.child.on('exit', (code) => this.emit('exit', code === null ? 0 : code));
    setImmediate(() => this.emit('spawn'));
  }

  postMessage(message) {
    if (this.child.connected) this.child.send(message);
  }

  kill() {
    if (this.child.killed) return false;
    this.child.kill();
    return true;
  }
}

const utilityProcess = {
  fork: (modulePath, args, options) => new UtilityProcess(modulePath, args, options),
};

module.exports = { utilityProcess, UtilityProcess };
