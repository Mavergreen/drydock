"""Hosted disposable arm64 control only. Never launches an application under test."""
import errno
import ipaddress
import os
from pathlib import Path
import platform
import re
import secrets
import select
import signal
import socket
import subprocess as sp
import sys
import tempfile
import time

ROOT = Path(__file__).resolve().parent
PYTHON = [sys.executable, '-B', '-I', str(Path(__file__).resolve())]


def check(label, value):
    print('%s=%d' % (label, bool(value)), flush=True)
    if not value:
        raise ValueError(label)


def child_probe(args):
    # Only numeric addresses supplied by the supervisor. Send a random control.
    host, port, proto, token = args
    ip = ipaddress.ip_address(host)
    if not ip.is_loopback and host != local_interface():
        raise ValueError('non-local')
    kind = {'tcp': socket.SOCK_STREAM, 'udp': socket.SOCK_DGRAM}[proto]
    with socket.socket(socket.AF_INET if ip.version == 4 else socket.AF_INET6, kind) as sock:
        sock.settimeout(2)
        try:
            sock.connect((host, int(port)))
            sock.sendall(token.encode('ascii'))
        except OSError as exc:
            if exc.errno in (errno.EPERM,errno.EACCES):
                print("denied",flush=True)
                return 77
            raise
        return 0


def dns_socket():
    # Connect and close, with no resolver request.
    with socket.socket(socket.AF_UNIX) as client:
        client.settimeout(2)
        try:
            client.connect('/var/run/mDNSResponder')
        except OSError as exc:
            if exc.errno in (errno.EPERM,errno.EACCES):
                print("denied",flush=True)
                return 77
            raise
        return 0


def child(args):
    if args[0] == 'descendant':
        return sp.call(PYTHON + args[1:], timeout=5)
    if args[0] == 'wait':
        worker = sp.Popen(['/bin/sleep', '25'])
        print(worker.pid, flush=True)
        worker.wait()
        return 1
    try:
        return dns_socket() if args[0] == 'dns' else child_probe(args)
    except OSError:
        return 78


def run(argv, work, env, restricted=True, deadline=10):
    if restricted:
        profile = (ROOT/'modern.sb').read_text()
        if restricted == 'sealed':
            profile = profile.replace('(allow network-outbound (remote ip "localhost:*"))', '')
        argv = ['/usr/bin/sandbox-exec','-p',profile] + argv
    with sp.Popen(argv, cwd=work, env=env, start_new_session=True, stdin=sp.DEVNULL,
                  stdout=sp.PIPE, stderr=sp.PIPE) as proc:
        try:
            data, errors = proc.communicate(timeout=deadline)
            return proc.returncode, data, errors
        except sp.TimeoutExpired:
            try:
                os.killpg(proc.pid, signal.SIGKILL)
            except ProcessLookupError:
                pass
            data, errors = proc.communicate(timeout=4)
            return 124, data, errors


def challenge(work, env, addr, proto, phase, label):
    kind = {'tcp': socket.SOCK_STREAM, 'udp': socket.SOCK_DGRAM}[proto]
    ip = ipaddress.ip_address(addr)
    token = secrets.token_hex(16)
    with socket.socket(socket.AF_INET if ip.version == 4 else socket.AF_INET6,kind) as server:
        server.bind((addr, 0))
        server.settimeout(1)
        if proto == 'tcp':
            server.listen(1)
        args = [addr,str(server.getsockname()[1]),proto,token]
        if phase == 'nested':
            args.insert(0,'descendant')
        status, output, _ = run(PYTHON+args, work, env, 'sealed' if phase == 'sealed' else phase != 'before')
        received = None
        if select.select([server],[],[],.3)[0]:
            if proto == 'tcp':
                conn, peer = server.accept()
                with conn:
                    conn.settimeout(1)
                    received = conn.recv(64)
            else:
                received, peer = server.recvfrom(64)
        print('sample_%s_%s_%s_status=%d' % (label,proto,phase,status))
        print('sample_%s_%s_%s_token=%d' % (label,proto,phase,received == token.encode('ascii')))
        if phase == 'before' or (ip.is_loopback and phase != 'sealed'):
            return status == 0 and received == token.encode('ascii') and peer[0] == addr
        return status == 77 and output.strip()==b"denied" and received is None


