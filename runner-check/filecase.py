"""Two fresh disposable WKWebView hosts, one synthetic local document."""
from __future__ import print_function
import ctypes
import hashlib
import json
import os
import shutil
import signal
import struct
import subprocess as sp
import time
import uuid
import zlib
import policy

PAGE = b'''<!doctype html><meta charset="utf-8"><title>Local fixture</title>
<script>
const image = new Image();
function report(event) {
  window.webkit.messageHandlers.fixture.postMessage({
    run:'@RUN@', top:window === top, event:event.type,
    width:image.naturalWidth, height:image.naturalHeight
  });
}
image.onload = image.onerror = report;
image.src = 'fixture-@RUN@.png';
</script>
'''

PLIST = b'''<?xml version="1.0" encoding="UTF-8"?>
<plist version="1.0"><dict>
<key>CFBundleIdentifier</key><string>dev.fixture.grants</string>
<key>CFBundleName</key><string>Grants</string>
<key>CFBundleExecutable</key><string>Grants</string>
<key>CFBundlePackageType</key><string>APPL</string>
</dict></plist>'''


def save(path, contents):
    with open(path,'wb') as f:
        f.write(contents)


def digest(path):
    with open(path,'rb') as f:
        return hashlib.sha256(f.read()).hexdigest()


def png(width,height):
    def chunk(kind,payload):
        crc = zlib.crc32(kind+payload) & 0xffffffff
        return struct.pack('>I',len(payload))+kind+payload+struct.pack('>I',crc)
    header = struct.pack('>IIBBBBB',width,height,8,0,0,0,0)
    return (b'\x89PNG\r\n\x1a\n'+chunk(b'IHDR',header)
            +chunk(b'IDAT',zlib.compress((b'\0'+b'\x70'*width)*height))+chunk(b'IEND',b''))


def attempt(work, kind, path, image, lib, out, err):
    cwd = work+'/'+kind
    root = cwd+'/Grants.app/Contents'
    os.makedirs(root+'/MacOS')
    os.mkdir(root+'/Resources')
    exe = root+'/MacOS/Grants'
    shutil.copy('fileapp',exe)
    save(root+'/Info.plist',PLIST)
    grant = os.path.dirname(path) if kind=='directory' else path
    save(root+'/Resources/inputs.json',json.dumps(dict(path=path,grant=grant)).encode())
    record = dict(kind=kind,grant=grant,started=time.time(),exe=exe,host=digest(exe))
    proc = sp.Popen([exe],cwd=cwd,stdout=out,stderr=err,preexec_fn=os.setsid,close_fds=True)
    record['pid'] = proc.pid
    try:
        while proc.poll() is None and time.time()-record['started'] < 40:
            if 'ready' not in record and os.path.isfile(cwd+'/ready'):
                with open(cwd+'/ready','rb') as f:
                    ready = json.load(f)
                rows = sp.check_output(['/bin/ps','-axo','pid=,ppid=,comm=']).decode('utf8','replace')
                record['processes'] = [r for r in rows.splitlines() if 'WebKit' in r or 'Grants' in r]
                record['ready'] = ready
                pid = ready['renderer']
                if (ready['pid']==proc.pid and type(pid) is int and pid>1 and
                        any(r.split()==[str(pid),'1','com.apple.WebKit.WebContent'] for r in record['processes'])):
                    record['rendererPolicy'] = policy._query(lib,image,pid)
                    record['hostPolicy'] = policy._query(lib,image,proc.pid)
                save(cwd+'/sampled',b'1')
            time.sleep(.1)
    finally:
        record['timeout'] = proc.poll() is None
        if record['timeout']:
            os.killpg(proc.pid,signal.SIGKILL)
        record['status'] = proc.wait()
    record['finished'] = time.time()
    record['after'] = [digest(path),digest(image)]
    return record


def observe(work):
    token = uuid.uuid4().hex
    data = work+'/assets'
    os.mkdir(data)
    path = data+'/index.html'
    image = data+'/fixture-'+token+'.png'
    width,height = [n+1 for n in bytearray(os.urandom(2))]
    save(path,PAGE.replace(b'@RUN@',token.encode()))
    save(image,png(width,height))
    save('results/id',token.encode())
    lib = ctypes.CDLL(None,use_errno=True)
    spec = dict(id=token,observer=os.getpid(),path=path,image=image,width=width,height=height,
                hashes=[digest(path),digest(image)],attempts=[],
                observerPolicy=policy._query(lib,image,os.getpid()),control=policy._control(lib,image))
    with open('results/stderr','wb') as err:
        outputs = []
        for kind in ('directory','document'):
            with open(work+'/'+kind+'.out','wb') as out:
                record = attempt(work,kind,path,image,lib,out,err)
            spec['attempts'].append(record)
            with open(work+'/'+kind+'.out','rb') as f:
                raw = f.read()
            outputs.append(raw)
            if record['status'] or not raw:
                break
            if kind == 'directory' and json.loads(raw)['body'] != dict(
                    run=token,top=True,event='load',width=width,height=height):
                break
    save('results/stdout',b'\n'.join(outputs))
    if len(outputs)==2 and all(outputs) and all(
            r['status']==0 and 'ready' in r for r in spec['attempts']):
        spec['receipt'] = True
    save('results/status',b'0\n' if 'receipt' in spec else b'1\n')
    save('results/observer',json.dumps(spec,sort_keys=True).encode())
