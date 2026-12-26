# platform: host-agnostic
# Sourced by objc-reference-set-test.sh and objc-reference-rebuild-test.sh; needs ROOT (this checkout).
# spec: those two tests prove reference/objc is what the committed recipe makes from pinned inputs, so when none of
#       those inputs changed since a pass on this host, the result cannot have changed. The inputs are every file
#       the staged tree (stage_objc_scripts: shipyard's scripts, the copied scripts, tools/, components/,
#       reference/, tests/lib/, tests/data/) reaches, the test script, its fixtures/ and the libs it sources
#       (build/msc.sh among them), the
#       drydock-objc and drydock-macho-rewrite it runs, the host clang's version and the CLANG22 path the fixtures
#       are built with, the path (not the contents) of a clang prefix override, and the system the runtime capture
#       reads: SystemVersion.plist (the OS build), and the installed-package receipts, which move with an update
#       that keeps the build. An input that cannot be read makes the hash unique to that run, so nothing skips. Hashing the staged tree itself, not a list beside it, keeps the set in step with what is staged.
#       The stamp lives in DRYDOCK_REFERENCE_STAMPS (CTest points it into the build tree); without it nothing
#       skips. Only a pass writes a stamp; DRYDOCK_OBJC_FORCE=1 runs regardless.

# reference_inputs_hash STAGED TEST_SCRIPT: one sha256 over the inputs.
reference_inputs_hash() {
  {
    (cd "$1" && find -L . -type f -print | LC_ALL=C sort | tr '\n' '\0' | xargs -0 shasum -a 256) || echo "unreadable $1 $$ $(date +%s)"
    for _f in "$2" "${DRYDOCK_SYSTEM_VERSION:-/System/Library/CoreServices/SystemVersion.plist}" "$ROOT/build/msc.sh" "$ROOT"/tests/lib/*.sh "$ROOT"/tests/objc/lib/*.sh "${DRYDOCK_OBJC:-}" "${DRYDOCK_MACHO_REWRITE:-}"; do
      [ -f "$_f" ] && printf '%s  %s\n' "$(shasum -a 256 < "$_f" | cut -d' ' -f1)" "${_f#"$ROOT"/}"
    done
    for _d in "$(dirname "$2")/fixtures" "${DRYDOCK_RECEIPTS:-/var/db/receipts}"; do
      [ ! -d "$_d" ] || (cd "$_d" && find -L . -type f -print | LC_ALL=C sort | tr '\n' '\0' | xargs -0 shasum -a 256) || echo "unreadable $_d $$ $(date +%s)"
    done
    echo "host-clang $("${DRYDOCK_HOST_CLANG:-/usr/bin/clang}" --version 2>&1 | head -1)"
    echo "clang22 ${CLANG22:-pinned}"
    echo "clang-prefix-path ${MAVERGREEN_OBJC_CLANG_PREFIX:-pinned}"
  } | shasum -a 256 | cut -d' ' -f1
}

# reference_stamp_check NAME HASH: exits 77, saying so, when the last pass of NAME here had these inputs.
reference_stamp_check() {
  [ -n "${DRYDOCK_REFERENCE_STAMPS:-}" ] && [ "${DRYDOCK_OBJC_FORCE:-}" != 1 ] || return 0
  _stamp="$DRYDOCK_REFERENCE_STAMPS/$1"
  [ -f "$_stamp" ] && [ "$(sed -n 1p "$_stamp")" = "$2" ] || return 0
  echo "SKIP $1: inputs unchanged since the pass at $(sed -n 2p "$_stamp"); DRYDOCK_OBJC_FORCE=1 reruns"
  exit 77
}

# reference_stamp_write NAME HASH: after a pass, records it.
reference_stamp_write() {
  [ -n "${DRYDOCK_REFERENCE_STAMPS:-}" ] || return 0
  mkdir -p "$DRYDOCK_REFERENCE_STAMPS" && printf '%s\n%s\n' "$2" "$(date '+%Y-%m-%d %H:%M %Z')" > "$DRYDOCK_REFERENCE_STAMPS/$1"
}
