"""Disposable 10.9.5 guest only. WKWebView parity modes, one crash-isolated host per mode."""
from __future__ import print_function
import json
import os
import select
import shutil
import signal
import subprocess as sp
import time
import uuid
try:
    from BaseHTTPServer import BaseHTTPRequestHandler, HTTPServer
except ImportError:
    from http.server import BaseHTTPRequestHandler, HTTPServer

MODES = ('storage-partitions', 'secondary-window', 'iframe-access', 'host-gated-destroy',
         'unguarded-window', 'unguarded-iframe', 'holder-window', 'holder-reply', 'holder-frame', 'holder-all',
         'teardown-stop', 'teardown-blank', 'teardown-handler', 'teardown-close', 'teardown-all',
         'closed-revival', 'popup-teardown', 'popup-control')
HOLDERS = ('window', 'reply', 'frame', 'all')
TEARDOWNS = ('stop', 'blank', 'handler', 'close', 'all')

COMMON = b'''<!doctype html><meta charset="utf-8"><script>
var T='@TOKEN@';
var DOC=Math.random().toString(16).slice(2)+Date.now().toString(16);
var BR=window.webkit&&window.webkit.messageHandlers&&window.webkit.messageHandlers.bridge;
function post(o){o.doc=DOC;var p=BR.postMessage(o);if(p&&p.catch)p.catch(function(){});return p;}
function delayed(id){BR.postMessage({op:'delayed',id:id,doc:DOC}).then(
  function(v){window.__got=v;post({op:'got',id:id,v:v});},
  function(e){window.__err=String(e);post({op:'err',id:id,e:String(e)});});}
function leaf(){return location.pathname.split('/').pop();}
</script>
'''

PAGES = {
    '/storage/': b'''<script>
var role=leaf();
if(role==='writer'){document.cookie='fixture='+T+'; path=/';try{localStorage.setItem('fixture',T);}catch(e){}}
var ls=null;try{ls=localStorage.getItem('fixture');}catch(e){ls='error:'+e.name;}
post({op:'storage',role:role,cookie:document.cookie,localStorage:ls});
</script>''',
    '/popup-child/': b'''<script>
var who=leaf();
BR.postMessage({op:'ping',doc:DOC}).then(function(r){post({op:'child',who:who,opener:window.opener!==null,pong:r});});
</script>''',
    '/popup-req': b'''<script>
window.__popup=window.open('/life?req=p','_blank');post({op:'opened',which:'p',isNull:window.__popup===null});
</script>''',
    '/popup': b'''<script>
var d=window.open('/popup-child/deny','_blank');post({op:'opened',which:'deny',isNull:d===null});
var a=window.open('/popup-child/allow','_blank');post({op:'opened',which:'allow',isNull:a===null});
</script>''',
    '/frame-child/': b'''<script>
var who=leaf(),pb,inv=false;
try{pb=typeof window.parent.hostBridge;
    if(pb==='object'||pb==='function'){window.parent.hostBridge.echo(who);inv=true;}}
catch(e){pb=e.name||String(e);}
var report={op:'child',who:who,parentBridge:pb,invokedClaim:inv,ownHandler:typeof BR,origin:location.origin};
try{window.parent.postMessage({relay:report},'*');}catch(e){}
if(BR)post(report);
</script>''',
    '/frames': b'''<script>
window.hostBridge=Object.freeze({echo:function(from){return post({op:'echo',from:from});}});
window.hostBridge.echo('main');
window.addEventListener('message',function(e){if(e.data&&e.data.relay){var r=e.data.relay;r.relayed=true;r.relayOrigin=e.origin;post(r);}});
</script><iframe src="/frame-child/same"></iframe><iframe src="@B@/frame-child/cross"></iframe>''',
    '/life-parent': b'''<script>post({op:'ready',req:'',q:location.search});</script>
<iframe src="/life?req=i&child=1"></iframe>''',
    '/life': b'''<script>
var m=/req=(\\w+)/.exec(location.search);
post({op:'ready',req:m?m[1]:'',q:location.search});
if(m)delayed(m[1]);
</script>''',
}

