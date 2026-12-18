#!/bin/bash
# Disposable 10.9.5 VM only. Install the WebKit frameworks and create a new standard user.
set -euo pipefail
test "$1" = --disposable-ci
test "$(sw_vers -productVersion)" = 10.9.5
test -x /usr/local/sbin/guest-macosx-shutdown
test "$(id -un)" = vagrant
test ! -e /Users/suitecheck
if id suitecheck 2>/dev/null || id 791 2>/dev/null; then exit 1; fi
for pkg in inputs/ca-certs*.pkg inputs/openssl*.pkg inputs/nodejs*.pkg; do
    sudo -n installer -pkg "$pkg" -target /
done
# Select the frameworks only, as in Mavergreen WhatsApp's guest smoke test.
mount=$(mktemp -d /private/tmp/webkit.XXXXXXXX)
hdiutil attach -nobrowse -quiet -readonly -mountpoint "$mount" inputs/Aqua.WebKit.dmg
{
    echo '<plist version="1.0"><array>'
    for choice in 2 3 4; do
        echo "<dict><key>choiceIdentifier</key><string>installer_choice_$choice</string><key>choiceAttribute</key><string>selected</string><key>attributeSetting</key><integer>0</integer></dict>"
    done
    echo '</array></plist>'
} > choices.plist
sudo -n installer -pkg "$mount/Install Aqua WebKit.pkg" -target / -applyChoiceChangesXML "$PWD/choices.plist"
hdiutil detach -quiet "$mount"
mkdir source/vendor source/runtime/prebuilt
cp /usr/local/mavergreen/node24/bin/node source/vendor/node
echo 'cdf808c7c310be2acabbd7936bc37d44666f6dcb570f079f48d5bdfd24fa106d  source/vendor/node' | shasum -a 256 -c -
cp host source/runtime/prebuilt/electron-webkit-host
sudo -n dscl . -create /Users/suitecheck
for entry in UniqueID:791 PrimaryGroupID:20 UserShell:/bin/bash NFSHomeDirectory:/Users/suitecheck RealName:SuiteCheck; do
    sudo -n dscl . -create /Users/suitecheck "${entry%:*}" "${entry#*:}"
done
sudo -n mkdir -m 700 /Users/suitecheck
sudo -n chown suitecheck:staff /Users/suitecheck
sudo -n sh inputs/login.sh suitecheck
mkdir /Users/Shared/desktop-suite
cp -R renderer policy.py guest.py observe.py worlds mode negative.py guest.pf probe endpoint source control.sh /Users/Shared/desktop-suite/
chmod -R a+rX /Users/Shared/desktop-suite
