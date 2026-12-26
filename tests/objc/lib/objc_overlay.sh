# platform: host-agnostic
# Sourced; needs ROOT, SHIPYARD_SCRIPTS, tests/lib/toolchain.sh, DRYDOCK_OBJC, REF (a reference set) and fail.
# Overlay stubs: small x86_64 dylibs with an overlay's install names, built from tests/objc/fixtures/overlay.

OVFX="$ROOT/tests/objc/fixtures/overlay"
OVSDK=$(sh "$SHIPYARD_SCRIPTS/fetch_sdk.sh" --arch x86_64)
WEBKIT=/System/Library/Frameworks/WebKit.framework/Versions/A/WebKit
LEGACY=/System/Library/Frameworks/WebKit.framework/Versions/A/Frameworks/WebKitLegacy.framework/Versions/A/WebKitLegacy
NOPE=/System/Library/Frameworks/DrydockNope.framework/Versions/A/DrydockNope

# overlay_dylib OUT INSTALL ARGS...: a dylib of that install name.
# platform: env -i keeps CPATH and SDKROOT from steering the stub away from the pinned SDK. A stub's classes are partly
# declared, and some link against a stub of a library rather than the library.
overlay_dylib() {
  _out=$1 _install=$2; shift 2
  env -i PATH=/usr/bin:/bin "$CC" -arch x86_64 -isysroot "$OVSDK" -mmacosx-version-min=10.9 -O1 -w -dynamiclib \
    -install_name "$_install" -o "$_out" "$@" || fail "overlay_dylib $_out: build"
}

# overlay_stubs OUT: OUT/WebKit, which re-exports OUT/WebKitLegacy, and OUT/Orphan, which loads OUT/DrydockNope. OUT/sys is
# a syslibroot with WebKitLegacy at its install path, where a link of OUT/WebKit finds it.
overlay_stubs() {
  mkdir -p "$1"
  overlay_dylib "$1/WebKitLegacy" "$LEGACY" "$OVFX/stub-legacy.m" -framework Foundation -lobjc
  overlay_dylib "$1/WebKit" "$WEBKIT" "$OVFX/stub-webkit.m" -framework AppKit -framework Foundation -lobjc \
    -Wl,-reexport_library,"$1/WebKitLegacy"
  mkdir -p "$1/sys${LEGACY%/*}"
  cp "$1/WebKitLegacy" "$1/sys$LEGACY"
  overlay_dylib "$1/DrydockNope" "$NOPE" -DNOPE "$OVFX/stub-orphan.m" -framework Foundation -lobjc
  overlay_dylib "$1/Orphan" /System/Library/Frameworks/DrydockOrphan.framework/Versions/A/Orphan "$OVFX/stub-orphan.m" \
    -framework Foundation -lobjc "$1/DrydockNope"
}

sha() { shasum -a 256 "$1" | cut -c1-64; }

# rehash_reference DIR: DIR/manifest.json with the SHA-256 of each file as it is now.
rehash_reference() {
  for _f in "$1"/*.tsv; do
    printf 's|\\("name": "%s", "sha256": "\\)[0-9a-f]*|\\1%s|\n' "${_f##*/}" "$(sha "$_f")"
  done >"$1.sed"
  sed -f "$1.sed" "$1/manifest.json" >"$1.manifest"
  mv "$1.manifest" "$1/manifest.json"; rm "$1.sed"
}