PLIST = b'''<?xml version="1.0" encoding="UTF-8"?>
<plist version="1.0"><dict>
<key>CFBundleIdentifier</key><string>dev.fixture.parity</string>
<key>CFBundleName</key><string>Parity</string>
<key>CFBundleExecutable</key><string>Parity</string>
<key>CFBundlePackageType</key><string>APPL</string>
<key>CFBundleShortVersionString</key><string>1.0.0</string>
<key>EHRequiredWebKitVersion</key><string>9625.2.8.11.9.1</string>
</dict></plist>'''


def save(path, data):
    with open(path, 'wb') as out:
        out.write(data)


def page(path, token, b_origin):
    for prefix in sorted(PAGES, key=len, reverse=True):
        if path == prefix or (prefix.endswith('/') and path.startswith(prefix)) or \
                path.split('?')[0] == prefix:
            body = COMMON + PAGES[prefix]
            return body.replace(b'@TOKEN@', token.encode()).replace(b'@B@', b_origin.encode())
    return None


class Handler(BaseHTTPRequestHandler):
    def log_message(self, *args):
        pass

    def do_GET(self):
        server = self.server
        server.hits.append([server.label, self.path, time.time()])
        body = page(self.path, server.token, server.b_origin)
        if body is None:
            self.send_error(404)
            return
        self.send_response(200)
        self.send_header('Content-Type', 'text/html; charset=utf-8')
        self.send_header('Cache-Control', 'no-store')
        self.send_header('Content-Length', str(len(body)))
        self.end_headers()
        self.wfile.write(body)


class Server(HTTPServer):
    def get_request(self):
        conn, peer = HTTPServer.get_request(self)
        conn.settimeout(2)
        return conn, peer


def run_mode(work, mode, token, servers, err):
    cwd = os.path.join(work, mode)
    root = cwd + '/Parity.app/Contents'
    os.makedirs(root + '/MacOS')
    os.mkdir(root + '/Resources')
    exe = root + '/MacOS/Parity'
    shutil.copy('parityapp', exe)
    save(root + '/Info.plist', PLIST)
    a = 'http://127.0.0.1:%d' % servers[0].server_port
    save(root + '/Resources/inputs.json', json.dumps(dict(mode=mode, token=token, a=a)).encode())
    for s in servers:
        s.hits = []
    record = dict(mode=mode, started=time.time(), processes=[])
    seen = set()
    err.write(('\n== %s\n' % mode).encode())
    err.flush()
    with open(cwd + '.out', 'wb') as out:
        child = sp.Popen([exe], cwd=cwd, stdout=out, stderr=err, preexec_fn=os.setsid, close_fds=True)
        record['pid'] = child.pid
        last = 0
        try:
            while child.poll() is None and time.time() - record['started'] < 40:
                ready, _, _ = select.select(servers, [], [], .1)
                for s in ready:
                    s.handle_request()
                if time.time() - last > .5:
                    last = time.time()
                    rows = sp.check_output(['/bin/ps', '-axo', 'pid=,ppid=,comm=']).decode('utf8', 'replace')
                    for r in rows.splitlines():
                        if ('WebKit' in r or 'Parity' in r) and r not in seen:
                            seen.add(r)
                            record['processes'].append(r.strip())
        finally:
            record['timeout'] = child.poll() is None
            if record['timeout']:
                try:
                    os.killpg(child.pid, signal.SIGKILL)
                except OSError:
                    pass
            record['status'] = child.wait()
            try:
                os.killpg(child.pid, signal.SIGKILL)
            except OSError:
                pass
    record['finished'] = time.time()
    record['hits'] = [h for s in servers for h in s.hits]
    with open(cwd + '.out', 'rb') as f:
        raw = f.read()
    record['stdout'] = raw.decode('utf8', 'replace')
    try:
        record['report'] = json.loads(raw)
    except ValueError:
        record['report'] = None
    return record


