#!/bin/bash
# Linux CI only. Fetch public fixtures by immutable identity before starting the guest.
set -euo pipefail
pin=50646792971a554743669c2276d9c23ee8758b52
repo="$RUNNER_TEMP/converter"
git init -q "$repo"
git -C "$repo" fetch -q --depth=1 https://github.com/Wowfunhappy/Electron-Converter.git "$pin"
test "$(git -C "$repo" rev-parse FETCH_HEAD^{tree})" = b551fbd385b2310ad07b936ff70ae5640b9bec59
mkdir source
git -C "$repo" archive "$pin" | tar -xf - -C source
mkdir inputs
cd inputs
fetch() {
    gh release download "$2" -R "$1" -p "$3"
    echo "$4  $3" | sha256sum -c -
}
fetch Mavergreen/ca-certs 3.135.0-mavericks.8 ca-certs-3.135.0-mavericks.8.pkg e5c5978940c0511dea06a1521768dcfa94a8e3291d557bac2c18b1228318bdbe
fetch Mavergreen/openssl-35 3.5.10-mavericks.15 openssl35-3.5.10-mavericks.15.pkg 23dae323789e81797b0f8d16ee97ae9b1360c22dad93af05732dcb4ab26cf750
fetch Mavergreen/nodejs-24 24.24.0-mavericks.6 nodejs-24.24.0-mavericks.6.pkg 507ff597e8e0896c88105b3b42ef1521cef76f4095c1a61a4ac44a98e4ff754c
fetch Wowfunhappy/WebKit 9625.2.8.11.9.1 Aqua.WebKit.dmg 543fc85690db01229260ecdf1d76dba3a6571e824986e4148d1fe616e90b5b71
gh api 'repos/Mavergreen/mavericks-vm/contents/scripts/guest-aqua.sh?ref=b7f8fc1451915c010b3f437934aefc2c1a3efb24' -H 'Accept: application/vnd.github.raw+json' > login.sh
echo '5fec8ad7d4aa5ca0214b9df0da6b79a78aaf89d64946495361f048fa14818110  login.sh' | sha256sum -c -