# cut_reference OUT: set $REF cut to the classes the stubs reach and those its manifest names: reading all of it is most
# of a run.
cut_reference() {
  mkdir "$1"; cp "$REF"/* "$1/"
  { awk -F'"' '{ for (i = 2; i < NF; i += 2) { split($i, w, " "); print w[1] } }' "$REF/manifest.json"
    printf '%s\n' NSObject NSProxy NSView NSResponder NSString NSAttributedString; } >"$1.named"
  awk -F'\t' 'NR == FNR { keep[$1] = 1; next } $1 !~ /^(class|method|witness)$/ || $2 in keep' "$1.named" "$REF/floor-runtime.tsv" >"$1/floor-runtime.tsv"
  for _f in floor-sdk newer-sdk; do
    awk -F'\t' 'NR == FNR { keep[$1] = 1; next } $3 in keep' "$1.named" "$REF/$_f.tsv" >"$1/$_f.tsv"
  done
  for _f in floor-signatures newer-signatures; do
    awk -F'\t' 'NR == FNR { keep[$1] = 1; next } /^#/ || $2 in keep' "$1.named" "$REF/$_f.tsv" >"$1/$_f.tsv"
  done
  rm "$1.named"
  rehash_reference "$1"
}

# json_list: the lines of stdin as a JSON list.
json_list() { awk '{ printf "%s\"%s\"", (NR > 1 ? ", " : ""), $0 } BEGIN { printf "[" } END { printf "]" }'; }

# overlay_rehash DIR: DIR/manifest.json with its files as they are now.
overlay_rehash() {
  sed '/^ "files": /,$d' "$1/manifest.json" >"$1.manifest"
  _sep=' "files": ['
  for _f in runtime.tsv public.tsv overlay-signatures.tsv; do
    printf '%s{"name": "%s", "sha256": "%s", "rows": %d}' "$_sep" "$_f" "$(sha "$1/$_f")" "$(sed '1{/^#/d;}' "$1/$_f" | wc -l)"
    _sep=', '
  done >>"$1.manifest"
  echo ']}' >>"$1.manifest"
  mv "$1.manifest" "$1/manifest.json"
}

# fixture_overlay OUT NAME ARGS...: OUT/NAME, the overlay-facts ARGS describe of set $REF, with the fixture's public
# declarations beside them and a manifest whose source and header parse are placeholders.
fixture_overlay() {
  _dir=$1/$2 _name=$2 _facts=$1/$2.facts; shift 2
  "$DRYDOCK_OBJC" overlay-facts --references "$REF" "$@" --output "$_facts" || fail "fixture_overlay $_dir: overlay-facts"
  mkdir -p "$_dir"
  cp "$_facts/runtime.tsv" "$OVFX/public.tsv" "$OVFX/overlay-signatures.tsv" "$_dir/"
  _zero=0000000000000000000000000000000000000000000000000000000000000000
  {
    printf '{"schema": 1, "kind": "objc-overlay", "name": "%s",\n "floor_manifest_sha256": "%s",\n' "$_name" "$(sha "$REF/manifest.json")"
    printf ' "source": {"input": "fixture", "url": "https://example.invalid/fixture", "sha256": "%s", "bytes": 1, "packages": ["fixture.pkg"]},\n' "$_zero"
    awk -F'\t' 'BEGIN { printf " \"images\": [" }
      { printf "%s{\"id\": \"%s\", \"install_name\": \"%s\", \"uuid\": \"%s\", \"x86_64_sha256\": \"%s\", \"replaces\": %s, \"origin\": \"%s\"%s}",
          (NR > 1 ? ",\n  " : ""), $1, $2, $3, $4, ($5 == "-" ? "null" : "\"" $5 "\""), $6, ($6 == "floor-added" ? ", \"file_sha256\": \"" zero "\"" : "") }
      END { print "]," }' zero="$_zero" "$_facts/images.tsv"
    printf ' "weak_absent": %s,\n' "$(awk -F'\t' '$1 == "image-dep" && $5 == "weak-absent" { print $4 }' "$_dir/runtime.tsv" | LC_ALL=C sort -u | json_list)"
    printf ' "root_exceptions": %s,\n' "$(while [ $# -gt 0 ]; do [ "$1" != --root-exception ] || echo "$2"; shift 2; done | LC_ALL=C sort -u | json_list)"
    printf ' "omitted": %s,\n' "$(tr '\t' ' ' <"$_facts/omitted.tsv" | LC_ALL=C sort -u | json_list)"
    printf ' "header_parse": {"sdk_archive": "fixture", "sdk_archive_sha256": "%s", "header_tree_sha256": "%s", "parsed_target": "fixture",\n' "$_zero" "$_zero"
    printf '  "producer_sha256": "%s", "wrapper_sha256": "%s", "clang_package": "fixture", "headers": ["fixture.h"], "prelude": null, "unavailable_macro": null},\n' "$_zero" "$_zero"
    printf ' "witness": "derived",\n "files": []}\n'
  } >"$_dir/manifest.json"
  overlay_rehash "$_dir"
}

# fxcc ARGS...: the pinned clang against the pinned SDK, as overlay_dylib's.
fxcc() { env -i PATH=/usr/bin:/bin "$CC" -arch x86_64 -isysroot "$OVSDK" -mmacosx-version-min=10.9 -O1 -w "$@"; }

# link_sends SOURCE WEBKIT ARGS...: fixture SOURCE linked against stub WEBKIT; its +alloc is the objc_alloc call that closes
# a receiver.
# platform: a 10.9 or later Mac has its own WebKit where the stubs' install names point, and Linux has none.
link_sends() {
  _src=$1 _webkit=$2; shift 2
  fxcc -fobjc-runtime=macosx-10.10 -Wl,-U,_objc_alloc -Wl,-t -Wl,-syslibroot,"${_webkit%/*}/sys" "$OVFX/$_src" -framework AppKit -framework Foundation -lobjc "$_webkit" "$@" \
    >"$T/linked" 2>&1 || { cat "$T/linked" >&2; fail "$_src: build"; }
  grep -Fx "$_webkit" "$T/linked" >/dev/null || fail "$_src: the linker does not say what it read"
  ! grep -E '^/(System|usr/lib)/' "$T/linked" >&2 || fail "$_src: linked the host's own library"
}

# analyze ARTIFACT MODE ARGS...: rc, $T/err and $T/report, of an ARTIFACT under $T/root against $REF; ANALYZER, when set, runs
# in place of $DRYDOCK_OBJC.
_n=0
analyze() {
  _art=$1 _mode=$2; shift 2
  _n=$((_n + 1)) rc=0
  ln -sf "$T/report.$_n" "$T/report"
  "${ANALYZER:-$DRYDOCK_OBJC}" analyze --artifact "$_art" --root "$T/root" --references "$REF" --report "$T/report.$_n" --mode "$_mode" "$@" 2>"$T/err" || rc=$?
}
findings() { grep "\"function\": \"$1\"" "$T/report" | grep "\"selector\": \"$2\""; }
# want FUNCTION SELECTOR VERDICT [PROOF]: every such send has that verdict, and one a proof holding PROOF.
want() {
  _got=$(findings "$1" "$2" | sed -n 's/.*"verdict": "\([^"]*\)".*/\1/p' | sort -u | tr '\n' ' ')
  [ "$_got" = "$3 " ] || fail "$1 $2: want $3, got '${_got:-no finding}': $(findings "$1" "$2" | sed -n 's/.*"proof": //p')"
  [ -z "${4:-}" ] || findings "$1" "$2" | grep -F -- "$4" >/dev/null ||
    fail "$1 $2: proof lacks '$4': $(findings "$1" "$2" | sed -n 's/.*"proof": //p')"
}
# errs CODE FRAGMENT: the run refused, exit 4, with one such error.
errs() {
  [ "$rc" = 4 ] || fail "$1: exit $rc, want 4"
  grep -F "objc-compat: $1: " "$T/err" | grep -F -- "$2" >/dev/null || fail "no $1 naming '$2'"
}
count() { grep -oF -- "$1" "$T/report" | wc -l | tr -d ' '; }
has() { grep -F -- "$1" "$T/report" >/dev/null || fail "the report lacks $1"; }
hasnt() { ! grep -F -- "$1" "$T/report" >/dev/null || fail "the report has $1"; }
measured() { [ "$rc" = 0 ] || fail "exit $rc, want 0"; }

# method CLASS KIND SELECTOR [ARTIFACT [PROOF]]: $T/method.list, one spi-method record M1 for that method under the pin of
# overlay $PIN.
method() {
  cat >"$T/method.json" <<EOF
{"schema": 1, "kind": "objc-exceptions", "records": [{"record": "spi-method", "id": "M1", "artifact_glob": "${4:-bin/closes}",
  "class": "$1", "kind": "$2", "selector": "$3", "overlay": {"name": "${PIN##*/}", "manifest_sha256": "$(sha "$PIN/manifest.json")"},
  "basis": {"kind": "spi", "proof": "${5:-p}"}, "reviewer": "r", "review_reason": "why", "retire_when": "never"}]}
EOF
  printf '%s\tM1\twhy\n' "$T/method.json" >"$T/method.list"
}
# deviated FUNCTION SELECTOR [ID]: every such send has deviation ID, or none has one.
deviated() {
  _got=$(findings "$1" "$2" | sed 's/.*"deviation": "\([^"]*\)".*/\1/; /^ *{/s/.*/none/' | sort -u | tr '\n' ' ')
  [ "$_got" = "${3:-none} " ] || fail "$1 $2: deviation '$_got', want ${3:-none}"
}
