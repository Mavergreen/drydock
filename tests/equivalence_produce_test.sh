#!/bin/sh
# platform: host-agnostic -- runs equivalence.sh produce over stub tools and placeholder inputs
# spec: tests/equivalence.sh produce -- drydock-objc's and drydock-resources' findings exit (1) is an output, any
#   other exit, or the findings exit where none is expected, fails produce, and a tool killed by a signal is named as one: an arm64-only crash must read as a crash.
set -u
HERE=$(cd "$(dirname "$0")" && pwd)
T=$(mktemp -d "${TMPDIR:-/tmp}/eqprod.XXXXXX") || exit 1
passed=
trap 'rc=$?; rm -rf "$T"; [ "$rc" -ne 0 ] || [ -n "$passed" ] || rc=1; exit $rc' EXIT
fails=0
pass() { echo "PASS $1"; }
flunk() { echo "FAIL $1"; fails=$((fails + 1)); }

mkdir -p "$T/in/objc/root/bin" "$T/bin"
for f in fixture.macho libimpl.dylib impl.o impl-fat.o user.o chained-x86_64.dylib chained-arm64.dylib \
         libimpl-ar.a libimpl-libtool.a collections.nib objc/root/bin/classify; do
  echo "placeholder $f" > "$T/in/$f"
done
# Each edit makes a changed copy, each read prints a line, as the real tools would.
cat > "$T/bin/drydock-macho-rewrite" <<'EOF'
#!/bin/sh
if [ $# -eq 2 ] && [ -f "$1" ] && [ "$1" != "$2" ] && ! [ -e "$2" ]; then cat > /dev/null; { cat "$1"; echo edited; } > "$2"; exit 0; fi
echo "$1 of $2"
EOF
for t in patch_macho add_version_min change_dylib; do
  printf '#!/bin/sh\ncase %s in patch_macho) { cat "$1"; echo %s; } > "$2" ;; *) echo %s >> "$1" ;; esac\n' "$t" "$t" "$t" > "$T/bin/$t"
done
cat > "$T/bin/drydock-resources" <<'EOF'
#!/bin/sh
[ "$1" = dump ] && { echo "dump of $2"; exit 0; }
while [ $# -gt 1 ]; do [ "$1" = --report ] && { echo '{"findings": 1}' > "$2"; }; shift; done
echo "resources $1"; exit 1
EOF
cat > "$T/bin/drydock-xcode" <<'EOF'
#!/bin/sh
case $* in
  *refuse-missing-file*) echo "drydock-xcode: refused: $*" >&2; exit 1 ;;
  "inputs "*) while [ $# -gt 1 ]; do [ "$1" = --output ] && echo "{\"inputs\": 1}" > "$2"; shift; done ;;
esac
echo "xcode $*"
EOF
objc() {  # BODY: the stub drydock-objc
  printf '#!/bin/sh\n%s\n' "$1" > "$T/bin/drydock-objc"
  chmod +x "$T/bin"/*
}
produce() { rm -rf "$T/out"; sh "$HERE/equivalence.sh" produce "$T/bin" "$T/in" "$T/out" > "$T/log" 2>&1; }

objc 'case $1 in evidence) echo digest ;; *) while [ $# -gt 1 ]; do [ "$1" = --report ] && echo "{}" > "$2"; shift; done; exit 1 ;; esac'
if produce; then
  [ -s "$T/out/objc-analyze.json" ] && [ -s "$T/out/resources-check-collections.json" ] \
    && [ -s "$T/out/objc-tree-digest.txt" ] && [ -s "$T/out/resources-dump-collections.txt" ] \
    && pass "a findings exit is accepted, and the reports kept as outputs" \
    || flunk "produce passed without the objc and resources outputs: $(ls "$T/out" | tr '\n' ' ')"
else flunk "produce refused analyze's findings exit: $(tail -3 "$T/log")"; fi

objc 'case $1 in evidence) echo digest ;; *) kill -SEGV $$ ;; esac'
if produce; then flunk "produce accepted a drydock-objc killed by SIGSEGV"
elif grep -qF 'objc-analyze: drydock-objc died of signal 11 (SEGV)' "$T/log"; then pass "a crash is named as a signal"
else flunk "the crash was not named: $(tail -3 "$T/log")"; fi

objc 'case $1 in evidence) echo digest ;; *) exit 2 ;; esac'
if produce; then flunk "produce accepted drydock-objc exiting 2"
elif grep -qF 'objc-analyze: drydock-objc exited 2, not 1' "$T/log"; then pass "an exit above the findings exit fails, saying so"
else flunk "exit 2 was not named: $(tail -3 "$T/log")"; fi

objc 'case $1 in evidence) exit 1 ;; *) while [ $# -gt 1 ]; do [ "$1" = --report ] && echo "{}" > "$2"; shift; done; exit 1 ;; esac'
if produce; then flunk "produce accepted the digest exiting 1, as a usage error would on every slice"
elif grep -qF 'objc-tree-digest: drydock-objc exited 1, not 0' "$T/log"; then pass "each case's exit is pinned, so one failing alike on every slice still fails"
else flunk "the digest's exit 1 was not named: $(tail -3 "$T/log")"; fi

[ "$fails" = 0 ] || exit 1
passed=1
echo 'PASS: equivalence_produce_test.sh'
