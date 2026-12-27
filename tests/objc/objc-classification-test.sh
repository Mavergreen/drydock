#!/bin/sh
# platform: host-agnostic -- links x86_64 fixtures against the pinned 10.9 SDK, then classifies their sends
# spec: src/objc/classify.c header -- one verdict per send from measured receivers, the
#       versioned 10.9.5 reference set and reviewed build-bound evidence; R1, R2 and downcast
#       refinement close only what they prove; no denylist anywhere.
set -eu
HERE=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
ROOT=$(CDPATH= cd -- "$HERE/../.." && pwd)
# spec: build/msc.sh -- SHIPYARD_SCRIPTS, where shipyard's fetchers are (CTest passes it; a standalone run finds it).
. "$ROOT/build/msc.sh"
. "$ROOT/tests/lib/toolchain.sh"
: "${DRYDOCK_OBJC:?names the built drydock-objc (CTest sets it)}"
FX="$HERE/fixtures"
REF="$ROOT/reference/objc"
T=$(mktemp -d "${TMPDIR:-/tmp}/objc-classification-test.XXXXXX")
passed=
trap 'rc=$?; rm -rf "$T"; [ "$rc" -ne 0 ] || [ -n "$passed" ] || rc=1; exit $rc' EXIT
fail() { echo "FAIL: $*" >&2; [ ! -f "$T/err" ] || tail -5 "$T/err" >&2; exit 1; }

SDK=$(sh "$SHIPYARD_SCRIPTS/fetch_sdk.sh" --arch x86_64)
# platform: env -i keeps CPATH and SDKROOT from steering the fixtures away from the pinned SDK.
fxcc() { env -i PATH=/usr/bin:/bin "$CC" -arch x86_64 -isysroot "$SDK" -mmacosx-version-min=10.9 -O1 "$@"; }
mkdir -p "$T/root/bin"
n=0
# spec: cli/drydock-objc.c header (analyze) -- analyze ARTIFACT MODE [options]: rc and $T/report; REFS, when set, replaces the reference set.
analyze() {
  art=$1 mode=$2; shift 2
  n=$((n + 1)); rep="$T/report.$n"
  rc=0; "$DRYDOCK_OBJC" analyze --artifact "$art" --root "$T/root" --references "${REFS:-$REF}" --report "$rep" --mode "$mode" "$@" 2>"$T/err" || rc=$?
  ln -sf "$rep" "$T/report"
}
# spec: src/objc/main.c header -- verdict FUNCTION SELECTOR: the verdicts of that function's sends of SELECTOR, one per line.
verdicts() {
  grep "\"function\": \"$1\"" "$T/report" | grep "\"selector\": \"$2\"" | sed -n 's/.*"verdict": "\([^"]*\)".*/\1/p'
}
want() {   # want FUNCTION SELECTOR VERDICT [PROOF-FRAGMENT]
  got=$(verdicts "$1" "$2" | sort -u | tr '\n' ' ')
  [ "$got" = "$3 " ] || fail "$1 $2: want $3, got '${got:-no finding}'"
  [ -z "${4:-}" ] || grep "\"function\": \"$1\"" "$T/report" | grep "\"selector\": \"$2\"" | grep -F -- "$4" >/dev/null ||
    fail "$1 $2: proof lacks '$4': $(grep "\"function\": \"$1\"" "$T/report" | grep "\"selector\": \"$2\"" | sed -n 's/.*"proof": //p')"
}
none() { ! grep "\"function\": \"$1\"" "$T/report" | grep "\"selector\": \"$2\"" >/dev/null || fail "$1 $2: a finding where only a selector was constructed"; }
exit_is() { [ "$rc" = "$1" ] || fail "$2: exit $rc, want $1"; }
error_is() { grep "\"code\": \"$1\"" "$T/report" >/dev/null || fail "$2: no $1 error"; }
sha() { shasum -a 256 "$1" | cut -c1-64; }
. "$HERE/lib/objc_schema1_ref.sh"
R1="$T/ref1"; schema1_ref "$REF" "$R1"
# spec: src/objc/source-evidence.c header -- evidence ARTIFACT OUT [GUARDS] [TYPES] [CRATES] [TYPEMAP] [SOURCE]: schema-1 build evidence bound to ARTIFACT.
SRCID='"revision": "0000000000000000000000000000000000000001", "patches_sha256": "p", "features": "f"'
evidence() {
  pe=; [ -z "${8:-}" ] || pe=" \"position_evidence\": [$8],"
  cat >"$2" <<EOF
{"schema": 1, "kind": "objc-build-evidence",
 "artifact": {"path": "bin/x", "sha256": "$(sha "$1")"},
 "source": {${7:-$SRCID}},
 "crates": [${5:-}],
 "type_map": [${6:-}],
 "type_evidence": [${4:-}],
 "binding_receipt": [],$pe
 "guards": [${3:-}]}
EOF
}
guard() {  # guard FUNCTION SELECTOR STATUS [SOURCE-IDENTITY]
  printf '{"id": "g-%s", "function": "%s", "selector": "%s", "guard": "respondsToSelector:", "fallback": "returns 0", "source": {"file": "x.c", "line": 7, "sha256": "s", %s}, "review": {"status": "%s", "reviewer": "%s", "reason": "%s"}}' \
    "$1" "$1" "$2" "${4:-$SRCID}" "$3" "$([ "$3" = reviewed ] && echo 'A. Reviewer' || echo '')" "$([ "$3" = reviewed ] && echo 'NO falls back to 0' || echo '')"
}

fxcc "$FX/classify.c" -o "$T/root/bin/classify" -Wl,-needed_framework,AppKit -lobjc -Wl,-U,_objc_alloc -Wl,-U,_fixture_use
C="$T/root/bin/classify"

# spec: src/objc/classify.c header -- exact class, kind and inheritance from the floor runtime capture.
analyze "$C" strict
exit_is 1 'classify fixture strict'
want _class_method sharedWorkspace floor-supported 'floor runtime: +NSWorkspace sharedWorkspace in AppKit'
want _instance_kind sharedWorkspace 'floor-supported unsupported'
grep '"function": "_instance_kind"' "$T/report" | grep '"method_kind": "-"' | grep '"verdict": "unsupported"' >/dev/null ||
  fail 'an instance send of a class method was not unsupported'
want _inherited description floor-supported '-NSObject description'
# spec: src/objc/classify.c header -- a selector some unrelated class implements is not availability here.
want _unrelated count unsupported 'absent from the floor runtime for -NSWorkspace'
# spec: src/objc/classify.c header -- later methods and classes are caught without a list: an analogous missing method.
want _later_method containsString: unsupported 'introduced 10.10'
want _later_class alloc unsupported 'NSVisualEffectView is not on the floor'
# spec: src/objc/classify.c header -- a class captured only in an image outside the artifact's floor closure is unresolved;
#       one in a required image inside it is credited (the gaps themselves are the cl2gaps cases below).
want _outside new unresolved "class AVPlayer is in the floor capture (image AVFoundation), outside the artifact's floor closure"
want _uncaptured defaultSession floor-supported 'floor runtime: +ODSession defaultSession in OpenDirectory'
# spec: src/objc/classify.c header -- a category in another image counts with that image as framework.
want _category sizeWithAttributes: floor-supported 'in AppKit'
grep '"function": "_category"' "$T/report" | grep '"selector": "sizeWithAttributes:"' | grep '"framework": "AppKit"' >/dev/null ||
  fail 'the category method is not attributed to AppKit'
# spec: src/objc/classify.c header -- class clusters: the +alloc witness closes its concrete method; a subclass-only one stays uncertain.
want _cluster_alloc initWithBytes:length:encoding: floor-supported 'cluster witness'
want _cluster_uncertain appendString: unresolved 'NSMutableString implements it'
# spec: src/objc/classify.c header -- a selector built only to ask respondsToSelector:, or only for introspection, is not a send of it.
none _query_only isVoiceOverEnabled
want _query_only respondsToSelector: floor-supported
none _introspect 'openURLs:withApplicationAtURL:options:configuration:error:'
grep '"kind": "sel-register", "selector": "isVoiceOverEnabled"' "$T/report" >/dev/null ||
  fail 'the queried selector is not kept as an observation'
# spec: src/objc/classify.c header -- guards: a measured guard needs reviewed evidence; wrong selector/receiver or an ineffective fallback is no guard.
want _guarded accessibilityDisplayShouldReduceMotion unresolved 'no build evidence holds a reviewed guard record'
want _wrong_selector accessibilityDisplayShouldReduceMotion unsupported unguarded
want _wrong_receiver accessibilityDisplayShouldReduceMotion unsupported unguarded
want _ineffective accessibilityDisplayShouldReduceMotion unsupported unguarded
# spec: src/objc/classify.c header -- downcast refinement: YES on the same value only.
want _downcast_same UTF8String floor-supported
grep '"function": "_downcast_same"' "$T/report" | grep '"selector": "UTF8String"' | grep '"receiver_closure": "downcast"' >/dev/null ||
  fail 'the same-value downcast did not close the receiver'
want _downcast_other UTF8String unresolved 'receiver not closed'
want _downcast_no UTF8String unresolved 'receiver not closed'
# spec: src/objc/classify.c header -- R1 (b), amended: the witness measures existence, NSProxy-rooted classes
#       implement the root selectors, and the real witness's exceptions are exactly the reviewed residual risk, so an
#       unknown floor-vended receiver of a reviewed root selector closes; a non-root selector does not.
want _vended_root description floor-supported 'R1: receiver vended by -[NSDictionary'
grep '"function": "_vended_root"' "$T/report" | grep '"selector": "description"' | grep '"r1": true' >/dev/null ||
  fail 'the R1 closure is not marked'
want _vended_root description floor-supported 'accepted residual risk: NSLeafProxy Object _CNZombie_ _NSZombie_ __ARCLite__ __NSAtom __NSGenericDeallocHandler __NSMessageBuilder'
want _vended_nonroot count unresolved 'receiver not closed'
# spec: scripts/objc-reference-set.sh header -- the witness covers hash, measured with exactly the reviewed exceptions.
want _vended_hash hash floor-supported 'R1: receiver vended by -[NSDictionary'
# spec: src/objc/classify.c header -- retain, release, autorelease and +class are root selectors whose own
#       measured exception sets, strict subsets of the six, are recorded per selector: the proof names that set.
want _vended_retain retain floor-supported 'R1: receiver vended by -[NSDictionary'
want _vended_retain retain floor-supported 'accepted residual risk: _CNZombie_ _NSZombie_ __ARCLite__ __NSAtom __NSMessageBuilder'
want _vended_autorelease autorelease floor-supported 'accepted residual risk: _CNZombie_ _NSZombie_ __ARCLite__ __NSAtom __NSGenericDeallocHandler __NSMessageBuilder'
# spec: src/objc/classify.c header -- -class is reviewed too, held to the six it measures, so a receiver of
#       unknown class, which could be sent either kind, closes class with both kinds' sets as the residual risk.
want _vended_class class floor-supported 'R1: receiver vended by -[NSDictionary'
want _vended_class class floor-supported 'accepted residual risk: NSLeafProxy Object _CNZombie_ _NSZombie_ __ARCLite__ __NSAtom __NSGenericDeallocHandler __NSMessageBuilder'
# spec: src/objc/main.c header -- every report lists the measured non-implementing floor classes as an
#       accepted residual risk, with the witness identity.
residual() {
  grep -F '"accepted_residual_risk": [{"kind": "r1-root-method-witness", ' "$T/report" >/dev/null &&
    grep -F "\"witness\": {\"os\": \"10.9.5\", \"build\": \"13F1911\", \"arch\": \"x86_64\", \"floor_runtime_sha256\": \"$(sha "${REFS:-$REF}/floor-runtime.tsv")\", \"tool_source_sha256\": \"" "$T/report" >/dev/null &&
    grep -F '"root_selectors": ["autorelease", "class", "conformsToProtocol:", "description", "hash", "isEqual:", "isKindOfClass:", "isMemberOfClass:", "performSelector:", "release", "respondsToSelector:", "retain", "self"], "non_implementing_floor_classes": ["NSLeafProxy", "Object", "_CNZombie_", "_NSZombie_", "__ARCLite__", "__NSAtom", "__NSGenericDeallocHandler", "__NSMessageBuilder"]' "$T/report" >/dev/null ||
    fail "$1: the report does not list the R1 residual risk with the witness identity"
  # spec: src/objc/main.c header -- and each root selector's own non-implementing classes, with its reviewed kinds.
  grep -F '"per_selector": [{"selector": "autorelease", "kinds": ["+", "-"], "non_implementing_floor_classes": ["_CNZombie_", "_NSZombie_", "__ARCLite__", "__NSAtom", "__NSGenericDeallocHandler", "__NSMessageBuilder"]}, {"selector": "class", "kinds": ["+"], "non_implementing_floor_classes": ["NSLeafProxy", "_CNZombie_", "_NSZombie_", "__ARCLite__", "__NSAtom", "__NSGenericDeallocHandler", "__NSMessageBuilder"]}, {"selector": "class", "kinds": ["-"], "non_implementing_floor_classes": ["NSLeafProxy", "Object", "_CNZombie_", "_NSZombie_", "__ARCLite__", "__NSAtom", "__NSGenericDeallocHandler", "__NSMessageBuilder"]}, {"selector": "conformsToProtocol:", "kinds": ["+", "-"], "non_implementing_floor_classes": ["NSLeafProxy", "Object", "_CNZombie_", "_NSZombie_", "__ARCLite__", "__NSAtom", "__NSGenericDeallocHandler", "__NSMessageBuilder"]}, ' "$T/report" >/dev/null &&
    grep -F '{"selector": "release", "kinds": ["+", "-"], "non_implementing_floor_classes": ["_CNZombie_", "_NSZombie_", "__ARCLite__", "__NSAtom", "__NSMessageBuilder"]}, {"selector": "respondsToSelector:", "kinds": ["+", "-"], "non_implementing_floor_classes": ["NSLeafProxy", "Object", "_CNZombie_", "_NSZombie_", "__ARCLite__", "__NSAtom", "__NSGenericDeallocHandler", "__NSMessageBuilder"]}, {"selector": "retain", "kinds": ["+", "-"], "non_implementing_floor_classes": ["_CNZombie_", "_NSZombie_", "__ARCLite__", "__NSAtom", "__NSMessageBuilder"]}, {"selector": "self", ' "$T/report" >/dev/null ||
    fail "$1: the report does not list each root selector's own exception set"
}
residual 'classify fixture'

