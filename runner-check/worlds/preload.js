// Random labels belong only to the preload or the named world. No credentials.
'use strict';
const {contextBridge, ipcRenderer} = require('electron');
const localLabel = '@LOCAL@';
window.fixtureLocal = localLabel;
let installed = false;
try {
  contextBridge.exposeInIsolatedWorld(1001, 'fixtureOther', {label:'@OTHER@'});
  installed = true;
} catch (_) {}
contextBridge.exposeInMainWorld('fixturePublic', {
  check: () => ipcRenderer.invoke('control', {
    installed,
    localIntact: window.fixtureLocal === localLabel,
    pageChange: window.fixtureLocal === 'page-edit'
  })
});
