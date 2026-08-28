'use strict';

// Runs in the page. Exercises the renderer half of the API and reports what it
// found to the main process, where the IPC suite asserts on it.

const { ipcRenderer, contextBridge, webFrame, webUtils } = require('electron');

const findings = {};

findings.ipcRendererShape = ['send', 'sendSync', 'invoke', 'on', 'once', 'removeListener']
  .every((name) => typeof ipcRenderer[name] === 'function');

findings.webFrameShape =
  typeof webFrame.setZoomFactor === 'function' && typeof webFrame.getZoomFactor === 'function';

findings.webUtilsShape = !!webUtils && typeof webUtils.getPathForFile === 'function';

findings.bridgeShape = window.__electronHostBridge
  ? `send=${typeof window.__electronHostBridge.send} ` +
    `sendSync=${typeof window.__electronHostBridge.sendSync}`
  : 'no bridge';

try {
  contextBridge.exposeInMainWorld('apiTestBridge', { answer: () => 42 });
  findings.contextBridge = true;
} catch (err) {
  findings.contextBridge = String(err && err.message);
}

try {
  findings.sendSync = ipcRenderer.sendSync('api-test-sync', 'ping');
} catch (err) {
  findings.sendSync = `threw: ${err && err.message}`;
}

// A message the main process sends the other way.
ipcRenderer.on('api-test-ping', (event, value) => {
  ipcRenderer.send('api-test-pong', `${value}:seen`);
});

// Both the resolving and the rejecting path through invoke, reported together
// once they have both settled.
Promise.all([
  ipcRenderer.invoke('api-test-invoke', 'value')
    .then((reply) => { findings.invoke = reply; },
      (err) => { findings.invoke = `rejected: ${err && err.message}`; }),
  ipcRenderer.invoke('api-test-invoke-throws')
    .then((reply) => { findings.invokeError = `resolved: ${reply}`; },
      (err) => { findings.invokeError = err && err.message; }),
]).then(() => {
  ipcRenderer.send('api-test-findings', findings);
  document.addEventListener('DOMContentLoaded', () => {
    ipcRenderer.send('api-test-findings', findings);
  });
});