def assemble(token, records):
    modes = {}
    for mode in MODES[:4]:
        rec = records[mode]
        rep = dict(rec['report'] or {})
        rep['status'] = rec['status']
        modes[mode] = rep
    sw = modes['secondary-window']
    if isinstance(sw.get('deny'), dict):
        hits = len([h for h in records['secondary-window']['hits'] if h[1].startswith('/popup-child/deny')])
        sw['deny']['serverHits'] = hits
        sw['deny']['extraViews'] = hits + int(sw['deny'].get('denyDocMessages') or 0)
    unguarded = dict(status=0)
    for case in ('window', 'iframe'):
        rec = records['unguarded-' + case]
        part = (rec['report'] or {}).get(case)
        if not isinstance(part, dict):
            part = dict(ran=False, threw=None)
        part = dict(part, status=rec['status'], timeout=rec['timeout'])
        if rec['status'] != 0:
            unguarded['status'] = rec['status']
        unguarded[case] = part
    modes['unguarded-destroy'] = unguarded
    holders = {}
    for variant in HOLDERS:
        rec = records['holder-' + variant]
        part = (rec['report'] or {}).get('holder')
        if not isinstance(part, dict):
            part = dict(ran=False)
        holders[variant] = dict(part, status=rec['status'], timeout=rec['timeout'])
    modes['dealloc-holders'] = holders
    teardowns = {}
    for variant in TEARDOWNS:
        rec = records['teardown-' + variant]
        part = (rec['report'] or {}).get('teardown')
        if not isinstance(part, dict):
            part = dict(ran=False)
        teardowns[variant] = dict(part, status=rec['status'], timeout=rec['timeout'])
    modes['teardown'] = teardowns
    for mode, key in (('closed-revival', 'revival'), ('popup-teardown', 'popup')):
        rec = records[mode]
        part = (rec['report'] or {}).get(key)
        if not isinstance(part, dict):
            part = dict(ran=False)
        modes[mode] = dict(part, status=rec['status'], timeout=rec['timeout'])
    rec = records['popup-control']
    control = (rec['report'] or {}).get('popup')
    if not isinstance(control, dict):
        control = dict(ran=False)
    modes['popup-teardown']['control'] = dict(control, status=rec['status'], timeout=rec['timeout'])
    return dict(token=token, modes=modes)


def observe(work):
    token = uuid.uuid4().hex
    save('results/id', token.encode())
    servers = []
    for label in ('a', 'b'):
        s = Server(('127.0.0.1', 0), Handler)
        s.label, s.token, s.hits = label, token, []
        servers.append(s)
    b_origin = 'http://127.0.0.1:%d' % servers[1].server_port
    for s in servers:
        s.b_origin = b_origin
    webkit = sp.check_output(['/usr/libexec/PlistBuddy', '-c', 'Print :CFBundleVersion',
                              '/System/Library/Frameworks/WebKit.framework/Versions/Current/Resources/Info.plist'])
    spec = dict(id=token, observer=os.getpid(), webkit=webkit.decode().strip(), records={})
    with open('results/stderr', 'wb') as err:
        for mode in MODES:
            spec['records'][mode] = run_mode(work, mode, token, servers, err)
    for s in servers:
        s.server_close()
    spec['parity'] = assemble(token, spec['records'])
    save('results/stdout', b'\n'.join(spec['records'][m]['stdout'].encode('utf8') for m in MODES))
    complete = all(spec['records'][m]['report'] is not None for m in MODES[:4])
    if complete:
        spec['receipt'] = True
    save('results/status', b'0\n' if complete else b'1\n')
    save('results/observer', json.dumps(spec, sort_keys=True).encode())