def local_interface():
    raw = sp.check_output(['/sbin/ifconfig','-a'], timeout=5).decode()
    for addr in re.findall(r'^\s*inet ([0-9.]+) ',raw,re.M):
        ip = ipaddress.ip_address(addr)
        if ip.is_private and not ip.is_loopback and not ip.is_link_local and not ip.is_unspecified:
            return addr
    raise ValueError('no assigned private IPv4')


def main():
    from modern_keys import temporary
    check('hosted_arm', os.environ.get('RUNNER_ENVIRONMENT') == 'github-hosted' and
          os.environ.get('GITHUB_ACTIONS') == 'true' and platform.machine() == 'arm64'
          and platform.mac_ver()[0].startswith('26.') and os.getuid() != 0)
    check('aqua', sp.check_output(['/bin/launchctl','managername']).strip() == b'Aqua')
    offline = sp.check_output(['/usr/sbin/scutil','--dns'],timeout=5)
    proxies = sp.check_output(['/usr/sbin/scutil','--proxy'],timeout=5)
    print('configured_dns=%d' % (b'nameserver[' in offline))
    print('proxy_enabled=%d' % bool(re.search(rb'Enable\s*:\s*1',proxies)))
    env = {k:os.environ[k] for k in ('USER','HOME','LOGNAME','TMPDIR') if k in os.environ}
    env.update(PATH='/usr/bin:/bin:/usr/sbin:/sbin',LC_ALL='C')
    with tempfile.TemporaryDirectory(dir='/private/tmp') as work:
        code, _, err = run(['/usr/bin/true'],work,env)
        if code:
            print('profile_status=%d' % code)
            print('profile_error='+ascii(err[:300]))
            # Preserve independent checks even when the network profile fails.
            with temporary(work):
                status, data, _ = run([str(ROOT/'probe'),'--window-only'],work,env,
                                      restricted=False,deadline=30)
                print('plain_window_status=%d' % status)
                for key in ('loopback','appkit_visible','window_closed','observer_visible'):
                    print('plain_%s_checked=%d' % (key,(key+'=1').encode() in data.splitlines()))
        check('profile',code == 0)
        outcomes = []
        address = local_interface()
        for name, addr in [('local4','127.0.0.1'),('local6','::1'),('interface4',address)]:
            for proto in ['tcp','udp']:
                for phase in ['before','sealed','restricted','nested']:
                    ok = challenge(work,env,addr,proto,phase,name)
                    outcomes.append(ok)
                    print('%s_%s_%s=%d' % (name,proto,phase,ok),flush=True)
        for phase in ['before','restricted','nested']:
            args = ['descendant','dns'] if phase == 'nested' else ['dns']
            status = run(PYTHON+args,work,env,phase != 'before')[0]
            outcomes.append(status == (0 if phase == 'before' else 77))
            print('dns_socket_%s_status=%d' % (phase,status))
        status, data, _ = run(PYTHON+['wait'],work,env,deadline=3)
        gone = False
        if status == 124 and data.strip().isdigit() and int(data)>1:
            for attempt in range(20):
                try:
                    os.kill(int(data),0)
                except ProcessLookupError:
                    gone = True
                    break
                time.sleep(.1)
        outcomes.append(gone)
        print('supervisor_timeout=%d' % gone)
        with temporary(work):
            status,data,_ = run([str(ROOT/'probe'),'--window-only'],work,env,deadline=30)
            outcomes.append(status == 0)
            print('window_status=%d' % status)
            for key in ('loopback','appkit_visible','window_closed','observer_visible'):
                flag = (key+'=1').encode() in data.splitlines()
                outcomes.append(flag)
                print('%s_checked=%d' % (key,flag))
    check('sampled_controls', all(outcomes))


if __name__ == '__main__':
    if sys.argv[1:] == ['--disposable-ci']:
        main()
    elif len(sys.argv)>1:
        sys.exit(child(sys.argv[1:]))
    else:
        sys.exit(2)
