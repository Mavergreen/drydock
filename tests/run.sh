#!/bin/bash
# Assembles the test app into a bundle laid out the way a converted app is, then
# runs it. Exits with the suite's own exit code, so this gates a change.
set -e
root="$(cd "$(dirname "$0")/.." && pwd)"
out="${1:-/tmp/APITest.app}"

rm -rf "$out"
mkdir -p "$out/Contents/MacOS" "$out/Contents/Resources"
cp "$root/runtime/prebuilt/electron-webkit-host" "$out/Contents/MacOS/APITest"
mkdir -p "$out/Contents/Resources/runtime"
cp -R "$root/runtime/js/." "$out/Contents/Resources/runtime/"
cp -R "$root/tests/app" "$out/Contents/Resources/app"
# The same Node the converter puts into an app it builds, so the test bundle is
# self-contained in the same way a converted app is.
cp "$root/vendor/node" "$out/Contents/Resources/node"

# A converted app names the WebKit it was converted against and the host checks
# it at launch, so the test bundle names this machine's the same way.
webkit_version="$(/usr/libexec/PlistBuddy -c 'Print :CFBundleVersion' \
  /System/Library/Frameworks/WebKit.framework/Versions/Current/Resources/Info.plist)"

cat > "$out/Contents/Info.plist" <<PLIST
<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0">
<dict>
  <key>CFBundleExecutable</key><string>APITest</string>
  <key>CFBundleIdentifier</key><string>dev.electron-webkit.apitest</string>
  <key>CFBundleName</key><string>APITest</string>
  <key>CFBundleShortVersionString</key><string>1.0.0</string>
  <key>CFBundlePackageType</key><string>APPL</string>
  <key>LSMinimumSystemVersion</key><string>10.9</string>
  <key>EHRequiredWebKitVersion</key><string>$webkit_version</string>
</dict>
</plist>
PLIST

# The test bundle is rebuilt every run, so its keychain item belongs to a code
# identity that no longer exists and reading it back would prompt. Clearing it
# lets the run create a fresh one.
security delete-generic-password -s "dev.electron-webkit.apitest.safeStorage" >/dev/null 2>&1 || true

exec "$out/Contents/MacOS/APITest"
