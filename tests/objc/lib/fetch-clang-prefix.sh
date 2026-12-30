#!/bin/sh
# platform: host-agnostic -- a test loads libclang into its own architecture.
# Select the native x86_64 package even on a newer Intel Mac; Shipyard's
# default mac host selects clang22-cross for Apple Silicon.
set -eu
[ "$#" -eq 1 ] || { echo 'usage: fetch-clang-prefix.sh PIN_DIR' >&2; exit 2; }
case "$(uname -s):${DRYDOCK_OBJC_ARCH:-$(uname -m)}" in
  Darwin:x86_64) host=mac109 ;;
  Darwin:arm64) host=mac ;;
  Linux:x86_64) host=linux ;;
  *) echo 'fetch-clang-prefix: unsupported host architecture' >&2; exit 4 ;;
esac
CLANG22_HOST=$host sh "${SHIPYARD_SCRIPTS:?names Shipyard scripts}/fetch_clang22.sh" "$1"
