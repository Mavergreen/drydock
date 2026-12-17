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
shasum -a 256 "$webkit/WebKit" source/vendor/node source/runtime/prebuilt/electron-webkit-host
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
if route -n get -inet6 default >/dev/null 2>&1; then exit 1; fi
mkdir -m 700 results
sudo -n chown suitecheck:staff results
/usr/local/bin/guest-macosx-aqua /usr/bin/env -i HOME=/Users/suitecheck USER=suitecheck LOGNAME=suitecheck PATH=/usr/bin:/bin:/usr/sbin:/sbin LC_ALL=en_US.UTF-8 /usr/bin/python2.7 -B -u guest.py --disposable-ci
sudo -n pfctl -si | grep 'Status: Enabled'
