'use strict';

// The suite's own HTTP server. Checks that have to observe real network
// behaviour — webRequest cancelling a load, a download landing on disk, a
// rewritten header arriving — are pointed at this rather than at the internet,
// so they are deterministic and work offline.

const http = require('http');
const fs = require('fs');

// A 4x4 PNG, used wherever a check needs real image bytes.
const PNG_FIXTURE =
  'iVBORw0KGgoAAAANSUhEUgAAAAQAAAAECAYAAACp8Z5+AAAAFUlEQVR42mP8z8BQz0AEYBxVSF+FAP' +
  '5FDvcfRYWgAAAAAElFTkSuQmCC';

const DOWNLOAD_SIZE = 64 * 1024;
const SLOW_DOWNLOAD_SIZE = 512 * 1024;

// A short WAV the audio checks can actually play.
function buildWav(seconds) {
  const rate = 8000;
  const samples = rate * seconds;
  const buffer = Buffer.alloc(44 + samples);
  buffer.write('RIFF', 0);
  buffer.writeUInt32LE(36 + samples, 4);
  buffer.write('WAVE', 8);
  buffer.write('fmt ', 12);
  buffer.writeUInt32LE(16, 16);
  buffer.writeUInt16LE(1, 20);          // PCM
  buffer.writeUInt16LE(1, 22);          // mono
  buffer.writeUInt32LE(rate, 24);
  buffer.writeUInt32LE(rate, 28);
  buffer.writeUInt16LE(1, 32);
  buffer.writeUInt16LE(8, 34);          // 8 bits per sample
  buffer.write('data', 36);
  buffer.writeUInt32LE(samples, 40);
  for (let i = 0; i < samples; i++)
    buffer[44 + i] = 128 + Math.round(40 * Math.sin((i / rate) * 2 * Math.PI * 440));
  return buffer;
}

