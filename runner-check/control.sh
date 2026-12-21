#!/bin/bash
# Disposable guest over SSH. The machine remains filtered until the Linux host stops it.
set -euo pipefail
cd /Users/Shared/desktop-suite
test "$(id -un)" = vagrant
test "$(id -u suitecheck)" = 791
test "$(stat -f %Su /dev/console)" = suitecheck
test "$(sw_vers -productVersion)" = 10.9.5
sw_vers
webkit=/System/Library/Frameworks/WebKit.framework/Versions/Current
/usr/libexec/PlistBuddy -c 'Print :CFBundleVersion' "$webkit/Resources/Info.plist"
shasum -a 256 "$webkit/WebKit" parityapp source/vendor/node source/runtime/prebuilt/electron-webkit-host
# Disable IPv6 on the disposable VM's network services, then inspect live routes.
services=$(networksetup -listallnetworkservices | sed '1d; /^\*/d')
test -n "$services"
while IFS= read -r service; do
    sudo -n networksetup -setv6off "$service"
done <<< "$services"
sudo -n pfctl -si | grep 'Status: Disabled'
sudo -n pfctl -nf guest.pf
sudo -n pfctl -f guest.pf
/usr/bin/python2.7 -B guest.py before
sudo -n pfctl -e
/usr/bin/python2.7 -B guest.py during
sudo -n pfctl -d
/usr/bin/python2.7 -B guest.py after
sudo -n pfctl -e
/usr/bin/python2.7 -B guest.py restricted
sudo -n pfctl -vvs rules
sudo -n pfctl -si | grep 'Status: Enabled'
# No IPv6 default route is acceptable in this diagnostic.
netstat -rn -f inet6 | awk '
    $1 == "Destination" { header=1 }
    $1 == "default" || $1 == "::/0" { routes++ }
    END { print "ipv6_defaults=" routes+0; exit (!header || routes != 0) }'
# Give only the synthetic test zone a local negative resolver. Keep PF enabled.
/usr/bin/python2.7 -B -u negative.py > dns.log &
server=$!
trap 'kill "$server" 2>/dev/null || true; cat dns.log' EXIT
sleep 1
grep -q '^negative_ready=1$' dns.log
sudo -n mkdir -p /etc/resolver
test ! -e /etc/resolver/api-test.invalid
printf 'nameserver 127.0.0.1\nport 53053\n' | sudo -n tee /etc/resolver/api-test.invalid >/dev/null
sleep 4
/usr/bin/python2.7 -B - <<'PYCONTROL'
import signal, socket
signal.alarm(15)
try:
    socket.getaddrinfo("control.api-test.invalid.", 80)
except socket.gaierror as exc:
    if exc.errno != socket.EAI_NONAME:
        raise
else:
    raise SystemExit("unexpected address for negative control")
PYCONTROL
for attempt in 1 2 3; do grep -q '^control_nxdomain=1$' dns.log && break; sleep 1; done
grep -q '^control_nxdomain=1$' dns.log
echo 'Starting the Aqua account checks'
mkdir -m 700 results
sudo -n chown suitecheck:staff results
/usr/local/bin/guest-macosx-aqua /usr/bin/env -i HOME=/Users/suitecheck USER=suitecheck LOGNAME=suitecheck PATH=/usr/bin:/bin:/usr/sbin:/sbin LC_ALL=en_US.UTF-8 /usr/bin/python2.7 -B -u guest.py --disposable-ci
sudo -n pfctl -vvs rules
sudo -n pfctl -vsi
sudo -n pfctl -si | grep 'Status: Enabled'

# Only the message subset for this guest's random fixture label goes to private capture.
marker=$(sudo -n -u suitecheck cat results/id)
[[ "$marker" =~ ^[0-9a-f]{32}$ ]]
/usr/bin/logger -t FixtureAudit "receipt-$marker"
sleep 3
sudo -n /usr/bin/syslog -F bsd -k Message Seq "$marker" |
    sudo -n -u suitecheck /bin/sh -c 'umask 077; cat > results/audit'
