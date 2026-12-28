#!/bin/sh
# platform: host-agnostic -- Linux runner. usage: reboot.sh -- restarts the guest, and waits for ssh; 1 if either never comes
set -u
g() { timeout 60 ssh -o ConnectTimeout=5 mavericks "$@"; }
old=$(g -n 'sysctl -n kern.boottime'); s=$(date +%s)
[ -n "$old" ] || { echo "::error::no boot time from the guest"; exit 1; }
g -n 'sudo /usr/local/sbin/guest-macosx-shutdown -r' || :
until new=$(g -n 'sysctl -n kern.boottime' 2>/dev/null) && [ -n "$new" ] && [ "$new" != "$old" ]; do
  [ $(($(date +%s) - s)) -lt 900 ] || { echo "::error::the guest did not come back within 900 s"; exit 1; }
  sleep 5
done
echo "ssh answered after $(($(date +%s) - s)) s"
