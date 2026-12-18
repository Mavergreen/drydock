// Disposable CI desktop. The only IPC operation returns an opaque public control value.
'use strict';
const {app, BrowserWindow, ipcMain} = require('electron');
const path = require('path');
const cfg = require('./trial.json');
const record = fields => console.log('WITNESS ' + JSON.stringify({...fields, id: cfg.id}));
if (cfg.appSandbox) app.enableSandbox();
let win;
ipcMain.handle('control', (event, state) => {
  const same = !!win && event.sender === win.webContents;
  record({event: 'echo', same, state});
  return same ? cfg.control : null;
});
app.whenReady().then(async () => {
  record({event: 'configuration', pid: process.pid, preferences: cfg.preferences, mode: cfg.mode});
  win = new BrowserWindow({width: 360, height: 240,
    webPreferences: {...cfg.preferences, preload: path.join(__dirname, 'preload.js')}});
  await win.loadURL(cfg.url);
  record({event: 'loaded', url: win.webContents.getURL()});
}).catch(err => record({event:'error', reason:String(err)}));
setTimeout(() => app.quit(), 22000);