function start() {
  const png = Buffer.from(PNG_FIXTURE, 'base64');
  const wav = buildWav(30);
  const downloadBody = Buffer.alloc(DOWNLOAD_SIZE, 'a');
  const slowBody = Buffer.alloc(SLOW_DOWNLOAD_SIZE, 'b');
  const state = { feedRequests: 0 };

  // Writes the headers for a body that honours Range, which is what lets a
  // paused download resume, and reports which part of it was asked for. The
  // body itself is left to the caller, so a route can send it all at once or a
  // piece at a time.
  const writeRangeHead = (request, response, body, headers) => {
    const range = /^bytes=(\d+)-(\d*)$/.exec(request.headers.range || '');
    const common = {
      'Accept-Ranges': 'bytes',
      'Last-Modified': new Date(0).toUTCString(),
      ETag: '"api-test-fixture"',
      ...headers,
    };
    if (!range) {
      response.writeHead(200, { ...common, 'Content-Length': body.length });
      return { start: 0, end: body.length - 1, partial: false };
    }
    const start = parseInt(range[1], 10);
    const end = range[2] ? parseInt(range[2], 10) : body.length - 1;
    response.writeHead(206, {
      ...common,
      'Content-Range': `bytes ${start}-${end}/${body.length}`,
      'Content-Length': end - start + 1,
    });
    return { start, end, partial: true };
  };

  // Writes a body a piece at a time, so a check has time to interrupt it.
  const trickle = (response, body, from, to, done) => {
    const chunk = 32 * 1024;
    let offset = from;
    const timer = setInterval(() => {
      if (offset > to) {
        clearInterval(timer);
        response.end();
        if (done) done();
        return;
      }
      const end = Math.min(offset + chunk - 1, to);
      response.write(body.slice(offset, end + 1));
      offset = end + 1;
    }, 60);
    response.on('close', () => clearInterval(timer));
  };

  const server = http.createServer((request, response) => {
    const url = request.url.split('?')[0];

    if (url === '/page') {
      response.writeHead(200, { 'Content-Type': 'text/html' });
      response.end('<html><body id="served">ok' +
        '<img id="asset" src="/asset.png">' +
        '</body></html>');
      return;
    }
    if (url === '/redirect-page') {
      response.writeHead(200, { 'Content-Type': 'text/html' });
      response.end('<html><body id="served">ok' +
        '<img id="asset" src="/missing.png">' +
        '</body></html>');
      return;
    }
    if (url === '/audio-page') {
      response.writeHead(200, { 'Content-Type': 'text/html' });
      response.end('<html><body id="audio-page">' +
        '<audio id="sound" src="/tone.wav" loop></audio>' +
        '<script>' +
        'window.startAudio=function(){var a=document.getElementById("sound");' +
        'a.volume=0.01;return a.play()&&true};' +
        'window.stopAudio=function(){document.getElementById("sound").pause();return true};' +
        '</script></body></html>');
      return;
    }
    if (url === '/asset.png') {
      response.writeHead(200, { 'Content-Type': 'image/png', 'Content-Length': png.length });
      response.end(png);
      return;
    }
    if (url === '/tone.wav') {
      const range = writeRangeHead(request, response, wav, { 'Content-Type': 'audio/wav' });
      response.end(wav.slice(range.start, range.end + 1));
      return;
    }
    // A page that navigates itself the moment it loads, which cancels the
    // navigation that brought it here.
    if (url === '/self-navigates') {
      response.writeHead(200, { 'Content-Type': 'text/html' });
      response.end('<html><body id="self-navigates">' +
        '<script>location.replace("/plain");</script></body></html>');
      return;
    }
    if (url === '/redirects-once') {
      response.writeHead(302, { Location: '/plain' });
      response.end();
      return;
    }
    // A page whose script keeps the renderer busy for a while, the way a
    // heavy load does.
    if (url === '/busy-page') {
      response.writeHead(200, { 'Content-Type': 'text/html' });
      response.end('<html><body id="busy">' +
        '<script>var end = Date.now() + 12000; while (Date.now() < end) {}</script>' +
        '</body></html>');
      return;
    }
    // A page that marks a drag region the way an Electron app does.
    if (url === '/drag-region-page') {
      response.writeHead(200, { 'Content-Type': 'text/html' });
      response.end('<html><head><style>' +
        'html,body{margin:0;height:100%}' +
        '#bar{-webkit-app-region:drag;height:40px;background:#611f69}' +
        '#bar button{-webkit-app-region:no-drag}' +
        '</style></head><body id="drag-page">' +
        '<div id="bar"><button id="btn">no-drag</button></div></body></html>');
      return;
    }
    if (url === '/plain') {
      response.writeHead(200, { 'Content-Type': 'text/plain' });
      response.end('plain text body');
      return;
    }
    if (url === '/echo-headers') {
      response.writeHead(200, { 'Content-Type': 'text/plain' });
      response.end(JSON.stringify(request.headers));
      return;
    }
    if (url === '/echo-body') {
      let body = '';
      request.on('data', (chunk) => { body += chunk.toString(); });
      request.on('end', () => {
        response.writeHead(200, { 'Content-Type': 'text/plain' });
        response.end(body);
      });
      return;
    }
    if (url === '/download') {
      const range = writeRangeHead(request, response, downloadBody, {
        'Content-Type': 'application/octet-stream',
        'Content-Disposition': 'attachment; filename="api-test-download.bin"',
      });
      response.end(downloadBody.slice(range.start, range.end + 1));
      return;
    }
    if (url === '/slow-download') {
      const range = writeRangeHead(request, response, slowBody, {
        'Content-Type': 'application/octet-stream',
        'Content-Disposition': 'attachment; filename="api-test-slow.bin"',
      });
      trickle(response, slowBody, range.start, range.end);
      return;
    }
    if (url === '/feed') {
      state.feedRequests += 1;
      response.writeHead(200, { 'Content-Type': 'application/json' });
      response.end(JSON.stringify({ name: '99.0.0', url: `${'http://127.0.0.1'}/update.zip` }));
      return;
    }
    response.writeHead(404, { 'Content-Type': 'text/plain' });
    response.end('not found');
  });

  return new Promise((resolve) => {
    server.listen(0, '127.0.0.1', () => {
      resolve({
        server,
        url: `http://127.0.0.1:${server.address().port}`,
        state,
        pngFixture: PNG_FIXTURE,
        downloadSize: DOWNLOAD_SIZE,
        slowDownloadSize: SLOW_DOWNLOAD_SIZE,
      });
    });
  });
}

module.exports = { start, PNG_FIXTURE };
