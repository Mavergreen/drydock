#!/bin/sh
# Platform: disposable macOS CI sessions only. Report flags in the job log.
set -eu
umask 077
test "$1" = --disposable-ci
binary=$PWD/runner-check/probe
case "$(uname -m):$(sw_vers -productVersion)" in
    x86_64:10.9.5|arm64:26.*) ;;
    *) exit 2 ;;
esac
uname -m
sw_vers -productVersion
launchctl managername
shasum -a 256 "$binary"
work=$(mktemp -d /private/tmp/drydock-runner.XXXXXXXX)
trap 'rm -rf "$work"' EXIT
cd "$work"
"$binary" --disposable-ci