# spec: src/objc/source-evidence.c header -- reviewed guard records: exact function and selector, reviewed, under the build's own source identity.
G=$(guard _guarded accessibilityDisplayShouldReduceMotion reviewed)
W=$(guard _wrong_selector accessibilityDisplayShouldReduceMotion reviewed)
I=$(guard _ineffective accessibilityDisplayShouldReduceMotion reviewed)
evidence "$C" "$T/ev-guards" "$G, $W, $I"
analyze "$C" strict --build-evidence "$T/ev-guards"
exit_is 1 'reviewed guards'
want _guarded accessibilityDisplayShouldReduceMotion guarded 'reviewed by A. Reviewer'
want _wrong_selector accessibilityDisplayShouldReduceMotion unsupported unguarded
want _ineffective accessibilityDisplayShouldReduceMotion unsupported unguarded
# A schema-1 guard citation is cut at 1023 bytes in the proof, as it always was: schema-1 output is unchanged.
LONG=$(awk 'BEGIN { for (i = 0; i < 1500; i++) printf "R" }')
evidence "$C" "$T/ev-longreason" "$(guard _guarded accessibilityDisplayShouldReduceMotion reviewed | sed "s/NO falls back to 0/$LONG/")"
analyze "$C" strict --build-evidence "$T/ev-longreason"
want _guarded accessibilityDisplayShouldReduceMotion guarded 'reviewed by A. Reviewer: RRR'
CITE1='x.c:7 sha256:s; fallback: returns 0; reviewed by A. Reviewer: '
got=$(grep '"function": "_guarded"' "$T/report" | grep '"selector": "accessibilityDisplayShouldReduceMotion"' | head -1 | sed -n 's/.*reviewed by A\. Reviewer: \(R*\).*/\1/p' | tr -d '\n' | wc -c | tr -d ' ')
[ "$got" = $((1023 - ${#CITE1})) ] || fail "a schema-1 guard citation is $((got + ${#CITE1})) bytes in the proof, want 1023"
evidence "$C" "$T/ev-pending" "$(guard _guarded accessibilityDisplayShouldReduceMotion required)"
analyze "$C" strict --build-evidence "$T/ev-pending"
want _guarded accessibilityDisplayShouldReduceMotion unresolved 'its guard record is not reviewed'
# spec: src/objc/source-evidence.c header -- changed source or features: a record reviewed under another identity is cannot-measure.
evidence "$C" "$T/ev-stale" "$(guard _guarded accessibilityDisplayShouldReduceMotion reviewed '"revision": "0000000000000000000000000000000000000001", "patches_sha256": "p", "features": "other-features"')"
analyze "$C" strict --build-evidence "$T/ev-stale"
exit_is 4 'guard reviewed under other features'; error_is guard-evidence-stale 'changed features'
evidence "$C" "$T/ev-stale2" "$G" '' '' '' '"revision": "0000000000000000000000000000000000000002", "patches_sha256": "p", "features": "f"'
analyze "$C" strict --build-evidence "$T/ev-stale2"
exit_is 4 'guard reviewed under another revision'; error_is guard-evidence-stale 'changed source'
# spec: src/objc/source-evidence.c header -- evidence for a different artifact is stale.
evidence "$FX/classify.c" "$T/ev-other" "$G"
analyze "$C" strict --build-evidence "$T/ev-other"
exit_is 4 'evidence for another artifact'; error_is stale-build-evidence 'another artifact'

# spec: src/objc/classify.c header -- the second, unguarded caller of a guarded shared objc2 cache is its own blocking finding.
closure_fixture() {
  fxcc "$FX/closure.c" -o "$1" -Wl,-needed_framework,AppKit -lobjc -Wl,-U,_objc_alloc -Wl,-U,_NSSelectorFromString -Wl,-U,_fixture_nsstring \
    -Wl,-U,_fixture_use -Wl,-U,_objc_retainAutoreleasedReturnValue -Wl,-U,_objc_release
}
closure_fixture "$T/root/bin/closure"
evidence "$T/root/bin/closure" "$T/ev-closure" "$(guard _voiceover_guarded isVoiceOverEnabled reviewed), $(guard _voiceover_unguarded isVoiceOverEnabled reviewed)"
analyze "$T/root/bin/closure" strict --build-evidence "$T/ev-closure"
exit_is 1 'shared cache'
want _voiceover_guarded isVoiceOverEnabled guarded
want _voiceover_unguarded isVoiceOverEnabled unsupported 'introduced 10.13'

# spec: src/objc/classify.c header -- application-defined ownership and R1 (a): root proof through the artifact's own classes.
fxcc -c "$FX/classify-app.m" -o "$T/app.o" 2>/dev/null
fxcc "$T/app.o" -o "$T/root/bin/app" -framework AppKit -framework Foundation -lobjc
analyze "$T/root/bin/app" strict
exit_is 1 'application classes'
want _app_cases probe floor-supported "the artifact's own +Probe"
want _app_cases respondsToSelector: floor-supported 'R1: application class Probe has floor ancestor NSObject'
grep '"selector": "respondsToSelector:"' "$T/report" | grep '"r1": true' >/dev/null || fail 'R1 not marked on the root-proved send'
want _app_cases missingEverywhere unsupported
want _app_cases description unresolved 'without an NSObject root proof'
want _app_cases isKindOfClass: floor-supported 'R1: application class Forwarder has floor ancestor NSProxy; witness +NSProxy isKindOfClass: -> +NSProxy'
want _app_cases mavergreenProbe floor-supported '(a category)'
residual 'application classes'

# spec: src/objc/classify.c header -- R1 (b) on receivers of unknown class (arguments, collection elements):
#       only when every class the artifact defines has a measured NSObject or NSProxy root and every dependency is
#       in the floor capture; the report records that fact and names whatever keeps R1 off.
roots_fixture() {  # roots_fixture FORM OUTPUT [LINK-OPTIONS]
  f=$1 out=$2; shift 2
  fxcc -DFORM="$f" -c "$FX/class-roots.m" -o "$T/roots$f.o" 2>/dev/null
  fxcc "$T/roots$f.o" -o "$out" -framework Foundation -lobjc "$@"
}
roots_fact() {  # roots_fact FRAGMENT: the closure_class_roots record contains it
  grep -o '"closure_class_roots": {[^}]*}[^}]*}' "$T/report" | grep -F -- "$1" >/dev/null ||
    fail "closure_class_roots lacks '$1': $(grep -o '"closure_class_roots": {[^}]*}[^}]*}' "$T/report")"
}
roots_fixture 0 "$T/root/bin/roots0"
analyze "$T/root/bin/roots0" strict
exit_is 1 'NSObject and NSProxy subclasses only'
roots_fact '"defined_classes": 2, "roots": {"NSObject": 1, "NSProxy": 1}, "runtime_class_creation_sites": 0, "uncaptured_dependencies": [], "blocking": [], "r1_unknown_receivers": true'
want _argument_root isKindOfClass: floor-supported 'R1: receiver of unknown class (receiver is incoming argument 0 of _argument_root); every class the artifact defines has a measured NSObject or NSProxy root (2)'
want _argument_hash hash floor-supported 'accepted residual risk: NSLeafProxy Object _CNZombie_ _NSZombie_ __ARCLite__ __NSAtom __NSGenericDeallocHandler __NSMessageBuilder'
want _element_root respondsToSelector: floor-supported 'R1: receiver of unknown class'
want _argument_nonroot count unresolved 'receiver not closed'
residual 'NSObject and NSProxy subclasses only'
blocked() {  # blocked WHAT FRAGMENT: R1 is off receivers of unknown class, and the report names why
  exit_is 1 "$1"
  roots_fact '"r1_unknown_receivers": false'
  roots_fact "$2"
  for s in _argument_root:isKindOfClass: _argument_hash:hash _element_root:respondsToSelector:; do
    want "${s%%:*}" "${s#*:}" unresolved "R1 does not apply to receivers of unknown class in this artifact: $2"
  done
}
roots_fixture 1 "$T/root/bin/roots1"
analyze "$T/root/bin/roots1" strict
blocked 'a root class of its own' 'MGOwnRoot: MGOwnRoot is a root class of the artifact'"'"'s own'
roots_fixture 2 "$T/root/bin/roots2" -Wl,-U,'_OBJC_CLASS_$_SwiftObject' -Wl,-U,'_OBJC_METACLASS_$_SwiftObject'
analyze "$T/root/bin/roots2" strict
blocked 'a Swift-style root in another image' 'MGSwiftish: superclass SwiftObject is outside the reference'
roots_fixture 3 "$T/root/bin/roots3" -Wl,-U,'_OBJC_CLASS_$_NSLeafProxy' -Wl,-U,'_OBJC_METACLASS_$_NSLeafProxy'
analyze "$T/root/bin/roots3" strict
blocked 'a floor superclass with another root' 'MGLeaf: floor superclass NSLeafProxy has root NSLeafProxy, not NSObject or NSProxy'
# spec: src/objc/classify.c measure_class_roots -- AVFAudio, a unit only newer SDKs have, is covered (it gates nothing)
#       but the capture never loaded it: R1 is off. (A floor unit the capture never loaded gates instead: gate-uncaptured.)
mkdir -p "$T/stub"; printf 'int mg_stub;\n' >"$T/stub/s.c"
AVFAUDIO=/System/Library/Frameworks/AVFAudio.framework/Versions/A/AVFAudio
fxcc -dynamiclib -install_name "$AVFAUDIO" "$T/stub/s.c" -o "$T/stub/AVFAudio"
roots_fixture 0 "$T/root/bin/roots0w" -Wl,-needed_library,"$T/stub/AVFAudio"
"$OTOOL" -L "$T/root/bin/roots0w" | grep -q /AVFAudio.framework/ || fail "roots0w: AVFAudio is not a dependency"
analyze "$T/root/bin/roots0w" strict
grep -F '"uncovered_units": []' "$T/report" >/dev/null || fail "roots0w: AVFAudio gates: $(grep -o '"uncovered_units": [^]]*]' "$T/report")"
blocked 'a dependency outside the floor capture' "dependency $AVFAUDIO is not in the floor capture"
# spec: src/objc/macho-reader.c header -- run-time class creation is cannot-measure, and the report counts it.
fxcc -DFORM=6 "$FX/unsupported.c" -o "$T/root/bin/made" -lobjc
analyze "$T/root/bin/made" strict
exit_is 4 'objc_allocateClassPair'; error_is runtime-class-creation 'objc_allocateClassPair'
roots_fact '"runtime_class_creation_sites": 1'

# spec: src/objc/reference.c header -- R1's witness: a missing witness leaves R1 off; an exception set other than
#       the reviewed one, or a manifest that does not list the reviewed one, is cannot-measure.
copy_refs() {  # copy_refs DIR: a writable copy of the reference set whose manifest is re-hashed by rehash
  rm -rf "$1"; mkdir -p "$1"; cp "$REF"/* "$1"/
}
rehash() {  # rehash DIR FILE: the manifest's SHA-256 for FILE, recomputed
  h=$(sha "$1/$2")
  sed "s|\(\"name\": \"$2\", \"sha256\": \"\)[0-9a-f]*|\1$h|" "$1/manifest.json" >"$1/manifest.new" && mv "$1/manifest.new" "$1/manifest.json"
}
copy_refs "$T/universal"
awk -F '\t' 'BEGIN {OFS = "\t"} $1 == "witness" {$5 = $3 "NSObject"; $6 = "libobjc.A.dylib"; $7 = "NSObject"} {print}' \
  "$R1/floor-runtime.tsv" >"$T/universal/floor-runtime.tsv"
rehash "$T/universal" floor-runtime.tsv
REFS="$T/universal"; analyze "$C" strict; REFS=
exit_is 4 'a witness with no exceptions'; error_is witness-exceptions-mismatch 'a witness with no exceptions'
copy_refs "$T/moreexc"
awk -F '\t' 'BEGIN {OFS = "\t"} $1 == "witness" && $2 == "NSWorkspace" && $3 == "-" && $4 == "description" {$5 = "-"; $6 = "-"} {print}' \
  "$R1/floor-runtime.tsv" >"$T/moreexc/floor-runtime.tsv"
rehash "$T/moreexc" floor-runtime.tsv
REFS="$T/moreexc"; analyze "$C" strict; REFS=
exit_is 4 'a witness with an exception more'; error_is witness-exceptions-mismatch 'a witness with an exception more'
grep -F 'NSWorkspace' "$T/report" | grep -F 'witness-exceptions-mismatch' >/dev/null || fail 'the mismatch does not name the new exception'
copy_refs "$T/manexc"
sed 's/"root_exceptions": \["NSLeafProxy", /"root_exceptions": [/' "$REF/manifest.json" >"$T/manexc/manifest.json"
REFS="$T/manexc"; analyze "$C" strict; REFS=
exit_is 4 'a manifest with another exception set'; error_is witness-exceptions-mismatch 'a manifest with another exception set'
# spec: src/objc/reference.c header -- per selector and kind: a reviewed exception that resolves one root
#       selector leaves the union unchanged but makes that selector's exception set another one.
copy_refs "$T/oneexc"
awk -F '\t' 'BEGIN {OFS = "\t"} $1 == "witness" && $2 == "Object" && $3 == "-" && $4 == "description" {$5 = "-NSObject"; $6 = "libobjc.A.dylib"} {print}' \
  "$R1/floor-runtime.tsv" >"$T/oneexc/floor-runtime.tsv"
rehash "$T/oneexc" floor-runtime.tsv
REFS="$T/oneexc"; analyze "$C" strict; REFS=
exit_is 4 'an exception that resolves one selector'; error_is witness-exceptions-mismatch 'an exception that resolves one selector'
grep -F 'resolves -Object description on reviewed exception Object' "$T/report" >/dev/null || fail 'the per-selector mismatch does not name the selector'
# spec: src/objc/reference.c header -- a recorded per-selector set is held exactly: a witness whose retain
#       set differs from the recorded one, smaller or larger, or a manifest that records another one or none, is
#       cannot-measure; a recorded set must be a strict subset of root_exceptions.
copy_refs "$T/retainless"
awk -F '\t' 'BEGIN {OFS = "\t"} $1 == "witness" && $2 == "__NSAtom" && $3 == "-" && $4 == "retain" {$5 = "-NSObject"; $6 = "libobjc.A.dylib"} {print}' \
  "$R1/floor-runtime.tsv" >"$T/retainless/floor-runtime.tsv"
rehash "$T/retainless" floor-runtime.tsv
REFS="$T/retainless"; analyze "$C" strict; REFS=
exit_is 4 'a retain set one smaller'; error_is witness-exceptions-mismatch 'a retain set one smaller'
grep -F 'the witness measures -retain exceptions (_CNZombie_ _NSZombie_ __ARCLite__ __NSMessageBuilder), not the recorded (_CNZombie_ _NSZombie_ __ARCLite__ __NSAtom __NSMessageBuilder)' "$T/report" >/dev/null ||
  fail 'the retain mismatch does not name the selector and both sets'
# spec: src/objc/reference.c header -- and on the committed schema-2 capture, whose witness rows are per definition
#       (column 7 its image): an exception more, and a retain set one smaller.
copy_refs "$T/moreexc2"
awk -F '\t' 'BEGIN {OFS = "\t"} $1 == "witness" && $2 == "NSWorkspace" && $3 == "-" && $4 == "description" {$5 = "-"; $6 = "-"; n++} {print} END {exit n != 1}' \
  "$REF/floor-runtime.tsv" >"$T/moreexc2/floor-runtime.tsv" || fail 'moreexc2: not one NSWorkspace -description witness row'
rehash "$T/moreexc2" floor-runtime.tsv
REFS="$T/moreexc2"; analyze "$C" strict; REFS=
exit_is 4 'schema 2: a witness with an exception more'; error_is witness-exceptions-mismatch 'schema 2: a witness with an exception more'
copy_refs "$T/retainless2"
awk -F '\t' 'BEGIN {OFS = "\t"} $1 == "witness" && $2 == "__NSAtom" && $3 == "-" && $4 == "retain" {$5 = "-NSObject"; $6 = "libobjc.A.dylib"; n++} {print} END {exit n != 1}' \
  "$REF/floor-runtime.tsv" >"$T/retainless2/floor-runtime.tsv" || fail 'retainless2: not one __NSAtom -retain witness row'
rehash "$T/retainless2" floor-runtime.tsv
REFS="$T/retainless2"; analyze "$C" strict; REFS=
exit_is 4 'schema 2: a retain set one smaller'; error_is witness-exceptions-mismatch 'schema 2: a retain set one smaller'
grep -F 'the witness measures -retain exceptions (_CNZombie_ _NSZombie_ __ARCLite__ __NSMessageBuilder), not the recorded (_CNZombie_ _NSZombie_ __ARCLite__ __NSAtom __NSMessageBuilder)' "$T/report" >/dev/null ||
  fail 'schema 2: the retain mismatch does not name the selector and both sets'
copy_refs "$T/retainmore"
awk -F '\t' 'BEGIN {OFS = "\t"} $1 == "witness" && $2 == "Object" && $3 == "+" && $4 == "retain" {$5 = "-"; $6 = "-"} {print}' \
  "$R1/floor-runtime.tsv" >"$T/retainmore/floor-runtime.tsv"
rehash "$T/retainmore" floor-runtime.tsv
REFS="$T/retainmore"; analyze "$C" strict; REFS=
exit_is 4 'a retain set one larger'; error_is witness-exceptions-mismatch 'a retain set one larger'
# spec: src/objc/reference.c header -- -class has no recorded set, so it is held to the six: a witness in
#       which Object resolves -class is cannot-measure, not a smaller residual risk.
copy_refs "$T/classless"
awk -F '\t' 'BEGIN {OFS = "\t"} $1 == "witness" && $2 == "Object" && $3 == "-" && $4 == "class" {$5 = "-NSObject"; $6 = "libobjc.A.dylib"} {print}' \
  "$R1/floor-runtime.tsv" >"$T/classless/floor-runtime.tsv"
rehash "$T/classless" floor-runtime.tsv
REFS="$T/classless"; analyze "$C" strict; REFS=
exit_is 4 'a -class set without Object'; error_is witness-exceptions-mismatch 'a -class set without Object'
grep -F 'resolves -Object class on reviewed exception Object' "$T/report" >/dev/null || fail 'the -class mismatch does not name the selector'
copy_refs "$T/recorded"
sed 's/{"selector": "release", "kinds": \["+", "-"\], "exceptions": \["_CNZombie_", /{"selector": "release", "kinds": ["+", "-"], "exceptions": [/' \
  "$REF/manifest.json" >"$T/recorded/manifest.json"
cmp -s "$REF/manifest.json" "$T/recorded/manifest.json" && fail 'the release record was not edited'
REFS="$T/recorded"; analyze "$C" strict; REFS=
exit_is 4 'another recorded release set'; error_is witness-exceptions-mismatch 'another recorded release set'
copy_refs "$T/unrecorded"
grep -v '"root_subset_exceptions": ' "$REF/manifest.json" >"$T/unrecorded/manifest.json"
REFS="$T/unrecorded"; analyze "$C" strict; REFS=
exit_is 4 'no recorded per-selector sets'; error_is witness-exceptions-mismatch 'no recorded per-selector sets'
copy_refs "$T/notstrict"
awk -F '\t' 'BEGIN {OFS = "\t"} $1 == "witness" && ($2 == "NSLeafProxy" || $2 == "Object") && $4 == "retain" {$5 = "-"; $6 = "-"} {print}' \
  "$R1/floor-runtime.tsv" >"$T/notstrict/floor-runtime.tsv"
rehash "$T/notstrict" floor-runtime.tsv
sed 's/{"selector": "retain", "kinds": \["+", "-"\], "exceptions": \[[^]]*\]}/{"selector": "retain", "kinds": ["+", "-"], "exceptions": ["NSLeafProxy", "Object", "_CNZombie_", "_NSZombie_", "__ARCLite__", "__NSAtom", "__NSGenericDeallocHandler", "__NSMessageBuilder"]}/' \
  "$REF/manifest.json" >"$T/notstrict/manifest.json.new"
sed "s|\(\"name\": \"floor-runtime.tsv\", \"sha256\": \"\)[0-9a-f]*|\1$(sha "$T/notstrict/floor-runtime.tsv")|" "$T/notstrict/manifest.json.new" >"$T/notstrict/manifest.json"
rm "$T/notstrict/manifest.json.new"
REFS="$T/notstrict"; analyze "$C" strict; REFS=
exit_is 4 'a recorded set that is all six'; error_is witness-exceptions-mismatch 'a recorded set that is all six'
grep -F 'the recorded retain exceptions are not a strict subset of root_exceptions' "$T/report" >/dev/null ||
  fail 'a recorded set that is not a strict subset was not refused as such'
copy_refs "$T/noexc"
grep -v '"root_exceptions": ' "$REF/manifest.json" >"$T/noexc/manifest.json"
REFS="$T/noexc"; analyze "$C" strict; REFS=
exit_is 4 'a manifest without the reviewed exceptions'; error_is witness-exceptions-mismatch 'a manifest without the reviewed exceptions'
copy_refs "$T/nowitness"
grep -v '^witness	' "$R1/floor-runtime.tsv" >"$T/nowitness/floor-runtime.tsv"
rehash "$T/nowitness" floor-runtime.tsv
REFS="$T/nowitness"; analyze "$C" strict; REFS=
exit_is 1 'no witness'
want _vended_root description unresolved 'no root-method witness'
copy_refs "$T/badroots"
sed 's/"root_selectors": \[/"root_selectors": ["class", /' "$REF/manifest.json" >"$T/badroots/manifest.json"
REFS="$T/badroots"; analyze "$C" strict; REFS=
exit_is 4 'mismatched witness'; error_is witness-mismatch 'manifest root selectors'
copy_refs "$T/badid"
sed 's/^identity	build	-	-	13F1911/identity	build	-	-	13F34/' "$R1/floor-runtime.tsv" >"$T/badid/floor-runtime.tsv"
rehash "$T/badid" floor-runtime.tsv
REFS="$T/badid"; analyze "$C" strict; REFS=
exit_is 4 'runtime identity'; error_is reference-identity-mismatch 'runtime build'

# spec: src/objc/source-evidence.c header -- R2: exact v0 symbol, mapped type in its self type, pinned crate revisions.
fxcc "$FX/r2.c" -o "$T/root/bin/r2" -Wl,-needed_framework,Foundation -lobjc
R2="$T/root/bin/r2"
NSS=objc2_foundation::generated::__NSString::NSString
FN=__RNvXs1g_NtCs5hICDV8pRVn_4core3fmtRNtNtNtCsltbaDnwDLUa_16objc2_foundation9generated10___NSString8NSStringNtB6_5Debug3fmtBC_
CRATES='{"name": "objc2", "version": "0.6.3", "checksum": "c1", "disambiguator": "2ucXwfqiSr7"}, {"name": "objc2_foundation", "version": "0.3.2", "checksum": "c2", "disambiguator": "ltbaDnwDLUa"}'
MAP="{\"rust_type\": \"$NSS\", \"class\": \"NSString\", \"source\": \"objc2-foundation-0.3.2 src/generated/NSString.rs:126\"}"
row() { printf '{"id": "r2", "symbol": "%s", "rust_type": "%s", "position": "self", "kind": "-", "selectors": ["UTF8String", "lengthOfBytesUsingEncoding:"], "source": "objc2-foundation-0.3.2 src/string.rs:222"}' "$1" "$2"; }
analyze "$R2" strict
want "$FN" UTF8String unresolved 'receiver not closed'
evidence "$R2" "$T/ev-r2" '' "$(row "$FN" "$NSS")" "$CRATES" "$MAP"
analyze "$R2" strict --build-evidence "$T/ev-r2"
exit_is 0 'R2 closes both sends'
want "$FN" UTF8String floor-supported '-NSString UTF8String'
want "$FN" lengthOfBytesUsingEncoding: floor-supported
grep '"receiver_closure": "R2"' "$T/report" | grep '"source_provenance": "objc2-foundation-0.3.2 src/string.rs:222' >/dev/null ||
  fail 'R2 closure lacks its citation'
evidence "$R2" "$T/ev-r2rev" '' "$(row "$FN" "$NSS")" "$(printf '%s' "$CRATES" | sed 's/2ucXwfqiSr7/3aaaaaaaaaa/')" "$MAP"
analyze "$R2" strict --build-evidence "$T/ev-r2rev"
exit_is 4 'a different objc2 revision'; error_is crate-revision-mismatch 'objc2 revision'
evidence "$R2" "$T/ev-r2mangle" '' "$(row _ZN4core3fmt5Debug3fmt17h0123456789abcdefE "$NSS")" "$CRATES" "$MAP"
analyze "$R2" strict --build-evidence "$T/ev-r2mangle"
exit_is 4 'unknown mangling'; error_is unsupported-type-evidence 'legacy mangling'
evidence "$R2" "$T/ev-r2unmapped" '' "$(row "$FN" objc2::runtime::AnyObject)" "$CRATES" "$MAP"
analyze "$R2" strict --build-evidence "$T/ev-r2unmapped"
exit_is 4 'unmapped Rust type'; error_is unmapped-rust-type 'AnyObject'
evidence "$R2" "$T/ev-r2nottype" '' "$(row "$FN" "$NSS")" "$CRATES" \
  "$MAP, {\"rust_type\": \"objc2_foundation::generated::__NSArray::NSArray\", \"class\": \"NSArray\", \"source\": \"s\"}"
sed 's/"rust_type": "objc2_foundation::generated::__NSString::NSString", "position"/"rust_type": "objc2_foundation::generated::__NSArray::NSArray", "position"/' \
  "$T/ev-r2nottype" >"$T/ev-r2nottype2"
analyze "$R2" strict --build-evidence "$T/ev-r2nottype2"
exit_is 4 'a mapped type the symbol does not name'; error_is type-evidence-not-in-symbol 'NSArray in an NSString impl'
fxcc -DLOCAL_FN "$FX/r2.c" -o "$T/root/bin/r2-stripped" -Wl,-needed_framework,Foundation -lobjc
"$STRIP" -x "$T/root/bin/r2-stripped"
evidence "$T/root/bin/r2-stripped" "$T/ev-r2strip" '' "$(row "$FN" "$NSS")" "$CRATES" "$MAP"
analyze "$T/root/bin/r2-stripped" strict --build-evidence "$T/ev-r2strip"
exit_is 1 'stripped artifact'
! grep '"receiver_closure": "R2"' "$T/report" >/dev/null || fail 'R2 closed a send in a stripped artifact'
grep '"unused_type_evidence": \["r2"\]' "$T/report" >/dev/null || fail 'unused R2 evidence not reported'

# spec: src/objc/source-evidence.c header -- R3: a row names a function, its selectors, a class and the
#       position the receiver comes from (result, downcast, field), with pinned crates; shipyard checks the
#       position where the reader models the receiver and refuses a row the binary contradicts.
fxcc "$FX/r3.c" -o "$T/root/bin/r3" -Wl,-needed_framework,Foundation -lobjc
R3B="$T/root/bin/r3"
FNR=__RNvXs6_NtNtCs2WYrep5oUp8_5objc27runtime15protocol_objectINtB5_14ProtocolObjectDNtNtB7_8nsobject16NSObjectProtocolEL_ENtNtCs5hICDV8pRVn_4core3fmt5Debug3fmtCsdIImX2SWmg2_16objc2_foundation
FNF=__RNvXs0_NtNtNtCs5hICDV8pRVn_4core4iter8adapters10filter_mapINtB5_9FilterMapINtNtCsdIImX2SWmg2_16objc2_foundation5array4IterNtNtCs2WYrep5oUp8_5objc27runtime9AnyObjectENCNCNCNvMs3_NtNtCsIwpAeRmYHq_7arboard8platform3osxNtB2P_3Get9file_list000ENtNtNtB9_6traits8iterator8Iterator4nextB2T_
FND=__RNvNtCslTKFwgOQWRM_7os_info3imp16current_platform
FNM=__RNvNtCslTKFwgOQWRM_7os_info3imp6merged
ENUM='countByEnumeratingWithState:objects:count:'
NSD=objc2_foundation::generated::__NSDictionary::NSDictionary
C3='{"name": "objc2", "version": "0.6.3", "checksum": "c1", "disambiguator": "2WYrep5oUp8"}, {"name": "objc2_foundation", "version": "0.3.2", "checksum": "c2", "disambiguator": "dIImX2SWmg2"}, {"name": "arboard", "version": "3.6.1", "checksum": "c3", "disambiguator": "IwpAeRmYHq"}, {"name": "os_info", "version": "3.14.0", "checksum": "c4", "disambiguator": "lTKFwgOQWRM"}'
M3="{\"rust_type\": \"$NSS\", \"class\": \"NSString\", \"source\": \"s1\"}, {\"rust_type\": \"objc2_foundation::generated::__NSArray::NSArray\", \"class\": \"NSArray\", \"source\": \"s2\"}, {\"rust_type\": \"$NSD\", \"class\": \"NSDictionary\", \"source\": \"s3\"}"
prow() {  # prow ID SYMBOL SELECTORS-JSON CLASS POSITION-JSON
  printf '{"id": "%s", "symbol": "%s", "selectors": [%s], "kind": "-", "class": "%s", "position": %s, "source": "cite-%s"}' "$1" "$2" "$3" "$4" "$5" "$1"
}
RES="$(prow res "$FNR" '"UTF8String", "lengthOfBytesUsingEncoding:"' NSString '{"form": "result", "selector": "description"}')"
FLD="$(prow fld "$FNF" "\"$ENUM\"" NSArray '{"form": "field", "rust_type": "objc2_foundation::array::Iter", "field": "0"}')"
POSD="{\"form\": \"downcast\", \"rust_type\": \"$NSD\"}"
DWN="$(prow dwn "$FND" '"objectForKey:"' NSDictionary "$POSD")"
r3() { evidence "$R3B" "$T/ev-$1" '' '' "${3:-$C3}" "$M3" '' "$2"; analyze "$R3B" strict --build-evidence "$T/ev-$1"; }
r3 res "$RES"
want "$FNR" UTF8String floor-supported; want "$FNR" lengthOfBytesUsingEncoding: floor-supported
grep '"receiver_closure": "R3"' "$T/report" | grep '"source_provenance": "cite-res' >/dev/null || fail 'R3 closure lacks its citation'
# A schema-1 row's citation is carried whole, however long.
LONG=cite-long-$(awk 'BEGIN { while (n++ < 3000) printf "x" }')
r3 longsource "$(prow res "$FNR" '"UTF8String"' NSString '{"form": "result", "selector": "description"}' | sed "s/\"cite-res\"/\"$LONG\"/")"
grep '"receiver_closure": "R3"' "$T/report" | grep -F "\"source_provenance\": \"$LONG\"" >/dev/null ||
  fail 'a 3000-byte schema-1 R3 citation was not carried whole'
r3 contradicted "$(prow res "$FNR" '"UTF8String"' NSString '{"form": "result", "selector": "hash"}')"
exit_is 4 'a result row naming another send'; error_is position-contradicted 'result of description, not hash'
r3 fld "$FLD"
want "$FNF.llvm.1" "$ENUM" floor-supported
r3 fldother "$(prow fld "$FNF" "\"$ENUM\"" NSArray '{"form": "field", "rust_type": "objc2_foundation::array::IntoIter", "field": "0"}')"
exit_is 4 'a field type the symbol does not name'; error_is type-evidence-not-in-symbol 'IntoIter'
r3 dwn "$DWN"
want "$FND" objectForKey: floor-supported
r3 dwnother "$(prow dwn "$FND" '"objectForKey:"' NSArray "$POSD")"
exit_is 4 'a downcast type that maps to another class'; error_is position-contradicted 'NSDictionary is not NSArray'
r3 unpinned "$DWN" "$(printf '%s' "$C3" | sed 's/, {"name": "os_info"[^}]*}//')"
exit_is 4 'an unpinned crate'; error_is unpinned-crate 'os_info'
r3 core "$RES"
! grep '"code": "unpinned-crate"' "$T/report" >/dev/null || fail 'core needed a pin'
r3 unknown "$(prow res "$FNR" '"UTF8String"' NoSuchClass '{"form": "result", "selector": "description"}')"
exit_is 4 'an unknown class'; error_is unknown-class 'NoSuchClass'
r3 elsewhere "$(prow res "$FNR" '"UTF8String"' NSString '{"form": "elsewhere"}')"
exit_is 4 'an unknown form'; error_is malformed-build-evidence 'form elsewhere'
r3 unused "$RES, $(prow gone __RNvNtCslTKFwgOQWRM_7os_info3imp4gone '"UTF8String"' NSString '{"form": "result", "selector": "description"}')"
grep '"unused_position_evidence": \["gone"\]' "$T/report" >/dev/null || fail 'unused R3 row not reported'
r3 othersel "$(prow res "$FNR" '"lengthOfBytesUsingEncoding:"' NSString '{"form": "result", "selector": "description"}')"
want "$FNR" UTF8String unresolved; want "$FNR" lengthOfBytesUsingEncoding: floor-supported
r3 tworows "$RES, $(prow res2 "$FNR" '"UTF8String"' NSArray '{"form": "result", "selector": "description"}')"
exit_is 4 'two rows, two classes, one send'; error_is position-contradicted 'NSString and NSArray'
r3 merged "$(prow mrg "$FNM" '"UTF8String"' NSString '{"form": "result", "selector": "description"}')"
want "$FNM" UTF8String floor-supported
grep "\"function\": \"$FNM\"" "$T/report" | grep '"selector": "UTF8String"' | grep 'position not checked' >/dev/null ||
  fail 'a merged receiver closed by R3 does not say its position was not checked'
# spec: src/objc/source-evidence.c objc_apply_position_evidence -- R2 first: an R3 row agreeing with an R2 closure is used; one naming another class is refused.
PO=objc2::runtime::protocol_object::ProtocolObject
R2ROW="{\"id\": \"r2r\", \"symbol\": \"$FNR\", \"rust_type\": \"$PO\", \"position\": \"self\", \"kind\": \"-\", \"selectors\": [\"UTF8String\"], \"source\": \"r2cite\"}"
evidence "$R3B" "$T/ev-after" '' "$R2ROW" "$C3" "$M3, {\"rust_type\": \"$PO\", \"class\": \"NSString\", \"source\": \"s4\"}" '' "$RES"
analyze "$R3B" strict --build-evidence "$T/ev-after"
grep '"selector": "UTF8String"' "$T/report" | grep "\"function\": \"$FNR\"" | grep '"receiver_closure": "R2"' >/dev/null || fail 'R3 displaced an R2 closure'
! grep '"unused_position_evidence": \[[^]]*"res"' "$T/report" >/dev/null || fail 'an R3 row agreeing with R2 was reported unused'
evidence "$R3B" "$T/ev-after2" '' "$R2ROW" "$C3" "$M3, {\"rust_type\": \"$PO\", \"class\": \"NSString\", \"source\": \"s4\"}" '' \
  "$(prow res "$FNR" '"UTF8String"' NSArray '{"form": "result", "selector": "description"}')"
analyze "$R3B" strict --build-evidence "$T/ev-after2"
exit_is 4 'R3 disagreeing with R2'; error_is position-contradicted 'R2 says NSString'
# spec: src/objc/source-evidence.c objc_apply_position_evidence -- Rows for one send are judged together: any two that differ in class or kind are refused, in either order,
#       even when one class descends from the other.
OBJ="$(prow obj "$FNR" '"UTF8String"' NSObject '{"form": "result", "selector": "description"}')"
r3 sub-first "$RES, $OBJ"
exit_is 4 'NSString then NSObject'; error_is position-contradicted 'NSString then NSObject'
r3 sub-last "$OBJ, $RES"
exit_is 4 'NSObject then NSString'; error_is position-contradicted 'NSObject then NSString'
# spec: src/objc/source-evidence.c objc_apply_position_evidence -- A row meeting a send another rule closed must agree on the kind, not only the class.
evidence "$R3B" "$T/ev-kind" '' "$R2ROW" "$C3" "$M3, {\"rust_type\": \"$PO\", \"class\": \"NSString\", \"source\": \"s4\"}" '' \
  "$(prow res "$FNR" '"UTF8String"' NSString '{"form": "result", "selector": "description"}' | sed 's/"kind": "-"/"kind": "+"/')"
analyze "$R3B" strict --build-evidence "$T/ev-kind"
exit_is 4 'R3 + against R2 -'; error_is position-contradicted 'kind + against -'
# spec: src/objc/source-evidence.c objc_apply_position_evidence -- A downcast or field row is never checked against the binary's receiver: its basis says so.
r3 fldnote "$FLD"
grep "\"function\": \"$FNF.llvm.1\"" "$T/report" | grep 'position not checked' >/dev/null || fail 'a field closure does not say its position was not checked'
r3 dwnnote "$DWN"
grep "\"function\": \"$FND\"" "$T/report" | grep 'position not checked' >/dev/null || fail 'a downcast closure does not say its position was not checked'
# spec: src/objc/main.c build-evidence parser -- Evidence with no position_evidence reads as before.
evidence "$R3B" "$T/ev-none" '' '' "$C3" "$M3"
analyze "$R3B" strict --build-evidence "$T/ev-none"
want "$FNR" UTF8String unresolved

# spec: src/objc/classify.c header -- the real defective artifact: unsupported launch, guards only with review, every send classified.
if [ -n "${MAVERGREEN_OBJC_CODEX_ARTIFACT:-}" ]; then
  [ "$(sha "$MAVERGREEN_OBJC_CODEX_ARTIFACT")" = 1d056b0d4ada3d74b4c0f4c5450bc06856bfdbc504320fa430a4249f640f6c40 ] ||
    fail "unexpected Codex artifact"
  mkdir -p "$T/root/codex"
  ln "$MAVERGREEN_OBJC_CODEX_ARTIFACT" "$T/root/codex/codex" 2>/dev/null || cp "$MAVERGREEN_OBJC_CODEX_ARTIFACT" "$T/root/codex/codex"
  EV="$FX/codex-0.165.0-build-evidence.json"
  analyze "$T/root/codex/codex" strict --build-evidence "$EV"
  exit_is 1 'Codex 0.165.0 strict'
  committed=$(grep -o '"verdicts": {[^}]*}' "$T/report" | head -1)
  grep '"id": "x86_64@0x10d52d65f:-\[NSWorkspace openURLs:withApplicationAtURL:options:configuration:error:\]"' "$T/report" |
    grep '"verdict": "unsupported"' >/dev/null || fail 'the NSWorkspace launch is not unsupported'
  for s in accessibilityDisplayShouldReduceMotion isVoiceOverEnabled; do
    grep "\"selector\": \"$s\"" "$T/report" | grep '"verdict": "unresolved"' | grep -F 'its guard record is not reviewed' >/dev/null ||
      fail "$s is not unresolved pending review"
  done
  [ "$(grep -c '"verdict": ' "$T/report")" = 87 ] || fail 'not every Codex send has a finding'
  grep -F '"receiver_closure": {"open": 7, "measured": 42, "receipt": 30, "R2": 6, "downcast": 2, "source": 0, "R3": 0}' "$T/report" >/dev/null ||
    fail "Codex closure counts changed: $(grep -o '"receiver_closure": {[^}]*}' "$T/report")"
  # spec: src/objc/classify.c header -- R1 (b) closes the root-selector sends on receivers of unknown class:
  #       Codex defines no class and every dependency is captured. Their receivers stay open, so the closure counts
  #       above do not move.
  grep -F '"closure_class_roots": {"defined_classes": 0, "roots": {"NSObject": 0, "NSProxy": 0}, "runtime_class_creation_sites": 0, "uncaptured_dependencies": [], "blocking": [], "r1_unknown_receivers": true}' "$T/report" >/dev/null ||
    fail "Codex class roots changed: $(grep -o '"closure_class_roots": {[^}]*}[^}]*}' "$T/report")"
  grep -F '"verdicts": {"floor-supported": 81, "provided": 0, "guarded": 0, "unsupported": 1, "unresolved": 5}' "$T/report" >/dev/null ||
    fail "Codex verdicts changed: $(grep -o '"verdicts": {[^}]*}' "$T/report")"
  grep -F '"R1": 4,' "$T/report" >/dev/null || fail "Codex R1 closures changed: $(grep -o '"R1": [0-9]*' "$T/report")"
  residual 'Codex 0.165.0 strict'
  # spec: src/objc/source-evidence.c header -- with a review, the same build-bound records make both accessibility calls guarded.
  sed 's/"status": "required", "reviewer": null, "reason": null/"status": "reviewed", "reviewer": "test reviewer", "reason": "test-only review"/' "$EV" >"$T/codex-reviewed"
  analyze "$T/root/codex/codex" strict --build-evidence "$T/codex-reviewed"
  exit_is 1 'Codex with reviewed guards still fails on the launch'
  for s in accessibilityDisplayShouldReduceMotion isVoiceOverEnabled; do
    grep "\"selector\": \"$s\"" "$T/report" | grep '"verdict": "guarded"' >/dev/null || fail "$s not guarded with a reviewed record"
  done
  # spec: src/objc/source-evidence.c header -- every citation recomputes against the prepared source and the pinned crates.
  if [ -n "${MAVERGREEN_OBJC_CODEX_SOURCE:-}" ]; then
    for f in codex-rs/tui/src/system_motion.rs codex-rs/tui/src/screen_reader.rs; do
      h=$(sha "$MAVERGREEN_OBJC_CODEX_SOURCE/$f")
      grep -F "\"file\": \"$f\"" "$EV" | grep -F "\"sha256\": \"$h\"" >/dev/null || fail "$f does not match its guard citation"
    done
    grep -F 'if !workspace.respondsToSelector(selector) {' "$MAVERGREEN_OBJC_CODEX_SOURCE/codex-rs/tui/src/system_motion.rs" >/dev/null &&
      sed -n 130p "$MAVERGREEN_OBJC_CODEX_SOURCE/codex-rs/tui/src/screen_reader.rs" | grep -F 'workspace.respondsToSelector(selector) && workspace.isVoiceOverEnabled()' >/dev/null ||
      fail 'the prepared source no longer has the cited guards'
  fi
  echo "objc-classification: real Codex 0.165.0 with its committed build evidence: $committed"
fi

# spec: src/objc/reference.c header (the artifact's floor closure) -- a floor row credits an artifact only when
#       its image is one the artifact loads: what its load commands name, then the image-dep rows of a schema-2
#       capture, reexports and dependencies of dependencies included. Stubs give the install names.
STUBS="$T/stubs"; mkdir -p "$STUBS"; : >"$T/empty.c"
printf '#import <Foundation/Foundation.h>\n@interface MGDup : NSObject\n@end\n@implementation MGDup\n@end\n' >"$T/mgdup.m"
INSTALL=/System/Library/PrivateFrameworks/Install.framework/Versions/A/Install
FOUNDATION=/System/Library/Frameworks/Foundation.framework/Versions/C/Foundation
SECURITY=Security.framework/Versions/A/Security
for s in "install:$INSTALL" reex:/usr/lib/libmgreex.dylib hop:/usr/lib/libmghop.dylib up:/usr/lib/libmgup.dylib col:/usr/lib/libmgcol.dylib \
  "secsys:/System/Library/Frameworks/$SECURITY" "secrpath:@rpath/$SECURITY"; do
  fxcc -dynamiclib -install_name "${s#*:}" "$T/empty.c" -o "$STUBS/${s%%:*}.dylib"
done
for s in dupa dupb; do fxcc -dynamiclib -install_name "/usr/lib/libmg$s.dylib" "$T/mgdup.m" -framework Foundation -o "$STUBS/$s.dylib"; done
# platform: the linker drops a library no symbol is bound to, so each is linked as needed.
closure_fx() {
  name=$1 src=$2; shift 2
  for l in "$@"; do set -- "$@" "-Wl,-needed_library,$l"; shift; done
  fxcc "$src" -o "$T/root/bin/$name" -Wl,-needed_framework,Foundation -lobjc -Wl,-U,_objc_alloc ${RPATH:+"-Wl,-rpath,$RPATH"} "$@"
}
mkdir -p "$T/root/lib/Security.framework/Versions/A"; cp "$STUBS/secrpath.dylib" "$T/root/lib/$SECURITY"
for c in "none:" "direct:install" "reex:reex" "hop:hop" "up:up" "dupboth:dupa dupb" "dupone:dupa" "secsys:secsys" "col:col" "colinstall:col install"; do
  set --; for l in ${c#*:}; do set -- "$@" "$STUBS/$l.dylib"; done
  closure_fx "cl-${c%%:*}" "$FX/floor-closure.c" "$@"
done
RPATH=@executable_path/../lib closure_fx cl-secrpath "$FX/floor-closure.c" "$T/root/lib/$SECURITY"
fxcc -c "$FX/floor-closure-app.m" -o "$T/closure-app.o" 2>/dev/null
for c in "a:dupa" "b:dupb" "col:dupa col"; do
  set --; for l in ${c#*:}; do set -- "$@" "$STUBS/$l.dylib"; done
  closure_fx "cl-app-${c%%:*}" "$T/closure-app.o" "$@"
done
"$OTOOL" -L "$T/root/bin/cl-dupboth" | grep -F /usr/lib/libmgdupb.dylib >/dev/null && "$OTOOL" -L "$T/root/bin/cl-none" | grep -F "$FOUNDATION" >/dev/null &&
  "$OTOOL" -L "$T/root/bin/cl-secrpath" | grep -F "@rpath/$SECURITY" >/dev/null && "$OTOOL" -L "$T/root/bin/cl-app-col" | grep -F /usr/lib/libmgcol.dylib >/dev/null ||
  fail 'a closure fixture does not load what it was linked with'
# spec: src/objc/reference.c load_runtime -- a schema-2 witness row names its definition by image (column 7).
schema2_body() { awk -F '\t' 'BEGIN {OFS = "\t"} NR == 1 {next} $1 == "class" {img[$2] = $6} $1 == "witness" {$7 = img[$2]} {print}' "$1"; }
witness_as() {  # witness_as CLASS NEW-NAME IMAGE: CLASS's committed witness rows for NEW-NAME's definition in IMAGE
  awk -F '\t' -v c="$1" -v n="$2" -v i="$3" 'BEGIN {OFS = "\t"} $1 == "witness" && $2 == c {$2 = n; $7 = i; print}' "$R1/floor-runtime.tsv"
}
# spec: src/objc/reference.c root_exceptions -- libmgdupb's MGDup is a root of its own whose witness is Object's: a reviewed exception.
exceptions_with_mgdup() {
  sed 's/"root_exceptions": \["NSLeafProxy"/"root_exceptions": ["MGDup", "NSLeafProxy"/' "$1/manifest.json" >"$1/manifest.new" && mv "$1/manifest.new" "$1/manifest.json"
}
cover_stubs() {  # cover_stubs DIR: DIR's coverage.tsv also covers the stub images
  # spec: src/objc/classify.c verdict_of (the coverage gate) -- the stub images are units this set covers, so the
  #       closure, not the gate, decides these cases.
  { head -1 "$REF/coverage.tsv"
    { tail -n +2 "$REF/coverage.tsv"
      printf 'floor\tSystem/Library/PrivateFrameworks/Install.framework\tSystem/Library/PrivateFrameworks/Install.framework/Headers/Install.h\treached\t-\n'
      for i in mgreex mghop mgmid mgup mgcol mgdupa mgdupb; do printf 'floor\tusr/lib/lib%s.dylib\tusr/include/%s.h\treached\t-\n' "$i" "$i"; done
    } | LC_ALL=C sort
  } >"$1/coverage.tsv"
  rehash "$1" coverage.tsv
}
closure_ref() {  # closure_ref DIR [EXTRA-ROWS]: the committed set as a schema-2 capture with the stub images and their dependencies
  copy_refs "$1"
  {
    echo '# objc-runtime 2'
    {
      schema2_body "$R1/floor-runtime.tsv"
      witness_as NSObject MGDup libmgdupa.dylib
      witness_as Object MGDup libmgdupb.dylib
      witness_as NSObject MGCollide libmgcol.dylib
      printf 'image\tInstall\t-\t%s\t00000000-0000-0000-0000-0000000000C1\tloaded\tanchor-apple\n' "$INSTALL"
      for i in mgreex:loaded mghop:loaded mgmid:loaded mgup:loaded mgcol:loaded mgdupa:required mgdupb:required; do
        printf 'image\tlib%s.dylib\t-\t/usr/lib/lib%s.dylib\t00000000-0000-0000-0000-0000000000C2\t%s\tanchor-apple\n' "${i%%:*}" "${i%%:*}" "${i#*:}"
      done
      printf 'method\tNSString\t-\tcontainsString:\tc24@0:8@16\tInstall\tactive\n'
      printf 'method\tNSPlaceholderString\t-\tmgClusterProbe\t@16@0:8\tInstall\tactive\n'
      printf 'method\tNSString\t-\tmgSecurityProbe\t@16@0:8\tSecurity\tactive\n'
      printf 'class\tMGDup\t-\tNSObject\tNSObject\tlibmgdupa.dylib\t-\n'
      printf 'class\tMGDup\t-\t-\tMGDup\tlibmgdupb.dylib\t-\n'
      printf 'method\tMGDup\t+\trespondsToSelector:\tc24@0:8:16\tlibmgdupb.dylib\tactive\n'
      printf 'class\tMGCollide\t-\tNSObject\tNSObject\tlibmgcol.dylib\t-\n'
      for i in a b; do
        printf 'method\tMGDup\t+\tdupPing\t@16@0:8\tlibmgdup%s.dylib\tactive\n' "$i"
        printf 'image-dep\tlibmgdup%s.dylib\t-\t/usr/lib/libobjc.A.dylib\tload\t-\t-\n' "$i"
      done
      printf 'image-dep\tlibmgcol.dylib\t-\t/usr/lib/libobjc.A.dylib\tload\t-\t-\n'
      printf 'image-dep\tFoundation\t-\t/usr/lib/libobjc.A.dylib\tload\t-\t-\n'
      printf 'image-dep\tFoundation\t-\t/System/Library/Frameworks/CoreFoundation.framework/Versions/A/CoreFoundation\tload\t-\t-\n'
      printf 'image-dep\tFoundation\t-\t%s\tweak-absent\t-\t-\n' "$INSTALL"
      printf 'image-dep\tInstall\t-\t%s\tload\t-\t-\n' "$FOUNDATION"
      printf 'image-dep\tlibmgreex.dylib\t-\t%s\treexport\t-\t-\n' "$INSTALL"
      printf 'image-dep\tlibmgup.dylib\t-\t%s\tupward\t-\t-\n' "$INSTALL"
      printf 'image-dep\tlibmghop.dylib\t-\t/usr/lib/libmgmid.dylib\tload\t-\t-\n'
      printf 'image-dep\tlibmghop.dylib\t-\t/usr/lib/libmgnone.dylib\tweak-absent\t-\t-\n'
      printf 'image-dep\tlibmgmid.dylib\t-\t%s\tload\t-\t-\n' "$INSTALL"
      [ -z "${2:-}" ] || printf '%s\n' "$2"
    } | LC_ALL=C sort -u
  } >"$1/floor-runtime.tsv"
  rehash "$1" floor-runtime.tsv
  sed 's/{"selector": "_isDeallocating", "owner": "NSPlaceholderString"}/{"selector": "mgClusterProbe", "owner": "NSPlaceholderString"}, &/' \
    "$REF/cluster-witnesses.json" >"$1/cluster-witnesses.json"
  rehash "$1" cluster-witnesses.json
  cover_stubs "$1"
  exceptions_with_mgdup "$1"
}
closure_ref "$T/cl2"
REFS="$T/cl2"
analyze "$T/root/bin/cl-none" inventory; exit_is 0 'a schema-2 capture with image-dep rows'
want _category_string containsString: unsupported 'introduced 10.10'
want _duplicate_class dupPing unresolved "class MGDup is in the floor capture (image libmgdup"
analyze "$T/root/bin/cl-direct" inventory
want _category_string containsString: floor-supported 'containsString: in Install'
# spec: src/objc/classify.c cluster_witness -- the "+alloc" probe ran with every captured image loaded, so its owner
#       credits only through a method row in the artifact's closure: Install's category, linked or not.
grep -F '{"selector": "mgClusterProbe", "owner": "NSPlaceholderString"}' "$T/cl2/cluster-witnesses.json" >/dev/null ||
  fail 'cluster witness: the probe does not list mgClusterProbe'
want _cluster_category mgClusterProbe floor-supported '+alloc returns NSPlaceholderString, which implements mgClusterProbe'
analyze "$T/root/bin/cl-none" inventory
want _cluster_category mgClusterProbe unsupported 'absent from the floor runtime for -NSString'
# spec: src/objc/reference.c header (the artifact's floor closure) -- through a reexport, and through two loads beside a weak dependency dyld did not load.
analyze "$T/root/bin/cl-reex" inventory
want _category_string containsString: floor-supported 'containsString: in Install'
analyze "$T/root/bin/cl-hop" inventory
want _category_string containsString: floor-supported 'containsString: in Install'
# spec: src/objc/reference.c header (the artifact's floor closure) -- an upward link is followed; a weak one dyld did
#       not load is not, though the capture has the image it names (cl-none's Foundation weak-links Install above).
analyze "$T/root/bin/cl-up" inventory
want _category_string containsString: floor-supported 'containsString: in Install'
# spec: src/objc/reference.c image_of_path -- an override answers for its system install name only, never an @rpath copy.
analyze "$T/root/bin/cl-secsys" inventory
want _override_category mgSecurityProbe floor-supported 'mgSecurityProbe in Security'
analyze "$T/root/bin/cl-secrpath" inventory
want _override_category mgSecurityProbe unsupported 'absent from the floor runtime for -NSString'
# spec: src/objc/classify.c witness_holds -- R1 (a) reads the witness of the floor ancestor's one definition in the closure:
#       libmgdupa's MGDup resolves through NSObject, libmgdupb's (a root of its own) does not, each read as its own.
analyze "$T/root/bin/cl-app-a" inventory; exit_is 0 'two definitions with their own witness rows'
want _app_closure_cases respondsToSelector: floor-supported 'R1: application class DupSub has floor ancestor MGDup; witness +MGDup respondsToSelector: -> +NSObject in libobjc.A.dylib, root NSObject'
analyze "$T/root/bin/cl-app-b" inventory
want _app_closure_cases respondsToSelector: unresolved 'the witness says +MGDup does not resolve respondsToSelector: (root MGDup'
# spec: src/objc/classify.c verdict_of -- with a known closure, an application class a floor image outside it also
#       defines stands alone; one inside it collides.
want _app_closure_cases mgOwn floor-supported "the artifact's own +MGCollide"
analyze "$T/root/bin/cl-app-col" inventory
want _app_closure_cases mgOwn unresolved 'class MGCollide is defined by the artifact and by libmgcol.dylib, in the artifact'"'"'s floor closure'
# spec: src/objc/classify.c floor_resolves -- a floor class's superclass is the floor one, bound in its own image: when
#       the artifact defines a class of that name as well, the artifact's methods are not what the chain inherits.
want _app_closure_cases mgInherited unsupported 'via MGDup'
closure_ref "$T/cl2sup"
sed 's/^class	MGDup	-	NSObject	NSObject	libmgdupa.dylib/class	MGDup	-	MGCollide	NSObject	libmgdupa.dylib/' "$T/cl2/floor-runtime.tsv" >"$T/cl2sup/floor-runtime.tsv"
! cmp -s "$T/cl2/floor-runtime.tsv" "$T/cl2sup/floor-runtime.tsv" || fail 'cl2sup: MGDup is not under MGCollide'
rehash "$T/cl2sup" floor-runtime.tsv
REFS="$T/cl2sup"; analyze "$T/root/bin/cl-app-col" inventory; REFS=
want _app_closure_cases mgInherited unresolved 'class MGCollide is defined by the artifact and by libmgcol.dylib, in the artifact'"'"'s floor closure'
REFS="$T/cl2"
# spec: src/objc/classify.c header -- a class two images of the closure define is unresolved, naming both; with one of them, it is that one's.
analyze "$T/root/bin/cl-dupboth" inventory; exit_is 0 'a class name defined by two images'
want _duplicate_class dupPing unresolved "class MGDup is defined by libmgdupb.dylib and libmgdupa.dylib, both in the artifact's floor closure"
analyze "$T/root/bin/cl-dupone" inventory
want _duplicate_class dupPing floor-supported '+MGDup dupPing in libmgdupa.dylib'
REFS=
# spec: src/objc/classify.c witness_universal -- R1 (b) reads a closure class's witness row only through an implementer
#       in the artifact's closure, as R1 (a) does: libmgcol's MGCollide resolving description through Install's category
#       answers only for an artifact that loads Install.
closure_ref "$T/cl2wit"
awk -F '\t' 'BEGIN {OFS = "\t"} $1 == "witness" && $2 == "MGCollide" && $3 == "-" && $4 == "description" {$5 = "-MGCollide"; $6 = "Install"} {print}' \
  "$T/cl2wit/floor-runtime.tsv" >"$T/cl2wit/f" && mv "$T/cl2wit/f" "$T/cl2wit/floor-runtime.tsv"
TAB=$(printf '\t')
grep -F "witness${TAB}MGCollide${TAB}-${TAB}description${TAB}-MGCollide${TAB}Install${TAB}libmgcol.dylib" "$T/cl2wit/floor-runtime.tsv" >/dev/null ||
  fail 'cl2wit: the witness row did not change'
rehash "$T/cl2wit" floor-runtime.tsv
REFS="$T/cl2wit"
analyze "$T/root/bin/cl-colinstall" inventory
want _root_unknown description floor-supported 'R1: receiver of unknown class'
analyze "$T/root/bin/cl-col" inventory
want _root_unknown description unresolved "R1 does not close it: the witness resolves -MGCollide description through -MGCollide in Install, outside the artifact's floor closure"
REFS=
# spec: src/objc/classify.c header -- outside the reference closure, an image whose methods were not captured, or a
#       class only the floor SDK declares: unresolved, inside the closure or not.
closure_ref "$T/cl2gaps" "$(printf 'class\tMGLoadedOnly\t-\tNSObject\tNSObject\tlibmgreex.dylib\t-\n'; witness_as NSObject MGLoadedOnly libmgreex.dylib)"
{ cat "$REF/floor-sdk.tsv"; printf 'class\tMGKit\tMGSdkOnly\t-\tNSObject\t-\t-\t-\t0\tMGKit.h:1\t-\n'; } >"$T/cl2gaps/floor-sdk.tsv"
rehash "$T/cl2gaps" floor-sdk.tsv
REFS="$T/cl2gaps"
for b in cl-none cl-reex; do
  analyze "$T/root/bin/$b" inventory; exit_is 0 "$b: a class the reference set only partly knows"
  want _outside_class new unresolved 'class MGNowhere is outside the reference closure'
  want _unmeasured_class ping unresolved 'the floor capture did not record the methods of MGLoadedOnly (image libmgreex.dylib)'
  want _sdk_only_class new unresolved 'class MGSdkOnly is declared by the floor SDK but its image is outside the captured floor runtime'
done
REFS=
# spec: src/objc/reference.c load_runtime -- one class twice in one image is malformed; a schema-2 capture needs its
#       image-dep rows, a schema-1 one has none, and every image-dep names captured images and a known kind.
closure_ref "$T/cl2twice" "$(printf 'class\tMGDup\t-\tNSProxy\tNSProxy\tlibmgdupa.dylib\t-')"
REFS="$T/cl2twice"; analyze "$T/root/bin/cl-dupone" inventory; REFS=
exit_is 4 'a class twice in one image'
grep -F 'class MGDup twice in image libmgdupa.dylib' "$T/report" >/dev/null || fail 'a class twice in one image is not named'
copy_refs "$T/cl2bare"
{ echo '# objc-runtime 2'; tail -n +2 "$R1/floor-runtime.tsv"; } >"$T/cl2bare/floor-runtime.tsv"
rehash "$T/cl2bare" floor-runtime.tsv
REFS="$T/cl2bare"; analyze "$T/root/bin/cl-none" inventory; REFS=
exit_is 4 'schema 2 without image-dep rows'
grep -F 'without image-dep rows; recapture' "$T/report" >/dev/null || fail 'a schema-2 capture without image-dep rows does not say to recapture'
copy_refs "$T/cl1deps"
{ head -1 "$R1/floor-runtime.tsv"; { tail -n +2 "$R1/floor-runtime.tsv"; printf 'image-dep\tFoundation\t-\t/usr/lib/libobjc.A.dylib\tload\t-\t-\n'; } | LC_ALL=C sort -u; } >"$T/cl1deps/floor-runtime.tsv"
rehash "$T/cl1deps" floor-runtime.tsv
REFS="$T/cl1deps"; analyze "$T/root/bin/cl-none" inventory; REFS=
exit_is 4 'image-dep rows in schema 1'
grep -F 'image-dep rows in a schema-1 capture' "$T/report" >/dev/null || fail 'schema-1 image-dep rows are not refused'
for bad in "Nowhere|/usr/lib/libobjc.A.dylib|load|not an image of the capture" "Foundation|/usr/lib/libnowhere.dylib|load|is no image of the capture" \
  "Foundation|/usr/lib/libobjc.A.dylib|lazy|not an image-dep row"; do
  bi=${bad%%|*} rest=${bad#*|}; bd=${rest%%|*} rest=${rest#*|}; bk=${rest%%|*} bw=${rest#*|}
  closure_ref "$T/cl2bad" "$(printf 'image-dep\t%s\t-\t%s\t%s\t-\t-' "$bi" "$bd" "$bk")"
  REFS="$T/cl2bad"; analyze "$T/root/bin/cl-none" inventory; REFS=
  exit_is 4 "image-dep $bad"
  grep -F "$bw" "$T/report" >/dev/null || fail "image-dep $bad: no '$bw'"
done
# spec: src/objc/reference.c header (the artifact's floor closure) -- a schema-1 capture's closure is unknown: what the
#       artifact names and the required images, so a category an image loaded only as a dependency puts on a required class is not credited.
analyze "$T/root/bin/cl-none" inventory
want _loaded_category midnightJan1st1904_BU unsupported 'absent from the floor runtime for +NSDate'
# spec: src/objc/classify.c verdict_of -- with an unknown closure (schema 1), an application class that any captured
#       floor class also names collides, inside the artifact's direct links and required images or not.
for c in Backup:'which the artifact may load' Foundation:'in the artifact'"'"'s floor closure'; do
  copy_refs "$T/col1"
  { head -1 "$R1/floor-runtime.tsv"
    { tail -n +2 "$R1/floor-runtime.tsv"; printf 'class\tMGCollide\t-\tNSObject\tNSObject\t%s\t-\n' "${c%%:*}"
      printf 'image\tlibmgdupa.dylib\t-\t/usr/lib/libmgdupa.dylib\t00000000-0000-0000-0000-0000000000C2\trequired\tanchor-apple\n'
      awk -F '\t' 'BEGIN {OFS = "\t"} $1 == "witness" && $2 == "NSObject" {$2 = "MGCollide"; print}' "$R1/floor-runtime.tsv"; } | LC_ALL=C sort -u
  } >"$T/col1/floor-runtime.tsv"
  rehash "$T/col1" floor-runtime.tsv
  cover_stubs "$T/col1"
  REFS="$T/col1"; analyze "$T/root/bin/cl-app-a" inventory; REFS=
  want _app_closure_cases mgOwn unresolved "class MGCollide is defined by the artifact and by ${c%%:*}, ${c#*:}"
done
# spec: src/objc/reference.c load_runtime -- two witness rows for one key are never merged: a schema-2 definition
#       given a second row is malformed, as is a schema-1 class name whose definitions' rows differ.
closure_ref "$T/cl2w" "$(printf 'witness\tMGDup\t-\tdescription\t-\t-\tlibmgdupa.dylib')"
REFS="$T/cl2w"; analyze "$T/root/bin/cl-none" inventory; REFS=
exit_is 4 'a second witness row for one definition'
grep -F 'a second witness row for -MGDup description in libmgdupa.dylib' "$T/report" >/dev/null || fail 'a second witness row for one definition is not refused'
copy_refs "$T/cl1w"
{ head -1 "$R1/floor-runtime.tsv"
  { tail -n +2 "$R1/floor-runtime.tsv"; printf 'class\tNSObject\t-\t-\tNSObject\tFoundation\t-\n'
    awk -F '\t' 'BEGIN {OFS = "\t"} $1 == "witness" && $2 == "Object" {$2 = "NSObject"; print}' "$R1/floor-runtime.tsv"; } | LC_ALL=C sort -u
} >"$T/cl1w/floor-runtime.tsv"
rehash "$T/cl1w" floor-runtime.tsv
REFS="$T/cl1w"; analyze "$T/root/bin/cl-none" inventory; REFS=
exit_is 4 'differing schema-1 witness rows for one class name'
grep -F 'differ, and a schema-1 capture does not say which definition each is' "$T/report" >/dev/null || fail 'differing schema-1 witness rows are not refused'
# spec: src/objc/classify.c header (the coverage gate) -- an artifact linking an image the API map does not cover (a
#       private framework, or a unit coverage.tsv excludes) gets no verdict from the map: each such finding is
#       unresolved naming the image, which uncovered_units lists; a selector or receiver the reader left open keeps its
#       reason. Without the uncovered link the same code keeps today's verdicts. A weak link gates as a strong one
#       does. Findings pair in order, their addresses aside: the extra load command moves code.
mkdir -p "$T/stub"
TAB=$(printf '\t')
printf 'int mg_stub;\n' >"$T/stub/s.c"
PRIV=/System/Library/PrivateFrameworks/Fixture.framework/Fixture
GLUE=/System/Library/Frameworks/DVComponentGlue.framework/Versions/A/DVComponentGlue
fxcc -dynamiclib -install_name "$PRIV" "$T/stub/s.c" -o "$T/stub/Fixture"
fxcc -dynamiclib -install_name "$GLUE" "$T/stub/s.c" -o "$T/stub/DVComponentGlue"
for g in Fixture DVComponentGlue; do
  fxcc "$FX/classify.c" -o "$T/root/bin/gate-$g" -Wl,-needed_framework,AppKit -lobjc -Wl,-U,_objc_alloc -Wl,-U,_fixture_use \
    -Wl,-needed_library,"$T/stub/$g"
done
# platform: the linker keeps a weak library only when a symbol binds to it, so a weak reference to the stub's is added.
printf 'extern int mg_stub __attribute__((weak_import));\nint *mg_stub_use(void) { return &mg_stub; }\n' >"$T/stub/use.c"
fxcc "$FX/classify.c" "$T/stub/use.c" -o "$T/root/bin/gate-FixtureWeak" -Wl,-needed_framework,AppKit -lobjc -Wl,-U,_objc_alloc \
  -Wl,-U,_fixture_use -Wl,-weak_library,"$T/stub/Fixture"
"$OTOOL" -l "$T/root/bin/gate-FixtureWeak" | grep -A2 LC_LOAD_WEAK_DYLIB | grep -F "$PRIV" >/dev/null || fail 'gate-FixtureWeak does not weak-link Fixture'
# spec: src/objc/main.c header -- findings FILE: function, selector, verdict and proof of each finding, in order.
findings() { sed -n 's/.*"function": "\([^"]*\)".*"selector": "\([^"]*\)".*"verdict": "\([^"]*\)", "proof": "\(.*\)"},*$/\1|\2|\3|\4/p' "$1"; }
analyze "$C" inventory; exit_is 0 'the classify fixture, every link covered'
cp "$T/report" "$T/gate-base"
grep -F '"uncovered_units": []' "$T/gate-base" >/dev/null || fail 'gate: a covered artifact lists uncovered units'
findings "$T/gate-base" >"$T/gate-base.f"
[ "$(cut -d'|' -f3 "$T/gate-base.f" | sort -u | tr '\n' ' ')" = 'floor-supported unresolved unsupported ' ] ||
  fail "gate: no positive control (the covered verdicts): $(cut -d'|' -f3 "$T/gate-base.f" | sort | uniq -c | tr '\n' ' ')"
for g in Fixture:$PRIV FixtureWeak:$PRIV DVComponentGlue:$GLUE; do
  img=${g#*:}
  analyze "$T/root/bin/gate-${g%%:*}" inventory; exit_is 0 "gate: ${g%%:*}"
  grep -F "\"uncovered_units\": [\"$img\"]" "$T/report" >/dev/null ||
    fail "gate: ${g%%:*}: uncovered_units is $(grep -o '"uncovered_units": [^]]*]' "$T/report")"
  findings "$T/report" >"$T/gate.f"
  [ "$(wc -l <"$T/gate.f")" = "$(wc -l <"$T/gate-base.f")" ] || fail "gate: ${g%%:*}: not the covered artifact's findings"
  paste -d'\n' "$T/gate-base.f" "$T/gate.f" | awk -v why="reaches $img, which the API map does not cover" '
    NR % 2 { split($0, b, "|"); base = $0; next }
    { split($0, f, "|")
      if (f[1] != b[1] || f[2] != b[2]) { print "finding " NR / 2 " is " f[1] " " f[2] ", not " b[1] " " b[2]; next }
      open = b[4] ~ /^(receiver not closed|selector not recovered): /
      same = $0; gsub(/0x[0-9a-f]+/, "ADDR", same); gsub(/0x[0-9a-f]+/, "ADDR", base)
      if (open && same != base) print f[1] " " f[2] ": the reader left it open, but it became " f[3] ": " f[4]
      if (!open && (f[3] != "unresolved" || f[4] != why)) print f[1] " " f[2] ": " b[3] " became " f[3] ": " f[4]
      gated += !open; kept += open }
    END { if (gated < 60 || kept < 2) print "no positive control: " gated " gated, " kept " left open" }' >"$T/gate.bad"
  [ ! -s "$T/gate.bad" ] || fail "gate: ${g%%:*}: $(head -5 "$T/gate.bad")"
done
# spec: src/objc/report.h objc_image_covered -- an image the floor capture recorded is covered though it is no unit:
#       its runtime contribution is measured. libicucore is captured and is no unit; it gates nothing.
fxcc "$FX/classify.c" -o "$T/root/bin/gate-icu" -Wl,-needed_framework,AppKit -lobjc -Wl,-U,_objc_alloc -Wl,-U,_fixture_use \
  -Wl,-needed_library,/usr/lib/libicucore.A.dylib
"$OTOOL" -L "$T/root/bin/gate-icu" | grep -F /usr/lib/libicucore.A.dylib >/dev/null || fail 'gate-icu does not load libicucore'
grep -F "image${TAB}libicucore.A.dylib${TAB}-${TAB}/usr/lib/libicucore.A.dylib${TAB}" "$REF/floor-runtime.tsv" >/dev/null &&
  ! grep -F "${TAB}usr/lib/libicucore.A.dylib${TAB}" "$REF/coverage.tsv" >/dev/null || fail 'gate-icu: libicucore is no longer a captured non-unit'
analyze "$T/root/bin/gate-icu" inventory; exit_is 0 'gate: a captured non-unit'
grep -F '"uncovered_units": []' "$T/report" >/dev/null || fail "gate: a captured non-unit is uncovered: $(grep -o '"uncovered_units": [^]]*]' "$T/report")"
findings "$T/report" | sed 's/0x[0-9a-f]*/ADDR/g' >"$T/gate.f"
sed 's/0x[0-9a-f]*/ADDR/g' "$T/gate-base.f" | cmp -s - "$T/gate.f" || fail 'gate: a captured non-unit changed verdicts'
# spec: src/objc/report.h objc_image_covered -- a floor unit's own image that the capture never recorded gates, though
#       the unit is parsed and covered: JavaVM (no Java runtime on a stock floor), RubyCocoa (its libruby fails the
#       capture's signature check) and the 32-bit-only QuickTime. Stubs stand at the last two's install names.
RUBYCOCOA=/System/Library/Frameworks/RubyCocoa.framework/Versions/A/RubyCocoa
QUICKTIME=/System/Library/Frameworks/QuickTime.framework/Versions/A/QuickTime
JAVAVM=/System/Library/Frameworks/JavaVM.framework/Versions/A/JavaVM
fxcc -dynamiclib -install_name "$RUBYCOCOA" "$T/stub/s.c" -o "$T/stub/RubyCocoa"
fxcc -dynamiclib -install_name "$QUICKTIME" "$T/stub/s.c" -o "$T/stub/QuickTime"
for u in "$RUBYCOCOA" "$QUICKTIME" "$JAVAVM"; do
  unit=${u#/}; unit=${unit%%.framework/*}.framework
  awk -F '\t' -v u="$unit" '$1 == "floor" && $2 == u && $4 == "reached" {f = 1} END {exit !f}' "$REF/coverage.tsv" &&
    ! grep -F "${TAB}${u}${TAB}" "$REF/floor-runtime.tsv" >/dev/null ||
    fail "gate-floor-uncaptured: $u is no longer an uncaptured floor unit image"
done
for g in RubyCocoa:"-Wl,-needed_library,$T/stub/RubyCocoa":$RUBYCOCOA QuickTime:"-Wl,-needed_library,$T/stub/QuickTime":$QUICKTIME \
  JavaVM:-Wl,-needed_framework,JavaVM:$JAVAVM; do
  nm=${g%%:*} rest=${g#*:}; lk=${rest%%:*} img=${rest#*:}
  fxcc "$FX/classify.c" -o "$T/root/bin/gate-uncaptured-$nm" -Wl,-needed_framework,AppKit -lobjc -Wl,-U,_objc_alloc -Wl,-U,_fixture_use "$lk"
  "$OTOOL" -L "$T/root/bin/gate-uncaptured-$nm" | grep -F "$img" >/dev/null || fail "gate-uncaptured-$nm does not load $img"
  analyze "$T/root/bin/gate-uncaptured-$nm" inventory; exit_is 0 "gate: an uncaptured floor unit ($nm)"
  grep -F "\"uncovered_units\": [\"$img\"]" "$T/report" >/dev/null ||
    fail "gate: an uncaptured floor unit ($nm) is covered: $(grep -o '"uncovered_units": [^]]*]' "$T/report")"
  want _class_method sharedWorkspace unresolved "reaches $img, which the API map does not cover"
done
# spec: src/objc/report.h objc_image_covered -- a unit-excluded unit's image stays gated even when the capture records
#       it and a covered image depends on it (no such image is in the committed capture; this set adds one).
copy_refs "$T/glue"
{ head -1 "$REF/floor-runtime.tsv"
  { tail -n +2 "$REF/floor-runtime.tsv"
    printf 'image\tDVComponentGlue\t-\t%s\t00000000-0000-0000-0000-0000000000C3\tloaded\tanchor-apple\n' "$GLUE"
    printf 'image-dep\tAppKit\t-\t%s\tload\t-\t-\n' "$GLUE"; } | LC_ALL=C sort -u
} >"$T/glue/floor-runtime.tsv"
rehash "$T/glue" floor-runtime.tsv
REFS="$T/glue"; analyze "$T/root/bin/gate-DVComponentGlue" inventory; REFS=
exit_is 0 'gate: a captured excluded unit'
grep -F "\"uncovered_units\": [\"$GLUE\"]" "$T/report" >/dev/null || fail 'gate: a captured excluded unit is covered'
# spec: src/objc/classify.c verdict_of -- a list of uncovered images too long for a proof is counted there, never cut:
#       uncovered_units holds every one.
set --
for i in 01 02 03 04 05 06 07 08 09 10 11 12; do
  fw=FixtureWithAVeryLongNameThatPadsTheInstallNameWellBeyondTheUsualLengthOfAFrameworkPath$i
  fxcc -dynamiclib -install_name "/System/Library/PrivateFrameworks/$fw.framework/Versions/A/$fw" "$T/stub/s.c" -o "$T/stub/$fw"
  set -- "$@" -Wl,-needed_library,"$T/stub/$fw"
done
fxcc "$FX/classify.c" -o "$T/root/bin/gate-many" -Wl,-needed_framework,AppKit -lobjc -Wl,-U,_objc_alloc -Wl,-U,_fixture_use "$@"
analyze "$T/root/bin/gate-many" inventory; exit_is 0 'gate: twelve uncovered images'
[ "$(grep -o '"uncovered_units": \[[^]]*\]' "$T/report" | grep -o 'FixtureWithAVeryLong[A-Za-z]*[0-9]*.framework' | sort -u | wc -l | tr -d ' ')" = 12 ] ||
  fail 'gate: uncovered_units does not hold all twelve images'
want _class_method sharedWorkspace unresolved 'reaches 12 images the API map does not cover, as uncovered_units lists'
# spec: src/objc/main.c header -- uncovered_units is null when classification never ran (here the artifact loads an
#       @rpath image that is not shipped, so it cannot be measured), not an empty list it did not measure.
fxcc -dynamiclib -install_name @rpath/libmgnowhere.dylib "$T/stub/s.c" -o "$T/stub/libmgnowhere.dylib"
fxcc "$FX/classify.c" -o "$T/root/bin/gate-unshipped" -Wl,-needed_framework,AppKit -lobjc -Wl,-U,_objc_alloc -Wl,-U,_fixture_use \
  -Wl,-needed_library,"$T/stub/libmgnowhere.dylib"
analyze "$T/root/bin/gate-unshipped" inventory; exit_is 4 'gate: an unshipped @rpath image'
grep -F '"uncovered_units": null' "$T/report" >/dev/null || fail "gate: unmeasured uncovered_units is $(grep -o '"uncovered_units": [^,]*' "$T/report")"
# spec: src/objc/main.c manifest_from -- coverage.tsv is a required reference file: a set without it is refused.
copy_refs "$T/nocov"; rm "$T/nocov/coverage.tsv"
grep -v '"name": "coverage.tsv"' "$REF/manifest.json" >"$T/nocov/manifest.json"
cmp -s "$REF/manifest.json" "$T/nocov/manifest.json" && fail 'nocov: the manifest still lists coverage.tsv'
REFS="$T/nocov"; analyze "$C" inventory; REFS=
exit_is 4 'a reference set without coverage.tsv'; error_is incomplete-reference 'a reference set without coverage.tsv'
grep -F 'lacks coverage.tsv' "$T/report" >/dev/null || fail 'a reference set without coverage.tsv is not named'
analyze "$T/root/bin/gate-Fixture" strict; exit_is 1 'gate: strict blocks the gated findings'
grep -F "objc-compat: blocking: " "$T/err" | grep -F "unresolved: reaches $PRIV, which the API map does not cover" >/dev/null ||
  fail 'gate: strict names no gated finding'
# spec: src/objc/report.h objc_floor_class_bound -- a class reference binds a library (two-level namespace), and dyld
#       resolves it there or in what that library re-exports: a floor definition anywhere else is not the class it
#       names. On a stock floor AddressBook defines a private CNContact, while the newer SDK puts CNContact in
#       Contacts.framework (10.11), absent from the floor. Bound to Contacts, +new on it, or on an artifact class whose
#       superclass reference binds Contacts, is not floor-supported. Bound to AddressBook, which exports it on the
#       floor, and bound to Cocoa, which re-exports AppKit's NSWorkspace, it is credited. objc_getClass("CNContact")
#       looks it up by name, and the runtime finds AddressBook's class: floor-supported through NSObject, as before.
CONTACTS=/System/Library/Frameworks/Contacts.framework/Versions/A/Contacts
printf '#import <Foundation/Foundation.h>\n@interface CNContact : NSObject\n@end\n@implementation CNContact\n@end\n' >"$T/cn.m"
cat >"$T/bound.m" <<'EOF'
#import <Foundation/Foundation.h>
#import <objc/runtime.h>
@interface CNContact : NSObject
@end
@interface ABAddressBook : NSObject
+ (id)sharedAddressBook;
@end
@interface NSWorkspace : NSObject
+ (id)sharedWorkspace;
@end
@interface MGContactSub : CNContact
@end
@implementation MGContactSub
@end
id bound_contact(void) { return [CNContact new]; }
id bound_true(void) { return [ABAddressBook sharedAddressBook]; }
id by_name(void) { return [(Class)objc_getClass("CNContact") new]; }
id sub_of_bound(void) { return [MGContactSub new]; }
int main(void) { return 0; }
EOF
printf '#import <Foundation/Foundation.h>\n@interface NSWorkspace : NSObject\n+ (id)sharedWorkspace;\n@end\nid umbrella(void) { return [NSWorkspace sharedWorkspace]; }\nint main(void) { return 0; }\n' >"$T/umbrella.m"
fxcc -dynamiclib -install_name "$CONTACTS" "$T/cn.m" -framework Foundation -o "$T/stub/Contacts"
# platform: the 10.9 SDK's AddressBook exports _OBJC_CLASS_$_CNContact too, so the linker binds the first library
#           listed that has it; -no_implicit_dylibs keeps a symbol Cocoa re-exports bound to Cocoa.
fxcc "$T/bound.m" -o "$T/root/bin/bound-contacts" -Wl,-weak_library,"$T/stub/Contacts" -Wl,-needed_framework,AddressBook -lobjc
fxcc "$T/bound.m" -o "$T/root/bin/bound-ab" -Wl,-needed_framework,AddressBook -lobjc
fxcc "$T/umbrella.m" -o "$T/root/bin/bound-cocoa" -Wl,-needed_framework,Cocoa -Wl,-no_implicit_dylibs -lobjc
: "${DRYDOCK_MACHO_REWRITE:?names the built drydock-macho-rewrite (CTest sets it)}"
binds() { "$DRYDOCK_MACHO_REWRITE" imports "$1" | awk -F '\t' -v s="$2" '$5 == s {print $4}' | sort -u; }
[ "$(binds "$T/root/bin/bound-contacts" '_OBJC_CLASS_$_CNContact')" = "$CONTACTS" ] &&
  [ "$(binds "$T/root/bin/bound-ab" '_OBJC_CLASS_$_CNContact')" = /System/Library/Frameworks/AddressBook.framework/Versions/A/AddressBook ] &&
  [ "$(binds "$T/root/bin/bound-cocoa" '_OBJC_CLASS_$_NSWorkspace')" = /System/Library/Frameworks/Cocoa.framework/Versions/A/Cocoa ] ||
  fail 'bound: a fixture does not bind the library it was linked for'
awk -F '\t' '$1 == "class" && $2 == "CNContact" {print $6}' "$REF/floor-runtime.tsv" | grep -Fx AddressBook >/dev/null &&
  grep -F "image-dep${TAB}Cocoa${TAB}-${TAB}/System/Library/Frameworks/AppKit.framework/Versions/C/AppKit${TAB}reexport${TAB}" "$REF/floor-runtime.tsv" >/dev/null ||
  fail 'bound: no positive control (AddressBook'"'"'s CNContact, Cocoa'"'"'s reexport of AppKit)'
analyze "$T/root/bin/bound-contacts" inventory; exit_is 0 'bound: CNContact bound to Contacts'
grep -F '"uncovered_units": []' "$T/report" >/dev/null || fail "bound: the Contacts fixture is gated: $(grep -o '"uncovered_units": [^]]*]' "$T/report")"
want _bound_contact new unsupported "class CNContact is not on the floor: the newer SDK declares it introduced 10.11; the floor's CNContact is AddressBook's, which that reference does not reach"
want _sub_of_bound new unresolved "MGContactSub's superclass chain leaves the artifact at CNContact, whose reference binds $CONTACTS"
want _bound_true sharedAddressBook floor-supported 'floor runtime: +ABAddressBook sharedAddressBook in AddressBook'
want _by_name new floor-supported 'floor runtime: +NSObject new in libobjc.A.dylib'
analyze "$T/root/bin/bound-ab" inventory; exit_is 0 'bound: CNContact bound to AddressBook'
want _bound_contact new floor-supported 'floor runtime: +NSObject new in libobjc.A.dylib'
want _sub_of_bound new floor-supported 'inherited from floor +NSObject by application class MGContactSub'
analyze "$T/root/bin/bound-cocoa" inventory; exit_is 0 'bound: NSWorkspace bound to Cocoa'
want _umbrella sharedWorkspace floor-supported 'floor runtime: +NSWorkspace sharedWorkspace in AppKit'
# spec: src/objc/reference.c objc_floor_class_bound -- a reference bound to a library that only loads the definition's
#       image (AppKit loads CoreData, whose NSManagedObject it does not re-export as a library) may reach it through a
#       per-symbol re-export the capture does not record: unresolved. The one such re-export the floor has
#       (CoreFoundation's NSObject, from libobjc) is credited: _app_cases above binds NSObject to CoreFoundation.
APPKIT=/System/Library/Frameworks/AppKit.framework/Versions/C/AppKit
printf '#import <objc/NSObject.h>\n@interface NSManagedObject : NSObject\n@end\n@implementation NSManagedObject\n@end\n' >"$T/fakemo.m"
fxcc -dynamiclib -install_name "$APPKIT" "$T/fakemo.m" -lobjc -o "$T/stub/AppKit"
printf '#import <Foundation/Foundation.h>\n@interface NSManagedObject : NSObject\n@end\nid loadonly(void) { return [NSManagedObject new]; }\nint main(void) { return 0; }\n' >"$T/loadonly.m"
fxcc "$T/loadonly.m" -o "$T/root/bin/bound-loadonly" -Wl,-needed_library,"$T/stub/AppKit" -framework Foundation -lobjc
[ "$(binds "$T/root/bin/bound-loadonly" '_OBJC_CLASS_$_NSManagedObject')" = "$APPKIT" ] || fail 'bound-loadonly: NSManagedObject does not bind AppKit'
[ "$(binds "$T/root/bin/app" '_OBJC_CLASS_$_NSObject')" = /System/Library/Frameworks/CoreFoundation.framework/Versions/A/CoreFoundation ] ||
  fail "bound: app's NSObject does not bind CoreFoundation: $(binds "$T/root/bin/app" '_OBJC_CLASS_$_NSObject')"
analyze "$T/root/bin/bound-loadonly" inventory
want _loadonly new unresolved "the reference to NSManagedObject binds $APPKIT, which loads CoreData, the floor's NSManagedObject, but does not re-export it as a library: whether it re-exports the class alone is not measured"
# spec: src/objc/macho-reader.c bind_cb -- a bind stream's special ordinals keep their meaning: a -bundle_loader bundle's
#       reference to a class its host exports binds the main executable, never a floor definition of that name
#       (Foundation's private NSPlaceholderString here). A -flat_namespace reference finds only an exported symbol, which
#       the capture does not record, so it names no floor class.
printf '#import <Foundation/Foundation.h>\n@interface NSPlaceholderString : NSObject\n@end\n@implementation NSPlaceholderString\n@end\nint main(void) { return 0; }\n' >"$T/host.m"
fxcc "$T/host.m" -framework Foundation -o "$T/host"
printf '#import <Foundation/Foundation.h>\n@interface NSPlaceholderString : NSObject\n@end\nid hosted(void) { return [NSPlaceholderString new]; }\n' >"$T/plugin.m"
fxcc -bundle "$T/plugin.m" -Wl,-bundle_loader,"$T/host" -Wl,-needed_framework,Foundation -o "$T/root/bin/bound-plugin"
printf '#import <Foundation/Foundation.h>\nid flat(void) { return [NSString string]; }\nint main(void) { return flat() != nil; }\n' >"$T/flat.m"
fxcc "$T/flat.m" -Wl,-flat_namespace -framework Foundation -o "$T/root/bin/bound-flat"
special() { "$DRYDOCK_MACHO_REWRITE" imports "$1" | awk -F '\t' -v s="$2" '$5 == s {print $2}' | sort -u; }
[ "$(special "$T/root/bin/bound-plugin" '_OBJC_CLASS_$_NSPlaceholderString')" = exe ] &&
  [ "$(special "$T/root/bin/bound-flat" '_OBJC_CLASS_$_NSString')" = flat ] &&
  awk -F '\t' '$1 == "class" && $2 == "NSPlaceholderString" {print $6}' "$REF/floor-runtime.tsv" | grep -Fx Foundation >/dev/null ||
  fail 'bound: the special-ordinal fixtures do not bind the main executable and a flat lookup, or Foundation lost NSPlaceholderString'
: "${DRYDOCK_OBJC_READER_DRIVER:?names the built objc-reader-driver (CTest sets it)}"
classref_lib() {
  va=$("$OTOOL" -l "$1" | awk '/sectname __objc_classrefs/ {f = 1} f && $1 == "addr" {print $2; exit}')
  "$DRYDOCK_OBJC_READER_DRIVER" --bound-lib "$1" "$va"
}
[ "$(classref_lib "$T/root/bin/bound-plugin")" = '(the main executable)' ] ||
  fail "bound-plugin: the class reference's bind reads '$(classref_lib "$T/root/bin/bound-plugin")'"
[ "$(classref_lib "$T/root/bin/bound-flat")" = '(flat lookup)' ] ||
  fail "bound-flat: the class reference's bind reads '$(classref_lib "$T/root/bin/bound-flat")'"
# platform: mkbindstream needs <mach-o/loader.h>, so the weak-lookup fixture is built on a Mac; Linux skips only it.
if [ "$(uname -s)" = Darwin ]; then
  "$HOST_CC" -O2 -o "$T/mkbindstream" "$ROOT/tests/mkbindstream.c" || fail 'bound-weaklookup: could not build mkbindstream'
  cr_idx=$("$OTOOL" -l "$T/root/bin/bound-flat" | awk '/^ *cmd LC_SEGMENT/ {i++} /sectname __objc_classrefs/ {print i - 1; exit}')
  cr_va=$("$OTOOL" -l "$T/root/bin/bound-flat" | awk '/sectname __objc_classrefs/ {f = 1} f && $1 == "addr" {print $2; exit}')
  cr_base=$("$OTOOL" -l "$T/root/bin/bound-flat" | awk '/^ *cmd LC_SEGMENT/ {i++} i == '"$((cr_idx + 1))"' && $1 == "vmaddr" {print $2; exit}')
  cr_off=$(printf '%x' $((cr_va - cr_base)))
  "$T/mkbindstream" set "$T/root/bin/bound-flat" "$T/root/bin/bound-weaklookup" bind special:-3 sym:'_OBJC_CLASS_$_NSString' type:1 "seg:$cr_idx:$cr_off" do done &&
    chmod 755 "$T/root/bin/bound-weaklookup" || fail 'bound-weaklookup: could not rebind the class reference'
  [ "$(special "$T/root/bin/bound-weaklookup" '_OBJC_CLASS_$_NSString')" = unknown ] ||
    fail "bound-weaklookup: the weak-lookup ordinal prints '$(special "$T/root/bin/bound-weaklookup" '_OBJC_CLASS_$_NSString')', not unknown"
  [ "$(classref_lib "$T/root/bin/bound-weaklookup")" = '(no library)' ] ||
    fail "bound-weaklookup: the class reference's bind reads '$(classref_lib "$T/root/bin/bound-weaklookup")', not (no library)"
  analyze "$T/root/bin/bound-weaklookup" inventory; exit_is 0 'bound: a weak-lookup class reference'
  want _flat string unresolved
else
  echo "SKIP bound-weaklookup: mkbindstream builds only on a Mac"
fi
analyze "$T/root/bin/bound-plugin" inventory; exit_is 0 'bound: a bundle binding its host'"'"'s class'
want _hosted new unresolved "the floor's NSPlaceholderString is Foundation's, which that reference does not reach"
analyze "$T/root/bin/bound-flat" inventory; exit_is 0 'bound: a flat-namespace reference'
want _flat string unresolved "the reference is a flat lookup, which finds only an exported symbol, and whether the floor's NSString (Foundation's) is exported is not measured"
CF=/System/Library/Frameworks/CoreFoundation.framework/Versions/A/CoreFoundation
# platform: guarded macOS-only call -- the per-symbol re-export table is measured from the floor's export tries, on 10.9
if [ "$(uname -s)" = Darwin ] && [ "$(sw_vers -productVersion 2>/dev/null | cut -d. -f1-2)" = 10.9 ]; then
  for img in $(awk -F '\t' '$1 == "image" && $4 ~ /^\// {print $4}' "$REF/floor-runtime.tsv"); do
    [ -f "$img" ] && "$NM" -m "$img" 2>/dev/null | sed -n "s|.*(indirect) external _OBJC_CLASS_\\\$_\\([A-Za-z0-9_]*\\) (for .*)\$|$img \\1|p"
  done >"$T/indirect"
  [ "$(cat "$T/indirect")" = "$CF NSObject" ] || fail "bound: the floor's per-symbol class re-exports changed: $(cat "$T/indirect")"
fi
# spec: src/objc/report.h objc_floor_class -- the only by-name lookup of a floor class: the name index (rt_class) is read
#       by name only in reference.c's defs_of, which only objc_floor_class calls, and runtime_row's own duplicate check;
#       the method rows only through objc_rt_method and objc_rt_method_anywhere, which take a resolved definition, and
#       objc_rt_method_beside, which names what an overlay's method collides with and never credits, and while loading
#       (runtime_row, note_collision); the tables are touched only in the functions pinned below; the old accessors are gone.
srcs() { ls "$ROOT"/src/objc/*.c "$ROOT"/src/objc/*.h; }
# spec: src/objc -- fns RE: FILE:FUNCTION (- at file scope) for each code line of src/objc matching the awk regex RE, comment
#       lines aside; a function starts at a column-0 line with "(" and no ";", and its body ends at a column-0 "}".
fns() {
  srcs | xargs awk -v re="$1" '
    FNR == 1 { fn = ""; pend = "" }
    fn == "" && /^[A-Za-z_][^;]*\(/ && !/^(typedef|struct|enum|#)/ { t = $0; sub(/\(.*/, "", t); n = split(t, w, /[ *]+/); pend = w[n] }
    fn == "" && pend != "" && /\{[ \t]*$/ { fn = pend; pend = "" }
    fn == "" && /;[ \t]*$/ { pend = "" }
    !/^[ \t]*(\/\*|\*( |\/|$))/ && $0 ~ re { f = FILENAME; sub(/.*\/src\/objc\//, "", f); print f ":" (fn == "" ? "-" : fn) }
    /^}/ { fn = ""; pend = "" }' | sort -u | tr '\n' ' '
}
[ "$(fns 'objc_map_get[(]a->rt_method, key[)]')" = 'reference.c:note_collision reference.c:objc_rt_method reference.c:objc_rt_method_anywhere reference.c:objc_rt_method_beside reference.c:runtime_row ' ] ||
  fail "floor lookup sweep: no positive control (the method rows' reads): $(fns 'objc_map_get[(]a->rt_method, key[)]')"
[ "$(fns 'return name && a->rt_class [?] objc_map_get[(]a->rt_class, name[)]')" = 'reference.c:defs_of ' ] ||
  fail 'floor lookup sweep: no positive control (defs_of'"'"'s read of the name index)'
[ "$(fns 'objc_map_get[(][^)]*rt_class[,)]')" = 'reference.c:defs_of reference.c:runtime_row ' ] ||
  fail "floor lookup sweep: the name index is read by name in $(fns 'objc_map_get[(][^)]*rt_class[,)]')"
[ "$(fns 'defs_of[(]')" = 'reference.c:defs_of reference.c:objc_floor_class ' ] ||
  fail "floor lookup sweep: defs_of is called in $(fns 'defs_of[(]')"
# spec: src/objc/reference.c -- the functions that touch the class table, its index and the method rows: loading them,
#       freeing them (report.c), the one lookup and its index walk, the witness checks, an overlay's exceptions, and the three
#       method reads.
tables=$(fns 'rt_classes|->rt_class([^a-z_]|$)|->rt_method([^a-z_]|$)|rt_method_shadowed')
[ "$tables" = 'reference.c:defs_of reference.c:next_def reference.c:note_collision reference.c:objc_floor_class_at reference.c:objc_load_reference_set reference.c:objc_rt_method reference.c:objc_rt_method_anywhere reference.c:objc_rt_method_beside reference.c:overlay_exceptions reference.c:runtime_checks reference.c:runtime_row reference.c:witness_exceptions report.c:destroy_pipeline report.h:- ' ] ||
  fail "floor lookup sweep: the floor tables are touched in $tables"
# spec: src/objc/report.h objc_rt_collision -- an overlay's method several images define: whoever takes a missing objc_rt_method
#       for absence asks this too.
[ "$(fns 'objc_rt_collision[(]')" = 'classify.c:floor_resolves classify.c:floor_subclass_with provider.c:floor_answers reference.c:objc_rt_collision report.h:- ' ] ||
  fail "floor lookup sweep: the collisions are asked in $(fns 'objc_rt_collision[(]')"
# spec: src/objc/report.h objc_image_covered, objc_floor_sdk_conforms, objc_floor_protocol_requires -- the coverage map, its floor
#       units and the floor SDK's conformance and protocol-inherits rows are read only through these three accessors, loaded by
#       load_sdk, load_coverage, note_unit_image (each unit's own image) and objc_load_declarations, freed in report.c; the
#       gate asks objc_image_covered alone, from measure_uncovered. A send to an id<P> alone rests on the other two.
side=$(fns 'fl_conforms|fl_inherits|->coverage([^a-z_]|$)|->unit_images|->floor_units')
[ "$side" = 'reference.c:load_coverage reference.c:load_sdk reference.c:note_unit_image reference.c:objc_floor_protocol_requires reference.c:objc_floor_sdk_conforms reference.c:objc_image_covered reference.c:objc_load_declarations report.c:destroy_pipeline report.h:- ' ] ||
  fail "coverage sweep: the coverage map or floor conformances are touched in $side"
[ "$(fns 'objc_image_covered[(]|objc_floor_sdk_conforms[(]|objc_floor_protocol_requires[(]')" = 'classify.c:adopts_only_later classify.c:measure_uncovered own-source.c:protocol_requires reference.c:objc_floor_protocol_requires reference.c:objc_floor_sdk_conforms reference.c:objc_image_covered report.h:- ' ] ||
  fail "coverage sweep: the accessors are called in $(fns 'objc_image_covered[(]|objc_floor_sdk_conforms[(]|objc_floor_protocol_requires[(]')"
# spec: src/objc/reference.c objc_floor_class_at -- a walk over the table never selects a class by name. Allowed:
#       floor_subclass_with, whose strcmp(c->name, cls) only skips cls itself among the subclasses it looks for.
walks=$(fns 'objc_floor_class_at[(]' | tr ' ' '\n' | grep -v '^reference.c:objc_floor_class_at$' | sort)
printf '%s\n' "$walks" | grep -Fx 'classify.c:witness_universal' >/dev/null || fail "floor lookup sweep: no positive control (the table walks): $walks"
named=$(fns 'strcmp[(][^;]*->name|->name *[!=]=|[!=]= *[A-Za-z_][A-Za-z0-9_]*->name' | tr ' ' '\n' | grep . | sort)
by_name=$(printf '%s\n' "$named" | while IFS= read -r f; do printf '%s\n' "$walks" | grep -Fx -- "$f" || :; done)
[ "$(printf '%s\n' "$by_name" | grep -v '^classify.c:floor_subclass_with$' | grep -c .)" = 0 ] || fail "floor lookup sweep: a table walk compares names in $by_name"
printf '%s\n' "$by_name" | grep -Fx 'classify.c:floor_subclass_with' >/dev/null || fail 'floor lookup sweep: no positive control (floor_subclass_with'"'"'s name test)'
! srcs | xargs grep -nE 'objc_rt_class(_defs|_captured)?\(|app_floor_collision' >/dev/null || fail 'floor lookup sweep: an old by-name accessor is back'
# spec: src/objc/report.h objc_rt_method -- a method lookup answers only for its definition's ONE, and the closure-aside
#       one never for a name the artifact defines too: each re-checks its own definition's status.
[ "$(fns 'if [(]objc_floor_class[(]a, c->name, &q[)] != OBJC_FLOOR_ONE[)] return NULL;')" = 'reference.c:objc_rt_method ' ] ||
  fail 'floor lookup sweep: objc_rt_method no longer requires its definition'"'"'s ONE'
[ "$(fns 'if [(]objc_floor_class[(]a, c->name, &q[)] == OBJC_FLOOR_COLLIDES[)] return NULL;')" = 'reference.c:objc_rt_method_anywhere ' ] ||
  fail 'floor lookup sweep: objc_rt_method_anywhere no longer refuses a collision'
# spec: src/objc/report.h objc_floor_class_bound -- a bound class reference is narrowed where one enters the floor from
#       the artifact: a send's receiver (its verdict, a provider's claim on it, and its comparison with the own source), and the
#       superclass edge out of an artifact class (the verdict's chain, the floor ancestor providers use, R1's class roots, and
#       that comparison); or from an overlay
#       image (a superclass or category target, and a class symbol that hides the floor's). It only narrows
#       objc_floor_class's answer.
[ "$(fns 'objc_floor_class_bound[(]')" = 'classify.c:measure_class_roots classify.c:measured_verdict classify.c:objc_floor_ancestor overlay.c:floor_class_behind overlay.c:supplied own-source.c:ancestry provider.c:objc_provide_findings reference.c:objc_floor_class_bound report.h:- ' ] ||
  fail "bound lookup sweep: objc_floor_class_bound is called in $(fns 'objc_floor_class_bound[(]')"
[ "$(fns 'ObjcFloorStatus st = objc_floor_class[(]a, name, q[)];')" = 'reference.c:objc_floor_class_bound ' ] ||
  fail 'bound lookup sweep: objc_floor_class_bound no longer starts from objc_floor_class'
# spec: src/objc/classify.c cluster_witness -- the cluster probes are read only there (loaded by objc_add_probe from
#       main.c's clusters_from, freed in report.c), and a below entry credits only through its owner's ONE and a
#       method row in the closure.
[ "$(fns 'a->probes|n_probes|below_owner')" = 'classify.c:cluster_witness main.c:clusters_from reference.c:objc_add_probe report.c:destroy_pipeline report.h:- ' ] ||
  fail "probe sweep: the cluster probes are touched in $(fns 'a->probes|n_probes|below_owner')"
[ "$(fns 'objc_floor_class[(]a, q->below_owner[[]b[]], &oq[)] != OBJC_FLOOR_ONE')" = 'classify.c:cluster_witness ' ] &&
  [ "$(fns '!objc_rt_method[(]a, oq[.]one, "-", s->selector[)]')" = 'classify.c:cluster_witness ' ] ||
  fail 'probe sweep: cluster_witness no longer requires its owner'"'"'s ONE and a method row in the closure'
# spec: src/objc/binding.c super_target -- a super send in a method of a class the artifact defines starts at that
#       class's superclass ("+" for a metaclass slot), its chain the artifact's own classes and then the floor.
fxcc -fno-objc-arc -S "$FX/super-sends.m" -o "$T/super-sends.s"
super_app() {  # super_app OUT AWK-EDIT EXTRA-ASM: super-sends.m's assembly, edited, linked to $T/root/bin/OUT
  awk "$2" "$T/super-sends.s" > "$T/$1.s"; printf '%s' "$3" >> "$T/$1.s"
  fxcc -c "$T/$1.s" -o "$T/$1.o" && fxcc "$T/$1.o" -o "$T/root/bin/$1" -framework Foundation -lobjc || fail "super_app $1: build"
}
super_app super '{print}' ''
analyze "$T/root/bin/super" strict
want '-\[SuperChild init\]' init floor-supported 'super of -SuperChild (superrefs'
want '-\[SuperChild dealloc\]' dealloc floor-supported 'super of -SuperChild'
want '+\[SuperChild alloc\]' alloc floor-supported 'super of +SuperChild'
want '-\[SuperChild(SuperCat) description\]' description floor-supported 'super of -SuperChild'
grep -q 'super sends are not modelled' "$T/report" && fail 'limits still say super sends are not modelled'
grep -q 'a super send closes only when its objc_super names a reference slot of a class the artifact defines' "$T/report" ||
  fail 'limits lack the super-send rule'
grep -q 'a struct-returning send writes only its result, at most the largest every declaration and implementation of its selector returns in memory, as its encoding lays out' "$T/report" ||
  fail 'limits lack the struct-result rule'
# spec: src/objc/binding.c declared_result -- a declared result is found through the artifact's own superclasses;
#       an artifact class's own override, which declares nothing, stops the walk.
grep '"function": "_main"' "$T/report" | grep '"selector": "init"' | grep 'result of +\[SuperBase alloc\]' |
  grep -q 'declared id by NSObject, which clang types as the receiver.s class in the alloc family' || fail 'init on +[SuperBase alloc]: not closed through NSObject'
grep '"function": "_main"' "$T/report" | grep '"selector": "init"' | grep -q 'result of +\[SuperChild alloc\]: no declared signature' ||
  fail 'init on +[SuperChild alloc]: its own +alloc override should stop the walk'
# A super send reaches the artifact's own override first: SuperGrand's lands on SuperChild's -init.
want '-\[SuperGrand init\]' init floor-supported "implemented by the artifact's own -SuperChild"
# A superrefs slot of a class the artifact does not define leaves the send open.
super_app super-foreign '/^"-\[SuperChild init\]":/ {f=1} f && /[lL]_OBJC_CLASSLIST_SUP_REFS_\$_/ && !d {sub(/[lL]_OBJC_CLASSLIST_SUP_REFS_\$_[^(]*\(%rip\)/, "_fixture_foreign_sup(%rip)"); d=1} {print}' \
  "$(printf '\t.section __DATA,__objc_superrefs,regular,no_dead_strip\n\t.p2align 3\n_fixture_foreign_sup:\n\t.quad _OBJC_CLASS_$_NSString\n')"
grep -q _fixture_foreign_sup "$T/super-foreign.s" && grep -c _fixture_foreign_sup "$T/super-foreign.s" | grep -qx 2 || fail 'super-foreign: edit missed'
analyze "$T/root/bin/super-foreign" strict
want '-\[SuperChild init\]' init unresolved "super send: the enclosing method's class is not modelled"
# The class method's slot is the metaclass's; its class's instead makes the send an instance one.
super_app super-meta '/^"\+\[SuperChild alloc\]":/ {f=1} f && /[lL]_OBJC_CLASSLIST_SUP_REFS_\$_/ && !d {sub(/[lL]_OBJC_CLASSLIST_SUP_REFS_\$_[^(]*\(%rip\)/, "l_OBJC_CLASSLIST_SUP_REFS_$_(%rip)"); d=1} {print}' ''
analyze "$T/root/bin/super-meta" strict
grep '"function": "+\[SuperChild alloc\]"' "$T/report" | grep -q 'super of -SuperChild' || fail 'super-meta: the class slot did not make an instance send'

# spec: src/objc/method-self.c header -- self in a method of a class or category the artifact defines is that class or
#       a subclass's, when only its method list entry refers to it; the type only ever closes a send.
fxcc -fno-objc-arc -S "$FX/self-sends.m" -o "$T/self-sends.s"
self_app() {  # self_app OUT AWK-EDIT EXTRA-ASM
  awk "$2" "$T/self-sends.s" > "$T/$1.s"; printf '%s' "$3" >> "$T/$1.s"
  fxcc -c "$T/$1.s" -o "$T/$1.o" && fxcc "$T/$1.o" -o "$T/root/bin/$1" -framework Foundation -lobjc || fail "self_app $1: build"
}
self_app self '{print}' ''
analyze "$T/root/bin/self" strict
want '-\[SelfOwn go\]' mine floor-supported 'self of -[SelfOwn'
want '-\[SelfOwn go\]' description floor-supported 'self of -[SelfOwn'
want '+\[SelfOwn make\]' new floor-supported 'self of +[SelfOwn'
want '-\[NSString(SelfCat) selfLen\]' length floor-supported 'self of -[NSString'
# Only upgrades: a selector the class's chain lacks keeps its untyped verdict; so does SelfTwin's send of SelfOwn's.
want '-\[SelfOwn go\]' nowhere unresolved 'receiver is incoming argument 0'
want '-\[SelfTwin twin\]' mine unresolved 'receiver is incoming argument 0'
# A function only SelfOwn's methods call or jump to, with their self, has SelfOwn's self; one main also calls, or
# SelfTwin's method too, does not.
want '_self_help' mine floor-supported 'self of -[SelfOwn ...], which every call to the function at'
want '_shared_help' mine unresolved 'receiver is incoming argument 0'
want '_twin_help' pair unresolved 'receiver is incoming argument 0'
want '_export_help' mine unresolved 'receiver is incoming argument 0'
# A method returning in memory gets its result buffer as argument 0, so a helper it hands that to is untyped.
want '_stret_help' mine unresolved 'receiver is incoming argument 0'
# Two x86_64 slices, here the same image retyped x86_64h: references are measured in one only, so neither is typed.
cp "$T/root/bin/self" "$T/self-h"
printf '\010\000\000\000' | dd of="$T/self-h" bs=1 seek=8 conv=notrunc 2>/dev/null
"$LIPO" -create "$T/root/bin/self" "$T/self-h" -output "$T/root/bin/self-fat" || fail 'self-fat: lipo'
analyze "$T/root/bin/self-fat" strict
want '-\[SelfOwn go\]' mine unresolved 'receiver is incoming argument 0'
want '_self_help' mine unresolved 'receiver is incoming argument 0'
self_go_untyped() {
  analyze "$T/root/bin/$1" strict
  want '-\[SelfOwn go\]' mine unresolved 'receiver is incoming argument 0'
}
# A second method list naming the implementation, a pointer to it in data, a jump to it: each leaves self untyped.
self_app self-twice '/^[ \t]*\.quad[ \t]+"-\[SelfTwin twin\]"/ {sub(/"-\[SelfTwin twin\]"/, "\"-[SelfOwn go]\"")} {print}' ''
grep -c '"-\[SelfOwn go\]"' "$T/self-twice.s" | grep -qv '^[01]$' || fail 'self-twice: edit missed'
self_go_untyped self-twice
self_app self-pointer '{print}' "$(printf '\t.section __DATA,__data\n\t.p2align 3\n_fixture_imp_ptr:\n\t.quad "-[SelfOwn go]"\n')"
self_go_untyped self-pointer
self_app self-jump '{print}' "$(printf '\t.section __TEXT,__text,regular,pure_instructions\n\t.globl _fixture_direct\n_fixture_direct:\n\tjmp "-[SelfOwn go]"\n')"
self_go_untyped self-jump
# A helper's address taken by lea, or a conditional jump to it: either leaves it untyped.
self_app self-help-lea '{print}' "$(printf '\t.section __TEXT,__text,regular,pure_instructions\n\t.globl _fixture_lea\n_fixture_lea:\n\tleaq _self_help(%%rip), %%rax\n\tjmpq *%%rax\n')"
analyze "$T/root/bin/self-help-lea" strict
want '_self_help' mine unresolved 'receiver is incoming argument 0'
self_app self-help-jcc '{print}' "$(printf '\t.section __TEXT,__text,regular,pure_instructions\n\t.globl _fixture_jcc\n_fixture_jcc:\n\ttestq %%rdi, %%rdi\n\tjne _self_help\n\tretq\n')"
analyze "$T/root/bin/self-help-jcc" strict
want '_self_help' mine unresolved 'receiver is incoming argument 0'

echo 'objc-classification: availability, ownership, guards, R1, R2, R3 and downcast fixtures pass'
passed=1
echo 'PASS: objc-classification-test.sh'
