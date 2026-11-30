#!/bin/sh
# platform: host-agnostic
# spec: the analyzer is imported from shipyard unchanged; IMPORTED.sha256
# holds the hashes taken in the shipyard checkout, not from the copies.
set -eu
passed=
trap 'rc=$?; [ "$rc" -ne 0 ] || [ -n "$passed" ] || rc=1; exit $rc' EXIT
cd "$(dirname "$0")/../.."
shasum -a 256 -c tests/objc/IMPORTED.sha256
passed=1
echo 'PASS: import_identity_test.sh'
