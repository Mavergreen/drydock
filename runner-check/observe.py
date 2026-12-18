"""Disposable guest only. A separate HTTP receiver keeps the exact first receipt."""
from __future__ import print_function
import base64
import hashlib
import json
import os
import policy
import shutil
import select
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
    if mode != 'restrictive':
        raise ValueError('unexpected case')
    return dict(mode=mode, tickets=[uuid4().hex for i in range(4)], fresh=uuid4().hex,
                **{key:uuid4().hex for key in ('id','control','page','local','other')})

def stage(spec):
    page = read('worlds/index.html').replace(b'@PAGE@',spec['page'].encode())
    page = page.replace(b'@TICKET@',spec['tickets'][3].encode())
    for key in ('local','other','control','fresh'):
        if spec[key].encode() in page:
            raise ValueError('marker in document')
    return page

def documents(spec):
    route = '/'+spec['id']
    template = read('worlds/lifetime.html')
    for phase, suffix, idx in [('initial','',0),('child','/child',0),('reload','',1)]:
        yield route+suffix, template.replace(b'@ID@',spec['id'].encode()).replace(
            b'@PHASE@',phase.encode()).replace(b'@TICKET@',spec['tickets'][idx].encode()).replace(
            b'@HOME@',spec['url'].encode()).replace(b'@AWAY@',spec['awayURL'].encode())
    yield route, stage(spec)

def away_document(spec):
    return read('worlds/lifetime.html').replace(b'@ID@',spec['id'].encode()).replace(
        b'@PHASE@',b'away').replace(b'@TICKET@',spec['tickets'][2].encode()).replace(
        b'@HOME@',spec['url'].encode()).replace(b'@AWAY@',spec['awayURL'].encode())

class Receiver(BaseHTTPRequestHandler):
    def log_message(self, *args):
        pass

    def do_GET(self):
        handler = self.server
        if not handler.docs or self.path != handler.docs[0][0]:
            self.send_error(404)
            return
        path,page = handler.docs.pop(0)
        handler.served.append([path,digest(page)])
        handler.sent = True
        self.send_response(200)
        self.send_header('Content-Type','text/html; charset=utf-8')
        self.send_header('Cache-Control','no-store')
        self.send_header('Content-Security-Policy',"default-src 'none'; script-src 'unsafe-inline'; connect-src 'self'; frame-src 'self'")
        self.send_header('Content-Length',str(len(page)))
        self.end_headers()
        self.wfile.write(page)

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
        rows = sp.check_output(['/bin/ps','-axo','pid=,ppid=,comm=']).decode('utf8','replace')
        handler.processes = [row for row in rows.splitlines()
                             if 'Worlds' in row or 'WebKit' in row or 'WebContent' in row]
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
    away = Server(('127.0.0.1',0),Receiver)
    away.timeout = .2
    away.sent = False
    away.receipt = None
    away.route = http.route
    spec['awayURL']='http://127.0.0.1:%d%s' % (away.server_port,away.route)
    away.docs = [(away.route,away_document(spec))]
    http.docs = list(documents(spec))
    http.served = away.served = []
    spec['served'] = http.served
    http.page = http.docs[-1][1]
    save(resources+'/inputs.json',json.dumps({k:spec[k] for k in
        ('url','local','other','control','tickets','fresh','awayURL')}).encode())
    exe = root+'/MacOS/Worlds'
    shutil.copy('renderer',exe)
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
                host=digest(read(exe)),
                sources={name:digest(read('worlds/'+name)) for name in os.listdir('worlds')})
    spec['started']=time.time()
    with open('results/stdout','wb') as out, open('results/stderr','wb') as err:
        child=sp.Popen([exe], cwd=work, stdout=out, stderr=err, preexec_fn=os.setsid, close_fds=True)
        spec['host_pid']=child.pid
        try:
            while child.poll() is None and time.time()-spec['started'] < 45:
                ready,_,_ = select.select([http,away],[],[],.2)
                for server in ready:
                    server.handle_request()
                if away.receipt is not None:
                    spec['awayReceipt']=away.receipt
                    spec['awayProcesses']=away.processes
                if http.receipt is not None:
                    spec['receipt']=http.receipt
                    spec['processes']=http.processes
                    spec['policy']=policy.sample(work,child.pid,http.processes)
                    save(work+'/sampled',b'1')
                    break
            while child.poll() is None and time.time()-spec['started'] < 45:
                time.sleep(.1)
        finally:
            http.server_close()
            away.server_close()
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
