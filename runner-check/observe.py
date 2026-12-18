"""Disposable guest only. A separate HTTP receiver keeps the exact first receipt."""
from __future__ import print_function
import base64
import hashlib
import json
import os
import shutil
import signal
import subprocess as sp
import time
from uuid import uuid4
try:
    from BaseHTTPServer import BaseHTTPRequestHandler, HTTPServer
except ImportError:
    from http.server import BaseHTTPRequestHandler, HTTPServer

def read(path):
    with open(path, 'rb') as src:
        return src.read()

def save(path, data):
    with open(path, 'wb') as out:
        out.write(data)

def digest(data):
    return hashlib.sha256(data).hexdigest()

def trial(mode):
    modes = json.loads(read('worlds/modes.json'))
    return dict(mode=mode, preferences=modes[mode], appSandbox=mode=='app-sandbox',
                **{key:uuid4().hex for key in ('id','control','page','local','other')})

def stage(app, spec):
    os.mkdir(app)
    for name in ('index.js', 'package.json'):
        shutil.copyfile('worlds/'+name, app+'/'+name)
    preload = read('worlds/preload.js').replace(b'@LOCAL@',spec['local'].encode()).replace(
        b'@OTHER@',spec['other'].encode())
    save(app+'/preload.js', preload)
    public = {k:spec[k] for k in ('id','url','mode','control','preferences','appSandbox')}
    save(app+'/trial.json',json.dumps(public,sort_keys=True).encode())
    page = read('worlds/index.html').replace(b'@PAGE@',spec['page'].encode())
    for key in ('local','other','control'):
        if spec[key].encode() in page:
            raise ValueError('marker in document')
    return page

class Receiver(BaseHTTPRequestHandler):
    def log_message(self, *args):
        pass

    def do_GET(self):
        handler = self.server
        if self.path != handler.route or handler.sent:
            self.send_error(404)
            return
        handler.sent = True
        self.send_response(200)
        self.send_header('Content-Type','text/html; charset=utf-8')
        self.send_header('Cache-Control','no-store')
        self.send_header('Content-Security-Policy',"default-src 'none'; script-src 'unsafe-inline'; connect-src 'self'")
        self.send_header('Content-Length',str(len(handler.page)))
        self.end_headers()
        self.wfile.write(handler.page)

    def do_POST(self):
        handler = self.server
        if self.path != handler.route or not handler.sent or handler.receipt is not None:
            self.send_error(404)
            return
        count = int(self.headers.get('Content-Length','0'))
        if not 1 <= count <= 4096:
            self.send_error(400)
            return
        data = self.rfile.read(count)
        if len(data) != count:
            return
        handler.receipt = dict(body=base64.b64encode(data).decode(), path=self.path,
                               peer=self.client_address, at=time.time())
        # Keep the request open while sampling both loopback endpoints.
        try:
            rows = sp.check_output(['/usr/sbin/lsof','-nP','-Fpcn','-iTCP:%d' % self.client_address[1]])
            handler.receipt['connections'] = rows.decode('utf8','replace')
        except (OSError, sp.CalledProcessError):
            handler.receipt['connections'] = None
        self.send_response(204)
        self.end_headers()

class Server(HTTPServer):
    def get_request(self):
        conn, peer = HTTPServer.get_request(self)
        conn.settimeout(2)
        return conn,peer

def observe(work, mode):
    spec = trial(mode)
    http = Server(('127.0.0.1',0),Receiver)
    http.timeout = .2
    http.sent = False
    http.receipt = None
    http.route = '/'+spec['id']
    spec['url'] = 'http://127.0.0.1:%d%s' % (http.server_port, http.route)
    root = os.path.join(work, 'Worlds.app/Contents')
    resources = root+'/Resources'
    os.makedirs(root+'/MacOS')
    os.mkdir(resources)
    app = resources+'/app'
    http.page = stage(app,spec)
    exe = root+'/MacOS/Worlds'
    shutil.copy('source/runtime/prebuilt/electron-webkit-host',exe)
    shutil.copy('source/vendor/node',resources+'/node')
    shutil.copytree('source/runtime/js',resources+'/runtime')
    save(root+'/Info.plist',b'''<?xml version="1.0" encoding="UTF-8"?>
<plist version="1.0"><dict>
<key>CFBundleIdentifier</key><string>dev.fixture.worlds</string>
<key>CFBundleName</key><string>Worlds</string>
<key>CFBundleExecutable</key><string>Worlds</string>
<key>CFBundlePackageType</key><string>APPL</string>
<key>CFBundleShortVersionString</key><string>1.0.0</string>
<key>EHRequiredWebKitVersion</key><string>9625.2.8.11.9.1</string>
</dict></plist>''')
    spec.update(page_hash=digest(http.page), observer=os.getpid(),
                host=digest(read(exe)), node=digest(read(resources+'/node')),
                fixture={name:digest(read(app+'/'+name)) for name in os.listdir(app)},
                sources={name:digest(read('worlds/'+name)) for name in os.listdir('worlds')})
    spec['started']=time.time()
    with open('results/stdout','wb') as out, open('results/stderr','wb') as err:
        child=sp.Popen([exe], cwd=work, stdout=out, stderr=err, preexec_fn=os.setsid, close_fds=True)
        spec['host_pid']=child.pid
        try:
            while child.poll() is None and time.time()-spec['started'] < 45:
                http.handle_request()
                if http.receipt is not None:
                    spec['receipt']=http.receipt
                    spec['processes']=sp.check_output(['/bin/ps','-axo','pid=,ppid=,comm=']).decode(
                        'utf8','replace').splitlines()
                    spec['processes']=[row for row in spec['processes']
                        if len(row.split()) >= 3 and str(child.pid) in row.split()[:2]]
                    break
            while child.poll() is None and time.time()-spec['started'] < 45:
                time.sleep(.1)
        finally:
            http.server_close()
            spec['timeout']=child.poll() is None
            try:
                os.killpg(child.pid, signal.SIGKILL)
            except OSError as error:
                import errno
                if error.errno != errno.ESRCH:
                    raise
        rc=child.wait()
    spec.update(status=rc, finished=time.time(), sent=http.sent)
    save('results/status',('%d\n' % rc).encode())
    save('results/observer',json.dumps(spec,sort_keys=True).encode())
