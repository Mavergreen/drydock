#!/bin/bash
# Linux VM controller. Bound the entire guest lifetime independently of the suite.
set -euo pipefail
umask 077
pid=$(cat /mnt/mavericks-vm/qemu.pid)
[[ "$pid" =~ ^[0-9]+$ && $(cat "/proc/$pid/comm") == qemu-system-* ]]
stop_guest() {
    if [[ -r "/proc/$pid/comm" && $(cat "/proc/$pid/comm") == qemu-system-* ]]; then
        kill -KILL "$pid"
    fi
}
trap stop_guest EXIT
guest() { timeout 25 ssh -F "$HOME/.ssh/config" -n mavericks "$@"; }
boot=$(guest 'sysctl -n kern.boottime')
guest 'sudo /usr/local/sbin/guest-macosx-shutdown -r' || true
until now=$(guest 'sysctl -n kern.boottime' 2>/dev/null) && test -n "$now" && test "$now" != "$boot"; do
    if (( SECONDS > 500 )); then exit 1; fi
    sleep 5
done
until guest '/usr/local/bin/guest-macosx-aqua --check'; do
    if (( SECONDS > 680 )); then exit 1; fi
    sleep 5
done
# Use a single pre-existing SSH connection across the final filter. Keep suite bytes off CI logs.
rc=0
timeout -k 10 450 ssh -F "$HOME/.ssh/config" -n mavericks '
    set -eu
    cd /Users/Shared/desktop-suite
    /bin/bash control.sh >&2
    sudo -n -u suitecheck /usr/bin/python2.7 -B guest.py --collect
' | openssl cms -encrypt -binary -aes-256-cbc -outform DER -out "$RUNNER_TEMP/suite.der" recipient.pem || rc=$?
stop_guest
trap - EXIT
sleep 1
kill -0 "$(cat "$RUNNER_TEMP/listener.pid")" 2>/dev/null || exit 1
printf 'tcp before\nudp before\ntcp after\nudp after\n' | cmp - "$RUNNER_TEMP/receipts"
echo 'Independent receiver matched the four permitted controls.'
exit "$rc"
